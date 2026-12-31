// E2E: the launcher's HUT tab, in the real launcher (WebView2 over the DevTools protocol) with its own config folder, against the servers
// `rinkside-blaze-harness hutlineup --hold` keeps up.
//
//   node tools/e2e/launcher_hut_test.mjs <rinkside.exe> <run dir> <site>
//
// What could fail: a blank frame (the scheme, the CSP or the server's framing rule), the page not signed in, the token or the launcher's own
// commands within the page's reach, a POST that loses its body, a drag inside the frame that changes nothing, the theme left behind, the
// page asking the server while another tab is open, a sign-out that leaves the old player's page.
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";

const [exe, dir, site] = process.argv.slice(2);
if (!site) throw new Error("usage: launcher_hut_test.mjs <rinkside.exe> <run dir> <site>");
const cfg = path.resolve(dir, "cfg");
fs.rmSync(dir, { recursive: true, force: true });
fs.mkdirSync(cfg, { recursive: true });
const checks = [];
const check = (name, ok, detail = "") => { checks.push({ name, ok: !!ok }); console.log(`${ok ? "ok  " : "FAIL"} ${name}${detail && !ok ? ": " + detail : ""}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// The site, with what the launcher asked of it written down.
const asked = [];
const proxy = http.createServer(async (req, res) => {
  const body = []; for await (const b of req) body.push(b);
  asked.push({ method: req.method, url: req.url, auth: req.headers.authorization || "", at: Date.now() });
  const headers = { ...req.headers }; delete headers.host; delete headers.connection; delete headers["content-length"]; delete headers["transfer-encoding"];
  try {
    const r = await fetch(site + req.url, { method: req.method, headers, body: req.method === "GET" ? undefined : Buffer.concat(body), redirect: "manual" });
    const out = Object.fromEntries(r.headers); delete out["content-encoding"]; delete out["content-length"]; delete out["transfer-encoding"]; delete out.connection;
    res.writeHead(r.status, out).end(Buffer.from(await r.arrayBuffer()));
  } catch { res.writeHead(502).end(); }
});
await new Promise((r) => proxy.listen(0, "127.0.0.1", r));
const session = await fetch(`${site}/api/login`, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ username: "other_buyer", password: "hut-site-check-1" }) }).then((r) => r.json());
const call = (what, body = {}) => fetch(`${site}/api/hut/${what}`, { method: "POST", headers: { "Content-Type": "application/json", Authorization: `Bearer ${session.token}` }, body: JSON.stringify(body) }).then((r) => r.json());
await call("dress", { op: "best", v: (await call("lineup")).v });
fs.writeFileSync(path.join(cfg, "launcher.json"), JSON.stringify({ server: `http://127.0.0.1:${proxy.address().port}`, token: session.token, username: session.username, auto_update: false, theme: "dark" }));

const port = 9300 + Math.floor(Math.random() * 600);
const app = spawn(exe, [], { stdio: "ignore", env: { ...process.env, RINKSIDE_CONFIG_DIR: cfg, WEBVIEW2_USER_DATA_FOLDER: path.resolve(dir, "webview"), WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: `--remote-debugging-port=${port}` } });
try {
  let target;
  for (let i = 0; i < 60 && !target; i++) { await sleep(500); target = await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json()).then((l) => l.find((t) => t.type === "page")).catch(() => null); }
  if (!target) throw new Error("the launcher's page never answered on the debugging port");
  const errors = [];
  const attach = async (t) => {
    const ws = new WebSocket(t.webSocketDebuggerUrl), pending = new Map();
    await new Promise((r, e) => { ws.onopen = r; ws.onerror = e; });
    ws.onmessage = (m) => {
      const d = JSON.parse(m.data);
      if (d.id) { pending.get(d.id)?.(d.result ?? { error: d.error }); pending.delete(d.id); }
      if (d.method === "Runtime.exceptionThrown") errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
    };
    let seq = 0;
    const send = (method, params = {}) => new Promise((r) => { pending.set(++seq, r); ws.send(JSON.stringify({ id: seq, method, params })); });
    await send("Runtime.enable");
    return { ws, send, id: t.id };
  };
  const main = await attach(target), send = main.send;
  // The framed page is a target of its own, and a new one after each sign-in or sign-out.
  let frame = null;
  const framed = async () => {
    const t = (await fetch(`http://127.0.0.1:${port}/json`).then((r) => r.json())).find((x) => x.type === "iframe" && x.url.startsWith("http://hut.localhost"));
    if (!t) throw new Error("no HUT frame");
    if (frame?.id !== t.id) { frame?.ws.close(); frame = await attach(t); }
    return frame;
  };
  const value = (r) => { if (r.exceptionDetails || r.error) throw new Error(JSON.stringify(r.exceptionDetails?.exception?.description || r.error || r)); return r.result.value; };
  const run = async (expression) => value(await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true }));
  const inside = async (expression) => value(await (await framed()).send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true }));
  const until = async (f, n = 80) => { for (let i = 0; i < n; i++) { if (await f().catch(() => false)) return true; await sleep(150); } return false; };
  const shot = async (name) => fs.writeFileSync(path.join(dir, name + ".png"), Buffer.from((await send("Page.captureScreenshot", { format: "png" })).data, "base64"));
  await until(() => run(`!!document.querySelector("#tabs [data-page=HUT]") && !document.body.classList.contains("booting")`));

  await run(`document.querySelector('#tabs [data-page="HUT"]').click()`);
  check("the tab shows the website's page, signed in", await until(() => inside(`!!document.querySelector("#mine") && !document.querySelector("#mine").hidden`)));
  check("without the website's own bar", await inside(`getComputedStyle(document.querySelector("#nav")).display === "none"`));
  check("in the launcher's theme", await inside(`document.documentElement.dataset.theme === "dark"`));
  await sleep(1500); await shot("leaderboard");
  check("the page has no token", await inside(`!JSON.stringify([window.RS_LAUNCHER, { ...localStorage }]).includes(${JSON.stringify(session.token)})`));
  const reach = await inside(`(async () => { const i = window.__TAURI_INTERNALS__; if (!i) return "none"; try { await Promise.race([i.invoke("snapshot"), new Promise((_, no) => setTimeout(() => no("no answer"), 1500))]); return "ANSWERED"; } catch (e) { return "refused"; } })()`);
  check("a command asked from the page is not answered", reach !== "ANSWERED", reach);
  await inside(`(() => { try { top.location.href = "http://hut.localhost/hut"; } catch {} })()`).catch(() => {}); await sleep(800);
  check("the page can't take the window over", await run(`location.host === "tauri.localhost" && !!document.querySelector("#tabs")`));
  for (const [tab, sel] of [["auctions", "[data-auction], .note"], ["packs", "[data-pack]"]]) {
    await inside(`document.querySelector('[data-tab="${tab}"]').click()`);
    check(`${tab} open in it`, await until(() => inside(`!!document.querySelector("#view ${sel.split(", ").join(", #view ")}")`)));
    await sleep(700); await shot(tab);
  }
  await inside(`document.querySelector("#mine").click()`);
  check("my team is on the ice", await until(() => inside(`document.querySelectorAll(".ice-sheet .spot[data-from]").length === 7`)));
  await sleep(1200); await inside(`document.querySelector("#lineup").scrollIntoView({ block: "start", behavior: "instant" })`); await sleep(400); await shot("my-team");

  // A drag with the mouse, in the window's own coordinates.
  await inside(`document.querySelector(".ice-sheet").scrollIntoView({ block: "center", behavior: "instant" })`); await sleep(200);
  const box = await run(`(() => { const r = document.querySelector(".page.hut iframe").getBoundingClientRect(); return [r.x, r.y]; })()`);
  const at = async (slot) => { const p = await inside(`(() => { const r = document.querySelector('.ice-sheet [data-slot="${slot}"]').getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; })()`); return [p[0] + box[0], p[1] + box[1]]; };
  const mouse = (type, [x, y]) => send("Input.dispatchMouseEvent", { type, x, y, button: "left", buttons: type === "mouseReleased" ? 0 : 1, clickCount: 1 });
  const before = await call("lineup"), a = await at(0), b = await at(1);
  await mouse("mousePressed", a); for (let i = 1; i <= 8; i++) { await mouse("mouseMoved", [a[0] + (b[0] - a[0]) * i / 8, a[1] + (b[1] - a[1]) * i / 8]); await sleep(15); } await mouse("mouseReleased", b);
  const who = (s, slot) => s.places[s.lines[slot]];
  check("a drag changes the lineup on the server", await until(async () => { const s = await call("lineup"); return who(s, 0) === who(before, 1) && who(s, 1) === who(before, 0); }, 20), await inside(`document.querySelector(".mt-said").innerText`));
  await until(() => inside(`!document.querySelector(".my-team.asking")`)); await shot("dragged");
  check("the session goes with what is the player's own, and with nothing else", asked.some((x) => x.url === "/api/hut/dress" && x.auth) && asked.filter((x) => x.url.startsWith("/hut") || (x.method === "GET" && x.url.startsWith("/api/hut/"))).every((x) => !x.auth));

  await run(`document.querySelector('#tabs [data-page="Play"]').click()`); await sleep(1500);
  const left = Date.now(); await sleep(10000);
  const still = asked.filter((x) => x.at > left && x.url.startsWith("/api/hut/"));
  check("nothing is asked for it while another tab is open", still.length === 0, still.map((x) => x.url).join(" "));
  await run(`document.querySelector('#tabs [data-page="HUT"]').click()`);
  check("back on it: where it was, and asking again", await until(async () => asked.some((x) => x.at > left + 10000 && x.url.startsWith("/api/hut/"))) && await inside(`!!document.querySelector(".ice-sheet")`));
  await run(`window.__TAURI__.core.invoke("call", { action: "set_theme", args: { theme: "light" } })`);
  check("the launcher's theme changes it too", await until(() => inside(`document.documentElement.dataset.theme === "light"`), 20));
  await run(`window.__TAURI__.core.invoke("call", { action: "sign_out", args: {} })`); await sleep(1500);
  check("signed out: a page without the player's own", await until(() => inside(`document.querySelector("#mine").hidden && document.querySelector("#account").textContent === "Sign in"`), 40));
  check("no script errors", errors.length === 0, errors.join(" | "));
  main.ws.close(); frame?.ws.close();
} catch (e) { check("the test ran to its end", false, e.stack); }
app.kill(); proxy.close(); proxy.closeAllConnections();
const failed = checks.filter((c) => !c.ok).length;
fs.writeFileSync(path.join(dir, "result.json"), JSON.stringify({ passed: checks.length - failed, failed, checks }, null, 1));
console.log(`${checks.length - failed} passed, ${failed} failed`);
process.exit(failed ? 1 : 0);
