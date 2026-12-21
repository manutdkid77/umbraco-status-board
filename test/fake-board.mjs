// Plays the board: opens the WebSocket and prints every message.
//
//   node test/fake-board.mjs [url] [--no-token]
//
// The token comes from the BOARD_TOKEN environment variable, or from .dev.vars
// when testing locally. It is never printed.
// Type "DISMISS <id>" and press Enter to send a dismiss, like a tap on the screen.

import { readFileSync } from "node:fs";
import { createInterface } from "node:readline";

export function readDevVars() {
  try {
    const vars = {};
    for (const line of readFileSync(new URL("../.dev.vars", import.meta.url), "utf8").split(/\r?\n/)) {
      const m = /^([A-Z_]+)=(.*)$/.exec(line);
      if (m) vars[m[1]] = m[2];
    }
    return vars;
  } catch {
    return {};
  }
}

// Node's built-in WebSocket accepts extra headers as a second argument.
export function connectBoard(url, token) {
  const headers = token ? { "x-board-token": token } : {};
  return new WebSocket(url, { headers });
}

if (import.meta.url === `file:///${process.argv[1].replace(/\\/g, "/")}` || process.argv[1].endsWith("fake-board.mjs")) {
  const url = process.argv.find((a) => a.startsWith("ws")) || "ws://127.0.0.1:8787/ws";
  const token = process.argv.includes("--no-token") ? "" : process.env.BOARD_TOKEN || readDevVars().BOARD_TOKEN;
  console.log(`connecting to ${url} ${token ? "with" : "without"} a token`);
  const ws = connectBoard(url, token);
  ws.addEventListener("open", () => console.log("connected"));
  ws.addEventListener("message", (e) => console.log(`\n--- ${new Date().toLocaleTimeString()}\n${e.data}`));
  ws.addEventListener("error", () => console.log("connection refused or failed"));
  ws.addEventListener("close", (e) => {
    console.log(`closed (${e.code})`);
    process.exit(0);
  });
  createInterface({ input: process.stdin }).on("line", (line) => ws.readyState === 1 && ws.send(line));
}
