// E2E: the Enhanced graphics switch (Settings > Graphics, launcher/core/src/graphics_mod.rs) in the real launcher, on
// copies of real game files. The installed game is only read.
//
//   node tools/e2e/graphics_mod_test.mjs <launcher exe> <run dir> <installed game root>
//
// Windows drives the launcher over the WebView2 DevTools protocol; Linux over WebKitWebDriver (package
// webkit2gtk-driver), so run it under xvfb-run without a screen. <installed game root> holds game/_compiled; a file
// the mod has changed there already is taken from its graphics-backup.
//
// What could go wrong, each checked: a file missed, or one larger than its original (the game runs out of memory
// loading a match); a file changed that isn't the mod's; an original not backed up, or not back byte for byte after
// Off; the switch showing something else than the files; files of a group changed without the others (a crowd
// picture of another version leaves the whole crowd alone); an update's fresh originals left as they are at the
// next Play; the files differing between an online and an offline start; anything left in _mods or listed in
// modfiles.txt (the game then keeps online play off); files an older launcher made not remade.
//
// The online start is made with a server that answers nothing (every request 503), so nothing leaves this PC.
//
// <run dir> gets result.txt (PASS/FAIL lines), files.txt (each file's SHA-256 before and with the mod, to compare
// runs), shot-*.png, cfg/, install/. About 3 min.
import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import path from "node:path";
import { fileURLToPath } from "node:url";

const [exeArg, dirArg, gameArg] = process.argv.slice(2);
if (!exeArg || !dirArg || !gameArg) throw new Error("usage: graphics_mod_test.mjs <launcher exe> <run dir> <installed game root>");
const exe = path.resolve(exeArg), dir = path.resolve(dirArg), game = path.resolve(gameArg);
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const windows = process.platform === "win32";
if (fs.existsSync(dir) && fs.readdirSync(dir).length && !fs.existsSync(path.join(dir, "result.txt"))) throw new Error(`${dir} isn't empty`);
fs.rmSync(dir, { recursive: true, force: true });
const cfg = path.join(dir, "cfg"), install = path.join(dir, "install");
const compiled = path.join(install, "game/_compiled"), backup = path.join(install, "graphics-backup"), over = path.join(install, "game/_mods");
fs.mkdirSync(cfg, { recursive: true });

const SCRIPT = "scrape/default.scrape", CROWD = "rendering/crowd/", FANS = "shaders/crowd_skin.fxo", OTHER = "rendering/not-the-mods.rx2";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const hash = (p) => createHash("sha256").update(fs.readFileSync(p)).digest("hex");
const results = [];
const step = (name, ok, detail = "") => {
  const line = `${ok ? "PASS" : "FAIL"}  ${name}${detail !== "" ? `  (${detail})` : ""}`;
  results.push(line);
  console.log(line);
};
async function until(what, fn, ms = 15000) {
  const end = Date.now() + ms;
  let last;
  while (Date.now() < end) {
    try { last = await fn(); if (last) return last; } catch (e) { last = e; }
    await sleep(250);
  }
  throw new Error(`never happened: ${what} (${last instanceof Error ? last.message : JSON.stringify(last)})`);
}
const freePort = () => new Promise((r) => { const s = net.createServer().listen(0, "127.0.0.1", () => { const { port } = s.address(); s.close(() => r(port)); }); });

// --- The install: an empty game program and copies of the originals the mod knows, by their SHA-256 ---
const known = fs.readFileSync(path.join(repo, "launcher/core/src/graphics_mod/originals.txt"), "utf8").trim().split(/\r?\n/).map((l) => l.split(" "));
const files = known.map(([, rel]) => rel), crowd = files.filter((f) => f.startsWith(CROWD) || f === FANS);
const missing = [];
for (const [sha, rel] of known) {
  const from = [path.join(game, "graphics-backup/files", rel), path.join(game, "game/_compiled", rel)].find((p) => fs.existsSync(p) && hash(p) === sha);
  if (!from) { missing.push(rel); continue; }
  fs.mkdirSync(path.dirname(path.join(compiled, rel)), { recursive: true });
  fs.copyFileSync(from, path.join(compiled, rel));
}
if (missing.length) throw new Error(`${game} hasn't the original of ${missing.length} files: ${missing.slice(0, 5).join(", ")}`);
fs.writeFileSync(path.join(compiled, OTHER), "a file that isn't the mod's");
fs.writeFileSync(path.join(install, "nhllegacy.exe"), "");

const now = () => Object.fromEntries([...files, OTHER].map((f) => [f, hash(path.join(compiled, f))]));
const size = (f) => fs.statSync(path.join(compiled, f)).size;
const differ = (a, b) => Object.keys(a).filter((f) => a[f] !== b[f]);
const same = (a, b) => a.length === b.length && [...a].sort().join() === [...b].sort().join();
const some = (l) => `${l.length}: ${l.slice(0, 3).join(", ")}`;

// --- The launcher's window ---
const appEnv = { RINKSIDE_CONFIG_DIR: cfg, NHLLAUNCHER_TAB: "Settings" };
const started = [];
const start = (cmd, args, env) => {
  const log = fs.openSync(path.join(dir, `${path.basename(cmd).replace(/\W+/g, "-")}.log`), "a");
  const p = spawn(cmd, args, { stdio: ["ignore", log, log], env: { ...process.env, ...appEnv, ...env } });
  started.push(p);
  return p;
};
async function openWindows(exe) {
  const port = await freePort();
  const app = start(exe, [], { WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}`, WEBVIEW2_USER_DATA_FOLDER: path.join(dir, "webview") });
  const target = await until("the launcher's WebView on its debugging port", async () => (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find((t) => t.type === "page"), 30000);
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, e) => { ws.onopen = r; ws.onerror = e; });
  const pending = new Map();
  let seq = 0;
  ws.onmessage = (m) => { const msg = JSON.parse(m.data), p = pending.get(msg.id); if (p) { pending.delete(msg.id); msg.error ? p[1](new Error(msg.error.message)) : p[0](msg.result); } };
  const send = (method, params = {}) => new Promise((r, e) => { pending.set(++seq, [r, e]); ws.send(JSON.stringify({ id: seq, method, params })); });
  return {
    async js(body) {
      const r = await send("Runtime.evaluate", { expression: `(() => { ${body} })()`, returnByValue: true });
      if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
      return r.result.value;
    },
    shot: async () => (await send("Page.captureScreenshot", { format: "png" })).data,
    async close() { ws.close(); app.kill(); await sleep(1500); },
  };
}
async function openLinux(exe) {
  const port = await freePort();
  const driver = start("WebKitWebDriver", [`--port=${port}`], { TAURI_AUTOMATION: "true", TAURI_WEBVIEW_AUTOMATION: "true" });
  const ask = async (method, at, body) => {
    const r = await (await fetch(`http://127.0.0.1:${port}${at}`, { method, body: body && JSON.stringify(body) })).json();
    if (r.value && r.value.error) throw new Error(`${r.value.error}: ${r.value.message}`);
    return r.value;
  };
  await until("WebKitWebDriver", () => ask("GET", "/status"));
  const { sessionId } = await ask("POST", "/session", { capabilities: { alwaysMatch: { "webkitgtk:browserOptions": { binary: exe, args: [] } } } });
  return {
    js: (body) => ask("POST", `/session/${sessionId}/execute/sync`, { script: body, args: [] }),
    shot: () => ask("GET", `/session/${sessionId}/screenshot`),
    async close() { await ask("DELETE", `/session/${sessionId}`).catch(() => {}); driver.kill(); await sleep(800); },
  };
}
let view = null;
const shown = () => view.js(`const s = document.querySelector("#gfxModSwitch"); return !s || !s.offsetParent ? "hidden" : (s.disabled || s.getAttribute("aria-disabled") === "true" ? "busy " : "") + s.getAttribute("aria-checked")`);
const open = async () => {
  view = await (windows ? openWindows(exe) : openLinux(exe));
  await until("the switch", async () => (await shown()) !== "hidden", 20000);
};
const settings = (more) => fs.writeFileSync(path.join(cfg, "launcher.json"), JSON.stringify({ install_dir: install, offline: true, auto_update: false, classic_rosters: true, theme: "light", ...more }));
const call = (action, args = {}) => view.js(`window.__TAURI__.core.invoke("call", { action: ${JSON.stringify(action)}, args: ${JSON.stringify(args)} })`);
const shot = async (name) => { await view.js(`document.querySelector("#gfxModSwitch").scrollIntoView({ block: "center" })`); await sleep(600); fs.writeFileSync(path.join(dir, `shot-${name}.png`), Buffer.from(await view.shot(), "base64")); };
// Clicks it, then waits for the files' work to be over.
async function turn(on) {
  await view.js(`const s = document.querySelector("#gfxModSwitch"); s.scrollIntoView({ block: "center" }); s.click();`);
  await until("the switch at work", async () => (await shown()).startsWith("busy"), 5000).catch(() => {});
  await until(`the switch ${on ? "on" : "off"}`, async () => (await shown()) === String(on), 300000);
}

const laid = () => fs.existsSync(path.join(over, SCRIPT)) || fs.existsSync(path.join(over, "modfiles.txt"));
// Starts online, up to the server's refusal of the game ticket.
async function online() {
  await view.close();
  const asked = [];
  const server = http.createServer((q, r) => { asked.push(q.url); r.writeHead(503, { "content-type": "application/json" }); r.end("{}"); });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  settings({ server: `http://127.0.0.1:${server.address().port}`, token: "test", offline: false, classic_rosters: false });
  try {
    view = await (windows ? openWindows(exe) : openLinux(exe));
    await until("the launcher's page", () => view.js("return !!window.__TAURI__"));
    await until("the online start asking for its ticket", async () => { await call("play_online"); await sleep(1500); return asked.some((u) => u.includes("/api/game-ticket")); }, 90000);
  } finally {
    await view.close();
    server.close();
    settings({});
  }
}

try {
  settings({});
  const stock = now();
  await open();
  step("the switch starts off", (await shown()) === "false");

  await turn(true);
  await shot("1-on");
  const modded = now(), changed = differ(stock, modded);
  step(`On changes its ${files.length} files and nothing else`, same(changed, files), some(changed));
  const saved = (f) => path.join(backup, "files", f);
  step("every original is in graphics-backup", files.every((f) => fs.existsSync(saved(f)) && hash(saved(f)) === stock[f]));
  const grown = files.filter((f) => size(f) > fs.statSync(saved(f)).size);
  step("no file is larger than its original", !grown.length, some(grown));
  fs.writeFileSync(path.join(dir, "files.txt"), files.map((f) => `${stock[f]} ${modded[f]} ${f}`).join("\n") + "\n");

  // An update puts originals back; Play (the empty game program can't start, after all this is done).
  const updated = () => ["shaders/env_ice.fxo", SCRIPT].forEach((f) => fs.copyFileSync(saved(f), path.join(compiled, f)));
  updated();
  await call("play_offline");
  await until("the files changed again", () => !differ(modded, now()).length, 60000);
  step("an offline start changes the files an update put back", true);
  step("offline, nothing goes in _mods as a mod's", !laid());
  updated();
  await online();
  step("an online start changes them again too, to the same files", !differ(modded, now()).length, some(differ(modded, now())));
  step("online, nothing goes in _mods as a mod's", !laid());
  await open();
  await until("the switch free", async () => (await shown()) === "true", 60000);

  // As an older launcher left it: another version, one file with other contents, listed as its own.
  await view.close();
  const glass = path.join(compiled, "shaders/env_glass.fxo"), list = path.join(backup, "files.txt");
  fs.appendFileSync(glass, "older");
  fs.writeFileSync(list, fs.readFileSync(list, "utf8").replace(modded["shaders/env_glass.fxo"], hash(glass)));
  fs.writeFileSync(path.join(backup, "version.txt"), "older");
  await open();
  await until("the older files made again", () => fs.readFileSync(path.join(backup, "version.txt"), "utf8") !== "older", 300000);
  step("a newer launcher makes an older one's files again at start", !differ(modded, now()).length);

  await until("the switch free", async () => (await shown()) === "true", 60000);
  await turn(false);
  await shot("2-off");
  step("Off puts every original back", !differ(stock, now()).length, some(differ(stock, now())));
  step("Off takes graphics-backup away", !fs.existsSync(backup) && !laid());

  // A crowd picture it doesn't know.
  const odd = path.join(compiled, CROWD, "team_3_0_cm.rx2");
  fs.appendFileSync(odd, "x");
  const before = now();
  await turn(true);
  const partly = differ(before, now());
  step("one unknown crowd picture leaves the whole crowd alone, the rest is on", same(partly, files.filter((f) => !crowd.includes(f))), some(partly));
  await turn(false);
  step("Off again puts everything back", !differ(before, now()).length);
} catch (e) {
  step("test ran to the end", false, e.message);
  if (view) await shot("failed").catch(() => {});
} finally {
  if (view) await view.close().catch(() => {});
  started.forEach((p) => p.kill());
}
const failed = results.some((l) => l.startsWith("FAIL"));
results.push(`RESULT ${failed ? "FAIL" : "PASS"}`);
fs.writeFileSync(path.join(dir, "result.txt"), results.join("\n") + "\n");
console.log(results.at(-1));
process.exit(failed ? 1 : 0);
