// Sends signed fake Umbraco Cloud alerts to the live Worker, to check the
// board: Deployment started (yellow pulse), completed (green), failed (red
// police flash). Each step replaces the last, so the screen shows one alert.
// The webhook secret is typed at the prompt, hidden, and never printed or saved.
//
//   node test/send-steps.mjs            deployment: started, completed, failed
//   node test/send-steps.mjs ddos       one DDoS alert (red)
//   node test/send-steps.mjs autoheal   one Autoheal alert (teal)

import { createInterface } from "node:readline";

import { readFileSync } from "node:fs";

// The Worker's address: WORKER_URL if set, otherwise the host in the
// firmware's config.local.h, which is not shared.
function workerUrl() {
  if (process.env.WORKER_URL) return process.env.WORKER_URL.replace(/\/$/, "");
  try {
    const h = readFileSync(new URL("../firmware/statusboard/config.local.h", import.meta.url), "utf8");
    const m = h.match(/WORKER_HOST\s+"([^"]+)"/);
    if (m) return "https://" + m[1];
  } catch {}
  console.error("Set WORKER_URL, for example https://umbraco-status-board.<your-subdomain>.workers.dev");
  process.exit(1);
}
const WEBHOOK = workerUrl() + "/webhook";

function askHidden(question) {
  return new Promise((resolve) => {
    const rl = createInterface({ input: process.stdin, output: process.stdout, terminal: true });
    rl._writeToOutput = (s) => { if (s.startsWith(question)) rl.output.write(question); };
    rl.question(question, (answer) => { rl.close(); process.stdout.write("\n"); resolve(answer.trim()); });
  });
}

const secret = await askHidden("Webhook secret (hidden): ");
if (!secret) { console.log("No secret, nothing sent."); process.exit(1); }

const alert = (alertName, details) => ({
  alertId: "colour-test-" + Date.now() + "-" + Math.random().toString(36).slice(2, 8),
  scope: "Project", projectAlias: "my-project", environmentName: "Live",
  timeFired: new Date().toISOString(), alertName, details, isTest: false,
});

async function send(label, body) {
  const res = await fetch(WEBHOOK, {
    method: "POST",
    headers: { "content-type": "application/json", "uc-webhook-auth": secret },
    body: JSON.stringify(body),
  });
  console.log(`${label}: HTTP ${res.status} ${await res.text()}`);
}

const pause = (s) => new Promise((r) => setTimeout(r, s * 1000));

const only = process.argv[2];
if (only === "ddos" || only === "autoheal") {
  const name = only === "ddos" ? "DDoS attack" : "Autoheal triggered";
  await send(name, alert(name, `${name} for my-project (Live)`));
  console.log(only === "ddos" ? "Red FAILED with the police flash. Tap it to stop." : "Teal HEALED, no flashing. Tap it to clear.");
  process.exit(0);
}


await send("Deployment started (yellow: slow amber pulse)", alert("Deployment", "CI/CD deployment started for my-project (Live)"));
console.log("Watch for 8 seconds: amber bars and the backlight pulse.");
await pause(8);
await send("Deployment completed (green: no flashing)", alert("Deployment", "CI/CD deployment completed for my-project (Live)"));
console.log("Watch for 8 seconds: green DONE, the flashing stops.");
await pause(8);
await send("Deployment failed (red: police flash)", alert("Deployment", "CI/CD deployment failed for my-project (Live)"));
console.log("Red FAILED with red and blue bars. Tap it to stop the flashing.");
