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
// was saved, and Restore defaults writes the defaults back. Also the Controller layout
// picture (art, click-to-press captions), the Custom layout's button mapping under the
// layout row, click-to-map from the pad, and live pad input (simulated standard-mapped and
// PowerA raw-layout pads through navigator.getGamepads).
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
  const gap = await js(`
    const row = document.querySelector(".pad-layout-row");
    const txt = row.querySelector(".txt"), title = txt.querySelector("b");
    const art = document.querySelector("#padLayoutArt svg");
    const r = row.getBoundingClientRect(), t = txt.getBoundingClientRect(), b = title.getBoundingClientRect();
    const a = art ? art.getBoundingClientRect() : null;
    return { rowH: Math.round(r.height), hasSubtext: !!txt.querySelector("small"),
      titleToDivider: Math.round(r.bottom - b.bottom),
      artRightOfText: !!a && a.left >= t.right && a.right <= r.right && a.width >= 140 };`);
  step("Controller layout row: the picture replaces the subtext and sits beside the title with room to spare",
    gap.rowH >= 110 && !gap.hasSubtext && gap.titleToDivider >= 24 && gap.artRightOfText, JSON.stringify(gap));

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
  step("layout starts Auto", (await label("#padLayout")) === "Auto");
  for (let i = 0; i < 20 && !(await js(`return !!document.querySelector("#padLayoutArt svg");`)); i++) await sleep(100);
  // The pad picture: the selected layout's controller art (Xbox, PlayStation or Switch)
  // with its data-key buttons, and for Custom the remap's output labels.
  const PAD_KEYS = "bottom,dpad,lb,left,ls,rb,right,rs,top";
  const art = () => js(`
    const box = document.querySelector("#padLayoutArt"), s = box && box.querySelector("svg");
    return s ? { layout: box.dataset.layout, art: box.dataset.art, label: s.getAttribute("aria-label"),
      keys: [...s.querySelectorAll("[data-key]")].map((e) => e.dataset.key).sort().join(","),
      text: [...s.querySelectorAll("text")].map((t) => t.textContent).join(""),
      marks: s.querySelectorAll(".pad-mark").length } : null;`);
  const autoArt = await art();
  step("Auto picture: the game's own detection (Xbox art unless a Sony pad is connected)",
    !!autoArt && autoArt.layout === "auto" && autoArt.keys === PAD_KEYS &&
    ((autoArt.art === "xbox" && /^Auto \(Xbox art\)/.test(autoArt.label) && /A bottom/.test(autoArt.label) && /B right/.test(autoArt.label)) ||
     (autoArt.art === "playstation" && /^Auto \(PlayStation pad\)/.test(autoArt.label) && /cross bottom/.test(autoArt.label))), JSON.stringify(autoArt));
  await pick("#padLayout", "Switch");
  kv = readIni();
  step("Switch layout -> pad_layout=switch, no pad_remap (the input stays positional)",
    kv.pad_layout === "switch" && (kv.pad_remap ?? "") === "", JSON.stringify(kv));
  step("Switch layout leaves the remap at Default and A -> A",
    (await label("#padRemapPreset")) === "Default" &&
    (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[0].textContent;`)) === "A");
  const switchArt = await art();
  step("Switch picture: A right, B bottom, X top, Y left",
    !!switchArt && switchArt.layout === "switch" && switchArt.art === "switch" && switchArt.keys === PAD_KEYS &&
    /A right/.test(switchArt.label) && /B bottom/.test(switchArt.label) &&
    /X top/.test(switchArt.label) && /Y left/.test(switchArt.label), JSON.stringify(switchArt));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("1b-layout-switch");
  // Clicking a button on the pad picture presses it and says what it does in the game.
  const clickAt = async (sel) => {
    const pt = await js(`const el = document.querySelector(${JSON.stringify(sel)}); if (!el) return null;
      const r = el.getBoundingClientRect(); return { x: r.left + r.width / 2, y: r.top + r.height / 2 };`);
    if (!pt) throw new Error("no element " + sel);
    await send("Input.dispatchMouseEvent", { type: "mousePressed", x: pt.x, y: pt.y, button: "left", clickCount: 1 });
    await send("Input.dispatchMouseEvent", { type: "mouseReleased", x: pt.x, y: pt.y, button: "left", clickCount: 1 });
    await sleep(250);
  };
  const pressed = () => js(`return { keys: [...new Set([...document.querySelectorAll("#padLayoutArt .pressed")].map((e) => e.dataset.key))],
    cap: document.querySelector("#padLayoutCap").textContent, on: document.querySelector("#padLayoutCap").classList.contains("on") };`);
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const pressBottom = await pressed();
  step("Switch: clicking the bottom button presses it and reads B -> Select / Continue",
    pressBottom.keys.join() === "bottom" && pressBottom.cap === "B → Select / Continue" && pressBottom.on, JSON.stringify(pressBottom));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("1b-layout-switch-pressed");
  await clickAt('#padLayoutArt g[data-key="right"] .pad-hit');
  const pressRight = await pressed();
  step("Switch: clicking the right button moves the press and reads A -> Back / Cancel",
    pressRight.keys.join() === "right" && pressRight.cap === "A → Back / Cancel", JSON.stringify(pressRight));
  await clickAt('#padLayoutArt g[data-key="right"] .pad-hit');
  const pressOff = await pressed();
  step("clicking the pressed button again releases it",
    pressOff.keys.length === 0 && pressOff.cap === "Click a button" && !pressOff.on, JSON.stringify(pressOff));
  await clickAt('#padLayoutArt [data-key="dpad"]');
  const pressDpad = await pressed();
  step("clicking the D-pad presses it and reads D-pad -> move / navigate",
    pressDpad.keys.join() === "dpad" && pressDpad.cap === "D-pad → move / navigate", JSON.stringify(pressDpad));
  await clickAt('#padLayoutArt [data-key="dpad"]');
  await clickAt('#padLayoutArt [data-key="lb"] .pad-hit');
  const pressSwitchLb = await pressed();
  step("Switch: the left shoulder reads L -> change page",
    pressSwitchLb.keys.join() === "lb" && pressSwitchLb.cap === "L → change page", JSON.stringify(pressSwitchLb));
  await clickAt('#padLayoutArt [data-key="lb"] .pad-hit');
  await pick("#padLayout", "PlayStation");
  kv = readIni();
  step("PlayStation layout -> pad_layout=playstation, pad_remap untouched",
    kv.pad_layout === "playstation" && (kv.pad_remap ?? "") === "", JSON.stringify(kv));
  const psArt = await art();
  step("PlayStation picture: triangle top, circle right, cross bottom, square left",
    !!psArt && psArt.layout === "playstation" && psArt.art === "playstation" && psArt.keys === PAD_KEYS &&
    /triangle top/.test(psArt.label) && /circle right/.test(psArt.label) &&
    /cross bottom/.test(psArt.label) && /square left/.test(psArt.label), JSON.stringify(psArt));
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const pressPs = await pressed();
  step("PlayStation: bottom button reads Cross -> Select / Continue",
    pressPs.keys.join() === "bottom" && pressPs.cap === "Cross → Select / Continue", JSON.stringify(pressPs));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("1c-layout-playstation");
  await pick("#padLayout", "Xbox");
  kv = readIni();
  step("Xbox layout -> pad_layout=xbox, pad_remap untouched",
    kv.pad_layout === "xbox" && (kv.pad_remap ?? "") === "", JSON.stringify(kv));
  const xboxAgain = await art();
  step("Xbox picture returns", !!xboxAgain && xboxAgain.layout === "xbox" && xboxAgain.art === "xbox" && xboxAgain.keys === PAD_KEYS, JSON.stringify(xboxAgain));
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const pressXbox = await pressed();
  step("Xbox: bottom button reads A -> Select / Continue",
    pressXbox.keys.join() === "bottom" && pressXbox.cap === "A → Select / Continue", JSON.stringify(pressXbox));
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  await clickAt('#padLayoutArt [data-key="lb"] .pad-hit');
  const pressXboxLb = await pressed();
  step("Xbox: the left bumper reads LB -> change page",
    pressXboxLb.keys.join() === "lb" && pressXboxLb.cap === "LB → change page", JSON.stringify(pressXboxLb));
  await clickAt('#padLayoutArt [data-key="lb"] .pad-hit');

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

  // Custom layout: the button mapping shows under the Controller layout row (not in the
  // advanced panel); the picture follows the manual pad_remap.
  await pick("#padLayout", "Custom");
  kv = readIni();
  step("Custom layout -> pad_layout=custom, pad_remap kept empty, button mapping shows under the layout row",
    kv.pad_layout === "custom" && (kv.pad_remap ?? "") === "" && !(await js(`return document.querySelector("#padCustomMap").hidden;`)), JSON.stringify(kv));
  await pick("#padRemapPreset", "Flipped bumpers and triggers");
  kv = readIni();
  step("remap preset -> pad_remap with LB/LT and RB/RT swapped, layout stays Custom",
    kv.pad_remap === "A,B,X,Y,LT,RT,LB,RB,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT" && kv.pad_layout === "custom", kv.pad_remap);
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
  step("read back: Default preset, Default remap, A row reads A, layout Auto",
    (await label("#padStickPreset")) === "Default (no change)" && (await label("#padRemapPreset")) === "Default" &&
    (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[0].textContent;`)) === "A" &&
    (await label("#padLayout")) === "Auto");

  // Custom = the button mapping under the Controller layout row: picking it shows the
  // mapping (the advanced panel stays closed) and the picture follows the manual pad_remap.
  await js(`document.querySelector("#controllerOpen").click(); await new Promise((x) => setTimeout(x, 300));`);
  step("panel closed again", await js(`return document.querySelector("#controllerPanel").hidden;`));
  await pick("#padLayout", "Custom");
  kv = readIni();
  step("Custom layout -> pad_layout=custom, pad_remap kept empty, mapping shows under the layout row, panel stays closed",
    kv.pad_layout === "custom" && kv.pad_remap === "" && !(await js(`return document.querySelector("#padCustomMap").hidden;`)) &&
    (await js(`return document.querySelector("#controllerPanel").hidden;`)), JSON.stringify(kv));
  const customArt = await art();
  step("Custom picture with no remap: A bottom, B right, X left, Y top",
    !!customArt && customArt.layout === "custom" && customArt.art === "custom" && customArt.text === "YXBA" &&
    /A bottom/.test(customArt.label) && /B right/.test(customArt.label), JSON.stringify(customArt));
  await pick("#padRemapPreset", "Invert face buttons");
  kv = readIni();
  const customSwap = await art();
  step("Custom + Invert face buttons -> pad_remap swap, picture shows B bottom, A right, Y left, X top",
    kv.pad_layout === "custom" &&
    kv.pad_remap === "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT" &&
    !!customSwap && customSwap.art === "custom" && customSwap.text === "XYAB" && /B bottom/.test(customSwap.label) && /A right/.test(customSwap.label),
    JSON.stringify(kv) + " / " + JSON.stringify(customSwap));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const pressCustom = await pressed();
  step("Custom with the swap remap: bottom button reads B -> Back / Cancel",
    pressCustom.keys.join() === "bottom" && pressCustom.cap === "B → Back / Cancel", JSON.stringify(pressCustom));
  await shot("1d-layout-custom");
  await pick("#padLayout", "Switch");
  kv = readIni();
  step("Switch after Custom keeps the manual remap (layout and remap are orthogonal)",
    kv.pad_layout === "switch" && kv.pad_remap === "B,A,Y,X,LB,RB,LT,RT,L3,R3,BACK,START,DPAD_UP,DPAD_DOWN,DPAD_LEFT,DPAD_RIGHT", JSON.stringify(kv));
  const switchWithRemap = await art();
  step("Switch picture stays the Switch labels with a remap set",
    !!switchWithRemap && switchWithRemap.layout === "switch" && switchWithRemap.art === "switch", JSON.stringify(switchWithRemap));
  step("Switch layout hides the Custom button mapping", await js(`return document.querySelector("#padCustomMap").hidden;`));
  await pick("#padLayout", "Custom");
  step("Custom again shows the button mapping", !(await js(`return document.querySelector("#padCustomMap").hidden;`)));
  await js(`document.querySelector("#padRemapReset").click(); await new Promise((x) => setTimeout(x, 400));`);
  kv = readIni();
  step("Reset remap clears pad_remap only, layout stays Custom",
    kv.pad_layout === "custom" && kv.pad_remap === "" && (await label("#padLayout")) === "Custom", JSON.stringify(kv));
  await pick("#padLayout", "Auto");
  kv = readIni();
  step("Auto after Custom -> pad_layout=auto, remap empty",
    kv.pad_layout === "auto" && kv.pad_remap === "", JSON.stringify(kv));

  // --- Live controller input on the pad picture ---
  // The launcher polls navigator.getGamepads() while Settings > Controller is on screen.
  // Simulate a standard-mapped pad and Carter's PowerA Switch pad (raw HID layout,
  // mapping "") by replacing getGamepads in the page.
  await pick("#padLayout", "Xbox");
  const fakePad = (id, mapping, buttons, axes) => js(`
    window.__pad = { index: 0, id: ${JSON.stringify(id)}, connected: true, mapping: ${JSON.stringify(mapping)}, timestamp: 0,
      buttons: Array.from({ length: ${buttons} }, () => ({ pressed: false, touched: false, value: 0 })), axes: ${JSON.stringify(axes)} };
    navigator.getGamepads = () => [window.__pad];
    await new Promise((r) => setTimeout(r, 250));`);
  const padBtn = (i, on) => js(`const b = window.__pad.buttons[${i}]; b.pressed = ${on}; b.value = ${on} ? 1 : 0; await new Promise((r) => setTimeout(r, 250));`);
  const padAxis = (i, v) => js(`window.__pad.axes[${i}] = ${v}; await new Promise((r) => setTimeout(r, 250));`);
  await fakePad("Xbox 360 Controller (STANDARD GAMEPAD Vendor: 045e Product: 02ea)", "standard", 17, [0, 0, 0, 0]);
  await padBtn(0, true);
  const liveStd = await pressed();
  step("live pad (standard mapping): bottom button lights the picture and reads A -> Select / Continue",
    liveStd.keys.join() === "bottom" && liveStd.cap === "A → Select / Continue" && liveStd.on, JSON.stringify(liveStd));
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("6-live-standard-bottom");
  await padBtn(0, false);
  const liveOff = await pressed();
  step("releasing the pad button clears the light and the caption",
    liveOff.keys.length === 0 && liveOff.cap === "Click a button" && !liveOff.on, JSON.stringify(liveOff));
  await padAxis(0, 0.9);
  const liveStdLs = await pressed();
  step("live pad (standard mapping): left stick deflection lights the left stick",
    liveStdLs.keys.join() === "ls" && liveStdLs.cap === "Left stick → move / skate", JSON.stringify(liveStdLs));
  await padAxis(0, 0);
  await padBtn(12, true);
  const liveStdDpad = await pressed();
  step("live pad (standard mapping): D-pad up lights the D-pad",
    liveStdDpad.keys.join() === "dpad" && liveStdDpad.cap === "D-pad → move / navigate", JSON.stringify(liveStdDpad));
  await padBtn(12, false);

  // Carter's PowerA Switch pad: Chromium reports it with mapping "" and the raw HID order
  // (buttons 0..3 = X, A, B, Y = left, bottom, right, top; 6/7 = LT/RT; axes 2/5 = right
  // stick, 9 = the D-pad hat, 15 = centered).
  await fakePad("Core (Plus) Wired Controller (Vendor: 20d6 Product: a711)", "", 14, [0.004, 0.004, 0.004, 0, 0, 0.004, 0, 0, 0, 3.286]);
  const rawCases = [
    [1, "bottom", "A → Select / Continue", "raw button 1 (bottom)"],
    [0, "left", "X → the game's X", "raw button 0 (left)"],
    [2, "right", "B → Back / Cancel", "raw button 2 (right)"],
    [3, "top", "Y → the game's Y", "raw button 3 (top)"],
    [4, "lb", "LB → change page", "raw button 4 (LB)"],
    [6, "lb", "LT → trigger", "raw button 6 (LT)"],
  ];
  for (const [i, key, cap, name] of rawCases) {
    await padBtn(i, true);
    const p = await pressed();
    step(`PowerA raw layout: ${name} lights ${key} and reads ${cap}`,
      p.keys.join() === key && p.cap === cap && p.on, JSON.stringify(p));
    await padBtn(i, false);
  }
  await padBtn(8, true);
  const rawBack = await pressed();
  step("PowerA raw layout: Back has no picture key but the caption reads Back -> Back button",
    rawBack.keys.length === 0 && rawBack.cap === "Back → Back button" && rawBack.on, JSON.stringify(rawBack));
  await padBtn(8, false);
  await padAxis(0, 0.9);
  const rawLs = await pressed();
  step("PowerA raw layout: left stick deflection lights the left stick",
    rawLs.keys.join() === "ls" && rawLs.cap === "Left stick → move / skate", JSON.stringify(rawLs));
  await padAxis(0, 0.004);
  await padAxis(2, -0.9);
  const rawRs = await pressed();
  step("PowerA raw layout: right stick (axes[2]) deflection lights the right stick",
    rawRs.keys.join() === "rs" && rawRs.cap === "Right stick → stickhandle / aim", JSON.stringify(rawRs));
  await padAxis(2, 0.004);
  await padAxis(9, 0);
  const rawDpad = await pressed();
  step("PowerA raw layout: D-pad hat lights the D-pad",
    rawDpad.keys.join() === "dpad" && rawDpad.cap === "D-pad → move / navigate", JSON.stringify(rawDpad));
  await padAxis(9, 3.286);
  await padBtn(1, true);
  await js(`document.querySelector("#controllerSec").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await shot("6-live-powera-bottom");
  // Click-to-press keeps working alongside live input: the click stays lit when the pad
  // button is released, and the live press takes the caption while it is held.
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const both = await pressed();
  step("live + click: the clicked button and the pad button share the light, the caption follows the pad",
    both.keys.join() === "bottom" && both.cap === "A → Select / Continue", JSON.stringify(both));
  await padBtn(1, false);
  const clickedOnly = await pressed();
  step("live + click: releasing the pad button leaves the clicked button lit",
    clickedOnly.keys.join() === "bottom" && clickedOnly.cap === "A → Select / Continue", JSON.stringify(clickedOnly));
  await clickAt('#padLayoutArt g[data-key="bottom"] .pad-hit');
  const cleared = await pressed();
  step("live + click: clicking the pressed button again releases it",
    cleared.keys.length === 0 && cleared.cap === "Click a button" && !cleared.on, JSON.stringify(cleared));
  await pick("#padLayout", "Switch");
  await padBtn(1, true);
  const rawSwitchBottom = await pressed();
  step("PowerA raw layout on the Switch layout: bottom button reads B -> Select / Continue",
    rawSwitchBottom.keys.join() === "bottom" && rawSwitchBottom.cap === "B → Select / Continue", JSON.stringify(rawSwitchBottom));
  await padBtn(1, false);
  await padBtn(6, true);
  const rawSwitchLt = await pressed();
  step("PowerA raw layout on the Switch layout: LT reads ZL -> trigger",
    rawSwitchLt.keys.join() === "lb" && rawSwitchLt.cap === "ZL → trigger", JSON.stringify(rawSwitchLt));
  await padBtn(6, false);
  await pick("#padLayout", "Auto");
  // Leaving the Settings page clears the live light.
  await padBtn(1, true);
  await js(`document.querySelector('#tabs button[data-page="Play"]').click(); await new Promise((r) => setTimeout(r, 300));`);
  const hidden = await pressed();
  step("leaving Settings clears the live light and caption",
    hidden.keys.length === 0 && hidden.cap === "Click a button" && !hidden.on, JSON.stringify(hidden));
  await js(`document.querySelector('#tabs button[data-page="Settings"]').click(); await new Promise((r) => setTimeout(r, 300));`);
  await padBtn(1, false);

  // Click-to-map: click Map on a remap row, then press a button on the pad; the next new
  // physical button sets that row's output. Escape or clicking elsewhere cancels.
  await pick("#padLayout", "Custom");
  await js(`document.querySelector("#padCustomMap").scrollIntoView({ block: "start" });`);
  await sleep(300);
  await js(`document.querySelector('#padRemaps .pad-map[data-row="0"]').click(); await new Promise((r) => setTimeout(r, 250));`);
  const listening = await js(`return { cap: document.querySelector("#padLayoutCap").textContent,
    btn: document.querySelector('#padRemaps .pad-map[data-row="0"]').textContent,
    on: document.querySelector('#padRemaps .pad-map[data-row="0"]').classList.contains("on") };`);
  step("click-to-map: Map on the A row waits for a pad button",
    listening.cap === "Press a button on your controller…" && listening.btn === "Press…" && listening.on, JSON.stringify(listening));
  await shot("7-click-to-map");
  await padBtn(2, true); // raw button 2 = right = logical B
  await sleep(250);
  await padBtn(2, false);
  kv = readIni();
  step("click-to-map: pressing the pad's right button sets A -> B",
    kv.pad_remap.startsWith("B,") && (await js(`return document.querySelectorAll(".pad-remap .select-btn span")[0].textContent;`)) === "B" &&
    (await js(`return document.querySelector('#padRemaps .pad-map[data-row="0"]').textContent;`)) === "Map", JSON.stringify(kv));
  await js(`document.querySelector('#padRemaps .pad-map[data-row="4"]').click(); await new Promise((r) => setTimeout(r, 250));`);
  await padBtn(6, true); // raw button 6 = LT
  await sleep(250);
  await padBtn(6, false);
  kv = readIni();
  step("click-to-map: pressing LT sets LB -> LT", kv.pad_remap.split(",")[4] === "LT", JSON.stringify(kv));
  await js(`document.querySelector('#padRemaps .pad-map[data-row="0"]').click(); await new Promise((r) => setTimeout(r, 250));`);
  await js(`document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape" })); await new Promise((r) => setTimeout(r, 250));`);
  const cancelled = await js(`return { btn: document.querySelector('#padRemaps .pad-map[data-row="0"]').textContent,
    cap: document.querySelector("#padLayoutCap").textContent };`);
  step("click-to-map: Escape cancels", cancelled.btn === "Map" && cancelled.cap === "Click a button", JSON.stringify(cancelled));
  await js(`document.querySelector('#padRemaps .pad-map[data-row="0"]').click(); await new Promise((r) => setTimeout(r, 250));`);
  await js(`document.querySelector("#controllerSec h2").click(); await new Promise((r) => setTimeout(r, 250));`);
  step("click-to-map: clicking elsewhere cancels",
    (await js(`return document.querySelector('#padRemaps .pad-map[data-row="0"]').textContent;`)) === "Map");
  await js(`document.querySelector("#padRemapReset").click(); await new Promise((r) => setTimeout(r, 300));`);
  await pick("#padLayout", "Auto");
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
