# PWHL expansion

The PWHL community update (RinkSide 0.33.7 "PWHL", by a community author) added the PWHL's teams and players, three
offline rules and a few engine fixes. It shipped as byte patches to our release exe plus a `game/_mods` folder. This
page is how it lives in our code instead: the engine changes as recompiled-code patches, the content merged into our
roster, older saves converted at boot.

User decisions (2026-12-17): the rules play **offline only**; nothing that could split an online match; **no PWHL in
HUT or GM Connected**.

## What it adds

| Part | Where |
|---|---|
| 12 PWHL teams (league 16, team ids 478-487, 508, 509, art 600-611), 294 players (ids 16386-16834) | `tools/content/pwhl_merge.py` |
| Coachella Valley / Henderson (our farm clubs 234 / 235) get their own art (900 / 901, "AHL 900-901") | same |
| Minnesota's arena renamed Grand Casino Arena; 10 player heads' hair cards | same |
| Jailbreak, No Escape, high-sticking the puck (Play Now rules) | `offline/pwhl/pwhl.cpp`, offline only |
| Cage visor (visortype 3): editor, chinstrap mesh, no tint, no half-visor | `offline/pwhl/pwhl_patched.gen.cpp` |
| Score clock moves away from the puck / a net (CENTER field) | same |
| Team ids over 255 keep their uniforms; 12-bit arena ids; team / arena caches of 1104 | same |
| Saves from before it converted (roster, Season, Be a GM, Be a Pro) | `offline/pwhl/save_convert.cpp` |

## Engine changes

`tools/codegen/pwhl_sites.py` lists every changed instruction (with the reason); `tools/codegen/pwhl_gen.py` copies
each function from `generated/default/*.cpp`, applies the changes (checking each instruction's text) and writes
`offline/pwhl/pwhl_patched.gen.cpp`. Rerun it after a recompile:

    python tools/codegen/pwhl_gen.py

37 changes in 29 functions. Two of them were already wrapped in `shared/gameplay/overtime.cpp` (`sub_83322870`, `sub_83324440`):
the generator names those copies `pwhl_sub_*` and the wrappers call them in place of `__imp__sub_*`; the generator
stops if a wrapper does not. The dead team-colour probe on `sub_829BCC18` (`shared/diagnostics/diag_hooks.cpp`) was removed.

Each site was found by mapping the update's x86 byte patches (the md's patch list on the 0.33.7 exe) back to the
guest instruction the recompiled code had there.

| Group | Functions | Online |
|---|---|---|
| Uniforms: the jersey / equipment queries keep the full team id when the record's one-byte key is its low byte | `sub_82AF68E0`, `sub_82AF7610` | on (no change for ids < 256) |
| Arenas: the 200-byte team record keeps the full id at +0x92 (little-endian u16) next to the old byte at +9; readers take +0x92 only when its low byte is +9 (`TeamArena`), so a record filled elsewhere reads as before; the arena caches' keys are LE u32 / u16; cache room `max(1104, tables)` | `sub_82A0FDD0`, `sub_82AEF510`, `sub_82A10640`, `sub_82975240`, `sub_829EB2A8`, `sub_82A3B210`, `sub_82AF0618`, `sub_82A10F10`, `sub_82A11320`, `sub_82A07890`, `sub_82B818F8` | on (same values for every team we had) |
| Rules: the reserved setting ids `0x5060 + mask` (from `playnowhelpers.big`) set the mask; Jailbreak (bit 1), No Escape (2), high puck (4) | `sub_826F2328`, `sub_8331AB60`, `sub_83480520`, `sub_83322870`, `sub_83324440`, `sub_834096A0` | **off**: `RuleOn` is false in an online game or lobby, netplay or spectating |
| Cage: editor readback keeps 3 (only 3: other values still read 0), refresh 11 -> 2, no tint for >= 2, chinstrap shell + 30, no half-visor | `sub_829F60D0`, `sub_82AB0998`, `sub_82ADE6E0`, `sub_83686F28`, `sub_83686FF8` | on (presentation) |
| Score clock: `sub_829EF510` answers by caller (corner test with the game's own bounds / centre puck box / net outcodes); `sub_829B7060` stores a mask at +246 (bit 0 corner, 1 net, 2 puck); every reader of +246 tests bit 0; the serializer adds `CENTER` (0 clear, 1 net, 2 puck) | `sub_829EF510`, `sub_829B7060`, `sub_829BCC18`, `sub_829B41A8`, `sub_829C0500` | on (presentation, not simulation) |

Rule details (from the update's x86 helpers):
- **Jailbreak**: `sub_8331AB60` (the power-play goal handler) stops when the scorer is shorthanded; with the rule on it goes on and ends one of the scoring side's own minors (`r26 = r22`). Ours applies only when the scorer's strength is below the other side's (the update skipped the check whenever the bit was set).
- **High-sticking the puck**: before `sub_83475408` in `sub_83480520`, a type 1 high-puck call in play (state not 238 / 255) is cleared.
- **No Escape**: a penalized player's teammates stay on to the face-off. Mark: each player sent to the box (`sub_83322870` -> `sub_83311140`, side r3, roster index r20). Lock (`sub_83324440` before `mr r3,r23`): per side, the on-ice skaters minus the penalized are written to the side object (+0x124 flag, +0x128 slots) and lineup (0x83C875E4 + 24 side), compacted; at strength 4 or 3 the kept skaters are remembered. Apply (`sub_834096A0`'s start): the remembered skaters go back in the lineup when the strength still matches.

The rule message also clears the No Escape state, so nothing carries from one match to the next.

## Content

`tools/content/pwhl_merge.py` makes the database from ours and the update's:

    python tools/content/pwhl_merge.py --ours "<game>/_mods" --pwhl "<update>/game/_mods" \
        --puckpeak <Puck Peak repo> --out <folder> --files

- The layout (meta file, table room) is the update's. The script checks that its meta differs from ours only by
  widened id fields (player ids 20 bits, team / arena ids 12, league 8) and `maxinsert`.
- Rows: ours, plus the PWHL content by key (teams, players by id >= 16384, their bios / AI / equipment, roster rows of
  PWHL teams, the new jersey rows, the team equipment rows that took the place of our team-255 filler rows), plus its
  fixes to teams 234 / 235, arena 14 and 10 heads. The update's other differences come from an older copy of our
  roster (ratings, bios, draft picks, free agents, 99 players we dropped) and are not taken. A table that differs in an
  unlisted way stops the script; the result is checked row by row.
- `--files`: the loc file (ours + the update's 127 added texts), the update's menu archives (`mainmenuitems`,
  `01_selectteams08`, `customlibrary`: ours with its code appended; the script checks ours is inside them), and its
  other files (art, overlays, screens, the Cage visor picture), **except the two online screens**
  (`online/gamesetup/versus/nhlteamselectscreen.big`, `online/selector/selector.big`): online team lists stay ours.
- Run it after `ui_patch.py` / `roster_default.py`, which rebuild those files from `_compiled`.

Our runtime asset patches (`shared/frontend/branding_assets.cpp`: scorebug logos, direct Lobby, spectating tag) read files through
`Source()`, which prefers `_mods`, so they apply on the update's overlays and main menu; the log says when one does not.

HUT: `tools/content/hut_cards.py` lists leagues 0-11 only and stops if a PWHL player or team would get a card.
GM Connected: its league template is server data (`tools/content/gmc_template*.py`), not made from this database.

## Saves

The game reads a save only on its own layout. At boot, after the pre-32-team roster upgrade (`offline/rosters/roster_upgrade.h`),
`ConvertSavesForPwhl` (`offline/pwhl/save_migration.cpp`) runs the update's converter (`offline/pwhl/rinksave/upgrade.cpp`, its
source unchanged but for the zlib include) on every `ROSTER` / `SEASON` / `DYNASTY` / `BEAPRO` save of every
profile, with the game's own inflate / deflate (`sub_82BB6EE0` / `sub_82BB6E18`). Converted files are replaced after a
copy goes to `<user data>/save-backups/<profile>/`; log lines `[pwhl] <save>: converted ...`.

Checked on the saves on the dev PC (host harness with miniz): roster 2,456,120 / 2,456,984 -> 2,697,804; Season
4,074,882 -> 4,119,030; Be a GM 4,579,240 / 4,579,952 -> 4,624,100; Be a Pro 5,537,624 -> 5,581,772; each converts
again to itself (unchanged) and rejects a flipped byte.

A pre-32-team roster save never reaches the converter: the 32-team upgrade rebuilds it from the roster the game holds,
so on the PWHL roster it comes out on the PWHL layout already (the player's own teams and players, no PWHL clubs), and
the converter leaves it unchanged. The upgrade writes the 4 bytes after the roster as `DB DB DB DB`, as the game does
(they were zeros before, which the game ignores but the converter refuses).

`rinksave/upgrade.cpp` is built without the PCH (`_nhl_no_pch_regex`): it has a function named `small`, a Windows
header macro.

## Releasing the content

Players get the content through the server's roster pack and picture packs (`tools/deploy/publish_rosters.ps1`), at the
same time as the game release that holds the code: the game converts every save to the PWHL layout at boot, so it
must not run without the PWHL roster. 0.33.8 (2026-12-17) was made this way:

1. The live content as a game folder: the server's roster pack and picture chunks unpacked onto `_compiled` (an
   installed game's files only where its chunk is the live one and each file checks out), the 2026-27 jersey option's
   own files apart. Rebuilding the packs from it gave the live packs byte for byte (roster, 209 chunks, 97 option chunks).
2. `pwhl_merge.py --files` output over it; `roster_pack.py` + `art_pack.py --option jerseys2627=<option files>`.
   New files the game has no file of the same name for take the first game file of their folder with the same ending
   as their source (`roster_pack.template_for`). An update fetches the new and changed chunks only (~300 MB).
3. `tools/e2e/content_release_check.ps1`, then `pwhl_check.ps1` on its fresh install, then publish.

## Online

The rules are offline only (`nhl::pwhl::RuleOn`: not in an online game, netplay or spectating), whatever Play Now
or `NHL_PWHL_RULES` asks. The online team-select screens are left out of the overlay. Online play swaps in the built-in
roster (`UseOnlineRoster`), which on a PWHL install is the PWHL roster: its roster version differs from a non-PWHL
install's, so the Blaze server only pairs players on the same one (release the content to everyone at once).

## Tests

- `tools/e2e/pwhl_check.ps1`: old saves converted at boot, Play Now with the rules forced on (No Escape at 4 and 3
  skaters, Jailbreak on a shorthanded test goal), `-Rules 0` as the control. 2026-12-17: PASS both.
- `tools/tests/test_old_roster_upgrade.ps1 -SaveSize 2697804 [-Pwhl -Save <RosterFile>]`: the converted / upgraded
  roster save loaded by the profile's sign-in, no "damaged" popup. 2026-12-17: PASS both.
- `tools/e2e/otp_match.ps1 -Versus -GameRoot <PWHL game> -Env NHL_PWHL_RULES=7,...`: an online Versus match on the
  PWHL roster, no rule line. 2026-12-17: PASS (150 s of play). The first attempt hung both copies at boot before their
  first frame (one logged 76 `tw/td trap hit (type 22)`); not reproduced in three runs since (logs in
  `out/pwhl/online-versus`).
