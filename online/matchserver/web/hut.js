// The HUT page: the leaderboard, a team's cards, the auction house and the pack store. It asks the server again every few seconds while
// it is looked at, and draws again only what changed. All addresses are relative to the page's <base>.
(() => {
  "use strict";
  const { load, read, best, face, logo, facts, link, stars, esc, fold, POS, KINDS, total, has } = window.HutCards;
  const $ = (s, r = document) => r.querySelector(s), myTeamOnIce = window.HutLineup;
  const num = (n) => Number(n).toLocaleString("en-US");
  const plural = (n, one, many = one + "s") => `${num(n)} ${n === 1 ? one : many}`;
  const view = $("#view"), sheet = $("#sheet"), PAGE = 60;

  // --- Addresses: hut, hut/auctions, hut/packs, hut/team/<player> ---
  const base = new URL(document.baseURI).pathname;
  const where = () => {
    // The whole address, by way of its href: zamboni.gg's proxy replaces the short form in this file by the address
    // without its /rinkside folder, which `base` has.
    const [, tab = "", name = ""] = new URL(location.href).pathname.slice(base.length).replace(/^\/+/, "").split("/");
    if (tab === "team" && name) { try { return { tab: "team", name: decodeURIComponent(name) }; } catch { return { tab: "teams" }; } }
    return { tab: tab === "auctions" || tab === "packs" ? tab : "teams" };
  };
  const teamHref = (player) => `hut/team/${encodeURIComponent(player)}`;
  let at = where();

  // --- Who is signed in (the home page signs in and keeps it) ---
  // In the launcher's HUT tab the launcher does (its hut_page.rs adds the session to each request).
  const launcher = window.RS_LAUNCHER;
  const session = () => { if (launcher) return launcher.username ? { username: launcher.username, token: "" } : null; try { return JSON.parse(localStorage.getItem("rs-session")); } catch { return null; } };
  let me = null, signedIn = session();
  // The player's team as last seen, so that the page opens with it; a player without one has nothing of their own here.
  const KEPT = "rs-hut-team";
  const kept = () => { try { const k = JSON.parse(localStorage.getItem(KEPT)); return k?.player === signedIn?.username ? k : null; } catch { return null; } };
  const myTeam = () => (!signedIn ? null : me ? (me.club ? me : null) : kept());
  const isMe = (player) => !!signedIn && !!player && player.toLowerCase() === signedIn.username.toLowerCase();

  // --- The server ---
  let skew = 0; // the server's clock less this one's, in ms
  const got = {}; // what -> { text, data, etag }
  async function ask(what) {
    const had = got[what];
    const r = await fetch(`api/hut/${what}`, { headers: had?.etag ? { "If-None-Match": had.etag } : {}, cache: "no-store" });
    const date = Date.parse(r.headers.get("Date") || "");
    if (date) skew = date - Date.now();
    if (r.status === 304) return false;
    if (!r.ok) throw r.status;
    const text = await r.text();
    if (had && had.text === text) return false;
    got[what] = { text, data: JSON.parse(text), etag: r.headers.get("ETag") };
    return true;
  }
  /** One of the player's own: { ok, status, data }; status 0 when no answer came. */
  async function own(what, body = {}) {
    if (!signedIn) return { ok: false, status: 401, data: {} };
    try {
      const r = await fetch(`api/hut/${what}`, { method: "POST", headers: { Authorization: `Bearer ${signedIn.token}`, "Content-Type": "application/json" }, body: JSON.stringify(body) });
      const data = await r.json().catch(() => ({}));
      if (r.status === 401) { signedIn = null; me = null; myTeamOnIce.forget(); account(); }
      return { ok: r.ok, status: r.status, data };
    } catch { return { ok: false, status: 0, data: {} }; }
  }
  let meAsked = 0;
  async function refreshMe() {
    if (!signedIn) return;
    const mine = ++meAsked, r = await own("me");
    // An answer from before a later one says what was.
    if (mine !== meAsked || !r.ok) return;
    const before = JSON.stringify(me), coins = me?.coins;
    me = r.data;
    if (JSON.stringify(me) === before) return;
    account(coins);
    try { me.club ? localStorage.setItem(KEPT, JSON.stringify({ player: signedIn.username, team: me.team, abbr: me.abbr, logo: me.logo })) : localStorage.removeItem(KEPT); } catch {}
    if (at.tab !== "teams") draw();
    sheetState();
  }
  function account(coinsBefore) {
    const a = $("#account");
    a.textContent = signedIn ? signedIn.username : "Sign in";
    a.href = signedIn ? `player/${encodeURIComponent(signedIn.username)}` : "./#signin";
    const team = myTeam();
    $("#mine").hidden = $("#club").hidden = !team;
    $("#title").hidden = !!team;
    if (team) {
      $("#mine").href = $("#clubCards").href = teamHref(signedIn.username);
      const pic = logo(team.logo, team.abbr || team.team), at = $("#clubLogo");
      if (at.dataset.pic !== pic) at.innerHTML = at.dataset.pic = pic;
      $("#clubName").textContent = team.team;
      $("#clubAbbr").textContent = team.abbr;
      const c = got.clubs?.data.clubs.find((x) => isMe(x.player));
      $("#clubLine").textContent = [signedIn.username, ...(!c ? [] : played(c) ? [`#${got.clubs.data.clubs.indexOf(c) + 1}`, `${record(c.w, c.l, c.otl)} online`] : ["No online games yet"])].join(" \u00b7 ");
    }
    const purse = $("#coins");
    purse.hidden = !me?.club;
    if (!me?.club) return;
    $("#coinCount").textContent = num(me.coins);
    purse.title = "Your coins in the game, right now";
    if (coinsBefore != null && coinsBefore !== me.coins) { purse.classList.remove("moved"); void purse.offsetWidth; purse.classList.add("moved"); }
  }

  // --- Leaderboard ---
  const filters = { q: "" }, shop = { q: "", kind: "", tier: "", sort: "ending" }, book = { kind: "", shown: PAGE, sell: false, free: false, go: false, games: 5, versus: false };
  const record = (w, l, o) => `${w}-${l}-${o}`;
  const teamCell = (c) => `<a class="team" ${c.player ? `href="${teamHref(c.player)}" data-go` : ""}>${logo(c.logo, c.abbr || c.team)}<span><b>${esc(c.team)}</b><small>${esc(c.player || "No longer here")}</small></span></a>`;
  const playerCell = (c) => (c.player ? `<a href="player/${encodeURIComponent(c.player)}">${esc(c.player)}</a>` : `<span class="fine">No longer here</span>`);
  const played = (c) => c.w + c.l + c.otl > 0;
  const winRate = (c) => (played(c) ? `${Math.floor((100 * c.w) / (c.w + c.l + c.otl))}%` : "–");
  function drawTeams() {
    const all = got.clubs.data.clubs, q = fold(filters.q.trim());
    const list = all.map((c, i) => ({ c, place: played(c) ? i + 1 : "" })).filter(({ c }) => (!q || fold(`${c.team} ${c.player || ""}`).includes(q)));
    frame("teams", `<div class="filters"><label class="field"><span class="sr">Find a team or player</span>${GLASS}<input data-in="q" autocomplete="off" spellcheck="false" placeholder="Find a team or player"></label></div><p class="count" data-count></p><div data-body></div>`);
    $("[data-count]", view).textContent = `${plural(list.length, "team")}. Ranked by win rate and number of wins, online games only.`;
    body(list.length ? `<div class="table-box"><table><caption class="sr">HUT teams, best first. Select a team to see its cards.</caption><thead><tr><th class="l">#</th><th class="l">Team</th><th class="l who">Player</th><th><abbr title="Wins, losses and overtime losses in online games">Record</abbr></th>
      <th><abbr title="Share of online games won">Win %</abbr></th><th class="md"><abbr title="Goals for and against in online games">Goals</abbr></th><th class="sm"><abbr title="Average rating of the lineup">Lineup</abbr></th><th class="sm">Cards</th></tr></thead><tbody>${list.map(({ c, place }) =>
      `<tr${isMe(c.player) ? ' class="me"' : ""}><td class="l place">${place}</td><td class="l">${teamCell(c)}</td><td class="l who">${playerCell(c)}</td><td class="strong">${played(c) ? record(c.w, c.l, c.otl) : `<span class="fine">Not started</span>`}</td><td>${winRate(c)}</td><td class="md">${num(c.gf)}-${num(c.ga)}</td><td class="sm">${c.lineup ? `<b class="t${c.lineup >= 80 ? 3 : c.lineup >= 70 ? 2 : 1}">${c.lineup}</b>` : "–"}</td><td class="sm">${num(c.cards)}</td></tr>`).join("")}</tbody></table></div>`
      : `<p class="note">${all.length ? "No team matches." : "No teams yet. Make yours in the game's Hockey Ultimate Team."}</p>`);
  }

  // --- One team ---
  let owned = null; // the team's cards at the last drawing, to show the new ones
  function drawTeam() {
    const key = `club/${encodeURIComponent(at.name.toLowerCase())}`, d = got[key].data;
    const cards = d.cards.map((c) => read(c)), row = got.clubs?.data.clubs.find((c) => c.player && c.player.toLowerCase() === d.player.toLowerCase());
    const ids = new Set(cards.map((c) => c.id)), fresh = new Set(owned && owned.key === key ? cards.filter((c) => !owned.ids.has(c.id)).map((c) => c.id) : []);
    if (!owned || owned.key !== key || fresh.size || owned.ids.size !== ids.size) owned = { key, ids };
    const lineup = (d.squad?.players || []).map((i) => cards[i]).sort(best);
    const line = (name, test) => { const l = lineup.filter(test); return l.length ? `<p class="line-name">${name}</p><div class="cards">${l.map((c) => tile(c)).join("")}</div>` : ""; };
    const coach = d.squad?.coach != null ? cards[d.squad.coach] : null;
    // Copies of a card are one tile with a count, but for one up for trade or new.
    const mine = isMe(d.player) && !!myTeam(), dressed = new Set([...(d.squad?.players || []), d.squad?.coach]), scratched = new Set(d.squad?.scratches);
    if (!mine) book.sell = book.free = false;
    const ice = mine && myTeamOnIce.has();
    cards.forEach((c, i) => { c.used = mine && dressed.has(i); c.out = mine && scratched.has(i); });
    const pool = cards.filter((c) => !(book.sell && c.mark === 1) && !(book.free && c.used));
    const groups = new Map();
    for (const c of pool) { const k = `${c.db}/${c.mark}/${c.team}/${c.used}/${c.out}`; const g = groups.get(k); if (g) { g.n++; g.fresh ||= fresh.has(c.id); } else groups.set(k, { c, n: 1, fresh: fresh.has(c.id) }); }
    const collection = [...groups.values()].sort((a, b) => best(a.c, b.c));
    const kinds = Object.keys(KINDS).map((k) => [k, pool.filter((c) => c.kind === k).length]).filter(([, n]) => n);
    if (book.kind && !kinds.some(([k]) => k === book.kind)) book.kind = "";
    const shown = collection.filter(({ c }) => !book.kind || c.kind === book.kind);
    const tag = (c, n) => [c.used ? `<span class="tag">In your lineup</span>` : c.out ? `<span class="tag">Scratched</span>` : "", n > 1 ? `<span class="tag">${n} copies</span>` : "", c.mark === 1 ? `<span class="tag sale">Up for auction</span>` : c.mark === 2 ? `<span class="tag new">New item</span>` : c.mark === 3 ? `<span class="tag">Trade Pile</span>` : ""].join("");
    const waiting = cards.filter((c) => c.mark === 2).length;
    // One's own lineup stays at the top, to change; on another's page the games say more. Drawn on its own: "5m ago" moves on.
    const games = `<section class="part" id="games" data-games></section>`;
    document.title = `${d.team} | HUT | RinkSide`;
    frame(key, `<div data-body></div>`);
    // One's own team is at the top of the page already.
    body(`${mine ? "" : `<a class="back" href="hut" data-go><svg class="ic" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"><path d="M15 5l-7 7 7 7"/></svg>Leaderboard</a>
      <div class="club-head">${logo(row?.logo ?? cards.find((c) => c.kind === "logos")?.team, row?.abbr || d.team)}<div><h2>${esc(d.team)}</h2><p>${row?.abbr ? `<span class="abbr">${esc(row.abbr)}</span>` : ""}<a href="player/${encodeURIComponent(d.player)}">${esc(d.player)}</a></p></div></div>`}
      ${row ? `<dl class="stats"><div><dt>Rank</dt><dd>${played(row) ? got.clubs.data.clubs.indexOf(row) + 1 : "–"}</dd><small>${played(row) ? `of ${plural(got.clubs.data.clubs.filter(played).length, "team")}` : "No online games yet"}</small></div>
      <div><dt>Online record</dt><dd>${record(row.w, row.l, row.otl)}</dd><small>${played(row) ? `${winRate(row)} won, ` : ""}goals ${num(row.gf)}-${num(row.ga)}</small><button type="button" class="see" data-to-games hidden>See the games</button></div>
      <div><dt>Cups</dt><dd>${row.cups}</dd><small>won</small></div><div><dt>Lineup</dt><dd>${row.lineup ?? "–"}</dd><small>average rating</small></div></dl>` : ""}
      ${mine ? "" : games}<section class="part" id="lineup"><h3>${ice ? "My team" : "Lineup"}</h3>${ice ? `<div class="my-team" data-ice></div>` : lineup.length ? line("Forwards", (c) => c.pos < 3) + line("Defense", (c) => c.pos === 3 || c.pos === 4) + line("Goalies", (c) => c.pos === 5) + (coach ? `<p class="line-name">Coach</p><div class="cards">${tile(coach)}</div>` : "") : `<p class="note">No lineup set.</p>`}</section>
      ${mine ? games : ""}<section class="part" id="collection"><div class="part-head"><h3>${book.sell ? "Pick a card to sell" : "Collection"}</h3>${mine ? `<button type="button" class="pill${book.sell ? " line" : ""}" ${book.sell ? "data-picked>Done selling" : "data-pick>Sell a card"}</button>` : ""}</div>
      ${book.sell ? `<p class="fine">Pick one to auction it or quick sell it. Cards already up for auction aren't shown.</p>` : ""}${mine ? `<div class="picks which" role="group" aria-label="Which cards"><button type="button" data-free="" aria-pressed="${!book.free}">All my cards</button><button type="button" data-free="1" aria-pressed="${book.free}">Not in my lineup</button></div>` : ""}${waiting && mine && !book.sell ? `<p class="keep"><span>${plural(waiting, "card")} in New Items.</span><button type="button" class="pill" data-keep>Send to collection</button></p>` : ""}
      <div class="picks" role="group" aria-label="Kind of card"><button type="button" data-kind="" aria-pressed="${!book.kind}">All<small>${num(pool.length)}</small></button>${kinds.map(([k, n]) => `<button type="button" data-kind="${k}" aria-pressed="${book.kind === k}">${KINDS[k]}<small>${num(n)}</small></button>`).join("")}</div>
      <div class="cards">${shown.slice(0, book.shown).map(({ c, n, fresh }) => tile(c, tag(c, n), fresh)).join("")}</div>${shown.length > book.shown ? `<button type="button" class="pill line more" data-more>Show more (${num(shown.length - book.shown)})</button>` : ""}</section>`);
    drawGames();
    if (ice) myTeamOnIce.mount($("[data-ice]", view), { name: myTeam().team, abbr: myTeam().abbr, logo: myTeam().logo });
    if (book.go) { book.go = false; $("#collection").scrollIntoView({ block: "start" }); }
  }

  // --- A team's online games, and its record against each opponent ---
  const gamesKey = () => `games/${encodeURIComponent((at.name || "").toLowerCase())}`;
  const ago = (t) => {
    const s = Math.max(0, now() - t), d = new Date(t * 1000);
    return s < 60 ? "Just now" : s < 3600 ? `${Math.floor(s / 60)}m ago` : s < 86400 ? `${Math.floor(s / 3600)}h ago` : s < 7 * 86400 ? `${Math.floor(s / 86400)}d ago`
      : d.toLocaleDateString("en-US", { month: "short", day: "numeric", ...(d.getFullYear() !== new Date(now() * 1000).getFullYear() ? { year: "numeric" } : {}) });
  };
  const when = (t) => `<time datetime="${new Date(t * 1000).toISOString()}" title="${esc(new Date(t * 1000).toLocaleString())}">${ago(t)}</time>`;
  const RESULT = { w: ["W", "Won"], l: ["L", "Lost"], otl: ["OTL", "Lost in overtime"], "": ["–", "Not finished"] };
  // An opponent whose club is gone has a name but no page.
  const rival = (o) => got.clubs?.data.clubs.find((c) => o.player && c.player && c.player.toLowerCase() === o.player.toLowerCase()) || { team: o.team || "Unknown team", player: null };
  function drawGames() {
    const box = $("[data-games]", view), list = got[gamesKey()]?.data.games;
    if (!box || !list) return;
    let html = `<div class="part-head"><h3>Games</h3>${list.length ? `<div class="picks" role="group" aria-label="Show"><button type="button" data-versus="" aria-pressed="${!book.versus}">Results</button><button type="button" data-versus="1" aria-pressed="${book.versus}">Opponents</button></div>` : ""}</div>`;
    const more = (n) => (n > book.games ? `<button type="button" class="pill line more" data-more-games>Show more (${num(n - book.games)})</button>` : "");
    if (!list.length) html += `<p class="note">No online games yet.</p>`;
    else if (book.versus) {
      const all = new Map();
      for (const g of list) {
        const k = g.opponent.player ? `p/${g.opponent.player.toLowerCase()}` : `t/${g.opponent.team}`;
        if (!all.has(k)) all.set(k, { o: g.opponent, n: 0, w: 0, l: 0, otl: 0, gf: 0, ga: 0, last: g.created });
        const v = all.get(k);
        v.n++; v.gf += g.gf; v.ga += g.ga;
        if (g.result) v[g.result]++;
      }
      const rows = [...all.values()].sort((a, b) => b.n - a.n || b.last - a.last);
      html += `<p class="count">${plural(rows.length, "opponent")}, the most played first.</p><div class="table-box"><table><caption class="sr">Record against each opponent. Select one to see that team.</caption><thead><tr><th class="l">Opponent</th><th class="l who">Player</th><th><abbr title="Wins, losses and overtime losses against this opponent">Record</abbr></th><th class="sm">Goals</th><th>Last game</th></tr></thead><tbody>${rows.slice(0, book.games).map((v) => {
        const c = rival(v.o);
        return `<tr><td class="l">${teamCell(c)}</td><td class="l who">${playerCell(c)}</td><td class="strong">${record(v.w, v.l, v.otl)}</td><td class="sm">${v.gf}-${v.ga}</td><td>${when(v.last)}</td></tr>`;
      }).join("")}</tbody></table></div>${more(rows.length)}`;
    } else {
      const last = list.filter((g) => g.result).slice(0, 10), won = last.filter((g) => g.result === "w").length;
      html += `<p class="count">${last.length > 1 ? `Won ${won} of the last ${last.length}. ` : ""}Cup games and games against friends are here too; the online record leaves them out.</p>
        <div class="table-box"><table><caption class="sr">Online games, newest first. Select one to see the opponent's team.</caption><thead><tr><th class="l">Result</th><th class="l">Opponent</th><th class="l who">Player</th><th>Played</th></tr></thead><tbody>${list.slice(0, book.games).map((g) => {
        const c = rival(g.opponent), [short, long] = RESULT[g.result];
        const note = g.left ? (g.left === "player" ? "Left early" : "Opponent left") : !g.result ? "Not finished" : g.overtime ? "Overtime" : "";
        return `<tr><td class="l"><span class="result"><span class="res r-${g.result || "none"}" title="${long}" aria-hidden="true">${short}</span><span class="sr">${long}</span><span><b>${g.gf}-${g.ga}</b>${note ? `<small>${note}</small>` : ""}</span></span></td><td class="l">${teamCell(c)}</td><td class="l who">${playerCell(c)}</td><td>${when(g.created)}</td></tr>`;
      }).join("")}</tbody></table></div>${more(list.length)}`;
    }
    if (box.drawn !== html) { box.drawn = html; box.innerHTML = html; }
    const go = $("[data-to-games]", view);
    if (go) go.hidden = !list.length;
  }

  // --- Auction house ---
  const now = () => (Date.now() + skew) / 1000;
  const left = (ends) => {
    const s = Math.max(0, Math.round(ends - now())), d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
    return s === 0 ? "Ending" : d ? `${d}d ${h}h left` : h ? `${h}h ${m}m left` : m ? `${m}m ${s % 60}s left` : `${s}s left`;
  };
  const price = (a) => a.bid || a.start;
  const myBid = (id) => me?.bids?.find((b) => b.id === id);
  const minBid = (a) => { const n = a.bid ? a.bid + (me?.bid_step || 1) : Math.max(1, a.start); return a.buy > 0 ? Math.min(n, a.buy) : n; };
  const stand = (a) => { const b = myBid(a.id); return me?.listed?.includes(a.id) ? `<span class="tag">Your auction</span>` : b ? `<span class="tag ${b.leading ? "new" : "sale"}">${b.leading ? "You lead" : "You were outbid"}</span>` : ""; };
  const SORTS = [["ending", "Ending soon"], ["best", "Best cards"], ["cheap", "Lowest price"], ["dear", "Highest price"]];
  function drawAuctions() {
    const d = got.auctions.data, q = fold(shop.q.trim());
    const all = d.auctions.filter((a) => a.ends > now()).map((a) => ({ a, c: read(a.card) }));
    const list = all.filter(({ a, c }) => (!q || c.text.includes(q) || fold(a.seller).includes(q)) && (!shop.tier || c.tier === +shop.tier) && (shop.kind === "" || (shop.kind === "mine" ? myBid(a.id) || me?.listed?.includes(a.id) : shop.kind === c.kind)));
    list.sort({ ending: (x, y) => x.a.ends - y.a.ends, best: (x, y) => best(x.c, y.c), cheap: (x, y) => price(x.a) - price(y.a), dear: (x, y) => price(y.a) - price(x.a) }[shop.sort]);
    frame("auctions", `<div class="filters"><label class="field"><span class="sr">Find a card or seller</span>${GLASS}<input data-in="sq" autocomplete="off" spellcheck="false" placeholder="Find a card, team or seller"></label>
      <select data-in="skind" aria-label="Kind of card"></select><select data-in="stier" aria-label="Level"></select><select data-in="ssort" aria-label="Order"></select></div><div class="count-row"><p class="count" data-count></p><button type="button" class="pill" data-pick data-list-mine hidden>Sell one of my cards</button></div><div data-body></div>`);
    $("[data-list-mine]", view).hidden = !myTeam();
    options($("[data-in=skind]", view), [["", "All cards"], ...(me?.club ? [["mine", "My bids and auctions"]] : []), ...Object.entries(KINDS).filter(([k]) => all.some(({ c }) => c.kind === k))], shop.kind);
    options($("[data-in=stier]", view), [["", "All levels"], [3, "Gold"], [2, "Silver"], [1, "Bronze"]], shop.tier);
    options($("[data-in=ssort]", view), SORTS, shop.sort);
    $("[data-count]", view).textContent = plural(list.length, "auction") + (d.total > d.auctions.length ? ` of ${num(d.total)}` : "");
    body(list.length ? `<div class="cards">${list.slice(0, shop.shown || PAGE).map(({ a, c }) => `<button type="button" class="tile" data-auction="${a.id}">${face(c)}<span class="price"><span>${a.bid ? "Bid" : "Starts at"}</span><span>Buy now</span><b>${num(price(a))}</b><b>${a.buy > 0 ? num(a.buy) : "–"}</b><span class="left" data-ends="${a.ends}">${left(a.ends)}</span></span>${stand(a)}</button>`).join("")}</div>${list.length > (shop.shown || PAGE) ? `<button type="button" class="pill line more" data-more>Show more (${num(list.length - (shop.shown || PAGE))})</button>` : ""}`
      : `<p class="note">${all.length ? "No auction matches." : "Nothing is up for auction right now."}</p>`);
  }

  // --- Packs: the store's own pictures, a wrapper with a random player over it ---
  const fronts = new Map();
  const packArt = (p) => {
    if (!fronts.has(p.id)) fronts.set(p.id, Math.floor(Math.random() * 10));
    return `<span class="pack"><img src="packs/wrapper-${Number(p.art)}.webp" alt=""><img src="packs/player-${fronts.get(p.id)}.webp" alt=""></span>`;
  };
  function drawPacks() {
    const packs = got.packs.data.packs;
    frame("packs", `<p class="count" data-count></p><div data-body></div>`);
    $("[data-count]", view).textContent = me?.club ? `You have ${plural(me.coins, "coin")}. New Items holds ${me.new_items} of ${me.new_items_max} cards.` : signedIn ? "The packs in the game's store." : "Sign in to open packs with your coins from the game.";
    body(`<div class="packs">${packs.map((p) => `<button type="button" class="pack-tile" data-pack="${p.id}">${packArt(p)}<b>${esc(p.name)}</b><span class="fine">${plural(p.cards, "card")}</span><span class="cost">${COIN}${num(p.cost)}</span></button>`).join("")}</div>`);
  }

  // --- Drawing ---
  const GLASS = `<svg class="ic" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" aria-hidden="true"><circle cx="11" cy="11" r="7"/><path d="M20 20l-4-4"/></svg>`;
  const COIN = `<svg class="coin" viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="11" fill="#d39b1c"/><circle cx="12" cy="12" r="8" fill="none" stroke="#fff3cf" stroke-width="2"/></svg>`;
  const tile = (c, tags = "", fresh = false) => `<button type="button" class="tile${fresh ? " arrived" : ""}" data-card="${c.id}">${face(c)}${tags}</button>`;
  let framed = "", drawn = "";
  // The filters stay as they are while what is under them changes: nobody loses the box they type in.
  function frame(key, html) { if (framed !== key) { framed = key; drawn = ""; view.innerHTML = html; } }
  function body(html) { if (html !== drawn) { drawn = html; $("[data-body]", view).innerHTML = html; } }
  function options(select, list, value) {
    const html = list.map(([v, t]) => `<option value="${v}">${esc(t)}</option>`).join("");
    if (select.dataset.list !== html) { select.dataset.list = html; select.innerHTML = html; }
    select.value = value;
    select.classList.toggle("set", value !== "" && value !== "ending");
  }
  const DRAW = { teams: drawTeams, team: drawTeam, auctions: drawAuctions, packs: drawPacks };
  const needs = () => ({ teams: ["clubs"], auctions: ["auctions"], packs: ["packs"], team: [`club/${encodeURIComponent((at.name || "").toLowerCase())}`, "clubs"] })[at.tab];
  function draw() { if (myTeamOnIce.dragging()) return; if (needs().every((w) => got[w])) DRAW[at.tab](); }

  const onMyTeam = () => at.tab === "team" && isMe(at.name);
  /** A card of the team on the page, up close. */
  const openCard = (id) => { const raw = got[needs()[0]]?.data.cards.find((c) => c[7] === id); if (raw) openSheet({ card: read(raw), mine: onMyTeam() }); return raw; };
  myTeamOnIce.setup({ own, see: openCard, changed: () => refresh() });

  const EVERY = { teams: 20000, team: 8000, auctions: 5000, packs: 60000 };
  let asked = 0, timer = 0;
  async function refresh() {
    clearTimeout(timer);
    const mine = ++asked, fresh = $("#fresh");
    refreshMe();
    try {
      await Promise.all([...needs(), ...["auctions", "clubs", ...(at.tab === "team" ? [gamesKey()] : [])].filter((w) => !needs().includes(w))].map((w) => ask(w).catch((e) => { if (needs()[0] === w || !got[w] && needs().includes(w)) throw e; })));
      if (mine !== asked) return;
      // The first time the page waits for it, so that the lineup is drawn once.
      if (onMyTeam()) await (myTeamOnIce.has() ? (myTeamOnIce.refresh(), 0) : myTeamOnIce.refresh());
      if (mine !== asked) return;
      account(); draw();
      fresh.className = "fresh"; fresh.innerHTML = `<span class="dot"></span>Live`;
      if (got.auctions) $("#openAuctions").textContent = num(got.auctions.data.total);
    } catch (e) {
      if (mine !== asked) return;
      if (e === 404 && at.tab === "team") { framed = ""; view.innerHTML = `<p class="note">${isMe(at.name) ? "You have no HUT team yet." : `${esc(at.name)} has no HUT team.`} <a href="hut" data-go>Back to the leaderboard</a></p>`; }
      else if (needs().every((w) => got[w])) { fresh.className = "fresh old"; fresh.innerHTML = `<span class="dot"></span>Can't refresh right now`; }
      else { framed = ""; view.innerHTML = `<p class="note">Couldn't load Hockey Ultimate Team. Trying again in a moment.</p>`; }
    }
    if (!document.hidden && !launcher?.away) timer = setTimeout(refresh, EVERY[at.tab]);
  }
  function show() {
    at = where();
    book.kind = ""; book.shown = PAGE; book.sell = book.free = book.go = book.versus = false; book.games = 5; shop.shown = PAGE;
    document.title = { teams: "HUT", auctions: "Auction house | HUT", packs: "Packs | HUT", team: "HUT" }[at.tab] + " | RinkSide";
    document.querySelectorAll("[data-tab]").forEach((a) => {
      const on = a.dataset.tab === (at.tab === "team" ? (isMe(at.name) && myTeam() ? "mine" : "teams") : at.tab);
      on ? a.setAttribute("aria-current", "page") : a.removeAttribute("aria-current");
    });
    if (needs().every((w) => got[w])) draw(); else { framed = ""; view.innerHTML = `<p class="note">Loading.</p>`; }
    refresh();
  }

  // --- A card, an auction or a pack up close ---
  let open = null; // { card | auction | pack, asking, said }
  const CLOSE = `<button type="button" class="pill line close" data-close>Close</button>`;
  const factList = (rows) => `<dl class="facts">${rows.map(([k, v]) => `<div><dt>${k}</dt><dd>${v}</dd></div>`).join("")}</dl>`;
  const plain = (c) => facts(c).map(([k, v]) => [k, esc(v)]);
  const said = () => (open.said ? `<p class="said ${open.good ? "good" : ""}" role="status">${esc(open.said)}</p>` : "");
  /** A card, and beside it what can be done with it: all in view without scrolling. */
  const duo = (c, side) => `<div class="duo">${face(c)}<div class="duo-side">${side}${factList(plain(c))}</div>${has(c) ? `<a class="pill line wide" href="${link(c)}">See it in the card database</a>` : ""}</div>`;
  function openSheet(what) { open = what; sheetDraw(); if (!sheet.open) sheet.showModal(); }
  function sheetDraw() {
    if (!open) return;
    if (open.card) sheet.innerHTML = `${CLOSE}${duo(open.card, `${said()}${open.mine ? "<div data-act></div>" : ""}`)}`;
    if (open.name) {
      const t = open.name;
      sheet.innerHTML = `${CLOSE}<h3>Team name</h3><div class="named">${logo(me.logo, t.abbr)}<p><b data-name>${esc(t.team)}</b><span class="abbr" data-abbr>${esc(t.abbr)}</span></p></div>${said()}
        <form data-named class="names"><label><span>Name</span><input name="team" value="${esc(t.team)}" minlength="5" maxlength="13" required autocomplete="off" spellcheck="false" ${open.asking ? "disabled" : ""}><small>5 to 13 characters</small></label>
        <label><span>Abbreviation</span><input name="abbr" value="${esc(t.abbr)}" minlength="3" maxlength="3" pattern="[A-Za-z0-9]{3}" title="3 letters or numbers" required autocomplete="off" autocapitalize="characters" spellcheck="false" ${open.asking ? "disabled" : ""}><small>3 letters or numbers</small></label>
        <button class="pill wide" ${open.asking ? "disabled" : ""}>${open.asking ? "Saving" : "Save"}</button><p class="fine">The website shows it right away. In the game it changes the next time you enter Hockey Ultimate Team.</p></form>`;
    }
    if (open.pack) {
      const p = open.pack;
      sheet.innerHTML = `${CLOSE}<div class="pack-big">${packArt(p)}</div><h3>${esc(p.name)}</h3><p class="about">${esc(p.about)}</p>${factList([["Cards", p.cards], ["Price", `${num(p.cost)} coins`], ...(me?.club ? [["You have", `<span data-coins>${num(me.coins)}</span> coins`]] : [])])}${said()}<div data-act></div>`;
    }
    if (open.auction) {
      const a = open.auction, c = read(a.card);
      sheet.innerHTML = `${CLOSE}${duo(c, `<div data-price></div>${said()}<div data-act></div>`)}`;
    }
    sheetState();
  }
  const signIn = `<a class="pill wide" href="./#signin">Sign in to use your coins</a>`, needTeam = `<p class="said">Make your team in the game's Hockey Ultimate Team first.</p>`;
  /** What the open sheet can do now: the coins, bids and time move under it. */
  function sheetState() {
    if (!open || open.card && !open.mine) return;
    const act = $("[data-act]", sheet);
    if (!act) return;
    const put = (html) => { if (act.dataset.html !== html) { act.dataset.html = html; const v = $("input", act)?.value; act.innerHTML = html; if (v && $("input", act)) $("input", act).value = v; } };
    const busy = open.asking ? "disabled" : "", poor = (n) => me.coins < n;
    if (open.card) return put(open.good && open.done ? (open.listed ? `<a class="pill line wide" href="hut/auctions" data-go>Go to the auction house</a>` : "") : open.quick ? quickForm() : open.quote ? sellForm() : `<button type="button" class="pill wide" data-sell ${open.asking || !me?.club || open.card.mark === 1 ? "disabled" : ""}>${open.card.mark === 1 ? "Up for auction" : open.card.mark === 3 ? "List it again" : "Put up for auction"}</button>${open.card.mark === 1 ? "" : `<button type="button" class="pill line wide" data-quick ${open.asking || !me?.club ? "disabled" : ""}>Quick sell</button>`}${open.card.mark > 1 ? `<button type="button" class="pill line wide" data-keep-one ${open.asking ? "disabled" : ""}>Send to collection</button>` : ""}`);
    if (open.pack) {
      const p = open.pack, coins = $("[data-coins]", sheet);
      if (coins && me) coins.textContent = num(me.coins);
      if (!signedIn) return put(signIn);
      if (!me) return put("");
      if (!me.club) return put(needTeam);
      if (open.order) return put(`<button type="button" class="pill wide" data-open ${busy}>${open.asking ? "Opening" : "Check again"}</button>`);
      if (me.new_items + p.cards > me.new_items_max) return put(`<p class="said">New Items holds ${me.new_items} of ${me.new_items_max} cards, too many for this pack.</p><button type="button" class="pill wide" data-keep ${busy}>Send them to my collection</button>`);
      return put(`<button type="button" class="pill wide" data-open ${busy || (poor(p.cost) ? "disabled" : "")}>${open.asking ? "Opening" : poor(p.cost) ? `You need ${num(p.cost - me.coins)} more coins` : `Open for ${num(p.cost)} coins`}</button>`);
    }
    const a = got.auctions?.data.auctions.find((x) => x.id === open.auction.id);
    if (a) open.auction = a;
    const over = !a || a.ends <= now(), x = open.auction;
    $("[data-price]", sheet).innerHTML = factList([[x.bid ? `Current bid (${plural(x.bids, "bid")})` : "Starts at", num(price(x))], ["Buy now", x.buy > 0 ? num(x.buy) : "–"], ["Time", over ? "Over" : `<span class="left" data-ends="${x.ends}">${left(x.ends)}</span>`],
      ["Seller", `<a href="${teamHref(x.seller)}" data-go>${esc(x.seller)}</a>`], ...(me?.club ? [["You have", `${num(me.coins)} coins`]] : [])]) + stand(x);
    if (over) return put(open.good ? "" : `<p class="said">This auction is over.</p>`);
    if (!signedIn) return put(signIn);
    if (!me) return put("");
    if (!me.club) return put(needTeam);
    if (me.listed.includes(x.id)) return put("");
    const back = myBid(x.id)?.leading ? myBid(x.id).bid : 0, can = me.coins + back, least = minBid(x);
    const bidding = x.buy > 0 && least >= x.buy ? "" : `<form data-bid class="bid"><label><span class="sr">Your bid</span><input type="number" inputmode="numeric" min="${least}" step="1" placeholder="${num(least)} or more" ${busy}></label><button class="pill line" ${busy}>${open.asking === "bid" ? "Bidding" : "Bid"}</button></form>`;
    // The second press buys: the first shows the price again.
    const buying = x.buy > 0 ? `<button type="button" class="pill wide${open.sure ? " sure" : ""}" data-buy ${busy || (can < x.buy ? "disabled" : "")}>${open.asking === "buy" ? "Buying" : can < x.buy ? `Buy now needs ${num(x.buy - can)} more coins` : open.sure ? `Yes, buy it for ${num(x.buy)}` : `Buy now for ${num(x.buy)}`}</button>` : "";
    put(`${bidding}${buying}`);
  }
  async function rename() {
    const o = open;
    if (o.asking) return;
    Object.assign(o, { asking: true, said: "" }); sheetDraw();
    const r = await own("rename", { name: o.name.team, abbr: o.name.abbr });
    o.asking = false; o.good = r.ok;
    o.said = r.ok ? "Saved." : r.data.error || "No answer from the server. Try again.";
    if (r.ok) { o.name = r.data; await refreshMe(); refresh(); }
    if (open === o) sheetDraw();
  }
  /** My collection with only the cards that can be sold; one press on a card then asks for its price. */
  function pickToSell() {
    if (at.tab !== "team" || !isMe(at.name)) { history.pushState(null, "", new URL(teamHref(signedIn.username), document.baseURI)); show(); }
    Object.assign(book, { sell: true, free: true, go: true, kind: "", shown: PAGE });
    draw();
  }
  // Listing a card: the prices start where the market is.
  const snap = (n, q, low) => Math.min(q.max, Math.max(low, Math.round(n / q.step) * q.step));
  function sellForm() {
    const q = open.quote, set = open.set || {}, going = q.average || q.last, buy = snap(going || q.cheapest || q.min_buy * 2, q, q.min_buy), busy = open.asking ? "disabled" : "";
    const quickly = `<button type="button" class="pill line wide" data-quick ${busy}>Quick sell for ${plural(q.quick, "coin")} instead</button>`;
    if (q.why) return `<p class="said">${esc(q.why)}</p>${q.quick_why ? "" : quickly}`;
    const amount = (name, label, low, value) => `<label><span>${label}</span><span class="step"><button type="button" data-step="-1" aria-label="Lower" ${busy}>&minus;</button><input name="${name}" type="number" inputmode="numeric" min="${low}" max="${q.max}" step="${q.step}" value="${value}" ${busy}><button type="button" data-step="1" aria-label="Higher" ${busy}>+</button></span></label>`;
    return `<form data-list class="sell"><p class="fine">${going ? `Sells for about ${num(going)}.` : "Not sold lately."} ${q.up ? `${num(q.up)} up now${q.cheapest ? `, from ${num(q.cheapest)}` : ""}.` : "None up right now."} At most ${num(q.max)}.</p>
      ${amount("start", "Starting price", q.min, set.start || snap(buy * 0.7, q, q.min))}${amount("price", "Buy Now price", q.min_buy, set.price || buy)}
      <fieldset><legend>Time</legend><div class="picks">${q.hours.map((h) => `<label><input type="radio" name="hours" value="${h}" ${h === +(set.hours || 24) ? "checked" : ""} ${busy}><span>${h < 48 ? `${h} h` : `${h / 24} days`}</span></label>`).join("")}</div></fieldset>
      <button class="pill wide" ${busy}>${open.asking ? "Listing" : "Put up for auction"}</button><p class="fine">It can't be taken back before the time is up. Unsold, it waits in your Trade Pile.</p>${quickly}</form>`;
  }
  /** The game pays for the card at once, and it is gone: asked again before it goes. */
  function quickForm() {
    const q = open.quote, busy = open.asking ? "disabled" : "";
    if (!q) return `<p class="fine">Asking for the price.</p>`;
    if (q.quick_why) return `<p class="said">${esc(q.quick_why)}</p>`;
    return `<p class="about">The game buys this card for <b>${plural(q.quick, "coin")}</b> right away. It's gone for good.</p>
      <button type="button" class="pill wide sure" data-quick-yes ${busy}>${open.asking ? "Selling" : `Yes, quick sell for ${plural(q.quick, "coin")}`}</button><button type="button" class="pill line wide" data-quick-no ${busy}>Keep it</button>`;
  }
  async function quickSell() {
    const o = open;
    if (o.asking) return;
    Object.assign(o, { asking: true, said: "" }); sheetState();
    const r = await own("quick", { card: o.card.id, price: o.quote.quick });
    o.asking = false;
    if (r.ok) Object.assign(o, { good: true, done: true, said: `Sold for ${plural(r.data.coins, "coin")}.` });
    else Object.assign(o, { good: false, quick: false, quote: null, said: r.data.error && r.status < 500 ? r.data.error : LOST });
    await refreshMe();
    if (open === o) sheetDraw();
    refresh();
  }
  async function quote() {
    const o = open;
    if (o.asking) return;
    o.asking = true; o.said = ""; sheetState();
    const r = await own("quote", { card: o.card.id });
    o.asking = false;
    if (r.ok) o.quote = r.data; else { o.good = o.quick = false; o.said = r.data.error || "That didn't work. Try again."; }
    if (open === o) r.ok ? sheetState() : sheetDraw();
  }
  async function list(form) {
    const o = open, v = Object.fromEntries(new FormData(form));
    if (o.asking) return;
    Object.assign(o, { asking: true, said: "", set: v }); sheetState();
    const body = { card: o.card.id, start: +v.start, price: +v.price, hours: +v.hours };
    let r = await own("sell", body);
    // The same listing again makes no second one: it says whether the first got through.
    if (r.status === 0 || r.status >= 500) { await wait(1000); r = await own("sell", body); }
    o.asking = false;
    if (!r.ok) {
      Object.assign(o, { good: false, said: r.data.error || "No answer from the server. Try again: it won't be listed twice." });
      if (open === o) sheetDraw();
      return;
    }
    Object.assign(o, { good: true, done: true, listed: true, said: `Up for auction at ${num(body.start)}, Buy Now ${num(body.price)}.` });
    if (open === o) sheetDraw();
    refresh();
  }
  const LOST = "No answer from the server. Your coins and cards below show whether it went through.";
  async function bid(credits, buy) {
    const o = open, a = o.auction;
    if (o.asking) return;
    Object.assign(o, { asking: buy ? "buy" : "bid", said: "", sure: false }); sheetState();
    const r = await own("bid", { trade: a.id, credits, buy });
    o.asking = null; o.good = r.ok;
    o.said = r.ok ? (r.data.bought ? `Yours for ${num(r.data.credits)} coins. It's in your New Items, here and in the game.` : `Your bid of ${num(r.data.credits)} coins leads.`) : r.status === 0 || r.status >= 502 ? r.data.error || LOST : r.data.error || "That didn't work. Try again.";
    await Promise.all([refreshMe(), ask("auctions").catch(() => {})]);
    draw();
    if (open === o) sheetDraw();
  }
  async function keep(button, card) {
    button.disabled = true;
    const r = await own("keep", card ? { card } : {});
    if (open?.card) open.done = r.ok && r.data.moved > 0;
    if (open) { open.said = r.ok ? (r.data.moved ? `${plural(r.data.moved, "card")} sent to your collection.` : "Your collection has these cards already. Sell or trade them in the game.") : r.data.error || "That didn't work. Try again."; open.good = r.ok; }
    await refreshMe();
    if (open) sheetDraw();
    refresh();
    return r;
  }

  // --- Opening a pack ---
  // Whether the server decided: not when it was never reached, broke, or told us to slow down.
  const answered = (r) => r.status !== 0 && r.status < 500 && r.status !== 429;
  const newOrder = () => [...crypto.getRandomValues(new Uint8Array(16))].map((b) => b.toString(16).padStart(2, "0")).join("");
  const wait = (ms) => new Promise((r) => setTimeout(r, ms));
  async function openPack() {
    const o = open, p = o.pack;
    if (o.asking) return;
    // One id for this press, sent again until the server answers: however often it arrives, it opens one pack.
    Object.assign(o, { asking: true, said: "", order: o.order || newOrder() }); sheetState();
    let r;
    for (let n = 0; n < 4; n++) {
      r = await own("open", { pack: p.id, cost: p.cost, order: o.order });
      if (answered(r)) break;
      await wait(1200);
    }
    o.asking = false;
    if (answered(r)) o.order = null;
    if (!r.ok) {
      o.good = false; o.said = o.order ? "No answer from the server. Check again: you won't pay twice." : r.data.error || "That didn't work. Try again.";
      ask("packs").then((changed) => changed && draw()).catch(() => {});
      refreshMe();
      if (open === o) sheetDraw();
      return;
    }
    sheet.close();
    refreshMe();
    reveal(p, r.data);
  }
  function reveal(p, { cards, held }) {
    const list = cards.map((raw, i) => ({ c: read(raw), held: held[i] })).sort((a, b) => best(b.c, a.c)); // the best last
    const top = Math.max(...list.map(({ c }) => (c.kind === "players" ? c.tier + c.rare + 2 * !!c.set : 0)));
    const stage = $("#stage"), art = packArt(p);
    stage.className = `stage${top >= 4 ? " great" : ""}`;
    stage.innerHTML = `<div class="rip" aria-hidden="true"><span class="half up">${art}</span><span class="half down">${art}</span><span class="burst"></span></div>
      <div class="pulled"><div class="cards">${list.map(({ c, held }, i) => `<div class="flip" style="--n:${i}"><span class="turn"><span class="cover"></span>${face(c)}</span><span class="tag">${held ? "You have this one" : "&nbsp;"}</span></div>`).join("")}</div></div>
      <div class="after"><button type="button" class="pill line" data-skip>Skip</button><span class="done"><button type="button" class="pill" data-keep-all>Send to collection</button><button type="button" class="pill line" data-again>Another ${esc(p.name)}</button><button type="button" class="pill line" data-done>Done</button></span></div>`;
    stage.showModal();
    const end = () => { stage.classList.add("open", "over"); };
    // The wrapper tears (1.7 s), then the cards turn one after another (hut.css).
    const t = [setTimeout(() => stage.classList.add("open"), 1700), setTimeout(end, 2600 + list.length * 230)];
    stage.onclick = async (e) => {
      const b = e.target.closest("button");
      if (!b) return;
      if (b.hasAttribute("data-skip")) { t.forEach(clearTimeout); stage.classList.add("now"); end(); }
      if (b.hasAttribute("data-done")) stage.close();
      if (b.hasAttribute("data-again")) { fronts.delete(p.id); stage.close(); draw(); openSheet({ pack: p }); }
      if (b.hasAttribute("data-keep-all")) {
        const r = await keep(b), stay = me?.new_items;
        b.textContent = !r.ok ? "Try again" : stay ? `Sent. ${plural(stay, "card")} left in New Items: already in your collection` : "Sent to your collection";
        b.disabled = r.ok;
      }
    };
    stage.onclose = () => { t.forEach(clearTimeout); stage.innerHTML = ""; refresh(); };
  }

  // --- Events ---
  document.addEventListener("click", (e) => {
    if (e.target === sheet) return sheet.close();
    const a = e.target.closest("a[data-go]"), b = e.target.closest("button"), row = e.target.closest("tbody tr");
    const go = a && a.getAttribute("href") ? a : !e.target.closest("a, button") && row ? $("a[data-go]", row) : null;
    if (go && !e.ctrlKey && !e.metaKey && !e.shiftKey && e.button === 0) {
      e.preventDefault();
      if (sheet.open) sheet.close();
      if (go.href !== location.href) history.pushState(null, "", go.href);
      show();
      if ("cards" in go.dataset) { book.go = true; draw(); return; }
      if (scrollY > 400) scrollTo({ top: $(".tabs-row").offsetTop - 80 });
      return;
    }
    if (!b) return;
    const d = b.dataset;
    if ("close" in d) sheet.close();
    if ("card" in d) { const raw = openCard(+d.card); if (raw && book.sell && b.closest("#collection")) quote(); }
    if ("auction" in d) { const x = got.auctions.data.auctions.find((i) => i.id === +d.auction); if (x) openSheet({ auction: x }); }
    if ("pack" in d) openSheet({ pack: got.packs.data.packs.find((p) => p.id === +d.pack) });
    if ("kind" in d) { book.kind = d.kind; book.shown = PAGE; draw(); }
    if ("more" in d) { if (at.tab === "team") book.shown += PAGE; else shop.shown += PAGE; draw(); }
    if ("versus" in d) { book.versus = !!d.versus; book.games = 5; drawGames(); }
    if ("moreGames" in d) { book.games += 20; drawGames(); }
    if ("toGames" in d) $("#games").scrollIntoView({ block: "start" });
    if ("open" in d) openPack();
    if ("keep" in d) keep(b);
    if ("keepOne" in d) keep(b, open.card.id);
    if ("sell" in d) quote();
    if ("pick" in d) pickToSell();
    if ("quick" in d) { Object.assign(open, { quick: true, said: "" }); sheetDraw(); if (!open.quote) quote(); }
    if ("quickNo" in d) sheet.close();
    if ("quickYes" in d) quickSell();
    if ("free" in d) { book.free = !!d.free; book.shown = PAGE; draw(); }
    if ("picked" in d) { book.sell = book.free = false; book.shown = PAGE; draw(); }
    if ("rename" in d && me?.club) openSheet({ name: { team: me.team, abbr: me.abbr } });
    if ("step" in d) { const i = $("input", b.parentElement); +d.step > 0 ? i.stepUp() : i.stepDown(); }
    if ("buy" in d) { if (open.sure) bid(open.auction.buy, true); else { open.sure = true; sheetState(); } }
  });
  document.addEventListener("submit", (e) => {
    if (e.target.matches("[data-named]")) { e.preventDefault(); return rename(); }
    if (e.target.matches("[data-list]")) { e.preventDefault(); return list(e.target); }
    if (!e.target.matches("[data-bid]")) return;
    e.preventDefault();
    const n = Math.floor(Number($("input", e.target).value)) || minBid(open.auction);
    bid(n, false);
  });
  const INPUTS = { q: [filters, "q"], sq: [shop, "q"], skind: [shop, "kind"], stier: [shop, "tier"], ssort: [shop, "sort"] };
  view.addEventListener("input", (e) => { const to = INPUTS[e.target.dataset.in]; if (to) { to[0][to[1]] = e.target.value; shop.shown = PAGE; draw(); } });
  sheet.addEventListener("input", (e) => {
    if (!open?.name) return;
    if (e.target.name === "abbr") e.target.value = e.target.value.toUpperCase();
    open.name[e.target.name] = e.target.value;
    $("[data-name]", sheet).textContent = open.name.team; $("[data-abbr]", sheet).textContent = open.name.abbr;
  });
  // This comes late: another card may be open by then.
  sheet.addEventListener("close", () => { if (!sheet.open) open = null; });
  setInterval(() => document.querySelectorAll("[data-ends]").forEach((s) => { const e = +s.dataset.ends; s.textContent = left(e); s.classList.toggle("soon", e - now() < 300); }), 1000);
  addEventListener("popstate", show);
  document.addEventListener("visibilitychange", () => { if (document.hidden) clearTimeout(timer); else refresh(); });
  addEventListener("storage", (e) => { if (e.key === "rs-session") { signedIn = session(); me = null; myTeamOnIce.forget(); account(); show(); } });
  addEventListener("scroll", () => $("#nav").classList.toggle("scrolled", scrollY > 8), { passive: true });

  if (launcher) {
    document.documentElement.classList.add("in-launcher");
    // Its other pages, and the way out, are the launcher's and the browser's.
    document.addEventListener("click", (e) => {
      const a = e.target.closest("a[href]");
      if (!a || a.matches("[data-go]")) return;
      e.preventDefault();
      const to = new URL(a.href);
      parent.postMessage(to.hash === "#signin" ? { signIn: true } : { link: to.origin === location.origin ? to.pathname + to.hash : to.href }, "*");
    }, true);
    addEventListener("message", (e) => {
      if (e.source !== parent) return;
      if (e.data.theme) { launcher.theme = e.data.theme; theme(chosen()); }
      const away = !e.data.shown;
      if (away === !!launcher.away) return;
      launcher.away = away;
      if (away) clearTimeout(timer); else refresh();
    });
  }

  const theme = (v, save) => {
    document.documentElement.dataset.theme = v === "dark" || (v === "system" && matchMedia("(prefers-color-scheme: dark)").matches) ? "dark" : "light";
    [...document.querySelectorAll("#theme button")].forEach((b, i) => { const on = b.dataset.v === v; b.classList.toggle("on", on); b.setAttribute("aria-checked", on); if (on) $(".seg-ink").style.transform = `translateX(${i * 36}px)`; });
    if (save) try { localStorage.setItem("rs-theme", v); } catch {}
  };
  const chosen = () => { if (launcher) return launcher.theme; try { return localStorage.getItem("rs-theme") || "light"; } catch { return "light"; } };
  $("#theme").addEventListener("click", (e) => { const b = e.target.closest("button"); if (b) theme(b.dataset.v, true); });
  matchMedia("(prefers-color-scheme: dark)").addEventListener("change", () => theme(chosen()));
  theme(chosen());
  account();
  show();
  // The card set last: the page works without it, with ratings and names from the server.
  load().then(() => {
    $("#databaseText").textContent = `All ${num(total())} cards, with ratings`;
    $("#fan").innerHTML = stars(3).map(face).join("");
    myTeamOnIce.redraw(); drawn = ""; account(); draw(); if (open) sheetDraw();
  }).catch(() => {});
})();
