# Launcher, installer, setup and release pipeline

This document covers everything that puts RinkSide on a player's PC and keeps it
current: the Rust workspace `launcher` (launcher, setup, installer, shared
core), the release packaging scripts (`tools/release/`, `tools/release/release.ps1`, `tools/release/stage.ps1`)
and the publish scripts (`tools/deploy/publish_update.ps1`, `publish_rosters.ps1`).
The launcher is the player-facing program: it installs the game from the player's own
disc image, syncs rosters and pictures, signs in to the community server, starts the
game with the right environment, and updates itself. The game and servers are
documented elsewhere (see "Related docs").

The C++ launcher, setup and packager were removed on 2026-12-06 (see "Removed: the C++
launcher, setup and packager").

## Apple Silicon

The [Mac build](macos.md) packages this workspace’s Tauri app, Rust installer
and native game together. See [installation and testing](../launcher/macos/README.md).
The Mac builder reads the same disc and expands EB archives in Rust. The app
checks the community release and synchronizes content. It skips the loose
Windows and Linux binary updaters to preserve the local signature.
When built with Sparkle, the Mac launcher checks a signed appcast for a
complete replacement bundle. See [offline checks](macos.md#fork-checks).
Ordinary local builds have no appcast or Sparkle dependency.
See the [Mac handoff](macos-release.md) for protected inputs and the two
opt-in switches. The main Release workflow publishes Windows even when
both Mac switches are off.

On macOS, **Report a problem** picks the most recently modified `nhllegacy_<number>.log`
from `~/Library/Application Support/RinkSide Mac/logs` and the signed-in player's
`RinkSide Mac/Online/<lowercase sign-up ID>/logs`. The Swift helper sets the game
root for each session. The launcher can locate these files after a restart and
skips other players' online profiles. If neither folder has a game log, the
report still includes the launcher history.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Launcher settings file (`launcher.json`) load/save | `launcher/core/src/config.rs`: `Config::load`, `Config::save` |
| Where settings/saves live (config dir, prefix dir) | `launcher/core/src/paths.rs`: `config_dir`, `data_dir`, `prefix_dir` |
| Per-account save folder passed to the game | `Config::save_dir` (`config.rs`), used by `launch::start_game` |
| Environment variables the game is started with | `launcher/core/src/launch.rs`: `game_env`; online extras in `launcher/app/src/app.rs`: `App::start_game` |
| Starting the game (Windows direct, Linux via Proton/Wine) | `launch::start_game`, `runner::Runner::command` |
| Proton / Wine discovery and choice (Linux) | `launcher/core/src/runner.rs`: `detect_all`, `resolve`, `proton_rank` |
| AppImage environment cleanup for child programs | `launch::outside_appimage`, `appimage_cleanup` |
| Self-update (manifest, download, swap) | `launcher/core/src/updater.rs`: `run_update`, `channel`, `clean_old_files` |
| Which release a launcher folder holds | `updater::release_version`, `updater::packaged_release` |
| Roster pack and picture pack apply/sync | `launcher/core/src/packs.rs`: `read_pack`, `apply_roster_pack`, `sync_roster_pack`, `sync_art_packs`, `remove_roster_pack`, `remove_art_packs` |
| Roster pack binary format | `packs::read_pack` (magic `NHLRPAK1`), produced by `tools/content/roster_pack.py` / `tools/content/art_pack.py` |
| HTTP client used for the server | `launcher/core/src/http.rs`: `request`, `get_to`, `retrying`, `download_resuming` |
| The game's own settings file (`nhl_enhancements.ini`) | `launcher/core/src/game_settings.rs`: `GameSettings` |
| Enhanced graphics switch (files changed in `_compiled`, backups) | `launcher/core/src/graphics_mod.rs`: `set`, `keep`; what changes in each file: `graphics_mod/recipes.rs` |
| Microphone list for voice chat setting | `launcher/core/src/audio_devices.rs`: `microphones` |
| Move the install to another folder | `launcher/core/src/mover.rs`: `target_for`, `move_install` |
| Launcher behaviour (what every button does) | `launcher/app/src/app.rs`: `App::call` (actions) and `App::tick` |
| View state sent to the window | `launcher/app/src/view.rs`: `View` |
| Launcher entry point, first-run `server.txt`, legacy rename | `launcher/app/src/main.rs`: `main` |
| Running the installer and parsing its output | `launcher/app/src/installer.rs`: `start`, `InstallState::take_line` |
| Background job helper | `launcher/app/src/jobs.rs`: `Job<T>` |
| Profile page data mapping, ranks | `launcher/app/src/profile.rs`: `profile`, `recent_games`, `rank_index` |
| Profile page's banners (random ones, redeeming, putting one on) | `launcher/app/src/app.rs`: `poll_banners`; `ui/app.js`: `renderBanners`, `spinBanners`; pictures and names `ui/assets/banners/`, `ui/banners.js` (generated: `tools/content/card_previews/card_previews.py launcher`) |
| Launcher window (HTML/CSS/JS) | `launcher/app/ui/index.html`, `app.js`, `styles.css`, `theme-boot.js` |
| Installer (disc image -> install) | `launcher/builder/src/install.rs`: `run`; `main.rs` (CLI) |
| XDVDFS (.iso) reader | `launcher/builder/src/xdvdfs.rs`: `DiscImage` |
| Setup (the one file players download) | `launcher/setup/src/main.rs`, `launcher/setup/src/install.rs`: `install`, `download_path` |
| Payload manifest (`payload/manifest.toml`) parser | `launcher/builder/src/manifest.rs`; writer is `tools/release/package_online.ps1` |
| Windows release zip | `tools/release/package_online.ps1` |
| Linux release tar.gz | `tools/release/package_linux.ps1`, `tools/release/linux_tar.py` |
| Publishing an update to the server | `tools/deploy/publish_update.ps1` |
| Publishing rosters and pictures | `tools/deploy/publish_rosters.ps1`, `tools/deploy/art_install.sh` |
| 32-team offline leagues in the roster pack | after `tools/content/roster_default.py` and `tools/content/gmc32_db.py`: `python tools/content/bagm32_roster.py --game <game> --puckpeak <repo>` (writes `_mods/db` and the marker `db/teams32.txt`; documentation/game/bagm-32-teams.md). Ship it with the game release that has the matching code. |
| Whole release (build + package + publish) | `tools/release/release.ps1`, `.github/workflows/release.yml` |
| Staging release | `tools/release/stage.ps1` |
| Building the Rust programs | `launcher/build.ps1`, `build-linux.sh`, `wsl-setup.sh` |
| Design-review / demo env vars for launcher and setup | `NHLLAUNCHER_DEMO`, `NHLLAUNCHER_TAB`, `NHLLAUNCHER_PREVIEW_MAC`, `RINKSIDE_SETUP_SCREEN` (see below) |

## How an install works on a player's PC (overview)

The activity list also shows offline mode menus and matches (for example `Menus: Be a GM` and `Playing Play Now`).
The game reports its detected mode and scoreboard state to `/api/activity` using the account passed by `game_env`,
including when started with Play offline. The existing player/status APIs supply the text to the launcher.
Both the updated game and match server are required; Discord is optional. Reports expire 45 s after the game stops
reporting, and online queue/lobby/match statuses take priority. Unknown offline modes with a scoreboard show
`Playing Offline Match`. See [game activity](game/frontend-and-assets.md#71-discord-rich-presence-srcdiscord_presencehcpp-nhldiscord_presence).


1. The player downloads one file, `RinkSide-Setup.exe` (Windows) or
   `rinkside-setup-linux`. Setup downloads the release archive
   (`/updates/download/RinkSide.zip` or `RinkSide-linux.tar.gz`) from the server,
   unpacks it into the chosen folder (default `%LOCALAPPDATA%\Programs\RinkSide` on
   Windows, `~/.local/share/RinkSide/app` on Linux), adds shortcuts and starts the
   launcher (`launcher/setup/src/install.rs`).
2. The release folder contains the launcher (`RinkSide.exe` / `rinkside`), the
   installer (`nhl-legacy-builder[.exe]`), `server.txt` (optional), `README.txt`,
   `THIRD-PARTY-NOTICES.txt` and a `payload/` folder (the prebuilt game port and
   runtime files, plus `manifest.toml`). No game assets ship.
3. On first launch the launcher shows the Install page. The player picks their own
   NHL Legacy `.iso` and an install folder; the launcher runs `nhl-legacy-builder
   install --iso <iso> --out <dir>` and follows its output. The installer verifies
   `default.xex` against the SHA-256 pinned in `payload/manifest.toml`, copies the game
   files off the disc into `<install>/game`, copies the payload files (`nhllegacy.exe`,
   DLLs, ffmpeg, ...) into `<install>`, and unpacks the `.big` archives into
   `<install>/game/_compiled` with the bundled QuickBMS-based extractor.
4. After the install the launcher fetches the server's roster pack and picture packs
   into `<install>/game/_mods` (the game reads `_mods` in place of `_compiled`, per
   `shared/filesystem/loose_tree_device.cpp` as cited in `packs.rs`).
5. Play online/offline: the launcher syncs packs, asks the server for a game ticket
   (online only), and starts `<install>/nhllegacy.exe` with environment variables and
   `--user_data_root <config dir>/saves/<account>`.
6. At every start (`auto_update` on, packaged release only) the launcher compares its
   own folder with the server manifest and swaps in changed files; payload game files
   are copied into the install folder.

## Files and folders on the player's PC

| Path | What |
|---|---|
| `%APPDATA%\NHLLegacyOnline\launcher.json` (Linux: `$XDG_CONFIG_HOME/NHLLegacyOnline`, usually `~/.config/NHLLegacyOnline`; dir mode 0700, file mode 0600) | Settings and session token. Same folder the old C++ launcher used, so players who switched kept their sign-in. `RINKSIDE_CONFIG_DIR` replaces the folder (test builds). |
| `<config dir>/saves/<id_name or "local">/` | Per-account game save root (`--user_data_root`). |
| `<config dir>/logs/launcher.log` (`.log.1` past 512 KB) | The launcher's own log (`rinkside_core::launcher_log`): start, game start and exit code (named for loader failures such as `0xC0000142`, with the runtime DLL list), every notice shown, panics, the window failing to open. "Report a problem" sends its end. |
| `<config dir>/hashes.json` | SHA-256 cache for update checks (size + mtime keyed). |
| `<config dir>/setup.json` | Written by Setup: `{"install_dir": ...}`, so running Setup again offers to open the install. |
| `<launcher folder>/` | Launcher, `nhl-legacy-builder`, `payload/`, `server.txt`, `README.txt`, `THIRD-PARTY-NOTICES.txt`. Self-update replaces these. |
| `<launcher folder>/payload/manifest.toml` | Marks a packaged release and gives its version. |
| `<install>/nhllegacy.exe`, `rexruntime.dll`, `amd_fidelityfx_vk.dll`, `tunables_schema.tsv`, `msvcp140.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll` | Game port, kept in step with the payload by the updater. The four VC++ runtime DLLs are there only on a PC whose System32 runtime is missing or older than 14.44 (`updater::system_vc_runtime`). |
| `<install>/game/_compiled/` | Unpacked game archives (loose tree). |
| `<install>/game/_mods/` | Overlay the game serves first: `rosterpack.json`, `artpacks.json`, and the pack files. While mods are laid down also `modfiles.txt` (the mods' files) and `.covered/` (pack files a mod covered). |
| `<install>/mods/<id>/` | The launcher's mod library (Mods page): `mod.json` (name, version, author, description), `files/...` (or the mod's own subfolders) mirroring `_compiled`, roster saves. `my-music/` is the Music page's songs. Not the game's own `<install>/game/mods/` (documentation/game/mods.md). |
| `<install>/graphics-backup/` | While Enhanced graphics is on: `files/...` the originals of the files it changed in `_compiled`, `files.txt` the SHA-256 of what it wrote, `version.txt`, `on.txt`. |
| `<install>/rinkside-music/` | The launcher's copy (hard links) of RinkSide's pack music, so a song can go back to it. |
| `<config dir>/music-preview/`, `<config dir>/tools/vgmstream/` | Music page: decoded previews (served to the window through Tauri's asset protocol), and vgmstream-cli downloaded from its GitHub release the first time a song is played. |
| `<launcher folder>/tools/sx/sx.exe` | Optional: EA's Sound eXchange for converting .wav songs (not shipped; the player can pick one, `sx_path`). |
| `<install>/nhl_enhancements.ini` | The game's settings (graphics, voice); the launcher Settings page edits it. |
| `<install>/logs/*.log`, `logs/crash_*.txt` | Game logs and crash reports the launcher uploads. |
| `<install>/.nhl-legacy-install.incomplete` | Marker the installer creates at the start of a copy and removes on success. |
| `~/.local/share/RinkSide/prefix` (Linux only) | Proton/Wine prefix (`paths::prefix_dir`). |

## Cargo workspace: `launcher`

`Cargo.toml` workspace members: `launcher/core` (`rinkside-core`), `launcher/builder`
(`nhl-legacy-builder`), `launcher/app` (`rinkside`), `launcher/setup`
(`rinkside-setup`), `crates/node` (`rinkside-node`). Version `0.9.0` (workspace),
Rust 1.92+, release profile `opt-level 3`, thin LTO, `codegen-units 1`, `strip`. Tauri 2.12, ureq 2
(gzip, json), sha2, dirs, open. `README.md` in the folder is the short human version.

`rinkside-node` is the game host agent that supervises match servers for Blaze. It has
no window and is documented in [servers/zamboni.md](servers/zamboni.md) (design notes
in `documentation/servers/orchestrator-design.md`); it is not part of the player release.

### Building: `build.ps1`, `build-linux.sh`, `wsl-setup.sh`

- `build.ps1 [-Linux [-Distro rinkside-jammy]]`: `cargo build --release --workspace`,
  then `cargo test --release --workspace -q`; Windows outputs in
  `launcher/target/release` (`rinkside.exe`, `rinkside-setup.exe`,
  `nhl-legacy-builder.exe`). With `-Linux` it rsyncs the folder into the WSL distro
  (default `rinkside-jammy`, Ubuntu 22.04) and runs `build-linux.sh`, copying results
  to `target/linux`.
- `build.ps1` also remaps the rustup home to `rustup`: with the rust-src component installed, the standard
  library's paths would otherwise be the build account's.
- Both scripts set `CARGO_ENCODED_RUSTFLAGS=--remap-path-prefix=<Cargo home>=cargo`, so the
  programs carry `cargo/registry/...` in dependencies' panic locations instead of the build
  account's home folder. It replaces any `RUSTFLAGS` set in the environment.
- `build-linux.sh`: builds `nhl-legacy-builder`, runs the tests, then
  `cargo tauri build --bundles appimage` in `launcher/app` and `launcher/setup`.
  Outputs in `target/linux`: `rinkside` (launcher AppImage), `rinkside-setup`
  (setup AppImage), `nhl-legacy-builder`. AppImages carry WebKitGTK, GTK, libsoup;
  they need glibc 2.35+ from the system. Sets `APPIMAGE_EXTRACT_AND_RUN=1` and strips
  `/mnt/` entries from `PATH`.
- `wsl-setup.sh`: one-time root script installing build dependencies, Rust and
  `tauri-cli` in the WSL distro.
- CI: `.github/workflows/ci-linux.yml` (runs on changes under `launcher/**`)
  and the `linux` job in `.github/workflows/release.yml` run `build-linux.sh` on
  Ubuntu 22.04.
- The launcher and setup draw with the system WebView2 on Windows. A plain `cargo
  build` on Linux needs `webkit2gtk-4.1` and `libsoup-3.0` dev packages.
- `.gitignore` ignores `target/`; each Tauri crate ignores its generated `gen/`.

### Crate `rinkside-core` (`launcher/core`)

Shared logic for launcher, setup and installer. `lib.rs` exports:
`GAME_RUNS_HERE` (false on macOS: the launcher runs there for sign-in/profile/friends
but installs, game start and updates are off), `sha256_hex`, `hex`, `sha256_file`.

#### `config.rs`
- `DEFAULT_SERVER` (`https://play.zamboni.gg`): the community server URL the launcher and game
  connect to (the game also reaches the Blaze server and the tunnel at its host).
  `OLD_DEFAULT_SERVER` (`https://nhllegacy.duckdns.org`) is the same machine's old name:
  `Config::load` rewrites a saved `server` / `main_server` that names it to `DEFAULT_SERVER`.
  It moved because many ISPs' and routers' DNS block or time out on dynamic-DNS (DuckDNS)
  names, so those players could only connect after setting their PC's DNS to 1.1.1.1 or
  8.8.8.8. The server's Caddy answers on both names (`setup.sh play.zamboni.gg
  nhllegacy.duckdns.org`) for launchers that haven't updated. `WEBSITE`: the
  public site that forwards to it. `shown_server`, `shown_host` display the website
  address for the default server; the launcher still connects to `DEFAULT_SERVER`
  itself because large downloads time out through the forwarder and Blaze/tunnel
  ports are not forwarded.
- `struct Config` fields (JSON keys in `launcher.json` match the field names):
  - `server`: server URL. `main_server`, `main_token`: while on staging, the main
    server and its session to return to ("" otherwise).
  - `token`: session ("" = signed out). `username`; `id_name`: the sign-up name the
    game's XUID, saves and clubs are built from; it stays when the username changes
    ("" = username).
  - `install_dir`: folder holding `nhllegacy.exe`. `last_iso`.
  - `offline`: "Play offline (no account)".
    `classic_rosters` (default false): the game's own 2014-15 rosters, offline only.
    `roster_mod`: with `classic_rosters`, the library mod whose rosters are used ("" = the game's own).
    `mods`: `[{"id", "on"}]`, the library in load order (the last wins a file); new mods go at the end.
    `sx_path`: sx.exe for the Music page ("" until picked).
    `auto_update` (default true): install the server's release on start.
  - `runner` ("auto" or a path to a Proton `proton` script / `wine`), `proton_dir`
    (extra folder of Protons), `theme` ("light"|"dark"|"system").
  - Unknown keys are kept in `extra` and written back unchanged.
- Legacy keys handled on load: `latest_art` (the old photos/logos/jerseys off
  switch; the art is now on for everyone, with no setting), `jerseys_2627`, `latest_packs`, `auto_rosters` are dropped. A leading UTF-8 BOM is
  stripped. Invalid `theme` becomes "light"; empty `runner` becomes "auto".
- `save` writes pretty JSON via `write_private` (0600 on Unix) to `launcher.json.tmp`, then
  renames it over `launcher.json`, so an interrupted save keeps the old settings.
- `switch_to_staging(url, token)` / `switch_to_main()`: swap `server`/`token` with
  `main_server`/`main_token` (returns false when already on staging / not on staging).
  Unit-tested.
- Helpers: `wants_art` (`!classic_rosters`: the server's photos, logos and 2026-27 jerseys are always installed with the 2026-27 rosters), `art_options`
  (`["jerseys2627"]` or empty), `id_name`, `save_dir`, `game_path`, `installed`,
  `server_host`, `host_of`.

#### `mods.rs`, `roster_saves.rs`, `music.rs` (Mods and Music pages)
Ported from the community launcher fork (sean6on5/rinkside-launcher-test, branch `mods-menu`).
- `mods`: the library `<install>/mods` (`list_mods`, `import_mod`, `rename_mod`, `delete_mod`).
  `apply_mods(Plan {enabled, roster_mod})` lays the switched-on mods' files into `game/_mods`
  (hard link, else copy), the picked mod's `db/` files only as rosters, lists every file in
  `_mods/modfiles.txt` first and moves a pack file in the way to `_mods/.covered/`.
  `remove_mods` takes them out and puts the covered files back. Mods come out before any pack
  sync and go in just before the game starts (`start_game`). The game reads `modfiles.txt`:
  listed files win over RinkSide's branding and Utah. Only the music bank and song names are allowed online
  (documentation/game/mods.md).
- `roster_saves`: roster saves (files starting `RosterFile`, e.g. from Xenia's content folder)
  of the picked roster mod go into every profile under `save_dir` with a 328-byte header naming
  them `ROSTER1<name>`; the launcher records what it put in (`launcher-roster-saves.txt`) and
  takes out the ones no longer picked.
- `music`: the songs in `audio/music/music_samples.sbs` (offset table at the end of the `.sbr`;
  slots named by `music_catalog.json`). A replaced song is written to the `my-music` mod as a
  full copy of the bank (built on the last switched-on mod with music, else RinkSide's, else
  the game's), with menu song names in `music_musicboxdata.bin`; `my-music` always goes last.
  The Music tab accepts WAV and SPS on every platform. WAV input supports 8/16/24/32-bit integer
  PCM and 32-bit float. After trim and gain, the built-in encoder writes stereo PCM16BE in streamed
  SPS v1 blocks. The launcher can preview these streams itself. On Windows, a working `sx.exe`
  still produces smaller compressed streams. Unedited SPS files retain their original bytes.
  Other codecs need vgmstream for preview and editing. Volume matching uses an available decoder
  and never requires a download to import a WAV.

  Uncompressed stereo at 44.1 kHz costs about 10.6 MB per minute per slot. A menu song can occupy
  several slots. The bank has a 4 GB limit and the launcher also keeps the individual replacement
  streams locally for rebuilding. No tracks are transferred to other players. **Restore all** removes
  My music and the replacement streams, leaving the original source files alone.

#### `graphics_mod.rs` (Settings > Graphics > Enhanced graphics)
Off by default. Makes a new look from the player's own files; nothing of the game is in the repo.
- `recipes.rs` says what changes in each of 151 files of `_compiled`. Each recipe knows its original by SHA-256
  (`originals.txt`), so another version of a file is left alone, and no result is larger than its original
  (a match load has little memory to spare):
  - `attribdb/renddb.{bin,vlt}`, `shaders/env_glass.fxo`: numbers (`light_values.txt`): light, exposure, ice, snow, skin and gear.
  - `shaders/env_ice*.fxo`, `shaders/crowd_{rigid,skin}.fxo`: new instructions put between copied pieces of the player's own
    shader (`shaders.txt`): even ice wear, calmer seats, shading on the fans. No extra draws, no memory writes.
  - `scrape/default.scrape`: contact shadows on players during play too (one more drawing step).
  - `rendering/icesurface/`: cleaner lines, new skate marks (drawn from a fixed seed). `rendering/crowd/`: darker, clearer
    pictures. `rendering/jersey/texlib_1_999.rx2`: a softer line on the back (`back_line.rs`).
- `set(on)`: each original goes to `<install>/graphics-backup/` before its file is replaced (write beside, then rename);
  Off puts them all back and removes the folder. A file an update replaced since is a new original. `renddb.bin` with the
  ice shaders, and `crowd_skin.fxo` with the crowd pictures, change all or none.
- `keep` runs before each game and changes files an update put back. `outdated` / `update`: at start, a launcher with
  another `recipes::VERSION` makes the files again from the originals. Raise it with any change to a recipe.
- The changed files are in `_compiled`, so online play stays on (documentation/game/mods.md, "Online"), with the same look as offline.
- E2E: `node tools/e2e/graphics_mod_test.mjs <launcher exe> <run dir> <installed game root>`.

#### `paths.rs`
`config_dir` (creates it; `RINKSIDE_CONFIG_DIR` override), `data_dir`, `prefix_dir`,
`self_path` (the AppImage file when `APPIMAGE` is set, else the current exe),
`exe_dir`, `GAME_EXE = "nhllegacy.exe"`, `builder_name`, `launcher_name`,
`guest_path` (a Linux path as Wine sees it: `Z:` plus backslashes; unchanged on
Windows).

#### `launch.rs`
- `game_env(cfg)`: always sets `NHL_PROFILE_NAME` (username or "Player"),
  `NHL_MATCH_SERVER` (server URL), `DISABLE_CH_LAYER=1` (turns off a trainer's Vulkan
  layer; the code comment records GPU-reset crashes caused by it). Sets
  `NHL_PROFILE_ID` (`id_name`) when a username exists and `NHL_ACCOUNT_TOKEN` when a
  token exists. These are read by the game (`online/client/profile/name_tags.h`, `online/client/profile/account.h` as
  cited in the code).
- `start_game(cfg, env)`: errors on macOS or when no runner is found; builds the
  command from `runner::resolve(...).command(exe)`, adds `--user_data_root
  <guest_path(save_dir)>`, the env, `current_dir = install_dir`, null stdin, spawns.
- `outside_appimage(cmd)`: when running from an AppImage, removes AppImage-specific
  variables (`APPIMAGE_VARS`, `APPIMAGE_SET_VARS`) and strips AppImage folders from
  search-path variables (`APPIMAGE_PATH_VARS`) for the child. Without this Proton's
  Python looked inside the AppImage ("No module named 'encodings'").
- `hide_console` (Windows `CREATE_NO_WINDOW`), `start_detached`, `running`.

#### `runner.rs`
`enum Runner { Native, Proton{name, proton, steam_root}, Wine{wine} }`.
`label`, `setting` (value stored in `Config.runner`), `command(exe)` (Proton:
`proton run <exe>` with `STEAM_COMPAT_DATA_PATH=<prefix>` and
`STEAM_COMPAT_CLIENT_INSTALL_PATH`; Wine: `WINEPREFIX=<prefix>/pfx`,
`WINEDLLOVERRIDES=mscoree,mshtml=`). `detect_all(proton_dir)`: Windows returns
`[Native]`; Linux returns Protons (Steam roots `.steam/root`, `.steam/steam`,
`.local/share/Steam`, Debian and Flatpak installs; every library in
`libraryfolders.vdf`; `compatibilitytools.d`; `/usr/share/steam/compatibilitytools.d`;
`STEAM_EXTRA_COMPAT_TOOLS_PATHS`; the `proton_dir` setting) sorted newest first by
`proton_rank` (numbered releases, then Experimental, then other names), then `wine` on
`PATH`. `resolve(setting, proton_dir)`: "auto"/empty picks the best; a path picks that
Proton (folder or script) or wine program.

#### `updater.rs` (self-update)
See "Updates" below. Exports `channel`, `UpdateResult{version, changed, restart}`,
`LEGACY_LAUNCHER = "NHL Legacy Online.exe"`, `run_update`, `clean_old_files`,
`release_version`, `packaged_release`.

#### `packs.rs` (roster and picture packs)
See "Roster and picture packs" below.

#### `http.rs`
Blocking ureq client, one shared agent (connect timeout 5 s, read/write 60 s, user
agent `RinkSide/1`). `HttpResult{status, body, raw, error, token}` (status 0 = unreachable).
`request(method, base, path, Body, token)` adds `Authorization: Bearer <token>` (and, for the sign-in and game-ticket
paths in `hwid::wants_hwid`, the machine's hardware ID as `X-RinkSide-Hwid`, `launcher/core/src/hwid.rs`, see
[online/moderation.md](online/moderation.md)) and records
the token in the result (the launcher signs out on a 401 only if it is still the current one).
`get`, `get_to` (streams to a writer; error bodies not written), `retrying` (up to 3
tries, waits 1 s then 3 s, retries status 0 and 5xx only), `download_resuming(base, path,
token, out: &mut dyn Sink, progress, cancel)` (the updater's files, Setup's archive and the packs): when
a connection drops, stalls past the 60 s read timeout or ends short, the next try asks for
`Range: bytes=<received>-` and appends; `Sink::restart` empties the output when the server
answers a range with a whole file (200), the wrong range or 416. The first try takes the
server's gzip copy (Caddy `precompressed gzip`: the game program is 43 MB instead of 140 MB);
retries ask for the plain file (`Accept-Encoding: identity`) from the decoded offset, since
a range of the gzip copy can't be decoded alone. Gives up after 4 tries in a row with no new
bytes (40 tries at most). Before this, a 140 MB file restarted from zero on each of 3 tries,
and the updater's bar only moved between files: it sat at 60% (`payload/nhllegacy.exe` is
the 10th of 15 manifest files) for the whole download, which players reported as "stuck at
60%". `run_update` now moves the bar by bytes (the manifest's `size`), never backwards.
E2E: `tools/e2e/update_resume_test.ps1` (flaky server `tools/e2e/flaky_update_server.py`,
driver `launcher/core/examples/update_resume.rs`; report under `out/e2e/update-resume-*`). `url_path`
(percent-encoding). Call from worker threads only.

#### `game_settings.rs`
`GameSettings::load(install_dir)` reads `<install>/nhl_enhancements.ini` (`key=value`
lines), typed getters `int`/`bool`/`str`, setters, `save` rewrites the whole file and
keeps unknown keys. The in-game F1 menu writes the same file (format owner:
`shared/renderer/core/nhl_settings.h`).

#### `audio_devices.rs`
`microphones()`: Windows lists capture endpoints via PowerShell `Get-PnpDevice`
(instance ids `SWD\MMDEVAPI\{0.0.1.*}`); Linux parses `pactl list sources`
descriptions, skipping "Monitor of" entries. Names feed the game's
`voice_input_device` key.

#### `mover.rs`
`target_for(from, chosen)` (the chosen folder if empty/new, else a subfolder named
like the current one), `move_install(from, to, done, total)`: refuses a target inside
the game folder (checked on the nearest existing ancestor, so a target several new levels
deep is caught too) or a non-empty target; tries `rename`; on failure copies every file
(counting bytes), deletes the old folder, and on copy failure removes the partial
copy. Returns the new folder plus a note if the old one could not be deleted.

### Crate `nhl-legacy-builder` (`launcher/builder`)

The installer, no window. Same commands and output as the old C++ packager.

- `main.rs`: CLI `install --iso|--from <path> --out <dir>`, `verify --iso|--from`,
  options `--payload <dir>` (default `<exe dir>/payload`), `--runner <path>` (Linux:
  Proton/wine for the unpacker; default from `launcher.json`), `--help`, `--version`.
  With no arguments it prompts for the dump and install folder (default `NHL Legacy`)
  and waits for Enter. `--iso` and `--from` are mutually exclusive; one is required.
  Exit codes: 0 ok, 1 install error (`ERROR: <text>` on stderr), 2 usage.
- `install.rs`: `run(opts)`: load manifest; open source; hash `default.xex`; compare
  size and SHA-256 with the manifest (`HashMismatch`); `verify` stops here. Install:
  create `<out>/game`, write-probe `<out>/.write_probe`, check free space (`needed =
  bytes on disc + payload size + 256 MB slack`), write the `.nhl-legacy-install.incomplete`
  marker, then three stages:
  1. `[stage] 1/3 Copying the game from your disc`: `Source::extract_all` into `<out>/game`.
  2. `[stage] 2/3 Installing RinkSide`: copy every top-level payload file except
     `manifest.toml`, `*.md`, `README*` into `<out>`; fails if the `[port] exe` is
     missing.
  3. `[stage] 3/3 Unpacking the game's archives (a few minutes)`: optional.
     `find_unpacker` looks in `payload/extractor` for `fightnight.bms` plus
     `extract_big_cli` and `quickbms` (native builds if present, else the `.exe`
     builds run through the resolved runner). Runs `extract_big_cli --quickbms ... --script
     fightnight.bms --source <game> --target <game>/_compiled`. Progress weights archives by
     size and estimates the running one from the growth of the unpacked tree
     (`TreeSize`). Failure (no unpacker in the payload or nothing to run it, a spawn error,
     a non-zero exit) fails the install with `ExtractFailed`: the game would run from the
     `.big` files, but roster and picture packs are built from `game/_compiled`.
  The marker is removed on success (it stays after any failure).
- `source.rs`: `Source::{Iso(DiscImage), Folder{..}}`; `open`, `describe`,
  `hash_default_xex`, `list`, `extract_all` (4 MB chunks read from the file, not the
  mapping, so a read error is an error, not a crash; maps write failure to `DiskFull` or
  `ExtractFailed`). Every destination is built with `rinkside_core::join_rel` and checked
  before anything is written. Folder input needs `default.xex` at its root.
- `xdvdfs.rs`: `DiscImage` reads Xbox 360 XDVDFS/GDFX via memory mapping; entry names
  `join_rel` refuses (`..`, `C:x`, device names, trailing dot or space) make the image
  `Truncated`, as does a directory table listed twice; looks for the
  `MICROSOFT*XBOX*MEDIA` descriptor in sector 32 at partition offsets `0x0`, `0xFB20`,
  `0x20600`, `0x2080000`, `0xFD90000`, `0x18300000`; walks the directory trees with an
  explicit stack (depth cap 256, cycle detection). Mirrors the SDK's
  `DiscImageDevice`.
- `manifest.rs`: reads `payload/manifest.toml` (simple `key = value`): `[tool] version`,
  `[xex] title`, `sha256`, `size_bytes`, `[port] exe`. Requires `xex.sha256` (64 chars)
  and `port.exe`.
- `errors.rs`: `Code` enum (InputMissing, NotXdvdfs, Truncated, NoDefaultXex,
  HashMismatch, BadPayload, DiskFull, OutDirUnwritable, ExtractFailed) with player-facing text.
  The Rust builder has fewer codes than the old C++ one: it lacks the "what did you pick"
  diagnosis (see "Removed: the C++ launcher, setup and packager").
- `progress.rs`: output protocol the launcher parses. `[stage] n/3 text` lines start a
  step; `  12.3%  45.6 MB/s  <file>` redrawn with `\r` (throttled to 100 ms) is the step's
  progress.

### Crate `rinkside` launcher (`launcher/app`)

Tauri 2 app. Window config `tauri.conf.json`: label `main`, 1200x740 (min 960x620),
frameless (`decorations: false`), starts hidden and shows itself after first draw (a
2.5 s fallback in `app::start`). CSP allows only `'self'` and Discord's CDN images.
`tauri.linux.conf.json`: transparent window, AppImage bundle, category Game.
`capabilities/default.json` limits window permissions to minimize, maximize,
close, show, focus, drag/resize. Windows 11 rounded corners via `DwmSetWindowAttribute`
in `main.rs`.

Architecture: Rust owns all state; the window only draws. `ui/app.js` calls the
Tauri command `call(action, args)` (returns the new `View`) and listens to the `state`
event; `snapshot` returns the first `View`. A thread in `app::start` calls `App::tick`
every 100 ms and emits `state` when the `View` changed (`PartialEq`). The tick re-reads
`rosterpack.json` only while a roster sync runs or after one, and rebuilds the friends and
online lists only when an answer or the username changed.

#### `src/main.rs`
`main`: handles `--apply-roster-pack <pack> <install folder>` (headless; exit 0/1).
If the launcher file is the legacy `NHL Legacy Online.exe` and `RinkSide.exe` exists,
starts it and exits (rename handover). Then one launcher per settings folder: it takes an
exclusive lock on `<config dir>/launcher.lock`, waits up to 10 s for it (a launcher its own
self-update started) and otherwise exits silently. On first run (no `launcher.json`) reads the
first line of `server.txt` beside the launcher as `cfg.server` (release builds written
by `package_online.ps1 -Server`; `publish_update.ps1` never uploads it). Starts a thread
that calls `clean_old_files` 10 times at 1 s intervals. Then `start_update` (if
`auto_update`), `start_art_sync`, `sync_rosters_now`, and the Tauri builder.

#### `src/app.rs` (`App`)
`App::new` picks the start page (`Play` when installed or game unsupported, else
`Install`), `NHLLAUNCHER_TAB=<page>` overrides it. Window pages in `ui/index.html`:
Play, Lobbies, HUT, Profile, Install, Account, Settings. Each long-running task is a
`Job<T>` (`jobs.rs`: one thread per slot, result taken once by the next tick).

**HUT** is the website's own HUT page (servers/zamboni-hut.md) in a frame, so it never lags behind the site. `launcher/app/src/hut_page.rs`
serves it through a `hut:` scheme (`http://hut.localhost` on Windows, `hut://localhost` elsewhere) and adds the player's session to
`POST /api/hut/*` only; the page never sees it. On Windows Tauri takes that scheme for the launcher's own pages, so what keeps the
launcher's commands out of the page's reach is its Content-Security-Policy (`connect-src` names only itself and the card site) and
the frame's `sandbox`: keep both (`tools/e2e/launcher_hut_test.mjs` checks them).

Actions handled in `App::call` (names sent by `app.js`):
`navigate`, `set_friends_open`, `set_theme`, `log_in`, `create_account`
(`POST /api/login`, `/api/register`), `choose_iso`, `choose_install_folder`,
`browse_runner`, `browse_proton_dir`, `proton_dir_edited`, `iso_edited`,
`install_to_edited`, `install`, `move_install`, `use_folder` (adopt an existing
install folder containing `nhllegacy.exe`), `get_rosters`, `set_classic_rosters`,
`gmc_roster_use` / `gmc_roster_browse` / `gmc_roster_remove` / `gmc_roster_refresh` (GM Connected custom
roster, `gmc_roster.rs`: the game's roster saves found under the save folder's
`<profile>/454109EC/Headers/00000001/*.header` named `ROSTER1...`, sent to `/api/gmc/roster`; the Rosters
card's "GM Connected league roster" picker, shown when signed in on the 2026-27 rosters),
`gmc_league_delete` (`gmc_leagues.rs`: the card's "Your GM Connected leagues" list from `/api/gmc/leagues`,
asked once per sign-in and on opening Install; Delete asks for a second click, then `DELETE /api/gmc/leagues/<id>`),
`play_online`, `play_offline`, `report_problem`, `refresh_profile`,
`open_leaderboard`, `open_kofi` (the yellow "Buy us a coffee" button in the top bar, left of the account chip; opens https://ko-fi.com/rinksidedevs), `accept_friend`, `remove_friend`, `add_friend`, `refresh_friends`,
`set_graphic`, `set_voice_input`, `set_voice_enabled`, `set_graphics_mod`, `set_runner`, `check_updates`,
`set_auto_update`, `discord_login`, `discord_link`, `discord_reset`, `discord_cancel`,
`discord_unlink`, `sign_out`, `set_staging`, `change_username`, `change_password`.
Unknown actions are logged.

Server endpoints the launcher calls (base is `cfg.server`; Bearer token when signed in):
`POST /api/login`, `/api/register`, `/api/logout`, `/api/password`,
`/api/account/username`, `/api/discord/start`, `/api/discord/poll`, `/api/discord/unlink`,
`GET /api/me`, `/api/staging`, `/api/players/<name>`, `/api/friends`, `POST /api/friends`,
`DELETE /api/friends/<name>`, `GET /api/online`, `/api/lobbies`,
`POST /api/game-ticket`, `/api/reports`, `/api/auth/main` (on the staging server), plus
`/updates/...` and `/rosters/latest.*` below. Server side: [servers/matchserver.md](servers/matchserver.md).

Behaviours by feature:
- Install: `start_install` runs `installer::start` (builder next to the launcher,
  `install --iso --out`, plus `--runner` on Linux). `finish_install` accepts success only
  when exit code is 0 and `<dir>/nhllegacy.exe` exists; then stores `install_dir`/`last_iso`,
  goes to Play, and syncs rosters and pictures. Failure text is the builder's `ERROR:` line.
  Overall install bar weights stages 35% / 5% / 60% (`STAGE_SHARE` in `installer.rs`).
- Updates, installs, moves and game starts exclude each other: `start_update` refuses while
  an install, a move or a game start runs; `start_install` (with a toast), `start_move` and
  Play refuse while an update runs (`busy_with_game_files` includes the update, and the Play
  buttons show busy via `launch_busy`). So a self-update restart never cuts one off.
  `use_folder` starts an update (when `auto_update`) to bring that install's game program
  in line. "Update now" (`get_rosters`) refuses during a game start or a move.
- Play (`start_game(online)`): refuses while launch/art/roster/move/update jobs or the game run;
  `classic_rosters` starts the game offline directly without syncs. Online without a
  token navigates to Account. Online env adds `NHL_ONLINE=1`, `NHL_ONLINE_SERVER=<host>`,
  `NHL_ONLINE_TUNNEL=<host>:47801`, `NHL_RINKSIDE_VERSION`, `NHL_RINKSIDE_PLATFORM`
  (`windows`/`linux`). Prep thread: `sync_art_packs`, `sync_roster_pack`, then (with a
  token) `POST /api/game-ticket {version, platform}`. HTTP 401 = signed out; 426 = a newer
  release exists: shows the server's message and starts an update instead of the game; 403 =
  the account or computer is banned (or the server needs `--require-hwid`): `LaunchPrep.refused`,
  shown for 30 s (`notice`, also used for a 403 sign-in) and the game is not started. The
  ticket goes to the game as `NHL_ONLINE_TICKET`. A failed sync does not block starting.
- Crash reports: `upload_crash_reports` sends the oldest unsent `<install>/logs/crash_*.txt`
  (plus up to 2 MB of the session log created before the crash) to `POST /api/reports`
  as `text/plain`, then renames the file to `.sent`. `report_problem` sends, installed or
  not (signed in only): a header (`log none` when there is no game log), the launcher
  version and Windows build, the runtime DLL list (`launcher_log::runtime_dlls`: every copy
  of the VC++ runtime, `vulkan-1.dll` and common mod DLLs the loader could pick, game
  folder, System32, then PATH, with file versions, plus the game folder's DLLs), the last
  256 KB of `launcher.log`, then the newest game `.log` (up to 3 MB). Only the end of a log
  is read (`read_tail`).
- VC++ runtime: every Play first runs `updater::ensure_vc_runtime` in the prep job (the
  classic-rosters start too). When System32 has all four DLLs at `VC_RUNTIME_MIN` (14.44,
  the game's MSVC toolset) or newer, or the game folder already has them, nothing is
  fetched; otherwise the release's copies (the manifest's `vc_runtime`) are downloaded into
  the game folder. A failure is logged and the game starts anyway. Updates never download
  them: they are not in `files` or `install`, so launchers from before this (which download
  every `files` entry) don't get them either. `RINKSIDE_SYSTEM32` replaces the System32
  folder looked in (tests). E2E: `tools/e2e/launcher_vc_runtime_test.mjs`.
- Game exit: `note_game_exit` logs the exit code. A loader failure (`0xC0000142`,
  `0xC0000135`, `0xC000007B`, `0xC0000139`: the game never ran, so no game log or crash
  report) also logs the DLL list and shows a notice pointing at Report a problem.
  On Windows, `0xC0000142` and `0xC0000135` also trigger exactly one diagnostic retry
  (`launch_diagnosis.rs`): the same executable, arguments, directory and environment under
  `CreateProcessW`'s `DEBUG_ONLY_THIS_PROCESS`. Windows tells a debugger nothing about a failed
  `DLL_PROCESS_ATTACH`, so each loaded DLL's entry point gets a one-shot `int3`: the loader runs
  entry points one at a time, and the last one reached ("DLL init: ...") before the exit is the
  DLL that failed. `launcher.log` gets a block with the DLL loads/unloads in order (path, version,
  size), the DLL inits, debug strings, exceptions with their module, the exit code and
  `failing DLL: <path> (version, size)`; the notice names it. (The last DLL *loaded* is logged too,
  but only as a clue: a failing DLL's own dependencies load after it.) Other exceptions go to the
  game. After 15 s a retry that runs restores every entry point not reached yet and detaches,
  and the game keeps running ("the second start worked"). Report a problem includes the block
  (a report asked for during the diagnosis waits for it). E2E: `tools/e2e/launcher_report_test.mjs`
  (a DLL whose DllMain returns FALSE, printing nothing; a second start that works). Its three
  "window failure" checks fail on Windows 11 26200 with this WebView2 runtime on master too: a
  missing `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER` no longer fails the window (2026-11-29).
- Window failure (`main.rs` `window_failed`, e.g. no WebView2 runtime): logs it, sends a
  report with `launcher.log` right away when there is a session token, and shows a Windows
  message box with the log path. E2E: `tools/e2e/launcher_report_test.mjs` (a real
  `0xC0000142` from `tools/e2e/launcher_report_e2e`, and a bogus
  `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER`).
- Time played (`core/playtime.rs`, `<config dir>/playtime.json`): this PC only, counted for each
  game the launcher starts, since 0.39.0. The time before that is read once from the logs the
  game keeps of every run (`logs/nhllegacy_*.log`, first line to last) and added, less what was
  already counted; `"logs": true` marks it done. Runs whose logs were deleted, or that were
  played on another PC, are not in it. E2E: `tools/e2e/launcher_playtime_test.mjs`.
- Settings lists the microphones (a PowerShell run on Windows) once per visit to the page.
- Rosters/pictures: `sync_rosters_now`, `start_art_sync`, `apply_pack_choices` (defers
  while the game runs or downloads write; `classic_rosters` removes both pack types).
- Settings: `set_graphic(key, index)` writes `nhl_enhancements.ini` keys: `fps_cap`
  (caps `[0, 60, 120, 144, 165, 240, -1]`: 0 game's own 30/60, -1 uncapped),
  `display_mode` (0/1/2) and `fullscreen`, `window_width`/`window_height`
  (1280x720 ... 3840x2160), `render` (720p/1080p/1440p: `render_1080p` + `supersampling`), `ffx_effect`
  (`bilinear`/`fsr`/`cas`), `engine` (Graphics engine: Standard / New (Beta), `direct_renderer`; shown only when
  `shaderc_shared.dll` is beside the game; the game sets `direct_renderer_failed` when it went back to Standard,
  see [renderer-direct.md](renderer-direct.md)), `anisotropic`, `fxaa`, and as switches (index 1 = on) `vsync`,
  `shadow_filter_linear` (Soft shadows) and the On-screen counter section's `show_fps`,
  `show_ping`, `hud_corner` (0-3, a dropdown), `hud_box`, `hud_details`, and `goal_cards` (Goal cards) - the F1 menu's
  Graphics page, defaults as `shared/renderer/core/nhl_settings.h`. E2E:
  `node tools/e2e/launcher_graphics_test.mjs <rinkside.exe> <run dir>` (also checks the
  Rosters box has no art switch or "In use" line; runs beside an open RinkSide via its own
  `WEBVIEW2_USER_DATA_FOLDER`). Voice: `voice`, `voice_input_device`.
  Settings > Controller > Keyboard controls (`menu_kbm`, on by default) enables [keyboard play](../README.md#keyboard-controls)
  and menu mouse navigation at the next launch. Both use controller 1.
  Controller: `pad_ls_sens`/`pad_rs_sens` (x100), `pad_ls_antidz`/`pad_rs_antidz`,
  `pad_ls_outer`/`pad_rs_outer`, `pad_ls_curve`/`pad_rs_curve`, `pad_remap`,
  `pad_rumble`, `pad_mute_p2` (meanings: shared/input/pad_tuning.h), and `pad_layout`
  (`auto`/`xbox`/`switch`/`playstation`/`custom`; empty = default). Settings > Controller >
  Controller layout picks it; the row's pad picture shows the selected layout's controller art
  (Auto: the connected pad's layout, PlayStation art on a Sony pad, Switch art on a Switch
  pad (Nintendo 057E or PowerA 20D6:A711) and Xbox art otherwise — any other gamepad, a
  virtual Xbox pad such as XOutput's included, wins over a Switch pad — `pad_sony`/`pad_switch`
  in the view; Xbox One art with A bottom / B right / X left / Y top; Switch
  Joy-Con art with A right / B bottom / X top / Y left; DualShock 4 art with ✕ ○ □ △;
  Custom the Xbox One art with the manual remap's output drawn in each face button); the
  row's subtext says "Changes the in-game button prompts." The art is the CC0 OpenGameArt "8th Gen Console Vector
  Gamepad Collection" by TheHoodieGuy02 (`launcher/app/ui/assets/pad-*.svg`, inlined into
  `launcher/app/ui/pad-art.js` because the window's CSP allows scripts from `self` but not
  `fetch`; credit in `tools/release/THIRD-PARTY-NOTICES.txt`). On the Xbox and Switch art the
  triggers are their own shapes extending out the top behind the bumpers (LT/RT on Xbox,
  ZL/ZR on Switch, behind the Joy-Con body), so the two pairs are distinct without labels;
  on the DualShock 4 art the shoulder's front face is L1/R1 and the top surface behind it is
  L2/R2. Clicking
  a button on the picture presses it (face buttons, D-pad arms, sticks, bumpers, triggers,
  and the small buttons the art has: View/Menu on Xbox,
  Minus/Plus/Capture/Home on Switch, Share/Options/PS on PlayStation) — the pressed button
  turns white with a white glow and a dark border — and the
  caption under the picture says what it does in the game for the selected layout (e.g.
  Switch bottom button: `B → Back / Cancel`; right: `A → Select / Continue`; D-pad up:
  `D-pad up → move / navigate`). While Settings > Controller is on screen the launcher also
  polls the connected pad through the WebView's Gamepad API (`navigator.getGamepads()` each
  animation frame) and lights the buttons pressed on the physical pad the same way, like a
  controller tester; the caption follows the most recently pressed input and falls back to
  the clicked button. Standard-mapped pads (Xbox, PlayStation, Switch Pro) use Chromium's
  standard button order (Guide on button 16, Share/Capture on 17); pads Chromium reports with
  a raw HID layout (`mapping` empty, e.g. PowerA's Switch pads, vendor `20d6` product `a711`)
  use the generic HID order (buttons 0..3 = the Switch's Y, B, A, X = left, bottom, right,
  top; 4=LB, 5=RB, 6=LT, 7=RT, 8=Back, 9=Start, 10=LS, 11=RS, 12=Guide/Home, 13=Share/Capture;
  axes 0/1 = left stick, 2/5 = right stick, 9 = the D-pad hat) are read positionally too
  (bottom 1 = the game's A, left 0 = X, right 2 = B, top 3 = Y); a raw HID pad wins over a
  standard-mapped one (a virtual Xbox pad re-encoding it) when both report input. LT/RT
  light the trigger shapes and read
  `LT → trigger` (`ZL`/`ZR` on Switch, `L2`/`R2` on the DualShock 4 shoulder's top surface).
  Guide/Home lights the Home
  button on the Switch art and PS on the PlayStation art, and Share/Capture lights Capture
  on Switch and Share on PlayStation (the DualShock 4 art's Share button is the game's Back
  button, so the caption reads `Share → Back button` there); the Xbox One art has no Guide
  or Share button, so those two only show the caption there. The D-pad lights the arm
  that is pressed (both arms on a diagonal) and the caption names the direction (`D-pad
  up-right → move / navigate`). Sticks light when deflected past 0.5: the cap turns white and
  leans in the pushed direction with dark direction arrows, and the caption reads `Left
  stick → up-right (0.72)` with the deflection; clicking a stick or pressing L3/R3 reads
  `Left stick → move / skate`. **A Switch-style pad is position-linked, with the Switch's
  own labels**: the SDK's SDL layer supplies physical bottom/right/left/top as the game's
  A/B/X/Y actions, and the Switch icon set (`NHL_BUTTON_ICONS=switch`) shows the labels
  printed on those buttons. Thus the physical bottom B advances and its prompt reads `B`.
  Device family, VID and PID are not enough to infer a different raw order: driver and
  virtual-controller paths can differ. Auto therefore never guesses a gameplay `pad_remap`
  from the controller family; it only selects prompt art. A player may use Custom to make
  an explicit mapping. The only automatic remap is a verified device profile: PowerA Core
  (Plus) Wired (`20D6:A711`) on the direct SDL path reports physical B/A/Y/X as X/A/Y/B, so
  its profile maps the raw A/B/X/Y inputs to `B,Y,A,X` (bottom B -> the game's A, right A ->
  B, left Y -> X, top X -> Y). It is written at game start and on layout picks, and is not
  applied when a virtual Xbox pad is present, because that path has already normalized
  physical positions. A legacy launcher-generated blanket Switch swap (`B,A,Y,X`) is
  removed only when it is identified as launcher-owned; the player's own remap is left alone.
  Auto and Custom leave the icons
  to the game's own Sony detection; Xbox, Switch and PlayStation force the game's icon set
  through `NHL_BUTTON_ICONS` in the game's environment (`launch::game_env`): `xbox`,
  `switch` (Switch, and Auto with a Switch pad: the Switch labels), `playstation`, or none
  (Auto otherwise leaves the game's own detection).
  Custom shows the button
  mapping under the Controller layout row (the preset, Reset and the 16 remap rows; the
  advanced panel stays closed); a manual remap with `pad_layout` unset shows as Custom. Each
  remap row has a Map button: click it and press a button on the connected pad to set that
  row's output to the pressed button's logical name (Escape or clicking elsewhere cancels).
  `pad_remap` applies to player 1's controller only (pad 0, shared/input/pad_tuning.h).
  Settings > Controller > Advanced controller settings (Open expands the panel in place) saves
  each change at once through `set_controller {values: {key: value, ...}}` (a preset is one
  save; out-of-range values are skipped) and answers with the refreshed view. The view carries
  `pad_values` (every integer key, defaults when unset), `pad_remap`, `pad_layout`, `pad_sony`,
  `pad_switch`, `pad_mute_p2`.
  Sliders save on release. E2E: `node tools/e2e/launcher_controller_test.mjs <rinkside.exe> <run dir>`
  (WebView2 over DevTools, throwaway install, screenshots in both themes; also wheels a
  remap dropdown to its last option with real mouse input). Launcher dropdowns close when the
  page scrolls but not when their own list scrolls (app.js `Select`; `.menu` has
  `overscroll-behavior: contain`).
  Re-read every 2 s because the F1 menu edits the same file. Takes effect on next game start.
- Profile > Name color (`equip_name_color {id}`): the colors for the player's name from `/api/name-colors`, asked for with the
  banners; hidden when the server has none (servers/matchserver.md, Name colors).
- Profile > Banners (`refresh_banners`, `redeem_banner`, `equip_banner {id}`): the player card backgrounds, from
  `/api/card-backgrounds?fresh=1` every 45 s while the page is up and right after the game closes. Every 5 EASHL games
  earn a random one: Redeem spins a reel until the server answers and stops on the one it gave (no reel with reduced
  motion). A short row shows the one in use and yours first; Show all opens the collection. A background added on the
  server after this launcher was built shows with its id as a name and no picture. E2E (~40 s, real launcher and real match server, stand-in Blaze; Windows,
  or Linux with `webkit2gtk-driver` under `xvfb-run`):
  `node tools/e2e/launcher_banners_test.mjs <launcher exe> <run dir> [<rinkside-match exe>]`.
- Mods page (`mods_add`, `mod_set`, `mod_move`, `mod_remove`, `mod_rename`, `mod_roster_save`),
  Install > Rosters (`roster_load`: a roster folder, `roster_save_add`: one roster save; both
  become the rosters in use, offline) and Music page (`music_read`, `music_play`, `music_pick`,
  `music_listen`, `music_put_in`, `music_restore`, `music_restore_all`). Mods are the player's,
  so the copy says the game plays offline while any is on (the game enforces it). E2E:
  `node tools/e2e/launcher_mods_test.mjs <rinkside.exe> <run dir> [<installed game root>]`
  (throwaway install; the installed game lends its music by hard link and is never written;
  needs the network once for vgmstream). `RINKSIDE_TEST_PICKS=<file>` answers the file and
  folder pickers from the file's lines (rigs only).
- Linux runner settings: `runner`, `proton_dir`, `set_runner`, `runner_note`.
- Friends: polled every 15 s while the list is open, 60 s otherwise (`poll_friends`);
  `/api/lobbies` every 15 s on Play (8 s on Lobbies); profile loaded on Profile/Play.
- Discord: `discord_flow` posts `/api/discord/start {mode: login|link|reset}`, opens the
  returned `https://discord.com/...` URL (anything else is rejected), polls
  `/api/discord/poll` every 1.5 s for up to 10 minutes. Status 499 = cancelled.
- Staging (dev accounts): `/api/staging` reveals the staging URL; `set_staging` signs in
  to staging via `/api/auth/main` with the main session, `Config::switch_to_staging`; going
  back calls `switch_to_main` and updates (the staging build is replaced by the public one).
- Env var `NHLLAUNCHER_DEMO=1` (also `signedout`, `unlinked`, `discordwait` modes in
  `app.rs::demo`) fills every page with sample data; `NHLLAUNCHER_PREVIEW_MAC=1` shows the Mac
  pages anywhere. The UI also renders in a browser given `window.RS_PREVIEW`.

#### `src/installer.rs`, `jobs.rs`, `profile.rs`, `view.rs`
As in the table above. `profile.rs` ranks: rating >=1500 Hall of Fame, >=1300 All-Star,
>=1100 Starter, >=900 Prospect, else Rookie ("match server's thresholds"); rank
"Unranked" means still in placement games.

#### `ui/`
`index.html` (pages as `<section class="page" data-page=...>`), `app.js` (one IIFE; drawing
code only, "decides nothing the Rust side should"), `styles.css`, `theme-boot.js` (applies
the stored theme from `localStorage` key `rs-theme` before first paint and adds a `linux`
class), `assets/` (`logo.svg`, `logo.png`, `wordmark.png`, one PNG per rank badge:
`rookie`, `prospect`, `starter`, `all-star`, `hall-of-fame`), `assets/fonts/Archivo.ttf` (SIL OFL).

### Crate `rinkside-setup` (`launcher/setup`)

Tauri 2 app, 640x560 fixed window, same look. `main.rs`: `View{screen: form|working|installed,
folder, desktop_shortcut, menu_shortcut, menu_label, installed_at, status, progress (0..1), error, theme}`; actions `folder`,
`desktop`, `menu`, `browse`, `install`, `cancel`, `show_form`, `open_installed`.
`RINKSIDE_SETUP_SCREEN=form|working|installed|error` shows a sample screen. If a launcher is
already recorded, shows "installed" with an Open button. On success it starts the launcher
(`launch::start_detached`) and quits. Window files in `launcher/setup/ui/`: `index.html`,
`setup.js` (draws the `state` event, sends `call(action, args)`), `setup.css`, `boot.js`
(pre-paint, adds the `linux` class).

`install.rs`:
- `download_url()`: `<server>/updates/download/RinkSide.zip` (Windows) or
  `RinkSide-linux.tar.gz`; server is `option_env!("RINKSIDE_SERVER")` at build time or
  `DEFAULT_SERVER`.
- `default_folder`, `folder_for_pick` (adds a `RinkSide` subfolder unless the picked folder
  already is one or holds the launcher).
- `install`: refuses macOS; write-tests the folder; downloads into a private temp dir
  (`tempfile`, prefix `RinkSide-Setup-`) with progress to 900/1000; unpacks (zip on Windows,
  tar.gz with permissions on Linux) at 920; finds the folder containing the launcher
  (the archive holds one `RinkSide-<version>` folder) and copies it over the install folder;
  records `setup.json`; adds shortcuts (Windows `.lnk` via `mslnk` on Desktop and Start menu
  Programs; Linux `rinkside.desktop` in applications and Desktop, icon `rinkside.png` beside
  the launcher).

## Updates (launcher self-update)

Code: `launcher/core/src/updater.rs`. Publisher: `tools/deploy/publish_update.ps1`.

- Channel: Windows `/updates`, Linux `/updates/linux` (`updater::channel`). A 404 on the
  manifest means "no updates published".
- Manifest `<channel>/manifest.json`: `{version, published, files: [{path, sha256, size}],
  install: {"payload/nhllegacy.exe": "nhllegacy.exe", "payload/rexruntime.dll": ...,
  "payload/amd_fidelityfx_vk.dll": ..., "payload/tunables_schema.tsv": ...},
  vc_runtime: [{path: "payload/msvcp140.dll", sha256, size}, ...]}` (the VC++ runtime, only
  fetched by `ensure_vc_runtime`; publish_update.ps1 moves those four out of `files`).
- Files are fetched from `<channel>/<version>/<path>` (Caddy serves the `.gz` copies as
  gzip content encoding; see publisher).
- Procedure in `run_update(server, app_dir, install, cache_file, progress, token)`:
  1. For each manifest file: skip if the local file's SHA-256 (cached in `hashes.json`)
     matches. Else download to `<name>.new` (hash while streaming; retries; reuses a
     complete earlier `.new`), verify SHA-256, mark executable on Unix for extensionless,
     `.sh` and `.AppImage` files. The legacy-named launcher file is skipped unless the
     running launcher has that name.
  2. For each `install` entry: copy the payload file (the `.new` just downloaded, else the
     one in place) into the install folder when the hashes differ (via `.new`). Failure asks
     to close the game and stops before anything beside the launcher is swapped, so
     `payload/manifest.toml` (the version sent to `/api/game-ticket`) still names the release
     the install has; the server's 426 then starts the update again.
  3. Swap in, `payload/manifest.toml` last: a target equal to the running program is first
     renamed to `<name>.old` (renamed back if the swap fails) and `restart = true`; the new
     file is renamed over it (copy fallback; a `.new` that can't be removed after the copy is
     cleaned up next time).
  `progress` is in thousandths. Manifest paths go through `rinkside_core::join_rel` (see packs).
- Trust: only TLS to the configured server and the manifest's SHA-256 (from the same server).
  There is no signature, no downgrade check and `http://` servers are accepted; see
  "Update signing (not done)" below.
- The launcher passes its token so the staging server (which serves dev accounts only) can
  authorise. Production serves anyone.
- After a restart the new launcher runs `clean_old_files` (deletes `*.old`, and the legacy
  `NHL Legacy Online.exe` unless it is the running program).
- Only packaged releases (a `payload/manifest.toml` exists) update; version shown from that
  manifest, "dev" otherwise. macOS never updates.
- `auto_update` off keeps a local build. Settings "Check for updates" calls the same job.
- `finish_game_start` triggers an update on a 426 from `/api/game-ticket`.

### Update signing (not done)

Whoever controls the server's update folder or the DNS name of the default server can ship
a launcher that every player runs at the next start, and Setup runs the downloaded
`RinkSide.zip` with no check at all. Closing that needs a key pair the owner creates and
keeps offline; what the code would need:

- `publish_update.ps1` signs `manifest.json` (which holds every file's SHA-256 and the
  version) with the private key (Ed25519), as `manifest.json.sig` beside it, and the same for
  a small manifest of the Setup download.
- `rinkside-core` embeds the public key and verifies the signature in `run_update` before
  trusting any hash; Setup verifies the archive against its signed hash before unpacking.
  Verifying Ed25519 needs a crate (`ed25519-dalek` or similar; nothing in `Cargo.lock` does
  it today).
- Then, optionally: refuse a manifest whose version is older than the installed one (but
  leaving staging deliberately installs the older public release, so that needs an
  exception), and refuse `http://` servers for updates (the updater's unit tests and local
  test servers use plain HTTP).
- Key loss or rotation: the public key ships in the launcher, so a new key needs a release
  signed with the old one.

## Roster and picture packs

Code: `launcher/core/src/packs.rs`. Pack makers: `tools/content/roster_pack.py`,
`tools/content/art_pack.py` (see [tools/python-tools.md](tools/python-tools.md)). Publisher:
`tools/deploy/publish_rosters.ps1`.

- Format `.nhlpack`: bytes `NHLRPAK1`, u32 little-endian header length, JSON header
  `{name, files: [{path, source?, source_sha256, target_sha256, target_size}]}`, then per file
  a stream of ops: `0` copy (`u64 offset`, `u32 length`) from the player's own original file
  under `game/_compiled/<source or path>`, `1` literal (`u32 length`, bytes), `2` end of file.
  The original's SHA-256 must equal `source_sha256` and the result `target_sha256`, so a
  different game version fails and everyone gets identical files. `source` lets a new file
  (a new player photo) be derived from an existing one. Paths go through
  `rinkside_core::join_rel` (`lib.rs`, shared with the updater and the builder), which refuses
  a leading slash or backslash, any `.`/`..` component, `:`, control characters, a name ending
  in a dot or space, and Windows device names (`CON`, `NUL`, `COM1`, ... with any extension),
  on every system. A pack may make 1 GiB at most, and no file more than its `target_size`.
- Output is written under `<install>/game/_mods/<path>`.
- Roster pack: `sync_roster_pack(server, install, progress)` GETs `/rosters/latest.json` (404 = none),
  compares its `sha256` with `_mods/rosterpack.json`, then downloads
  `/rosters/latest.nhlpack` and `apply_roster_pack`: nothing is written unless every file
  rebuilds and verifies; every new file is written as `<path>.new` first (a failure removes
  them and keeps the old pack); then the previous pack's files go, `rosterpack.json` lists the
  new files without `sha256`, the `.new` files are renamed into place, and `sha256` is added.
  An interrupted apply is therefore redone by the next sync and cleaned by
  `remove_roster_pack`, which undoes a pack. Picture chunks are written the same `.new` way.
- Picture packs: `sync_art_packs(server, install, options, progress)` reads
  `/updates/art/index.json` `{chunks: [{name, file, sha256, size}]}`; options listed in
  `ART_OPTIONS` (only `jerseys2627`) add `/updates/art/option-<name>.json {chunks, replaces}`
  whose chunks replace the named chunks. Applied chunks are tracked in `_mods/artpacks.json`
  `{name: {sha256, files}}`. Only new or changed chunks download (to `/updates/art/<file>`,
  `file` must not contain `/` or `..`), stale chunks' files are deleted, state saved every 10
  chunks and on errors. `remove_art_packs` deletes them all.
- Both count the bytes of the packs they download in a `packs::Progress` (sizes from the listings);
  the launcher's status line shows the percentage and the bytes (`pack_downloads` in `app.rs`).
- `download_pack` fetches both kinds with `http::download_resuming`, so a dropped connection
  carries on where it stopped. Up to `ART_FETCHES` (4) picture chunks download at once; they are
  checked in parallel but read and written one at a time. The first error stops the others, and
  the chunks already written stay recorded for the next sync.
- Server-side install of pictures: `tools/deploy/art_install.sh` deletes unlisted chunks,
  moves new chunks in, then swaps the index JSON last, so a launcher mid-sync never gets a 404.

## Release scripts and publishing

### `tools/release/package_online.ps1` (used by `tools/release/release.ps1`)
Params: `-Version`, `-OptBuild` (default `out\build\win-amd64-vk-opt`),
`-SdkInstall`, mandatory `-BasePayload` (an earlier release's `payload\` supplying
`ffmpeg.exe`, `ffmpeg-LICENSE.txt`, `tunables_schema.tsv`, `extractor\*`, `manifest.toml`),
`-Server` (written to `server.txt`), `-OutDir` (`out\release`), `-RustBuild`,
`-VcCrt` (the `Microsoft.VC143.CRT` folder; default: the newest under the vswhere-found VS).
It takes `rinkside.exe` (renamed `RinkSide.exe`), `rinkside-setup.exe` and `nhl-legacy-builder.exe` from
`-RustBuild` (default `launcher\target\release`, where `launcher\build.ps1` builds them). Payload: `nhllegacy.exe`, `rexruntime.dll`, `amd_fidelityfx_vk.dll`, base-payload files.
It first refuses a `rexruntime.dll` that lacks the `$sdkMarkers` strings (one per `tools\sdk\` patch
that must ship; today `NHL_VK_READBACK_DUMP_DIR` from the 1.5x patch): v0.32.14/15 shipped a
DLL from an older SDK and the 1080p equipment dot grid came back. Add a marker when a new
`tools\sdk\` patch fixes a player-visible bug. Never reuse another release's `rexruntime.dll` for a
new game build without that check.
After zipping it adds the VC++ runtime the game imports (`msvcp140.dll`,
`msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`) to the staged payload:
published as update files, not in the zip, and only fetched by PCs without a recent runtime
(see "VC++ runtime" above). The Rust launcher, setup and installer link the CRT statically.
Writes `payload/manifest.toml` (`[tool] version`, `sdk_version = "0.8.1"`, `port_build`,
`runtime_dll`; `[xex] title, sha256, size_bytes` copied from the base payload; `[port] exe,
exe_sha256`). Copies `README.online.txt` as `README.txt`, appends third-party notices, zips
`out\release\RinkSide-<Version>.zip` (contents: one `RinkSide-<Version>` folder), then adds a
copy of the launcher named `NHL Legacy Online.exe` into the staged folder (after zipping, so
the published update carries it for pre-rename launchers) and copies the setup to
`out\release\RinkSide-Setup.exe`.

### `tools/release/package_linux.ps1`
Params `-Version`, `-Stage`, `-LinuxBin` (default `launcher\target\linux`, from `launcher\build.ps1 -Linux`), `-OutDir`.
Requires the Windows stage (with `payload\manifest.toml`) and the three Linux programs;
verifies `rinkside` and `rinkside-setup` are AppImages (ELF with `AI` magic). Copies the
Windows stage minus Windows-only files (`RinkSide.exe`, `NHL Legacy Online.exe`,
`nhl-legacy-builder.exe`, `SDL3.dll`, runtime DLLs at the top level), adds `rinkside` and
`nhl-legacy-builder`, `README.linux.txt` as `README.txt`, then runs `linux_tar.py` to create
`out\release\RinkSide-<Version>-linux.tar.gz` and copies `rinkside-setup-linux`.
`tools/release/linux_tar.py <folder> <out.tar.gz> <exe names...>`: dirs 755, files 644, named
top-level programs 755, owner root, so it works without WSL.

### `tools/release/fetch_ffmpeg.ps1`
Downloads the LGPL static `ffmpeg.exe` (VP6 movie bridge, `shared/media/vp6_bridge.cpp`) into
`tools/release/vendor/ffmpeg` (gitignored). Not part of the online packaging path directly:
`package_online.ps1` takes ffmpeg from `-BasePayload`.

### Other files in `tools/release/`
`README.online.txt` (player README for the Windows zip), `README.linux.txt`, `README.payload.md`
(README of the payload folder), `THIRD-PARTY-NOTICES.txt` (shipped licences).

### `tools/deploy/publish_update.ps1`
Params: `-Version`, `-Stage` (default `out\release\RinkSide-<Version>[-linux]`), `-Zip`,
`-Setup`, `-Ssh` (default `$env:NHL_PROD_SSH`; throws when neither is set), `-Key` (default
`$env:NHL_PROD_KEY`; `""` or neither uses the SSH config), `-Platform windows|linux`, `-Root` (default `/opt/nhl/updates`).
Steps: read the live manifest over SSH; for every staged file except `server.txt` compute SHA-256
and write the manifest; unchanged files (same SHA) are not uploaded and are hard-linked on the
server by `link_kept.sh`; changed files get a `.gz` copy; require the launcher at the top
(`RinkSide.exe` or `rinkside`); build `install` map (payload game files, see updates section);
tar and `scp` to the server; unpack into `<version>.new`, move any existing `<version>` folder aside (`<version>.old`) and the new one in, then replace
`manifest.json` atomically (that is the switch to the new release); delete all but the newest
other version folder (names starting with a digit). `-Zip` is installed as
`<root>/download/RinkSide.zip` or `RinkSide-linux.tar.gz`, `-Setup` as `RinkSide-Setup.exe` or
`rinkside-setup-linux`. Linux files go to `<root>/linux/`.

### `tools/deploy/publish_rosters.ps1`
The publisher includes the [ECHL and NCAA roster, menus and artwork](game/echl.md#december-30-release)
by default. Use the unexpanded December 30 staging inputs. Pass `-NoExpansion`
to omit the overlay from both packs. The optional jersey selection is independent.

The publisher calls `art_pack.py --require-commentary` to rebuild the
[English commentary bank](game/pwhl.md#preparing-a-content-release) in the staging
game and include it in `audio-speech`. A generation failure stops the release before upload.

Params `-Game <game folder>`, `-Name` (pack name shown in the launcher, default "Puck Peak 2026-27"),
`-Ssh` (default `$env:NHL_PROD_SSH`; throws when neither is set), `-Key` (default
`$env:NHL_PROD_KEY`), `-NoJerseys2627`. Runs `tools/content/roster_pack.py` to make `out\rosters\latest.nhlpack`,
`tools/content/art_pack.py` for picture chunks (option `jerseys2627` from `out\jerseys2627`, required
unless `-NoJerseys2627`; the code comment records that omitting it once dropped the option for every
launcher). Uploads new picture chunks and index files (chunk file names carry their SHA-256), runs
`art_install.sh` on the server, then installs `latest.nhlpack` as `/opt/nhl/match/latest.nhlpack`
(served by the match server as `/rosters/latest.nhlpack`). Pictures are published before rosters so
a roster that names new photos arrives after them.

### `tools/release/release.ps1`
Params `-Version` (must match `x.y.z`), `-NoPublish`. Environment: `NHL_DEV_TREE` (checkout with
`generated\` and `third_party\`; junctions are created for missing ones), `NHL_BASE_PAYLOAD`,
`NHL_SERVER_URL` (required, no default), `NHL_PROD_SSH` (required unless `-NoPublish`). Steps: link inputs; build the optimized game with
`tools\build\_build_vk_opt.bat` (configure once; requires `BUILD_EXIT=0` in its output); build the Rust
launcher, setup and installer with `launcher\build.ps1`; delete older `out\release` content; run
`package_online.ps1`; unless `-NoPublish`, run `publish_update.ps1` with the zip and setup.
GitHub: `.github/workflows/release.yml` runs it on a self-hosted Windows runner (label
`nhl-release`) on a `v*` tag push or manual dispatch, then creates/updates the GitHub release with
`RinkSide-Setup.exe` and the zip; its `linux` job builds the Linux programs on Ubuntu 22.04
(`launcher/build-linux.sh`) and attaches `rinkside-linux.tar.gz` (the whole `target/linux` folder: both AppImages and
`nhl-legacy-builder`). Publishing the Linux update is manual:
`package_linux.ps1 -LinuxBin <unpacked tar.gz>` then `publish_update.ps1 -Platform linux`.

### `tools/release/stage.ps1`
`-Version`, `-Ssh` (default `vps`, an SSH alias), `-Key`. Sets `NHL_SERVER_URL` to
`NHL_STAGING_URL` or `https://rinksidestaging.customrl.dev`, runs `release.ps1 -NoPublish` and
`publish_update.ps1 -Root /srv/rinkside-staging/updates`; afterwards it restores the earlier
`NHL_SERVER_URL`. Only dev accounts signed in to staging get
the update (the launcher sends its token). See also `tools/deploy/staging/README.md` and
[workflows/deploy-and-operations.md](workflows/deploy-and-operations.md).

## Removed: the C++ launcher, setup and packager

`tools/launcher` (ImGui + SDL3), `tools/setup` and `tools/packager` (the C++ `nhl-legacy-builder`)
and `release/package.ps1` were deleted on 2026-12-06; the Rust programs in `launcher`
replace them. Two things they did that the Rust ones do not, to port if wanted (the code is in
git history before that date, for example `git show 549e5ec0:tools/launcher/main.cpp`):

- Start-problem advice (`kStartProblems` / `CheckGameStart` in `tools/launcher/main.cpp`): when the
  game exited within 60 s, the launcher read the newest game log and explained known lines
  ("Failed to load vulkan-1", "No Vulkan physical devices available", "Entrypoint XEX not found",
  "Failed to load XEX").
- Disc input diagnosis (`tools/packager/src/input_check.cpp`, `ResolveInput`, `DiagnoseImage`):
  plain messages for a folder holding one image, archives (`PK`, `7z`, `Rar!`), Games on Demand
  packages (`CON `, `LIVE`, `PIRS`), dumps of other consoles, other image formats, the wrong game
  (NHL Legacy is title id `0x454109EC`) or the wrong version.

## Build scripts: `launcher/{app,setup}/build.rs`

Both files are identical and contain only `fn main() { tauri_build::build(); }`. They are the Cargo build scripts of the `launcher` and `setup` Tauri crates; `tauri-build` is a `[build-dependencies]` entry in each crate's `Cargo.toml` (workspace-inherited). `tauri_build::build()` is the standard Tauri step that processes `tauri.conf.json` (and the platform override `tauri.linux.conf.json`), the `capabilities/` folder and the `icons/` folder at compile time, so the crate's `tauri::generate_context!` call works. No custom logic, env vars or flags live in either file. Edit them only if a crate needs non-default Tauri build attributes (inferred).

## Gotchas

- The launcher's file name differs by platform (`RinkSide.exe` vs `rinkside`); the builder is
  expected next to it (`builder_name`). `NHL Legacy Online.exe` (legacy launcher name) is copied into the
  stage folder after the zip is made, so it is in the published update files but not in the install zip.
- `server.txt` is never published as an update file (each player's own setting) and only read
  on first run.
- A launcher inside the game folder cannot move the game (`start_move` refuses).
- Online play needs the newest release: the server answers 426 to `/api/game-ticket` otherwise.
- The launcher passes secrets (session token, game ticket) to the game only through environment
  variables.
- Paths in the manifest use forward slashes and are relative to the stage root; `publish_update`
  cuts them from the absolute stage path (a relative `-Stage` once produced wrong paths).
- Keep `launcher/Cargo.toml`, `launcher/app/tauri.conf.json` and
  `launcher/setup/tauri.conf.json` versions (all `0.9.0`) in step (inferred: the release version
  shown in the launcher comes from `payload/manifest.toml`, not these).

## Related docs

- [architecture.md](architecture.md), [build-and-sdk.md](build-and-sdk.md)
- [online/client-online.md](online/client-online.md): what the game does with the `NHL_*` variables
- [servers/matchserver.md](servers/matchserver.md): the HTTP API and `/updates`, `/rosters` hosting
- [servers/zamboni.md](servers/zamboni.md): `rinkside-node`
- [tools/python-tools.md](tools/python-tools.md): `roster_pack.py`, `art_pack.py`
- [workflows/deploy-and-operations.md](workflows/deploy-and-operations.md)
- [game/frontend-and-assets.md](game/frontend-and-assets.md): `_compiled` / `_mods` loose tree
