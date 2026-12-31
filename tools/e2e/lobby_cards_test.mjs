// E2E: a match's clock, teams and positions on the website's and the launcher's Lobbies pages.
//
//   node tools/e2e/lobby_cards_test.mjs <run dir> [<rinkside-match exe>]
//
// Starts a real match server (matchserver.py, or the Rust one given) on 127.0.0.1 with a fresh
// database, reports games as the Blaze server does (POST /api/server/presence), posts scoreboards as
// the players' games do (POST /api/live with side and position), then opens the server's own website
// and the launcher's page in headless Chrome and reads the cards.
//
// The launcher's page runs without its Rust side: only its Lobbies page is drawn, from the server's
// /api/lobbies answer (what app.rs passes through unchanged).
//
// <run dir> gets lobbies.json, busy.json, site-<width>.png, launcher-<width>.png, the same with "-busy"
// (made-up games of every mode at once, dark theme) and result.txt.
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";

const [dirArg, exe] = process.argv.slice(2);
if (!dirArg) throw new Error("usage: lobby_cards_test.mjs <run dir> [<rinkside-match exe>]");
const dir = path.resolve(dirArg);
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
if (fs.existsSync(dir) && fs.readdirSync(dir).length) throw new Error(`${dir} is not empty`);
fs.mkdirSync(dir, { recursive: true });
const CHROME = process.env.CHROME || "C:/Program Files/Google/Chrome/Application/chrome.exe";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const results = [];
const step = (name, ok, note = "") => {
  results.push(`${ok ? "PASS" : "FAIL"}  ${name}${note ? `  (${note})` : ""}`);
  console.log(results.at(-1));
};
const base = 20000 + Math.floor(Math.random() * 20000);
const PORT = base, TUNNEL = base + 1, CDP = base + 2, UI = base + 3;
const started = [];

const args = ["--db", path.join(dir, "t.db"), "--host", "127.0.0.1", "--http-port", PORT, "--tunnel-port", TUNNEL,
  "--control", `127.0.0.1:${base + 4}`, "--server-key", "rig-key", "--no-discord-bot", "--test-tuning"].map(String);
const log = fs.openSync(path.join(dir, "server.log"), "w");
started.push(exe ? spawn(path.resolve(exe), args, { cwd: repo, stdio: ["ignore", log, log] })
  : spawn("py", [path.join(repo, "online/matchserver/matchserver.py"), ...args], { cwd: repo, stdio: ["ignore", log, log] }));

// `from`: the caller's own loopback address (sign-ups are limited per address).
const call = (method, url, body, headers = {}, from = "127.0.0.1") => new Promise((resolve, reject) => {
  const req = http.request({ host: "127.0.0.1", port: PORT, path: url, method, localAddress: from,
    headers: { "Content-Type": "application/json", ...headers } }, (res) => {
    let text = "";
    res.on("data", (d) => { text += d; });
    res.on("end", () => { let b = null; try { b = JSON.parse(text); } catch {} resolve([res.statusCode, b]); });
  });
  req.on("error", reject);
  req.end(body ? JSON.stringify(body) : undefined);
});

// The launcher's page, with a hook in place of its bridge.
const ui = http.createServer((req, res) => {
  const name = req.url === "/" ? "index.html" : decodeURIComponent(req.url.split("?")[0]).slice(1);
  const file = path.join(repo, "launcher/app/ui", name);
  if (!file.startsWith(path.join(repo, "launcher/app/ui")) || !fs.existsSync(file)) return res.writeHead(404).end();
  let data = fs.readFileSync(file);
  if (name === "app.js") {
    const text = data.toString().replace(/\r\n/g, "\n"), hook = "  if (!bridge) {\n";
    if (text.split(hook).length !== 2) throw new Error("app.js: the no-bridge block moved");
    data = text.replace(hook, `${hook}    window.rigCalls = []; call = (...a) => rigCalls.push(a); window.rigLobbies = (d) => { S = { lobbies: d, signed_in: true, username: "Zed" }; renderLobbies(); };\n`);
  }
  const type = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml" }[path.extname(name)];
  res.writeHead(200, type ? { "Content-Type": type } : {}).end(data);
});

const phone = (where) => where === "site 390";
// What a page shows for each game: its state line, per team the players with their positions, and its size.
const READ = (card, live, team, rosters, abbr) => `[...document.querySelectorAll(${JSON.stringify(card)})].map((c) => {
  const text = (e) => e ? e.textContent.replace(/\\s+/g, " ").trim() : "";
  const lists = [...c.querySelectorAll(${JSON.stringify(rosters)})];
  const teams = [...c.querySelectorAll(${JSON.stringify(team)})].map((r, i) => text(r.querySelector(${JSON.stringify(abbr)})) + ": " +
    (lists[i] ? [...lists[i].children].map((li) => [text(li.querySelector(".pos")), text(li.querySelector("a > span:last-child, :scope > span:last-child"))].filter(Boolean).join(" ")).join(", ") : "-"));
  const b = c.getBoundingClientRect(), last = c.lastElementChild.getBoundingClientRect();
  return { live: text(c.querySelector(${JSON.stringify(live)})), teams, all: text(c), over: c.scrollWidth > c.clientWidth || last.bottom > b.bottom,
    group: c.parentElement.className, size: Math.round(b.width) + "x" + Math.round(b.height),
    buttons: [...c.querySelectorAll(".lb-go, .watch-row")].map((e) => Math.round(b.bottom - e.getBoundingClientRect().bottom))[0] };
})`;
// The cards of each grid that differ in size, or whose buttons sit at another height; "" when they all match.
const uneven = (cards) => [...new Set(cards.map((c) => c.group))].map((group) => {
  const own = cards.filter((c) => c.group === group), of = (key) => [...new Set(own.map((c) => c[key]).filter((v) => v !== undefined))];
  return of("size").length > 1 || of("buttons").length > 1 ? `${group}: ${of("size").join(" ")} / ${of("buttons").join(" ")}` : "";
}).filter(Boolean).join("; ");

let ws, id = 0;
const pending = new Map();
const send = (method, params = {}) => new Promise((resolve, reject) => {
  pending.set(++id, { resolve, reject });
  ws.send(JSON.stringify({ id, method, params }));
});
const js = async (expression) => {
  const r = await send("Runtime.evaluate", { expression, awaitPromise: true, returnByValue: true });
  if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
  return r.result.value;
};
const open = async (url, width, ready) => {
  await send("Emulation.setDeviceMetricsOverride", { width, height: 1000, deviceScaleFactor: 1, mobile: false });
  await send("Page.navigate", { url });
  for (let i = 0; i < 60; i++) {
    await sleep(200);
    if (await js(ready).catch(() => false)) return;
  }
  throw new Error(`${url} never got ready`);
};
const shot = async (name, sel, dark) => {
  if (dark) {
    await js(`document.documentElement.dataset.theme = "dark"`);
    await send("Emulation.setDeviceMetricsOverride", { width: +name.split("-").at(-1), height: 2000, deviceScaleFactor: 1, mobile: false });
  }
  await js(`document.querySelector(${JSON.stringify(sel)}).scrollIntoView({ block: "start", behavior: "instant" })`);
  await sleep(900);
  const { data } = await send("Page.captureScreenshot", { format: "png" });
  fs.writeFileSync(path.join(dir, `${name}.png`), Buffer.from(data, "base64"));
};

try {
  for (let i = 0; i < 60; i++) {
    if (await call("GET", "/api/lobbies").then(([s]) => s === 200, () => false)) break;
    await sleep(250);
  }
  const team = (names) => names.map(([n]) => n);
  // name, position; the last away player runs an older game that says neither.
  const away = [["Night_Owl", "G"], ["Sens_Army", "C"], ["Very_Long_Named", "RD"], ["Habs4Life", "LW"]];
  const home = [["Ice_Dog", "RW"], ["Top_Shelf", "LD"], ["Wrister", "C"]];
  const old = "Old_Version";
  const tokens = {};
  for (const n of [...team(away), ...team(home), old, "Ann", "Bob", "Cyr", "Dee", "Eve", "Fay"]) {
    const [status, b] = await call("POST", "/api/register", { username: n, password: "correct horse" }, {}, `127.0.0.${Object.keys(tokens).length + 2}`);
    if (status !== 200) throw new Error(`register ${n}: ${status} ${JSON.stringify(b)}`);
    tokens[n] = b.token;
  }
  const presence = {
    players: { Ann: "Playing Versus" }, rooms: [], games: [
      { id: "1", mode: "EASHL Club", playing: true, minutes: 31, capacity: 12, players: [...team(away), ...team(home), old],
        join: { ok: true, why: "", access: "public", in_progress: true, watch: true, open: ["H:LW", "A:LD"] },
        clubs: [{ name: "Night Owls", players: team(away) }, { name: "Ice Dogs", players: [...team(home), old] }] },
      { id: "2", mode: "Versus", playing: true, minutes: 20, capacity: 2, players: ["Ann", "Bob"], clubs: null,
        join: { ok: false, why: "only Team Play matches take players", access: "public", in_progress: true, watch: true, open: [] } },
      { id: "3", mode: "Ranked", playing: true, minutes: 9, capacity: 2, players: ["Cyr", "Dee"], clubs: null,
        join: { ok: false, why: "every position is taken", access: "password", in_progress: true, watch: true, open: [] } },
      { id: "4", mode: "Ranked", playing: true, minutes: 9, capacity: 2, players: ["Eve", "Fay"], clubs: null,
        join: { ok: false, why: "the match is ending", access: "public", in_progress: true, watch: false, open: [] } },
    ],
  };
  step("presence taken", (await call("POST", "/api/server/presence", presence, { "X-Server-Key": "rig-key" }))[0] === 200);
  const live = (n, b) => call("POST", "/api/live", b, { Authorization: `Bearer ${tokens[n]}` }).then(([s]) => s);
  const eashl = { away: "NOWL", home: "ICED", away_score: 2, home_score: 3, period: "2nd", clock: "12:34" };
  step("a position that is none is refused", await live("Night_Owl", { ...eashl, side: "away", position: "<b>" }) === 400);
  const posted = [];
  for (const [n, position] of away) posted.push(await live(n, { ...eashl, side: "away", position }));
  for (const [n, position] of home) posted.push(await live(n, { ...eashl, side: "home", position }));
  const versus = { away: "ANA", home: "VAN", away_score: 1, home_score: 0, period: "3rd", clock: "45.3" };
  posted.push(await live("Bob", { ...versus, side: "away" }), await live("Ann", { ...versus, side: "home" }));
  // Only one of these two has a game that says its side.
  posted.push(await live("Dee", { ...versus, away: "TOR", home: "MTL", side: "home" }));
  step("the games' scoreboards taken", posted.every((s) => s === 200), posted.join(","));
  await sleep(1100);  // the listing's cache
  const [, lobbies] = await call("GET", "/api/lobbies");
  fs.writeFileSync(path.join(dir, "lobbies.json"), JSON.stringify(lobbies, null, 1));

  await new Promise((r) => ui.listen(UI, "127.0.0.1", r));
  started.push(spawn(CHROME, ["--headless=new", `--remote-debugging-port=${CDP}`, `--user-data-dir=${path.join(dir, "chrome")}`,
    "--no-first-run", "--disable-gpu", "--force-prefers-reduced-motion", "about:blank"], { stdio: "ignore" }));
  let target;
  for (let i = 0; i < 60 && !target; i++) {
    await sleep(250);
    target = await fetch(`http://127.0.0.1:${CDP}/json`).then((r) => r.json()).then((l) => l.find((t) => t.type === "page")).catch(() => null);
  }
  if (!target) throw new Error("Chrome never answered");
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((r, e) => { ws.onopen = r; ws.onerror = e; });
  ws.onmessage = (m) => {
    const msg = JSON.parse(m.data), p = pending.get(msg.id);
    if (!p) return;
    pending.delete(msg.id);
    msg.error ? p.reject(new Error(msg.error.message)) : p.resolve(msg.result);
  };

  const check = (where, cards) => {
    const by = (re) => cards.find((c) => re.test(c.all));
    const club = by(/Night_Owl/), vs = by(/Ann/), half = by(/Cyr/), none = by(/Eve/);
    step(`${where}: the club game shows the time left`, club?.live === "2nd · 12:34 left", club?.live);
    step(`${where}: its players and open positions under their team, in line order`, JSON.stringify(club?.teams) === JSON.stringify([
      "NOWL: LW Habs4Life, C Sens_Army, LD Open, RD Very_Long_Named, G Night_Owl", "ICED: LW Open, C Wrister, RW Ice_Dog, LD Top_Shelf"]), club?.teams.join(" | "));
    step(`${where}: the club's own names`, /Night Owls/.test(club?.all) && /Ice Dogs/.test(club?.all));
    step(`${where}: a player whose game says no side is listed apart`, new RegExp(`Team not known yet.*${old}`).test(club?.all));
    step(`${where}: a last minute clock`, vs?.live === "3rd · 45.3 s left", vs?.live);
    step(`${where}: Versus players under their teams, no positions`, JSON.stringify(vs?.teams) === JSON.stringify(["ANA: Bob", "VAN: Ann"]), vs?.teams.join(" | "));
    step(`${where}: without a scoreboard, when it started`, none?.live === "Started 9 min ago" && /Eve.*Fay/.test(none.all), none?.live);
    step(`${where}: one of two players says a side, the other has the other team`, JSON.stringify(half?.teams) === JSON.stringify(["TOR: Cyr", "MTL: Dee"]) && !/not known/.test(half.all), half?.teams.join(" | "));
    step(`${where}: the cards of a grid are all the same size`, phone(where) || uneven(cards) === "", phone(where) ? "one column, own heights" : uneven(cards) || cards.map((c) => c.size).join(","));
    step(`${where}: nothing runs out of a card`, cards.every((c) => !c.over));
  };
  // A busy evening: every mode at once, full and nearly empty lobbies, long names, many goals.
  const LINE = ["LW", "C", "RW", "LD", "RD", "G"];
  const someone = (n, position) => ({ username: n, avatar: null, position: position || null });
  const side = (tag, n) => LINE.slice(0, n).map((p, i) => someone(["user_1", "user_2", "WWWWWWWWWWWWWWWW", "user_4", "user_5", "user_6"][i] + tag, p));
  const join = (more) => ({ ok: false, why: "it's a one-on-one game", access: "public", in_progress: true, watch: true, open: [], waiting: 0, spectators: [], ...more });
  const goal = (i) => ({ type: "goal", team: i % 2 ? "home" : "away", period: "1st", clock: `1${i}:00`, away_score: i, home_score: 1 });
  const game = (id, mode, away, home, more) => ({ id, mode, playing: true, minutes: 9, capacity: mode.startsWith("EASHL") ? 12 : 2, players: [...away, ...home], clubs: null,
    sides: { away, home }, score: { away: "VAN", home: "BUF", away_score: 2, home_score: 0, period: "1st", clock: "12:30" }, watchable: true, watchers: [], join: join(),
    quality: { players: [...away.map(() => ({ team: "away", grade: "good" })), ...home.map((_, i) => ({ team: "home", grade: i ? "good" : "poor" }))] }, ...more });
  const busy = { queues: [], players: [], rooms: [], games: [
    game("10", "Versus", [someone("user_11")], [someone("user_12")], { watchable: false, join: join({ why: "only its GM Connected league plays in it" }), events: [1, 2, 3, 4, 5, 6, 7, 8, 9].map(goal) }),
    game("11", "EASHL Drop-In (5v5)", side("a", 6), side("b", 6), { join: join({ why: "every position is taken" }), watchers: ["x", "y"], events: [1, 2, 3, 4, 5].map(goal) }),
    game("12", "Versus", [someone("user_13")], [someone("user_14")], { join: join({ access: "friends" }), events: [goal(1)] }),
    game("13", "HUT", [someone("user_15")], [someone("user_16")]),
    game("14", "EASHL Drop-In (3v3)", [someone("user_17")], [], { playing: false, score: null, sides: null, quality: null, watchable: false, join: join({ ok: true, why: "", in_progress: false, watch: false }) }),
    game("15", "EASHL Drop-In (3v3)", side("a", 2), side("b", 1), { join: join({ ok: true, why: "", access: "password", open: ["A:RW", "H:C", "H:G"] }) }),
    game("16", "Ranked", [someone("WWWWWWWWWWWWWWWW")], [someone("WWWWWWWWWWWWWWWx")], { score: null, sides: null }),
  ] };
  fs.writeFileSync(path.join(dir, "busy.json"), JSON.stringify(busy, null, 1));
  const checkBusy = (where, cards) => {
    step(`${where}, busy: every game has a card, team games apart from one-on-ones`, cards.length === 7 && new Set(cards.map((c) => c.group)).size === 2, cards.map((c) => c.group).join(","));
    step(`${where}, busy: the cards of a grid are all the same size`, phone(where) || uneven(cards) === "", phone(where) ? "one column, own heights" : uneven(cards) || cards.map((c) => c.size).join(","));
    step(`${where}, busy: nothing runs out of a card`, cards.every((c) => !c.over));
    step(`${where}, busy: a lobby shows its open spots`, (cards.find((c) => /user_17/.test(c.all)).all.match(/Open/g) || []).length === 11);
  };
  for (const width of [1280, 390]) {
    await open(`http://127.0.0.1:${PORT}/`, width, `document.querySelectorAll("#games .game").length === 4`);
    check(`site ${width}`, await js(READ("#games .game", ".live", ".b-team", ".rosters .people", ".abbr")));
    await shot(`site-${width}`, "#games");
    await js(`(() => { const real = window.fetch; window.fetch = (u, o) => String(u).includes("/api/lobbies") ? Promise.resolve(new Response(${JSON.stringify(JSON.stringify(busy))}, { headers: { "Content-Type": "application/json" } })) : real(u, o);
      document.dispatchEvent(new Event("visibilitychange")); })()`);
    await sleep(700);
    checkBusy(`site ${width}`, await js(READ("#games .game", ".live", ".b-team", ".rosters .people", ".abbr")));
    await shot(`site-busy-${width}`, "#games", true);
  }
  for (const width of [1280, 820]) {
    await open(`http://127.0.0.1:${UI}/`, width, `typeof window.rigLobbies === "function"`);
    await js(`rigLobbies(${JSON.stringify(lobbies)});
      for (let e = document.querySelector("#lbGames"); e && e !== document.body; e = e.parentElement) {
        e.hidden = false; for (const s of e.parentElement.children) if (s !== e && e.parentElement !== document.body && s.matches("section, .page")) s.hidden = true; }`);
    check(`launcher ${width}`, await js(READ("#lbGames .lb-card", ".lb-live", ".lb-team", ".lb-rosters .lb-people", "b")));
    // Join and Spectate: which buttons each game has, and what they ask of the launcher.
    const buttons = await js(`[...document.querySelectorAll("#lbGames .lb-card")].map((c) => [...c.querySelectorAll(".lb-go .btn")].map((b) => b.textContent).join("+") || "none").join(", ")`);
    step(`launcher ${width}: Join and Spectate where each works`, buttons === "Join match+Spectate, Spectate, Spectate, none", buttons);
    const calls = await js(`(() => {
      rigCalls.length = 0;
      const set = (sel, v) => { const e = document.querySelector(sel); e.value = v; e.dispatchEvent(new Event("input", { bubbles: true })); };
      set('[data-join-team="1"]', "A"); set('[data-join-seat="1"]', "LD"); set('[data-join-pass="3"]', "secret");
      document.querySelector('[data-join="1"]').click(); document.querySelector('[data-watch="1"]').click();
      document.querySelector('[data-watch="2"]').click(); document.querySelector('[data-watch="3"]').click();
      return JSON.stringify(rigCalls); })()`);
    step(`launcher ${width}: each button asks for its game`, calls === JSON.stringify([
      ["join_game", { game: "1", seat: "A:LD", password: "" }], ["watch_game", { game: "1", password: "" }],
      ["watch_game", { game: "2", password: "" }], ["watch_game", { game: "3", password: "secret" }]]), calls);
    await shot(`launcher-${width}`, "#lbGames");
    await js(`rigLobbies(${JSON.stringify(busy)})`);
    checkBusy(`launcher ${width}`, await js(READ("#lbGames .lb-card", ".lb-live", ".lb-team", ".lb-rosters .lb-people", "b")));
    await shot(`launcher-busy-${width}`, "#lbGames", true);
  }
} catch (e) {
  step("the rig ran", false, e.message);
} finally {
  const failed = results.filter((r) => r.startsWith("FAIL")).length;
  results.push(failed ? `FAILED: ${failed}` : "ALL PASS");
  console.log(results.at(-1));
  fs.writeFileSync(path.join(dir, "result.txt"), results.join("\n") + "\n");
  for (const p of started) p.kill();
  process.exit(failed ? 1 : 0);
}
