# Front-end scripts, archives, text, textures and rosters (and how RinkSide patches them)

This area is everything the game keeps as **data** and RinkSide changes **without touching guest code**:
the `.big` archives that hold the menu movies (APT / ActionScript) and menu textures, the localisation
databases, the roster database, the XPR2 / RX2 textures, and the overlay folders (`_mods`, generated) that
serve the changed copies. Two pipelines change them: Python tools that run on a dev PC and ship the result to
players as packs (`tools/content/ui_patch.py`, `tools/roster_*.py`, `tools/art_*.py`), and C++ that regenerates files
at every launch (`shared/frontend/branding_assets.cpp` plus the two `.inc` files it includes).
For patching *guest functions* (hooks) see [hooking-guide.md](hooking-guide.md) and
[function-index.md](function-index.md); for how the guest code uses these files see
[../game/frontend-and-assets.md](../game/frontend-and-assets.md); for the spectating menus' host side see
[../online/spectating.md](../online/spectating.md); for the launcher side of packs see
[../launcher-and-release.md](../launcher-and-release.md). Nothing in this doc runs in the simulation: all of
it is front end (UI only), loaded before or between matches.

Existing long-form docs for parts of this area: `documentation/online/spectate-ui.md` (spectating menus, scripts and contract),
`documentation/online/spectating-test-plan.md`, `documentation/game/favorite-team-tile.md` and `documentation/game/modern-favorite-teams.md` (main-menu TV
tile, Utah / Seattle / Vegas), `documentation/online/community-lobby.md`, `documentation/online/eashl-3v3.md` (menu patches those features need).
See [../existing-docs-map.md](../existing-docs-map.md).

## Where is ... (task or concept -> file and symbol)

| I want to ... | Go to |
|---|---|
| Read an APT movie's bytecode | `python tools/re/apt_disasm.py <archive.big> [--grep TEXT] [--raw]` (`tools/re/apt_disasm.py`, class `Apt`, table `NAMES`) |
| Unpack a `.big` entry (RefPack) | Python `tools/re/frontend_asset_probe.py` `unpack`; `tools/content/ui_patch.py` `refpack_decode`, `entry_data`; C++ `Unpack` in `shared/frontend/branding_assets.cpp` |
| List `.big` entries | `tools/content/ui_patch.py` `big_entries(raw)`; `tools/re/apt_disasm.py` `big_entries(path)`; C++ `Parse` |
| Replace one entry of a `.big` | Python `ui_patch.big_replace`, `ui_patch.replace_entry` (smart, keeps the stream); C++ `Repack(original, entries)` |
| Change menu behaviour permanently for all players (tool-made, shipped in the roster pack) | add a function + row in `PATCHES` in `tools/content/ui_patch.py` |
| Change a menu movie at launch (generated, not shipped) | C++ `With...` functions in `shared/frontend/branding_assets.cpp`, `online/client/spectating/spectate_ui_assets.inc`, `shared/frontend/menu_speed_assets.inc` |
| Append a whole new ActionScript block to a movie | `AptFile` + `Script` + `StateMovie` in `online/client/spectating/spectate_ui_assets.inc` |
| Shorten a menu wait | `shared/frontend/menu_speed_assets.inc` `PrepareMenuSpeedAssets` (`NHL_MENU_SPEED=0` disables) |
| Co-op Play a Friend (Versus session room, LEFT/RIGHT side switch) | `online/client/lobby/coop_versus_assets.inc` `PrepareCoopVersusAssets` (documentation/online/client-online.md 5.1) |
| HUT: Logos and Jerseys tabs in My Collection; Home Jersey, Away Jersey, Logos, Arena and Equip Best Team in My Team | `online/client/hut/hut_collection_assets.inc`, `hut_lineup_assets.inc` `PrepareHutGearAssets` (documentation/servers/zamboni-hut.md, Gear tabs) |
| Add / change a localised text (menus, `ltxt("KEY")`) | `tools/content/spectate_texts.py` `TEXTS`; other text edits are functions in `tools/content/roster_default.py` (`write_names`) |
| See which tools write text DBs | `tools/content/roster_default.py` `write_names`, `build_in_place` |
| Replace EA logos in menus / arenas | `kSlots`, `kArenaSlots`, `Paint`, `Redraw`, `PatchArenaTextures` in `shared/frontend/branding_assets.cpp`; art in `shared/assets/branding/` |
| Change the title / PRESS START logo | `WithTitle`, `Replace` in `shared/frontend/branding_assets.cpp`; `shared/assets/branding/rinkside-title.png`, `secondary.bc3` |
| Read / write an Xbox 360 menu texture (XPR2) | `tools/content/xpr2.py` `Texture`, `swap`, `tiled_index`; `tools/content/art_x360.py` `pixels`, `art_file` |
| Read / write 3D textures (`.rx2`) | `tools/content/rx2.py` (not covered here in detail); C++ `Rx2Rasters` / `Rx2Raster` |
| Build the roster (nhlng.db) players ship with | `python tools/content/roster_default.py --game ... --puckpeak <repo>` (`tools/content/roster_default.py` `main`, `merge`, `build_roster`) |
| Take players from the community roster | `tools/content/roster_sysdata.py` `merge`, `match_people`, `overalls`, `give_photos` |
| Ship a community roster update made in the game (a roster save on the shipped roster) | `tools/content/roster_update.py` `update`; E2E `tools/tests/test_roster_update.ps1` (documentation/tools/python-tools.md) |
| Give players the community roster's gear | `tools/content/roster_gear.py` `apply_bytes`, `match`, `people` |
| Move a roster save between PS3 and Xbox, or install one for profiles | `tools/content/roster_xbox.py` (`export`, `install`, `check`) |
| Build the roster pack (`.nhlpack`) | `tools/content/roster_pack.py` `build`, `delta`, `mod_files`, `template_for`, `KIT_CARD_PICTURES` |
| Build picture / audio packs | `tools/content/art_pack.py` `chunk_of`, `write_chunk`, `write_option` |
| See how a launcher applies packs | `launcher/core/src/packs.rs`: `read_pack`, `apply_roster_pack`, `sync_roster_pack`, `sync_art_packs` |
| See how `_mods` and generated files reach the guest | `shared/filesystem/loose_tree_device.cpp` `LooseTreeEntry::Populate`, `overlay_roots`; `shared/app/nhllegacy_app.h` `OnPostSetup` |
| Check the generated spectating movies | `python tools/re/check_spectate_assets.py <generated root>` |
| Regenerate the wordmark PNG | `python tools/content/make_branding_wordmark.py` |
| Regenerate the EASHL lobby pictures | `python tools/content/lobby_picture.py` (writes into `online/matchserver/web/`) |
| Dev switches | `NHL_MENU_SPEED=0`, `NHL_SPECTATE_UI=0`, `NHL_BRANDING_SKIP=teamselect,autosave`, `NHL_BRANDING_DUMP=<dir>` (see the C++ section) |

## 1. File formats

### 1.1 BIGF archives (`*.big`)

Menu movies, menu textures, team logos and most front-end data live in `.big` files under `<game>/_compiled/fe/...`
(and `rendering/...` for `.rx2`, which is a different format, see 1.5). Layout as the code reads it:

- `+0` ASCII `BIGF`. `+4` a length (little endian). `+8` entry count (big endian). `+12` size of the directory
  area (big endian; in C++ `Parse` checks `directory end <= Word(input, 12)`).
- From `+16`, per entry: big-endian `u32 offset`, `u32 size`, then the entry name as a NUL terminated string.
- Entries are laid out on 64-byte boundaries (`Repack` pads with zeros to a multiple of 64; `big_replace`
  does the same for entries after the first).
- An entry of size 0 is a "marker" (`Entry::marker` in C++; `sg1` / `sg2` markers per
  `tools/re/frontend_asset_probe.py`); markers are skipped when looking for textures.
- Entry names are numbers. In an APT movie archive entry `"0"` is the **Apt data** (`Apt Data:1:7` or
  `Apt Data:1:8` magic) and `"1"` is the **Apt constant file** (`Apt constant file` magic). Other entries
  are textures (XPR2) or other resources, numbered; an art file (team logo, portrait) has the picture as one
  entry (`"2"` for team logos `t0.big`, per `WriteRankIcons`; `art_x360._texture_part` just takes the first
  RefPack entry that decodes to `XPR2`).
- Each entry is normally RefPack compressed (header bytes `10 FB`). `Unpack` returns the input unchanged when
  it does not start with `10 FB`.
- The `+4` length differs between writers: C++ `Repack` and `modern_team_assets.cpp` store `size - 16`,
  `ui_patch.big_replace` stores `len(out)` (both little endian). Whether the game reads it is (unknown);
  both work in practice.

### 1.2 RefPack (EA LZ77)

Header `0x10 0xFB` (flag byte `0x80` = 4 byte sizes, `0x01` = compressed size also present), 3 byte big-endian
output length, then commands. Command byte `c`: `< 0x80` 2-byte copy form, `< 0xC0` 3-byte, `< 0xE0` 4-byte,
`< 0xFC` literal run of `((c & 0x1F) << 2) + 4`, `>= 0xFC` stop with `c & 3` trailing literals. Implementations:

| Where | What |
|---|---|
| `tools/re/frontend_asset_probe.py` `unpack` | strict decoder (size limit 32 MiB) used by `apt_disasm.py`, `check_spectate_assets.py`, `test_branding_assets.py` |
| `tools/content/ui_patch.py` `refpack_ops`, `refpack_build`, `refpack_decode` (also returns where each output byte came from), `refpack_encode` (literals only: valid but not smaller) | patch writer |
| `tools/content/art_x360.py` `refpack_compress` | real compressor (hash chain matcher) for new art files |
| `shared/frontend/branding_assets.cpp` `Unpack`, `Pack` | C++; `Pack` is literals only (4 MiB output limit on `Unpack`) |

`ui_patch.replace_entry(raw, name, patched)` is the important one: it writes a patched entry back with the
fewest changed bytes. If the patched data has the same length and every changed byte was a **literal** in the
old compressed stream, the bytes are changed in place (`"in place"`: the archive is the same size and almost
byte-identical, which keeps roster packs small). Otherwise it rewrites only the copy commands that produce
changed bytes as literals (`"N copies rewritten"`), and as a last resort stores the whole entry with literal
runs (`"recompressed"`). A different length always recompresses.

### 1.3 APT (EA's Flash 7 variant) movies

An APT movie is entry `"0"` (data) plus entry `"1"` (constants). `tools/re/apt_disasm.py` and the `AptFile` class
in `online/client/spectating/spectate_ui_assets.inc` document the layout the code relies on:

- Constant file: `Apt constant file` at `+0`; `+20` offset of the root movie in the data file; `+24` count of
  constant records; `+28` = 32; records of 8 bytes from `+32`: `(kind, value)`; kind 1 = string (value is an
  offset into the constant file), kind 2 = integer. The supported movies hold only strings.
  Code names strings by **record index** (`ui_patch.const_string`, `set_string`, `add_string` edit these).
- Data file: `Apt Data:1:7` (most menus, the format the spectate `AptFile` accepts) or `Apt Data:1:8` (team select;
  this version takes no EA dictionary opcodes, values come only from `Push` 0x96 whose operands are records of
  the constant file, see `PushAsm` and `UserDisplayV8`).
- Movie / sprite (`apt_disasm.Apt.character`): kind 9 = movie (`+16` frame count, `+20` frame table, `+28`/`+32`
  characters), kind 5 = sprite. A frame is `(item count, item list ptr)` (8 bytes). Frame items: kind 1 = action
  (`+4` code pointer), kind 3 = PlaceObject (flags `+4`, name `+52` when flag `0x20`, clip actions `+60` when
  flag `0x80`; each clip action 12 bytes with the code at `+8`), kind 8 = InitAction (sprite `+4`, code `+8`).
- Opcodes: Flash 7 actions plus EA's shortcuts `0x59`-`0x76` and `0xA1`-`0xB9` (full table: `apt_disasm.NAMES`).
  The ones patches use most:

| Byte(s) | Meaning |
|---|---|
| `59` / `5A` | push 0 / push 1 |
| `73` / `74` / `75` / `76` | push true / false / null / undefined |
| `70` / `71` | push this / push _global |
| `17` | pop |
| `3E` | return |
| `B5 nn` | push signed byte (so values must be below 128) |
| `B6 hi lo` | push short |
| `B7 xx xx xx xx` | push long (EA's form is **not** aligned) |
| `B9 n` | push register n |
| `87 <aligned u32 n>` | store register n (keeps the value; patches follow it with `17`) |
| `A2 i` | push string constant, 1-byte pool index; `A3 hi lo` 2-byte index; `AE i` push variable; `AF i` get member; `B2`/`B3 i` call named method (pop / keep result); `5D` / `52` call method (pop / keep); `3D` call function |
| `42` / `43` | InitArray / InitObject (elements pushed last first, then the count) |
| `4E` / `4F` | GetMember / SetMember |
| `99` / `9D` / `B8` | Jump / If / IfFalse; operand aligned to 4 in the **absolute** stream position, signed offset from the end of the operand |
| `88` | ConstantPool: aligned `(count, array pointer)`; array entries are constant-file record indices; `A2/A3/AE/AF/B0-B3` index the pool in force, not the file |
| `8E` | DefineFunction2: aligned name ptr, nargs, `(regs << 16 | flags)`, args ptr, body size, then `98765432` and `12345678`, then the body (28 bytes of header) |

Facts that bite: operands of branches / StoreRegister / PushString-like ops are aligned in absolute position, so
moving code by a non-multiple of 4 breaks it; `CallNamedFunction` (`B1`) left no result in this game and crashed
at boot (`tools/re/check_spectate_assets.py` rejects it; the scripts use `CallFn` = push name + `3D`);
`CallNamedMethod` (`B3`, `B2`) on one of the game's native functions (`ltxt`, `ION_MyClub`'s) is a call to address 0 and
ends the game (`Script::CallAny` = push name + `52` works on both kinds); a function's args and name pointers may lie past the end of the enclosing body (`apt_disasm` reads them from
`self.full`).

### 1.4 Localisation databases (`fe/loc/nhl_*.db`)

One file per language in `<game>/_compiled/fe/loc/` (`nhl_eng_us.db` is English; `write_names` globs `nhl_*.db`).
Texts are Huffman coded; each file has its own tree, so a text that needs a byte the tree lacks cannot be stored in
that file. Reading and editing goes through Puck Peak's `legacy_roster.art.loc` (`LocFile`: `entries` as
`[hash, key, text, ...]`, `get`, `set`, `_codes(tree)`, `limits()`, `over_limit()`, `apply_names`): that module is
**not in this repo** (an external repo, passed as `--puckpeak <repo>`). What this repo shows of the format
(`tools/content/roster_default.py` `build_in_place`): a 0x20-byte DB header (size at `+8`, CRC32-MPEG2 at `+0x14`), an 8-byte
index, then a table: 0x28-byte header (record length at `+8`, string data end at `+0x10`, count at `+0x14`/`+0x16`,
field count at `+0x1C`, CRC at `+0x24`), 16 bytes per field definition, one record per text
`(key offset, text offset, key hash)` and the string data (a 1-byte length for keys, 2-byte for texts, then the
Huffman bits), plus a trailing CRC. Keys are matched by hash.

### 1.5 XPR2 and RX2 textures

- **XPR2** (menu art inside `fe/ion/artassets/*.big` and logo/title/overlay entries): `tools/content/xpr2.py` header text
  documents it. `"XPR2"`, `u32 header size`, `u32 data size`, `u32 resource count`, then per resource `"TX2D"`, offset
  of its D3D header (from byte 12), size, name offset; the D3D header is 52 bytes ending in the 24-byte Xenos
  **texture fetch constant** (format in dword 1 low 6 bits, endianness in bits 6-7, size packed in dword 2,
  tiled flag in dword 0 bit 31); data starts at `12 + header size`. `xpr2.Texture` handles one 2D texture, no mip
  levels, formats `FMT_8888 = 6`, `FMT_DXT1 = 18`, `FMT_DXT23 = 19`, `FMT_DXT45 = 20`. `Texture.linear()` /
  `with_linear()` convert to / from rows of elements in DDS byte order (handles tiling via `tiled_index`, the
  XGAddress2DTiledOffset equation, and `swap` for the GPU endian modes 0 none, 1 8in16, 2 8in32, 3 16in32).
  A new texture keeps the template's header: only the pixels change.
- C++ side (`shared/frontend/branding_assets.cpp`): `Layout` (format, base data offset, `w`, `h`, pitch in elements,
  `pitch_div32`, `max_level`, `packed` mip tail, `mips` offset), `Describe` (XPR2 fetch constant at fixed offsets),
  `Tiled` (same equation as `tiled_index` and the SDK's `texture_util::GetTiledOffset2D`), `Decode` / `Encode`
  (RGBA image <-> DXT1/3/5 or 8888, DXT 16-bit words byte-swapped), `EncodeMips` (rebuilds mips inside a region,
  packed tail included). Block encoder always uses 4-colour mode, so DXT1 output is opaque.
- **RX2** (`rendering/**/*.rx2`, 3D textures: jerseys, ice, stadium, jumbotron): a RenderWare 4 file
  (`\x89RW4xb2`) of named rasters; `tools/content/rx2.py` header documents it. C++ `Rx2Rasters(rx2)` pairs each raster
  (`0x00020003`) with the base resource (`0x00010031`) listed just before it and returns a `Layout` per raster
  (size 0 when the format cannot be redrawn); `Rx2Raster(rx2, index)` returns one.

## 2. Where changed files go: the overlay trees

The guest opens files through `nhllegacy::LooseTreeDevice` (`shared/filesystem/loose_tree_device.cpp`, `.h`), a read-only device
over `<game>/_compiled`. `LooseTreeDevice::overlay_roots()` returns **generated, then the player mods (`<game>/mods`, [mods](../game/mods.md)), then `_mods`**; the first root that
has a file of the same relative path (case-insensitive) wins over `_compiled`:

| Root | Path | Written by | Lifetime |
|---|---|---|---|
| generated | `<cache_root>/generated` (`OnPostSetup` in `shared/app/nhllegacy_app.h`, `SetGeneratedRoot`) | C++ at every launch (`branding::PrepareAssets`) | deleted and rebuilt when the inputs stamp changes |
| player mods | `<game>/mods/<name>[/files]` (`nhl::mods::FileRoots()`, [mods](../game/mods.md)) | the player | persistent; `Source()` reads them first |
| `_mods` | `<game>/_mods` (`mods_root()` = sibling of `_compiled`) | Python tools (`roster_default.py`, `ui_patch.py`, `art_x360.py`, `looks_x360.py`, `music_pack.py`), launcher packs, and `shared/frontend/modern_team_assets.cpp` (writes `t9000N.big` / `r9000N.big`) | persistent; the launcher removes pack files it wrote |
| `_compiled` | `<game>/_compiled` (the extracted game) | never written | - |

Rules in `LooseTreeEntry::Populate`: a file only an overlay has (a new player's photo) is **added** to the tree
(`AddOverlayOnly`); an **empty** replacement file (0 bytes) is ignored with a warning and the game's own file is used
(a failed write once crashed the game at every start via `_mods\db\nhlng.db`); sizes are recorded when the tree
mounts, so generated files must not change after `PrepareAssets` (this is why `WriteNotification` only uses a ranked
answer that is already in). A log line `[mods] <path>: N files replace the game's, M added` is written at mount.
The tree is files-by-file so one overlay file never hides the rest of its folder (a scratch-cache folder used to,
see the comment in `OnPostSetup`).

Dynamic serving on top of the tree (open-time, not on disk): `spectate_ui::ServeAsset` answers
`fe\ion\game\rinkside\rs*.big` opens (section 5), and `.rx2` arena textures under `rendering\stadium|jumbotron|
icesurface|puck|banner` are served redrawn through `branding::PatchArenaTextures`; during an EASHL 3 on 3 game
`rendering\icesurface\` decals in `kOutdoorIceDecals` go through `branding::OntoOutdoorIce` first.

Composition: C++ patches read their input with `Source(root, rel)`, which returns `_mods/<rel>` when it exists, else
`_compiled/<rel>`. So a generated patch is applied **on top of** a Python-patched `_mods` copy of the same archive
(for example `zoneonlinemain.big` gets `ui_patch.patch_zone_online_main` from `_mods`, then
`WithWatchRequests` from C++). The exceptions: `WithoutAutosaveNotice` reads `root / save_load` (the `_compiled` file
only, ignores `_mods`), and `WithRankCard` and the two scorebugs read the generated copy of the logo pass when it
exists.

## 3. `tools/content/ui_patch.py`: the menu patches (Python, shipped in the roster pack)

Purpose: rewrite APT bytecode in specific `fe/ion` archives so the menus match what RinkSide's servers offer. Output
goes to `<game>/_mods/<same relative path>`, so `tools/content/roster_pack.py` ships it (only the changed bytes, see 7). The
input is always the player's own `_compiled` copy; every patch checks its target bytes occur **exactly once** and raises
`ValueError("... (unexpected game version?)")` otherwise, so a wrong game version is rejected instead of corrupting.

Run: `python tools/content/ui_patch.py --game "<...>/NHL Legacy/game"` (`main`: for every row of `PATCHES` reads
`_compiled/<path>`, writes `_mods/<path>`; then copies `MATCHMAKING_ICON` and `roster_pack.KIT_CARD_PICTURES`
files). `tools/content/roster_default.py main` also runs every `PATCHES` row at its end but **not** the picture copies, and
`tools/content/test_ui_patch_community.py --game ...` runs every patch in memory plus `check_matchmaking` (prints `PASS`).

### 3.1 How a bytecode patch is written (conventions used by every function)

- Patterns are `bytes.fromhex("...")` of the original code; replacement has the **same length**. Spare bytes are
  `no_op(n)` = `push 0, pop` pairs (`59 17`, odd length starts with `B5 00 17`). `no_op` rejects length 1.
- Operands: `push_reg(n)` = `B9 n`; `push_const(i)` = `A3 hi lo`; `push_byte(v)` = `B5 v`; `assemble(items, base)`
  builds code from a list of raw bytes and `("if"|"jump", label)`, `("store", reg)` (store + pop), `("label", name)`,
  aligning branch and register operands to 4 in absolute position (`base` = offset of the code in the script).
- Constants: code reaches strings through the block's `ConstantPool` slots. `const_string(const, i)` reads record `i`
  of the constant file; `set_string(const, i, text)` appends a new string and repoints record `i` to it;
  `add_string(const, text)` appends a record (each later string moves 8 bytes; returns `(file, new index)`); in
  `onlinehelpers` the script constant index + `HELPERS_CONST_SHIFT` (6) = constant-file item. Where a new name is
  needed and the pool has no slot for it, the patch **reuses a slot of a trace-only string** (examples: slot
  `0x39` becomes `GetUserCount`, `CL_POOL + 0x27` becomes `IsSelectPlayNowOnBoot`).
- Function bodies are replaced in place: locate the `DefineFunction2` header (`push "<name>", 8E`), check register count
  (`script[header + 9]`), body size (`header + 16`) and the `12 34 56 78` marker before the body (`body = header + 28`),
  assemble, check it fits, pad the rest with `no_op`.
- Early-out idioms: `74 3E` = `return false`, `73 3E` = `return true`, `76 3E` = `return undefined`.
  Turning a test into a constant: change `push true, Equals2, Not, If` by swapping the pushed literal / adding `pop`
  (see `SIDE_SELECT_RANKED_INVITES`, `SIDE_SELECT_POSITION_LOCK`, `HUT_TUTORIAL_OFF`).
- The patch functions return `(new archive bytes, number of changes, how)` where `how` is the `replace_entry` result.
- Archive paths below are relative to `_compiled/`.

### 3.2 `PATCHES` (every row, in order)

| # | Archive (constant) | Function | What it changes and why |
|---|---|---|---|
| 1 | `fe/ion/online/screens/matchmaking/matchmakingscreen.big` (`MATCHMAKING`) | `patch_matchmaking` -> `drop_party_tile` | Online Versus carousel keeps only **Ranked Quick Match** and **Play a Friend** (no Custom Match Search, no Invite Xbox Live Party). `numAssets = (PLATFORM == "PS3") ? 3 : 4` is found via `PS3_TEST` + `TILE_COUNTS`; count byte (`out[tiles + 9]`) becomes `MATCHMAKING_TILES = 2`. The friend tile swaps places with custom everywhere in the script: `MATCHMAKING_ORDER` swaps `BUTTON_INDEX_*`, `OPTION_*`, the help text / option name arrays (`_swap_pushes`), `mArrMatchmakingFunctions` and `mArrButtonViews`. Its picture comes from the companion file `MATCHMAKING_ICON` (`match_2.big` is replaced by `match_3.big`). |
| 2 | `fe/ion/game/pods/helpers/onlinehelpers.big` (`ONLINE_HELPERS`) | `patch_online_helpers` -> `three_minute_periods`, `period_block`, `add_string` | Adds a **3 minute** online period length to `ePeriodLength.OPTION_LABELS` / `.OPTIONS` (the search criteria list; the setting itself is native, see `online/client/network/online.cpp`). Two `initArray` blocks are rewritten in place with the label constant `3MIN` (new string, its text is added by `roster_default.menu_texts`) and `3`; spare bytes become `push 0, pop`. Constants `E_PERIOD 0x151`, `LABELS 0x14C`, `OPTIONS 0x14D`, labels `0x157-0x15A`. Also a constant-file edit (entry `"1"`). |
| 3 | `fe/ion/game/menus/mainmenuitems.big` (`MAIN_MENU`) | `patch_main_menu` -> `drop_menu_items`, `root_menu_items` | Removes Play > Online items EA SPORTS Arena and Online Team Play (`DROPPED_MENU_ITEMS`, replaced by no-ops; Team Play sessions are made in Lobby), Community's Player Hub and My Highlights. Root menu becomes **Play, Leaderboards, Lobby, Customize, Featured**: Community (`COMMUNITY_ITEM`) -> Leaderboards (`LEADERBOARDS_ITEM`) and Lobby (`LOBBY_ITEM`, `screenID "$online$"`, `OSDK_LOBBY`, pushed with `arrRootMenu.push(Leaderboards, Lobby)` = `LEADERBOARDS_AND_LOBBY`); Featured items (`FEATURED_ITEMS`: HUT, rivalry, Be a Pro, Classic) become `NEW_FEATURED_ITEMS`: Online Versus Play, EA SPORTS Hockey League (`buildEASHLMenu()`), Hockey Ultimate Team (`HUT_ITEM`), GM Connected (`TXT_UNICORN_MODE`, `subMenu: arrMudMenu`). Live The Life and NHL 94 stay in Play. Errors if the Lobby code does not fit the freed bytes. |
| 4 | `fe/ion/game/menus/cards/futmenuitems.big` (`FUT_MENU`) | `patch_fut_menu` | Hockey Ultimate Team without Team of the Week (`DROPPED_FUT_ITEMS` -> no-ops; no server runs it). Packs up to 0.33.12 also dropped Trading, Stats and Play's Tournaments while HUT was a sandbox; the server has the real economy since 2026-11-27 and the auction house since 2026-12-19, so those are back. `redeem_on_menu`: `OnShowMenuCallback`'s last call (`gESPNTicker.showHelp()`) becomes `ModifyItemsForDemo()`, a function only a demo ran (its delete is a no-op now), whose 196-byte body is rewritten: `showHelp()`, then `if (_global.gRedeemCoins && ION_Scenario.IsScenarioRewardsAvailable()) { gRedeemCoins = false; _GrantPuckRewards() }`, what Extras > Redeem Coin Reward runs. |
| 4b | `fe/ion/game/screens/puckrewards/puckredemptionscreen.big` (`PUCK_REDEMPTION`) | `patch_puck_redemption` | The main menu's Redeem Coins (X) only opened HUT and left the coins in the save. `OnUpdateRostersSuccess`'s trace becomes `_global.gRedeemCoins = true`, before `gEnterCardsMode()`; row 4 redeems when HUT's menu first shows. Its text (`TXT_REDEEM_BLURB`) is in `roster_default.py` `RENAMED_TEXTS`. Test: `tools/e2e/hut_redeem_coins.ps1`. |
| 5 | `fe/ion/game/screens/playnow/01_selectteams08.big` (`HUT_SELECT_TEAMS`) | `patch_hut_select_teams` | HUT Select Jerseys shows each club jersey card's own name: `if (!isHut) skip the HUT label` becomes `if (true) skip` (`HUT_JERSEY_LABEL`), because `ION_Card.GetHutJerseyLabel` names only the squad's kit ids. |
| 6 | `fe/ion/game/screens/cards/gamehub.big` (`HUT_HUB`) | `patch_hut_hub` | HUT hub without the "Getting Started" overlay (it lists the dropped items): `_InitTutorial`'s condition becomes `pop; jump` to the hide (`HUT_TUTORIAL_OFF`). |
| 7 | `fe/ion/game/screens/cards/cardshop/sa1_stickeralbum.big` (`HUT_COLLECTION`) | `patch_hut_collection` | HUT My Collection with a PWHL tab: `initData` lists `ION_League.GetIDs(FILTER_SHIPPED)` (no league 16); the dead `r4 = undefined` after it becomes `ids.push(16)` (`HUT_PWHL_TAB`, same length). The tab's teams and name come from the client (`favorite_team_probe.cpp`). |
| 8 | `fe/ion/game/screens/online/clubs/clubcampusmenu.big` (`CLUB_CAMPUS_MENU`) | `patch_club_campus_menu` -> `club_lobby` | EASHL hub loses Around the League's League History (no data) and Club Info's Recent Games (on the website) (`DROPPED_CLUB_ITEMS`). Around the League keeps Player Rankings, Club Rankings and Search Club (left out until 2026-12-23). **Drop-In Game becomes Lobby**: constant `TXT_EASHL_RANKED_QUICKMATCH` (index `CLUB_DROP_IN_NAME 0x2F`) now holds `OSDK_LOBBY`; the callback's `QuickMatch().Search(...)` (`CLUB_DROP_IN_SEARCH`) becomes `_global.gLoadRoomListCb({selectedFilterId: "default"})`. Strings come from constants only the old search used (`CLUB_LOBBY_STRINGS`: `QuickMatch`, `ONLINE_SIDESELECT`, `MatchmakingScreenCustomization` repurposed). Edits scripts and constants. |
| 9 | `fe/ion/game/screens/online/gamesetup/otp/nhlsideselectscreen.big` (`SIDE_SELECT`) | `patch_side_select` (7 functions below; it reports 8 changes) | Team Play / EASHL Drop-In side select. See 3.3. |
| 10 | `fe/ion/game/custom/customlibrary.big` (`CUSTOM_LIBRARY`) | `patch_custom_library` | Team Play sessions can start with nobody on a team (`no_minimum_users`: `GetMinUsersPerGroup` returns 0 for both classes, `MIN_USERS_PER_GROUP`, constants `MIN_USERS_IS_RANKED`); `teams_ready_without_players` (same patch as the side select; the game runs this library's copy of `NHLRankedOTPArbitrator`); **EASHL 3 on 3 positions** (`three_on_three_positions`, see 3.3); **club matches' Format row** (`club_format_options`, see 3.3). |
| 11 | `fe/ion/online/screens/clubs/clubdressroomscreen.big` (`CLUB_DRESSING_ROOM`) | `patch_club_dressing_room` -> `club_format_room` | The club dressing room shares the captain's 5 vs 5 / 3 vs 3 choice with its members, shows " - 3 vs 3" beside the game type and searches in 3 vs 3 only with a lineup it allows. See 3.3. |
| 12 | `fe/ion/online/screens/stats/leaderboardscreen.big` (`LEADERBOARD`) | `patch_leaderboard` | Leaderboard rows only show the players: `LEADERBOARD_INPUTS` makes `input == INPUTCODE.SELECT` / `R3` compare with a member INPUTCODE lacks (never true), `IsAPUActionEnabled` returns false first, `GetHelpItems` skips "Access My Player Hub". |
| 13 | `fe/ion/online/components/framework.big` (`COMPONENTS`) | `patch_row_popup` | Spreadsheet rows: `ROW_POPUP` (`gEaso.gAPU.show(key)`) becomes no-ops, so a row opens nothing when pressed. |
| 14 | `fe/ion/online/components/stats/leaderboardcomponent.big` (`LEADERBOARD_COMPONENT`) | `patch_row_popup` | Same for the leaderboard's own copy. |
| 15 | `fe/ion/ion/component/branded/carousel.big` (`CAROUSEL`) | `patch_carousel` -> `two_item_carousel`, `carousel_alphas` | `_SetAlphaArraysValues` (200-byte body, registers 0/1) rewritten so a **2-item carousel** shows both items side by side (alpha 100 / 75); 1, 3-4, 5-6, 7+ items keep their alphas (the original compared 1..6 with `===`, 0 fell to the 7+ alphas). |
| 16 | `fe/ion/online/screens/rooms/roomlistscreen.big` (`ROOM_LIST`) | `patch_room_list` | EASHL > Lobby room list: carousel arrows moved off screen (`SetArrowVerticalPosition(-10000)` via `ROOM_LIST_ARROW_ARG` / `_CALL` / `_OFFSCREEN`), view picture widened to the band (`ROOM_LIST_SIZES` -> `ROOM_LIST_SIZES_WIDE`: panel 250 -> 960 wide, picture 199 x 160 -> 920 x 200; the picture is `tools/content/lobby_picture.py`'s output, drawn at 1472 x 320). |
| 17 | `fe/ion/external/ion_online/main/zoneonlinemain.big` (`ZONE_ONLINE_MAIN`) | `patch_zone_online_main` -> `player_hub_off`, `returning_first` | **No Player Hub anywhere**: `PlayerHubModule.IsPlayerHubEnabled` returns false, `Show` returns at once, `registerActions` no longer registers `OSDK_AP_VIEW_HUB`, `HandleInput` / `AddHint` / `SetTickerHint` return first (R3 left to the screen, no "Access My Player Hub" hint). |
| 18 | `fe/ion/external/ion_online/screens/online/lobby/room.big` (`ROOM`) | `patch_room` -> `room_format_label`, `room_controller` | A lobby room's member rows: `custom_SetUserRowAtributes`' controller block (238 bytes from `ROOM_CONTROLLER_START` to `ROOM_CONTROLLER_END`) rewritten in place without its traces. A member in a Team Play game gets the game's format beside the controller icon, in the row's skill text field `txtSkillLevel` (hidden in the lobby's rooms). The text is the room game list entry's `band` attribute, `3v3` or `5v5`, added by the Blaze server (`GameManager.ListedAttributes`). The function can only name strings in its frame's 267-entry constant pool, which has no `title` or `gameMode`; `band` (a clip name) is one it has. Rig: `tools/e2e/room_format_label.ps1`. |

(Rows 13 and 14 use the same function on different archives. `PATCHES` has 19 rows (4b is one); the order matters only for
`replace_entry` independence, each row reads its own `_compiled` file.)

Also written by `main` (not in `PATCHES`): `MATCHMAKING_ICON` (a file copy for the Play a Friend tile picture) and
`roster_pack.KIT_CARD_PICTURES` (HUT jersey card pictures `jerseys/0.big` and `1.big` = copies of `customhome.big`
/ `customaway.big`; the game has neither and My Collection waited for them forever).

### 3.3 Side select, custom library and carousel details

`patch_side_select` (`SIDE_SELECT`) applies, in order, these eight functions (`auto_ready_team` counts as two changes, so the patch reports 9) to entry `"0"` (and `"1"` for constants):

1. `auto_ready_team`: the first statement of `OnTimerUpdate` (a `_Trace` call, `SIDE_SELECT_TRACE`) becomes
   `this.OnUpdateHeadset(secondsRemaining)`; `OnUpdateHeadset` (Xbox voice headset callback, never called on RinkSide;
   400-byte body, 9 registers) becomes the **auto-ready**: with 5 seconds or less to go a captain whose team is not ready
   calls `NHLOTPGroup.RequestReadyTeam_Async()` (otherwise the match starts with a team unready and everyone is
   disconnected while loading). Body from `side_select_auto_ready()`, size checks `SIDE_SELECT_HEADSET_SIZE` /
   `_REGS` / `_NAME 0x29B`. GM Connected games (`mIsMudGame`) are left alone.
2. `invites_in_ranked` (`SIDE_SELECT_RANKED_INVITES`): `_CanInviteUsers` no longer refuses ranked sessions (lobby
   sessions with OTP Club Rules are "ranked" and must invite friends).
3. `teams_ready_without_players` (`TEAMS_READY_BODY`, `TEAMS_READY_SIZE` 148, slot `0x39`, pool 60):
   `_IsTeamsReady` counts a team nobody is on as ready (all-players-vs-CPU games could never start).
4. `always_position_lock` (`SIDE_SELECT_POSITION_LOCK`): unranked Team Play always goes to Position Lock, never Starting Lineups.
5. `always_clear_left_row` (`SIDE_SELECT_ROW_CLEAR_TEST` -> no-ops): `_RowNavigation` always empties the row the cursor leaves
   (3 on 3 left the same player in two rows).
6. `first_allowed_free_row` (`SIDE_SELECT_FREE_ROW_*`, size `0x83`): `GetNextFreePositionIdx` returns the first empty row
   the group also says is available (`IsPositionAvailable`).
7. `crossed_out_rows` (`SIDE_SELECT_ROW_LABEL`, `SIDE_SELECT_CROSS_SLOT 0x266`, pool 732): positions nobody may take
   in a 3 on 3 lobby show "  x" (U+00D7) and are dimmed (`_alpha` 35); the cross string reuses the constant
   `" / mHaveMinPracticeUsersInSession: "` (`set_string`).
8. `solo_practice`: see "Club practice with one player" below.

`patch_custom_library`: `three_on_three_positions` rewrites `IsPositionAvailableByCache` (region at file offset
`0x14DD8`, `CL_POSITIONS`, constant pool base `CL_POOL 3648`): NHLOTPUser positions are C 0, RW 1, LW 2, RD 3, LD 4, G 5;
when the native `ION_GameSetup.IsSelectPlayNowOnBoot()` answers "3 on 3 session" (host side `online/client/match/three_on_three.cpp`,
see `documentation/online/eashl-3v3.md`) a wing is taken together with the other wing and a D with the other D
(`other = ((position + 1) ^ 1) - 1`, C keeping its own: the formula would give it -1, POSITION_NONE), so a side has
C, one D (LD or RD) and one wing. Until 2026-12 RD was always refused (`position ^ 3`, LD the only D). The stack is balanced on every return (an earlier
unbalanced `return false` made the side select read a taken position as free). This patch is menu-flow logic
(front end), but the positions come from the same data the host validates; the host side that enforces the format
lives in `online/client/`.

Club matches, 5 on 5 or 3 on 3 (`CLUB_DRESSING_ROOM`; both scripts are assembled by name with `ClubCode`, which looks
each name up in the function's own constant pool and checks the CRC-32 of the bytes it replaces):

- Custom library, `game.custom.OnlineClubsStrategy`: `GetDressRoomCaptainOptionsParams` (body `0x5CE8`) and
  `SubmitDressRoomCaptainOptionsParams` (`0x5EB8`) rewritten in place with a third row, Format (`TXT_SKATERS`), after
  goalie and club size. The popup (`dressroompopup.big`) shows any number of rows. Club practice still has none.
- The setting is `ION_OnlineSession.Set/GetClubMatchupSetting(club game type, 100[, true = 3 on 3])`: 100 is an id the
  game does not have, answered by `online/client/lobby/club_format.cpp`.
- Dressing room: the room's group setting `formation` (`SetFormation_Async` / `GetFormation`, 0 or 1), which hockey never
  used, carries the choice. `OnCaptainOptionsSubmit` sends it; `_InitFormationDropDown` (never called, its body is new) sets
  this copy's setting from it and writes the game type's text, called on entering the room (`OnSetArbitratorReadySuccess`),
  when the setting changes (`OnSettingChanged`) and from `_UpdateGameTypeText`. So a member who becomes captain keeps the format.
  The Format row's values are the numbers 0 and 1: `ToNumber` of a boolean is `undefined` here, which cleared the setting.
- `_IsThereEnoughPlayersToProceed` rewritten without its traces. `_StartQuickMatch` calls it with 0 for
  `receivedGameSuccess` (others pass a bool or nothing), which adds the 3 on 3 lineup check: with a dressing room position
  C 1, RW 2, LW 3, RD 4, LD 5, G 6, nobody's `position ^ 1` may be taken. Both wings or both D shows
  `TXT_CLUBS_3V3_LINEUP` and no search starts; what passes is C, one D, one wing and G, 4 at most.
- Challenges (a named club) and practice never check it and stay 5 on 5.

Club practice with one player: the game had three minimums of 2.

- Dressing room, Start Practice: `OnlineClubsStrategy.GetPracticeTypeMinPlayers`, the custom library's table for n vs n
  and 6 vs 6 (`one_player_practice`, `SOLO_PRACTICE_MIN_PLAYERS`, now 1 and 1).
- Side select: `NHLSideSelectScreen.MIN_USERS_FOR_PRACTICE` (now 1): with fewer it left the session after 3 s ("Clubs
  practice session does not meet the minimum number of users, killing session").
- The arbitrator: `NHLOTPSession.MIN_TOTAL_USERS_IN_GROUP`, 2: with fewer a ready player is ignored. Unranked Team Play
  has the same class, so the side select sets it on entry (`SIDE_SELECT_PRACTICE_ENTRY`, over four traces): 1 when
  `mIsClubPractice`, else 2.

The server's part is in [blaze.md](../servers/blaze.md) (Practice alone).

Carousel: `CAROUSEL_ALPHA_HEADER` / `_BODY_START` / `_SIZE` locate `_SetAlphaArraysValues`; `carousel_alphas()` returns the
assembly list shown in the module comment (`n < 2`, `n < 3`, `n < 5`, `n < 7` branches).

### 3.4 Gotchas

- Every pattern is tied to one game build: a different `_compiled` file fails with `unexpected game version?`.
- `ui_patch.py` imports `roster_pack` (for `KIT_CARD_PICTURES`), and `art_x360.py` imports `ui_patch` helpers
  (`big_entries`, `big_replace`, `refpack_decode`): keep these dependency directions.
- Strings you add must exist in the text DBs: `3MIN` (menu_texts), `OSDK_LOBBY` is a game key; the Ejections, Skaters
  and RS_* keys are added by `roster_default.write_names` (section 4).
- The patches run on the player-side files only through the pack: a dev changing `ui_patch.py` must re-run
  `roster_default.py` / `ui_patch.py` and republish (`tools/deploy/publish_rosters.ps1`) for players to get it.

## 4. Text (localisation) edits

### 4.1 `tools/content/spectate_texts.py`

`TEXTS` is the dict of **RS_ keys** added to every text DB (English text for every language): game-browser status
(`RS_GB_LIVE`, `RS_GB_LIVE_WATCHING` with `<0>` placeholder, `RS_SPECTATE`), scorebug tag (`RS_SPECTATING`, `RS_SPEC_LIVE`,
`RS_SPEC_CATCHUP`, `RS_SPEC_LEGEND`), spectator pause menu (`RS_CAMERA`, `RS_CAM_BROADCAST`, `RS_CAM_PUCK`,
`RS_CAM_PLAYER`, `RS_NEXT_PLAYER`, `RS_PREV_PLAYER`, `RS_STOP_SPECTATING`, `RS_STOP_SPECTATING_CONFIRM`), the player's
pause menu (`RS_N_WATCHING`, Forfeit `RS_FORFEIT` and its confirm `RS_FORFEIT_CONFIRM`) and the blue/green
refusal text `RS_VERSION_OUT_OF_SYNC` (used by `online/client/network/version_refusal.cpp`).
`spectate_texts(text)` adds the keys that are missing and encodable (`all(c in codes for c in (key + value).encode())`) and
returns how many it added. Test: `cd tools; python -m unittest test_spectate_texts` (uses a `FakeLoc`).

**To add a new RS_ text:** add it to `TEXTS`; reference it in an Apt script as `ltxt("RS_...")` (see
`online/client/spectating/spectate_ui_assets.inc`); rerun `roster_default.py` (it rewrites `_mods/fe/loc/nhl_*.db`) so the keys reach the
databases; add it to `kRsTexts` (`online/client/network/rs_texts.h`, compared by the test above) too: a key an install's
text file lacks (an older pack, a server that serves none, a language that cannot encode it) shows that English instead of
the bare key (`version_refusal.cpp`, hook on `LocalizeString`; log `[texts] <key> is not in this install's text files`).
Keys already present in the DB are not overwritten.

### 4.2 `tools/content/roster_default.py` text functions (called from `write_names`)

`write_names(game, names)` loads each `_compiled/fe/loc/nhl_*.db`, applies every function below, refuses to write a
file where a text exceeds the game's buffer (`text.over_limit(limits)`) or needs an unencodable byte, writes
`_mods/fe/loc/<name>` with `build_in_place` (keeps the original compressed strings where they are and appends only
new or changed ones, so the roster pack carries only the new text), and re-reads it to verify. Functions:

| Function | What it edits |
|---|---|
| `loc.apply_names(text, names)` (Puck Peak) | team names from the roster (Utah Mammoth in Arizona's slot, ...) |
| `overtime_texts` | `4 on 4` -> `3 on 3` in the overtime keys `OVERTIME_KEYS` (the game plays 3 on 3 overtime, `shared/gameplay/overtime.cpp`); `FOUR_ON_FOUR` regex covers every language's "4 on 4" form |
| `menu_texts` | `3MIN` (copy of `5MIN` with `5` -> `3`) and the `EJECTION_TEXTS` (`TXT_EJECTIONS`, `TXT_SKATERS` "Format", `TXT_SKATERS_5/3`, help texts, `TXT_CLUBS_SKATERS_HELP`, `TXT_CLUBS_3V3_LINEUP`; English everywhere) for Create Game Session and the club dressing room (`online/client/lobby/session_settings.cpp`, `three_on_three.cpp`) |
| `spectate_texts` | the RS_ keys above |
| `queue_counts` | `OSDK_TOT_PLAYERS_ONLINE99`, `_INGAME99`, `OSDK_TOT_PLAYERS_SEARCHING` become a single space (an **empty** text crashed Online Versus: jump to `0x6161206C`, 2026-10-28) |
| `invite_footer_texts` | `OSDK_USER_LIST` ("LS List members") shows the language's `OSDK_INVITE_FRIENDS` (the left stick opens RinkSide's invite list, `shared/input/input_block.cpp`) |
| `rinkside_texts(text, rinkside_keys(english))` | "EA servers / signed in to EA" style texts say RinkSide instead of EA (regexes `EA_SERVER_TEXT`, `BARE_EA`, ...; `EA SPORTS`, `EA(R)`, `EA Access`, TOS / account keys stay) |
| `server_error_texts` | each `TXT_MUD_SERVER_ERROR_*` (sub_8316D6B8 shows one for GM Connected) gets ` (error: sign-in|reply|request|connection|cache)` |
| `renamed_texts` | `RENAMED_TEXTS`: Create Game Session's OTP Club Rules row (`TXT_OTP_CLUB_RULES_HEADER`) reads "Use EASHL Player" (English everywhere); the setting, its values and its help text are unchanged. The Redeem Coins screen's text (`TXT_REDEEM_BLURB`) says the button redeems, not to look in Extras |

## 5. C++ asset generation at launch: `shared/frontend/branding_assets.cpp` (+ `.inc` files)

Headers: `shared/frontend/branding.h` (`StartWelcomeFetch`, `PrepareAssets`, `PatchArenaTextures`, `OntoOutdoorIce`),
`online/client/spectating/spectate_ui_assets.h` (`SpectateState`, `PrepareSpectateAssets`, `SpectateStateMovie`).
`branding_assets.cpp` is 2500+ lines; the two `.inc` files are `#include`d inside its anonymous namespace
(`spectate_ui_assets.inc`, `menu_speed_assets.inc`, `coop_versus_assets.inc`, `hut_collection_assets.inc`, `hut_lineup_assets.inc`) and share its helpers.

### 5.1 Entry points and call order

`nhllegacy_app.h` `OnPreSetup` calls `branding::StartWelcomeFetch()` (reads `NHL_PROFILE_NAME`, starts a thread running
`name_tags::LastRankedMessage(user)`; the answer is only used if ready when the notification is written).
`OnPostSetup` calls `nhl::modern::PrepareAssets(loose_root, game_data_root()/"_mods")` and then
`nhl::branding::PrepareAssets(loose_root, <cache_root>/generated)`.

`PrepareAssets(root = _compiled, cache = generated)`:

1. Stamp check (`InputsStamp`): a text file `<generated>.inputs` lists the dev switches, this exe's size and write time and
   every input and output file with size and write time. If the stamp matches, the generated files are reused
   (`[branding] generated files reused (inputs unchanged)`, about 2 s saved); else the folder is deleted and `Generate`
   runs (all reads through `Read` / `Source` and writes through `Write` are recorded in `g_inputs`); the stamp is
   written only if everything succeeded (`complete`).
2. `WriteNotification` (always, after the stamp logic): `fe/ion/game/components/nhl_proshopnotification.big` with
   `WithWelcomeMessage`: text "Welcome to RinkSide!" or the last ranked line (promotion / rating change).
3. `LoadSpectateStateBase` (keeps `onlinepauselimited.big` for the state movies).
4. `NHL_BRANDING_DUMP=<dir>`: writes every arena `.rx2` under `rendering/stadium|jumbotron|icesurface|puck|banner` redrawn
   to `<dir>` for inspection.

`Generate(root, cache)` order (each step has its own try/catch; a failure logs a warning and keeps the stock file. Title, boot movie, logo pass,
rank card, team select and autosave failures also make `complete` false so no stamp is written; `PrepareSpectateAssets` and
`PrepareMenuSpeedAssets` catch their own errors and never affect `complete`): title overlays -> boot movie -> `RedrawMenuLogos` (all `kSlots`) -> `PrepareSpectateAssets` ->
`PrepareMenuSpeedAssets` -> `PrepareCoopVersusAssets` (customlibrary + framework, catches its own errors) -> `PrepareHutGearAssets` (sa1_stickeralbum; cardsmain + hutlineupsscreen, catches its own errors) -> `WriteRankIcons` + `WithRankCard` -> `WriteMarkMovie` + `WithWelcomeScreen` -> team select -> autosave notice. The spectate and
menu-speed steps run after the logo pass because the scorebugs' emblems were redrawn into generated copies.

### 5.2 Shared building blocks

`Word` / `Store` (big endian read / write), `Read`, `Source` (the `_mods`-first loader), `Write` (temp file +
`MoveFileEx`, recorded as an input), `Unpack` / `Pack`, `Entry` + `Parse` / `Repack` (BIGF), `Resource(id)` (RCDATA from the
exe), `Tiled`, `Asm` (APT assembler: labels, aligned `Branch` / `Store`, `Finish(size)` pads with `17`, throws
`team-select user display does not fit` if too big), `PushAsm` (Apt 1:8 variant with `Literal` records `Undef`, `Reg`,
`Bool`, `Int`, `Str`), `Art` (WIC decode of an embedded PNG: clears the faint haze alpha <= 24, trims transparent margin,
`Draw(w, h, white)` Fant scaler), `Image`, `Layout`, `Slot`, `ArenaSlot`.

Embedded art (`shared/assets/branding/branding.rc.in`, RCDATA ids): `10202` `secondary.bc3` (256-row BC3 for
`pressstartlogo.big`), `10203` `rinkside-logo.png` (**kEmblem**), `10204` `rinkside-wordmark.png` (**kWordmark**),
`10205` `rinkside-title.png` (**kTitle**), `10206-10210` rank badges (`rookie`, `prospect`, `starter`, `all-star`,
`hall-of-fame`), `10211` `rinkside-mark.png`, `10212-10214` Archivo fonts. `ArtId` indices into `Art(10203 + i)`.
`tools/content/make_branding_wordmark.py` regenerates `rinkside-wordmark.png` from the logo and title PNGs (stdlib only).

### 5.3 Per-step functions

| Function | Archive(s) | What it does |
|---|---|---|
| `WithTitle` + `Replace` + `WithoutCopyright` | `fe/ion/game/screens/bootflow/03_pressstart.big`, `fe/ion/artassets/pressstart/pressstartlogo.big` | PRESS START title texture (entry 4, DXT5 512x512) rebuilt at 1024x1024 from full-size art, fill scale / offset doubled, art centred at 238 across (not 256) and 163 down; the EA copyright binding (`TitleScreen_Copyright`) is blanked in entry `"1"`. `Replace(original, blocks, "2", 256)` swaps the secondary logo with embedded BC3 blocks. |
| `WithInvisibleBootMovie` | `fe/ion/external/ion_sports07/fw/main.big` (+ `fe/movies/ntsc/ealogo.vp6` replaced by `replaywipe.vp6`) | The EA logo movie step stays (menu music only starts once a movie has played) but plays the silent replay wipe at `_alpha 0` instead of `_visible = true` (`Handle_AdvanceBootflowScreen`; byte `found[13..14]` change `_visible, true` to `_alpha, 0`). |
| `RedrawMenuLogos` + `kSlots` | 102 slots (many are spin frames of one roundel) over title, tickers, pause menu header, matchup panel, scorebug overlays `overlay_0/1/17/23/24/27/28/29/33`, loading screens, leaderboard player card, EASHL logos, boot splash `rendering/boot/texlib_*.rx2`, save icon | Per slot (`Slot`: archive, entry, `ArtId`, `Fit`, `white`, `clip`, `area`, `fill`, `grow`, `lossless`) the EA art is erased and RinkSide art drawn into the same footprint, mips rebuilt (`Redraw` -> `Paint` -> `Encode` / `EncodeMips`). `Fit` modes: `kStretch`, `kContain`, `kPanel`, `kBackdrop`, `kTile`, `kErase`, `kClear`, `kPlain`, `kDisc`, `kBareDisc`, `kSplash` (boot splash rebuilt at double size via `Splash`). A failing archive is skipped (`[branding] <name> kept`). |
| `PatchArenaTextures(rx2, *redrawn)` + `kArenaSlots`, `kBoardStrips`, `kBoardLogoTiles` | arena `.rx2` served at open time | Each raster is matched by **FNV-1a hash of its texels** (`Fnv1a`, base level + mips); matching `ArenaSlot`s (`Tile`, `Erase`, `Backdrop`, `Disc`, `Badge`, `Clear`, `Contain` constructors) redraw EA logos; dasher-board ad strips (512x2048, 16 ads of 128 rows) cleared to `kBoardWhite 0xE6E6E4` with the wordmark on tiles 0 and 8; sponsor ads on the ice cleared (`ice_hotspot_*`). Returns `nullptr` for files with none (served from disk). Hash and comment of each slot name the first file holding it. |
| `OntoOutdoorIce(rx2)` | ice decals while a 3 on 3 game is on | Every texel made opaque, blended over ice white (231, 233, 231). |
| `WriteRankIcons` (+ `LogoMovie`) | `fe/ion/artassets/ranks/<rank>.big` (new files) | Team logo template `teamlogos/t0.big` entry `"2"` (256x256 ARGB) with the rank badge PNG as picture; `unranked` uses the emblem. |
| `WriteMarkMovie` | `fe/ion/artassets/rinkside/mark.big` (new file, `loadMovie("artAssets/rinkside/mark.swf")`) | `LogoMovie` with the RinkSide mark (`rinkside-mark.png`, resource 10211). |
| `WithWelcomeScreen` (`shared/frontend/welcome_screen_assets.inc`) | `fe/ion/online/screens/login/welcomebackscreen.big` (the "Welcome to RinkSide" screen after signing in online) | Appended block (marker `rsWelcomePatched`) on `online.screens.login.WelcomeBackScreen.prototype`: `_InitializeButtons` adds Continue only (stock also added "update e-mail / password", which the server leaves unlabelled: an invisible button) and keeps `SetWrapping(true)` (without it DOWN leaves the one button and A does nothing); `_InitializeDescription` loads the mark into the left of the text box (scale 69 %, centred) and moves the text right of it in white, centred vertically; `_InitializeTextFields` blanks the e-mail fields and builds rows under the box with `createTextField` (clip `rsRows`): a keyword in `kHudFont` 18, ice blue `0x4CC3FF` with a `GlowFilter`, then white text in the box's own `getTextFormat()`. Rows: `DISCORD` + the link from the text's ` Join us on Discord: ` sentence (the box text leaves it out; no row without it), then `kWelcomeRows`: `REPORT ISSUE` (launcher bug report) and `SPREAD THE WORD` (support the project). No `htmlText` in any game movie (one colour per field, so each glowing word is its own field); glow works on text fields but drew nothing on the loaded mark's clip. Rig: `menu_online_bench.ps1 -AtWelcome`. |
| `WithRankCard` | `fe/ion/game/custom/leaderboardsummarycard/leaderboardplayercard.big` | `_loadUserAttributes` rewritten to read the Blaze StatsComponent cells **by column order** (`# Player Status Rank Elo W L GP`): gamertag, record W-L, rank "All-Star (#2)", Elo (labelled "Points:" when under 100: Hockey Ultimate Team's season points, whose board has its columns in the same places), games played; the rank badge swf `artAssets/ranks/<rank>.swf` is loaded into a clip bottom right (`kBadgeX 40`, `kBadgeY 72`, `kBadgeScale 38`). |
| `WithOtpPlayerCard` | `fe/ion/game/custom/playermodule/playermodulecomponent.big` | The online player card (Team Play lobby header, its selected player, View Sessions): in `_Initialize` the `ltxt()` calls on `TXT_ONLINE_VS_LVL` and `OSDK_CLUBS_COL_RANK` become no-ops (push 0, pop) and those two constants (records 0x14, 0x15) are repointed to `LVL` and `PTS`, the labels of the skill level and rank values. The values are the Team Play line, from `online/client/profile/otp_card.cpp`. |
| `WithoutSeasonProgress` | `fe/ion/game/screens/online/proprogressreportscreen.big` | The EASHL post-game progress screen (covered by the overlay's level card, `online/client/profile/level_card.h`): its close callback `mOnCloseComplete = Delegate.Create(this, _AdvanceToSeasonProgress, "::_AdvanceToSeasonProgress")` gets constants #0x15f / #0x15e (`_AdvanceToPauseMenu`) instead of #0x161 / #0x160, so A goes to the post-game menu and the seasons screen (`seasonalplaypostgameprogress.big`, which only ever showed `POPUP_SEASONS_DATA_FAILED`) never loads. Exact 11-byte match or the file stays stock. |
| `WithRankedPlayerNames` + `UserDisplayV8` | `fe/ion/game/screens/online/gamesetup/versus/nhlteamselectscreen.big` (Apt 1:8) | `_UpdateUserDisplay` (`update_size 0x21C`, 81 literal records from record 5468; table must have 7870 records) rewritten so each team panel's `txtUserName` shows the server's label (name and Elo or placement) and the rank / role text colour from the Blaze `RankedPlayerDisplay`. Strings `0xCE`, `0x4E`, `0x11A` renamed `RS_displayName`, `RS_nameColor`, `textColor`. Records are re-linked (`PushAsm::Link`) and later records renumbered. `NHL_BRANDING_SKIP=teamselect` leaves it unpatched. |
| `WithoutAutosaveNotice` | `fe/ion/external/fesaveload/main/saveloadmain.big` | `Handle_DialogBox`: if `text == ltxt("SL_AutoSaveAlwaysOn")` answers as the Okay button does (`ION_SaveLoad.NotifyUserSelection(0, gSLM.GetActiveControllerID())`) without showing it; other dialogs unchanged. Reuses trace-only strings `0x1D` and `0x0F` as `SL_AutoSaveAlwaysOn` and `ltxt`. `NHL_BRANDING_SKIP=autosave` skips. |
| `WithWelcomeMessage` | `fe/ion/game/components/nhl_proshopnotification.big` | `UpdateBanner`'s trace statements become `MESSAGE = <text>; BUTTON_MC = null; TYPE = null` (skipped for Be a Pro). Text appended to the constants (record `0x9B`). |

Most of these functions share one safety pattern: they check named string constants by index (`{index, "name"}` lists)
and unique byte patterns, and throw `std::runtime_error` (logged as warning, stock file kept) if the movie is a different
version.

### 5.4 Spectating movies: `online/client/spectating/spectate_ui_assets.inc` / `.h`

Documented in depth in `documentation/online/spectate-ui.md` (what players see, host link, contract C8 / C9 / C10); this section is the
code map. The `.inc` file's header comment describes the technique: every patch **appends one ActionScript block** to an
`Apt Data:1:7` movie and changes no existing byte except the root frame's item list, wrapping the screen's methods
(old one kept under a new name).

| Symbol | Role |
|---|---|
| `AptFile` | parses entries `"0"`/`"1"`; `Record(s)` (constant record for a string, added if missing), `ScriptFrame()` (last root frame with an Action or InitAction item), `AddAction(frame, at, code, only)` (appends the code and a new copy of the frame's item list with the added Action item), `Aligned`, `Append`, `AppendString`, `Finish` (new records go after the table, every string offset moves, entries repacked) |
| `Script` (extends `Asm`) | block builder: own `ConstantPool`, `S` (push string), `Var`, `Mem`, `Call` / `CallPop`, `CallFn` (the plain `3D` call form), `Reg`, `Int`, `Long`, `Set(reg)`, `Begin(params, registers)` / `End(f)` for `DefineFunction2` (`kFlags 0x129`: preload this and _global, r1 this, r2 _global, params from r3), `Build()` places pool, argument lists and strings after the code |
| `Require(file, names, what)` | throws if the movie lacks a name or already contains the marker `rsSpecPatched` (`kMarker`) |
| `IsLive`, `LoadInto`, `RunOnce`, `ReturnItem`, `FinishScript` | script helpers |
| `WithLiveGames` | `fe/ion/online/screens/matchmaking/gamebrowser.big`: wraps `GameBrowser.prototype` `canJoinSession`, `updateRow` (status "In Progress" / "In Progress - N Watching" from attributes `RSLIVE` == "1" and `RSWCH`), `getCurrentHelpItems` (A reads Spectate), `showTeamLockedPopup` (no side popup when watching) |
| `WithSpectatingTag(original, notice)` | `fe/ion/game/overlays/overlay_0.big` (`notice` true: loads `rshud.swf` and shows the update notice in the scorebug drop-down via `updateClockMessage`) and `overlay_27.big` (`notice` false): a "SPECTATING  LIVE / Catching up..." tag and the legend under the scorebug, refreshing `_global.rsSpec` every second (`setInterval`); `kHudFont` "EA HelveticaNeue Con Bold" |
| `WithSpectatorMenu(original, menu)` | `fe/ion/game/menus/onlinepauselimited.big` (`objOnlineLimitedPauseMenu`) and `offlinepause.big` (`objOfflinePauseMenu`): spectating shows Resume, Camera (Broadcast / Follow Puck / Follow Player, Next / Previous Player while following) and Stop Spectating (confirm popup); players with watchers see a greyed "N Watching" item. The block runs after the stock frame has handed the menu to the engine (`gMenuLoadedCb`), which copies each item's `cbDynamic` result onto it only then, so each appended item is filled from its own `cbDynamic` when pushed; pushed bare, they showed as invisible, selectable rows past Exit whose A hung the game. The menu (`components/menu.big` `MenuDataReady` -> `Show` -> `AddMenu`) also builds its rows there, one per item visible at that moment, and input follows those rows: an item added later had no row (0.33.0: the 2-row online menu drew Resume and Forfeit, and Exit was gone; appended, Forfeit was selectable but never drawn; a second `gMenuLoadedCb` drew 3 rows but DOWN still went to Exit). So `AptFile::RepointPool` points the stock action's pool slot for `gMenuLoadedCb` at `rsNoMenuLoadedCb` (undefined: the stock call does nothing) and the block calls `_global.gMenuLoadedCb(menu)` itself at its end, after adding its items, also when it skips (no menu, or already patched). Commands are sent by loading `rscmd_<cam0|cam1|cam2|next|prev|leave|notice>.swf` |
| `WithWatchRequests` | `fe/ion/external/ion_online/main/zoneonlinemain.big`: a 1 s timer loads `rsstate.swf`; on `go` calls `CustomizationProxy.GetCustomization("online.custom.NPlayerInterface").StartGame()` once; on `pending` shows the wait popup "Joining game session..."; on `failed` "The game session could not be joined. It may have ended." (plain text, no keys: they show without a text pack) |
| `StateMovie(base, state)` | builds `rsstate.big` / `rshud.big` / `rscmd_*.big` on a small menu movie (`onlinepauselimited.big`): one action sets `_global.rsSpec = {on, catching, watchers, cam, pending, failed, go, nid, notice}` (or an inert movie when `state` is null). Fixed size: values are 4-byte pushes and the notice is a NUL padded `kNoticeBytes` (192) record, because the device reports the file-on-disk size to the guest. |
| `SpectateState` (header) | fields `on, catching, pending, failed, go, watchers, camera, notice_id, notice`; compared with `operator==` so the host only rebuilds on change |
| `PrepareSpectateAssets(root, cache)` | writes the six patched movies (`kPatches`) from `Source` (scorebugs from the generated copy, `from_cache`; a cached copy that already holds `kMarker` is skipped), then `rsstate.big`, `rshud.big` and the seven `rscmd_*.big` under `<generated>/fe/ion/game/rinkside/`. `NHL_SPECTATE_UI=0` removes the non-scorebug outputs and serves stock (state movies are still written). Log: `[spectate-ui] <rel> patched` / `left stock: <why>`. |
| `SpectateStateMovie(state)` | called by `online/client/spectating/spectate_ui.cpp` `ServeAsset` at open time of `rinkside\rsstate.big` / `rshud.big` (returns the current state movie; nullptr before `PrepareAssets` ran) |

Host side (not in this doc): `online/client/spectating/spectate_ui.cpp` (`ServeAsset`, `Command`, `Run`, `HudShowsNotices`), the loose-tree call at
`LooseTreeEntry::Open`, and three hooks in `online/client/spectating/spectate_ui.cpp` (`REX_HOOK_RAW(sub_824968A8)`, `sub_82496950`, `sub_824963E8`). Per the comment above them: `sub_824963E8` finds a loaded movie in Apt's by-name list, `sub_824968A8` is
`loadMovie`'s (`sub_82497A98`) loaded-movie lookup and `sub_82496950` its get-or-create. The first two set `t_fresh` while the name (an Apt
string handle in r5) contains `rinkside/rs`; `sub_824963E8` then stores 0 to the out pointer in r3 (not found), so each `loadMovie` of an
`rs*` movie re-opens the file. See
[../online/spectating.md](../online/spectating.md). Front end only, nothing in the sim.

Checks: `python tools/re/check_spectate_assets.py <generated root>` finds the appended block in each patched movie
(`EXPECT` names), disassembles it with `apt_disasm`, fails on unknown opcode / unresolved pool entry / use of `CallNamedFunction`
(`B1`) / missing final `End`. Exit 1 on failure.

### 5.5 Menu speed: `shared/frontend/menu_speed_assets.inc`

Apt runs about 30 frames per second here, so frame counts are wall time. `WithScriptEdits(original, edits)` finds each
`ScriptEdit{from, to}` (equal length, `from` must occur exactly once in entry `"0"` or it throws `script not the expected
version`) and rewrites it. `PrepareMenuSpeedAssets` applies:

| Archive | Edit | Effect |
|---|---|---|
| `fe/ion/main.big` | `BACKGROUND_ANIMATION_PARAMS.speedMove` 30 -> 10 (`B5 1E` -> `B5 0A`) | the background pan on every mode change ran `speed / 2` = 15 frames (~0.5 s), now 5 (~0.17 s) |
| `fe/ion/game/screens/blank.big` | `gDelayMgr.exec(updateDynamicRatings, 15)` -> `1` (`B5 0F` -> `B5 01`) | going back to the main menu waited ~0.53 s between the rivalry and dynamic-ratings checks before loading |

Constant-pool indices are part of each pattern, so another version of a movie is served stock (`[menu-speed] <rel> left stock:`).
`NHL_MENU_SPEED=0` disables it.

### 5.6 Dev switches and logs

| Variable | Effect |
|---|---|
| `NHL_MENU_SPEED=0` | stock menu timings (`PrepareMenuSpeedAssets`) |
| `NHL_SPECTATE_UI=0` | stock spectating movies: removes the generated non-scorebug copies (the scorebug copies keep the logo pass only); `rsstate`/`rshud`/`rscmd_*` are still written |
| `NHL_BRANDING_SKIP=teamselect,autosave` | leave `nhlteamselectscreen.big` / `saveloadmain.big` unpatched (substring match) |
| `NHL_BRANDING_DUMP=<dir>` | dump redrawn arena rx2 files for inspection |
| `NHL_PROFILE_NAME` | enables `StartWelcomeFetch` (set by the launcher) |

`NHL_BRANDING_SKIP`, `NHL_SPECTATE_UI` and `NHL_MENU_SPEED` are the first line of the inputs stamp (`InputsStamp`), so changing one
regenerates; `NHL_BRANDING_DUMP` is not in the stamp (it only runs the dump after `PrepareAssets`). Log prefixes: `[branding]`, `[spectate-ui]`,
`[menu-speed]`, `[mods]`, `[modern-team]`.

### 5.7 Related: modern team logos (`shared/frontend/modern_teams.h`, `shared/frontend/modern_team_assets.cpp`)

Utah / Seattle / Vegas frontend identities: `kTeams` (ids `kSeattle 0x70000001`, `kVegas 0x70000002`, Utah id 22 in Arizona's
slot; art ids 90001-90003; colours). `PrepareAssets(compiled_root, writable_cache)` builds `t9000N.big` and `r9000N.big`
(`fe/ion/artassets/teamlogos` and `teamlogosreflection`) from the player's own `t0.big` / `r0.big` templates with PNGs from
`shared/assets/modern-teams/` (`SEA`, `VGK`, `UTA`); `ArtReady(id)` says which are ready. In `OnPostSetup` the cache argument is
`<game>/_mods`, which is why `roster_pack.mod_files` excludes names matching `[tr]9000\d\.big` (the game makes them itself).
Frontend only, "must never reach roster/gameplay APIs". Details: `documentation/game/modern-favorite-teams.md`.

## 6. XPR2 and menu art Python tools

### 6.1 `tools/content/xpr2.py`

See 1.5 for the format. API: `Texture(data)` (raises `ValueError` unless one `TX2D` resource), attributes `tiled`, `format`,
`endian`, `width`, `height`, `data_at`, `block`; `linear()`, `with_linear(data)`; module functions `swap`, `tiled_index`.

### 6.2 `tools/content/art_x360.py`

Menu photos and logos for the Xbox build, drawn by Puck Peak's art code (`legacy_roster.art`, external repo): Puck Peak plans who
gets which picture (portrait ids in the roster, logo links per team) and draws; its art files are DDS, the Xbox ones XPR2, so
`write()` monkey-patches `install.art_file`, `install._template_size`, `install._saturation` with the functions here.

| Symbol | Role |
|---|---|
| `refpack_compress` | RefPack compressor (hash chains, up to 24 tries, window 131072, 4-byte-run literals) |
| `_texture_part(art)` | `(entry name, xpr2.Texture)` of the first RefPack entry that decodes to `XPR2` |
| `template_size`, `pixels(art)`, `saturation` | size, Pillow RGBA image (8888 or DXT converted through an in-memory DDS), average saturation |
| `art_file(template, img)` | a new art file: `template`'s archive with `img` as picture (8888 or DXT5 only; size must equal the template's) |
| `write(game, art, say, workers=12)` | makes every portrait and logo of a plan into `<game>/_mods/fe/ion/artassets/...` using `playerheads`, `playerheadssmall`, team logo kinds, template `p100` / logo `0`; remembers each file's source URL + drawing version in `_mods/art-sources.json` so unchanged pictures are not redrawn; thread pool; logs `pictures: k of n` every 50 |
| `fill_missing` | a player whose photo could not be made gets the game's silhouette `silhouettes/p60000.big` under his portrait number |

`tools/content/looks_x360.py` does the same for 3D textures (Utah, Seattle, Vegas jerseys, pants, socks, helmet decals, centre ice; Utah
plays in Arizona's slot, Seattle and Vegas in the All-Star slots) through `tools/content/rx2.py`; `tools/content/jerseys_x360.py` converts the
2026-27 PS3 jersey mod (a launcher option); `tools/content/music_pack.py` installs a PS3 soundtrack as `_mods/audio`; `tools/content/abk_convert.py`
rebuilds loading-loop banks. These are art / audio tools in the same `_mods` pipeline and are not documented further here.

## 7. Rosters and the roster pack

### 7.1 The roster database

The game's roster is `db/nhlng.db` (`_compiled/db/nhlng.db`, with the field description `db/nhlng-meta.xml`, read by
`tools/content/gmc_template.py`). It is a table database: tables are addressed by **four character tags**, each with field defs, a record
length, `cur_rec` and `max_rec`; a stored value is `value - rangelow`. Parsing / writing is done with Puck Peak's
`legacy_roster.tdb` (`RosterFile`, `build()`, `build_db()`, `_parse_db`, tables with `get`, `set`, `add_record`, `grow`, `record_bytes`),
which is **external**. Tags used by this repo's code (meanings partly inferred from field names):

| Tag | Content (from usage) | Key fields |
|---|---|---|
| `cPbu` | players' bio | `game_id` (`zIBw`), `firstname`, `lastname`, `day`, `month`, `position` (4 = goalie), `team` (stored + 1), `proteam`, `artid`, `hasportrait`, `audioid`, `headid`, contract fields |
| `caBZ` | player links (exhibition players: link -> player id) | `qEfv` link, `qFky` player id; HUT needs a link per card player (`sub_82B19F50` queries it) |
| `ulGe` | roster entries: player on a team | `TWSX` link, `BSXd` slot (0-61 NHL + AHL; key = team * 40 + place) |
| `QEoV` | free agents | `TWSX` link |
| `yvSd`, `yuHm` | ratings, potential, growth, traits (`c_overall`, `c_potential`, `playerstyle`) | `zIBw` |
| `ajmx` / `lVMf` | skater gear / goalie gear | `zIBw` |
| `vaHq`, `Vzjq`, `vuqu` | player-related tables (`vuqu` = heads: `headid`) | (unknown / inferred) |

Online, only players with the **same roster** match: everyone installs the same `nhlng.db` (the roster pack), which is why the SHA-256
of every output is checked on both ends.

### 7.2 `tools/content/roster_default.py`: build the default roster

`python tools/content/roster_default.py --game "<...>/NHL Legacy/game" --puckpeak <Puck Peak repo> [--roster SYS-DATA] [--photos] [--gear F | --no-gear]
[--players F | --no-players] [--link-hut-cards] [--remove]`. Flow (`main`): read `_compiled/db/nhlng.db`; **build the roster** with the
Puck Peak updater offline (`build_roster`: `datasource.load_pack`, `pipeline.default_steps`, `pipeline.build`; unless `--roster`); unless
`--no-players` merge the community roster's players (`roster_sysdata.merge`, source `tools/content/data/player_gear.SYS-DATA`) and, with art,
give new players photos (`roster_sysdata.give_photos`, ids from `tools/content/data/portrait_ids.json`, a Puck Peak `Registry` so every build
gives a person the same number); unless `--no-gear` apply gear (`roster_gear.apply_bytes`); `merge(tdb, db, roster)` copies the roster's
tables into a copy of `nhlng.db` (tables must have identical `field_defs` and `rec_len`; `grow` when the roster needs more records);
`link_card_players` (adds `caBZ` links for HUT card variants whose player has none, lowest free link below `LINK_LIMIT 16000`, uses
`tools/content/hut_cards.py` and `online/zamboni/ZamboniUltimateTeam/Static/fcc12_playercards.sql`); write `_mods/db/nhlng.db`; `write_names`
(section 4); with `--photos`: `art_x360.write`, `looks_x360.write` and `roster_sysdata.drop_missing_photos` (players whose picture could not
be made lose `hasportrait`); finally run every `ui_patch.PATCHES` row into `_mods`. `--link-hut-cards` only links in the already written
`_mods` DB. `--remove` deletes `_mods/db/nhlng.db` and `_mods/fe/loc/nhl_*.db` only (menu patches and art stay).

### 7.3 `tools/content/roster_sysdata.py`

Takes from the community roster (`tools/content/data/player_gear.SYS-DATA`, also the gear source) the NHL and AHL clubs' rosters and lines (slots
`CLUB_SLOTS = 62`), free agents, draft picks, and every player on a roster or a free agent: bio, contract, ratings, potential, growth, traits
(`PLAYER_TABLES`, `ID_FIELDS`, `AI_TABLES`, `GEAR_TABLES`). A player both rosters have keeps the Puck Peak game id, face, photo and name
audio (`LOOK`); new players get a free id (below `LINK_LIMIT`); Create Player records (`CREATE_PLAYER` = 16000-16179) are never renumbered.
Key functions: `match_people` (full name, then last name + birthday with `same_first`, then fuzzy last name; `NICKNAMES`), `merge`,
`overalls` (least-squares fit of overalls per position and style because the community roster's stored overalls are stale), `photo_links`,
`give_photos`, `drop_missing_photos`. Standalone: `python tools/content/roster_sysdata.py --puckpeak <repo> --roster <PP SYS-DATA> --players <community
SYS-DATA> --out <SYS-DATA>`.

### 7.4 `tools/content/roster_gear.py`

Copies equipment rows (tables `ajmx` skater, `lVMf` goalie; `TABLES`) from the gear roster onto the same players of the roster being built;
matching by `match` (game id + last name, name + birthday, ..., fuzzy last name; `plain()` strips accents / case); then
`equipment.fix_models` swaps models the game cannot draw. `apply`, `apply_bytes(tdb, roster_bytes, gear_path, log)`; CLI needs `--puckpeak`.

### 7.5 `tools/content/roster_xbox.py`

Moves roster **saves** between PS3 and this build: a 0x2C-byte wrapper (magic at 0: `RosterFile` here, `PS3RosterFile` on PS3; zlib CRC32 at
`0x10` over `raw[0x1C:]`; section size at `0x24`; BZIP2-style CRC32 at `0x28` over `raw[0x2C:]`) around the roster database. `check`, `with_magic`,
`export` (Xbox save -> PS3 SYS-DATA), `install <roster> <user_data_root> [--name]` (installs a save for every profile folder, 16 hex chars:
`<profile>/454109EC/00000001/<ROSTER yyyymmddHHMMSS>/...` plus `Headers/00000001/<file>.header`, `content_header` = XCONTENT_AGGREGATE_DATA, display
name prefixed `ROSTER1`; it then shows under Customize > Save/Load/Delete > Load > Rosters). `TITLE_ID = 0x454109EC`.

### 7.6 `tools/content/roster_pack.py`: the `.nhlpack` format

A pack carries only what changed: each output file is rebuilt from the player's own `_compiled` file with COPY (a range of the original) and
DATA (new bytes) steps; SHA-256 of the source and of the result are checked on both ends, so every player ends with identical files.

```
"NHLRPAK1" | u32 LE header length | header JSON (utf-8) | per file steps
header = {"name": ..., "files": [{"path", "source" (only when != path), "source_sha256", "target_sha256", "target_size"}]}
steps  = u8 0 COPY (u64 LE offset, u32 LE length) | u8 1 DATA (u32 LE length, bytes) | u8 2 end of file
```

`delta(old, new)` (64-byte block index: `BLOCK = 64`), `apply(old, ops)`, `build(game, rels, name, say, mods)`; audio (`AUDIO = ("audio/",)`) is stored
whole as DATA. `template_for(game, rel)`: a file the game lacks (new player's photo `playerheads*/<group>/p<id>.big`, `KIT_CARD_PICTURES`,
numbered logo `<kind><id>.big`) is made from a game file of the same kind (`p0_4000/p100.big`, or `<kind>0.big`) named in `"source"`.
`mod_files(game)` lists `_mods` files **except** `rosterpack.json`, `artpacks.json`, `art-sources.json` (launcher state) and `[tr]9000N.big`
(logos the game makes itself). `main` packs `mod_files` that are **not** under `MEDIA = PICTURES + AUDIO` (`fe/ion/artassets/`, `rendering/`,
`audio/`), i.e. `db/nhlng.db`, `fe/loc/nhl_*.db` and the `ui_patch` archives; media goes through `art_pack.py`. CLI:
`python tools/content/roster_pack.py --game ... --name "<pack name>" --out rosters.nhlpack`.

### 7.7 `tools/content/art_pack.py`: picture and audio packs

`chunk_of(rel)` assigns a media file to a chunk: portraits `playerheads(small)-<id // PORTRAITS_PER_CHUNK (400):03d>`, jerseys / pants / socks
`3d-<kind>-<team:03d>`, other `rendering/<dir>` as `3d-<dir>`, `audio/music/` -> `music`, `audio/sfx/loadloop*` -> `loadloops`, other
`audio/<x>` -> `audio-<x>`, else the art kind folder (`teamlogos`, ...). `main` writes `<out>/index.json` (`{"chunks": [{name, file, sha256,
size, files}]}`) and `<name>-<sha12>.nhlpack` + `.gz` per chunk. `--option NAME=DIR` makes `option-<name>.json` (`{"chunks", "replaces"}`),
each option chunk replacing the regular chunk it shares files with (e.g. `jerseys2627`). Test: `cd tools; python -B -m unittest test_art_pack`.

### 7.8 How players get them (summary; owner doc [../launcher-and-release.md](../launcher-and-release.md))

`tools/deploy/publish_rosters.ps1` packs `<game>/_mods` (run `roster_default.py --photos` first) into `latest.nhlpack` and `out/rosters/art/`
and uploads them; `launcher/core/src/packs.rs`: `sync_roster_pack` (GET `/rosters/latest.json`, compare `sha256` with `_mods/rosterpack.json`, GET
`/rosters/latest.nhlpack`), `read_pack` (verifies source and target SHA-256, rejects `..` paths, writes nothing unless every file checks out),
`apply_roster_pack` (removes the previous pack's files then writes; records `{name, sha256, files}` in `_mods/rosterpack.json`), `remove_roster_pack`,
`sync_art_packs` (GET `/updates/art/index.json`, downloads changed chunks, state in `_mods/artpacks.json`, removes files of chunks no longer
listed). The next game start picks the files up through the `_mods` overlay (section 2).

## 8. Other tools in this area

| File | What |
|---|---|
| `tools/re/apt_disasm.py` | read-only disassembler (never writes). `--grep TEXT` prints only blocks containing the text, `--raw` shows bytes and pool indexes. Walks entry `"0"`: root movie frames, sprites, PlaceObject clip actions and InitActions; resolves strings via entry `"1"` and the active `ConstantPool` |
| `tools/re/frontend_asset_probe.py` | `unpack`; JSON symbol report for the favourite-team tile assets (`nhlmainmenubackground.big`, `nhlbackgroundmovieplayer.big`, `selectfavouriteteamscreen.big`); `python tools/re/frontend_asset_probe.py <_compiled>`; read-only |
| `tools/re/check_spectate_assets.py` | see 5.4 |
| `tools/content/test_ui_patch_community.py` | runs every `ui_patch` patch on the real game files (needs `--game`), prints `PASS` |
| `tools/content/test_spectate_texts.py` | unit test of `spectate_texts` |
| `tools/re/test_branding_assets.py` | read-only integration check of generated branding files (title textures byte-equal to `shared/assets/branding/*.bc3`, boot movie `_alpha 0`, notification); `--game-root`, `--cache-root`; it reads `<cache-root>/guest/<rel>` while `PrepareAssets` writes `<cache_root>/generated/<rel>`, so as written it does not find the generated files (inferred from the paths; not run) |
| `tools/content/test_art_pack.py` | `art_pack` on a made-up game folder |
| `tools/content/lobby_picture.py` | draws the EASHL Lobby `l.png` / `r.png` (1472 x 320) into `online/matchserver/web/` for the room list band |
| `tools/content/hut_cards.py` | HUT player cards (`fcc_playercards` pg_dump) from the roster |
| `tools/content/hut_pack_art.py` | the HUT store's pack pictures out of the game folder, for the website |
| `tools/content/gmc_template.py`, `gmc32_*.py` | GM Connected league template from `nhlng.db` (see [gm-connected.md](../online/gm-connected.md)) |

## 9. Gotchas collected

- **Same length or fail**: bytecode patches must keep every length (or use `replace_entry`'s recompress path); APT branch offsets and
  register operands are aligned to 4 in absolute position.
- **Constant indices are per pool**: `A2/A3/AE/AF` index the block's ConstantPool (slot -> constant record), `B5` pushes are signed (<128),
  new strings need `add_string` / `set_string` / `AptFile::Record`.
- **Empty overlay files are ignored**; a 0-byte `_mods` file once crashed a start.
- **Generated files must not change after mount** (the loose tree records sizes at mount).
- **A missing key shows as the key** (text DB Huffman limits); RS_ texts are English only.
- **Empty text crashes Online Versus** (queue counts are set to a single space).
- Python tools depend on Puck Peak (`--puckpeak <repo>`, modules `legacy_roster.tdb`, `.art.loc`, `.art.install`, ...), not vendored here.
- A generated-patch failure serves the stock movie silently except for a log warning; check `[branding]` / `[spectate-ui]` / `[menu-speed]` lines.
- `WithoutAutosaveNotice` reads `_compiled` only, not `_mods`.
- Nothing here was exercised by this documentation pass; statements are from code and comments (anything marked "inferred" or "(unknown)" is not).

## Disc inspection companion

See [ISO inspection](iso-inspection.md) for the supplied disc's file ranges and
the addressed Ghidra language study. It distinguishes picker service
`0x83D9431C` from setter service `0x83D9447C`, and records the remaining
uncertainty around region-based picker visibility.
