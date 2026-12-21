// Step 2 tests against `wrangler dev` on this computer.
// Start the Worker first (npm run dev), then: npm run test:local
//
// A small fake website on port 8790 stands in for a customer site, so the
// recovery checks can be tested: it answers 503 until told to answer 200.

import { createServer } from "node:http";
import { readDevVars, connectBoard } from "./fake-board.mjs";

const BASE = process.env.WORKER_URL || "http://127.0.0.1:8787";
const WS_URL = BASE.replace(/^http/, "ws") + "/ws";
const vars = readDevVars();
const SECRET = vars.WEBHOOK_SECRET;
const TOKEN = vars.BOARD_TOKEN;
if (!SECRET || !TOKEN) throw new Error(".dev.vars is missing WEBHOOK_SECRET or BOARD_TOKEN");

let failures = 0;
function check(name, ok, detail = "") {
  if (!ok) failures += 1;
  console.log(`${ok ? "PASS" : "FAIL"}  ${name}${detail ? "  ->  " + detail : ""}`);
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const run = Date.now().toString(36); // unique alertIds for each run

// Fake site
let siteStatus = 503;
const site = createServer((req, res) => {
  res.writeHead(siteStatus);
  res.end();
}).listen(8790, "127.0.0.1");

async function sendAlert(body, secret = SECRET) {
  const headers = { "content-type": "application/json" };
  if (secret !== null) headers["uc-webhook-auth"] = secret;
  const res = await fetch(BASE + "/webhook", { method: "POST", headers, body: JSON.stringify(body) });
  return { status: res.status, text: (await res.text()).trim() };
}

function hostAlert(id, extra = {}) {
  return {
    alertId: `${run}-${id}`,
    alertName: "Hostname monitor failed",
    projectAlias: "demo-project",
    environmentName: "live",
    timeFired: new Date().toISOString(),
    details: "Hostname did not respond",
    customerMetadata: { severity: "high" },
    isTest: false,
    hostname: "localhost:8790",
    monitorId: "m1",
    monitorUrl: "http://localhost:8790/",
    ...extra,
  };
}

// Board that remembers every message it gets
function openBoard(token) {
  return new Promise((resolve) => {
    const ws = connectBoard(WS_URL, token);
    const messages = [];
    ws.addEventListener("message", (e) => messages.push(e.data));
    ws.addEventListener("open", () => resolve({ ok: true, ws, messages }));
    ws.addEventListener("error", () => resolve({ ok: false }));
  });
}
async function waitFor(board, test, ms = 15000) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    const hit = board.messages.findLast?.(test) ?? [...board.messages].reverse().find(test);
    if (hit) return hit;
    await sleep(200);
  }
  return null;
}
// The fields of the first line of one kind in a snapshot, split on spaces.
function lineFields(snapshot, kind) {
  const line = (snapshot || "").split("\n").find((l) => l.split(" ")[1] === kind);
  return line ? line.split(" ") : null;
}
// A Unix time in seconds within a minute of now.
const near = (s) => Math.abs(Number(s) - Date.now() / 1000) < 60;

console.log(`Testing ${BASE}\n`);

// 1. Board without its token
const noToken = await openBoard("");
check("board without token is refused", !noToken.ok);
const wrongToken = await openBoard("wrong-token");
check("board with wrong token is refused", !wrongToken.ok);

// 2. Board with its token gets the current state at once
const board = await openBoard(TOKEN);
check("board with token connects", board.ok);
const first = await waitFor(board, (m) => m.startsWith("SNAP"), 3000);
check("board gets current state on connect", !!first, first?.split("\n")[0]);
// Clear anything left from an earlier run so the snapshots are easy to read.
for (const line of (first || "").split("\n").slice(1)) {
  const [id, kind] = line.split(" ");
  if (kind !== "DOWN") board.ws.send(`DISMISS ${id}`);
}
await sleep(500);

// 3. Webhook secret
let r = await sendAlert(hostAlert("nosecret"), null);
check("webhook without secret -> 401", r.status === 401, `${r.status} ${r.text}`);
r = await sendAlert(hostAlert("wrongsecret"), "wrong-secret");
check("webhook with wrong secret -> 401", r.status === 401, `${r.status} ${r.text}`);
r = await sendAlert({ hello: "no alertId" });
check("webhook without alertId -> 400", r.status === 400, `${r.status} ${r.text}`);

// 4. Test alert
board.messages.length = 0;
r = await sendAlert(hostAlert("test", { isTest: true }));
check("test alert accepted", r.status === 200, `${r.status} ${r.text}`);
let msg = await waitFor(board, (m) => m.includes(" TEST "), 3000);
check("test alert shows as TEST, not DOWN", !!msg && !msg.includes(" DOWN "), msg?.replace(/\n/g, " | "));
let f = lineFields(msg, "TEST");
check("TEST line has received time and clears 15 min later", f && near(f[4]) && f[5] - f[4] === 900, f?.join(" "));
const head = msg?.split("\n")[0].split(" ");
check("SNAP line has the time of the last change", head?.length === 3 && near(head[2]), head?.join(" "));

// 5. Real hostname alert with the right secret
board.messages.length = 0;
r = await sendAlert(hostAlert("down"));
check("hostname alert with right secret -> 200", r.status === 200, `${r.status} ${r.text}`);
msg = await waitFor(board, (m) => m.includes(" DOWN localhost:8790"), 3000);
check("board shows DOWN", !!msg, msg?.replace(/\n/g, " | "));
f = lineFields(msg, "DOWN");
const downSince = f ? Number(f[4]) : 0;
check("DOWN line has the time it went down", f?.length === 5 && near(downSince), f?.join(" "));

// 6. Umbraco retry: same alertId again
board.messages.length = 0;
r = await sendAlert(hostAlert("down"));
check("repeated alertId is ignored", r.status === 200 && r.text.includes("duplicate"), `${r.status} ${r.text}`);
await sleep(500);
check("board gets no message for the repeat", board.messages.length === 0, `${board.messages.length} messages`);

// 7. Checks while down: site still 503
msg = await waitFor(board, (m) => / DOWN localhost:8790 503/.test(m), 8000);
check("check records the 503 while down", !!msg, msg?.replace(/\n/g, " | "));

// 7b. A new alert for a site that is already down keeps the original time
await sleep(1500);
board.messages.length = 0;
r = await sendAlert(hostAlert("down-again"));
msg = await waitFor(board, (m) => m.includes(" DOWN localhost:8790"), 3000);
f = lineFields(msg, "DOWN");
check("second alert while down keeps the first down time", f && Number(f[4]) === downSince, f?.join(" "));
check("second alert while down keeps the last error code", f?.[3] === "503", f?.join(" "));

// 8. Recovery needs 2 good checks in a row
siteStatus = 200;
const t0 = Date.now();
msg = await waitFor(board, (m) => / UP localhost:8790/.test(m), 15000);
check("UP after the site is back", !!msg, msg?.replace(/\n/g, " | "));
check("UP took 2 checks, not 1", Date.now() - t0 > 2500, `${((Date.now() - t0) / 1000).toFixed(1)} s`);
f = lineFields(msg, "UP");
check(
  "UP line has down time, up time, and clears 10 min later",
  f?.length === 6 && Number(f[3]) === downSince && near(f[4]) && f[5] - f[4] === 600,
  f?.join(" ")
);

// 9. Other alert type (no hostname) and dismissing it
board.messages.length = 0;
const deploy = hostAlert("deploy", { alertName: "Deployment failed" });
delete deploy.hostname; delete deploy.monitorId; delete deploy.monitorUrl;
r = await sendAlert(deploy);
msg = await waitFor(board, (m) => m.includes(" ALERT demo-project Deployment_failed"), 3000);
check("non-hostname alert shows as ALERT", r.status === 200 && !!msg, msg?.replace(/\n/g, " | "));
f = lineFields(msg, "ALERT");
check("ALERT line has received time and clears 6 hours later", f && near(f[4]) && f[5] - f[4] === 21600, f?.join(" "));
const alertId = f?.[0];
board.messages.length = 0;
board.ws.send(`DISMISS ${alertId}`);
msg = await waitFor(board, (m) => m.startsWith("SNAP"), 3000);
check("tap to dismiss removes the ALERT", !!msg && !msg.includes(" ALERT "), msg?.replace(/\n/g, " | "));

// 9b. Deployment steps, shaped like the real payload (step only in details)
const step = (id, word) => ({
  alertId: `${id}-${Date.now()}`, scope: "Project", projectAlias: "demo-project", environmentName: "Live",
  alertName: "Deployment", details: `CI/CD deployment ${word} for demo-project (Live)`, isTest: false,
});
board.messages.length = 0;
r = await sendAlert(step("dep-1", "started"));
msg = await waitFor(board, (m) => m.includes(" ALERT demo-project Deployment_started"), 3000);
check("deployment started shows as Deployment_started", r.status === 200 && !!msg, msg?.replace(/\n/g, " | "));
f = lineFields(msg, "ALERT");
check("started stays up to 6 hours", f && f[5] - f[4] === 21600, f?.join(" "));
board.messages.length = 0;
r = await sendAlert(step("dep-2", "completed"));
msg = await waitFor(board, (m) => m.includes(" ALERT demo-project Deployment_completed"), 3000);
check("completed replaces started", !!msg && !msg.includes("Deployment_started"), msg?.replace(/\n/g, " | "));
f = lineFields(msg, "ALERT");
check("completed clears after 10 minutes", f && f[5] - f[4] === 600, f?.join(" "));
board.messages.length = 0;
r = await sendAlert({ ...step("up-1", "x"), alertName: "Autoupgrade", details: "Autoupgrade timedOut for demo-project (Live)" });
msg = await waitFor(board, (m) => m.includes(" ALERT demo-project Autoupgrade_timed_out"), 3000);
check("upgrade timedOut shows as timed out", !!msg, msg?.replace(/\n/g, " | "));

// 10. Reconnect gets the current state
board.ws.close();
const again = await openBoard(TOKEN);
msg = await waitFor(again, (m) => m.startsWith("SNAP"), 3000);
check("reconnecting board gets current state", !!msg, msg?.replace(/\n/g, " | "));
again.ws.close();

site.close();
console.log(`\n${failures === 0 ? "All tests passed" : failures + " test(s) failed"}`);
process.exit(failures ? 1 : 0);
