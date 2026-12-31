// The launcher window. The Rust side (src/app.rs) sends one state object
// whenever anything changes (the "state" event); this draws it, and every
// button, field and switch goes back as call(action, args). Nothing here
// decides anything the Rust side should.

(() => {
  "use strict";

  const TAURI = window.__TAURI__;
  // A browser preview (scripts outside this folder) can stand in for Tauri.
  const bridge = TAURI
    ? { invoke: TAURI.core.invoke, listen: TAURI.event.listen, win: TAURI.window.getCurrentWindow() }
    : window.RS_PREVIEW;

  const $ = (s, r = document) => r.querySelector(s);
  const $$ = (s, r = document) => [...r.querySelectorAll(s)];
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
  // Inside an avatar circle: the Discord picture, or the first letter.
  const face = (pic, initial) => pic ? `<img src="${esc(pic)}" alt="" loading="lazy" data-i="${esc(initial || "?")}">` : esc(initial || "?");
  // A picture that won't load (Discord drops old ones): the letter instead, or no corner circle.
  document.addEventListener("error", (e) => {
    const img = e.target;
    if (!(img instanceof HTMLImageElement) || img.dataset.i === undefined) return;
    if (img.parentElement && img.parentElement.classList.contains("corner")) img.parentElement.remove();
    else img.replaceWith(document.createTextNode(img.dataset.i || "?"));
  }, true);
  const reduceMotion = matchMedia("(prefers-reduced-motion: reduce)");

  // --- Icons ---------------------------------------------------------------

  const P = {
    coffee: '<path d="M6 7.5h12l-1.4 12.2a1.5 1.5 0 0 1-1.5 1.3H8.9a1.5 1.5 0 0 1-1.5-1.3z"/><path d="M5 7.5h14"/><path d="M7 7.5l.6-2.6A1.5 1.5 0 0 1 9 3.8h6a1.5 1.5 0 0 1 1.4 1.1l.6 2.6"/><path d="M7.4 12.5c2-.9 3.4.6 5.2-.2 1.3-.6 2.4-.4 3.8.2"/>',
    users: '<circle cx="9" cy="8" r="3.5"/><path d="M2.5 20c0-3.6 2.9-6 6.5-6s6.5 2.4 6.5 6"/><path d="M15.5 4.6a3.5 3.5 0 0 1 0 6.8"/><path d="M18 14.3c2.1.8 3.5 2.9 3.5 5.7"/>',
    user: '<circle cx="12" cy="8" r="4"/><path d="M4 21c0-4.4 3.6-7 8-7s8 2.6 8 7"/>',
    refresh: '<path d="M20 11a8 8 0 0 0-14.6-4.5L4 8"/><path d="M4 4v4h4"/><path d="M4 13a8 8 0 0 0 14.6 4.5L20 16"/><path d="M20 20v-4h-4"/>',
    panel: '<rect x="3" y="4" width="18" height="16"/><path d="M15 4v16"/>',
    plus: '<path d="M12 5v14"/><path d="M5 12h14"/>',
    x: '<path d="M6 6l12 12"/><path d="M18 6L6 18"/>',
    check: '<path d="M5 12.5l4.5 4.5L19 7.5"/>',
    chev: '<path d="M6 9l6 6 6-6"/>',
    disc: '<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="2.5"/>',
    folder: '<path d="M3 6h6l2 2h10v11H3z"/>',
    external: '<path d="M14 4h6v6"/><path d="M20 4l-9 9"/><path d="M18 14v6H4V6h6"/>',
    server: '<rect x="3" y="4" width="18" height="7"/><rect x="3" y="13" width="18" height="7"/><path d="M7 7.5h.01"/><path d="M7 16.5h.01"/>',
    winMin: '<path d="M5 12h14"/>',
    winMax: '<rect x="5.5" y="5.5" width="13" height="13"/>',
    winRestore: '<rect x="5.5" y="8.5" width="10" height="10"/><path d="M8.5 8.5v-3h10v10h-3"/>',
    winClose: '<path d="M6 6l12 12"/><path d="M18 6L6 18"/>',
  };
  // The website's own arrows (heavier, square ends, 32 grid).
  const P32 = {
    arrow: '<path d="M3 16h24M18 7l9 9-9 9"/>',
    down: '<path d="M16 3v21M7 15l9 9 9-9M4 29h24"/>',
    play: '<path d="M8 4v24l20-12z" fill="currentColor" stroke-linejoin="miter"/>',
  };
  // Filled marks (24 grid): Discord's logo, for its sign-in buttons.
  const FILLED = {
    discord: '<path d="M20.317 4.3698a19.7913 19.7913 0 00-4.8851-1.5152.0741.0741 0 00-.0785.0371c-.211.3753-.4447.8648-.6083 1.2495-1.8447-.2762-3.68-.2762-5.4868 0-.1636-.3933-.4058-.8742-.6177-1.2495a.077.077 0 00-.0785-.037 19.7363 19.7363 0 00-4.8852 1.515.0699.0699 0 00-.0321.0277C.5334 9.0458-.319 13.5799.0992 18.0578a.0824.0824 0 00.0312.0561c2.0528 1.5076 4.0413 2.4228 5.9929 3.0294a.0777.0777 0 00.0842-.0276c.4616-.6304.8731-1.2952 1.226-1.9942a.076.076 0 00-.0416-.1057c-.6528-.2476-1.2743-.5495-1.8722-.8923a.077.077 0 01-.0076-.1277c.1258-.0943.2517-.1923.3718-.2914a.0743.0743 0 01.0776-.0105c3.9278 1.7933 8.18 1.7933 12.0614 0a.0739.0739 0 01.0785.0095c.1202.099.246.1981.3728.2924a.077.077 0 01-.0066.1276 12.2986 12.2986 0 01-1.873.8914.0766.0766 0 00-.0407.1067c.3604.698.7719 1.3628 1.225 1.9932a.076.076 0 00.0842.0286c1.961-.6067 3.9495-1.5219 6.0023-3.0294a.077.077 0 00.0313-.0552c.5004-5.177-.8382-9.6739-3.5485-13.6604a.061.061 0 00-.0312-.0286zM8.02 15.3312c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9555-2.4189 2.157-2.4189 1.2108 0 2.1757 1.0952 2.1568 2.419 0 1.3332-.9555 2.4189-2.1569 2.4189zm7.9748 0c-1.1825 0-2.1569-1.0857-2.1569-2.419 0-1.3332.9554-2.4189 2.1569-2.4189 1.2108 0 2.1757 1.0952 2.1568 2.419 0 1.3332-.946 2.4189-2.1568 2.4189z"/>',
  };
  function icon(name) {
    if (FILLED[name]) {
      return `<svg class="ic" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">${FILLED[name]}</svg>`;
    }
    if (P32[name]) {
      return `<svg class="ic" viewBox="0 0 32 32" fill="none" stroke="currentColor" stroke-width="3" aria-hidden="true">${P32[name]}</svg>`;
    }
    const w = name.startsWith("win") ? 1.3 : 2;
    return `<svg class="ic" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="${w}" stroke-linecap="square" aria-hidden="true">${P[name] || ""}</svg>`;
  }
  function fillIcons(root = document) {
    $$("i[data-i]", root).forEach((el) => { el.outerHTML = icon(el.dataset.i); });
  }

  // --- Talking to the Rust side -----------------------------------------------

  let S = null;
  let lastJson = "";

  function call(action, args = {}) {
    return bridge.invoke("call", { action, args }).then(apply).catch((e) => console.error("call", action, e));
  }
  function apply(next) {
    if (!next) return;
    const json = JSON.stringify(next);
    if (json === lastJson) return;
    lastJson = json;
    S = next;
    render();
  }

  // Small DOM helpers that only touch what changed (so focus, hover and
  // running animations are left alone).
  function setText(el, v) { v = String(v ?? ""); if (el.textContent !== v) el.textContent = v; }
  function show(el, on) { if (el.hidden === !!on) el.hidden = !on; }
  function setVal(input, v) { if (document.activeElement !== input && input.value !== v) input.value = v; }
  function rebuild(el, key, make) { if (el._key !== key) { el._key = key; el.innerHTML = make(); fillIcons(el); } }
  const held = (el) => el._hold && el._hold > Date.now();
  const hold = (el, ms = 900) => { el._hold = Date.now() + ms; };

  // --- Controls ---------------------------------------------------------------

  // Apple's switch. Flips at once; the Rust side's answer confirms it.
  function Switch(el, onToggle) {
    el.setAttribute("role", "switch");
    el.setAttribute("aria-checked", "false");
    el.innerHTML = '<span class="knob"></span>';
    el.addEventListener("click", () => {
      const on = el.getAttribute("aria-checked") !== "true";
      el.setAttribute("aria-checked", String(on));
      hold(el);
      onToggle(on);
    });
    return {
      set(on, enabled = true) {
        el.disabled = !enabled;
        if (!held(el)) el.setAttribute("aria-checked", String(!!on));
      },
    };
  }

  // A dropdown: the current choice on a rule, a menu that drops out of it.
  let openMenu = null;
  function closeMenu() {
    if (!openMenu) return;
    const { menu, btn } = openMenu;
    openMenu = null;
    btn.classList.remove("open");
    btn.setAttribute("aria-expanded", "false");
    menu.classList.add("closing");
    menu.addEventListener("animationend", () => menu.remove(), { once: true });
    setTimeout(() => menu.remove(), 300);
  }
  function Select(host, onPick) {
    host.innerHTML = `<button type="button" class="select-btn" aria-haspopup="listbox" aria-expanded="false"><span></span>${icon("chev")}</button>`;
    const btn = host.firstElementChild;
    const label = btn.firstElementChild;
    let options = [];
    let index = 0;
    const paint = () => setText(label, options[index] ?? "");
    function pick(i) {
      index = i;
      paint();
      hold(btn);
      closeMenu();
      onPick(i);
      btn.focus({ preventScroll: true });
    }
    btn.addEventListener("click", (e) => {
      e.stopPropagation();
      if (openMenu && openMenu.btn === btn) { closeMenu(); return; }
      closeMenu();
      const menu = document.createElement("div");
      menu.className = "menu";
      menu.setAttribute("role", "listbox");
      menu.innerHTML = options.map((o, i) =>
        `<button type="button" role="option" data-i="${i}" class="${i === index ? "on" : ""}"><span>${esc(o)}</span>${i === index ? icon("check") : ""}</button>`).join("");
      document.body.appendChild(menu);
      const r = btn.getBoundingClientRect();
      const h = menu.offsetHeight;
      const below = innerHeight - r.bottom - 12;
      menu.style.minWidth = r.width + "px";
      menu.style.left = Math.min(r.left, innerWidth - menu.offsetWidth - 12) + "px";
      if (below < h && r.top > below) {
        menu.classList.add("up");
        menu.style.top = Math.max(12, r.top - h - 6) + "px";
      } else {
        menu.style.top = r.bottom + 6 + "px";
      }
      menu.addEventListener("click", (ev) => {
        const b = ev.target.closest("button[data-i]");
        if (b) pick(Number(b.dataset.i));
      });
      let hl = index;
      const mark = () => $$("button", menu).forEach((b, i) => b.classList.toggle("hl", i === hl));
      menu._key = (ev) => {
        if (ev.key === "ArrowDown") { hl = Math.min(options.length - 1, hl + 1); mark(); ev.preventDefault(); }
        else if (ev.key === "ArrowUp") { hl = Math.max(0, hl - 1); mark(); ev.preventDefault(); }
        else if (ev.key === "Enter" || ev.key === " ") { pick(hl); ev.preventDefault(); }
      };
      btn.classList.add("open");
      btn.setAttribute("aria-expanded", "true");
      openMenu = { menu, btn };
    });
    return {
      set(opts, i, enabled = true) {
        btn.disabled = !enabled;
        options = opts;
        if (!held(btn)) index = i;
        paint();
      },
    };
  }
  document.addEventListener("click", (e) => { if (openMenu && !openMenu.menu.contains(e.target)) closeMenu(); });
  document.addEventListener("keydown", (e) => {
    if (!openMenu) return;
    if (e.key === "Escape") { const b = openMenu.btn; closeMenu(); b.focus(); return; }
    openMenu.menu._key(e);
  });
  addEventListener("resize", closeMenu);
  // The page scrolling drags the button away from its menu, so close; the menu scrolling its
  // own long list (the remap rows) must not.
  document.addEventListener("scroll", (e) => { if (openMenu && !openMenu.menu.contains(e.target)) closeMenu(); }, true);

  // A segmented choice with a sliding block of ink.
  function Seg(host, items, onPick) {
    host.innerHTML = '<span class="seg-ink"></span>' +
      items.map(([v, t]) => `<button type="button" role="radio" data-v="${v}">${esc(t)}</button>`).join("");
    const ink = host.firstElementChild;
    let value = null;
    function place() {
      const b = $(`button[data-v="${value}"]`, host);
      if (!b || !b.offsetWidth) return;
      ink.style.width = b.offsetWidth + "px";
      ink.style.transform = `translateX(${b.offsetLeft}px)`;
    }
    function paint() {
      $$("button", host).forEach((b) => {
        const on = b.dataset.v === value;
        b.classList.toggle("on", on);
        b.setAttribute("aria-checked", String(on));
      });
      place();
    }
    host.addEventListener("click", (e) => {
      const b = e.target.closest("button[data-v]");
      if (!b || b.dataset.v === value) return;
      value = b.dataset.v;
      paint();
      hold(host);
      onPick(value, e);
    });
    return {
      set(v) { if (!held(host) && v !== value) { value = v; paint(); } },
      place,
    };
  }

  // A number that counts to its new value.
  function countTo(el, to) {
    to = Number(to) || 0;
    const from = Number(el.dataset.v ?? 0);
    if (from === to && el.textContent !== "") return;
    el.dataset.v = String(to);
    if (reduceMotion.matches) { el.textContent = String(to); return; }
    const t0 = performance.now();
    const step = (t) => {
      const k = Math.min(1, (t - t0) / 900);
      const e = 1 - Math.pow(1 - k, 3);
      el.textContent = String(Math.round(from + (to - from) * e));
      if (k < 1 && el.dataset.v === String(to)) requestAnimationFrame(step);
    };
    requestAnimationFrame(step);
  }

  // --- Theme ------------------------------------------------------------------

  const darkQuery = matchMedia("(prefers-color-scheme: dark)");
  let themePref = (() => { try { return localStorage.getItem("rs-theme") || "light"; } catch (e) { return "light"; } })();
  const resolveTheme = (p) => (p === "system" ? (darkQuery.matches ? "dark" : "light") : p);
  function applyTheme(pref, from) {
    themePref = pref;
    try { localStorage.setItem("rs-theme", pref); } catch (e) {}
    const root = document.documentElement;
    const next = resolveTheme(pref);
    if (root.dataset.theme === next) return;
    const swap = () => { root.dataset.theme = next; };
    if (from && document.startViewTransition && !reduceMotion.matches) {
      // A circle of the new theme grows from where it was picked.
      const x = from.clientX || innerWidth / 2;
      const y = from.clientY || innerHeight / 2;
      root.style.setProperty("--vx", x + "px");
      root.style.setProperty("--vy", y + "px");
      root.style.setProperty("--vr", Math.hypot(Math.max(x, innerWidth - x), Math.max(y, innerHeight - y)) + "px");
      document.startViewTransition(swap);
    } else {
      root.classList.add("theming");
      swap();
      setTimeout(() => root.classList.remove("theming"), 450);
    }
  }
  darkQuery.addEventListener("change", () => { if (themePref === "system") applyTheme("system", null); });

  // --- Frame: tabs, account, friends toggle, window buttons ---------------------

  const app = $("#app");
  const tabInk = $("#tabInk");
  let page = null;
  let pendingPage = null;

  function placeTabInk() {
    const b = $(`#tabs button[data-page="${page}"]`);
    if (!b) { tabInk.style.opacity = "0"; return; }
    tabInk.style.opacity = "1";
    tabInk.style.width = b.offsetWidth - 20 + "px";
    tabInk.style.transform = `translateX(${b.offsetLeft + 10}px)`;
  }
  function showPage(p) {
    if (p === page) return;
    page = p;
    $$(".page").forEach((el) => {
      const on = el.dataset.page === p;
      el.hidden = !on;
      if (on) {
        el.classList.remove("enter");
        void el.offsetWidth;
        [...el.querySelectorAll(":scope > *, :scope > .inner > *")].forEach((c, i) => c.style.setProperty("--i", String(i)));
        el.classList.add("enter");
        el.scrollTop = 0;
      }
    });
    $$("#tabs button").forEach((b) => b.classList.toggle("on", b.dataset.page === p));
    placeTabInk();
    themeSeg.place();
    closeMenu();
  }
  function navigate(p) {
    pendingPage = p;
    setTimeout(() => { if (pendingPage === p) pendingPage = null; }, 800);
    showPage(p);
    call("navigate", { page: p });
  }
  $("#tabs").addEventListener("click", (e) => { const b = e.target.closest("button[data-page]"); if (b) navigate(b.dataset.page); });
  document.addEventListener("click", (e) => { const g = e.target.closest("[data-go]"); if (g) navigate(g.dataset.go); });
  $("#coffeeBtn").addEventListener("click", () => call("open_kofi"));
  $("#accountChip").addEventListener("click", () => navigate(S && S.signed_in ? "Profile" : "Account"));

  let railOpen = true;
  function setRail(open) {
    railOpen = open;
    hold($("#rail"));
    paintRail();
    call("set_friends_open", { open });
  }
  function paintRail() {
    app.classList.toggle("rail-closed", !(railOpen && page !== "Account"));
  }
  $("#railToggle").addEventListener("click", () => setRail(!railOpen));
  $("#railClose").addEventListener("click", () => setRail(false));

  const win = bridge && bridge.win;
  $("#winMin").addEventListener("click", () => win && win.minimize());
  $("#winMax").addEventListener("click", () => win && win.toggleMaximize());
  $("#winClose").addEventListener("click", () => win && win.close());
  async function syncMaximized() {
    if (!win || !win.isMaximized) return;
    const max = await win.isMaximized();
    app.classList.toggle("max", max);
    $("#winMax").innerHTML = icon(max ? "winRestore" : "winMax");
    $("#winMax").setAttribute("aria-label", max ? "Restore" : "Maximize");
  }
  if (win && win.onResized) win.onResized(syncMaximized);
  addEventListener("resize", () => { placeTabInk(); themeSeg.place(); });

  function renderFrame() {
    const p = pendingPage || S.page;
    if (pendingPage && S.page === pendingPage) pendingPage = null;
    showPage(p);
    if (!held($("#rail"))) railOpen = S.friends_open;
    paintRail();

    const chip = $("#accountChip");
    rebuild(chip, `${S.signed_in}|${S.username}|${S.initial}|${S.discord_avatar}`, () => S.signed_in
      ? `<span class="avatar">${face(S.discord_avatar, S.initial)}<span class="on"></span></span><span class="who">${esc(S.username)}</span>`
      : `<span class="avatar ghost">${icon("user")}</span><span class="chip-cta">Sign in</span>`);
    const badge = $("#railBadge");
    show(badge, S.incoming_requests > 0);
    setText(badge, S.incoming_requests);
    show($("#activity"), S.activity !== "");
    // The header cuts the text short in a small window: the percentage at its end stands on its own.
    const pct = (S.activity.match(/\d+%$/) || [""])[0];
    setText($("#activityPct"), pct);
    setText($("#activityText"), S.activity.slice(0, S.activity.length - pct.length));
    $("#activity").title = S.activity;

    const toast = $("#toast");
    if (S.toast) setText($("#toastText"), S.toast);
    toast.classList.toggle("show", S.toast !== "");

    if (S.theme !== themePref) applyTheme(S.theme, null);
    themeSeg.set(S.theme);
  }

  // --- Play ---------------------------------------------------------------------

  const RANK_IMG = ["rookie", "prospect", "starter", "all-star", "hall-of-fame"].map((n) => `assets/${n}.png`);
  const RANK_NAMES = ["Rookie", "Prospect", "Starter", "All-Star", "Hall of Fame"];
  const RANK_FLOORS = [0, 900, 1100, 1300, 1500];
  const rankColor = (i) => (i >= 0 ? `var(--rank-${i})` : "");

  function renderPlay() {
    const supported = S.game_supported;
    if (S.apple_silicon) {
      setText($("#spaceHint"), "Choose an empty folder with at least 24 GB free.");
      const label = S.bundle_updates ? "Update automatically" : "Check for releases at startup";
      setText($("#autoRow b"), label);
      setText($("#autoRow small"), S.bundle_updates
        ? "Download signed launcher and game updates. Finish your game before restarting to install."
        : "Checks game compatibility. Mac app updates require a new Apple Silicon build.");
      $("#autoSwitch").setAttribute("aria-label", label);
      show($("#macAccount"), true);
    }
    const onlineReady = supported && S.installed && !S.classic_rosters && S.signed_in;
    const showRank = (onlineReady || (!supported && S.signed_in)) && S.profile.loaded;

    const dot = $("#playDot");
    dot.className = "sq " + (!supported ? "" : !S.installed ? "warn" : S.game_running ? "live" : "good");
    setText($("#playStatus"), !supported ? "Coming soon to Mac"
      : !S.installed ? "Not installed yet"
      : S.game_running ? "The game is running"
      : S.classic_rosters ? "Ready, offline"
      : "Ready to play");
    setText($("#playLede"), !supported ? "NHL Legacy can't run on a Mac yet. Mac support is coming soon. Until then you can sign in, check your profile and keep up with friends here."
      : !S.installed ? "Install the game from your own disc to start playing."
      : S.classic_rosters && S.roster_mod_name ? `You're using custom rosters from ${S.roster_mod_name}.`
      : S.classic_rosters ? "You're on the original 2014-15 rosters. Switch to the current rosters on the Install page to play online."
      : !S.signed_in ? "Sign in to play ranked and friendly games online, or play offline without an account."
      : S.apple_silicon ? "In game, F1 opens performance settings. Press ⌘I to invite a friend."
      : "Ranked quick matches and games with friends on the RinkSide server.");

    // The buttons for where things stand: [label, icon, action, enabled, kind].
    const b = [];
    if (!supported) {
      b.push(["Coming soon", "arrow", "", false]);
      if (!S.signed_in) b.push(["Sign in", "", "go:Account", true, "line"]);
    } else if (!S.installed) {
      b.push(["Install the game", "down", "go:Install", true]);
    } else if (S.classic_rosters) {
      b.push([S.game_running ? "Running" : "Play offline", "play", "play_offline", !S.game_running && !S.launch_busy]);
    } else {
      // Offline needs no account: the game on its own (exhibition, seasons, local play).
      // An update also holds Play (launch_busy), but nothing is starting.
      const startingOff = S.launch_busy && S.launch_offline && !S.update_busy;
      const startingOn = S.launch_busy && !S.launch_offline && !S.update_busy;
      if (!S.signed_in) {
        b.push(["Sign in to play online", "arrow", "go:Account", true]);
      } else {
        b.push([S.game_running ? "Running" : startingOn ? "Starting..." : "Play online", "play", "play_online", !S.game_running && !S.launch_busy, startingOn ? "busy" : ""]);
      }
      b.push([startingOff ? "Starting..." : "Play offline", "", "play_offline", !S.game_running && !S.launch_busy, "line"]);
    }
    const meta = onlineReady ? [S.update_busy ? "Updating RinkSide" : S.launch_busy ? "Updating rosters, photos and logos" : "Server", S.server_host] : null;
    const cta = $("#playCta");
    rebuild(cta, JSON.stringify([b, meta]), () => b.map(([t, ic, act, en, kind]) => kind === "line"
      ? `<button type="button" class="btn line" data-act="${act}" ${en ? "" : "disabled"}>${esc(t)}</button>`
      : `<button type="button" class="block ${kind || ""}" data-act="${act}" ${en ? "" : "disabled"}><span>${esc(t)}</span>${ic ? icon(ic) : ""}</button>`).join("")
      + (meta ? `<p class="meta ${S.launch_busy ? "busy" : ""}"><span>${esc(meta[0])}</span><b>${esc(meta[1])}</b></p>` : ""));

    const rank = $("#playRank");
    show(rank, showRank);
    if (showRank) {
      const pr = S.profile;
      const img = $("#playRankImg");
      show(img, pr.placed);
      rank.classList.toggle("text-only", !pr.placed);
      if (pr.placed) img.src = RANK_IMG[pr.rank_index];
      rank.style.setProperty("--rank-c", pr.placed ? rankColor(pr.rank_index) : "var(--ink-2)");
      if (pr.placed) countTo($("#playElo"), pr.elo); else setText($("#playElo"), "Placement");
      setText($("#playRankName"), pr.placed ? pr.rank : /\//.test(pr.placement) ? pr.placement + " games played" : pr.placement);
    }

    // Time played on this PC, beside the rank card: the last two weeks and the total.
    const showPlaytime = supported && S.installed && !!S.playtime_text;
    show($("#playStats"), showRank || showPlaytime);
    show($("#playTime"), showPlaytime);
    setText($("#playTimeRecent"), S.playtime_recent_text || "");
    setText($("#playTimeTotal"), S.playtime_text || "");

    // What's going on online: an open drop-in first (the one to jump into).
    const live = $("#playLive");
    const items = supported && S.installed && !S.classic_rosters ? [...(S.live || [])] : [];
    // Everyone on RinkSide right now (/api/online: the launcher or the game open), first.
    const everyone = S.signed_in && S.friends_loaded ? S.online_players.length : 0;
    if (supported && S.installed && !S.classic_rosters && everyone > 0) {
      items.unshift({ what: `${everyone} ${everyone === 1 ? "player" : "players"}`, detail: "online", tone: "open" });
    }
    show(live, items.length > 0);
    rebuild(live, JSON.stringify(items), () => items.map((it) =>
      it.tone === "games"
        ? `<li class="games"><button type="button" class="link" data-go="Lobbies"><span class="pulse" aria-hidden="true"></span><b>${esc(it.what)}</b><span>${esc(it.detail)}</span></button></li>`
        : `<li class="${it.tone === "open" ? "open" : ""}"><span class="pulse" aria-hidden="true"></span><b>${esc(it.what)}</b><span>${esc(it.detail)}</span></li>`).join(""));

    show($("#playHelp"), supported && S.installed);
    const report = $("#reportBtn");
    report.disabled = !S.signed_in || S.report_busy;
    setText(report, S.report_busy ? "Sending..." : "Report a problem");
  }
  $("#playCta").addEventListener("click", (e) => {
    const btn = e.target.closest("[data-act]");
    if (!btn || btn.disabled) return;
    const act = btn.dataset.act;
    if (act.startsWith("go:")) navigate(act.slice(3)); else if (act) call(act);
  });
  $("#playRank").addEventListener("click", () => navigate("Profile"));
  $("#reportBtn").addEventListener("click", () => call("report_problem"));

  // --- Install ------------------------------------------------------------------

  let logOpen = null;

  function renderInstall() {
    const supported = S.game_supported;
    setText($("#installSub"), S.apple_silicon ? "Install RinkSide for Apple Silicon from your NHL Legacy disc image." : supported ? "Turn your own NHL Legacy disc image into the PC port." : "Installing the game isn't available on a Mac yet.");
    show($("#installSoon"), !supported);
    show($("#installForm"), supported);
    show($("#installFacts"), supported);

    const iso = $("#isoPath");
    const to = $("#installTo");
    setVal(iso, S.iso_path);
    setVal(to, S.install_to);
    for (const el of [iso, to]) { el.disabled = S.installing; el.parentElement.classList.toggle("off", S.installing); }
    $("#isoBrowse").disabled = S.installing;
    $("#dirBrowse").disabled = S.installing;

    show($("#installGo"), !S.installing);
    show($("#installRun"), S.installing);
    setText($("#installBtnText"), S.installed ? "Install again" : "Install");
    $("#installBtn").disabled = !(S.iso_path && S.install_to) || (S.apple_silicon && S.game_running);
    $("#useFolder").disabled = S.apple_silicon && (S.installing || S.game_running);
    if (S.installing) {
      setText($("#installStep"), S.install_step);
      setText($("#installPct"), Math.round(S.install_progress * 100) + "%");
      $("#installBar").style.width = (S.install_progress * 100).toFixed(2) + "%";
      setText($("#installDetail"), S.install_detail);
    }

    const failed = !S.installing && S.install_failure !== "";
    show($("#installFail"), failed);
    setText($("#installFailTitle"), "Install failed: " + S.install_failure);
    show($("#installLogBox"), S.install_log !== "");
    if (logOpen === null || (failed && !$("#installFail")._seen)) logOpen = failed;
    $("#installFail")._seen = failed;
    show($("#installLog"), logOpen);
    setText($("#logToggle"), logOpen ? "Hide" : "Show");
    const pre = $("#installLog");
    if (pre.textContent !== S.install_log) {
      const atEnd = pre.scrollTop + pre.clientHeight >= pre.scrollHeight - 4;
      pre.textContent = S.install_log;
      if (atEnd) pre.scrollTop = pre.scrollHeight;
    }

    const state = $("#instState");
    state.className = "state" + (S.installed ? " good" : "");
    setText(state, S.installed ? "Installed" : "Not installed");
    show($("#instPath"), S.installed);
    setText($("#instPathText"), S.current_install);
    show($("#instNone"), !S.installed);
    const move = $("#moveBtn");
    show(move, S.installed && !S.apple_silicon);
    move.disabled = S.moving || S.game_running || S.rosters_busy;
    setText(move, S.moving ? "Moving..." : "Move to another folder");

    show($("#rostersBox"), S.installed);
    show($("#rostersBusy"), S.rosters_busy);
    const rosterMods = (S.mods || []).filter((m) => m.has_rosters || m.roster_saves > 0);
    rebuild($("#rosMods"), JSON.stringify([rosterMods.map((m) => [m.id, m.name, m.roster_saves]), S.roster_mod, S.game_running]), () =>
      rosterMods.map((m) => `<button type="button" class="radio" role="radio" data-roster-mod="${esc(m.id)}" aria-checked="${S.roster_mod === m.id}" ${S.game_running ? "disabled" : ""}><span class="ring"></span><span>${esc(m.name)} (${m.has_rosters ? "" : "roster save, "}offline only)</span></button>`).join(""));
    // Naming: asked right after a roster save is added, or on "Rename these rosters".
    const renameId = S.rename_prompt || rosRenaming;
    const renaming = rosterMods.find((m) => m.id === renameId);
    show($("#rosRenameBtn"), !!S.roster_mod && !renaming);
    show($("#rosRename"), !!renaming);
    if (renaming && rosRenameFor !== renaming.id) {
      rosRenameFor = renaming.id;
      $("#rosRenameInput").value = renaming.name;
      setTimeout(() => { $("#rosRenameInput").focus(); $("#rosRenameInput").select(); }, 0);
    }
    if (!renaming) rosRenameFor = "";
    setText($("#rosRenameLabel"), S.rename_prompt ? "Added. What should these rosters be called? (Shown here and in the game's saved rosters.)" : "Name these rosters");
    $("#rosRenameSave").disabled = S.mods_busy;
    $("#rosLoad").disabled = $("#rosSave").disabled = S.game_running || S.mods_busy;
    for (const [id, on] of [["#rosNew", !S.classic_rosters], ["#rosOld", S.classic_rosters && !S.roster_mod]]) {
      const r = $(id);
      r.disabled = S.game_running;
      if (!held(r)) r.setAttribute("aria-checked", String(on));
    }
    const inUse = rosterMods.find((m) => m.id === S.roster_mod);
    setText($("#rostersNote"), S.roster_mod
      ? (inUse && !inUse.has_rosters
        ? "A roster save: it's in your game saves, so load it in the game from your saved rosters. Online play needs the current rosters, so the game starts offline."
        : "Custom rosters. Online play needs the current rosters, so the game starts offline.")
      : S.classic_rosters
      ? "The game's original players and teams, as on the disc. Online play needs the current rosters, so the game starts offline."
      : "RinkSide keeps them up to date on start and before every game, so everyone online plays with the same rosters.");
    const now = $("#rostersNow");
    show(now, !S.classic_rosters);
    now.disabled = S.rosters_busy || S.game_running;
    setText($("span", now), S.rosters_busy ? "Downloading..." : "Update now");

    // GM Connected: the roster the leagues this account creates start from (the server keeps it).
    show($("#gmcRosterRow"), S.signed_in && !S.classic_rosters);
    setText($("#gmcRosterNote"), S.gmc_roster_busy ? "Sending..." : S.gmc_roster_note);
    gmcRosterChoices = gmcRosterOptions();
    gmcRosterPick.set(gmcRosterChoices.map((c) => c.label), 0, !S.gmc_roster_busy);

    // ... and the leagues it runs, each with Delete (a second click within a few seconds deletes it).
    show($("#gmcLeaguesRow"), S.signed_in && !S.classic_rosters && (S.gmc_leagues || []).length > 0);
    rebuild($("#gmcLeaguesList"), JSON.stringify([S.gmc_leagues, S.gmc_leagues_busy, gmcArmed]), () =>
      (S.gmc_leagues || []).map((l) => `<div class="row compact gmc-league">
        <div class="txt"><b>${esc(l.name)}</b><small>${esc(l.detail)}</small></div>
        <button type="button" class="btn line small danger" data-league="${l.id}" ${S.gmc_leagues_busy ? "disabled" : ""}>${gmcArmed === l.id ? "Click again to delete" : "Delete"}</button></div>`).join(""));
  }
  let gmcArmed = null, gmcArmedTimer = 0;
  $("#gmcLeaguesList").addEventListener("click", (e) => {
    const b = e.target.closest("[data-league]");
    if (!b || b.disabled) return;
    const id = Number(b.dataset.league);
    clearTimeout(gmcArmedTimer);
    if (gmcArmed === id) {
      gmcArmed = null;
      call("gmc_league_delete", { id });
    } else {
      gmcArmed = id;
      gmcArmedTimer = setTimeout(() => { gmcArmed = null; render(); }, 4000);
    }
    render();
  });
  // [{label, action, args}]: what is in use first, then the official roster, the game's roster saves, a file.
  function gmcRosterOptions() {
    const out = [];
    if (S.gmc_roster_name) {
      out.push({ label: S.gmc_roster_name + " (in use)" });
      out.push({ label: "Official 2026-27 roster", action: "gmc_roster_remove" });
    } else {
      out.push({ label: "Official 2026-27 roster (in use)" });
    }
    for (const s of S.gmc_roster_saves || []) {
      out.push({ label: "Saved roster: " + s.name, action: "gmc_roster_use", args: { path: s.path, name: s.name } });
    }
    out.push({ label: "Choose a file...", action: "gmc_roster_browse" });
    return out;
  }
  let gmcRosterChoices = [];
  const gmcRosterPick = Select($("#gmcRosterPick"), (i) => {
    const c = gmcRosterChoices[i];
    if (c && c.action) call(c.action, c.args || {});
  });
  $("#isoPath").addEventListener("input", (e) => call("iso_edited", { text: e.target.value }));
  $("#installTo").addEventListener("input", (e) => call("install_to_edited", { text: e.target.value }));
  $("#isoBrowse").addEventListener("click", () => call("choose_iso"));
  $("#dirBrowse").addEventListener("click", () => call("choose_install_folder"));
  $("#installBtn").addEventListener("click", () => call("install"));
  $("#logToggle").addEventListener("click", () => { logOpen = !logOpen; render(); });
  $("#useFolder").addEventListener("click", () => call("use_folder"));
  $("#moveBtn").addEventListener("click", () => call("move_install"));
  $("#rostersNow").addEventListener("click", () => call("get_rosters"));
  for (const [id, classic] of [["#rosNew", false], ["#rosOld", true]]) {
    $(id).addEventListener("click", () => {
      if (S.classic_rosters === classic && !S.roster_mod) return;
      $("#rosNew").setAttribute("aria-checked", String(!classic));
      $("#rosOld").setAttribute("aria-checked", String(classic));
      hold($("#rosNew")); hold($("#rosOld"));
      call("set_classic_rosters", { on: classic });
    });
  }

  $("#rosMods").addEventListener("click", (e) => {
    const b = e.target.closest("[data-roster-mod]");
    if (!b || b.disabled || S.roster_mod === b.dataset.rosterMod) return;
    call("use_mod_rosters", { id: b.dataset.rosterMod });
  });
  $("#rosLoad").addEventListener("click", () => call("roster_load"));
  $("#rosSave").addEventListener("click", () => call("roster_save_add"));
  let rosRenaming = "", rosRenameFor = "";
  $("#rosRenameBtn").addEventListener("click", () => { rosRenaming = S.roster_mod; render(); });
  function rosRenameDone(save) {
    const id = S.rename_prompt || rosRenaming;
    rosRenaming = "";
    if (save && $("#rosRenameInput").value.trim()) call("mod_rename", { id, name: $("#rosRenameInput").value });
    else call("rename_cancel");
  }
  $("#rosRenameSave").addEventListener("click", () => rosRenameDone(true));
  $("#rosRenameCancel").addEventListener("click", () => rosRenameDone(false));
  $("#rosRenameInput").addEventListener("keydown", (e) => { if (e.key === "Enter") rosRenameDone(true); else if (e.key === "Escape") rosRenameDone(false); });

  // --- Mods -----------------------------------------------------------------------

  let modArmed = null, modArmedTimer = 0, modRenaming = null;
  function renderMods() {
    show($("#modsNoInstall"), !S.installed);
    show($("#modsBox"), S.installed);
    show($("#modsBusy"), S.mods_busy);
    const locked = S.game_running || S.mods_busy || S.launch_busy;
    for (const id of ["#modsAdd", "#modsRefresh"]) $(id).disabled = locked;
    const list = S.mods || [];
    show($("#modsEmpty"), list.length === 0);
    rebuild($("#modsList"), JSON.stringify([list, locked, modArmed, modRenaming]), () => list.map((m, i) => {
      const about = [m.version && "v" + m.version, m.author && "by " + m.author, m.files === 0 && m.roster_saves > 0 ? "Roster save (pick it on the Install page's Rosters card)" : m.files + (m.files === 1 ? " file" : " files")].filter(Boolean).join(" \u00b7 ");
      const rosters = m.has_rosters || m.roster_saves > 0
        ? `<button type="button" class="btn line small" data-mod-rosters ${locked || m.rosters_in_use ? "disabled" : ""}>${m.rosters_in_use ? "Its rosters in use" : "Use its rosters"}</button>`
        : "";
      const saves = "";
      return `<div class="row compact mod-row${m.on ? "" : " off"}" data-mod="${esc(m.id)}">
        <div class="mod-order">
          <button type="button" class="btn ghost small" data-mod-move="-1" aria-label="Move up" ${i === 0 || locked ? "disabled" : ""}>&#8593;</button>
          <button type="button" class="btn ghost small" data-mod-move="1" aria-label="Move down" ${i === list.length - 1 || locked ? "disabled" : ""}>&#8595;</button>
        </div>
        <div class="txt">${modRenaming === m.id
          ? `<span class="btn-row"><span class="field slim"><input data-mod-name value="${esc(m.name)}" spellcheck="false" autocomplete="off"></span><button type="button" class="btn small" data-mod-name-save>Save</button><button type="button" class="btn ghost small" data-mod-name-cancel>Cancel</button></span>`
          : `<b>${esc(m.name)}</b>`}<small>${esc(about)}${m.description ? " \u2014 " + esc(m.description) : ""}</small>
          <span class="mod-tags">${m.tags.map((t) => `<span class="tag">${esc(t)}</span>`).join("")}</span></div>
        ${rosters}${saves}
        <button type="button" class="btn ghost small" data-mod-rename ${locked ? "disabled" : ""}>Rename</button>
        <button type="button" class="btn ghost small danger" data-mod-remove ${locked ? "disabled" : ""}>${modArmed === m.id ? "Click again to remove" : "Remove"}</button>
        <button type="button" class="switch" role="switch" ${m.files === 0 ? "hidden" : ""} data-mod-switch aria-label="${esc(m.name)} on" aria-checked="${m.on}" ${locked ? "disabled" : ""}><span class="knob"></span></button>
      </div>`;
    }).join(""));
  }
  $("#modsList").addEventListener("keydown", (e) => {
    if (!e.target.matches("[data-mod-name]")) return;
    const row = e.target.closest("[data-mod]");
    if (e.key === "Enter") { const v = e.target.value.trim(); modRenaming = null; if (v) call("mod_rename", { id: row.dataset.mod, name: v }); else render(); }
    else if (e.key === "Escape") { modRenaming = null; render(); }
  });
  $("#modsList").addEventListener("click", (e) => {
    const row = e.target.closest("[data-mod]");
    const b = e.target.closest("button");
    if (!row || !b || b.disabled) return;
    const id = row.dataset.mod;
    if (b.hasAttribute("data-mod-switch")) {
      const on = b.getAttribute("aria-checked") !== "true";
      b.setAttribute("aria-checked", String(on));
      call("mod_set", { id, on });
    } else if (b.dataset.modMove) {
      call("mod_move", { id, by: Number(b.dataset.modMove) });
    } else if (b.hasAttribute("data-mod-rosters")) {
      call("use_mod_rosters", { id });
    } else if (b.hasAttribute("data-mod-rename")) {
      modRenaming = id;
      render();
      setTimeout(() => { const inp = $("[data-mod-name]"); if (inp) { inp.focus(); inp.select(); } }, 0);
    } else if (b.hasAttribute("data-mod-name-save")) {
      const v = $("[data-mod-name]", row).value.trim();
      modRenaming = null;
      if (v) call("mod_rename", { id, name: v }); else render();
    } else if (b.hasAttribute("data-mod-name-cancel")) {
      modRenaming = null;
      render();
    } else if (b.hasAttribute("data-mod-roster-save")) {
      call("mod_roster_save", { id });
    } else if (b.hasAttribute("data-mod-remove")) {
      clearTimeout(modArmedTimer);
      if (modArmed === id) {
        modArmed = null;
        call("mod_remove", { id });
      } else {
        modArmed = id;
        modArmedTimer = setTimeout(() => { modArmed = null; render(); }, 4000);
      }
      render();
    }
  });
  $("#modsAdd").addEventListener("click", () => call("mods_add"));
  $("#modsOpen").addEventListener("click", () => call("mods_open_folder"));
  $("#modsRefresh").addEventListener("click", () => call("mods_refresh"));

  // --- Music ----------------------------------------------------------------------

  const ARENA = ["Intro Music", "Team Goal Music", "Shared Goal Music", "Away Goal Music", "General Arena Music", "Organ", "Anthems", "NHL 94 Mode Music"];
  let musicTab = "Menu Music", musicFilter = "All", lastPreview = "";
  const audio = $("#musicAudio");
  // Menu songs sit in 3 or 4 slots each (they play in different situations): one row per song.
  function musicRows() {
    const slots = S.music_slots || [];
    if (musicTab === "Menu Music") {
      const groups = new Map();
      for (const s of slots.filter((s) => s.category === "Menu Music")) {
        const g = groups.get(s.description) || { title: s.description, slots: [] };
        g.slots.push(s);
        groups.set(s.description, g);
      }
      return [...groups.values()];
    }
    return slots.filter((s) => ARENA.includes(s.category) && (musicFilter === "All" || s.category === musicFilter))
      .map((s) => ({ title: s.description || "Slot " + s.index, sub: s.note || s.description, cat: s.category, slots: [s] }));
  }
  function renderMusic() {
    show($("#musicNoInstall"), !S.installed);
    show($("#musicBox"), S.installed);
    const busy = S.music_busy, locked = busy || S.game_running;
    rebuild($("#musicTabs"), musicTab, () => ["Menu Music", "Arena Music"].map((t) =>
      `<button type="button" class="btn small ${(t === "Menu Music") === (musicTab === "Menu Music") ? "" : "line"}" data-music-tab="${t}">${t}</button>`).join(""));
    show($("#musicFilters"), musicTab !== "Menu Music");
    rebuild($("#musicFilters"), musicFilter, () => ["All", ...ARENA].map((f) =>
      `<button type="button" class="btn small ${f === musicFilter ? "" : "ghost"}" data-music-filter="${f}">${f}</button>`).join(""));
    setText($("#musicError"), S.music_error ? "Couldn't read the game's music: " + S.music_error : "");
    show($("#musicError"), !!S.music_error);
    show($("#musicBusyLine"), busy && !!S.music_status);
    setText($("#musicBusyLine"), S.music_status);

    // The player: what was decoded last, and a picked song waiting to be trimmed and put in.
    const ed = S.music_edit || {};
    const staged = !!ed.name;
    show($("#musicPlayer"), !!S.music_preview || staged);
    setText($("#musicNow"), staged ? `${ed.name}: for ${ed.slots.length} slot${ed.slots.length === 1 ? "" : "s"}` : S.music_preview_label);
    setText($("#musicStatus"), staged ? (S.music_preview_label || "") + " \u00b7 Trim it and set its volume if you like, listen, then put it in." : "");
    show($("#musicEdit"), staged);
    $("#musicPlayer").classList.toggle("editing", staged);
    const editKey = staged ? `${ed.name}|${ed.src}|${ed.seconds}` : "";
    if (staged && editKey !== editFor) {
      // A new song: fresh trim, volume and names.
      editFor = editKey;
      $("#musicStart").value = "0:00";
      $("#musicEnd").value = clock(ed.seconds);
      $("#musicGain").value = 0;
      $("#musicTitle").value = ed.name;
      $("#musicArtist").value = "";
    }
    if (!staged) editFor = "";
    setText($("#musicGainText"), gainText(Number($("#musicGain").value)));
    setText($("#musicLoudNote"), ed.loudness_note ? `${ed.loudness_note} (${gainText(ed.suggest_gain)} matches it).` : "");
    show($("#musicGainMatch"), !!ed.loudness_note);
    for (const id of ["#musicStart", "#musicEnd", "#musicGain", "#musicStartHere", "#musicEndHere", "#musicGainMatch"]) $(id).disabled = locked;
    $("#musicPutIn").disabled = locked;
    $("#musicListen").disabled = locked;
    if (S.music_preview !== lastPreview) {
      lastPreview = S.music_preview;
      if (lastPreview && TAURI) {
        audio.src = TAURI.core.convertFileSrc(lastPreview);
        audio.play().catch(() => {});
      } else {
        audio.pause();
        audio.removeAttribute("src");
      }
    }

    const rows = musicRows();
    rebuild($("#musicList"), JSON.stringify([rows, locked, musicTab, musicFilter]), () => rows.length === 0
      ? `<p class="fine">${(S.music_slots || []).length ? "Nothing here." : (busy ? "Reading the game's music..." : "")}</p>`
      : rows.map((r) => {
        const s0 = r.slots[0];
        const ids = JSON.stringify(r.slots.map((s) => s.index));
        const changed = r.slots.some((s) => s.changed);
        const now = s0.song || (changed ? "A song of your own" : s0.base_song || r.title);
        const menu = musicTab === "Menu Music";
        const sub = menu
          ? (r.slots.length > 1 ? `${r.slots.length} slots (each plays in a different situation)` : "")
          : [musicFilter === "All" ? r.cat : "", r.sub && r.sub !== now ? r.sub : ""].filter(Boolean).join(" \u00b7 ");
        return `<div class="row compact music-row" data-slots='${ids}' data-index="${s0.index}">
          <div class="txt"><b>${esc(now)}</b><small>${esc(sub)}</small></div>
          <button type="button" class="btn ghost small" data-music-play ${busy ? "disabled" : ""}>Play</button>
          ${changed ? `<button type="button" class="btn ghost small" data-music-play-disc ${busy ? "disabled" : ""}>Play RinkSide's</button>` : ""}
          <button type="button" class="btn line small" data-music-pick ${locked ? "disabled" : ""}>Replace</button>
          ${changed ? `<button type="button" class="btn ghost small danger" data-music-restore ${locked ? "disabled" : ""}>Restore</button>` : ""}
        </div>`;
      }).join(""));
    $("#musicRestoreAll").disabled = locked;
  }
  $("#musicTabs").addEventListener("click", (e) => { const b = e.target.closest("[data-music-tab]"); if (b) { musicTab = b.dataset.musicTab; render(); } });
  $("#musicFilters").addEventListener("click", (e) => { const b = e.target.closest("[data-music-filter]"); if (b) { musicFilter = b.dataset.musicFilter; render(); } });
  $("#musicList").addEventListener("click", (e) => {
    const row = e.target.closest("[data-slots]");
    const b = e.target.closest("button");
    if (!row || !b || b.disabled) return;
    const slots = JSON.parse(row.dataset.slots), index = Number(row.dataset.index);
    if (b.hasAttribute("data-music-play")) call("music_play", { index, disc: false });
    else if (b.hasAttribute("data-music-play-disc")) call("music_play", { index, disc: true });
    else if (b.hasAttribute("data-music-pick")) call("music_pick", { slots });
    else if (b.hasAttribute("data-music-restore")) call("music_restore", { slots });
  });
  let editFor = "";
  // Times as m:ss(.s); typed as m:ss or seconds.
  function clock(t) {
    t = Math.max(0, t || 0);
    const m = Math.floor(t / 60), s = t - m * 60;
    return `${m}:${s < 10 ? "0" : ""}${(Math.round(s * 10) / 10).toString()}`;
  }
  function secs(v) {
    v = String(v).trim();
    if (!v) return 0;
    const parts = v.split(":").map(Number);
    if (parts.some((n) => !isFinite(n))) return NaN;
    return parts.reduce((a, n) => a * 60 + n, 0);
  }
  function gainText(g) { return g === 0 ? "as it is" : `${g > 0 ? "+" : ""}${g} dB`; }
  function songEdit() {
    const ed = S.music_edit || {};
    const start = secs($("#musicStart").value), end = secs($("#musicEnd").value);
    if (!isFinite(start) || !isFinite(end)) { toastNote("Type times like 1:05 or 65"); return null; }
    return { start, end: end >= ed.seconds - 0.05 ? 0 : end, gain: Number($("#musicGain").value) };
  }
  function toastNote(t) { setText($("#musicLoudNote"), t); }
  $("#musicStartHere").addEventListener("click", () => { if (audio.src) $("#musicStart").value = clock(audio.currentTime); });
  $("#musicEndHere").addEventListener("click", () => { if (audio.src) $("#musicEnd").value = clock(audio.currentTime); });
  $("#musicGain").addEventListener("input", () => setText($("#musicGainText"), gainText(Number($("#musicGain").value))));
  $("#musicGainMatch").addEventListener("click", () => {
    $("#musicGain").value = (S.music_edit || {}).suggest_gain || 0;
    setText($("#musicGainText"), gainText(Number($("#musicGain").value)));
  });
  $("#musicListen").addEventListener("click", () => { const e = songEdit(); if (e) { audio.pause(); call("music_listen", e); } });
  $("#musicPutIn").addEventListener("click", () => {
    const e = songEdit();
    if (!e) return;
    audio.pause();
    call("music_put_in", { ...e, title: $("#musicTitle").value, artist: $("#musicArtist").value });
  });
  $("#musicCancel").addEventListener("click", () => { audio.pause(); call("music_cancel"); });
  let restoreArmed = false;
  $("#musicRestoreAll").addEventListener("click", () => {
    if (!restoreArmed) {
      restoreArmed = true;
      setText($("#musicRestoreAll"), "Click again to restore all");
      setTimeout(() => { restoreArmed = false; setText($("#musicRestoreAll"), "Restore all"); }, 4000);
      return;
    }
    restoreArmed = false;
    setText($("#musicRestoreAll"), "Restore all");
    call("music_restore_all");
  });

  // --- Account ------------------------------------------------------------------

  let creating = false;
  const acct = { user: $("#acctUser"), pass: $("#acctPass"), again: $("#acctAgain") };

  function renderAccount() {
    const busy = S.auth_busy;
    if (S.signed_in) acct.pass.value = acct.again.value = ""; // don't keep the password once signed in
    const user = acct.user.value, pass = acct.pass.value, again = acct.again.value;
    const short = creating && pass !== "" && [...pass].length < 8;
    const mismatch = creating && again !== "" && again !== pass;
    setText($("#acctTitle"), creating ? "Create your account" : "Sign in");
    setText($("#acctLede"), creating
      ? "Pick a username other players will see. You can sign in with it on any PC."
      : "Play online, keep your Elo rating and your friends.");
    acct.user.placeholder = creating ? "Choose a username" : "Your RinkSide username";
    acct.pass.placeholder = creating ? "Choose a password" : "Password";
    const note = $("#passNote");
    setText(note, short ? "At least 8 characters" : creating ? "8 or more characters" : "");
    note.classList.toggle("warn", short);
    setText($("#againNote"), mismatch ? "Doesn't match" : "");
    $("#againBox").classList.toggle("open", creating);
    acct.again.tabIndex = creating ? 0 : -1;
    for (const el of Object.values(acct)) el.disabled = busy;
    const can = !busy && user !== "" && pass !== "" && (!creating || (!short && again === pass));
    const submit = $("#acctSubmit");
    submit.disabled = !can;
    submit.classList.toggle("busy", busy);
    setText($("#acctSubmitText"), creating ? (busy ? "Creating your account..." : "Create account") : (busy ? "Signing in..." : "Sign in"));
    setText($("#acctSwitchText"), creating ? "Already have an account?" : "Don't have an account?");
    const sw = $("#acctSwitch");
    setText(sw, creating ? "Sign in" : "Create one");
    sw.disabled = busy;
    setText($("#acctServer"), S.server);
    show($("#forgotLine"), !creating);
    $("#forgotBtn").disabled = busy || S.discord_busy;

    // Sign in (or sign up) with Discord: finished in the browser.
    const waiting = S.discord_busy && !S.discord_link_busy;
    const dBtn = $("#discordBtn");
    dBtn.disabled = busy || S.discord_busy;
    setText($("#discordBtnText"), waiting ? "Waiting for Discord..." : "Continue with Discord");
    show($("#discordWait"), waiting && S.discord_code !== "");
    setText($("#discordCode"), S.discord_code);
  }
  $("#discordBtn").addEventListener("click", () => call("discord_login"));
  $("#forgotBtn").addEventListener("click", () => call("discord_reset"));
  $("#discordCancel").addEventListener("click", () => call("discord_cancel"));
  for (const el of Object.values(acct)) el.addEventListener("input", renderAccount);
  acct.user.addEventListener("keydown", (e) => { if (e.key === "Enter") { e.preventDefault(); acct.pass.focus(); } });
  acct.pass.addEventListener("keydown", (e) => { if (e.key === "Enter" && creating) { e.preventDefault(); acct.again.focus(); } });
  $("#acctForm").addEventListener("submit", (e) => {
    e.preventDefault();
    if ($("#acctSubmit").disabled) return;
    call(creating ? "create_account" : "log_in", { user: acct.user.value, pass: acct.pass.value });
  });
  $("#acctSwitch").addEventListener("click", () => {
    creating = !creating;
    acct.pass.value = "";
    acct.again.value = "";
    for (const id of ["#acctTitle", "#acctLede"]) { const el = $(id); el.classList.remove("swap"); void el.offsetWidth; el.classList.add("swap"); }
    renderAccount();
  });

  // --- Profile ------------------------------------------------------------------

  function renderProfile() {
    const pr = S.profile;
    const ready = S.signed_in && pr.loaded;
    show($("#profNeeds"), !S.signed_in);
    show($("#profLoading"), S.signed_in && !pr.loaded);
    show($("#profReady"), ready);
    if (S.signed_in && !pr.loaded) {
      setText($("#profLoadingText"), S.profile_busy ? "Loading your profile..." : "Your profile isn't available right now. Check your connection, then try again.");
      show($("#profLoadingBar"), S.profile_busy);
      show($("#profRetry"), !S.profile_busy);
    }
    if (!ready) return;

    const rank = pr.placed ? pr.rank_index : -1;
    const c = rank >= 0 ? rankColor(rank) : "var(--ink-2)";
    $("#profReady").style.setProperty("--rank-c", c);
    // Placed: the rank badge, with the Discord picture on its corner. Else the picture or initial.
    const pic = pr.avatar || S.discord_avatar;
    rebuild($("#profBadge"), `${rank}|${S.initial}|${pic}`, () => rank >= 0
      ? `<img class="rank-img" src="${RANK_IMG[rank]}" alt="${esc(RANK_NAMES[rank])}">${pic ? `<span class="avatar corner">${face(pic, "")}</span>` : ""}`
      : `<span class="avatar">${face(pic, S.initial)}</span>`);
    setText($("#profName"), pr.username);
    setText($("#profRank"), pr.placed ? pr.rank : "Placement " + pr.placement);
    setText($("#profSince"), pr.joined ? "Member since " + pr.joined : "");
    countTo($("#profElo"), pr.elo);
    setText($("#stGames"), pr.games);
    setText($("#stRecord"), `${pr.wins}-${pr.losses}-${pr.draws}`);
    setText($("#stPct"), (pr.games > 0 ? Math.round(pr.wins * 100 / pr.games) : 0) + "%");
    setText($("#stGf"), pr.goals_for);
    setText($("#stGa"), pr.goals_against);

    setText($("#ranksSub"), !pr.placed ? "Finish your placement games to get a rank."
      : rank >= 4 ? "You're at the top: Hall of Fame."
      : `${RANK_FLOORS[rank + 1] - pr.elo} points to ${RANK_NAMES[rank + 1]}.`);
    // The five ranks side by side, Rookie to Hall of Fame (the match server's
    // thresholds); yours stands out, the ones ahead are faded.
    rebuild($("#ladder"), `${rank}|${pr.placed}`, () => [0, 1, 2, 3, 4].map((i) => {
      const cls = i === rank ? "cur" : pr.placed && i > rank ? "ahead" : "";
      const range = i === 0 ? "Below 900" : i === 4 ? "1500 and up" : `${RANK_FLOORS[i]} to ${RANK_FLOORS[i + 1] - 1}`;
      return `<li class="${cls}" style="--k:${i};--rank-c:${rankColor(i)}"><img src="${RANK_IMG[i]}" alt=""><b>${RANK_NAMES[i]}</b><span>${range}</span></li>`;
    }).join(""));

    rebuild($("#recentBox"), JSON.stringify(S.recent), () => S.recent.length === 0
      ? `<p class="body-text" style="margin-top:14px">No games yet. Your online games show up here.</p>`
      : `<table class="tbl"><thead><tr><th>Result</th><th>Opponent</th><th class="n">Score</th><th class="n">Rating</th></tr></thead><tbody>` +
        S.recent.map((g, k) => {
          const r = [["p", "-"], ["w", "W"], ["l", "L"], ["d", "D"]][g.result] || ["p", "-"];
          const tone = g.elo_tone === 1 ? "gain" : g.elo_tone === 2 ? "loss" : "muted";
          return `<tr style="--k:${k}"><td><span class="res ${r[0]}">${r[1]}</span></td>
            <td><b>vs ${esc(g.opponent)}</b><small>Rated ${esc(g.opponent_elo)}</small></td>
            <td class="n strong">${esc(g.score.replace(/\s+-\s+/, "-"))}</td><td class="n ${tone}">${esc(g.elo_text)}</td></tr>`;
        }).join("") + `</tbody></table>`);
    $("#profRefresh").disabled = S.profile_busy;
  }
  $("#profRetry").addEventListener("click", () => call("refresh_profile"));
  $("#profRefresh").addEventListener("click", () => { call("refresh_profile"); call("refresh_banners"); });
  $("#leaderBtn").addEventListener("click", () => call("open_leaderboard"));

  // --- Profile: name colours ------------------------------------------------------

  const hex = (n) => "#" + (n & 0xffffff).toString(16).padStart(6, "0");
  function renderNameColors() {
    if (page !== "Profile") return;
    const d = S.name_colors, grid = $("#ncGrid");
    show($("#nameColors"), !!d);
    if (!d) return;
    const name = S.profile.username, busy = S.name_color_equipping;
    keepFocus(grid, () => rebuild(grid, JSON.stringify([d, name, busy]), () => d.colors.map((c) => {
      const on = c.id === d.equipped;
      const note = on ? "In use" : c.id === busy ? "Putting it on..." : c.unlocked && c.id !== "auto" && c.id !== "rank" ? "Use this one" : c.how;
      const glow = c.glow === null ? "" : `;--nc-glow:${hex(c.glow)}`;
      return `<button type="button" class="nc-card${on ? " on" : ""}${c.unlocked ? "" : " locked"}" data-id="${esc(c.id)}" aria-pressed="${on}"${c.unlocked ? "" : " disabled"}>` +
        `<span class="nc-ice${glow ? " glow" : ""}" style="--nc:${hex(c.color)}${glow}">${esc(name)}</span><b>${esc(c.name)}</b><span class="nc-note">${esc(note)}</span></button>`;
    }).join("")));
  }
  $("#ncGrid").addEventListener("click", (e) => {
    const card = e.target.closest(".nc-card");
    if (card && !card.disabled && !card.classList.contains("on") && S.name_color_equipping === "") call("equip_name_color", { id: card.dataset.id });
  });

  // --- Profile: banners (the player card backgrounds) -----------------------------

  const BANNERS = window.RS_BANNERS || {};
  const bnInfo = (id) => BANNERS[id] || { name: id.replace(/_/g, " ").replace(/\b\w/g, (c) => c.toUpperCase()), challenge: "", unknown: true };
  // One added on the server after this launcher was made has a name but no picture.
  const bnPic = (id) => bnInfo(id).unknown ? `<span class="bn-nopic"></span>` : `<img src="assets/banners/${esc(id)}.webp" alt="" width="640" height="160">`;
  const plural = (n, one) => `${n} ${one}${n === 1 ? "" : "s"}`;
  let bnShown = null;     // how many redeemed banners this window has shown
  let bnAll = false;       // the whole collection, or a short row of it
  let bnReel = 0;         // the reel's timer while it spins
  let bnReelUntil = 0;
  let bnReelLast = "";
  let bnSettled = "";     // the banner it stopped on
  const bnSpinning = () => bnReel !== 0;

  // Spins through random banners until the server has answered (and for a moment at least), then stops
  // on the one it gave.
  function spinBanners(ids) {
    if (bnSpinning() || !ids.length) return;
    bnSettled = "";
    bnReelUntil = Date.now() + (reduceMotion.matches ? 0 : 1500);
    $("#bnStage").className = "bn-stage spin";
    const step = () => {
      const more = Date.now() < bnReelUntil || S.banner_redeeming;
      if (more) {
        const others = ids.filter((id) => id !== bnReelLast);
        bnReelLast = others[Math.floor(Math.random() * others.length)] || ids[0];
        if (!reduceMotion.matches) $("#bnStage").innerHTML = bnPic(bnReelLast);
        bnReel = setTimeout(step, 90);
        return;
      }
      bnReel = 0;
      if (S.banners_won > bnShown) { bnShown = S.banners_won; bnSettled = S.banner_won; }
      renderBanners();
    };
    bnReel = setTimeout(step, 0);
  }

  function bnCard(b, equipped, equipping) {
    const info = bnInfo(b.id);
    const need = +int(b.need), have = Math.min(+int(b.progress), need);
    const bar = !b.unlocked && need > 1 ? `<span class="bn-bar"><i style="width:${Math.floor(have * 100 / need)}%"></i></span><small>${have} / ${need}</small>` : "";
    const note = b.id === equipped ? "In use" : b.unlocked ? (equipping === b.id ? "One moment" : "Use this one") : b.stat === "random" ? "Not found yet" : info.challenge;
    return `<button type="button" class="bn-card${b.unlocked ? "" : " locked"}${b.id === equipped ? " on" : ""}" data-id="${esc(b.id)}"
      aria-pressed="${b.id === equipped}"${b.unlocked ? "" : " disabled"}>${bnPic(b.id)}<b>${esc(info.name)}</b><span class="bn-note">${esc(note)}</span>${bar}</button>`;
  }

  function renderBanners() {
    if (page !== "Profile" && !bnSpinning()) return;
    const d = S.banners;
    if (bnShown === null) bnShown = S.banners_won;
    show($("#bnLoading"), !d);
    show($("#bnReady"), !!d);
    if (!d) {
      bnSettled = "";
      setText($("#bnLoadingText"), S.banners_failed ? "Your banners aren't available right now." : "Loading your banners...");
      show($("#bnRetry"), S.banners_failed);
      return;
    }
    if (bnSpinning()) { $("#bnRedeemBtn").disabled = true; return; } // the reel hides the answer until it stops

    const rows = d.backgrounds || [];
    const random = rows.filter((b) => b.stat === "random");
    const got = random.filter((b) => b.unlocked).length;
    // A server from before the random banners: only the collection.
    const r = d.redeem;
    show($("#bnRedeem"), !!r);
    if (r) {
      const every = +int(r.every) || 5, free = +int(r.available), left = +int(r.left), next = +int(r.next_in);
      const stage = $("#bnStage");
      const wonHere = bnSettled && rows.some((b) => b.id === bnSettled);
      stage.className = "bn-stage" + (wonHere ? " won" : free > 0 ? " ready" : "");
      rebuild(stage, wonHere ? "won " + bnSettled + S.banners_won : "idle", () => wonHere ? bnPic(bnSettled) : `<span class="bn-mystery">?</span>`);
      setText($("#bnHead"), wonHere ? bnInfo(bnSettled).name : left === 0 ? "You have every random banner"
        : !d.line ? "Play EASHL, get random banners" : free > 0 ? `${plural(free, "random banner")} to redeem` : `${plural(next, "more EASHL game")} to go`);
      const line = left === 0 ? "New ones show up here when they're added."
        : !d.line ? `One for every ${every} EASHL games. Your games couldn't be read yet: play one, or try again in a minute.`
        : `One for every ${every} EASHL games you play. ${plural(+int(r.games), "game")} so far.`;
      setText($("#bnSub"), wonHere ? (free > 0 ? `It's yours. ${free} more to redeem.` : left === 0 ? "It's yours, and it was the last one." : `It's yours. The next one is ${plural(next, "EASHL game")} away.`) : line);
      show($("#bnPips"), left > 0 && !!d.line);
      const full = free > 0 && !wonHere ? every : every - next;
      rebuild($("#bnPips"), `${full}/${every}`, () => Array.from({ length: Math.min(every, 20) }, (_, i) => `<i class="${i < full ? "on" : ""}"></i>`).join(""));
      const btn = $("#bnRedeemBtn");
      show(btn, left > 0 && (!wonHere || free > 0));
      btn.disabled = free < 1 || S.banner_redeeming;
      setText($("#bnRedeemText"), wonHere ? "Redeem another" : "Redeem");
      const wear = $("#bnWear");
      show(wear, !!wonHere);
      wear.disabled = d.equipped === bnSettled || S.banner_equipping !== "";
      setText(wear, d.equipped === bnSettled ? "In use" : "Use this one");
    }
    const others = rows.filter((b) => b.stat !== "random");
    setText($("#bnRandomSub"), `${got} of ${random.length} found`);
    setText($("#bnChallengeSub"), `${others.filter((b) => b.unlocked).length} of ${others.length} unlocked`);
    // Yours first; the short row starts with the one in use.
    const first = (list, ...tests) => list.map((b) => [tests.findIndex((f) => f(b)), b]).map(([i, b]) => [i < 0 ? tests.length : i, b]).sort((a, b) => a[0] - b[0]).map(([, b]) => b);
    const mine = (b) => b.unlocked;
    const grids = [["#bnShort", first(rows, (b) => b.id === d.equipped, (b) => b.unlocked && b.stat === "random", mine).slice(0, 6)],
      ["#bnRandom", first(random, mine)], ["#bnChallenge", others]];
    for (const [id, list] of grids) {
      keepFocus($(id), () => rebuild($(id), JSON.stringify([list, d.equipped, S.banner_equipping]), () => list.map((b) => bnCard(b, d.equipped, S.banner_equipping)).join("")));
    }
    show($("#bnShort"), !bnAll);
    show($("#bnAll"), bnAll);
    show($("#bnRandomBox"), random.length > 0);
    setText($("#bnMore"), bnAll ? "Show fewer" : `Show all ${rows.length}`);
    $("#bnMore").setAttribute("aria-expanded", String(bnAll));
  }
  // Rebuilding a grid keeps the keyboard (and controller) on the same card.
  function keepFocus(el, change) {
    const at = el.contains(document.activeElement) ? document.activeElement.dataset.id : null;
    change();
    if (at && !el.contains(document.activeElement)) {
      const card = $$("[data-id]", el).find((c) => c.dataset.id === at);
      if (card) card.focus({ preventScroll: true });
    }
  }
  $("#bnRedeemBtn").addEventListener("click", () => {
    if (bnSpinning() || S.banner_redeeming) return;
    const ids = (S.banners.backgrounds || []).filter((b) => b.stat === "random" && !b.unlocked).map((b) => b.id);
    S.banner_redeeming = true; // until the Rust side's answer
    spinBanners(ids);
    $("#bnRedeemBtn").disabled = true;
    call("redeem_banner");
  });
  $("#bnWear").addEventListener("click", () => call("equip_banner", { id: bnSettled }));
  $("#bnRetry").addEventListener("click", () => call("refresh_banners"));
  $("#bnMore").addEventListener("click", () => { bnAll = !bnAll; renderBanners(); });
  for (const id of ["#bnShort", "#bnRandom", "#bnChallenge"]) {
    $(id).addEventListener("click", (e) => {
      const card = e.target.closest(".bn-card");
      if (card && !card.disabled && !card.classList.contains("on") && S.banner_equipping === "") call("equip_banner", { id: card.dataset.id });
    });
  }

  // --- Settings -----------------------------------------------------------------

  const themeSeg = Seg($("#themeSeg"), [["light", "Light"], ["dark", "Dark"], ["system", "System"]], (v, e) => {
    applyTheme(v, e);
    call("set_theme", { theme: v });
  });
  const gfx = (key) => (i) => call("set_graphic", { key, index: i });
  const sel = {
    fps: Select($("#selFps"), gfx("fps")),
    engine: Select($("#selEngine"), gfx("engine")),
    display: Select($("#selDisplay"), gfx("display")),
    size: Select($("#selSize"), gfx("size")),
    render: Select($("#selRender"), gfx("render")),
    upscale: Select($("#selUpscale"), gfx("upscale")),
    aniso: Select($("#selAniso"), gfx("aniso")),
    aa: Select($("#selAa"), gfx("aa")),
    hudCorner: Select($("#selHudCorner"), gfx("hud_corner")),
    mic: Select($("#selMic"), (i) => call("set_voice_input", { index: i })),
    runner: Select($("#selRunner"), (i) => call("set_runner", { index: i })),
  };
  // On/off graphics settings: the same set_graphic call, index 1 = on.
  const gfxSwitch = (id, key) => Switch($(id), (on) => call("set_graphic", { key, index: on ? 1 : 0 }));
  const gfxSw = {
    vsync: gfxSwitch("#vsyncSwitch", "vsync"),
    shadows: gfxSwitch("#shadowSwitch", "shadows"),
    hudFps: gfxSwitch("#hudFpsSwitch", "hud_fps"),
    hudPing: gfxSwitch("#hudPingSwitch", "hud_ping"),
    hudBox: gfxSwitch("#hudBoxSwitch", "hud_box"),
    hudDetails: gfxSwitch("#hudDetailsSwitch", "hud_details"),
    goalCards: gfxSwitch("#goalCardsSwitch", "goal_cards"),
  };
  const autoSwitch = Switch($("#autoSwitch"), (on) => call("set_auto_update", { on }));
  const gfxModSwitch = Switch($("#gfxModSwitch"), (on) => call("set_graphics_mod", { on }));
  const voiceSwitch = Switch($("#voiceSwitch"), (on) => call("set_voice_enabled", { on }));

  // --- Advanced controller settings (the game's pad_* keys, shared/input/pad_tuning.h) ---
  const PAD_KEYS = ["A", "B", "X", "Y", "LB", "RB", "LT", "RT", "L3", "R3", "BACK", "START",
    "DPAD_UP", "DPAD_DOWN", "DPAD_LEFT", "DPAD_RIGHT"];
  const PAD_NAMES = ["A", "B", "X", "Y", "LB", "RB", "LT", "RT", "L3", "R3", "Back", "Start",
    "D-pad up", "D-pad down", "D-pad left", "D-pad right"];
  const PAD_CURVES = ["Linear", "Snappy", "Exponential", "S-curve"];
  // Stick presets: [sens, anti-deadzone, outer deadzone, curve] for the left, then the right stick.
  const STICK_PRESETS = [
    ["Default (no change)", [100, 0, 100, 0], [100, 0, 100, 0]],
    ["Competitive Deker", [125, 10, 90, 0], [165, 18, 82, 1]],
    ["Sniper Snap (Quick Release)", [120, 8, 92, 0], [185, 22, 78, 1]],
    ["High Agility Skating", [160, 15, 85, 3], [140, 12, 88, 0]],
  ];
  const STICK_FIELDS = ["sens", "antidz", "outer", "curve"];
  // Remap presets: the pairs of inputs that swap.
  const REMAP_PRESETS = [
    ["Default", []],
    ["Flipped bumpers and triggers", [["LB", "LT"], ["RB", "RT"]]],
    ["Swap stick clicks", [["L3", "R3"]]],
    ["Invert face buttons", [["A", "B"], ["X", "Y"]]],
  ];
  // Controller layouts (the game's pad_layout): Auto (default: the connected pad's
  // layout: PlayStation on a Sony pad, Switch on a Switch pad, Xbox otherwise), Xbox,
  // Switch (label over position, the way Steam maps a Switch pad: the Switch's A is the
  // game's A, B is B, X is X, Y is Y — the game's own Xbox icons with the A/B and X/Y
  // swap in pad_remap), PlayStation (PlayStation button icons) and Custom (the manual
  // pad_remap from Advanced controller settings). The Switch layout (and Auto with a
  // Switch pad) writes the swap to pad_remap when the player has no remap of their own.
  const PAD_LAYOUTS = [["auto", "Auto"], ["xbox", "Xbox"], ["switch", "Switch"], ["playstation", "PlayStation"], ["custom", "Custom"]];
  // The pad picture in Settings > Controller: the face buttons in the selected
  // layout's own labels. Xbox: A bottom, B right, X left, Y top. Switch: A right,
  // B bottom, X top, Y left. PlayStation: ✕ bottom, ○ right, □ left, △ top. Custom:
  // the manual remap's output for each face button (bottom A, right B, left X, top Y).
  const PAD_ART = {
    xbox: { top: "Y", left: "X", right: "B", bottom: "A" },
    switch: { top: "X", left: "Y", right: "A", bottom: "B" },
    playstation: { top: "tri", left: "sq", right: "cir", bottom: "cross" },
  };
  const PAD_ART_WORDS = {
    tri: "triangle", sq: "square", cir: "circle", cross: "cross",
    BACK: "Back", START: "Start", DPAD_UP: "D-pad up", DPAD_DOWN: "D-pad down", DPAD_LEFT: "D-pad left", DPAD_RIGHT: "D-pad right",
  };
  const PAD_ART_SHORT = { BACK: "BK", START: "ST", DPAD_UP: "DU", DPAD_DOWN: "DD", DPAD_LEFT: "DL", DPAD_RIGHT: "DR" };
  // What each button does in the game. The face buttons are the game's A/B/X/Y actions
  // (A select/continue, B back/cancel); the other parts are the same in every layout.
  const PAD_FACE_OUT = { bottom: "A", right: "B", left: "X", top: "Y" };
  // Raw HID pads (mapping ""): the PowerA Switch pad's buttons 0..3 are the Switch's Y,
  // B, A, X. The art's label for each game action: Xbox and Switch use A/B/X/Y,
  // PlayStation cross/circle/square/triangle.
  const PAD_ACTIONS = {
    A: "Select / Continue", B: "Back / Cancel", X: "the game's X", Y: "the game's Y",
    LB: "change page", RB: "change page", LT: "trigger", RT: "trigger", L3: "stick click", R3: "stick click",
    BACK: "Back button", START: "Start button", DPAD_UP: "D-pad up", DPAD_DOWN: "D-pad down", DPAD_LEFT: "D-pad left", DPAD_RIGHT: "D-pad right",
  };
  const PAD_PARTS = {
    ls: "Left stick → move / skate", rs: "Right stick → stickhandle / aim",
  };
  // The D-pad arms and the small buttons on the art. The small buttons follow the layout:
  // Back/Start are View/Menu on Xbox, Minus/Plus on Switch and Share/Options on PlayStation;
  // Guide/Home is the Home button on Switch and PS on PlayStation; Share/Capture is Capture
  // on Switch and Share on PlayStation. The Xbox One art has no Guide or Share button, so
  // those two only show the caption there.
  const PAD_DPAD_DIRS = { "dpad-up": "up", "dpad-down": "down", "dpad-left": "left", "dpad-right": "right" };
  const PAD_SMALL = {
    xbox: { back: "view", start: "menu", guide: null, share: null },
    switch: { back: "minus", start: "plus", guide: "home", share: "capture" },
    playstation: { back: "share", start: "options", guide: "ps", share: "share" },
  };
  const PAD_SMALL_NAMES = {
    xbox: { back: "View", start: "Menu", guide: "Guide", share: "Share" },
    switch: { back: "Minus", start: "Plus", guide: "Home", share: "Capture" },
    playstation: { back: "Share", start: "Options", guide: "PS", share: "Share" },
  };
  const PAD_SMALL_ACTIONS = { back: "Back button", start: "Start button", guide: "Home / Guide", share: "Screenshot / Capture" };
  const PAD_SMALL_TEXT = {
    view: "View → Back button", menu: "Menu → Start button",
    minus: "Minus → Back button", plus: "Plus → Start button", home: "Home → Home / Guide",
    capture: "Capture → Screenshot / Capture", options: "Options → Start button", ps: "PS → Home / Guide",
  };
  const PAD_STICK_NAMES = { ls: "Left stick", rs: "Right stick" };
  const PAD_STICK_DIRS = ["right", "up-right", "up", "up-left", "left", "down-left", "down", "down-right"];
  const padStickDir = (x, y) => {
    const deg = Math.atan2(-y, x) * 180 / Math.PI;
    return PAD_STICK_DIRS[((Math.round(deg / 45) % 8) + 8) % 8];
  };
  // The controller art (pad-art.js): the CC0 OpenGameArt "8th Gen Console Vector Gamepad
  // Collection" — Xbox One, DualShock 4 and Switch Joy-Con, each with data-key groups for
  // the face buttons, D-pad arms, sticks, bumpers and small buttons, plus stick direction
  // arrows. Custom uses the Xbox art with the manual remap's output drawn in the face buttons.
  const PAD_ART_SVGS = window.RS_PAD_ART || {};
  const PAD_ART_COLORS = { A: "#00ff00", B: "#ff0000", X: "#6699ff", Y: "#ffff00" };
  const padTrigNames = (art) => art === "switch" ? ["ZL", "ZR"] : art === "playstation" ? ["L2", "R2"] : ["LT", "RT"];
  const padPartText = (key, art) => {
    if (key === "lb") return art === "switch" ? "L → change page" : art === "playstation" ? "L1 → change page" : "LB → change page";
    if (key === "rb") return art === "switch" ? "R → change page" : art === "playstation" ? "R1 → change page" : "RB → change page";
    if (key === "lt") return `${padTrigNames(art)[0]} → trigger`;
    if (key === "rt") return `${padTrigNames(art)[1]} → trigger`;
    if (PAD_DPAD_DIRS[key]) return `D-pad ${PAD_DPAD_DIRS[key]} → move / navigate`;
    if (key === "share") return art === "playstation" ? "Share → Back button" : "Share → Screenshot / Capture";
    if (PAD_SMALL_TEXT[key]) return PAD_SMALL_TEXT[key];
    return PAD_PARTS[key] || "";
  };
  const padFaceLabels = (art, map) => art === "custom"
    ? { bottom: map[0], right: map[1], left: map[2], top: map[3] }
    : PAD_ART[art];
  // What each face button does in the game: the game's own A/B/X/Y actions, except
  // Custom (the manual remap's output). The Switch art is position-linked too: the game
  // reads a Switch pad positionally and the Switch icon set shows the Switch labels
  // (bottom B is the game's A: Select / Continue, right A is B: Back / Cancel).
  const padFaceOut = (pos, art, map) => art === "custom" ? map[PAD_KEYS.indexOf(PAD_FACE_OUT[pos])]
    : PAD_FACE_OUT[pos];
  // What the picture shows right now: the stored layout, the art it resolves to (Auto is
  // PlayStation on a Sony pad, Switch on a Switch pad, Xbox otherwise) and the manual remap.
  const padArtState = () => {
    const stored = PAD_LAYOUTS.some(([k]) => k === S.pad_layout) ? S.pad_layout : "auto";
    const art = stored === "auto" ? (S.pad_sony ? "playstation" : S.pad_switch ? "switch" : "xbox") : stored;
    return { stored, art, map: padMap() };
  };
  const padHitLabel = (key, st) => {
    const { art, map } = st;
    if (!PAD_FACE_OUT[key]) {
      if (PAD_DPAD_DIRS[key]) return `D-pad ${PAD_DPAD_DIRS[key]}: move / navigate`;
      if (key === "ls") return "Left stick: move / skate";
      if (key === "rs") return "Right stick: stickhandle / aim";
      if (key === "lb") return art === "switch" ? "L: change page" : art === "playstation" ? "L1: change page" : "LB: change page";
      if (key === "rb") return art === "switch" ? "R: change page" : art === "playstation" ? "R1: change page" : "RB: change page";
      if (key === "lt") return `${padTrigNames(art)[0]}: trigger`;
      if (key === "rt") return `${padTrigNames(art)[1]}: trigger`;
      const small = padPartText(key, art);
      return small ? small.replace(" → ", ": ") : key;
    }
    const b = padFaceLabels(art, map);
    const out = padFaceOut(key, art, map);
    return `${PAD_ART_WORDS[b[key]] || b[key]}: ${PAD_ACTIONS[out] || out}`;
  };
  function padArtSvg(st) {
    const { stored, art, map } = st;
    const src = PAD_ART_SVGS[art === "custom" ? "xbox" : art];
    if (!src) return null;
    const tpl = document.createElement("template");
    tpl.innerHTML = src;
    const svg = tpl.content.querySelector("svg");
    if (!svg) return null;
    const b = padFaceLabels(art, map);
    const word = (v) => PAD_ART_WORDS[v] || v;
    const name = stored === "auto"
      ? `Auto (${art === "playstation" ? "PlayStation pad" : art === "switch" ? "Switch pad" : "Xbox art"})`
      : PAD_LAYOUTS.find(([k]) => k === stored)[1];
    const label = `${name} pad face buttons: ${word(b.top)} top, ${word(b.right)} right, ${word(b.bottom)} bottom, ${word(b.left)} left`;
    svg.setAttribute("role", "group");
    svg.setAttribute("aria-label", label);
    if (art === "custom") svg.classList.add("custom");
    svg.querySelectorAll("[data-key]").forEach((g) => {
      const hit = g.querySelector(".pad-hit");
      if (hit) hit.setAttribute("aria-label", padHitLabel(g.dataset.key, st));
    });
    if (art === "custom") {
      svg.querySelectorAll("[data-key]").forEach((g) => {
        const pos = g.dataset.key;
        if (!PAD_FACE_OUT[pos]) return;
        const ell = g.querySelector("ellipse");
        const out = padFaceOut(pos, art, map);
        const text = PAD_ART_SHORT[out] || out;
        const el = document.createElementNS("http://www.w3.org/2000/svg", "text");
        el.setAttribute("class", "pad-mark");
        el.setAttribute("x", ell ? ell.getAttribute("cx") : "0");
        el.setAttribute("y", ell ? ell.getAttribute("cy") : "0");
        el.setAttribute("text-anchor", "middle");
        el.setAttribute("dominant-baseline", "central");
        el.setAttribute("fill", PAD_ART_COLORS[out] || "#fff");
        el.setAttribute("font-size", text.length > 1 ? "46" : "78");
        el.textContent = text;
        g.appendChild(el);
      });
    }
    return svg;
  }
  // Clicking a button on the pad picture presses it and says what it does in the game.
  // While Settings > Controller is on screen the connected pad is polled too (the
  // WebView's Gamepad API) and its pressed buttons light up the picture the same way.
  let padPressed = null;
  let padLive = [];
  let padLiveSig = "";
  let padMapListen = null;
  const padArtBox = $("#padLayoutArt");
  const padCap = $("#padLayoutCap");
  const padSec = $("#controllerSec");
  const padCapText = (key) => {
    if (!key) return "";
    const { art, map } = padArtState();
    if (!PAD_FACE_OUT[key]) return padPartText(key, art);
    const b = padFaceLabels(art, map);
    const out = padFaceOut(key, art, map);
    const label = PAD_ART_WORDS[b[key]] || b[key];
    const action = PAD_ACTIONS[out] || out;
    return `${label.charAt(0).toUpperCase()}${label.slice(1)} → ${action}`;
  };
  const paintPadPressed = () => {
    if (!padArtBox) return;
    const live = new Set(padLive.map((i) => i.key).filter(Boolean));
    padArtBox.querySelectorAll("[data-key]").forEach((el) => {
      el.classList.toggle("pressed", el.dataset.key === padPressed || live.has(el.dataset.key));
    });
    const sticks = {};
    for (const i of padLive) if (i.stick) sticks[i.stick] = i;
    padArtBox.querySelectorAll("[data-stick]").forEach((el) => {
      const s = sticks[el.dataset.stick];
      const cap = el.querySelector(".pad-stick-cap");
      if (s && s.dir) {
        el.dataset.dir = s.dir.split("-").join(" ");
        const max = Number(el.dataset.stickMax) || 24;
        if (cap) cap.style.transform = `translate(${(s.x * max).toFixed(1)}px, ${(s.y * max).toFixed(1)}px)`;
      } else {
        delete el.dataset.dir;
        if (cap) cap.style.transform = "";
      }
    });
    const liveText = padLive.length ? padLive[padLive.length - 1].text : "";
    const text = padMapListen !== null ? "Press a button on your controller…" : (liveText || padCapText(padPressed));
    if (padCap) {
      setText(padCap, text || "Click a button");
      padCap.classList.toggle("on", !!text);
    }
  };
  const pressPad = (key) => {
    padPressed = padPressed === key ? null : key;
    paintPadPressed();
  };
  if (padArtBox) {
    padArtBox.addEventListener("click", (e) => {
      const hit = e.target.closest("[data-key]");
      if (hit) pressPad(hit.dataset.key);
      else if (e.target.closest("svg") && padPressed) { padPressed = null; paintPadPressed(); }
    });
    padArtBox.addEventListener("keydown", (e) => {
      if (e.key !== "Enter" && e.key !== " ") return;
      const hit = e.target.closest("[data-key]");
      if (!hit) return;
      e.preventDefault();
      pressPad(hit.dataset.key);
    });
  }
  // --- Live controller input on the pad picture ---
  // Chromium's Gamepad API: standard-mapped pads (Xbox, PlayStation, Switch Pro) use the
  // standard button order; pads it reports with a raw HID layout (mapping "") use the
  // generic HID gamepad order — the PowerA Switch pads: buttons 0..3 are X, A, B, Y
  // (left, bottom, right, top), 4=LB, 5=RB, 6=LT, 7=RT, 8=Back, 9=Start, 10=LS, 11=RS,
  // 12=Guide/Home, 13=Share/Capture; axes 0/1 = left stick, 2/5 = right stick (Z/Rz),
  // 9 = the D-pad hat. Standard pads put Guide on 16 and Share/Capture on 17.
  const PAD_LIVE_DEADZONE = 0.5;
  const PAD_HAT_DIRS = [["up"], ["up", "right"], ["right"], ["down", "right"], ["down"], ["down", "left"], ["left"], ["up", "left"]];
  const padHatDirs = (hat) => {
    if (typeof hat !== "number" || hat < -1.0001 || hat > 1.0001) return null;
    const raw = Math.round(((hat + 1) / 2) * 7);
    return PAD_HAT_DIRS[Math.max(0, Math.min(7, raw))];
  };
  const padDpadText = (dirs) => {
    const order = ["up", "down", "left", "right"];
    const sorted = order.filter((d) => dirs.includes(d));
    const label = sorted.length === 2 ? `${sorted[0]}-${sorted[1]}` : sorted[0];
    return `D-pad ${label} → move / navigate`;
  };
  const padLiveInputs = (gp) => {
    const { art } = padArtState();
    const std = gp.mapping === "standard";
    const btn = (i) => !!(gp.buttons[i] && (gp.buttons[i].pressed || gp.buttons[i].value > 0.5));
    const axis = (i) => (typeof gp.axes[i] === "number" ? gp.axes[i] : 0);
    const out = [];
    // The face buttons go through the same translation as the game: the browser's button
    // (standard order A, B, X, Y; or the raw HID order the launcher reports for the pad),
    // then pad_remap (the game's own input -> output list), then the art's button for the
    // action that comes out (A bottom, B right, X left, Y top in every layout).
    const PAD_ACTION_POS = { A: "bottom", B: "right", X: "left", Y: "top" };
    const faceInputs = std ? ["A", "B", "X", "Y"]
      : (Array.isArray(S.pad_raw) && S.pad_raw.length === 4 ? S.pad_raw : ["X", "A", "B", "Y"]);
    const remapList = (S.pad_remap || "").split(",");
    for (let i = 0; i < 4; i++) {
      if (!btn(i)) continue;
      const input = faceInputs[i];
      const at = PAD_KEYS.indexOf(input);
      const action = at >= 0 && remapList[at] ? remapList[at] : input;
      // The Custom art is indexed by the game's inputs (its bottom button is what the A
      // input does); the other arts are indexed by the actions.
      const key = (art === "custom" ? PAD_ACTION_POS[input] : PAD_ACTION_POS[action]) || "bottom";
      out.push({ id: key, key, name: input, text: padCapText(key) });
    }
    if (btn(4)) out.push({ id: "lb", key: "lb", name: "LB", text: padCapText("lb") });
    if (btn(5)) out.push({ id: "rb", key: "rb", name: "RB", text: padCapText("rb") });
    const trig = padTrigNames(art);
    if (btn(6)) out.push({ id: "lt", key: "lt", name: "LT", text: `${trig[0]} → ${PAD_ACTIONS.LT}` });
    if (btn(7)) out.push({ id: "rt", key: "rt", name: "RT", text: `${trig[1]} → ${PAD_ACTIONS.RT}` });
    const small = PAD_SMALL[art] || PAD_SMALL.xbox;
    const smallNames = PAD_SMALL_NAMES[art] || PAD_SMALL_NAMES.xbox;
    const smallInput = (kind, id, name) => {
      // On the DualShock 4 art the Share button is the game's Back button.
      const act = art === "playstation" && kind === "share" ? "Back button" : PAD_SMALL_ACTIONS[kind];
      out.push({ id, key: small[kind], name, text: `${smallNames[kind]} → ${act}` });
    };
    if (btn(8)) smallInput("back", "back", "BACK");
    if (btn(9)) smallInput("start", "start", "START");
    if (btn(std ? 16 : 12)) smallInput("guide", "guide", null);
    if (btn(std ? 17 : 13)) smallInput("share", "share", null);
    const rx = std ? 2 : (typeof gp.axes[5] === "number" ? 2 : 3);
    const ry = std ? 3 : (typeof gp.axes[5] === "number" ? 5 : 4);
    const stick = (id) => {
      const x = axis(id === "ls" ? 0 : rx), y = axis(id === "ls" ? 1 : ry);
      if (Math.abs(x) <= PAD_LIVE_DEADZONE && Math.abs(y) <= PAD_LIVE_DEADZONE) return null;
      const dir = padStickDir(x, y);
      const mag = Math.min(1, Math.hypot(x, y));
      return { id, key: id, name: null, stick: id, dir, x, y, text: `${PAD_STICK_NAMES[id]} → ${dir} (${mag.toFixed(2)})` };
    };
    if (btn(10)) out.push({ id: "l3", key: "ls", name: "L3", text: padCapText("ls") });
    if (btn(11)) out.push({ id: "r3", key: "rs", name: "R3", text: padCapText("rs") });
    for (const id of ["ls", "rs"]) {
      const s = stick(id);
      if (s) out.push(s);
    }
    const dirs = [];
    if (std) {
      if (btn(12)) dirs.push("up");
      if (btn(13)) dirs.push("down");
      if (btn(14)) dirs.push("left");
      if (btn(15)) dirs.push("right");
    } else {
      const hat = gp.axes[9];
      if (typeof hat === "number") {
        const hd = padHatDirs(hat);
        if (hd) dirs.push(...hd);
      } else {
        if (btn(12)) dirs.push("up");
        if (btn(13)) dirs.push("down");
        if (btn(14)) dirs.push("left");
        if (btn(15)) dirs.push("right");
      }
    }
    if (dirs.length) {
      const text = padDpadText(dirs);
      for (const dir of dirs) {
        out.push({ id: `dpad-${dir}`, key: `dpad-${dir}`, name: `DPAD_${dir.toUpperCase()}`, text });
      }
    }
    return out;
  };
  const padLivePoll = () => {
    requestAnimationFrame(padLivePoll);
    const on = S && padSec && !padSec.hidden && !(padSec.closest(".page") && padSec.closest(".page").hidden) && !document.hidden;
    let next = [];
    if (on && navigator.getGamepads) {
      const pads = [...navigator.getGamepads()].filter((g) => g && g.connected);
      let active = null;
      // A raw HID pad (the physical Switch pad) wins over a standard-mapped one (a
      // virtual Xbox pad re-encoding it), so the light follows the physical labels.
      for (const gp of pads) {
        if (gp.mapping === "standard") continue;
        const inputs = padLiveInputs(gp);
        if (inputs.length) { active = inputs; break; }
      }
      if (!active) {
        for (const gp of pads) {
          const inputs = padLiveInputs(gp);
          if (inputs.length) { active = inputs; break; }
        }
      }
      if (active) {
        const byId = new Map(active.map((i) => [i.id, i]));
        const prevIds = new Set(padLive.map((i) => i.id));
        for (const i of padLive) if (byId.has(i.id)) next.push(byId.get(i.id));
        for (const i of active) if (!prevIds.has(i.id)) next.push(i);
      }
    }
    if (padMapListen !== null) {
      const prevIds = new Set(padLive.map((i) => i.id));
      const hit = next.find((i) => !prevIds.has(i.id) && i.name);
      if (hit) {
        const map = padMap();
        map[padMapListen] = hit.name;
        padSet({ pad_remap: remapText(map) });
        setPadMapListen(null);
      }
    }
    const sig = next.map((i) => `${i.id}:${i.key}:${i.name}:${i.text}`).join("|");
    if (sig !== padLiveSig) {
      padLiveSig = sig;
      padLive = next;
      paintPadPressed();
    }
  };
  requestAnimationFrame(padLivePoll);
  const remapOf = (pairs) => {
    const map = PAD_KEYS.slice();
    for (const [a, b] of pairs) {
      const i = PAD_KEYS.indexOf(a), j = PAD_KEYS.indexOf(b);
      [map[i], map[j]] = [map[j], map[i]];
    }
    return map;
  };
  const remapText = (map) => (map.every((k, i) => k === PAD_KEYS[i]) ? "" : map.join(","));
  const padMap = () => {
    const list = (S && S.pad_remap) ? S.pad_remap.split(",") : [];
    return PAD_KEYS.map((k, i) => (PAD_KEYS.includes(list[i]) ? list[i] : k));
  };
  const padSet = (values) => call("set_controller", { values });
  // Click-to-map: click Map on a remap row, then press a button on the pad; the next new
  // physical button sets that row's output (the live input's logical name, PAD_KEYS).
  const setPadMapListen = (i) => {
    padMapListen = i;
    $$("#padRemaps .pad-map").forEach((b) => {
      const on = Number(b.dataset.row) === i;
      b.classList.toggle("on", on);
      setText(b, on ? "Press…" : "Map");
    });
    paintPadPressed();
  };
  const togglePadMap = (i) => setPadMapListen(padMapListen === i ? null : i);
  document.addEventListener("click", (e) => {
    if (padMapListen !== null && !e.target.closest(".pad-map")) setPadMapListen(null);
  });
  document.addEventListener("keydown", (e) => {
    if (e.key === "Escape" && padMapListen !== null) setPadMapListen(null);
  });
  const stickValues = (preset) => {
    const values = {};
    ["ls", "rs"].forEach((side, s) => STICK_FIELDS.forEach((f, n) => { values[`pad_${side}_${f}`] = preset[s + 1][n]; }));
    return values;
  };
  const openControllerPanel = () => {
    const panel = $("#controllerPanel");
    if (panel.hidden) {
      panel.hidden = false;
      setText($("#controllerOpenText"), "Close");
    }
  };
  const pad = {
    layout: Select($("#padLayout"), (i) => {
      if (i >= PAD_LAYOUTS.length) return;
      const key = PAD_LAYOUTS[i][0];
      padSet({ pad_layout: key }).then(() => {
        // Custom shows the button mapping right under the layout row.
        if (key === "custom") {
          const el = $("#padCustomMap");
          if (el && !el.hidden) el.scrollIntoView({ block: "nearest", behavior: "smooth" });
        }
      });
    }),
    stickPreset: Select($("#padStickPreset"), (i) => { if (i < STICK_PRESETS.length) padSet(stickValues(STICK_PRESETS[i])); }),
    lsCurve: Select($("#padLsCurve"), (i) => padSet({ pad_ls_curve: i })),
    rsCurve: Select($("#padRsCurve"), (i) => padSet({ pad_rs_curve: i })),
    remapPreset: Select($("#padRemapPreset"), (i) => {
      if (i < REMAP_PRESETS.length) padSet({ pad_remap: remapText(remapOf(REMAP_PRESETS[i][1])) });
    }),
    mute: Switch($("#padMute"), (on) => padSet({ pad_mute_p2: on })),
    kbm: Switch($("#menuKbm"), (on) => padSet({ menu_kbm: on })),
  };
  // Sliders: [element id, key, how the value reads]. The label follows the drag; the value
  // is saved when the slider is let go.
  const PAD_SLIDERS = [
    ["padLsSens", "pad_ls_sens", (v) => `${(v / 100).toFixed(2)}x`],
    ["padLsAnti", "pad_ls_antidz", (v) => `${v}%`],
    ["padLsOuter", "pad_ls_outer", (v) => `${v}%`],
    ["padRsSens", "pad_rs_sens", (v) => `${(v / 100).toFixed(2)}x`],
    ["padRsAnti", "pad_rs_antidz", (v) => `${v}%`],
    ["padRsOuter", "pad_rs_outer", (v) => `${v}%`],
    ["padRumble", "pad_rumble", (v) => (v === 0 ? "Off" : `${v}%`)],
  ];
  const paintSlider = (input, fmt) => {
    const v = Number(input.value);
    input.style.setProperty("--fill", `${((v - input.min) / (input.max - input.min)) * 100}%`);
    setText($(`#${input.id}Out`), fmt(v));
  };
  for (const [id, key, fmt] of PAD_SLIDERS) {
    const input = $(`#${id}`);
    input.addEventListener("input", () => paintSlider(input, fmt));
    input.addEventListener("change", () => padSet({ [key]: Number(input.value) }));
  }
  const padRemaps = PAD_NAMES.map((name, i) => {
    const row = document.createElement("div");
    row.className = "pad-remap";
    row.innerHTML = `<span>${esc(name)}</span><div class="pad-remap-ctl"><div></div><button type="button" class="btn line small pad-map" data-row="${i}" aria-label="Map ${esc(name)}: press a button on your controller">Map</button></div>`;
    $("#padRemaps").appendChild(row);
    row.querySelector(".pad-map").addEventListener("click", () => togglePadMap(i));
    return Select(row.querySelector(".pad-remap-ctl > div"), (j) => {
      const map = padMap();
      map[i] = PAD_KEYS[j];
      padSet({ pad_remap: remapText(map) });
    });
  });
  $("#controllerOpen").addEventListener("click", () => {
    const panel = $("#controllerPanel");
    panel.hidden = !panel.hidden;
    setText($("#controllerOpenText"), panel.hidden ? "Open" : "Close");
  });
  $("#padRemapReset").addEventListener("click", () => padSet({ pad_remap: "" }));
  $("#padDefaults").addEventListener("click", () =>
    padSet({ ...stickValues(STICK_PRESETS[0]), pad_layout: "", pad_remap: "", pad_rumble: 100, pad_mute_p2: false }));
  function paintController() {
    const values = S.pad_values || {};
    const st = padArtState();
    const map = st.map;
    const layout = PAD_LAYOUTS.findIndex(([k]) => k === st.stored);
    pad.layout.set(PAD_LAYOUTS.map(([, n]) => n), layout < 0 ? 0 : layout);
    // The button mapping sits under the layout row, shown for the Custom layout.
    show($("#padCustomMap"), st.stored === "custom");
    if (st.stored !== "custom" && padMapListen !== null) setPadMapListen(null);
    const art = $("#padLayoutArt");
    const artKey = st.stored === "custom" ? `custom:${map.slice(0, 4).join(",")}` : st.stored === "auto" ? `auto:${st.art}` : st.stored;
    if (art && art.dataset.key !== artKey) {
      const svg = padArtSvg(st);
      if (svg) {
        art.dataset.key = artKey;
        art.dataset.layout = st.stored;
        art.dataset.art = st.art;
        art.replaceChildren(svg);
        padPressed = null;
        paintPadPressed();
      }
    }
    const stick = (side) => STICK_FIELDS.map((f) => values[`pad_${side}_${f}`]);
    const ls = stick("ls"), rs = stick("rs");
    const preset = STICK_PRESETS.findIndex((p) => p[1].every((v, n) => v === ls[n]) && p[2].every((v, n) => v === rs[n]));
    const presetNames = STICK_PRESETS.map((p) => p[0]);
    if (preset < 0) presetNames.push("Custom");
    pad.stickPreset.set(presetNames, preset < 0 ? presetNames.length - 1 : preset);
    pad.lsCurve.set(PAD_CURVES, ls[3]);
    pad.rsCurve.set(PAD_CURVES, rs[3]);
    for (const [id, key, fmt] of PAD_SLIDERS) {
      const input = $(`#${id}`);
      setVal(input, String(values[key]));
      paintSlider(input, fmt);
    }
    const remap = REMAP_PRESETS.findIndex((p) => remapOf(p[1]).every((k, i) => k === map[i]));
    const remapNames = REMAP_PRESETS.map((p) => p[0]);
    if (remap < 0) remapNames.push("Custom");
    pad.remapPreset.set(remapNames, remap < 0 ? remapNames.length - 1 : remap);
    padRemaps.forEach((sel, i) => sel.set(PAD_NAMES, PAD_KEYS.indexOf(map[i])));
    pad.mute.set(S.pad_mute_p2);
    pad.kbm.set(S.menu_kbm);
  }
  const stagingSwitch = Switch($("#stagingSwitch"), (on) => call("set_staging", { on }));
  let passwordChanges = null;
  let renames = null;
  let wasReset = false;

  let graphicsReady = false;
  function setupGraphics() {
    if (!S.apple_silicon) return;
    const hint = (id, text) => setText($(id).closest(".row").querySelector("small"), text);
    setText($("#gfxSec .muted"), "Changes apply the next time you start the game from the launcher.");
    hint("#selEngine", "Native Metal is the default. Metal 4 Direct may take longer to start while it prepares shaders.");
    hint("#selFps", "For smoother motion, try matching your display refresh rate, such as 60 fps on a 60 Hz display. Direct Play uses its own timing.");
    hint("#vsyncSwitch", "Sync the picture to your display to reduce tearing. Turning this off may reduce input delay.");
    hint("#selDisplay", "Borderless fills the current desktop. Fullscreen opens the game in its own macOS Space.");
    setText($("#selSize").closest(".row").querySelector("b"), "Window size (points)");
    hint("#selSize", "On a 2× Retina display, 640 × 360 gives a 720p window and 1280 × 720 gives a 1440p window. Render resolution stays the same.");
    hint("#selRender", "Choose how many pixels the game draws. 1440p draws four times as many as 720p and can lower frame rate.");
    hint("#selUpscale", "System fit lets macOS enlarge the picture. Bilinear and MetalFX use the GPU at display resolution. MetalFX can lower FPS. 1:1 leaves borders in larger windows.");
    for (const id of ["#selAniso", "#selAa", "#shadowSwitch"]) {
      show($(id).closest(".row"), false);
    }
  }

  function renderSettings() {
    if (!graphicsReady && S.installed) {
      setupGraphics();
      graphicsReady = true;
    }
    show($("#gfxSec"), S.installed);
    show($("#gfxModRow"), !S.apple_silicon);
    gfxModSwitch.set(S.graphics_mod, !S.graphics_mod_busy && !S.game_running && !S.launch_busy);
    if (S.installed) {
      sel.fps.set(S.apple_silicon
        ? ["Mac default", "30 fps", "60 fps", "90 fps", "120 fps", "144 fps", "165 fps", "240 fps", "Uncapped"]
        : ["Game default (30 / 60)", "60 fps", "120 fps", "144 fps", "165 fps", "240 fps", "Uncapped"], S.fps_index);
      show($("#engineRow"), S.engine_available);
      sel.engine.set(S.apple_silicon ? S.mac_engines : ["Standard", "New (Beta)"], S.engine_index);
      show($("#engineFailed"), S.engine_failed);
      sel.display.set(["Windowed", "Borderless", "Fullscreen"], S.display_index);
      sel.size.set(S.window_sizes, S.window_size_index, S.display_index === 0);
      sel.render.set(S.apple_silicon
        ? S.mac_resolutions
        : ["720p (console)", "1080p (sharper)", "1440p (sharpest)"], S.render_index);
      sel.upscale.set(S.upscale_names, S.upscale_index);
      sel.aniso.set(["Off", "1x", "2x", "4x", "8x", "16x (sharpest)"], S.aniso_index);
      sel.aa.set(["Off", "FXAA"], S.aa_index);
      gfxSw.vsync.set(S.vsync);
      gfxSw.shadows.set(S.soft_shadows);
      gfxSw.hudFps.set(S.hud_fps);
      gfxSw.hudPing.set(S.hud_ping);
      sel.hudCorner.set(["Top left", "Top right", "Bottom left", "Bottom right"], S.hud_corner);
      gfxSw.hudBox.set(S.hud_box);
      gfxSw.hudDetails.set(S.hud_details);
      gfxSw.goalCards.set(S.goal_cards);
    }
    show($("#hudSec"), S.installed && !S.apple_silicon);
    show($("#goalSec"), S.installed && !S.apple_silicon);
    show($("#voiceSec"), S.installed && !S.apple_silicon);
    if (S.installed) {
      voiceSwitch.set(S.voice_enabled);
      sel.mic.set(S.voice_inputs, S.voice_input_index, S.voice_enabled);
    }
    show($("#controllerSec"), S.installed && !S.apple_silicon);
    if (S.installed) paintController();
    show($("#runnerSec"), S.show_runner);
    if (S.show_runner) {
      sel.runner.set(S.runner_names, S.runner_index);
      setText($("#runnerNote"), S.runner_note);
      setVal($("#protonDir"), S.proton_dir);
    }

    setText($("#verTitle"), "RinkSide " + S.version);
    setText($("#verNote"), S.update_note !== "" ? S.update_note
      : S.packaged ? "Checks the server for a new release." : "A development build: it doesn't update itself.");
    const up = $("#updateBtn");
    show(up, S.packaged);
    up.disabled = S.update_busy || S.game_running;
    setText($("#updateBtnText"), S.update_busy ? "Checking..." : "Check for updates");
    show($("#autoRow"), S.packaged);
    autoSwitch.set(S.auto_update);

    setText($("#acctRowTitle"), S.signed_in ? "Signed in as " + S.username : "Not signed in");
    setText($("#acctRowNote"), S.signed_in ? "Signing out here also ends the session on the server." : "Sign in to play online.");
    show($("#signOutBtn"), S.signed_in);
    show($("#signInBtn"), !S.signed_in);
    // Developers only: staging signs them in with this account, no second sign-in.
    show($("#stagingRow"), S.staging_available);
    stagingSwitch.set(S.staging_on);
    setText($("#stagingNote"), S.staging_on
      ? "Builds under test. Turning it off goes back to " + S.main_server + "."
      : "Builds under test, for developers. You stay signed in with this account.");
    show($("#pwForm"), S.signed_in);

    // Username: once a week; the stats, friends, club and saves stay.
    show($("#nameForm"), S.signed_in);
    const waiting = S.next_rename * 1000 > Date.now();
    const when = new Date(S.next_rename * 1000).toLocaleDateString(undefined, { weekday: "short", month: "short", day: "numeric" });
    setText($("#nameNote"), waiting ? `You can change it again on ${when}.`
      : "Once a week. Your stats, friends, club and saves stay with you, and your old profile link still works.");
    $("#nameNew").disabled = waiting;
    if (renames !== null && S.renames !== renames) $("#nameNew").value = "";
    renames = S.renames;
    paintNameButton();

    // Discord: linked (its picture and name, Unlink) or not (Link Discord).
    const linked = S.discord_name !== "";
    const linking = S.discord_busy && S.discord_link_busy;
    show($("#discordRow"), S.signed_in);
    const pic = $("#discordPic");
    show(pic, linked && S.discord_avatar !== "");
    if (linked && S.discord_avatar && pic.getAttribute("src") !== S.discord_avatar) pic.src = S.discord_avatar;
    setText($("#discordTitle"), linked ? "Discord: " + S.discord_name : "Discord");
    setText($("#discordNote"), linked
      ? (S.has_password ? "You can sign in with Discord or your password." : "This account signs in with Discord. Set a password below to unlink it.")
      : "Link your Discord account to sign in with it and show your Discord picture.");
    show($("#discordLinkBtn"), !linked);
    $("#discordLinkBtn").disabled = S.discord_busy;
    setText($("#discordLinkText"), linking ? "Waiting for Discord..." : "Link Discord");
    show($("#discordUnlinkBtn"), linked);
    $("#discordUnlinkBtn").disabled = !S.has_password || S.discord_unlink_busy;
    show($("#discordLinkWait"), linking && S.discord_code !== "");
    setText($("#discordLinkCode"), S.discord_code);

    // An account made with Discord sets its first password without a current one, and so
    // does a forgotten one after signing in with Discord.
    const reset = S.password_reset;
    show($("#pwCurBox"), S.has_password && !reset);
    setText($("#pwTitle"), reset ? "Set a new password" : S.has_password ? "Change password" : "Set a password");
    setText($("#pwNote"), reset ? "You signed in with Discord, so your old password isn't needed."
      : S.has_password ? "A new password signs out every other PC."
      : "Lets you sign in with your username and password too.");
    setText($("#pwBtn"), S.has_password && !reset ? "Change" : "Set");
    if (reset && !wasReset) {
      $("#pwForm").scrollIntoView({ block: "center" });
      setTimeout(() => $("#pwNew").focus(), 300);
    }
    wasReset = reset;
    // The password fields clear once a change goes through.
    if (passwordChanges !== null && S.password_changes !== passwordChanges) {
      for (const id of ["#pwCur", "#pwNew", "#pwAgain"]) $(id).value = "";
    }
    passwordChanges = S.password_changes;
    paintPasswordButton();
  }
  function paintNameButton() {
    if (!S) return;
    const name = $("#nameNew").value.trim();
    $("#nameBtn").disabled = S.rename_busy || $("#nameNew").disabled || !/^(?=.*[A-Za-z])(?!_)(?!.*__)(?!.*_$)[A-Za-z0-9_]{3,15}$/.test(name) || name === S.username;
    setText($("#nameBtn"), S.rename_busy ? "Changing..." : "Change");
  }
  $("#nameNew").addEventListener("input", paintNameButton);
  $("#nameForm").addEventListener("submit", (e) => {
    e.preventDefault();
    if ($("#nameBtn").disabled) return;
    call("change_username", { name: $("#nameNew").value.trim() });
  });
  function paintPasswordButton() {
    if (!S) return;
    $("#pwBtn").disabled = S.password_busy || (S.has_password && !S.password_reset && $("#pwCur").value === "") || $("#pwNew").value === "";
  }
  $("#discordLinkBtn").addEventListener("click", () => call("discord_link"));
  $("#discordUnlinkBtn").addEventListener("click", () => call("discord_unlink"));
  $("#discordLinkCancel").addEventListener("click", () => call("discord_cancel"));
  for (const id of ["#pwCur", "#pwNew", "#pwAgain"]) $(id).addEventListener("input", paintPasswordButton);
  $("#pwForm").addEventListener("submit", (e) => {
    e.preventDefault();
    if ($("#pwBtn").disabled) return;
    call("change_password", { current: $("#pwCur").value, fresh: $("#pwNew").value, again: $("#pwAgain").value });
  });
  $("#updateBtn").addEventListener("click", () => call("check_updates"));
  $("#signOutBtn").addEventListener("click", () => call("sign_out"));
  $("#signInBtn").addEventListener("click", () => navigate("Account"));
  $("#runnerBrowse").addEventListener("click", () => call("browse_runner"));
  $("#protonBrowse").addEventListener("click", () => call("browse_proton_dir"));
  $("#protonDir").addEventListener("change", (e) => call("proton_dir_edited", { text: e.target.value }));

  // --- Friends ------------------------------------------------------------------

  function person({ name, initial, avatar, online, dim, status, tone, accept, add, remove, hoverOnly }) {
    const acts = [];
    if (accept) acts.push(`<button type="button" class="iconbtn solid" data-f="accept" data-n="${esc(name)}" aria-label="Accept ${esc(name)}">${icon("check")}</button>`);
    if (add) acts.push(`<button type="button" class="iconbtn" data-f="add" data-n="${esc(name)}" aria-label="Add ${esc(name)}">${icon("plus")}</button>`);
    if (remove) acts.push(`<button type="button" class="iconbtn danger ${hoverOnly ? "hover-only" : ""}" data-f="remove" data-n="${esc(name)}" aria-label="Remove ${esc(name)}">${icon("x")}</button>`);
    return `<div class="person ${dim ? "dim" : ""}" data-k="${esc(name)}">
      <span class="avatar ${dim ? "dim" : ""}">${face(avatar, initial)}${online ? '<span class="on"></span>' : ""}</span>
      <span class="who"><b>${esc(name)}</b>${status ? `<span class="${tone || ""}">${esc(status)}</span>` : ""}</span>${acts.join("")}</div>`;
  }
  const group = (t, n) => `<p class="group"><span>${esc(t)}</span><span>${n ?? ""}</span></p>`;

  let railShown = new Set();
  function renderRail() {
    show($("#railOut"), !S.signed_in);
    show($("#railAdd"), S.signed_in);
    show($("#railRefresh"), S.signed_in);
    $("#railRefresh").disabled = S.friends_busy;
    const everyone = S.online_players.length;
    setText($("#railCount"), S.signed_in && S.friends_loaded
      ? `${S.friends_online} of ${S.friends.length} in the game` + (everyone > 0 ? ` · ${everyone} online` : "") : "");
    const name = $("#railAddName");
    name.disabled = S.friend_action_busy;
    $("#railAddBtn").disabled = S.friend_action_busy || name.value.trim() === "";

    const list = $("#railList");
    if (!S.signed_in) { rebuild(list, "out", () => ""); return; }
    // Rebuilt only when the people change (busy flags alone would replay every row's fade).
    const key = JSON.stringify([S.friends, S.incoming, S.outgoing, S.request_avatars, S.online_players, S.friends_loaded,
      !S.friends_loaded && S.friends_busy]);
    rebuild(list, key, () => {
      const h = [];
      if (!S.friends_loaded) {
        h.push(`<p class="rail-msg">${S.friends_busy ? "Loading your friends..." : "Couldn't reach the server. Check your connection, then refresh."}</p>`);
      }
      const requests = S.incoming.length + S.outgoing.length;
      if (requests > 0) h.push(group("Requests", requests));
      for (const who of S.incoming) h.push(person({ name: who, initial: "+", avatar: S.request_avatars[who], status: "Wants to be friends", tone: "warn", accept: true, remove: true }));
      for (const who of S.outgoing) h.push(person({ name: who, initial: "?", avatar: S.request_avatars[who], dim: true, status: "Request sent", remove: true, hoverOnly: true }));
      if (S.friends_loaded && S.friends_online > 0) h.push(group("In the game", S.friends_online));
      for (const f of S.friends.filter((f) => f.online)) {
        h.push(person({ name: f.name, initial: f.initial, avatar: f.avatar, online: true, status: f.status || "Playing NHL Legacy", tone: "good", remove: true, hoverOnly: true }));
      }
      const offline = S.friends.length - S.friends_online;
      if (S.friends_loaded && offline > 0) h.push(group("Offline", offline));
      for (const f of S.friends.filter((f) => !f.online)) {
        h.push(person({ name: f.name, initial: f.initial, avatar: f.avatar, dim: true, remove: true, hoverOnly: true }));
      }
      if (S.friends_loaded && S.friends.length === 0 && requests === 0) {
        h.push(`<p class="rail-msg">No friends yet. Add someone by their RinkSide username, or from the players online below.</p>`);
      }
      const others = S.online_players.filter((p) => p.relation !== "Friend");
      if (S.friends_loaded && S.online_players.length > 0) h.push(group("Online now", S.online_players.length));
      for (const p of others) {
        const status = p.status !== "" ? (p.relation !== "" ? `${p.relation}, ${p.status}` : p.status)
          : p.relation !== "" ? (p.in_game ? `${p.relation}, in a game` : p.relation)
          : (p.in_game ? "In a game" : "In RinkSide");
        h.push(person({ name: p.name, initial: p.initial, avatar: p.avatar, online: true, status, tone: p.in_game ? "good" : "", add: p.relation === "" }));
      }
      h.push(`<div class="rail-note"><b>Playing a friend</b><p>Both of you: Play online, then Online Versus. The host picks Play a Friend and presses the right stick on the team screen to invite. The friend presses A to join.</p></div>`);
      return h.join("");
    });
    // Only rows that weren't there before fade in.
    const shown = new Set();
    $$("#railList .person").forEach((el) => {
      const id = el.dataset.k;
      if (!railShown.has(id)) el.classList.add("new");
      shown.add(id);
    });
    railShown = shown;
    $$("#railList button[data-f]").forEach((b) => { b.disabled = S.friend_action_busy; });
  }
  $("#railList").addEventListener("click", (e) => {
    const b = e.target.closest("button[data-f]");
    if (!b || b.disabled) return;
    const action = { accept: "accept_friend", add: "add_friend", remove: "remove_friend" }[b.dataset.f];
    call(action, { name: b.dataset.n });
  });
  $("#railAddName").addEventListener("input", () => { if (S) renderRail(); });
  $("#railAdd").addEventListener("submit", (e) => {
    e.preventDefault();
    const input = $("#railAddName");
    const name = input.value.trim();
    if (!name || S.friend_action_busy) return;
    input.value = "";
    call("add_friend", { name });
  });
  $("#railRefresh").addEventListener("click", () => call("refresh_friends"));

  // --- Lobbies (the website's Lobbies section) ------------------------------------

  // The game's team abbreviations, as its scoreboard shows them, to their cities.
  const NHL_TEAMS = { ANA: "Anaheim", ARI: "Arizona", PHX: "Phoenix", BOS: "Boston", BUF: "Buffalo", CGY: "Calgary",
    CAR: "Carolina", CHI: "Chicago", COL: "Colorado", CBJ: "Columbus", DAL: "Dallas", DET: "Detroit", EDM: "Edmonton",
    FLA: "Florida", LA: "Los Angeles", LAK: "Los Angeles", MIN: "Minnesota", MTL: "Montreal", NSH: "Nashville",
    NJ: "New Jersey", NJD: "New Jersey", NYI: "NY Islanders", NYR: "NY Rangers", OTT: "Ottawa", PHI: "Philadelphia",
    PIT: "Pittsburgh", SJ: "San Jose", SJS: "San Jose", SEA: "Seattle", STL: "St. Louis", TB: "Tampa Bay", TBL: "Tampa Bay",
    TOR: "Toronto", UTA: "Utah", VAN: "Vancouver", VGK: "Vegas", WSH: "Washington", WPG: "Winnipeg" };
  const GAME_MODES = { Ranked: "var(--red)", Versus: "var(--blue)", "Team Play": "var(--good)", "EASHL Drop-In": "var(--rank-3)",
    "EASHL Club": "var(--rank-3)", HUT: "var(--rank-4)" };
  const ROOM_KINDS = { versus: ["Versus", "var(--blue)"], team_play: ["Team Play", "var(--good)"], player: ["Player room", "var(--ink-2)"] };
  const initialOf = (n) => (n || "?").charAt(0).toUpperCase();
  // Numbers from the server as plain whole numbers (never markup).
  const int = (v) => Number.isFinite(+v) ? String(Math.trunc(+v)) : "0";
  const lbPeople = (list, note, tag) => `<ul class="lb-people">${(list || []).map((p) => p.free
    ? `<li class="free">${tag ? tag(p) : ""}<span class="avatar"></span><span>Open</span></li>`
    : `<li>${tag ? tag(p) : ""}<span class="avatar">${face(p.avatar, initialOf(p.username))}</span><span title="${esc(p.username)}">${esc(p.username)}</span>${note ? note(p) : ""}</li>`).join("")}</ul>`;
  // Each player under their own team, in line order, with the position they play (a game that is
  // too old to say its side leaves its player in "rest").
  const LINE = ["LW", "C", "RW", "LD", "RD", "G"];
  const rank = (p) => { const i = LINE.indexOf(p.position); return i < 0 ? LINE.length : i; };
  // A team's players with its open positions among them ("A" away, "H" home).
  const withOpen = (g, list, key) => [...list, ...((g.join && g.join.open) || []).filter((s) => s.startsWith(`${key}:`))
    .map((s) => ({ free: true, position: s.slice(2) }))].sort((a, b) => rank(a) - rank(b));
  // One player against another; every other game has teams of players, and a wider card.
  const isDuel = (g) => +int(g.capacity) <= 2 && (g.players || []).length <= 2;
  function teamsOf(g) {
    if (!g.sides) return null;
    const [away, home] = ["away", "home"].map((s) => (g.sides[s] || []).slice().sort((a, b) => rank(a) - rank(b)));
    const placed = new Set([...away, ...home].map((p) => p.username));
    // One against one: the other player has the other team.
    if (["Versus", "Ranked", "HUT"].includes(g.mode) && placed.size === 1 && (g.players || []).length === 2) {
      const other = g.players.find((p) => !placed.has(p.username));
      if (other) { (away.length ? home : away).push(other); placed.add(other.username); }
    }
    // An EASHL club game: the club all of a side's players are in.
    const club = (list) => (g.clubs || []).filter((c) => c.name && list.length && list.every((p) => c.players.some((q) => q.username === p.username))).map((c) => c.name)[0];
    return { away, home, rest: (g.players || []).filter((p) => !placed.has(p.username)), awayClub: club(away), homeClub: club(home) };
  }
  const posTag = (p) => LINE.includes(p.position) ? `<b class="pos">${p.position}</b>` : "";
  function lbGame(g) {
    const players = g.players || [];
    const cap = +int(g.capacity);
    const open = cap > players.length && !g.playing ? cap - players.length : 0;
    const sc = g.playing ? g.score : null;
    // The period and clock from the scoreboard; without one, how long ago it started (real time).
    const when = sc ? [sc.period, sc.clock && `${sc.clock}${sc.clock.includes(".") ? " s" : ""} left`].filter(Boolean).map(esc).join(" &middot; ")
      : +int(g.minutes) ? `Started ${int(g.minutes)} min ago` : "Started just now";
    const state = g.playing ? `<span class="lb-live"><span class="pulse" aria-hidden="true"></span>${when || "Playing"}</span>`
      : open && (g.mode || "").startsWith("EASHL Drop") ? `<span class="lb-live">${open} ${open === 1 ? "spot" : "spots"} open</span>`
      : `<span class="lb-state">Setting up</span>`;
    // The scoreboard: away left, home right, the side that leads in full ink, each above its players.
    const teams = sc ? teamsOf(g) : null;
    const trail = (goals, other) => +int(goals) < +int(other) ? " trail" : "";
    const team = (side, key, abbr, trails) => `<div class="lb-team${trails}"><b>${esc(abbr)}</b><span>${esc(teams && teams[key + "Club"] || NHL_TEAMS[abbr] || side)}</span></div>`;
    const awayTrails = sc ? trail(sc.away_score, sc.home_score) : "", homeTrails = sc ? trail(sc.home_score, sc.away_score) : "";
    const board = sc ? `<div class="lb-board">${team("Away", "away", sc.away, awayTrails)}
        <p class="lb-score"><strong class="${awayTrails}">${int(sc.away_score)}</strong><i>-</i><strong class="${homeTrails}">${int(sc.home_score)}</strong></p>${team("Home", "home", sc.home, homeTrails)}</div>`
      : !g.playing && !isDuel(g) && cap ? `<p class="lb-count"><strong>${players.length}</strong> of ${cap} players</p>` : "";
    // Who's playing: an EASHL club game by club, two players one against the other, else everyone.
    const sides = g.clubs && g.clubs.length === 2 ? g.clubs.map((c) => [c.name || "No club", c.players])
      : players.length === 2 && (g.mode === "Versus" || g.mode === "Ranked") ? [[null, [players[0]]], [null, [players[1]]]] : null;
    const who = teams ? `<div class="lb-rosters">${lbPeople(withOpen(g, teams.away, "A"), null, posTag)}${lbPeople(withOpen(g, teams.home, "H"), null, posTag)}</div>${
        teams.rest.length ? `<p class="lb-rest">Team not known yet</p>${lbPeople(teams.rest)}` : ""}`
      : sides
      ? `<div class="lb-versus">${sides.map(([name, list], i) => `<div class="lb-side${i ? " right" : ""}">${name ? `<h4>${esc(name)}</h4>` : ""}${lbPeople(list)}</div>`)
          .join('<span class="lb-vs">VS</span>')}</div>`
      : lbPeople([...players, ...Array(open).fill({ free: true })]);
    return `<article class="lb-card"><div class="lb-head"><span class="lb-kind" style="--kind-c:${GAME_MODES[(g.mode || "").split(" (")[0]] || "var(--ink-2)"}">${esc(g.mode)}</span>${state}</div>${board}${who}${lbJoin(g)}</article>`;
  }
  // Join (documentation/online/mid-match-join.md): a lobby being set up, or a free position in a
  // match in progress; a private game asks for its password. Why not, when it can't be joined.
  // Spectate: any match in progress, full or of another mode too; from there a free position can be taken.
  // The choices outlive the list's redraws (it's rebuilt when the games change).
  const joinChoice = {};
  const seatTeam = (seat) => (seat || "").split(":")[0];
  // The two teams ("A" away, "H" home), by name once the scoreboard says who plays; one with no open position can't be picked.
  function teamOptions(g, c) {
    const open = g.join.open || [], sc = g.score || {};
    if (c.team && !open.some((s) => seatTeam(s) === c.team)) c.team = "";
    return `<option value="">Any team</option>${[["A", "Away", sc.away], ["H", "Home", sc.home]].map(([key, side, abbr]) => {
      const full = !open.some((s) => seatTeam(s) === key);
      return `<option value="${key}"${c.team === key ? " selected" : ""}${full ? " disabled" : ""}>${esc(NHL_TEAMS[abbr] ? `${NHL_TEAMS[abbr]} (${side.toLowerCase()})` : side)}${full ? ", full" : ""}</option>`;
    }).join("")}`;
  }
  // The open positions of the chosen team, of either without one. A chosen position somebody took
  // meanwhile goes back to "Any position".
  function seatOptions(g, c) {
    const open = (g.join.open || []).filter((s) => !c.team || seatTeam(s) === c.team);
    const posts = LINE.filter((p) => open.some((s) => s.split(":")[1] === p));
    if (c.post && !posts.includes(c.post)) c.post = "";
    return `<option value="">Any position</option>${posts.map((p) => `<option value="${p}"${c.post === p ? " selected" : ""}>${p}</option>`).join("")}`;
  }
  // The seat to ask for ("H:LW"); "" leaves it to the server.
  function chosenSeat(g, c) {
    if (!c.team && !c.post) return "";
    const open = (g.join.open || []).filter((s) => !c.team || seatTeam(s) === c.team);
    return open.find((s) => s.split(":")[1] === c.post) || (c.team && open[0]) || "";
  }
  function lbJoin(g) {
    const j = g.join;
    const me = (S.username || "").toLowerCase();
    if (!j || !S.signed_in || (g.players || []).some((p) => (p.username || "").toLowerCase() === me)) return "";
    const access = { password: "Password", friends: "Friends only" }[j.access] || "Public";
    const no = j.ok ? "" : `${j.watch ? "Spectate only" : "Can't join"}: ${esc(j.why || "not open right now")}`;
    if (!j.ok && !j.watch) return `<p class="lb-join no"><span>${access}</span>${no}</p>`;
    const n = (g.watchers || []).length;
    const c = joinChoice[g.id] || {};
    const seats = j.ok && j.in_progress ? `<select aria-label="Team" data-join-team="${esc(g.id)}">${teamOptions(g, c)}</select><select aria-label="Position" data-join-seat="${esc(g.id)}">${seatOptions(g, c)}</select>` : "";
    const pass = j.access === "password" ? `<input type="password" data-join-pass="${esc(g.id)}" placeholder="Lobby password" value="${esc(c.password || "")}">` : "";
    const join = j.ok ? `<button type="button" class="btn small" data-join="${esc(g.id)}">${j.in_progress ? "Join match" : "Join lobby"}</button>` : "";
    const watch = j.watch ? `<button type="button" class="btn small line" data-watch="${esc(g.id)}"${j.ok ? ' title="Watch first: you can take an open position while you do"' : ""}>Spectate</button>` : "";
    return `<div class="lb-join"><p class="lb-access"><span>${access}</span>${n ? `<span>${n} watching</span>` : ""}${no ? `<span>${no}</span>` : ""}</p>${
      seats || pass ? `<div class="lb-pick">${seats}${pass}</div>` : ""}<div class="lb-go">${join}${watch}</div></div>`;
  }
  // Team games and one-on-ones each in their own grid, where every card has the same size.
  function lbGames(games) {
    const groups = [["Team games", "team", games.filter((g) => !isDuel(g))], ["One on one", "duel", games.filter(isDuel)]].filter(([, , list]) => list.length);
    return groups.map(([name, kind, list]) => `${groups.length > 1 ? `<h3 class="lb-group">${name}</h3>` : ""}<div class="lb-grid ${kind}">${list.map(lbGame).join("")}</div>`).join("");
  }
  const lobbyGame = (id) => ((S.lobbies && S.lobbies.games) || []).find((g) => String(g.id) === String(id));
  const joinSelect = (kind, id) => [...document.querySelectorAll(`#lbGames [data-join-${kind}]`)].find((x) => x.getAttribute(`data-join-${kind}`) === String(id));
  $("#lbGames").addEventListener("input", (e) => {
    const { joinTeam, joinSeat, joinPass } = e.target.dataset;
    const id = joinTeam || joinSeat || joinPass;
    if (!id) return;
    const c = (joinChoice[id] = joinChoice[id] || {});
    if (joinPass) { c.password = e.target.value; return; }
    if (joinSeat) c.post = e.target.value;
    else {
      c.team = e.target.value;
      const g = lobbyGame(id), sel = joinSelect("seat", id);
      if (g && g.join && sel) sel.innerHTML = seatOptions(g, c);
    }
    e.target.blur();
  });
  $("#lbGames").addEventListener("click", (e) => {
    const w = e.target.closest("[data-watch]");
    if (w) { call("watch_game", { game: w.dataset.watch, password: (joinChoice[w.dataset.watch] || {}).password || "" }); return; }
    const b = e.target.closest("[data-join]");
    if (!b) return;
    const c = joinChoice[b.dataset.join] || {}, g = lobbyGame(b.dataset.join);
    call("join_game", { game: b.dataset.join, seat: g && g.join ? chosenSeat(g, c) : "", password: c.password || "" });
  });
  function lbRoom(r) {
    const [kind, color] = ROOM_KINDS[r.kind] || ROOM_KINDS.player;
    const n = (r.members || []).length;
    const busy = (p) => p.status && p.status !== "In menus" ? `<small>${esc(p.status)}</small>` : "";
    return `<article class="lb-card"><div class="lb-head"><h3>${esc(r.name)}</h3><span class="lb-state"><b>${n}</b> ${n === 1 ? "player" : "players"}</span></div>
      <p class="lb-sub"><span class="lb-kind" style="--kind-c:${color}">${kind}</span>${r.locked ? "<span>Password</span>" : ""}${r.kind === "player" && r.host ? `<span>Host: ${esc(r.host)}</span>` : ""}</p>
      ${n ? lbPeople(r.members, busy) : `<p class="lb-empty">Nobody here right now.</p>`}</article>`;
  }
  function renderLobbies() {
    const d = S.lobbies;
    const none = (t) => `<p class="lb-none">${t}</p>`;
    const loading = !d && !S.lobbies_failed;
    rebuild($("#lbQueues"), JSON.stringify(d && d.queues), () => ((d && d.queues) || []).map((q) =>
      `<span class="lb-queue"><span class="pulse" aria-hidden="true"></span><b>${int(q.players)}</b> searching for ${esc(q.mode)}</span>`).join(""));
    // Not while a password or position is being chosen there: the redraw would drop it.
    const choosing = $("#lbGames").contains(document.activeElement) && /^(INPUT|SELECT)$/.test(document.activeElement.tagName);
    // The open positions still follow the match while a password is typed.
    if (choosing) (d ? d.games : []).forEach((g) => {
      if (!g.join) return;
      const c = joinChoice[g.id] || {};
      [["team", teamOptions], ["seat", seatOptions]].forEach(([kind, options]) => {
        const sel = joinSelect(kind, g.id);
        if (sel && sel !== document.activeElement) rebuild(sel, JSON.stringify([g.join.open, c.team]), () => options(g, c));
      });
    });
    else rebuild($("#lbGames"), JSON.stringify([d && d.games, S.lobbies_failed, S.username]), () => loading ? none("Loading.")
      : !d ? none("Couldn't reach the server. It tries again in a few seconds.")
      : d.games.length ? lbGames(d.games) : none("No games right now."));
    rebuild($("#lbRooms"), JSON.stringify([d && d.rooms, S.lobbies_failed]), () => loading ? none("Loading.")
      : !d ? "" : d.rooms.length ? d.rooms.map(lbRoom).join("") : none("The lobby rooms show here when the game server is up."));
  }

  // --- Start ----------------------------------------------------------------------

  function render() {
    if (!S) return;
    renderFrame();
    renderPlay();
    renderLobbies();
    renderInstall();
    renderMods();
    renderMusic();
    renderAccount();
    renderProfile();
    renderNameColors();
    renderBanners();
    renderSettings();
    renderHut();
    renderRail();
  }

  // --- HUT (the website's page, in a frame; the Rust side fetches it and signs it in) ---

  const HUT = /Windows/.test(navigator.userAgent) ? "http://hut.localhost" : "hut://localhost";
  let hutFor = null;
  const tellHut = () => $(".page.hut iframe")?.contentWindow.postMessage({ theme: S.theme, shown: page === "HUT" }, "*");
  function renderHut() {
    const who = `${S.signed_in}|${S.username}|${S.server}`;
    if (page === "HUT" && hutFor !== who) {
      hutFor = who;
      const frame = document.createElement("iframe");
      frame.title = "HUT";
      frame.sandbox = "allow-scripts allow-same-origin allow-forms"; // no way to the window or to new ones
      frame.src = `${HUT}/hut`;
      frame.onload = tellHut;
      $(".page.hut").replaceChildren(frame);
    }
    tellHut();
  }
  addEventListener("message", (e) => {
    if (e.origin !== HUT || e.source !== $(".page.hut iframe")?.contentWindow) return;
    if (e.data?.signIn) navigate("Account");
    else if (typeof e.data?.link === "string") call("open_link", { link: e.data.link });
  });

  fillIcons();
  if (!bridge) {
    document.body.classList.remove("booting");
    return;
  }
  bridge.listen("state", (e) => apply(e.payload));
  bridge.invoke("snapshot").then((s) => {
    apply(s);
    syncMaximized();
    // Shown once it has drawn, then faded in.
    requestAnimationFrame(() => requestAnimationFrame(() => {
      if (win && win.show) win.show();
      document.body.classList.remove("booting");
      placeTabInk();
      themeSeg.place();
    }));
  });
})();
