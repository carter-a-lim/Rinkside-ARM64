// HUT cards as the page draws them. What a card is (name, ratings, picture) comes from the card database site; the server
// sends the card's number and what is its own: [DBID, sub type, rating, rare, team, player's name, mark, id].
window.HutCards = (() => {
  "use strict";
  const SITE = "https://rinkside-hut-db.vercel.app/";
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
  // Search text: no accents, no case ("slafkovsky" finds Slafkovský).
  const fold = (s) => s.normalize("NFKD").replace(/[\u0300-\u036f]/g, "").replace(/ø/gi, "o").replace(/ł/gi, "l").replace(/æ/gi, "ae").toLowerCase();
  const POS = ["C", "LW", "RW", "LD", "RD", "G"];
  const SKATER = ["SKT", "SHT", "HND", "CHK", "DEF"], GOALIE = ["HGH", "LOW", "QCK", "POS", "RBC"];
  const KINDS = { players: "Players", coaches: "Coaches", jerseys: "Jerseys", logos: "Logos", training: "Training", healing: "Healing", arenas: "Arenas", other: "Other" };
  const SETS = ["", "Legacy", "Legend"], TIERS = ["", "Bronze", "Silver", "Gold"];
  const kindOf = (t) => (t <= 5 ? "players" : t === 7 ? "coaches" : t === 11 ? "jerseys" : t === 13 ? "logos" : t >= 51 && t <= 81 ? "training"
    : t >= 211 && t <= 214 ? "healing" : t === 12 ? "arenas" : "other");
  // The servers' own rules (hut/mod.rs grade, salary).
  const tierOf = (rating, rare) => (rating >= 80 || (!rating && rare) ? 3 : rating >= 70 ? 2 : 1);
  const salary = (a) => Math.round(a.reduce((x, y) => x + y) ** 3 / 500000) - 5;

  let D = null;
  const known = new Map();
  /** The card set; without it cards still have their rating and name. */
  async function load() {
    const r = await fetch(SITE + "data/cards.json");
    if (!r.ok) throw r.status;
    const d = await r.json();
    for (const k of ["players", "jerseys", "logos", "training", "coaches", "healing", "arenas"]) for (const c of d[k]) known.set(c[0], c);
    D = d;
  }
  const team = (id) => (D && D.teams[id]) || null;
  const boosts = (list) => list.map((n, i) => (n ? `${(i < 5 ? SKATER : GOALIE)[i % 5]} ${n > 0 ? "+" : ""}${n}` : "")).filter(Boolean);

  function read([db, sub, rating, rare, tm, name, mark = 0, id = 0]) {
    const kind = kindOf(sub), k = known.get(db);
    const c = { db, id, kind, rating, rare: !!rare, tier: tierOf(rating, rare), mark, team: null, name: name || KINDS[kind].replace(/s$/, ""), sub: "", worth: 0 };
    if (kind === "players") {
      Object.assign(c, { pos: sub, team: tm, first: "", last: c.name, at: null, set: db >> 28 === 2 ? 2 : 0, photo: 0 });
      if (k) Object.assign(c, { first: k[1], last: k[2], name: `${k[1]} ${k[2]}`, nation: k[5], at: k.slice(7, 12), set: k[13], photo: k[15] });
      c.worth = rating * 1e4 + c.set * 2e3 + c.rare * 1e3 + (c.at ? c.at.reduce((x, y) => x + y) : 0);
    } else if (k) {
      const amount = kind === "training" ? k[3] : k[2];
      if (kind === "jerseys") Object.assign(c, { team: k[1], sub: k[2], away: k[3], alt: k[4], name: team(k[1]).n });
      if (kind === "logos") Object.assign(c, { team: k[1], name: team(k[1]).n, sub: D.leagues[team(k[1]).l] });
      if (kind === "training") Object.assign(c, { team: k[4], amount, name: k[2], sub: amount ? `${k[1]} training` : k[1], worth: amount || (k[4] != null ? 99 : 0) });
      if (kind === "coaches") Object.assign(c, { name: `${k[1]} ${k[2]}`, sub: boosts(k[4]).join(", "), worth: k[4].reduce((x, y) => x + y) });
      if (kind === "healing") Object.assign(c, { amount, name: k[1], sub: `Injury ${amount} ${amount === 1 ? "game" : "games"} shorter`, worth: amount });
      if (kind === "arenas") Object.assign(c, { name: k[1], sub: "Arena" });
      if (kind === "jerseys" || kind === "logos") c.worth = -team(k[1]).l; // NHL first
      c.worth += c.rare * 1e3;
    }
    c.text = fold(`${c.name} ${c.sub} ${team(c.team)?.n || ""}`);
    return c;
  }
  const ORDER = Object.keys(KINDS);
  /** Best first: players by rating, then legends and rares; items after them. */
  const best = (a, b) => ORDER.indexOf(a.kind) - ORDER.indexOf(b.kind) || b.worth - a.worth || a.name.localeCompare(b.name) || a.sub.localeCompare(b.sub) || a.db - b.db;

  const ink = (hex) => { const [r, g, b] = [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16)); return r * 299 + g * 587 + b * 114 > 150000 ? "#111" : "#fff"; };
  const picture = (id) => {
    const t = team(id);
    if (!t) return "";
    return t.p ? `<img src="${SITE}img/teams/${Number(id)}.webp" alt="" loading="lazy">`
      : `<span class="crest" style="background:${t.c[0]};color:${ink(t.c[0])}"><span>${esc(/^L\d/.test(t.a) ? t.n[0] : t.a)}</span></span>`;
  };
  /** A team's logo in its box; `letters` when it has none. */
  const logo = (id, letters = "") => `<span class="mark-pic">${picture(id) || `<span class="crest" style="background:var(--ground-3)">${esc(letters.slice(0, 3))}</span>`}</span>`;
  const SHAPE = `<svg class="shape" viewBox="0 0 100 100" fill="currentColor" aria-hidden="true"><circle cx="50" cy="38" r="21"/><path d="M12 100c2-25 17-36 38-36s36 11 38 36z"/></svg>`;
  // A jersey in the team's two colours: the game's own pictures aren't ours to publish.
  const jersey = (c) => {
    const [a, b] = team(c.team).c, body = c.away ? "#fafaf7" : c.alt ? b : a, trim = c.away || c.alt ? a : b;
    return `<span class="jersey"><svg viewBox="0 0 108 104" aria-hidden="true"><path d="M38 6l-20 8L3 74l17 6 8-28v46h52V52l8 28 17-6-15-60-20-8c-3 8-29 8-32 0z" fill="${body}" stroke="rgba(128,128,128,.55)" stroke-width="1.5" stroke-linejoin="round"/><path d="M28 84h52v7H28zM6.2 61l17.3 5.5-2 7L4.5 68zM101.8 61l-17.3 5.5 2 7L103.5 68z" fill="${trim}"/><path d="M38 6c3 8 29 8 32 0" fill="none" stroke="${trim}" stroke-width="4"/></svg>${team(c.team).p ? picture(c.team) : ""}</span>`;
  };
  const itemPicture = (c) => (c.kind === "jerseys" && team(c.team) ? jersey(c) : c.team != null && team(c.team) ? picture(c.team) : c.amount ? `<span class="plus">+${c.amount}</span>`
    : `<span class="crest" style="background:#e1e1db"><span>${esc(c.name.split(" ").map((w) => w[0]).join("").slice(0, 2))}</span></span>`);

  /** The card's face. */
  function face(c) {
    const colour = team(c.team)?.c[0] || "#77776f";
    if (c.kind !== "players") return `<span class="hc item g${c.tier}${c.rare ? " rare" : ""}" style="--team:${colour}"><span class="ice"><span class="pic">${itemPicture(c)}</span></span><span class="nm"><b>${esc(c.name)}</b><small>${esc(c.sub)}</small></span></span>`;
    const names = c.pos === 5 ? GOALIE : SKATER;
    return `<span class="hc g${c.tier}${c.rare ? " rare" : ""}${c.set === 2 ? " legend" : ""}" style="--team:${colour}"><span class="ice"><span class="num"><b>${c.rating}</b><span>${POS[c.pos]}</span>${team(c.team) ? logo(c.team) : ""}</span>${c.set ? `<span class="label">${SETS[c.set].toUpperCase()}</span>` : ""}${c.photo
      ? `<img class="photo${c.photo === 2 ? " round" : ""}" src="${SITE}img/players/${c.db % 16777216}.webp" alt="" loading="lazy">` : SHAPE}</span><span class="nm"><small>${esc(c.first) || "&nbsp;"}</small><b>${esc(c.last)}</b></span>${c.at
      ? `<span class="cats">${c.at.map((n, i) => `<span><b>${n}</b><span>${names[i]}</span></span>`).join("")}</span>` : ""}</span>`;
  }
  /** A player's or coach's card as the lines of the game's My Team show it: league, position and type beside the picture. */
  function wide(c, type) {
    const t = team(c.team);
    const pic = c.kind === "coaches" ? itemPicture(c) : c.photo ? `<img class="photo" src="${SITE}img/players/${c.db % 16777216}.webp" alt="" draggable="false">` : SHAPE;
    return `<span class="wc g${c.tier}"><span class="wc-side"><i>${esc(c.set ? SETS[c.set] : t ? D.leagues[t.l].slice(0, 4) : "")}</i><span>${c.kind === "coaches" ? "HC" : POS[c.pos]}</span><span>${esc(type)}</span><b>${c.rating || ""}</b></span>
      <span class="wc-pic">${t ? logo(c.team) : ""}${pic}</span></span>`;
  }
  document.addEventListener("error", (e) => { if (e.target instanceof HTMLImageElement && e.target.classList.contains("photo")) e.target.outerHTML = SHAPE; }, true);

  /** [label, value] lines about a card. */
  function facts(c) {
    const t = team(c.team), out = [["Card", c.kind === "players" ? `${TIERS[c.tier]}${c.rare ? ", rare" : ""}${c.set ? `, ${SETS[c.set]}` : ""}` : `${KINDS[c.kind]}${c.rare ? ", rare" : ""}`]];
    if (t) out.push(["Team", t.n], ["League", D.leagues[t.l]]);
    if (c.nation != null) out.push(["Nation", D.nations[c.nation]]);
    if (c.at) out.push(["Salary", salary(c.at)]);
    return out;
  }
  const link = (c) => `${SITE}?${c.kind === "players" ? "" : `view=${c.kind}&`}card=${c.db}`;
  /** The highest rated current players with a photo, one a team. */
  function stars(n) {
    const teams = new Set(), all = (D ? D.players : []).filter((k) => !k[13] && k[15] === 1).sort((a, b) => b[6] - a[6]);
    return all.filter((k) => !teams.has(k[4]) && teams.add(k[4])).slice(0, n).map((k) => read([k[0], k[3], k[6], k[12], k[4], ""]));
  }
  return { load, read, best, face, wide, logo, facts, link, stars, esc, fold, POS, SKATER, GOALIE, KINDS, total: () => (D ? D.total : 0), has: (c) => known.has(c.db) };
})();
