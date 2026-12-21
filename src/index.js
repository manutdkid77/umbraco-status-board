// Umbraco Cloud status board Worker.
//
// POST /webhook  Umbraco Cloud alert webhook (header uc-webhook-auth).
// GET  /ws       WebSocket for the board (header x-board-token).
//
// Every change is pushed to the board as one text message. Times are Unix
// seconds (UTC); 0 means not known.
//   SNAP <count> <time of last change>
//   <id> DOWN <host> <last status code or -> <down since>
//   <id> UP <host> <down since> <up at> <clears at>
//   <id> UNKNOWN <host> <down since>
//   <id> ALERT <project> <alert name> <received at> <clears at>
//   <id> TEST <project> <alert name> <received at> <clears at>
// The board may send "DISMISS <id>" for anything that is not DOWN.

import { DurableObject } from "cloudflare:workers";

const encoder = new TextEncoder();
const MAX_BODY_BYTES = 64 * 1024;
const SEEN_KEEP_MS = 7 * 24 * 3600 * 1000;
const CHECK_TIMEOUT_MS = 10 * 1000;

// Constant-time comparison. Hashing first gives both sides the same length.
async function safeEqual(given, expected) {
  if (typeof given !== "string" || typeof expected !== "string" || expected.length === 0) {
    return false;
  }
  const [a, b] = await Promise.all([
    crypto.subtle.digest("SHA-256", encoder.encode(given)),
    crypto.subtle.digest("SHA-256", encoder.encode(expected)),
  ]);
  return crypto.subtle.timingSafeEqual(a, b);
}

function reply(status, text) {
  return new Response(text + "\n", { status, headers: { "content-type": "text/plain" } });
}

function getBoard(env) {
  return env.BOARD.get(env.BOARD.idFromName("board"));
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);

    if (url.pathname === "/webhook") {
      if (request.method !== "POST") return reply(405, "method not allowed");
      if (!(await safeEqual(request.headers.get("uc-webhook-auth"), env.WEBHOOK_SECRET))) {
        return reply(401, "unauthorized");
      }
      const raw = await request.text();
      if (raw.length > MAX_BODY_BYTES) return reply(413, "too large");
      let payload;
      try {
        payload = JSON.parse(raw);
      } catch {
        return reply(400, "bad json");
      }
      const result = await getBoard(env).receiveAlert(payload);
      return reply(result.status, result.text);
    }

    if (url.pathname === "/ws") {
      if ((request.headers.get("Upgrade") || "").toLowerCase() !== "websocket") {
        return reply(426, "expected websocket");
      }
      if (!(await safeEqual(request.headers.get("x-board-token"), env.BOARD_TOKEN))) {
        return reply(401, "unauthorized");
      }
      return getBoard(env).fetch(request);
    }

    return reply(404, "not found");
  },
};

// Keep only plain, short words so the board can split lines on spaces.
function cleanWord(value, max) {
  if (typeof value !== "string") return "";
  return value.trim().replace(/\s+/g, "_").replace(/[^A-Za-z0-9._:\-]/g, "").slice(0, max);
}

function cleanHost(value) {
  if (typeof value !== "string") return "";
  const host = value.trim().toLowerCase();
  return /^[a-z0-9.-]{1,253}(:\d{1,5})?$/.test(host) ? host : "";
}

function numberSetting(value, fallback) {
  const n = Number(value);
  return Number.isFinite(n) && n > 0 ? n : fallback;
}

export class StatusBoard extends DurableObject {
  settings() {
    const e = this.env;
    return {
      checkMs: numberSetting(e.CHECK_INTERVAL_SECONDS, 60) * 1000,
      goodNeeded: numberSetting(e.GOOD_CHECKS_NEEDED, 2),
      giveUpMs: numberSetting(e.GIVE_UP_HOURS, 24) * 3600 * 1000,
      alertMs: numberSetting(e.ALERT_EXPIRY_HOURS, 6) * 3600 * 1000,
      doneMs: numberSetting(e.DONE_SHOW_MINUTES, 10) * 60 * 1000,
      testMs: numberSetting(e.TEST_EXPIRY_MINUTES, 15) * 60 * 1000,
      upMs: numberSetting(e.UP_SHOW_MINUTES, 10) * 60 * 1000,
      scheme: e.CHECK_SCHEME === "http" ? "http" : "https",
    };
  }

  async load() {
    return (await this.ctx.storage.get("state")) ?? { seq: 0, items: [] };
  }

  // Save, plan the next alarm, and tell the board if anything it shows changed.
  async save(state, changed) {
    if (changed) state.changedAt = Date.now();
    await this.ctx.storage.put("state", state);
    await this.planAlarm(state);
    if (changed) this.broadcast(state);
  }

  snapshot(state) {
    const t = (ms) => (ms ? Math.floor(ms / 1000) : 0);
    const lines = [`SNAP ${state.items.length} ${t(state.changedAt)}`];
    for (const it of state.items) {
      if (it.kind === "DOWN") lines.push(`${it.id} DOWN ${it.host} ${it.code || "-"} ${t(it.downSince)}`);
      else if (it.kind === "UP") lines.push(`${it.id} UP ${it.host} ${t(it.downSince)} ${t(it.upAt)} ${t(it.expires)}`);
      else if (it.kind === "UNKNOWN") lines.push(`${it.id} UNKNOWN ${it.host} ${t(it.downSince)}`);
      else lines.push(`${it.id} ${it.kind} ${it.project} ${it.name} ${t(it.at)} ${t(it.expires)}`);
    }
    return lines.join("\n");
  }

  broadcast(state) {
    const message = this.snapshot(state);
    for (const ws of this.ctx.getWebSockets()) {
      try {
        ws.send(message);
      } catch {
        // A closed socket is cleaned up by the runtime.
      }
    }
  }

  async planAlarm(state) {
    let next = Infinity;
    for (const it of state.items) {
      if (it.nextCheck) next = Math.min(next, it.nextCheck);
      if (it.expires) next = Math.min(next, it.expires);
    }
    if (next === Infinity) {
      await this.ctx.storage.deleteAlarm();
    } else {
      await this.ctx.storage.setAlarm(Math.max(next, Date.now() + 1000));
    }
  }

  // Each alertId is handled once; Umbraco retries reuse the same alertId.
  async markSeen(alertId, now) {
    const key = "seen:" + alertId;
    if (await this.ctx.storage.get(key)) return false;
    await this.ctx.storage.put(key, now);
    const old = [];
    for (const [k, t] of await this.ctx.storage.list({ prefix: "seen:" })) {
      if (now - t > SEEN_KEEP_MS) old.push(k);
    }
    if (old.length) await this.ctx.storage.delete(old.slice(0, 128));
    return true;
  }

  async receiveAlert(p) {
    if (!p || typeof p !== "object" || (typeof p.alertId !== "string" && typeof p.alertId !== "number")) {
      return { status: 400, text: "missing alertId" };
    }
    const alertId = String(p.alertId).slice(0, 200);
    const now = Date.now();
    if (!(await this.markSeen(alertId, now))) return { status: 200, text: "duplicate ignored" };

    const s = this.settings();
    const state = await this.load();
    const project = cleanWord(p.projectAlias, 30) || "project";
    const name = cleanWord(p.alertName, 30) || "alert";
    const host = cleanHost(p.hostname);
    // Which address does Umbraco Cloud monitor? Logs only these fields, no secrets.
    console.log("alert", JSON.stringify({
      alertName: p.alertName, isTest: p.isTest, hostname: p.hostname, monitorUrl: p.monitorUrl,
      fields: Object.keys(p), // field names only, never their values
      scope: p.scope, environmentName: p.environmentName,
      details: JSON.stringify(p.details ?? null).slice(0, 600), // to learn how started/completed/failed is marked
    }));
    // Deployments, autoheal and DDoS alerts are events, never a site that is down.
    const isEvent = /deploy|autoheal|ddos|upgrade/i.test(String(p.alertName || ""));

    const upsert = (key, fields) => {
      let it = state.items.find((x) => x.key === key);
      if (!it) {
        state.seq += 1;
        it = { id: state.seq, key };
        state.items.push(it);
      }
      for (const k of ["code", "good", "nextCheck", "downSince", "upAt", "at", "expires"]) delete it[k];
      Object.assign(it, fields);
      return it;
    };

    let text;
    if (p.isTest === true) {
      // A test is shown as TEST and is never checked as a real outage.
      upsert(`t:${project}:${name}`, { kind: "TEST", project, name, at: now, expires: now + s.testMs });
      text = "test shown";
    } else if (host && !isEvent) {
      const existing = state.items.find((x) => x.key === "h:" + host);
      const stillDown = existing && existing.kind === "DOWN";
      const downSince = stillDown ? existing.downSince : now;
      const code = stillDown ? existing.code : 0;
      upsert("h:" + host, { kind: "DOWN", host, code, good: 0, downSince, nextCheck: now + s.checkMs });
      text = "down recorded";
    } else {
      // Umbraco Cloud puts the step only in the details text, for example
      // "CI/CD deployment started for my-project (Live)". The same key means a
      // later step replaces the earlier one. Completed clears after 10 minutes.
      const step = (String(p.details || "").match(/\b(started|completed|failed|timed ?out)\b/i) || [])[1];
      let shown = name;
      let expires = now + s.alertMs;
      if (step) {
        const word = step.toLowerCase().replace(/\s+/g, "") === "timedout" ? "timed out" : step.toLowerCase();
        shown = cleanWord(`${p.alertName || "alert"} ${word}`, 30);
        if (word === "completed") expires = now + s.doneMs;
      }
      upsert(`a:${project}:${name}`, { kind: "ALERT", project, name: shown, at: now, expires });
      text = "alert recorded";
    }
    await this.save(state, true);
    return { status: 200, text };
  }

  async checkHost(host) {
    try {
      const res = await fetch(`${this.settings().scheme}://${host}/`, {
        redirect: "manual",
        signal: AbortSignal.timeout(CHECK_TIMEOUT_MS),
        headers: { "user-agent": "umbraco-status-board" },
      });
      await res.body?.cancel();
      return res.status;
    } catch {
      return 0; // no answer, timeout or TLS failure
    }
  }

  async alarm() {
    const now = Date.now();
    const s = this.settings();
    // The site checks can take seconds, and an alert or a dismiss can be saved
    // meanwhile. So check first, then load the state again and apply the
    // results to that fresh copy, or the save below would undo those changes.
    const dueKeys = (await this.load()).items
      .filter((it) => it.kind === "DOWN" && it.nextCheck <= now)
      .map((it) => ({ key: it.key, host: it.host }));
    const codes = await Promise.all(dueKeys.map((d) => this.checkHost(d.host)));

    const state = await this.load();
    let changed = false;
    dueKeys.forEach((d, i) => {
      // Skip an item that was dismissed, or replaced by a new alert, during the check.
      const it = state.items.find((x) => x.key === d.key);
      if (!it || it.kind !== "DOWN" || !(it.nextCheck <= now)) return;
      const code = codes[i];
      if (code !== it.code) changed = true;
      it.code = code;
      it.good = code >= 200 && code < 400 ? it.good + 1 : 0;
      if (it.good >= s.goodNeeded) {
        Object.assign(it, { kind: "UP", upAt: now, expires: now + s.upMs });
        delete it.nextCheck;
        changed = true;
      } else if (now - it.downSince >= s.giveUpMs) {
        it.kind = "UNKNOWN"; // stop checking; stays until dismissed or a new alert
        delete it.nextCheck;
        changed = true;
      } else {
        it.nextCheck = now + s.checkMs;
      }
    });

    const before = state.items.length;
    state.items = state.items.filter((it) => !(it.expires && it.expires <= now));
    if (state.items.length !== before) changed = true;

    await this.save(state, changed);
  }

  // The Worker has already checked the board token.
  async fetch() {
    const [client, server] = Object.values(new WebSocketPair());
    this.ctx.acceptWebSocket(server);
    server.send(this.snapshot(await this.load()));
    return new Response(null, { status: 101, webSocket: client });
  }

  async webSocketMessage(ws, message) {
    if (typeof message !== "string") return;
    const match = /^DISMISS (\d{1,9})$/.exec(message.trim());
    if (!match) {
      ws.send("ERR unknown command");
      return;
    }
    const state = await this.load();
    const it = state.items.find((x) => x.id === Number(match[1]));
    if (!it) {
      ws.send(this.snapshot(state));
      return;
    }
    if (it.kind === "DOWN") {
      ws.send("ERR DOWN clears itself when the site is back");
      return;
    }
    state.items = state.items.filter((x) => x !== it);
    await this.save(state, true);
  }

  async webSocketClose(ws, code, reason) {
    try {
      ws.close(code, reason);
    } catch {
      // already closed
    }
  }
}
