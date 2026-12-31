// My Team on the website, in real headless Chrome with the mouse, a finger and the keyboard, against the servers
// `rinkside-blaze-harness hutlineup --hold` keeps up. After each move the page is compared with the squad the server has.
//
//   rinkside-blaze-harness hutlineup --match <rinkside-match> --out <dir> --hold 300     (prints the site's address)
//   node tools/e2e/hut_lineup_test.mjs <run dir> <site> [chrome exe]
//
// What could fail: a card dropped on one place landing in another, a drag that ends as a press, a poll drawing over a card in the air, a finger
// that can't scroll the page or can't lift a card, a move the game refuses shown as done, a change made elsewhere not shown, the page
// showing the squad it wished for, somebody else's team offered for change, a line page without its places, a phone's page wider than the phone.
import { spawn } from "node:child_process";
import { mkdirSync, writeFileSync, rmSync } from "node:fs";
import { join, resolve } from "node:path";

const [dirArg, site, chromeArg] = process.argv.slice(2);
if (!site) throw new Error("usage: hut_lineup_test.mjs <run dir> <site> [chrome exe]");
const dir = resolve(dirArg), profile = join(dir, "chrome-profile"), port = 9300 + Math.floor(Math.random() * 600);
mkdirSync(dir, { recursive: true });
const checks = [];
const check = (name, ok, detail = "") => { checks.push({ name, ok: !!ok, detail }); console.log(`${ok ? "ok  " : "FAIL"} ${name}${detail && !ok ? ": " + detail : ""}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const browser = spawn(chromeArg || "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", ["--headless=new", `--remote-debugging-port=${port}`,
  `--user-data-dir=${profile}`, "--no-first-run", "--window-size=1360,1300", "about:blank"], { stdio: "ignore" });
try {
  let target;
  for (let i = 0; i < 60 && !target; i++) {
    await sleep(250);
    target = await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json()).then((l) => l.find((t) => t.type === "page")).catch(() => null);
  }
  if (!target) throw new Error("Chrome's DevTools never came up");
  const ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, j) => { ws.onopen = r; ws.onerror = j; });
  let id = 0;
  const waiting = new Map(), errors = [];
  ws.onmessage = (m) => {
    const d = JSON.parse(m.data);
    if (d.id) { waiting.get(d.id)?.(d); waiting.delete(d.id); }
    if (d.method === "Runtime.exceptionThrown") errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
  };
  const cdp = (method, params = {}) => new Promise((r) => { waiting.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
  const run = async (expression) => {
    const r = (await cdp("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true })).result;
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
    return r.result.value;
  };
  const until = async (expression, n = 60) => { for (let i = 0; i < n; i++) { if (await run(expression)) return true; await sleep(100); } return false; };
  const shot = async (name) => { const r = await cdp("Page.captureScreenshot", { format: "png" }); writeFileSync(join(dir, name + ".png"), Buffer.from(r.result.data, "base64")); };
  const call = (what, body = {}) => fetch(`${site}/api/hut/${what}`, { method: "POST", headers: { "Content-Type": "application/json", Authorization: `Bearer ${session.token}` }, body: JSON.stringify(body) }).then(async (r) => ({ status: r.status, ...(await r.json()) }));
  const session = await fetch(`${site}/api/login`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ username: "other_buyer", password: "hut-site-check-1" }) }).then((r) => r.json());
  const server = () => call("lineup");
  const who = (s, slot) => (s.lines[slot] < 0 ? 0 : s.places[s.lines[slot]]);

  const middle = (sel) => run(`(() => { const e = document.querySelector(${JSON.stringify(sel)}); if (!e) return null; const r = e.getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; })()`);
  const show = async (sel, block = "center") => { await run(`document.querySelector(${JSON.stringify(sel)})?.scrollIntoView({ block: "${block}", behavior: "instant" })`); await sleep(80); };
  const mouse = (type, [x, y], more = {}) => cdp("Input.dispatchMouseEvent", { type, x, y, button: "left", buttons: type === "mouseReleased" ? 0 : 1, clickCount: 1, ...more });
  const press = async (sel) => { await show(sel); const p = await middle(sel); if (!p) throw new Error("nothing at " + sel); await mouse("mousePressed", p); await mouse("mouseReleased", p); await sleep(60); };
  const dragTo = async (from, to, pause = 0) => {
    const a = await middle(from), b = await middle(to);
    if (!a || !b) throw new Error(`no ${a ? to : from}`);
    await mouse("mousePressed", a);
    for (let i = 1; i <= 8; i++) await mouse("mouseMoved", [a[0] + (b[0] - a[0]) * i / 8, a[1] + (b[1] - a[1]) * i / 8]);
    if (pause) await sleep(pause);
    await mouse("mouseReleased", b);
  };
  const settled = () => until(`!document.querySelector(".my-team.asking") && !document.querySelector(".ghost")`);
  const slot = (n) => `.ice-sheet [data-slot="${n}"]`;
  const onPage = (n) => run(`+(document.querySelector('${slot(n)}')?.dataset.from || 0)`);
  /** The page shows what the server has, on this line page. */
  const agrees = async () => { const s = await server(); return run(`[...document.querySelectorAll(".ice-sheet [data-slot]")].every((e) => +(e.dataset.from || 0) === (${JSON.stringify(s.lines)}[+e.dataset.slot] < 0 ? 0 : ${JSON.stringify(s.places)}[${JSON.stringify(s.lines)}[+e.dataset.slot]]))`); };
  const page = async (n) => { await run(`(() => { const s = document.querySelector("[data-page]"); s.value = "${n}"; s.dispatchEvent(new Event("change", { bubbles: true })); })()`); await sleep(60); };
  const said = () => run(`document.querySelector(".mt-said")?.innerText || ""`);
  // The site takes 20 actions in 10 s from a player.
  const rest = () => sleep(10200);

  await cdp("Runtime.enable"); await cdp("Page.enable");
  await cdp("Page.navigate", { url: site + "/hut/team/other_buyer" });
  await until(`document.querySelectorAll("#lineup .tile").length > 0`);
  check("not signed in: the lineup to look at, nothing to change", await run(`!document.querySelector(".my-team") && !!document.querySelector("#lineup .tile")`));
  await run(`localStorage.setItem("rs-session", ${JSON.stringify(JSON.stringify({ username: session.username, token: session.token }))})`);
  let best = await call("dress", { op: "best", v: (await server()).v });
  await cdp("Page.navigate", { url: site + "/hut/team/game_seller" });
  await until(`document.querySelectorAll("#view .tile").length > 0`);
  check("another player's team can't be changed", !(await run(`!!document.querySelector(".my-team")`)));
  await cdp("Page.navigate", { url: site + "/hut/team/other_buyer" });
  check("my team is on the ice", await until(`document.querySelectorAll(".ice-sheet .spot[data-from]").length === 7`) && await agrees(), await run(`document.querySelector("#view").innerText.slice(0, 200)`));
  await until(`document.querySelectorAll(".ice-sheet .photo").length > 3`); await sleep(900);
  await show("#lineup", "start"); await shot("my-team-line1");
  const panel = (await run(`document.querySelector(".mt-team").innerText`)).replace(/\s+/g, " ");
  check("the panel has the server's salary, chemistry and ratings", [best.salary.toLocaleString("en-US"), best.chemistry, best.line_chemistry[0], best.offence, best.defence, best.goalies].every((x) => panel.includes(String(x))), panel);

  // ---- the mouse ----
  let s = await server(), a = who(s, 0), b = who(s, 1);
  await show(".ice-sheet"); await dragTo(slot(0), slot(1)); await settled();
  s = await server();
  check("drag: two forwards change places", who(s, 0) === b && who(s, 1) === a && await agrees(), await said());
  await run(`document.querySelector('[data-pos="F"]').click()`); await sleep(60);
  let out = await run(`+document.querySelector(".tray [data-from]").dataset.from`), was = who(s, 0);
  await show(".mt-part[data-out]"); await dragTo(".tray [data-from]", '.dock [data-place="20"]'); await settled();
  s = await server();
  check("drag: a card of the collection becomes the reserve", s.places[20] === out, await said());
  await show("#lineup", "start"); await dragTo('.dock [data-place="20"]', slot(2)); await settled();
  s = await server();
  check("drag: the reserve takes the wing", who(s, 2) === out && await agrees(), await said());
  await show(".ice-sheet");
  const g = who(s, 50); await dragTo(slot(50), slot(0)); await settled();
  let t = await server();
  check("drag: a goalie does not land on a wing, and the page says why", t.v === s.v && /goalie/i.test(await said()), await said());
  await dragTo(slot(1), ".mt-bar"); await settled();
  check("drag: let go beside the ice, nothing changes", (await server()).v === s.v);
  // The page asks again every 8 s: a card in the air stays there.
  const p0 = await middle(slot(3 * 0 + 1)); await mouse("mousePressed", p0); await mouse("mouseMoved", [p0[0] + 40, p0[1] + 40]); await mouse("mouseMoved", [p0[0] + 60, p0[1] + 60]);
  await shot("dragging"); await sleep(9000);
  check("drag: still in the air after the page asked the server again", await run(`!!document.querySelector(".ghost")`));
  await cdp("Input.dispatchKeyEvent", { type: "keyDown", key: "Escape", code: "Escape", windowsVirtualKeyCode: 27 });
  check("drag: Escape puts it back", !(await run(`!!document.querySelector(".ghost")`)) && (await server()).v === s.v);
  await mouse("mouseReleased", p0); await sleep(100);
  out = who(s, 0); await show(".mt-part[data-out]", "end");
  await dragTo('.dock [data-place="21"]', ".tray"); await settled();
  t = await server();
  check("drag: a reserve back to the collection", t.places[21] === 0 && await run(`!document.querySelector('.dock [data-place="21"]').dataset.from`), await said());

  // ---- pressing ----
  await rest(); s = await server();
  await press(slot(12)); const info = await run(`document.querySelector(".mt-info").innerText`);
  check("press: the player's ratings, salary and contracts", /SKT/.test(info) && /Salary/.test(info) && /contract/.test(info), info);
  await press('[data-act="move"]'); await press(slot(13)); await settled();
  t = await server();
  check("press: Move or swap, then the other defenseman", who(t, 12) === who(s, 13) && who(t, 13) === who(s, 12) && await agrees(), await said());
  s = t; await press(slot(1)); const gone = who(s, 1), place = s.lines[1]; await press('[data-act="out"]'); await settled();
  t = await server();
  check("press: removed, his place empty on every page, and the page says the game won't start", t.places[place] === 0 && !t.lines.includes(place) && await onPage(1) === 0 && /1 player short/.test(await run(`document.querySelector(".mt-note.bad")?.innerText || ""`)), await said());
  await shot("one-short");
  await press(slot(1)); const offered = await run(`+document.querySelector(".tray [data-from]").dataset.from`);
  check("press: an empty place asks for its position", await run(`document.querySelector('.tray-pos [aria-pressed="true"]').innerText`) === "C");
  await press(".tray [data-from]"); await settled();
  t = await server();
  check("press: the card pressed fills the place and the special teams", who(t, 1) === offered && t.lines.every((l) => l >= 0) && await agrees(), await said());
  s = t; was = who(s, 0); await press(slot(0)); await press('[data-act="replace"]'); const next = await run(`+document.querySelector(".tray [data-from]").dataset.from`); await press(".tray [data-from]"); await settled();
  t = await server();
  check("press: Replace from collection", who(t, 0) === next && !t.places.includes(was) && await agrees(), await said());
  await press(slot(0)); await press('[data-act="see"]');
  check("press: the card itself, to sell it", await until(`document.querySelector("#sheet").open`)); await run(`document.querySelector("#sheet").close()`);

  // ---- the keyboard ----
  await rest(); s = await server();
  const key = async (k, code, vk, text) => { await cdp("Input.dispatchKeyEvent", { type: "keyDown", key: k, code, windowsVirtualKeyCode: vk, text }); await cdp("Input.dispatchKeyEvent", { type: "keyUp", key: k, code, windowsVirtualKeyCode: vk }); await sleep(80); };
  const enter = async (sel) => { await run(`document.querySelector(${JSON.stringify(sel)}).focus()`); await key("Enter", "Enter", 13, "\r"); };
  await enter(slot(0)); await enter('[data-act="move"]'); await enter(slot(2)); await settled();
  t = await server();
  check("keyboard: Enter on a card, on Move, on where it goes", who(t, 0) === who(s, 2) && who(t, 2) === who(s, 0), await said());
  await run(`document.querySelector("[data-find]").focus()`);
  for (const ch of "zz") await cdp("Input.dispatchKeyEvent", { type: "keyDown", key: ch, text: ch });
  await sleep(9000);
  check("search: what is typed stays while the page asks again", await run(`document.querySelector("[data-find]").value === "zz" && document.activeElement === document.querySelector("[data-find]")`));
  await run(`(() => { const f = document.querySelector("[data-find]"); f.value = ""; f.dispatchEvent(new Event("input", { bubbles: true })); })()`);

  // ---- every page of lines ----
  const sizes = [7, 7, 7, 7, 5, 5, 4, 4, 4, 4, 3, 3, 5, 2, 1], drawn = [];
  for (let i = 0; i < sizes.length; i++) { await page(i); drawn.push(await run(`document.querySelectorAll(".ice-sheet .spot").length`)); if (i < 14 && !(await agrees())) drawn[i] = "wrong"; if ([3, 4, 12, 14].includes(i)) { await show("#lineup", "start"); await sleep(400); await shot(`page-${i}`); } await sleep(400); }
  check("pages: lines 1 to 4, special teams, shootout, extra attackers, coach", JSON.stringify(drawn) === JSON.stringify(sizes), JSON.stringify(drawn));
  await rest(); s = await server();
  await page(14); await press(".tray [data-from]"); const hire = await run(`+document.querySelector(".tray .picked")?.dataset.from`); await press('[data-act="hire"]'); await settled();
  t = await server(); check("coach: hired", t.coach === hire && hire > 0, await said());
  await page(4); await show(".ice-sheet"); s = t;
  const wing = who(s, 18), centre = who(s, 19); await dragTo(slot(18), slot(19)); await settled(); t = await server();
  check("power play: a drag changes that line only", who(t, 18) === centre && who(t, 19) === wing && JSON.stringify(t.lines.slice(0, 18)) === JSON.stringify(s.lines.slice(0, 18)), await said());

  // ---- a change made elsewhere ----
  await page(0); s = await server();
  await call("dress", { op: "swap", a: 0, b: 3, v: s.v });
  await show(".ice-sheet"); await dragTo(slot(1), slot(2)); await settled();
  t = await server();
  check("elsewhere: a drag on an old lineup changes nothing, and the new one is shown", who(t, 0) === who(s, 3) && who(t, 1) === who(s, 1) && /changed/.test(await said()) && await agrees(), await said());
  await call("dress", { op: "swap", a: 0, b: 3, v: t.v }); await sleep(8600);
  check("elsewhere: shown by itself within a few seconds", await agrees());

  // ---- Equip Best Team ----
  await rest();
  await press('[data-act="best"]'); const asks = await run(`document.querySelector('[data-act="best"]').innerText`), before = await server();
  await press('[data-act="best"]'); await settled(); t = await server();
  check("Equip Best Team: asks once, then the best lineup", /Yes/.test(asks) && t.v !== before.v && t.places.every((x) => x) && t.star >= before.star && await agrees(), asks);

  // ---- a finger, on a phone ----
  await rest();
  await cdp("Emulation.setDeviceMetricsOverride", { width: 390, height: 844, deviceScaleFactor: 2, mobile: true }); await cdp("Emulation.setTouchEmulationEnabled", { enabled: true }); await sleep(300);
  check("phone: no wider than the screen", await run(`document.documentElement.scrollWidth <= innerWidth`), await run(`document.documentElement.scrollWidth + " in " + innerWidth`));
  await show("#lineup", "start"); await sleep(300); await shot("phone");
  const touch = (type, p) => cdp("Input.dispatchTouchEvent", { type, touchPoints: p ? [{ x: p[0], y: p[1] }] : [] });
  s = t; await show(".ice-sheet"); let from = await middle(slot(0)), to = await middle(slot(2));
  await touch("touchStart", from); await sleep(320); for (let i = 1; i <= 6; i++) await touch("touchMove", [from[0] + (to[0] - from[0]) * i / 6, from[1] + (to[1] - from[1]) * i / 6]); await touch("touchEnd"); await settled();
  t = await server(); check("phone: held a moment, a card is dragged", who(t, 0) === who(s, 2) && who(t, 2) === who(s, 0), await said());
  s = t; from = await middle(slot(1)); const top = await run("scrollY");
  await touch("touchStart", from); for (let i = 1; i <= 8; i++) { await touch("touchMove", [from[0], from[1] - 30 * i]); await sleep(16); } await touch("touchEnd"); await sleep(500);
  check("phone: a finger that moves at once scrolls the page", await run("scrollY") > top + 60 && (await server()).v === s.v, `${top} ${await run("scrollY")}`);
  await cdp("Emulation.clearDeviceMetricsOverride");
  check("no script errors", errors.length === 0, errors.join(" | "));
  ws.close();
} catch (e) { check("the test ran to its end", false, e.stack); }
browser.kill();
await sleep(500);
try { rmSync(profile, { recursive: true, force: true }); } catch {}
const failed = checks.filter((c) => !c.ok).length;
writeFileSync(join(dir, "result.json"), JSON.stringify({ passed: checks.length - failed, failed, checks }, null, 1));
console.log(`${checks.length - failed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
