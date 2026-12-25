# Data tools in Rust (`rinkside-data`)

Phase 2 of moving the servers and tools to Rust: the Python scripts that make or transform game data, ported to one
binary, `rinkside-data`, with a subcommand per script. A subcommand takes the Python script's arguments and writes
byte-identical files and the same printed lines, so a caller only changes the command name. The Python scripts stay
the spec and stay in place; no caller has been switched yet (see "Switching callers").

Crate: `online/rust/crates/datatools` (package `rinkside-datatools`). Build only it:

    cd online/rust
    cargo build --release -p rinkside-datatools
    # -> target/release/rinkside-data.exe and target/release/datatools-golden.exe

## Subcommands

| Subcommand | Python script | Notes |
|---|---|---|
| `ui_patch --game <game>` | `tools/content/ui_patch.py` | all 16 menu patches, icon and kit card copies; replaces a hard-linked `_mods` file instead of writing through it, as the script does |
| `roster_pack --game <game> --name <name> --out <file>` | `tools/content/roster_pack.py` | same `delta` steps, so the same pack bytes and SHA-256 (the roster version) |
| `art_pack --game <game> --out <dir> [--option NAME=DIR]...` | `tools/content/art_pack.py` | expects a staged commentary bank, then writes chunks, `.gz` copies (stock zlib, see below), `index.json`, `option-*.json` (CRLF on Windows and LF elsewhere, as `write_text` writes them) |
| `roster_xbox export <save> <out>` / `install <roster> <user_data_root> [--name N]` | `tools/content/roster_xbox.py` | |
| `gmc_template --db <nhlng.db> --meta <nhlng-meta.xml> --out <file>` | `tools/content/gmc_template.py` | the `--db` path only. `--save` (a Be a GM league save) stops with a message: no such save was available to check it against |
| `gen_import_trace` | `tools/codegen/gen_import_trace.py` | script-relative: run inside the checkout (it needs `generated/default/nhllegacy_init.cpp`) |
| `make_branding_wordmark` | `tools/content/make_branding_wordmark.py` | script-relative: run inside the checkout |
| `tunables_build_schema [panel]`, `tunables_emit_runtime`, `tunables_merge_refined`, `tunables_prep_chunks` | `tools/tunables/*.py` | script-relative: read and write `<checkout>/docs` |

"Script-relative" tools take no paths. The Python scripts find their files from the script's own folder; the Rust
ones use the first folder up from the working directory that holds `tools/<script>`, so they are run from
inside the checkout.

Shared code: `args.rs` (the argparse subset, `str(Path)` printing as Windows or posix, case folding as the OS's globs do, the checkout lookup), `pyjson.rs` (JSON as
Python's `json` reads and writes it: key order, ints versus floats, `repr(float)`, `ensure_ascii`, the
`indent`/`separators` layouts), `zlib.rs`, and `roster_pack.rs`, which `art_pack` and `ui_patch` use, as the Python
modules import each other.

The crate is also a library (`src/lib.rs`: `args`, `gmc_template`, `pyjson`, `roster_xbox`) for the match server,
which reads players' roster saves with `gmc_template::load_bytes`, its record builders and `roster_xbox::check`
(GM Connected custom rosters). The tools' own dependencies (stock zlib, tempfile, sha2, ...) sit behind the default
`cli` feature, which the binaries require; the match server depends on the crate without it.

### Byte-identical compression

`gzip.compress(data, 6, mtime=0)` (art_pack's `.gz` files) and `zlib.compress(raw, 9)` (the wordmark PNG) come from
CPython's stock zlib (1.3.1 in Python 3.12). `zlib.rs` calls stock zlib through `libz-sys` (built from source,
feature `static`). zlib-rs and miniz write valid streams that are not byte-identical. The crate also avoids
flate2's encoders, because another workspace crate enabling flate2's `zlib-rs` feature would change their backend.
Decompression may use any backend.

## The golden check: `datatools-golden`

    online\rust\target\release\datatools-golden.exe [--game "out\game"] [--runs 3]
        [--only ui_patch,art_pack,...] [--python python] [--timeout 1800] [--generated <dir>] [--repo <checkout>]

Run it from inside the checkout. The game directory comes from `--game`, then `NHL_GAME_ROOT`, then `out/game` in the checkout. For each case it does the following:

1. It copies the inputs under `out/datatools-golden/<date>/inputs/<case>/` once. The game folder is only read.
   ui_patch gets its 19 `_compiled` archives. roster_pack gets every non-media `_mods` file and its `_compiled`
   sources. art_pack gets about 40 MB of the 650 MB of media: one team's jerseys, pants and socks, the 3D logos,
   menu jerseys, old and new players' portraits and small logos, plus an option that overlaps one chunk and adds
   another. gmc_template gets `nhlng.db` and the meta file. The tunables get the repo's `docs/*.json`.
   gen_import_trace gets the generated init file and the sources it scans. The wordmark gets the two branding PNGs.
2. It runs Python and `rinkside-data` alternately `--runs` times. Each run gets a fresh folder under
   `out/datatools-golden/<date>/runs/<case>/<py|rs>-<n>/`. Every run has a timeout and is killed if it runs over.
3. **Pass** means that every file of `py-1` and of each later run (Python and Rust) is byte-identical, that stdout
   is the same, and that no run failed. stdout is compared after CRLF becomes LF and the run folder's path becomes
   `{run}`. Python runs with `PYTHONIOENCODING=utf-8` so its non-ASCII text is comparable. roster_xbox install
   names its files by the time, so `ROSTER <14 digits>` is masked in that case.
4. It measures wall time, CPU time (user + kernel) and peak working set, and reports the median of the runs.
   "Others" is the CPU that every other process used during a run (system busy time minus the tool's own CPU, as
   a share of all logical CPUs). When other builds run on the machine, the numbers are provisional. Rerun the same
   command on a quiet machine to get final numbers.
5. It writes `out/datatools-golden/<date>/report.json` and `report.md`. The report records no paths, host or
   user names.

What the cases leave untested: ui_patch's "in place" path, because every real archive takes the "copies rewritten"
or "recompressed" path. Also untested are the error paths (a different game version, a damaged save, a malformed
refined chunk file). The Rust messages carry the same text but not Python's traceback or exception wording.
gen_import_trace is skipped, and listed as skipped in the report, when the checkout has no generated code and no
`--generated` is given.

### Results, 2026-11-28 (provisional: other builds were using 25-70% of the CPU)

All 12 cases pass. Medians of 3 runs on a 6-core, 12-thread machine with Python 3.12.10:

| Tool | Python wall s | Rust wall s | Speed-up | Python CPU s | Rust CPU s | Python peak MB | Rust peak MB |
|---|---|---|---|---|---|---|---|
| ui_patch | 11.04 | 0.53 | 20.7x | 11.02 | 0.53 | 37.1 | 12.5 |
| roster_pack | 7.15 | 0.44 | 16.5x | 6.89 | 0.41 | 34.1 | 19.3 |
| art_pack (40 MB subset) | 17.63 | 4.10 | 4.3x | 16.55 | 3.95 | 50.1 | 33.3 |
| gmc_template | 2.43 | 0.26 | 9.2x | 2.33 | 0.25 | 99.3 | 85.0 |
| roster_xbox export | 0.87 | 0.02 | 41x | 0.83 | 0.02 | 21.2 | 9.2 |
| roster_xbox install | 0.70 | 0.03 | 28x | 0.69 | 0.02 | 21.2 | 9.5 |
| tunables_build_schema | 0.72 | 0.16 | 4.5x | 0.63 | 0.16 | 46.8 | 43.6 |
| tunables_emit_runtime | 0.18 | 0.12 | 1.5x | 0.17 | 0.13 | 38.6 | 33.3 |
| tunables_merge_refined | 0.45 | 0.17 | 2.7x | 0.44 | 0.17 | 50.7 | 38.9 |
| tunables_prep_chunks | 0.33 | 0.22 | 1.5x | 0.30 | 0.20 | 36.7 | 44.6 |
| make_branding_wordmark | 6.58 | 0.18 | 37x | 6.23 | 0.16 | 55.0 | 26.8 |
| gen_import_trace | 0.15 | 0.05 | 2.7x | 0.14 | 0.06 | 20.7 | 9.0 |

In art_pack, Rust's time is mostly the `.gz` copies. That is the same zlib code Python calls, so on the full 650 MB
of media the speed-up stays around 4x. The small tunables scripts are dominated by JSON parsing and process start.
tunables_prep_chunks measured 44.6 MB against Python's 36.7 MB until it read the two JSON files entry by entry (`pyjson::loads_items`, cut to the fields a row uses) and the parser trimmed spare capacity; a noisy rerun gives 33.4 MB. The table above is the earlier run.

### On Linux

The golden check passes 12/12 on Linux too (2026-11-28, Python 3.12 in `python:3.12-slim`): the tools print posix paths,
write LF and list folders in file-system order there, as Python does. With Python 3.13 art_pack's `.gz` files differ in
the gzip header's OS byte. Docker commands and details: [../servers/rust-linux.md](../servers/rust-linux.md).

## Inventory

Callers searched: `tools/` (`.ps1`, `.sh`, `.py`), `CMakeLists.txt`,
`.github/workflows/`. Most data tools are run by hand in a release content build
([python-tools.md](python-tools.md) section 1). Only the callers below run them from a script.

| Script | Class | Status | Reason |
|---|---|---|---|
| `tools/content/ui_patch.py` | data | ported, golden | writes the menu patches to `_mods` |
| `tools/content/roster_pack.py` | data | ported, golden | builds the roster pack (`publish_rosters.ps1`) |
| `tools/content/art_pack.py` | data | ported, golden | builds the picture packs (`publish_rosters.ps1`) |
| `tools/content/roster_xbox.py` | data | ported, golden | converts and installs roster saves (rig scripts) |
| `tools/content/gmc_template.py` | data | `--db` ported, golden; `--save` not | GM Connected template; no Be a GM save on hand for `--save` |
| `tools/codegen/gen_import_trace.py` | data (codegen) | ported, golden | generates `shared/diagnostics/import_trace.gen.cpp` |
| `tools/content/make_branding_wordmark.py` | data | ported, golden | builds `shared/assets/branding/rinkside-wordmark.png` |
| `tools/tunables/build_schema.py`, `emit_runtime.py`, `merge_refined.py`, `prep_chunks.py` | data | ported, golden | the tunables schema and the `.tsv` the overlay loads |
| `tools/content/roster_default.py`, `roster_sysdata.py`, `roster_gear.py`, `roster_ratings.py`, `roster_update.py`, `bagm32_roster.py`, `hut_cards.py`, `gmc32_db.py` | data | not ported | they need the external Puck Peak repo (`legacy_roster`), which is not on this machine, so there is nothing to check a port against |
| `tools/content/art_x360.py`, `looks_x360.py`, `jerseys_x360.py` (and the libraries `xpr2.py`, `rx2.py`, `spectate_texts.py`) | data | not ported | they run under Puck Peak's art code; the libraries have no CLI of their own |
| `tools/content/gmc_template32.py` | data | not ported | its input is a template from a Be a GM save (none here); writes gzip with the time in its header |
| `tools/codegen/gmc32_gen.py` | data (codegen) | not ported | needs `gmc32_sites.py`, a 52 KB table of guest-code edits (RE material), ported with it |
| `tools/content/ps_button_art.py`, `tools/content/lobby_picture.py` | data | not ported | Pillow text rendering and filters: no Rust crate draws the same pixels, so the output cannot be byte-identical |
| `tools/content/music_pack.py`, `tools/content/abk_convert.py` | data | not ported | input is a PS3 music pack, none on this machine |
| `tools/release/linux_tar.py` | packaging | not ported | packs release files, not game data; tarfile layout and gzip time header would need their own port |
| `seed.py` (written by `tools/e2e/online_test.ps1`) | test fixture | skip | a throwaway script the rig writes and runs |
| `tools/re/cba_parse.py` | helper | skip | prints an analysis report of animation bundles for reverse engineering; no caller, writes no game data |
| `apt_disasm.py`, `frontend_asset_probe.py`, `check_spectate_assets.py`, `highcut_packet_decode.py` and `_*.py`, `gmc32_sites.py`, `func_at.py`, `find_*.py`, `d3d9_*.py`, `trace_*.py`, `rdc_*.py`, `inspect_disc.py`, `parse_*.py` | helper | skip | reverse-engineering and analysis |
| `bench_*.py`, `digest_compare.py`, `desync_compare.py`, `suite_report.py`, `rig_report.py`, `menu_*.py`, `probe_ticks.py`, `penalty_check.py`, `launch_time.py`, `mix_loudness.py`, `present_probe_summary.py`, `frame_spikes.py`, `verify_*.py`, `test_*.py` | helper | skip | rig, benchmark and test analysis |
| `online/matchserver/` | server | skip | ported separately |

## Switching callers

Nothing has been switched. After a passing golden report, these are the exact changes. `$rd` is
`online\rust\target\release\rinkside-data.exe` (or wherever the release ships it).

| Caller | Today | Change to |
|---|---|---|
| `tools/deploy/publish_rosters.ps1:32` | `python (Join-Path $repo "tools\content\roster_pack.py") --game $Game --name $Name --out "$out\latest.nhlpack"` | `& $rd roster_pack --game $Game --name $Name --out "$out\latest.nhlpack"` |
| `tools/deploy/publish_rosters.ps1:40` | `python (Join-Path $repo "tools\content\art_pack.py") --game $Game --out "$out\art" --require-commentary @options` | Keep the Python publisher until the Rust tool also generates the bank and rejects missing inputs. |
| `tools/e2e/roster_restore_menus.ps1:85` | `& py -3 -I (Join-Path $repo "tools\content\roster_xbox.py") install $Save ... --name RestoreTest` | `& $rd roster_xbox install $Save ... --name RestoreTest` |
| `tools/tests/test_old_roster_upgrade.ps1:66` | `& py -3 -I (Join-Path $PSScriptRoot 'roster_xbox.py') install $Save $user --name OldRoster` | `& $rd roster_xbox install $Save $user --name OldRoster` |
| `tools/tests/test_roster_update.ps1:63` | `& py -3 -I (Join-Path $PSScriptRoot 'roster_xbox.py') install $Save $user --name Update` | `& $rd roster_xbox install $Save $user --name Update` |
| `.github/workflows/ci.yml:29` | `python -m py_compile tools/content/roster_xbox.py ... tools/content/art_pack.py` | keep while the scripts exist; add `cargo build --release -p rinkside-datatools` (from `online/rust`) |
| Manual (python-tools.md, docs comments in `four_on_a_side.ps1`, `period_for_skaters.ps1`, `room_format_label.ps1`, `three_humans.ps1`, `versus_afk_queue.ps1`, `online_test.ps1`, `tools/deploy/build_package.ps1`, `CMakeLists.txt:272`) | `python tools/<tool>.py <args>` | `rinkside-data <tool> <args>`. The rig scripts only say `_mods` must come from this checkout's ui_patch, which either command satisfies. `build_package.ps1` uses `gmc_template.py --save`, which stays on Python |

The scripts that call ui_patch (the rigs) and gmc_template don't run them: they only name them in comments.
