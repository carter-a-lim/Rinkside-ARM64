// E2E: the Play page's time played includes the sessions from before the launcher counted
// them, read once from the game's logs. Driven in the real launcher (WebView2 over the
// DevTools protocol) against a mock server, with its own config and install folders.
//
//   node tools/e2e/launcher_playtime_test.mjs <rinkside.exe> <run dir>
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";

const [exe, dir] = process.argv.slice(2);
if (!exe || !dir) throw new Error("usage: launcher_playtime_test.mjs <rinkside.exe> <run dir>");
const cfg = path.resolve(dir, "cfg"), install = path.resolve(dir, "install"), logs = path.join(install, "logs");
fs.rmSync(dir, { recursive: true, force: true });
fs.mkdirSync(cfg, { recursive: true });
fs.mkdirSync(logs, { recursive: true });
fs.writeFileSync(path.join(install, "nhllegacy.exe"), "");

let failed = 0;
const check = (name, ok, detail = "") => {
  if (!ok) failed++;
  console.log(`${ok ? "PASS" : "FAIL"}  ${name}${detail ? `  (${detail})` : ""}`);
};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const now = Math.floor(Date.now() / 1000), HOUR = 3600, DAY = 24 * HOUR;

const log = (name, ended, text) => {
  const file = path.join(logs, name);
  fs.writeFileSync(file, text);
  fs.utimesSync(file, ended, ended);
};
// A run's log: long enough that its times are not all in one read.
const run = (from, to) => `[${from}.123] [core] [info] start\n` + "  no time on this line\n".repeat(20000) + `[${to}.456] [core] [info] end\n  last\n`;
log("nhllegacy_001.log", now - 60 * DAY, run("2026-10-31 23:00:00", "2026-11-01 01:00:00")); // 2 h, not recent
log("nhllegacy_002.log", now - 50 * DAY, run("2026-02-28 23:30:00", "2026-03-01 00:30:00")); // 1 h over a month's end
log("nhllegacy_003.1.log", now - 5 * DAY - HOUR / 2, run("2026-12-20 10:00:00", "2026-12-20 11:00:00")); // a long run's
log("nhllegacy_003.log", now - 5 * DAY, run("2026-12-20 11:00:00", "2026-12-20 11:30:00")); // two parts: 1.5 h
log("nhllegacy_004.log", now - 2 * DAY, run("2026-12-23 10:00:00", "2026-12-23 11:00:00")); // all of it counted
log("nhllegacy_005.log", now - DAY, run("2026-12-24 10:00:00", "2026-12-24 11:00:00")); // its last half hour counted
log("nhllegacy_006.log", now - DAY, "");
log("nhllegacy_007.log", now - DAY, "no times here\n");
log("nhllegacy_008.log", now - DAY, "[2026-12-24 10:00:00.000] one line\n");
log("other.log", now - DAY, run("2026-12-24 10:00:00", "2026-12-24 20:00:00"));
const saved = path.join(cfg, "playtime.json");
fs.writeFileSync(saved, JSON.stringify({
  seconds: 10 * HOUR,
  sessions: [{ ended: now - 2 * DAY + 10, seconds: HOUR + 30 }, { ended: now - DAY, seconds: HOUR / 2 }],
}));

const server = http.createServer((req, res) => { req.resume(); res.writeHead(200, { "content-type": "application/json" }).end("{}"); });
await new Promise((r) => server.listen(0, "127.0.0.1", r));
fs.writeFileSync(path.join(cfg, "launcher.json"), JSON.stringify({
  install_dir: install, server: `http://127.0.0.1:${server.address().port}`, token: "e2e-token", username: "user_1",
  auto_update: false, classic_rosters: true,
}));

// Starts the launcher, waits for `total` on the Play page (or 8 s) and returns what it shows.
async function shown(total, shot) {
  const port = 9300 + Math.floor(Math.random() * 600);
  const app = spawn(exe, [], {
    env: { ...process.env, RINKSIDE_CONFIG_DIR: cfg, WEBVIEW2_USER_DATA_FOLDER: path.resolve(dir, "webview"), WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}` },
    stdio: "ignore",
  });
  try {
    let page;
    for (let i = 0; i < 60 && !page; i++) {
      await sleep(500);
      page = await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json()).then((l) => l.find((t) => t.type === "page")).catch(() => null);
    }
    if (!page) throw new Error("the launcher's page never answered on the debugging port");
    const ws = new WebSocket(page.webSocketDebuggerUrl);
    await new Promise((r, e) => { ws.onopen = r; ws.onerror = e; });
    let seq = 0;
    const pending = new Map();
    ws.onmessage = (m) => { const d = JSON.parse(m.data); pending.get(d.id)?.(d.result); pending.delete(d.id); };
    const send = (method, params = {}) => new Promise((r) => { pending.set(++seq, r); ws.send(JSON.stringify({ id: seq, method, params })); });
    let text = {};
    for (let i = 0; i < 32 && text.total !== total; i++) {
      await sleep(250);
      const r = await send("Runtime.evaluate", { returnByValue: true, expression: `({ total: document.querySelector("#playTimeTotal")?.textContent, recent: document.querySelector("#playTimeRecent")?.textContent, hidden: document.querySelector("#playTime")?.hidden })` });
      text = r.result.value ?? {};
    }
    await sleep(500);
    fs.writeFileSync(path.join(dir, shot), Buffer.from((await send("Page.captureScreenshot", { format: "png" })).data, "base64"));
    ws.close();
    return text;
  } finally {
    app.kill();
    await sleep(1000);
  }
}

const first = await shown("15.0 hrs", "shot-1.png");
check("total: 10 h counted + 5 h only in the logs", first.total === "15.0 hrs" && !first.hidden, first.total);
check("last two weeks: 1.5 h counted + 2 h only in the logs", first.recent === "3.5 hrs", first.recent);
const file = JSON.parse(fs.readFileSync(saved, "utf8"));
check("saved once, to the second", file.seconds === 15 * HOUR && file.logs === true, JSON.stringify([file.seconds, file.logs]));

log("nhllegacy_009.log", now, run("2026-12-25 10:00:00", "2026-12-25 15:00:00"));
const second = await shown("15.0 hrs", "shot-2.png");
check("the next start reads no logs again", second.total === "15.0 hrs" && JSON.parse(fs.readFileSync(saved, "utf8")).seconds === 15 * HOUR, second.total);

server.close();
console.log(failed ? `FAILED: ${failed}` : "PASSED");
process.exitCode = failed ? 1 : 0;
