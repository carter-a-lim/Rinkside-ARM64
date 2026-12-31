// My Team on the website: the lineup on the ice, as the game's My Team shows it, changed by dragging cards, or by pressing one and
// then where it goes. The server makes each change by the game's own rules (blazeserver hut/lineup.rs) and answers with the whole
// lineup, which is what is drawn: nothing here works out a line, the chemistry or a rating.
window.HutLineup = (() => {
  "use strict";
  const { read, best, wide, logo, esc, fold, POS, SKATER, GOALIE } = window.HutCards;
  const num = (n) => Number(n).toLocaleString("en-US");
  const $ = (s, r) => r.querySelector(s);

  // The game's player types, by number.
  const TYPES = ["", "DFD", "OFD", "EFD", "TWD", "GRN", "PLY", "SNP", "PWF", "TWF", "ENF"], STYLES = ["STD", "HYB", "BUT"];
  const typeOf = (c) => (c.sub === 5 ? STYLES[c.type] : c.sub < 5 ? TYPES[c.type] : "") || "";

  // --- The pages: [slot of the lines, its name, x, y in % of the ice] ---
  const F = [[17, 17, "LW"], [50, 17, "C"], [83, 17, "RW"]], D = [[29, 48, "LD"], [71, 48, "RD"]];
  const at = (slot, [x, y, name]) => ({ slot, name, x, y });
  const five = (n) => [...F, ...D].map((p, i) => at(n + i, p));
  const four = (n) => [[33, 22, "F"], [67, 22, "F"], [29, 56, "LD"], [71, 56, "RD"]].map((p, i) => at(n + i, p));
  const three = (n) => [[50, 22, "F"], [29, 56, "LD"], [71, 56, "RD"]].map((p, i) => at(n + i, p));
  const even = (line, pair) => [...F.map((p, i) => at(3 * line + i, p)), ...D.map((p, i) => at(12 + 2 * pair + i, p)), at(50, [50, 82, "G"]), at(51, [83, 82, "Backup"])];
  const PAGES = [
    ...[0, 1, 2, 3].map((n) => ({ name: `Line ${n + 1}`, slots: even(n, n % 3), line: n, pair: n % 3 })),
    { name: "Power play 1", slots: five(18) }, { name: "Power play 2", slots: five(23) }, { name: "4-man PP 1", slots: four(28) }, { name: "4-man PP 2", slots: four(32) },
    { name: "Penalty kill 1", slots: four(36) }, { name: "Penalty kill 2", slots: four(40) }, { name: "3-man PK 1", slots: three(44) }, { name: "3-man PK 2", slots: three(47) },
    { name: "Shootout", slots: [[17, 24], [50, 24], [83, 24], [33, 62], [67, 62]].map(([x, y], i) => at(54 + i, [x, y, `Shooter ${i + 1}`])) },
    { name: "Extra attackers", slots: [at(52, [33, 40, "First"]), at(53, [67, 40, "Second"])] },
    { name: "Coach", slots: [], coach: true },
  ];
  const LINK = ["none", "red", "yellow", "green"];
  const SAID = ["", "Different leagues", "Same league", "Same team"];

  let host = null, api = null, team = {}, state = null, cards = new Map();
  let page = 0, picked = null, armed = null, target = null, asking = false, sure = false, said = "", good = false;
  const tray = { pos: "", q: "", shown: 40 };

  const cardAt = (slot) => { const i = state.lines[slot]; return i < 0 ? 0 : state.places[i]; };
  const inSquad = (id) => state.places.includes(id);
  const nameOf = (id) => cards.get(id)?.c.name || "";

  function take(next) {
    state = next;
    cards = new Map(next.cards.map((x) => [x.id, { ...x, c: read([x.db, x.sub, x.rating, x.rare, x.team, x.name, 0, x.id]) }]));
    if (picked && !cards.has(picked.card)) picked = null;
    if (armed && !cards.has(armed.card)) armed = null;
  }

  // --- The server ---
  let reads = 0;
  /** Reads the lineup again; false when this server has no such thing. */
  async function refresh() {
    if (asking || drag) return !!state;
    const mine = ++reads, r = await api.own("lineup");
    if (mine !== reads || asking || drag) return !!state;
    if (!r.ok) return !!state;
    const changed = JSON.stringify(r.data) !== JSON.stringify(state);
    if (changed) { take(r.data); draw(); }
    return true;
  }
  async function change(body, done) {
    if (asking || !state) return;
    asking = true; said = ""; sure = false; reads++; armed = target = null; draw();
    const r = await api.own("dress", { ...body, v: state.v });
    if (r.ok) {
      take(r.data); good = true; said = done;
    } else {
      // Refused, or the answer was lost: what the server has now is what counts.
      const now = await api.own("lineup"), before = state.v;
      if (now.ok) take(now.data);
      const lost = r.status === 0 || r.status >= 500;
      good = lost && now.ok && state.v !== before;
      said = good ? done : r.data.error || (r.status === 429 ? "That was a lot of changes at once. Wait a few seconds." : "No answer from the server. Your lineup is as shown.");
    }
    asking = false;
    draw();
    api.changed();
  }

  // --- What a move does: from a slot, a reserve place or the collection, to one of them ---
  const goalieSlot = (slot) => slot === 50 || slot === 51;
  const lines = (slot) => slot < 18 || goalieSlot(slot);
  /** Why `from` can't go to `to`, "" when it can; the server has the last word. */
  function wont(from, to) {
    const c = cards.get(from.card);
    if (!c) return "gone";
    if (to.out) return inSquad(from.card) || state.coach === from.card ? "" : "same";
    if (to.coach) return c.sub === 7 ? "" : "Only a coach goes there.";
    if (c.sub === 7) return "A coach goes behind the bench.";
    if (to.slot != null) {
      if (from.slot === to.slot || cardAt(to.slot) === from.card) return "same";
      if ((c.sub === 5) !== goalieSlot(to.slot)) return c.sub === 5 ? "A goalie can't play there." : "Only a goalie can play there.";
      if (!lines(to.slot) && state.places.indexOf(from.card) >= 20 || !lines(to.slot) && !inSquad(from.card)) return "Put this player in lines 1 to 4 first.";
      return "";
    }
    const there = cards.get(state.places[to.place]);
    if (there?.id === from.card) return "same";
    if (there && state.places.indexOf(from.card) >= 0 && state.places.indexOf(from.card) < 20 && (there.sub === 5) !== (c.sub === 5)) return "A goalie and a skater can't change places.";
    return "";
  }
  function move(from, to) {
    const why = wont(from, to);
    if (why === "same") { armed = target = null; return draw(); }
    if (why) { said = why; good = false; armed = target = null; return draw(); }
    const c = cards.get(from.card), who = c.c.name;
    picked = { card: from.card, slot: to.slot };
    if (to.out) return c.sub === 7 ? change({ op: "coach", card: 0 }, `${who} is back in your collection.`) : change({ op: "remove", card: from.card }, `${who} is out of the lineup.`);
    if (to.coach) return change({ op: "coach", card: from.card }, `${who} is your coach.`);
    if (to.slot == null) return change({ op: "reserve", slot: to.place, card: from.card }, `${who} is a reserve.`);
    if (from.slot != null && lines(from.slot) && lines(to.slot)) return change({ op: "swap", a: from.slot, b: to.slot }, `${who} changed places.`);
    change({ op: "put", slot: to.slot, card: from.card }, `${who} is in the lineup.`);
  }

  // --- Drawing ---
  const flags = (c) => `${c.hurt > 0 ? `<span class="flag bad">Injured, ${c.hurt} ${c.hurt === 1 ? "game" : "games"}</span>` : ""}${c.sub <= 5 && c.uses <= 0 ? `<span class="flag bad">No contracts</span>` : ""}`;
  const isPicked = (id) => (armed || picked)?.card === id;
  /** A place on the page: a card or an empty box, by its data attribute. */
  function box(attr, id, name, style = "") {
    const c = cards.get(id), on = target && attr === target.attr;
    const label = c ? `${name}: ${c.c.name}, ${c.rating}` : `${name}: empty`;
    return `<button type="button" class="spot${c ? "" : " empty"}${c && isPicked(id) ? " picked" : ""}${on ? " target" : ""}" ${attr}${c ? ` data-from="${id}"` : ""} style="${style}" aria-label="${esc(label)}">${c ? wide(c.c, typeOf(c)) + flags(c) : `<span class="hole"><b>+</b>${esc(name)}</span>`}</button>`;
  }
  const STAR = "M10 1l2.7 6 6.5.6-4.9 4.3 1.5 6.4L10 14.9 4.2 18.3l1.5-6.4L.8 7.6 7.3 7z";
  /** The game's stars for a star rating: half a star for about every four points from 55 up. */
  /** The game's own (sub_82F7AAE0): half a star for every three points above 60. */
  const starsOf = (r) => Math.min(5, Math.max(0, Math.floor((r - 60) / 3) / 2));
  const stars = (n) => `<span class="stars" role="img" aria-label="${n} of 5 stars">${[1, 2, 3, 4, 5].map((i) => `<svg viewBox="0 0 20 20"><path d="${STAR}" class="off"/><path d="${STAR}" class="on" style="clip-path:inset(0 ${100 - 100 * Math.min(1, Math.max(0, n - i + 1))}% 0 0)"/></svg>`).join("")}</span>`;
  const bar = (name, n) => `<div class="chem"><p>${name}</p><span class="bar"><i style="width:${n}%"></i></span><b>${n}</b></div>`;

  /** The lines between players: LW-C, C-RW and LW-RW, then the pair and each of it to the goalie. */
  function links(p) {
    if (p.line == null) return "";
    const f = state.links[p.line], d = state.links[4 + p.pair];
    const path = (kind, way, what) => (kind ? `<path d="${way}" class="edge"/><path d="${way}" class="${LINK[kind]}"><title>${what}: ${SAID[kind]}</title></path>` : "");
    return `<svg class="links-svg" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true">
      ${path(f[2], "M17 22C30 37 70 37 83 22", "Wings")}${path(f[0], "M17 17H50", "Left wing and centre")}${path(f[1], "M50 17H83", "Centre and right wing")}
      ${path(d[1], "M29 50C47 54 49 62 49 80", "Left defense and goalie")}${path(d[2], "M71 50C53 54 51 62 51 80", "Right defense and goalie")}${path(d[0], "M29 48H71", "Defense pair")}</svg>`;
  }
  const ICE = `<svg class="ice-lines" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true"><path d="M0 13H100M0 95H100" class="r"/><path d="M0 34H100" class="b"/><ellipse cx="17" cy="73" rx="13" ry="15" class="r"/><ellipse cx="83" cy="73" rx="13" ry="15" class="r"/><path d="M42 95V89H58V95z" class="crease"/></svg>`;

  function info() {
    const p = armed || picked, c = p && cards.get(p.card);
    if (!c) return `<h4>Player info</h4><p class="hint">Press a player to see their ratings and what you can do. Drag a card to move it, or from your collection onto the ice.</p>`;
    const names = c.sub === 5 ? GOALIE : SKATER, off = c.sub === 5 ? 5 : 0, used = inSquad(c.id), place = state.places.indexOf(c.id);
    const rows = c.attrs.map((n, i) => { const up = (state.boosts[off + i] || 0) + c.training[i]; return `<li><b>${n}</b>${names[i]}${up ? `<small class="${up > 0 ? "up" : "down"}">${up > 0 ? "+" : ""}${up}</small>` : ""}</li>`; }).join("");
    const busy = asking ? "disabled" : "";
    const acts = armed ? `<p class="hint">Now press where ${esc(c.c.name)} goes.</p><button type="button" class="pill line wide" data-act="cancel">Cancel</button>`
      : c.sub === 7 ? (state.coach === c.id ? `<button type="button" class="pill line wide" data-act="out" ${busy}>Remove coach</button>` : `<button type="button" class="pill wide" data-act="hire" ${busy}>Make this your coach</button>`)
      : `<button type="button" class="pill wide" data-act="move" ${busy}>${used ? "Move or swap" : "Put in the lineup"}</button>${used ? `<button type="button" class="pill line wide" data-act="replace" ${busy}>Replace from collection</button>${place < 20 && state.places.indexOf(0, 20) >= 20 ? `<button type="button" class="pill line wide" data-act="bench" ${busy}>Move to reserves</button>` : ""}<button type="button" class="pill line wide" data-act="out" ${busy}>Remove from lineup</button>` : ""}`;
    return `<h4>${c.sub === 7 ? "Coach" : "Player info"}</h4><div class="who">${wide(c.c, typeOf(c))}</div><p class="who-name">${esc(c.c.name)}</p>${rows ? `<ul class="attrs">${rows}</ul>` : `<p class="hint">${esc(c.c.sub)}</p>`}
      ${c.sub <= 5 ? `<p class="hint">Salary ${num(c.salary)}, ${c.uses} ${c.uses === 1 ? "contract" : "contracts"} left</p>` : ""}${flags(c)}<div class="acts">${acts}<button type="button" class="pill line wide" data-act="see">See or sell the card</button></div>`;
  }

  function trayList() {
    const q = fold(tray.q.trim()), coach = PAGES[page].coach;
    return [...cards.values()].filter((c) => (coach ? c.sub === 7 && c.id !== state.coach : c.sub <= 5 && !inSquad(c.id)) && (!q || c.c.text.includes(q))
      && (coach || !tray.pos || (tray.pos === "F" ? c.sub < 3 : tray.pos === "D" ? c.sub === 3 || c.sub === 4 : c.sub === +tray.pos))).sort((a, b) => best(a.c, b.c));
  }
  function drawTray() {
    const all = trayList(), el = $("[data-tray]", host);
    const html = all.slice(0, tray.shown).map((c) => `<button type="button" class="spot${isPicked(c.id) ? " picked" : ""}" data-from="${c.id}" aria-label="${esc(`${c.c.name}, ${POS[c.sub] || "coach"}, ${c.rating}`)}">${wide(c.c, typeOf(c))}${flags(c)}<span class="spot-name">${esc(c.c.last || c.c.name)}</span></button>`).join("")
      + (all.length > tray.shown ? `<button type="button" class="pill line" data-act="more">Show more (${num(all.length - tray.shown)})</button>` : "") || `<p class="hint">${tray.q || tray.pos ? "No card matches." : "Everybody you have is in the lineup."}</p>`;
    if (el.dataset.html !== html) { el.innerHTML = html; el.dataset.html = html; }
  }

  const FILTERS = [["", "All"], ["F", "Forwards"], ["0", "C"], ["1", "LW"], ["2", "RW"], ["D", "Defense"], ["3", "LD"], ["4", "RD"], ["5", "Goalies"]];
  function draw() {
    if (!host || !state || drag) return;
    const p = PAGES[page], keep = document.activeElement?.dataset?.key;
    const holes = state.places.slice(0, 20).filter((x) => !x).length, gaps = state.lines.filter((x) => x < 0).length;
    const cannot = holes ? `Your lineup is ${holes} ${holes === 1 ? "player" : "players"} short. The game won't start a match until it's full.` : gaps ? `${gaps} ${gaps === 1 ? "place on a line is" : "places on your lines are"} empty. The game won't start a match until they're filled.` : "";
    const live = state.live === "playing" ? "You're in a game or a search right now. Changes count from the next one." : state.live === "open" ? "Your game is open. It shows changes made here the next time you open My Team in it." : "";
    const chem = p.line != null ? bar("Line Chemistry", state.line_chemistry[p.line]) + bar("Pair Chemistry", state.line_chemistry[4 + p.pair]) : "";
    const html = `<div class="mt-bar"><button type="button" class="turn" data-act="prev" aria-label="Previous line">&lsaquo;</button><label class="sr" for="mtPage">Line</label><select id="mtPage" data-page data-key="page">${PAGES.map((x, i) => `<option value="${i}" ${i === page ? "selected" : ""}>${x.name}</option>`).join("")}</select><button type="button" class="turn" data-act="next" aria-label="Next line">&rsaquo;</button>
        <span class="ticks" aria-hidden="true">${PAGES.map((_, i) => `<i class="${i === page ? "on" : ""}"></i>`).join("")}</span></div>
      <div class="mt-main"><aside class="mt-team"><h4>${esc(team.name || state.name)}</h4>${logo(team.logo, team.abbr || team.name || "")}${stars(starsOf(state.star))}<p class="k">Salary</p><p class="v">${num(state.salary)}</p>${bar("Team Chemistry", state.chemistry)}${chem}
        <dl><div><dt>Offence</dt><dd>${state.offence}</dd></div><div><dt>Defence</dt><dd>${state.defence}</dd></div><div><dt>Goalies</dt><dd>${state.goalies}</dd></div></dl>
        <button type="button" class="pill wide${sure ? " sure" : ""}" data-act="best" data-key="best" ${asking ? "disabled" : ""}>${sure ? "Yes, change my lineup" : "Equip Best Team"}</button></aside>
        <div class="ice-box"><div class="ice-sheet">${ICE}${links(p)}${p.coach ? box("data-coach", state.coach, "Coach", "left:50%;top:45%") : p.slots.map((s) => box(`data-slot="${s.slot}"`, cardAt(s.slot), s.name, `left:${s.x}%;top:${s.y}%`)).join("")}</div></div>
        <aside class="mt-info">${info()}</aside></div>
      <p class="mt-said ${good ? "good" : ""}" role="status">${asking ? "Saving" : esc(said)}</p>${cannot ? `<p class="mt-note bad">${cannot}</p>` : ""}
      <div class="mt-part"><h4>Reserves</h4><div class="dock">${state.places.slice(20).map((id, i) => box(`data-place="${20 + i}"`, id, `Reserve ${i + 1}`)).join("")}</div>${live ? `<p class="mt-note">${live}</p>` : ""}</div>
      <div class="mt-part" data-out><div class="tray-head"><h4>${p.coach ? "Your coaches" : "Not in your lineup"}</h4>${p.coach ? "" : `<div class="tray-pos" role="group" aria-label="Position">${FILTERS.map(([k, t]) => `<button type="button" data-pos="${k}" data-key="pos${k}" aria-pressed="${tray.pos === k}">${t}</button>`).join("")}</div>`}<input data-find data-key="find" value="${esc(tray.q)}" placeholder="Find a player or team" aria-label="Find a player or team" autocomplete="off" spellcheck="false"></div>
        <div class="tray" data-tray></div></div>`;
    if (host.dataset.html !== html) {
      const el = document.activeElement, caret = keep === "find" ? el.selectionStart : 0;
      host.innerHTML = html; host.dataset.html = html;
      const back = keep && host.querySelector(`[data-key="${keep}"]`);
      if (back) { back.focus({ preventScroll: true }); if (keep === "find") back.setSelectionRange(caret, caret); }
    }
    host.classList.toggle("asking", asking);
    drawTray();
  }

  // --- Pressing: a card is picked; with one armed (or an empty place chosen) the next press is where it goes ---
  const placeOf = (el) => (el.dataset.slot != null ? { slot: +el.dataset.slot, attr: `data-slot="${el.dataset.slot}"` } : el.dataset.place != null ? { place: +el.dataset.place, attr: `data-place="${el.dataset.place}"` } : "coach" in el.dataset ? { coach: true, attr: "data-coach" } : null);
  const sourceOf = (el) => (el.dataset.from ? { card: +el.dataset.from, ...(el.dataset.slot != null ? { slot: +el.dataset.slot } : {}) } : null);
  function press(el) {
    if (asking) return;
    said = ""; sure = false;
    const to = placeOf(el), from = sourceOf(el);
    if (armed && to) return move(armed, to);
    if (target && from && !to) return move(from, target);
    if (from) { picked = from; armed = target = null; return draw(); }
    if (to) { target = to; picked = armed = null; aim(to); }
  }
  /** The collection shows who can take the place. */
  function aim(to) {
    if (to.slot != null && !lines(to.slot)) { target = null; said = "Pick somebody from lines 1 to 4: press the player, then Move or swap."; good = false; return draw(); }
    const c = cards.get(to.slot != null ? cardAt(to.slot) : state.places[to.place]), p = to.slot != null && PAGES[page].slots.find((s) => s.slot === to.slot);
    tray.pos = c ? String(c.sub) : p ? (goalieSlot(to.slot) ? "5" : String(POS.indexOf(p.name))) : "";
    tray.q = ""; tray.shown = 40;
    draw();
    $("[data-out]", host).scrollIntoView({ block: "nearest", behavior: "smooth" });
  }
  function act(what) {
    const c = picked && cards.get(picked.card);
    if (what === "prev" || what === "next") return turn((page + (what === "next" ? 1 : PAGES.length - 1)) % PAGES.length);
    if (what === "more") { tray.shown += 60; return drawTray(); }
    if (what === "cancel") { armed = null; return draw(); }
    if (what === "best") { if (!sure) { sure = true; said = ""; return draw(); } return change({ op: "best" }, "Your best players are in the lineup, on lines the game's Line Assistant would make."); }
    if (!c) return;
    if (what === "see") return api.see(c.id);
    if (what === "move") { armed = { ...picked }; return draw(); }
    if (what === "hire") return move(picked, { coach: true });
    if (what === "out") return move(picked, { out: true });
    if (what === "bench") return move(picked, { place: state.places.indexOf(0, 20) });
    if (what === "replace") {
      const i = state.places.indexOf(c.id), slot = i < 20 ? state.lines.findIndex((l, s) => l === i && lines(s)) : -1;
      target = i >= 20 ? { place: i, attr: `data-place="${i}"` } : slot >= 0 ? { slot, attr: `data-slot="${slot}"` } : null;
      if (target) aim(target);
    }
  }
  function turn(n) { page = n; target = null; if (!!PAGES[n].coach !== (cards.get(picked?.card)?.sub === 7)) picked = null; tray.shown = 40; draw(); }

  // --- Dragging, by mouse, pen or a finger held still for a moment (a moving one scrolls the page) ---
  let drag = null, held = null, dragged = false;
  const HOLD = 230, SLOP = 7;
  function start(e) {
    const el = e.target.closest("[data-from]");
    if (!el || e.button > 0 || asking || held || drag) return;
    held = { el, id: e.pointerId, x: e.clientX, y: e.clientY, touch: e.pointerType === "touch", timer: 0 };
    if (held.touch) held.timer = setTimeout(() => held && lift(held.x, held.y), HOLD);
  }
  function lift(x, y) {
    const { el, id } = held, r = el.getBoundingClientRect(), ghost = el.cloneNode(true);
    drag = { from: sourceOf(el), id, ghost, el, x, y, dx: r.width / 2, dy: r.height / 2, over: null };
    held = null;
    ghost.className = "spot ghost"; ghost.removeAttribute("style"); ghost.style.width = `${r.width}px`;
    host.append(ghost);
    el.classList.add("lifted"); host.classList.add("dragging");
    host.querySelectorAll("[data-slot],[data-place],[data-coach]").forEach((t) => { const why = wont(drag.from, placeOf(t)); t.classList.add(!why ? "can" : why === "same" ? "self" : "cannot"); });
    follow(x, y);
    drag.scroll = setInterval(() => { const m = 90, by = drag.y < m ? drag.y - m : drag.y > innerHeight - m ? drag.y - innerHeight + m : 0; if (by) { scrollBy(0, by / 4); follow(drag.x, drag.y); } }, 16);
  }
  function under(x, y) {
    const el = document.elementFromPoint(x, y);
    return el && host.contains(el) ? el.closest("[data-slot],[data-place],[data-coach]") || el.closest("[data-out]") : null;
  }
  function follow(x, y) {
    Object.assign(drag, { x, y });
    drag.ghost.style.transform = `translate(${x - drag.dx}px,${y - drag.dy}px)`;
    const over = under(x, y);
    if (over !== drag.over) { drag.over?.classList.remove("over"); over?.classList.add("over"); drag.over = over; }
  }
  function moved(e) {
    if (held && e.pointerId === held.id && Math.hypot(e.clientX - held.x, e.clientY - held.y) > SLOP) {
      if (held.touch) { clearTimeout(held.timer); held = null; return; }
      lift(e.clientX, e.clientY);
    }
    if (drag && e.pointerId === drag.id) { e.preventDefault(); follow(e.clientX, e.clientY); }
  }
  function drop(e, cancel) {
    if (held && e.pointerId === held.id) { clearTimeout(held.timer); held = null; }
    if (!drag || e.pointerId !== undefined && e.pointerId !== drag.id) return;
    const { from, over, ghost, scroll } = drag;
    clearInterval(scroll); ghost.remove(); drag = null; host.classList.remove("dragging"); host.dataset.html = "";
    // The press that ends a drag is not a press on the card.
    dragged = true; setTimeout(() => { dragged = false; }, 0);
    if (cancel || !over) return draw();
    said = "";
    move(from, "out" in over.dataset ? { out: true } : placeOf(over));
  }
  addEventListener("pointermove", moved, { passive: false });
  addEventListener("pointerup", (e) => drop(e, false));
  addEventListener("pointercancel", (e) => drop(e, true));
  addEventListener("touchmove", (e) => { if (drag) e.preventDefault(); }, { passive: false });
  addEventListener("keydown", (e) => { if (e.key !== "Escape") return; if (drag) drop({}, true); else if (armed || target || sure) { armed = target = null; sure = false; draw(); } });

  function wire(el) {
    el.addEventListener("pointerdown", start);
    el.addEventListener("dragstart", (e) => e.preventDefault());
    el.addEventListener("contextmenu", (e) => { if (drag || held) e.preventDefault(); });
    el.addEventListener("click", (e) => {
      if (dragged) return;
      const b = e.target.closest("button");
      if (!b) return;
      if (b.dataset.act) return act(b.dataset.act);
      if (b.dataset.pos != null) { tray.pos = b.dataset.pos; tray.shown = 40; return draw(); }
      if (b.matches(".spot")) press(b);
    });
    el.addEventListener("change", (e) => { if ("page" in e.target.dataset) turn(+e.target.value); });
    el.addEventListener("input", (e) => { if ("find" in e.target.dataset) { tray.q = e.target.value; tray.shown = 40; drawTray(); } });
  }
  return {
    /** `own` asks the server, `changed` follows a change, `see` opens a card. */
    setup(with_) { api = with_; },
    refresh,
    /** Draws in `el`, for the team {name, abbr, logo}; false: nothing to draw yet. */
    mount(el, of) {
      if (!state) return false;
      team = of;
      if (el !== host) { host = el; delete host.dataset.html; wire(el); }
      draw();
      return true;
    },
    has: () => !!state,
    /** Whoever signs in next has another team. */
    forget() { state = null; picked = armed = target = null; page = 0; said = ""; },
    dragging: () => !!drag,
    redraw() { if (state) { take(state); if (host) host.dataset.html = ""; draw(); } },
  };
})();
