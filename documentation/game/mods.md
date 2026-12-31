# Player mods (`<game>\mods`)

Summary
- What: players' mods (loose game files and the patches people share for Xenia) work in RinkSide, win over
  RinkSide's own branding and Utah, and keep the game offline except for the launcher's local music bank.
- Code: `offline/mods/mods.h`, `offline/mods/mods.cpp` (`nhl::mods`); used by `shared/filesystem/loose_tree_device.cpp` (overlay),
  `shared/frontend/branding_assets.cpp` (`Source()`, the logo/splash/PRESS START passes, the stamp), `shared/frontend/favorite_team_probe.cpp`
  (Utah), `online/client/network/online.cpp` (`Cfg()`), `online/client/social/chat.cpp` (`UpdateNotice`: the corner card), `shared/app/nhllegacy_app.h`
  (`OnPostSetup` scan, `OnPreLaunchModule` data patches), `tools/codegen/gmc32_sites.py` (stage MODS and the team-order sites).
- Test: `tools/e2e/mods_check.ps1` (below).

## Layout

```text
<game>\mods\<name>\                 one folder per mod; on unless its name starts with '.' or '_'
<game>\mods\<name>\files\...        the files, same paths as _compiled (db\, fe\, rendering\, ...)
                                    (no files\ folder: the mod folder's own subfolders are the files)
<game>\mods\<name>\*.patch.toml     Xenia patch files (patches\*.patch.toml too)
<game>\mods\<name>\patches.txt      "0xADDRESS: OLD -> NEW" lines (patches\*.txt too)
<game>\mods\enabled.txt             optional: the mods that are on, one name a line, in order
```

Order: name order (or `enabled.txt`'s), a later mod wins a file. Top-level files of a mod folder (mod.json, a readme,
its patches) are not game files.

The launcher's Mods page (ported from the community launcher fork sean6on5/rinkside-launcher-test, branch
`mods-menu`; `launcher/core/src/mods.rs`, see documentation/launcher-and-release.md) keeps its own library in
`<install>\mods` and lays the switched-on mods' files into `_mods` at Play, listing them in `_mods/modfiles.txt`;
those files count as mods as well (they win over RinkSide's branding and Utah). Its Music page
puts the player's songs in the same way (the `my-music` mod).

## Files

Overlay order (`LooseTreeDevice::overlay_roots`): generated (RinkSide's startup patches) > mods (last first) > `_mods`
(launcher packs) > `_compiled`. RinkSide's own patches read a mod's file first (`branding_assets.cpp` `Source()`), so
feature patches (menus, online screens) still go on top of a mod's copy of the same archive. The generated files'
stamp has the enabled mods (`StampKey()`), so turning a mod on or off remakes them.

A mod's file wins over RinkSide's identity outright:
- boot splash (`rendering/boot/texlib_{0,1,5,6}.rx2`), PRESS START (`fe/ion/game/screens/bootflow/03_pressstart.big`,
  `fe/ion/artassets/pressstart/pressstartlogo.big`) and every other logo-redraw archive (`kSlots`): not generated,
  logged `[branding] <file> left to a mod`;
- Utah (team 22, `sub_82BDB1B0` hook): a mod that brings `fe/ion/artassets/teamlogos/t22.big` or `db/nhlng.db` keeps
  its logo and names (no ASSET_ID 90003, no "Utah Mammoth" texts); a roster whose colour rows for team 22
  (table `sozv`, field `BSXd`) differ from the game's own keeps its colours (`RosterHasOwnColours`). The launcher's
  packs bring neither (their `t22.big` is Utah's logo, their colours are Arizona's), so they keep the built-in Utah.
  Logged once: `[modern-team] Utah: built-in|the mod's logo and names, built-in|the roster's colours`.

## Patches

The game's code is recompiled to C++, so an instruction patch cannot be written into memory: it would change nothing.
- **Known instruction patches** set the number the recompiled code reads instead. Base-disc and TU1 addresses both work
  (the patches people share are TU1's, for Xenia). The value's top half must keep the instruction and its registers.

  | Patch | Base disc | TU1 | Original | Reads |
  |---|---|---|---|---|
  | Crowd team count (home/away crowd, crowd props) | `83696344`, `8369635C`, `836A0A94` | `83697264`, `8369727C`, `836A197C` | `2F0B001E`, `2F0B001E`, `2F1F001E` | `nhl_crowd_cap` limit |
  | Team lists' order | `82AE9D30`, `82AE9D3C`, `82AE9D44`, `82AE9D50` | `82AE9F40`, `82AE9F4C`, `82AE9F54`, `82AE9F60` | `2B0B001E`, `2B0A001E`, `2B0B001E`, `2B0B001E` | `nhl_team_sort_limit` |

- **Data patches** (outside the code, `0x82450000`-`0x8398E530`): written into guest memory before the game starts
  (`OnPreLaunchModule`), the image's read-only pages opened for the write. `patches.txt` lines with an old value are
  checked first.
- **Other code patches** are refused: `[mods] <file>: <address> is in the game's code ...`.
- Xenia format read: `[[patch]]` with `name`, `is_enabled`; `[[patch.be8|be16|be32|be64|f32]]` with `address`,
  `value`. A patch with `is_enabled = false` is skipped.

## Crowds and team order (built in, mods or not)

- `sub_836962E0` / `sub_836A0958` give a team below 30 its own crowd (`rendering/crowd/team_<t>_{0,1}_cm.rx2`,
  `prop_team_{0,1}_<t>_cm.rx2`) and 998 (generic) from 30 up. The "30" is now `nhl_crowd_cap(team)`: team + 1 when
  that team has all four textures (any overlay or `_compiled`, scanned at startup) and is below a patch's limit, else
  30. Seattle (30) and Vegas (31) get their own crowd as soon as their textures exist, and a team without textures
  never asks for a missing file (Xenia's patch needs every team under the limit to have them). Logged once per team:
  `[mods] crowd for team <t>: its own textures|the generic crowd (998)`. No textures for 30/31 ship yet.
- `sub_82AE9CD0` (team lists' sort) puts NHL teams below the limit first by the game's order and the rest by name.
  The limit is `nhl_team_sort_limit(GMC32(30, 32))`: 32 with the 32-team roster (so Seattle and Vegas sit in
  alphabetical order, not after Winnipeg), or a patch's number. Presentation only: team ids are unchanged.

## Online

`BlocksOnline()` checks the files the launcher actually laid down. The only paths allowed online are
`audio/music/music_samples.sbs`, `audio/music/music_samples.sbr` and `audio/music/music_musicboxdata.bin`.
The scan normalizes case and separators. These files stay in the manifest so the launcher can restore the
pack. The bank, offsets and song names are local to the player.

Any other manifest entry or enabled local mod folder (including a patch) keeps online play off.
`online.cpp` checks this in `Cfg()` and logs `[online] off: mods are on`. If the launcher requested online
play, `nhl::mods::OnlineNotice` uses the same decision for the corner card. The Mac client scans at
`OnInit` before title loading can cache the decision. With a dedicated online roster it reads only the
launcher manifest, since local mod folders and patches are not mounted in that mode.

The launcher's Enhanced graphics switch (`launcher/core/src/graphics_mod.rs`) is a RinkSide feature, not a mod: it changes
files in `_compiled` and is not in the manifest, so it stays on online. It changes only what is drawn (pictures, light
values, shader maths, contact shadows during play), nothing the match simulation reads: a copy with it and copies
without it played a match in step (documentation/workflows/testing-and-rigs.md).

There is no checksum of the game's code sent to the servers. A version check exists (Blaze refuses an outdated
RinkSide: `version_refusal.cpp`), and online play swaps every player onto the same built-in roster
(`online/client/match/roster_sync.cpp` roster check). Loose files dropped straight into `_mods` (not through `mods\` or the launcher's mods
menu) are not told apart from the launcher's packs and Puck Peak's files, so they do not turn online off. A client-side
check stops honest mistakes, not a modified exe.

## Test: `tools/e2e/mods_check.ps1`

```powershell
powershell -ExecutionPolicy Bypass -File tools\e2e\mods_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> -PageShots 34 -SeattleSteps 10
powershell -ExecutionPolicy Bypass -File tools\e2e\mods_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> -NoMods -Offline -PageShots 34 -SeattleSteps 10
```

Add `-MusicOverlay -NoMods` to check that the launcher’s three music files allow online play.
Run with `-MusicOverlay` alone to check that the test mod still blocks it. Both use a private
`_mods` directory and the game’s original bank.

A light copy of the game root (junctions and hard links) gets a test mod: the game's own splash, PRESS START art and
Arizona logo, Anaheim's crowd textures as Seattle's, the TU1 Xenia patches (crowd 0x20, order 0xD7), a code patch that
cannot apply, a disabled patch, a data patch, and an off folder `_off-mod`. The copy (640x360, muted) boots with
`NHL_ONLINE=1`, walks the first-run prompts to Play Now, pages the home team 34 times (shots `04_page_*.png`, for the
order), goes back to Seattle (10 pages from Minnesota on a fresh profile) and plays a few seconds at Seattle. Report:
`out\mods-check\<tag>\report.txt` (PASS/FAIL per check), the game log, the shots, `00_window_card.png` (the corner
card), `mods-as-tested\`. `-NoMods` is the control (RinkSide's splash and Utah, the generic crowd for Seattle);
`-Offline` leaves `NHL_ONLINE` unset (without a server the online popup takes a press of the menu walk).
`-Probe "<cmd>",...` tries team-select inputs instead of paging (a shot after each).

Runs 2026-12-17 (`out\mods-check\`): `mods-r1` PASS (every check, ANA @ SEA with the mod's crowd), `control-r2` PASS,
`card-r1` (the card), `baseline-oldexe` (the previous exe: Kraken and Golden Knights after the Jets).
