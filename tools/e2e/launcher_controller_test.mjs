// E2E: the launcher's Settings > Controller > Advanced controller settings, driven in the
// real launcher (WebView2 over the DevTools protocol) against a throwaway install folder.
//
//   node tools/e2e/launcher_controller_test.mjs <launcher exe> <run dir>
//
// <run dir> gets cfg\ (RINKSIDE_CONFIG_DIR, offline), install\ (an empty nhllegacy.exe and
// an nhl_enhancements.ini holding fps_cap=60), shot-*.png and result.txt. Checks: the
// section shows, Open shows the panel without writing anything, a stick preset, a remap
// preset, a single remap row, the rumble slider and the extra-controllers switch each write
// exactly the game's keys (src/pad_tuning.h), fps_cap survives, the dropdowns read back what
// was saved, and Restore defaults writes the defaults back.
import { spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";

const [exe, dir] = process.argv.slice(2);
if (!exe || !dir) throw new Error("usage: launcher_controller_test.mjs <launcher exe> <run dir>");
const cfg = path.join(dir, "cfg"), install = path.join(dir, "install");
fs.rmSync(dir, { recursive: true, force: true });
fs.mkdirSync(cfg, { recursive: true });
fs.mkdirSync(install, { recursive: true });
fs.writeFileSync(path.join(install, "nhllegacy.exe"), "");
const ini = path.join(install, "nhl_enhancements.ini");
fs.writeFileSync(ini, "fps_cap=60\n");
fs.writeFileSync(path.join(cfg, "launcher.json"), JSON.stringify({
  install_dir: install, offline: true, auto_update: false, classic_rosters: true, theme: "light",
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
const padKeys = (kv) => Object.keys(kv).filter((k) => k.startsWith("pad_")).sort();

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
// Opens a launcher dropdown and clicks the option with that text, as a player would.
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
  for (let i = 0; i < 40 && !(await js(`return !!document.querySelector("#controllerSec") && !document.querySelector("#controllerSec").hidden;`)); i++) await sleep(250);

  step("Controller section shows on Settings", await js(`return !document.querySelector("#controllerSec").hidden;`));
  step("panel starts closed", await js(`return document.querySelector("#controllerPanel").hidden;`));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("1-closed");

  await js(`document.querySelector("#controllerOpen").click();`);
  await sleep(400);
  step("Open shows the panel", await js(`return !document.querySelector("#controllerPanel").hidden;`));
  step("button now reads Close", (await js(`return document.querySelector("#controllerOpenText").textContent;`)) === "Close");
  step("opening writes nothing", padKeys(readIni()).length === 0, JSON.stringify(readIni()));
  step("defaults shown: Default preset, 1.00x, 0%, 100%, Linear, rumble 100%, LB -> LB",
    (await label("#padStickPreset")) === "Default (no change)" &&
    (await js(`return [padLsSensOut, padRsAntiOut, padRsOuterOut, padRumbleOut].map((e) => e.textContent).join("|");`)) === "1.00x|0%|100%|100%" &&
    (await label("#padRsCurve")) === "Linear" &&
    (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[4].textContent;`)) === "LB");
  await js(`document.querySelector("#controllerPanel").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("2-panel-top-light");

  let kv = readIni();
  step("layout starts Xbox", (await label("#padLayout")) === "Xbox");
  await pick("#padLayout", "Switch");
  kv = readIni();
  step("Switch layout -> pad_layout=switch, pad_remap swaps A/B and X/Y",
    kv.pad_layout === "switch" &&
    kv.pad_remap === "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT", JSON.stringify(kv));
  step("Switch layout shows the Invert face buttons remap preset and A -> B",
    (await label("#padRemapPreset")) === "Invert face buttons" &&
    (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[0].textContent;`)) === "B");
  await pick("#padLayout", "PlayStation");
  kv = readIni();
  step("PlayStation layout -> pad_layout=playstation, pad_remap cleared",
    kv.pad_layout === "playstation" && kv.pad_remap === "", JSON.stringify(kv));
  await pick("#padLayout", "Xbox");
  kv = readIni();
  step("Xbox layout -> pad_layout=xbox, pad_remap cleared",
    kv.pad_layout === "xbox" && kv.pad_remap === "", JSON.stringify(kv));

  await pick("#padStickPreset", "Competitive Deker");
  kv = readIni();
  const deker = { pad_ls_sens: "125", pad_ls_antidz: "10", pad_ls_outer: "90", pad_ls_curve: "0",
    pad_rs_sens: "165", pad_rs_antidz: "18", pad_rs_outer: "82", pad_rs_curve: "1" };
  step("stick preset writes all 8 stick keys", Object.entries(deker).every(([k, v]) => kv[k] === v), JSON.stringify(kv));
  step("fps_cap kept", kv.fps_cap === "60");
  await sleep(2500); // the launcher re-reads the ini every 2 s
  step("read back: preset label, 1.65x, Snappy",
    (await label("#padStickPreset")) === "Competitive Deker" &&
    (await js(`return padRsSensOut.textContent;`)) === "1.65x" && (await label("#padRsCurve")) === "Snappy");

  await pick("#padLsCurve", "S-curve");
  step("left curve -> pad_ls_curve=3, preset shows Custom",
    readIni().pad_ls_curve === "3" && (await label("#padStickPreset")) === "Custom");

  await pick("#padRemapPreset", "Flipped bumpers and triggers");
  kv = readIni();
  step("remap preset -> pad_remap with LB/LT and RB/RT swapped",
    kv.pad_remap === "A,B,X,Y,LT,RT,LB,RB,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT", kv.pad_remap);
  step("LB row reads LT", (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[4].textContent;`)) === "LT");
  await js(`window.__r = document.querySelectorAll(".pad-remap > div")[0]; window.__r.id = "remapA";`);
  await sleep(1000); // past the preset dropdown's 0.9 s hold on what was just picked (app.js)
  await pick("#remapA", "Y");
  step("one row: A -> Y, remap preset shows Custom",
    readIni().pad_remap.startsWith("Y,B,X,Y,LT") && (await label("#padRemapPreset")) === "Custom",
    readIni().pad_remap + " / preset label: " + (await label("#padRemapPreset")));

  // A remap list is taller than the menu, so a player wheels down it: real wheel input over
  // the open menu must scroll it, leave it open, and let the bottom option be picked.
  await sleep(1000);
  await js(`const b = document.querySelector("#remapA .select-btn"); b.scrollIntoView({ block: "center" });
    await new Promise((r) => setTimeout(r, 250)); b.click(); await new Promise((r) => setTimeout(r, 300));`);
  const box = await js(`const m = document.querySelector(".menu:not(.closing)"); if (!m) return null;
    const r = m.getBoundingClientRect(); return { x: r.left + r.width / 2, y: r.top + r.height / 2, overflow: m.scrollHeight > m.clientHeight };`);
  step("remap menu opens and overflows", !!box && box.overflow, JSON.stringify(box));
  const pageY = await js(`return scrollY;`);
  for (let i = 0; i < 6 && box; i++) {
    await send("Input.dispatchMouseEvent", { type: "mouseWheel", x: box.x, y: box.y, deltaX: 0, deltaY: 120 });
    await sleep(120);
  }
  await sleep(300);
  const after = await js(`const m = document.querySelector(".menu:not(.closing)");
    return m ? { top: m.scrollTop, max: m.scrollHeight - m.clientHeight } : null;`);
  step("wheel scrolls the menu to its end and it stays open", !!after && after.top > 0 && after.top >= after.max - 1, JSON.stringify(after));
  step("wheel past the end leaves the page still", (await js(`return scrollY;`)) === pageY);
  await shot("3a-remap-menu-scrolled");
  if (after) {
    const last = await js(`const o = [...document.querySelectorAll(".menu:not(.closing) button[data-i]")].pop();
      const r = o.getBoundingClientRect(); return { x: r.left + r.width / 2, y: r.top + r.height / 2 };`);
    await send("Input.dispatchMouseEvent", { type: "mousePressed", x: last.x, y: last.y, button: "left", clickCount: 1 });
    await send("Input.dispatchMouseEvent", { type: "mouseReleased", x: last.x, y: last.y, button: "left", clickCount: 1 });
    await sleep(400);
  }
  step("bottom option picked: A -> D-pad right", readIni().pad_remap.startsWith("DPAD_RIGHT,B,"), readIni().pad_remap);

  await js(`const r = padRumble; r.scrollIntoView({ block: "center" }); r.value = "40";
    r.dispatchEvent(new Event("input")); r.dispatchEvent(new Event("change"));
    await new Promise((x) => setTimeout(x, 400));`);
  step("rumble slider -> pad_rumble=40, reads 40%", readIni().pad_rumble === "40" &&
    (await js(`return padRumbleOut.textContent;`)) === "40%");
  await js(`padMute.click(); await new Promise((x) => setTimeout(x, 400));`);
  step("extra controllers switch -> pad_mute_p2=1", readIni().pad_mute_p2 === "1");
  await js(`document.querySelector("#padRemaps").scrollIntoView({ block: "center" });`);
  await sleep(300);
  await shot("3-remap-light");
  await js(`document.documentElement.dataset.theme = "dark"; document.querySelector("#controllerPanel").scrollIntoView({ block: "start" });`);
  await sleep(400);
  await shot("4-panel-top-dark");
  await js(`padRumble.scrollIntoView({ block: "center" });`);
  await sleep(300);
  await shot("5-rumble-dark");
  await js(`document.documentElement.dataset.theme = "light";`);

  await js(`padDefaults.scrollIntoView({ block: "center" }); padDefaults.click(); await new Promise((x) => setTimeout(x, 400));`);
  kv = readIni();
  const defaults = { pad_ls_sens: "100", pad_ls_antidz: "0", pad_ls_outer: "100", pad_ls_curve: "0", pad_rs_sens: "100",
    pad_rs_antidz: "0", pad_rs_outer: "100", pad_rs_curve: "0", pad_layout: "", pad_remap: "", pad_rumble: "100", pad_mute_p2: "0" };
  step("Restore defaults writes every key at its default", Object.entries(defaults).every(([k, v]) => kv[k] === v), JSON.stringify(kv));
  await sleep(2500);
  step("read back: Default preset, Default remap, A row reads A, layout Xbox",
    (await label("#padStickPreset")) === "Default (no change)" && (await label("#padRemapPreset")) === "Default" &&
    (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[0].textContent;`)) === "A" &&
    (await label("#padLayout")) === "Xbox");
} catch (e) {
  step("test ran to the end", false, e.message);
} finally {
  try { ws && ws.close(); } catch {}
  app.kill();
}
fs.writeFileSync(path.join(dir, "result.txt"), results.join("\n") + "\n");
const failed = results.some((l) => l.startsWith("FAIL"));
console.log(failed ? `[launcher-controller] FAILED (${dir}\\result.txt)` : `[launcher-controller] PASSED (${dir}\\result.txt)`);
process.exit(failed ? 1 : 0);
