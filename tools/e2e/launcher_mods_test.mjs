// E2E: the launcher's Mods page, custom rosters (a roster folder with a roster save) and Music
// page (from the community launcher fork sean6on5/rinkside-launcher-test, branch mods-menu),
// driven in the real launcher (WebView2 over the DevTools protocol) against a throwaway install.
//
//   node tools/e2e/launcher_mods_test.mjs <launcher exe> <run dir> [<installed game root>]
//
// <installed game root> (default: the launcher.json install_dir) lends its music
// (game\_compiled\audio\music and the packs' game\_mods\audio\music) by hard link; the launcher only
// renames or writes new files there, so the installed game is never changed. Without it the Music
// checks are skipped (FAIL, not PASS).
//
// <run dir> gets cfg\ (RINKSIDE_CONFIG_DIR, offline, one game profile), install\ (an empty
// nhllegacy.exe: the start fails after the mods are laid down, which is what is checked), src\ (the
// mods picked), picks.txt (RINKSIDE_TEST_PICKS answers the file pickers), shot-*.png, result.txt.
//
// Checks: a mod folder added through the picker shows with its tags; two mods both on and the lower
// one wins a file both change; moving it up flips the winner; the pack's own file is kept aside and
// put back; the mods' files are listed in _mods\modfiles.txt (what the game reads to keep online off);
// a roster folder is picked as the rosters (its db files laid down, its roster save in the profile's
// saves with the launcher's header); switching all off and back to the game's own rosters takes every
// mod file and the roster save out; Music lists the
// game's songs, both WAV and converted SPS go in as the My music mod, and
// Restore all takes it out.
import { spawn } from "node:child_process";
import fs from "node:fs";
import path from "node:path";

const [exe, dir, gameArg] = process.argv.slice(2);
if (!exe || !dir) throw new Error("usage: launcher_mods_test.mjs <launcher exe> <run dir> [<installed game root>]");
const cfg = path.join(dir, "cfg"), install = path.join(dir, "install"), src = path.join(dir, "src");
fs.rmSync(dir, { recursive: true, force: true });
const write = (p, data) => { fs.mkdirSync(path.dirname(p), { recursive: true }); fs.writeFileSync(p, data); };
const read = (p) => { try { return fs.readFileSync(p, "utf8"); } catch { return null; } };

// The game being lent its music.
let gameRoot = gameArg;
if (!gameRoot) {
  try {
    gameRoot = JSON.parse(fs.readFileSync(path.join(process.env.APPDATA, "NHLLegacyOnline", "launcher.json"), "utf8")).install_dir;
  } catch {}
}
const MUSIC = "game/_compiled/audio/music", PACK_MUSIC = "game/_mods/audio/music";
const haveMusic = !!gameRoot && fs.existsSync(path.join(gameRoot, MUSIC, "music_samples.sbs"));

// The install: a game program, a pack's own file, the music (hard links).
write(path.join(install, "nhllegacy.exe"), "");
write(path.join(install, "game/_compiled/fe/test/menu.bin"), "disc");
write(path.join(install, "game/_mods/fe/test/menu.bin"), "pack");
if (haveMusic) {
  for (const rel of [MUSIC, PACK_MUSIC]) {
    const from = path.join(gameRoot, rel);
    if (!fs.existsSync(from)) continue;
    fs.mkdirSync(path.join(install, rel), { recursive: true });
    for (const f of fs.readdirSync(from)) fs.linkSync(path.join(from, f), path.join(install, rel, f));
  }
}

// The mods to add.
write(path.join(src, "Test Textures/mod.json"), JSON.stringify({ name: "Test Textures", author: "rig" }));
write(path.join(src, "Test Textures/files/fe/test/menu.bin"), "A");
write(path.join(src, "Test Textures/files/rendering/test/logo.rx2"), "A logo");
write(path.join(src, "Test Override/fe/test/menu.bin"), "B");
write(path.join(src, "Test Override/readme.txt"), "not a game file");
write(path.join(src, "Rig Rosters/db/test.db"), "rig rosters");
const saveBytes = Buffer.concat([Buffer.from("RosterFile"), Buffer.alloc(64, 7)]);
write(path.join(src, "Rig Rosters/save/ROSTER 1/ROSTER 1"), saveBytes);

// The launcher's settings: offline, the game's own rosters (no server syncs into the throwaway install),
// one game profile to take the roster save.
const PROFILE = "E000000063CD98F9";
fs.mkdirSync(path.join(cfg, "saves/local", PROFILE), { recursive: true });
write(path.join(cfg, "launcher.json"), JSON.stringify({ install_dir: install, offline: true, auto_update: false, classic_rosters: true, theme: "light" }));
const picks = path.join(dir, "picks.txt");
const pickNext = (p) => fs.writeFileSync(picks, p + "\n");
fs.writeFileSync(picks, "");

const port = 9300 + Math.floor(Math.random() * 600);
const app = spawn(exe, [], {
  env: {
    ...process.env, RINKSIDE_CONFIG_DIR: cfg, NHLLAUNCHER_TAB: "Mods", RINKSIDE_TEST_PICKS: picks,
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
const state = () => js(`return await window.__TAURI__.core.invoke("snapshot");`);
const click = (sel) => js(`const e = document.querySelector(${JSON.stringify(sel)});
  if (!e) throw new Error("no " + ${JSON.stringify(sel)});
  e.scrollIntoView({ block: "center" }); await new Promise((r) => setTimeout(r, 150)); e.click();
  await new Promise((r) => setTimeout(r, 400));`);
const page = (name) => click(`#tabs button[data-page="${name}"]`);
// Waits for the launcher's view to meet `test` (a function of the snapshot).
const until = async (test, ms = 15000) => {
  const end = Date.now() + ms;
  let s;
  while (Date.now() < end) {
    s = await state();
    if (test(s)) return s;
    await sleep(300);
  }
  return null;
};
const modRow = (id, sel) => `#modsList [data-mod="${id}"] ${sel}`;
const mods = (s) => s.mods.map((m) => `${m.id}${m.on ? "+" : "-"}`).join(" ");
const inMods = (rel) => read(path.join(install, "game/_mods", rel));
const manifest = () => read(path.join(install, "game/_mods/modfiles.txt"));
const play = async () => {
  await page("Play");
  await until((s) => !s.launch_busy && !s.mods_busy && !s.game_running);
  await click(`#playCta [data-act="play_offline"]`);
  await sleep(500);
  return until((s) => !s.launch_busy && !s.game_running, 30000);
};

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
  await send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 900, deviceScaleFactor: 1, mobile: false });
  for (let i = 0; i < 40 && !(await js(`return !!window.__TAURI__ && !document.querySelector("#modsBox")?.hidden;`).catch(() => false)); i++) await sleep(250);
  step("Mods page shows for an install", await js(`return !document.querySelector("#modsBox").hidden;`));

  // --- Mods: add two, both on, order decides.
  pickNext(path.join(src, "Test Textures"));
  await click("#modsAdd");
  let s = await until((s) => s.mods.some((m) => m.id === "test-textures") && !s.mods_busy);
  const tex = s?.mods.find((m) => m.id === "test-textures");
  step("added Test Textures through the picker", !!tex, s ? mods(s) : "timed out");
  step("its tags are Menus and Textures", !!tex && tex.tags.includes("Menus") && tex.tags.includes("Textures"), tex?.tags.join(","));
  pickNext(path.join(src, "Test Override"));
  await click("#modsAdd");
  s = await until((s) => s.mods.some((m) => m.id === "test-override") && !s.mods_busy);
  step("added Test Override", !!s?.mods.find((m) => m.id === "test-override"), s ? mods(s) : "timed out");
  for (const id of ["test-textures", "test-override"]) {
    if (!(await state()).mods.find((m) => m.id === id)?.on) await click(modRow(id, "[data-mod-switch]"));
  }
  s = await until((s) => s.mods.filter((m) => m.on).length === 2);
  step("both switched on", !!s, s ? mods(s) : "");
  const order = s ? s.mods.map((m) => m.id) : [];
  await shot("1-mods");

  // --- Rosters: a roster folder from the Install page.
  await page("Install");
  pickNext(path.join(src, "Rig Rosters"));
  await click("#rosLoad");
  s = await until((s) => s.roster_mod === "rig-rosters" && !s.mods_busy);
  step("roster folder picked as the rosters", !!s, s ? `roster_mod=${(await state()).roster_mod}` : "timed out");
  const profileSaves = path.join(cfg, "saves/local", PROFILE, "454109EC/00000001");
  const installed = fs.existsSync(profileSaves) ? fs.readdirSync(profileSaves) : [];
  const saveOk = installed.some((f) => {
    const b = fs.readFileSync(path.join(profileSaves, f, f));
    return b.equals(saveBytes);
  });
  step("its roster save is in the profile's saves", saveOk, installed.join(","));
  const headers = path.join(cfg, "saves/local", PROFILE, "454109EC/Headers/00000001");
  const header = installed[0] && read(path.join(headers, `${installed[0]}.header`));
  step("with the launcher's 328-byte header", !!header && fs.statSync(path.join(headers, `${installed[0]}.header`)).size === 0x148);
  await js(`document.querySelector("#rostersBox")?.scrollIntoView({ block: "center" });`);
  await sleep(300);
  await shot("2-rosters");

  // --- Play: mods laid down, the lower one wins.
  await play();
  const last = order[order.length - 1];
  const want = last === "test-override" ? "B" : "A";
  step(`the lower mod (${last}) wins fe/test/menu.bin`, inMods("fe/test/menu.bin") === want, `got ${inMods("fe/test/menu.bin")}`);
  step("Test Textures' other file laid down", inMods("rendering/test/logo.rx2") === "A logo");
  step("the picked rosters laid down", inMods("db/test.db") === "rig rosters");
  step("no top-level file of a mod laid down", inMods("readme.txt") === null);
  step("the pack's file kept aside", read(path.join(install, "game/_mods/.covered/fe/test/menu.bin")) === "pack");
  const m = manifest() || "";
  step("modfiles.txt lists the mods' files (the game keeps online off)",
    ["fe/test/menu.bin", "rendering/test/logo.rx2", "db/test.db"].every((f) => m.split(/\r?\n/).includes(f)), m.replace(/\r?\n/g, " "));

  // --- Move the lower one up: the other wins.
  await page("Mods");
  await click(modRow(last, `[data-mod-move="-1"]`));
  s = await until((s) => s.mods.map((m) => m.id).indexOf(last) < s.mods.map((m) => m.id).indexOf(order[0]));
  step("moved up", !!s, s ? s.mods.map((m) => m.id).join(" ") : "");
  await play();
  step("now the other wins", inMods("fe/test/menu.bin") === (want === "B" ? "A" : "B"), `got ${inMods("fe/test/menu.bin")}`);

  // --- Music.
  if (!haveMusic) {
    step("music lent from the installed game", false, `no ${MUSIC} under ${gameRoot}`);
  } else {
    await page("Music");
    s = await until((s) => s.music_slots.length > 0 || s.music_error, 60000);
    step("Music lists the game's songs", !!s && s.music_slots.length > 0, s ? `${s.music_slots.length} slots ${s.music_error}` : "timed out");
    await shot("3-music");
    // A two-second silent mono WAV. Run against a launcher without tools/sx
    // to cover the built-in encoder, including trim, grouped slots and playback.
    const wav = Buffer.alloc(44 + 48000 * 2 * 2);
    wav.write("RIFF");
    wav.writeUInt32LE(wav.length - 8, 4);
    wav.write("WAVEfmt ", 8);
    wav.writeUInt32LE(16, 16);
    wav.writeUInt16LE(1, 20);
    wav.writeUInt16LE(1, 22);
    wav.writeUInt32LE(48000, 24);
    wav.writeUInt32LE(96000, 28);
    wav.writeUInt16LE(2, 32);
    wav.writeUInt16LE(16, 34);
    wav.write("data", 36);
    wav.writeUInt32LE(wav.length - 44, 40);
    const wavPath = path.join(dir, "local test.WAV");
    write(wavPath, wav);
    pickNext(wavPath);
    await click("#musicList [data-music-pick]");
    s = await until((s) => !s.music_busy && s.music_edit?.seconds === 2);
    step("WAV ready to edit", !!s && await js('return !document.querySelector("#musicListen").disabled;'));
    if (s) {
      const slots = s.music_edit.slots;
      await js('document.querySelector("#musicStart").value = "0.25"; document.querySelector("#musicEnd").value = "1.5";');
      await click("#musicPutIn");
      s = await until((s) => !s.music_busy && slots.every((i) => s.music_slots[i]?.changed), 120000);
      step("WAV in every selected slot", !!s, slots.join(","));
      if (s) {
        await click("#musicList [data-music-play]");
        s = await until((s) => !s.music_busy && s.music_preview, 30000);
        const trimmed = s && await js(`
          const audio = document.querySelector("#musicAudio");
          for (let i = 0; i < 50; i++) {
            if (Math.abs(audio.duration - 1.25) < 0.1) return true;
            await new Promise((resolve) => setTimeout(resolve, 100));
          }
          return false;
        `);
        step("saved WAV plays with the selected trim", !!trimmed);
      }
      await click("#musicRestoreAll");
      await click("#musicRestoreAll");
      step("WAV restored", !!await until((s) => !s.music_busy && !s.music_slots.some((x) => x.changed), 60000));
    }

    // A converted song: the second song of the music itself, cut by the .sbr table.
    const mdir = fs.existsSync(path.join(install, PACK_MUSIC, "music_samples.sbr")) ? PACK_MUSIC : MUSIC;
    const sbr = fs.readFileSync(path.join(install, mdir, "music_samples.sbr"));
    const count = sbr.readUInt32BE(0x1c);
    const offs = [...Array(count)].map((_, i) => sbr.readUInt32BE(sbr.length - 4 * count + 4 * i));
    const fd = fs.openSync(path.join(install, mdir, "music_samples.sbs"), "r");
    const song = Buffer.alloc(offs[2] - offs[1]);
    fs.readSync(fd, song, 0, song.length, offs[1]);
    fs.closeSync(fd);
    const sps = path.join(dir, "rig-song.sps");
    fs.writeFileSync(sps, song);
    pickNext(sps);
    const row = await js(`return document.querySelector("#musicList [data-music-pick]") ? document.querySelector("#musicList [data-music-pick]").closest("[data-slots]").dataset.index : null;`);
    await click("#musicList [data-music-pick]");
    // Ready when its preview is decoded.
    s = await until((s) => s.music_edit && s.music_edit.src && !s.music_busy, 120000);
    step("the .sps is read (vgmstream) and ready to put in", !!s, s ? "" : `timed out: ${(await state()).music_error || (await state()).music_status}`);
    if (s) {
      await js(`document.querySelector("#musicTitle").value = "Rig Song"; document.querySelector("#musicArtist").value = "Rig";`);
      await click("#musicPutIn");
      s = await until((s) => !s.music_busy && s.music_slots.some((x) => x.changed), 120000);
      const changed = s?.music_slots.find((x) => x.changed);
      step("put in: the slot shows as changed", !!changed, changed ? `slot ${changed.index} (row ${row}) "${changed.song}"` : (await state()).music_error);
      const mine = path.join(install, "mods/my-music/files/audio/music/music_samples.sbs");
      step("as the My music mod", fs.existsSync(mine) && (await state()).mods.some((m) => m.id === "my-music"));
      await shot("4-music-changed");
      await click("#musicRestoreAll");
      await click("#musicRestoreAll");
      s = await until((s) => !s.music_busy && !s.music_slots.some((x) => x.changed), 60000);
      step("Restore all takes My music out", !!s && !fs.existsSync(mine));
    }
  }

  // --- All off: every mod file out, the pack's file back.
  await page("Mods");
  for (const md of (await state()).mods.filter((m) => m.on)) await click(modRow(md.id, "[data-mod-switch]"));
  await page("Install");
  await click("#rosOld");
  await sleep(500);
  await play();
  step("all off: the pack's file is back", inMods("fe/test/menu.bin") === "pack", `got ${inMods("fe/test/menu.bin")}`);
  step("all off: no mod files left", inMods("rendering/test/logo.rx2") === null && inMods("db/test.db") === null && manifest() === null);
  const left = fs.existsSync(profileSaves) ? fs.readdirSync(profileSaves) : [];
  step("game rosters again: the roster save is out of the profile", left.length === 0, left.join(","));
  await shot("5-mods-off");
} catch (e) {
  step("test ran to the end", false, e.message);
} finally {
  try { ws && ws.close(); } catch {}
  app.kill();
}
fs.writeFileSync(path.join(dir, "result.txt"), results.join("\n") + "\n");
const failed = results.some((l) => l.startsWith("FAIL"));
console.log(failed ? `[launcher-mods] FAILED (${dir}\\result.txt)` : `[launcher-mods] PASSED (${dir}\\result.txt)`);
process.exit(failed ? 1 : 0);
