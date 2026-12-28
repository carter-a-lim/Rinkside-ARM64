// E2E: the launcher's Settings > Graphics and On-screen counter (the F1 menu's Graphics
// page settings), and the Install page's Rosters box (no art switch, no "In use" line),
// driven in the real launcher (WebView2 over the DevTools protocol) against a throwaway
// install folder.
//
//   node tools/e2e/launcher_graphics_test.mjs <launcher exe> <run dir>
//
// <run dir> gets cfg\ (RINKSIDE_CONFIG_DIR, offline), install\ (an empty nhllegacy.exe and
// an nhl_enhancements.ini holding fps_cap=60; launcher.json keeps an old latest_art=false),
// shot-*.png and result.txt. Checks: defaults shown as the game reads them, each switch and
// the corner dropdown write exactly the game's key (shared/renderer/core/nhl_settings.h), fps_cap
// survives, an edit made by the game (the ini) is read back, and the Rosters box has no
// art switch or "In use" text.
import { spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";

const [exe, dir] = process.argv.slice(2);
if (!exe || !dir) throw new Error("usage: launcher_graphics_test.mjs <launcher exe> <run dir>");
const cfg = path.join(dir, "cfg"), install = path.join(dir, "install");
fs.rmSync(dir, { recursive: true, force: true });
fs.mkdirSync(cfg, { recursive: true });
fs.mkdirSync(install, { recursive: true });
fs.writeFileSync(path.join(install, "nhllegacy.exe"), "");
const compiler = path.join(install, "shaderc_shared.dll");  // The new engine is offered only with it.
fs.writeFileSync(compiler, "");
const ini = path.join(install, "nhl_enhancements.ini");
fs.writeFileSync(ini, "fps_cap=60\n");
const launcherJson = path.join(cfg, "launcher.json");
fs.writeFileSync(launcherJson, JSON.stringify({
  install_dir: install, offline: true, auto_update: false, classic_rosters: true, latest_art: false, theme: "light",
}));
const port = 9300 + Math.floor(Math.random() * 600);
const app = spawn(exe, [], {
  env: {
    ...process.env, RINKSIDE_CONFIG_DIR: cfg, NHLLAUNCHER_TAB: "Settings",
    WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}`,
    // Its own WebView2 profile: one shared with an open RinkSide ignores the port above.
    WEBVIEW2_USER_DATA_FOLDER: path.join(dir, "webview"),
  },
  stdio: "ignore",
});

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const step = (name, ok, detail = "") => {
  const line = `${ok ? "PASS" : "FAIL"}  ${name}${detail ? `  (${detail})` : ""}`;
  results.push(line);
  console.log(line);
};
const readIni = () => Object.fromEntries(fs.readFileSync(ini, "utf8").split(/\r?\n/).filter(Boolean)
  .map((l) => [l.slice(0, l.indexOf("=")), l.slice(l.indexOf("=") + 1)]));

let ws, seq = 0;
const pending = new Map();
const send = (method, params = {}) => new Promise((resolve, reject) => {
  const id = ++seq;
  pending.set(id, { resolve, reject });
  ws.send(JSON.stringify({ id, method, params }));
});
const js = async (expr) => {
  const r = await send("Runtime.evaluate", { expression: `(async () => { ${expr} })()`, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
  return r.result.value;
};
const shot = async (name) => {
  const { data } = await send("Page.captureScreenshot", { format: "png" });
  fs.writeFileSync(path.join(dir, `shot-${name}.png`), Buffer.from(data, "base64"));
};
const pick = (hostSel, text) => js(`
  const btn = document.querySelector(${JSON.stringify(hostSel)} + " .select-btn");
  btn.scrollIntoView({ block: "center" });
  await new Promise((r) => setTimeout(r, 250));
  btn.click();
  await new Promise((r) => setTimeout(r, 150));
  const opt = [...document.querySelectorAll(".menu button[data-i]")].find((b) => b.textContent.trim() === ${JSON.stringify(text)});
  if (!opt) throw new Error("no option " + ${JSON.stringify(text)});
  opt.click();
  await new Promise((r) => setTimeout(r, 400));`);
const label = (hostSel) => js(`return document.querySelector(${JSON.stringify(hostSel)} + " .select-btn span").textContent;`);
const on = (id) => js(`return document.querySelector(${JSON.stringify(id)}).getAttribute("aria-checked") === "true";`);
const click = (id) => js(`const e = document.querySelector(${JSON.stringify(id)}); e.scrollIntoView({ block: "center" });
  await new Promise((r) => setTimeout(r, 150)); e.click(); await new Promise((r) => setTimeout(r, 400));`);

// Switch id, ini key, the game's default.
const SWITCHES = [
  ["#vsyncSwitch", "vsync", true],
  ["#shadowSwitch", "shadow_filter_linear", true],
  ["#hudFpsSwitch", "show_fps", true],
  ["#hudPingSwitch", "show_ping", true],
  ["#hudBoxSwitch", "hud_box", false],
  ["#hudDetailsSwitch", "hud_details", false],
  ["#goalCardsSwitch", "goal_cards", true],
];

try {
  let target;
  for (let i = 0; i < 60 && !target; i++) {
    await sleep(500);
    try {
      const list = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
      target = list.find((t) => t.type === "page");
    } catch {}
  }
  if (!target) throw new Error("the launcher's WebView never answered on the debugging port");
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, e) => { ws.onopen = r; ws.onerror = e; });
  ws.onmessage = (m) => {
    const msg = JSON.parse(m.data);
    const p = pending.get(msg.id);
    if (!p) return;
    pending.delete(msg.id);
    msg.error ? p.reject(new Error(msg.error.message)) : p.resolve(msg.result);
  };
  await send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 860, deviceScaleFactor: 1, mobile: false });
  for (let i = 0; i < 40 && !(await js(`return !!document.querySelector("#hudSec") && !document.querySelector("#hudSec").hidden;`)); i++) await sleep(250);

  step("Graphics and On-screen counter sections show",
    await js(`return !document.querySelector("#gfxSec").hidden && !document.querySelector("#hudSec").hidden;`));
  for (const [id, key, def] of SWITCHES) step(`${key} shows its default (${def ? "on" : "off"})`, (await on(id)) === def);
  step("Position shows Top right", (await label("#selHudCorner")) === "Top right");
  await js(`document.querySelector("#gfxSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("1-graphics-light");
  await js(`document.querySelector("#hudSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("2-counter-light");

  for (const [id, key, def] of SWITCHES) {
    await click(id);
    const v = readIni()[key];
    step(`${id} -> ${key}=${def ? 0 : 1}`, v === (def ? "0" : "1"), `got ${v}`);
  }
  const shown = (id) => js(`return document.querySelector(${JSON.stringify(id)}).offsetParent !== null;`);
  step("Graphics engine shows Standard, no note", (await shown("#engineRow")) && (await label("#selEngine")) === "Standard" && !(await shown("#engineFailed")));
  await pick("#selEngine", "New (Beta)");
  step("New (Beta) -> direct_renderer=1", readIni().direct_renderer === "1", `got ${readIni().direct_renderer}`);
  // The game went back to the standard engine (nhl_settings.h SaveDirectRendererFailed).
  const failed = { ...readIni(), direct_renderer: "0", direct_renderer_failed: "1" };
  fs.writeFileSync(ini, Object.entries(failed).map(([k, v]) => `${k}=${v}`).join("\n") + "\n");
  await sleep(3000);
  step("the game's switch back shows: Standard and the note", (await label("#selEngine")) === "Standard" && (await shown("#engineFailed")));
  await js(`document.querySelector("#gfxSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("5-engine-failed");
  await pick("#selEngine", "New (Beta)");
  await sleep(2500);
  step("picking an engine clears the note", readIni().direct_renderer_failed === "0" && !(await shown("#engineFailed")));
  fs.rmSync(compiler);
  await sleep(3000);
  step("no engine choice without the shader compiler", !(await shown("#engineRow")));

  await pick("#selHudCorner", "Bottom left");
  step("Position Bottom left -> hud_corner=2", readIni().hud_corner === "2");
  step("fps_cap kept", readIni().fps_cap === "60");

  // The game (F1 menu) writes the same file: the launcher re-reads it every 2 s.
  const kv = readIni();
  kv.vsync = "1"; kv.hud_corner = "0";
  fs.writeFileSync(ini, Object.entries(kv).map(([k, v]) => `${k}=${v}`).join("\n") + "\n");
  await sleep(3000);
  step("read back the game's edit: V-Sync on, Top left",
    (await on("#vsyncSwitch")) && (await label("#selHudCorner")) === "Top left");
  await js(`document.documentElement.dataset.theme = "dark"; document.querySelector("#hudSec").scrollIntoView({ block: "start" });`);
  await sleep(400);
  await shot("3-counter-dark");
  await js(`document.documentElement.dataset.theme = "light";`);

  // Install page: the Rosters box.
  await js(`document.querySelector('#tabs button[data-page="Install"]').click();`);
  await sleep(600);
  step("no art switch or In use text anywhere",
    await js(`return !document.querySelector("#artSwitch") && !document.querySelector("#rostersInUse") && !document.body.innerText.includes("In use:");`));
  await js(`document.querySelector("#rostersBox")?.scrollIntoView({ block: "center" });`);
  await sleep(300);
  await shot("4-install-rosters");
} catch (e) {
  step("test ran to the end", false, e.message);
} finally {
  try { ws && ws.close(); } catch {}
  app.kill();
}
fs.writeFileSync(path.join(dir, "result.txt"), results.join("\n") + "\n");
const failed = results.some((l) => l.startsWith("FAIL"));
console.log(failed ? `[launcher-graphics] FAILED (${dir}\\result.txt)` : `[launcher-graphics] PASSED (${dir}\\result.txt)`);
process.exit(failed ? 1 : 0);
