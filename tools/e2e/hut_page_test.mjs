// The website's HUT page and the home page's own tabs, in real headless Chrome over the DevTools protocol, against
// the servers `rinkside-blaze-harness hutsite --hold` keeps up: a pack opened, a bid, a buy-out and a listing with the mouse's own clicks.
//
//   rinkside-blaze-harness hutsite --match <rinkside-match> --out <dir> --hold 600     (prints the site's address)
//   node tools/e2e/hut_page_test.mjs <run dir> <site> [chrome exe]
//
// <run dir>\result.json has every check, *.png the pages in both themes and on a phone's width. Exit 1 on a failure.
import { spawn } from "node:child_process";
import { createServer } from "node:http";
import { mkdirSync, writeFileSync, rmSync } from "node:fs";
import { join, resolve } from "node:path";

const [dirArg, site, chromeArg] = process.argv.slice(2);
if (!site) throw new Error("usage: hut_page_test.mjs <run dir> <site> [chrome exe]");
const dir = resolve(dirArg), profile = join(dir, "chrome-profile"), port = 9300 + Math.floor(Math.random() * 600);
mkdirSync(dir, { recursive: true });
const checks = [];
const check = (name, ok, detail = "") => { checks.push({ name, ok: !!ok, detail }); console.log(`${ok ? "ok  " : "FAIL"} ${name}${detail ? ": " + detail : ""}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const browser = spawn(chromeArg || "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", ["--headless=new", `--remote-debugging-port=${port}`,
  `--user-data-dir=${profile}`, "--no-first-run", "--window-size=1280,900", "about:blank"], { stdio: "ignore" });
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
  const until = async (expression) => { for (let i = 0; i < 60; i++) { if (await run(expression)) return true; await sleep(150); } return false; };
  const shot = async (name, selector, settle = 900) => {
    await run(`document.querySelectorAll(".reveal").forEach((e) => e.classList.add("in")); document.querySelector(${JSON.stringify(selector)}).scrollIntoView({ block: "start", behavior: "instant" })`);
    await sleep(settle);
    const r = await cdp("Page.captureScreenshot", { format: "png" });
    writeFileSync(join(dir, name + ".png"), Buffer.from(r.result.data, "base64"));
  };
  const click = (selector) => run(`(() => { const b = document.querySelector(${JSON.stringify(selector)}); if (!b || b.disabled) return false; b.click(); return true; })()`);
  // A card's popup shows all it has without scrolling: a laptop's window, a low one, a phone.
  const fits = async (name) => {
    for (const [width, height] of [[1280, 720], [1280, 600], [390, 760]]) {
      await cdp("Emulation.setDeviceMetricsOverride", { width, height, deviceScaleFactor: 1, mobile: width < 500 }); await sleep(250);
      const [has, room] = await run(`[document.querySelector("#sheet").scrollHeight, document.querySelector("#sheet").clientHeight]`);
      check(`${name}: no scrolling at ${width} x ${height}`, has <= room, `${has} in ${room}`);
      await shot(`${name.replace(/ /g, "-")}-${width}x${height}`, "#sheet", 200);
    }
    await cdp("Emulation.clearDeviceMetricsOverride"); await sleep(200);
  };
  const text = (selector) => run(`document.querySelector(${JSON.stringify(selector)})?.innerText || ""`);
  const coins = async () => +(await text("#coins")).replace(/\D/g, "");
  const call = (path, token, body) => fetch(`${site}/api/${path}`, { method: "POST", headers: { "Content-Type": "application/json", ...(token ? { Authorization: `Bearer ${token}` } : {}) }, body: JSON.stringify(body) }).then((r) => r.json());
  const login = (username) => call("login", null, { username, password: "hut-site-check-1" });
  await cdp("Runtime.enable"); await cdp("Page.enable");
  // Whatever this PC has set for animations.
  await cdp("Emulation.setEmulatedMedia", { features: [{ name: "prefers-reduced-motion", value: "no-preference" }] });

  // The home page, and a page each for Versus and EASHL.
  const shown = (id) => run(`!!document.querySelector("${id}")?.offsetHeight`);
  await cdp("Page.navigate", { url: site + "/" });
  await until(`document.querySelectorAll("#recent .score small").length > 0`);
  check("home: Versus, EASHL and HUT have their own tabs", /Versus\s+EASHL\s+HUT/.test(await text("#nav")), (await text("#nav")).replace(/\s+/g, " "));
  check("home: the accounts created are at the top", await until(`/^[\\d,]+ accounts created, [\\d,]+ online games played$/.test(document.querySelector("header #totals")?.innerText || "")`), await text("#totals"));
  await run("scrollTo(0, 0)"); await shot("home-top", "header.hero");
  check("home: no leaderboard under Lobbies, only the cards to them", await shown("#lobbies") && !(await shown("#board")) && !(await shown("#pros")) && !(await shown("#clubtable"))
    && await run(`document.querySelectorAll("#lobbies .tops a").length === 3`));
  check("results: HUT and EASHL games in the table", await run(`/HUT/.test(document.querySelector("#recent").innerText) && /EASHL/.test(document.querySelector("#recent").innerText)`), (await text("#recent")).replace(/\s+/g, " "));
  await shot("home-lobbies", "#lobbies"); await shot("home-results", "#results");
  await click('#resultModes [data-v="hut"]');
  check("results: the HUT button shows HUT games only", await run(`document.querySelectorAll("#recent tr").length > 0 && [...document.querySelectorAll("#recent tr")].every((r) => /HUT/.test(r.innerText))`));
  await click('#resultModes [data-v="gmc"]');
  check("results: a mode without games says so", /No GM Connected games yet/.test(await text("#recent")), await text("#recent"));
  await click('.tops a[href="#versus"]');
  check("the Versus card opens the Versus page, at its top", await until(`location.hash === "#versus" && document.querySelector("#board").offsetHeight > 0 && scrollY === 0`) && !(await shown("#lobbies")) && !(await shown("#eashl")));
  await shot("home-versus", "#versus", 1200);
  await click('#nav a[href="#eashl"]');
  check("the EASHL tab shows only EASHL", await until(`document.querySelector("#pros").offsetHeight > 0`) && !(await shown("#versus")) && !(await shown("#lobbies"))
    && await run(`document.querySelector('#nav a[aria-current]').innerText === "EASHL"`));
  await shot("home-eashl", "#eashl");
  await run("history.back()");
  check("Back returns to Versus", await until(`document.querySelector("#board").offsetHeight > 0 && document.querySelector("#eashl").offsetHeight === 0`));
  await click('#nav a[href="#lobbies"]');
  check("the Lobbies tab goes from there to the lobbies", await until(`Math.abs(document.querySelector("#lobbies").getBoundingClientRect().top - 80) < 120`), await run(`document.querySelector("#lobbies").getBoundingClientRect().top + ""`));
  for (const [hash, box] of [["standings", "#board"], ["leaderboard", "#board"], ["clubs", "#clubtable"], ["results", "#recent"]]) {
    await cdp("Page.navigate", { url: "about:blank" }); await cdp("Page.navigate", { url: `${site}/#${hash}` });
    check(`home: a link to #${hash} still lands`, await until(`document.querySelector("${box}")?.offsetHeight > 0`));
  }

  // Signed out.
  await cdp("Page.navigate", { url: site + "/hut" });
  check("leaderboard: every team", await until(`document.querySelectorAll("#view tbody tr").length === 3`), (await text("#view")).slice(0, 200));
  check("the card database is at the top", await run(`(() => { const a = document.querySelector('a[href*="rinkside-hut-db"]'); return !!a && a.getBoundingClientRect().top < 500; })()`));
  check("signed out: no coins, no My team", await run(`document.querySelector("#coins").hidden && document.querySelector("#mine").hidden`));
  check("leaderboard: a column says whose team it is", await run(`(() => { const h = [...document.querySelectorAll("#view thead th")].findIndex((t) => t.innerText === "Player"); return h > 0 && [...document.querySelectorAll("#view tbody tr")].map((r) => r.cells[h].innerText).sort().join() === "game_seller,other_buyer,web_buyer"; })()`));
  check("signed out: the title, no team of one's own", await run(`document.querySelector("#title").offsetHeight > 0 && document.querySelector("#club").hidden`));
  check("leaderboard: 84-1, then 80-8, then the team without an online game", await run(`[...document.querySelectorAll("#view tbody tr")].map((r) => [r.cells[0], r.cells[3], r.cells[4]].map((c) => c.innerText).join(" ")).join()`) === "1 84-1-0 98%,2 80-8-0 90%, Not started –", await text("#view"));
  check("leaderboard: nothing of seasons", !/season|division|PTS/i.test(await text("#view")), await text("#view"));
  check("leaderboard: goals of every online game", await run(`(() => { const h = [...document.querySelectorAll("#view thead th")].findIndex((t) => t.innerText === "Goals"); return [...document.querySelectorAll("#view tbody tr")].find((r) => /web_buyer/.test(r.innerText)).cells[h].innerText; })()`) === "1,205-36");
  await shot("teams-light", "#top");
  await click('[data-tab="auctions"]');
  check("auctions: cards with prices", await until(`document.querySelectorAll("[data-auction]").length > 1`), await text("[data-count]"));
  await click("[data-auction]");
  check("signed out: an auction asks to sign in", await until(`/Sign in/.test(document.querySelector("#sheet").innerText)`));

  // Signed in without a team: everything public, nothing of one's own.
  const none = await login("no_club");
  await run(`localStorage.setItem("rs-session", ${JSON.stringify(JSON.stringify({ token: none.token, username: "no_club" }))})`);
  await cdp("Page.navigate", { url: site + "/hut" });
  await until(`document.querySelectorAll("#view tbody tr").length === 3 && /no_club/.test(document.querySelector("#account").innerText)`); await sleep(1200);
  check("no team: the leaderboard and the database, and nothing for a team", await run(`document.querySelector("#title").offsetHeight > 0 && !!document.querySelector(".database").offsetHeight && ["#club", "#mine", "#coins", "[data-rename]", "[data-pick]"].every((s) => !document.querySelector(s).getClientRects().length)`), await text(".tabs-row"));
  await shot("no-team", "#top");

  // Signed in.
  const me = await login("web_buyer"), other = await login("other_buyer");
  await run(`localStorage.setItem("rs-session", ${JSON.stringify(JSON.stringify({ token: me.token, username: "web_buyer" }))})`);
  await cdp("Page.navigate", { url: site + "/hut/auctions" });
  check("signed in: the coins are shown", await until(`!document.querySelector("#coins").hidden && /\\d/.test(document.querySelector("#coins").innerText)`), await coins());
  const server = async () => (await call("hut/me", me.token, {})).coins;
  check("the coins are the server's", (await coins()) === (await server()));
  check("my team is at the top: name, abbreviation, logo, player", await until(`document.querySelector("#clubName").innerText.length > 4 && document.querySelector("#clubAbbr").innerText.length === 3 && !!document.querySelector("#clubLogo .mark-pic") && /web_buyer/.test(document.querySelector("#clubLine").innerText) && document.querySelector("#club").getBoundingClientRect().top < 250`), (await text("#club")).replace(/\s+/g, " "));
  await until(`document.querySelectorAll("[data-auction]").length > 1`);
  await shot("auctions-light", "#top");

  // The team's name.
  await click("[data-rename]"); await until(`!!document.querySelector("#sheet [data-named]")`);
  const type = (field, value) => run(`(() => { const i = document.querySelector('#sheet [name="${field}"]'); i.value = ${JSON.stringify(value)}; i.dispatchEvent(new Event("input", { bubbles: true })); })()`);
  await type("team", "Seller HC"); await type("abbr", "pgw");
  check("name: shown as it is typed", (await text("[data-name]")) === "Seller HC" && (await text("[data-abbr]")) === "PGW");
  await run(`document.querySelector("#sheet [data-named]").requestSubmit()`);
  check("name: another team's is refused, with the reason", await until(`/Another team/.test(document.querySelector("#sheet .said")?.innerText || "")`), await text("#sheet .said"));
  check("name: what was typed is still there", await run(`document.querySelector('#sheet [name="team"]').value === "Seller HC"`));
  await type("team", "Page Wings"); await sleep(300); await shot("rename-sheet", "#sheet");
  await run(`document.querySelector("#sheet [data-named]").requestSubmit()`);
  check("name: saved, and at the top at once", await until(`!!document.querySelector("#sheet .said.good") && document.querySelector("#clubName").innerText === "Page Wings" && document.querySelector("#clubAbbr").innerText === "PGW"`), await text("#sheet .said"));
  await click("#sheet [data-close]");

  // A bid, and a buy-out that asks twice.
  let had = await coins();
  await click("[data-auction]"); await until(`!!document.querySelector("#sheet [data-bid] button")`);
  await sleep(300); await shot("auction-sheet", "#sheet"); await fits("auction popup");
  await run(`document.querySelector("#sheet [data-bid]").requestSubmit()`);
  check("bid: taken, and said so", await until(`!!document.querySelector("#sheet .said.good")`), await text("#sheet .said"));
  check("bid: the coins go down at once", await until(`+document.querySelector("#coins").innerText.replace(/\\D/g, "") < ${had}`), `${had} -> ${await coins()}`);
  await click("#sheet [data-close]");
  const second = await run(`document.querySelectorAll("[data-auction]")[1].dataset.auction`);
  had = await coins();
  await click(`[data-auction="${second}"]`); await until(`!!document.querySelector("#sheet [data-buy]")`);
  await click("#sheet [data-buy]"); await sleep(700);
  check("buy now: the first press only asks", (await server()) === had, await text("#sheet [data-buy]"));
  await click("#sheet [data-buy]");
  check("buy now: bought", await until(`!!document.querySelector("#sheet .said.good")`), await text("#sheet .said"));
  check("buy now: gone from the auction house", await until(`!document.querySelector('[data-auction="${second}"]')`));
  await click("#sheet [data-close]");

  // A pack.
  await click('[data-tab="packs"]');
  check("packs: the store with the game's pictures", await until(`document.querySelectorAll("[data-pack]").length >= 5 && [...document.querySelectorAll(".pack img")].every((i) => i.complete && i.naturalWidth > 0)`), await text("[data-count]"));
  await shot("packs-light", "#top");
  had = await server();
  await click('[data-pack="60"]'); await until(`!!document.querySelector("#sheet [data-open]")`); await sleep(300); await shot("pack-sheet", "#sheet");
  await run(`(() => { const b = document.querySelector("#sheet [data-open]"); b.click(); b.click(); b.click(); })()`);
  check("pack: opens", await until(`document.querySelector("#stage").open`));
  await sleep(1300); await shot("pack-tearing", "#stage", 0); await sleep(700); await shot("pack-turning", "#stage", 0);
  check("pack: ends with every card shown", await until(`document.querySelector("#stage").classList.contains("over")`) && await run(`document.querySelectorAll("#stage .flip").length > 0`));
  await sleep(700); await shot("pack-open", "#stage");
  check("pack: three presses paid for one", (await server()) === had - 750, `${had} -> ${await server()}`);
  await click("#stage [data-keep-all]");
  check("pack: sent to the collection", await until(`/Sent/.test(document.querySelector("#stage [data-keep-all]").innerText)`), await text("#stage [data-keep-all]"));
  await click("#stage [data-done]");

  // The team, and a listing.
  await run("scrollTo(0, 0)"); await click("#clubCards");
  check("my collection: goes to the cards", await until(`(() => { const c = document.querySelector("#collection"); return !!c && Math.abs(c.getBoundingClientRect().top) < 200; })()`));
  await click("#mine");
  check("my team: lineup and collection", await until(`document.querySelectorAll("#view .part").length === 3 && document.querySelectorAll("#view [data-card]").length > 25`), await text("#view .club-head"));
  const sorted = await run(`fetch("api/hut/club/web_buyer").then((r) => r.json()).then((d) => { const m = new Map(d.cards.map((c) => [c[7], c])); const l = [...document.querySelectorAll("#view .part:last-child [data-card]")].map((b) => m.get(+b.dataset.card)).filter((c) => c[1] <= 5).map((c) => c[2]); return l.length > 5 && l.every((x, i) => !i || l[i - 1] >= x); })`);
  check("my team: best cards first", sorted);
  await shot("team-light", "#view");

  // Its games: under one's own lineup, and right under the record on another's page.
  const parts = () => run(`[...document.querySelectorAll("#view .part")].map((p) => p.id).join()`);
  const rows = () => run(`[...document.querySelectorAll("#games tbody tr")].map((r) => [r.querySelector(".res").innerText, r.querySelector(".result b").innerText, r.querySelector(".result small")?.innerText || "", r.querySelector(".team b").innerText].join(" ")).join(" | ")`);
  check("games: under my lineup", (await parts()) === "lineup,games,collection", await parts());
  check("games: the newest five, with who left early and overtime", /^W 6-0  Ghost Town \| W 0-1 Opponent left .+ \| L 3-1 Left early .+ \| OTL 2-3 Overtime .+ \| – 0-0 Not finished [^|]+$/.test(await rows()), await rows());
  check("games: an opponent whose club is gone has no link", await run(`!document.querySelector("#games tbody tr .team").getAttribute("href")`));
  check("games: when each was played", await run(`[...document.querySelectorAll("#games time")].map((t) => t.innerText).join()`) === "7h ago,14h ago,21h ago,1d ago,1d ago", await run(`[...document.querySelectorAll("#games time")].map((t) => t.innerText).join()`));
  await shot("games-light", "#games");
  await click("#games [data-more-games]");
  check("games: Show more has the rest", await run(`document.querySelectorAll("#games tbody tr").length === 6 && !document.querySelector("#games [data-more-games]")`));
  await click('#games [data-versus="1"]');
  const versus = () => run(`[...document.querySelectorAll("#games tbody tr")].map((r) => [r.cells[2], r.cells[3]].map((c) => c.innerText).join(" ")).join(" | ")`);
  check("games: the record against each opponent, the most played first", (await versus()) === "1-2-1 7-10 | 1-0-0 6-0", await versus());
  await shot("games-opponents", "#games");
  await sleep(9000);
  check("games: still the opponents after the page refreshed itself", (await versus()) === "1-2-1 7-10 | 1-0-0 6-0");
  await run("scrollTo(0, 0)"); await click("#view [data-to-games]"); await sleep(900);
  check("games: the record leads to them", await run(`Math.abs(document.querySelector("#games").getBoundingClientRect().top - 90) < 60`), await run(`document.querySelector("#games").getBoundingClientRect().top + ""`));
  await cdp("Emulation.setDeviceMetricsOverride", { width: 390, height: 760, deviceScaleFactor: 1, mobile: true });
  await shot("games-opponents-phone", "#games"); await click('#games [data-versus=""]'); await shot("games-phone", "#games");
  check("games: no sideways scrolling on a phone", await run(`[document.documentElement, document.querySelector("#games .table-box")].every((e) => e.scrollWidth <= e.clientWidth + 1)`), await run(`document.querySelector("#games .table-box").scrollWidth + " in " + document.querySelector("#games .table-box").clientWidth`));
  await cdp("Emulation.clearDeviceMetricsOverride"); await sleep(200);
  await click("#games tbody tr:nth-child(2) td:last-child");
  check("games: a press on one opens the opponent's team, its games right under its record", await until(`/game_seller$/.test(location.pathname) && document.querySelectorAll("#games tbody tr").length === 5`) && (await parts()) === "games,lineup,collection", await parts());
  check("games: the same games from the other side", /^L 1-0 Left early .+ \| W 1-3 Opponent left .+ \| W 3-2 Overtime /.test(await rows()), await rows());
  await run(`document.documentElement.dataset.theme = "dark"`); await run("scrollTo(0, 0)"); await sleep(300);
  { const r = await cdp("Page.captureScreenshot", { format: "png" }); writeFileSync(join(dir, "games-other-dark.png"), Buffer.from(r.result.data, "base64")); }
  await run(`document.documentElement.dataset.theme = "light"`);
  await cdp("Page.navigate", { url: site + "/hut/team/other_buyer" });
  check("games: a team without any says so", await until(`/No online games yet/.test(document.querySelector("#games")?.innerText || "")`) && await run(`document.querySelector("#view [data-to-games]").hidden`));
  await cdp("Page.navigate", { url: site + "/hut/team/web_buyer" });
  await until(`document.querySelectorAll("#view .part:last-child [data-card]").length > 5`);
  const spare = await run(`fetch("api/hut/club/web_buyer").then((r) => r.json()).then((d) => { const used = new Set(d.squad.players); return d.cards.findIndex((c, i) => !used.has(i) && c[1] <= 5 && c[6] === 0) >= 0 ? d.cards.find((c, i) => !used.has(i) && c[1] <= 5 && c[6] === 0)[7] : 0; })`);
  const scratched = await run(`fetch("api/hut/club/web_buyer").then((r) => r.json()).then((d) => d.cards[d.squad.scratches[0]]?.[7] || 0)`);
  check("my team: a scratched player is marked, and is the one put up for auction next", scratched > 0 && scratched === spare, `${scratched} ${spare}`);
  await run(`document.querySelector('#view [data-kind="players"]')?.click()`);
  for (let i = 0; i < 5 && !(await run(`!!document.querySelector('#view .part:last-child [data-card="${spare}"]')`)); i++) { await click("#view [data-more]"); await sleep(200); }
  await click(`#view .part:last-child [data-card="${spare}"]`); await until(`!!document.querySelector("#sheet [data-sell]")`);
  check("my team: the mark says Scratched", /Scratched/.test(await text(`#view [data-card="${spare}"]`)));
  await fits("card popup");
  await click("#sheet [data-sell]");
  check("sell: a form with a price guide", await until(`!!document.querySelector("#sheet [data-list]")`), (await text("#sheet .fine")));
  await sleep(300); await shot("sell-sheet", "#sheet"); await fits("sell popup");
  await run(`document.querySelector('#sheet [name=start]').value = 200; document.querySelector('#sheet [name=price]').value = 450; document.querySelector('#sheet [data-list] [data-step="1"]').click()`);
  check("sell: + goes up a step", await run(`document.querySelector('#sheet [name=start]').value === "250"`));
  await run(`document.querySelector("#sheet [data-list]").requestSubmit()`);
  check("sell: listed", await until(`!!document.querySelector("#sheet .said.good")`), await text("#sheet .said"));
  await shot("sell-done", "#sheet");
  await click("#sheet [data-close]");
  check("sell: the card says Up for auction", await until(`/Up for auction/.test(document.querySelector('#view [data-card="${spare}"]')?.innerText || "")`));
  await click('[data-tab="auctions"]'); await until(`!!document.querySelector("[data-in=skind]")`);
  await run(`(() => { const s = document.querySelector("[data-in=skind]"); s.value = "mine"; s.dispatchEvent(new Event("input", { bubbles: true })); s.dispatchEvent(new Event("change", { bubbles: true })); })()`);
  check("sell: it is among my auctions", await until(`/Your auction/.test(document.querySelector("#view").innerText)`));

  // From the top of the page to a price in three presses.
  await click("#club [data-pick]");
  check("sell a card: my cards without the lineup and the listed ones", await until(`/Pick a card/.test(document.querySelector("#collection h3")?.innerText || "") && !/Up for auction/.test(document.querySelector("#collection .cards").innerText)`)
    && await run(`fetch("api/hut/club/web_buyer").then((r) => r.json()).then((d) => { const used = new Set(d.squad.players.map((i) => d.cards[i][7])); const l = [...document.querySelectorAll("#collection [data-card]")]; return l.length > 0 && l.every((b) => !used.has(+b.dataset.card)); })`));
  await sleep(500); await shot("sell-pick", "#collection");
  await click("#collection [data-card]");
  check("sell a card: a press on one asks for its price", await until(`!!document.querySelector("#sheet [data-list]") || /using this card/.test(document.querySelector("#sheet").innerText)`), (await text("#sheet .fine")));
  await click("#sheet [data-close]");
  await click('[data-free=""]');
  check("sell a card: all my cards, with the lineup's marked", await until(`/In your lineup/.test(document.querySelector("#collection .cards").innerText)`));
  await shot("sell-all", "#collection");
  await click('[data-free="1"]');
  check("sell a card: only those not in my lineup", await until(`!/In your lineup/.test(document.querySelector("#collection .cards").innerText) && document.querySelectorAll("#collection [data-card]").length > 0`));
  // One popup closed and the next one opened at once: the second still works.
  await run(`(() => { const [a, b] = document.querySelectorAll("#collection [data-card]"); a.click(); document.querySelector("#sheet [data-close]").click(); b.click(); })()`);
  check("popups: one opened right after another closed still works", await until(`document.querySelector("#sheet").open && !!document.querySelector("#sheet [data-list]")`, 6000));
  await click("#sheet [data-close]");

  // From the auction house: to one's own cards, and one quick sold.
  await click('[data-tab="auctions"]'); await until(`!!document.querySelector("[data-list-mine]")`); await sleep(300); await shot("auctions-sell", "#view");
  check("auction house: has a button to sell one's own", await run(`document.querySelector("[data-list-mine]").offsetHeight > 0`));
  await click("[data-list-mine]");
  check("auction house: it opens my cards to pick one", await until(`location.pathname.endsWith("/hut/team/web_buyer") && /Pick a card to sell/.test(document.querySelector("#collection h3")?.innerText || "")`));
  const mineNow = () => run(`fetch("api/hut/club/web_buyer").then((r) => r.json()).then((d) => d.cards.map((c) => c[7]))`);
  const doomed = await run(`+document.querySelector("#collection [data-card]").dataset.card`), purse = await coins();
  await click("#collection [data-card]");
  await until(`!!document.querySelector("#sheet [data-list] [data-quick]")`); await fits("sell popup with quick sell");
  await click("#sheet [data-quick]"); await until(`!!document.querySelector("#sheet [data-quick-yes]")`);
  await fits("quick sell popup"); await shot("quick-sell", "#sheet");
  const paid = await run(`+document.querySelector("#sheet .about b").innerText.replace(/\\D/g, "")`);
  check("quick sell: asks first, with the price", paid > 0 && (await mineNow()).includes(doomed) && (await coins()) === purse, `${paid}`);
  await run(`(() => { const b = document.querySelector("#sheet [data-quick-yes]"); b.click(); b.click(); })()`);
  check("quick sell: sold", await until(`/Sold for/.test(document.querySelector("#sheet .said.good")?.innerText || "")`), await text("#sheet .said"));
  check("quick sell: the coins are in at once, paid once", (await coins()) === purse + paid, `${purse} + ${paid} -> ${await coins()}`);
  await click("#sheet [data-close]");
  check("quick sell: the card is gone here and on the server", !(await mineNow()).includes(doomed) && await until(`!document.querySelector('#collection [data-card="${doomed}"]')`));
  await click("[data-picked]");
  check("sell a card: back to the whole collection", await until(`document.querySelector("#collection h3").innerText === "Collection"`));
  await shot("team-top", "#top");

  // Someone else buys it while this page is just left open.
  const trade = await fetch(`${site}/api/hut/auctions`).then((r) => r.json()).then((d) => d.auctions.find((a) => a.seller === "web_buyer"));
  had = await coins();
  const bought = await call("hut/bid", other.token, { trade: trade.id, credits: trade.buy, buy: true });
  check("live: sold, the coins come in with nothing pressed", await until(`+document.querySelector("#coins").innerText.replace(/\\D/g, "") === ${had + trade.buy}`), `${had} -> ${await coins()} ${JSON.stringify(bought)}`);

  await run(`document.documentElement.dataset.theme = "dark"`);
  await click('[data-tab="teams"]'); await sleep(500); await shot("teams-dark", "#top");
  await click('[data-tab="packs"]'); await sleep(500); await shot("packs-dark", "#top");
  await cdp("Emulation.setDeviceMetricsOverride", { width: 390, height: 844, deviceScaleFactor: 2, mobile: true });
  check("phone: the menu reaches every tab", await run(`document.querySelector(".links").offsetHeight > 0`));
  for (const [tab, name] of [["teams", "Leaderboard"], ["auctions", "Auctions"], ["packs", "Packs"], ["mine", "My team"]]) {
    await click(`[data-tab="${tab}"]`); await sleep(700);
    await shot(`phone-${tab}`, tab === "mine" ? "#view" : tab === "teams" ? "#top" : ".database");
    check(`phone: ${name} does not scroll sideways`, await run(`document.documentElement.scrollWidth <= innerWidth`), await run(`document.documentElement.scrollWidth + " of " + innerWidth`));
  }
  // The results on a phone, with the longest team name there is.
  await cdp("Page.navigate", { url: site + "/#results" });
  await until(`document.querySelectorAll("#recent .score small").length > 0`);
  await run(`document.querySelector("#recent .side").textContent = "Columbus Blue Jackets"`);
  check("phone: a long team name stays clear of the score, in a low row", await run(`(() => { const row = document.querySelector("#recent tr"), r = document.createRange();
    r.selectNodeContents(row.querySelector(".side")); return r.getBoundingClientRect().right <= row.querySelector(".score").getBoundingClientRect().left && row.offsetHeight <= 100; })()`),
    await run(`document.querySelector("#recent tr").offsetHeight + " px"`));
  await shot("phone-results", "#results");
  await cdp("Emulation.clearDeviceMetricsOverride");

  // Under another address's folder, as zamboni.gg/rinkside/ shows the site: only the page's <base> tells it.
  const proxy = createServer(async (q, a) => {
    if (!q.url.startsWith("/rinkside/")) { a.writeHead(404).end(); return; }
    const sent = []; for await (const c of q) sent.push(c);
    const headers = Object.fromEntries(["authorization", "content-type"].filter((h) => q.headers[h]).map((h) => [h, q.headers[h]]));
    const r = await fetch(site + q.url.slice(9), { method: q.method, headers, body: sent.length ? Buffer.concat(sent) : undefined });
    let b = Buffer.from(await r.arrayBuffer());
    // As zamboni.gg does: the page's own `location.pathname` is replaced by the address without the folder.
    const RS = '(typeof __rsPath==="function"?__rsPath():location.pathname)';
    if (/html|javascript/.test(r.headers.get("content-type"))) b = Buffer.from(b.toString().replaceAll("location.pathname", RS).replace('<base href="/">', '<base href="/rinkside/">')
      .replace("<head>", '<head><script>window.__rsPath = () => new URL(location.href).pathname.replace(/^\\/rinkside(?=\\/|$)/, "") || "/";</script>'));
    a.writeHead(r.status, { "Content-Type": r.headers.get("content-type") || "text/plain" }).end(b);
  });
  await new Promise((r) => proxy.listen(0, "127.0.0.1", r));
  const there = `http://127.0.0.1:${proxy.address().port}/rinkside`;
  await cdp("Page.navigate", { url: there + "/hut/team/web_buyer" });
  check("in a folder: a team opened by its address", await until(`document.querySelectorAll("#view .part").length === 3`), await run("location.pathname"));
  await click('[data-tab="packs"]');
  check("in a folder: tabs, addresses and pictures", await until(`document.querySelectorAll("[data-pack]").length >= 5 && [...document.querySelectorAll(".pack img")].every((i) => i.complete && i.naturalWidth > 0)`) && (await run("location.pathname")) === "/rinkside/hut/packs", await run("location.pathname"));
  const here = (path, shows) => until(`location.href === ${JSON.stringify(there + path)} && (${shows})`);
  await run(`localStorage.setItem("rs-session", ${JSON.stringify(JSON.stringify({ token: me.token, username: "web_buyer" }))})`);
  await cdp("Page.navigate", { url: there + "/hut" });
  const board = `document.querySelectorAll("#view tbody tr").length === 3`, myCards = `!!document.querySelector("#collection")`;
  check("in a folder: the leaderboard", await here("/hut", board));
  for (const [name, button, path, shows] of [
    ["the Auction house tab", '[data-tab="auctions"]', "/hut/auctions", `!!document.querySelector("[data-in=sq]")`],
    ["the Packs tab", '[data-tab="packs"]', "/hut/packs", `document.querySelectorAll("[data-pack]").length >= 5`],
    ["the Leaderboard tab", '[data-tab="teams"]', "/hut", board],
    ["the My team tab", "#mine", "/hut/team/web_buyer", myCards],
    ["Open packs", '#club a[href$="hut/packs"]', "/hut/packs", `document.querySelectorAll("[data-pack]").length >= 5`],
    ["My collection", "#clubCards", "/hut/team/web_buyer", myCards],
    ["back to the Leaderboard", '[data-tab="teams"]', "/hut", board],
    ["Sell a card", "#club [data-pick]", "/hut/team/web_buyer", `/Pick a card to sell/.test(document.querySelector("#collection")?.innerText)`],
    ["the Leaderboard once more", '[data-tab="teams"]', "/hut", board],
    ["a team's name", '#view a.team[href$="game_seller"]', "/hut/team/game_seller", `document.querySelector("#view h2")?.innerText === "Seller HC"`],
  ]) check(`in a folder: ${name} opens`, await click(button) && await here(path, shows), await run("location.href"));
  await run("history.back()");
  check("in a folder: Back returns to the leaderboard", await here("/hut", board));
  await click('#view td.who a[href$="game_seller"]');
  check("in a folder: a player's name opens their profile", await here("/player/game_seller", `/game_seller/.test(document.title)`), await run("document.title + ' ' + location.href"));
  proxy.close(); proxy.closeAllConnections();
  check("no script errors", !errors.length, errors.join(" | "));
} finally {
  browser.kill();
  await sleep(500);
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
  const failed = checks.filter((c) => !c.ok).length;
  writeFileSync(join(dir, "result.json"), JSON.stringify({ passed: checks.length - failed, failed, checks }, null, 2) + "\n");
  console.log(`${checks.length - failed} passed, ${failed} failed`);
  process.exitCode = failed || !checks.length ? 1 : 0;
}
