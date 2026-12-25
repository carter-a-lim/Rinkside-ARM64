# PWHL expansion

The PWHL community update (RinkSide 0.33.7 "PWHL", by a community author) added the PWHL's teams and players, three
offline rules and a few engine fixes. It shipped as byte patches to our release exe plus a `game/_mods` folder. This
page is how it lives in our code instead: the engine changes as recompiled-code patches, the content merged into our
roster, older saves converted at boot.

User decisions (2026-12-17): the rules play **offline only**; nothing that could split an online match; **no PWHL in
HUT or GM Connected**. 2026-12-20: HUT gets the PWHL's logo and jersey cards, still no PWHL players.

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

## English commentary for women

Windows and Mac use the same English audio bank. Once the content release includes
`audio-speech`, the launcher downloads it with the community roster's media packs.
Players do not need Python or a decoder. Classic Rosters skips these packs.
The client checks the bank directory and clip boundaries at startup and keeps
the original audio if the bank is missing or invalid.

### Preparing a content release

Ship the client and the [normal community content release](../launcher-and-release.md#roster-and-picture-packs).
The client identifies the player and switches the recording. The content pack
supplies the edited audio. The existing launcher handles delivery on both platforms.

`tools/deploy/publish_rosters.ps1` runs `tools/content/art_pack.py --require-commentary`.
The packer builds `_mods/audio/speech/pbp_women.sbs` from the staging game's
`_compiled/audio` and the current cut sheet before it lists files or clears old chunks.
This also refreshes a bank from a previous release. The publisher stops before upload
if the inputs are missing or decoding fails. A separate bank build is unnecessary.

The packer looks for [vgmstream-cli](https://github.com/vgmstream/vgmstream)
with MPEG support. Set `RINKSIDE_VGMSTREAM` to the executable or put it on PATH.
Windows can also fetch the pinned Win64 archive on first use. Its SHA-256 is
checked before extraction, including when reusing the copy in `out/tools`.
For a local pack build without publishing, run from the source root with a staging copy.

    python3 tools/content/art_pack.py --game "/path/to/game" --out out/art --require-commentary

Verify the complete release index includes `audio-speech` alongside the existing chunks.
The launcher checks the player's English sample index before installing the bank.
Test fresh and updated installs with `tools/e2e/content_release_check.ps1`.
Publishing a speech-only index would remove other media packs.

For audio editing alone, use `tools/content/womens_commentary.py --game <game> --out <folder>`
to write a separate `audio/speech` tree. Both packers accept `--decoder <executable>`
and `--recordings <folder>`. The generator splices sounds from the original speaker
into each line, preserving the other fragments and player names. No speech is synthesized.

The packer writes streamed PCM16BE SPS clips using the
[EA audio header](https://github.com/vgmstream/vgmstream/blob/master/src/meta/ea_eaac.c)
and [sample blocks](https://github.com/vgmstream/vgmstream/blob/master/src/layout/blocked_ea_sns.c).

### How the game selects pronouns

The roster has no separate gender column in the player bio. The game exposes the selected `headid`
for each live player. `kFemaleHeads` in `shared/media/womens_commentary.cpp` lists both female
Create Player heads (30100 and 30102) and the 59 additional women's models in the current roster.
Those custom models cover all 294 PWHL players. Keep the list sorted when adding models.
Team, league, jersey and player database numbers play no part in the decision. If a roster reuses
a model for people with different pronouns, the model alone cannot distinguish them.

The host scopes the trigger arguments to the current speech event. On a sample lookup by the
sentence builder it matches both the trigger and the original English stream offset. The subject
field identifies the individual being discussed, such as the goalie making a save. The guest
accessor reads that player's active head. Only a match redirects the file and offset for this
fragment. All other audio uses the original bank. The English index has no transcripts, so this
covers selected play-by-play and save replay recordings. Other calls may still use masculine
pronouns. For example, the board scrum trigger supplies no player ID. Leave those calls alone
unless the subject can be identified. A single cut sheet row assumes every edit in that clip
refers to the same player.

### Editing and checking a call

In `tools/content/womens_commentary.csv`, each row has an original sample ID, context trigger,
subject argument and ordered edits. Each edit has the form `sound:start_ms:end_ms` on the original
timeline. For play-by-play, `sh` replaces the onset of “he” or a contraction. Choose `her`,
`her_quick`, `her_mid` or `her_high` to match the pace and pitch of “his” or “him”. Use `her_end`
for a sentence ending. For “her own”, the `her_own`, `her_own_fast`, `her_own_low` and
`her_own_soft` variants use a softer “h” and an unstressed vowel from the same speaker. Cut just
after the preceding consonant and at the start of “own”. The packer blends 18 ms into the first
join and 32–36 ms into the second. Pickup 2273 uses `her_own_end` instead. It keeps the recorded
transition from the “r” into “own” from sample 1048 and fades back during the vowel. The edited
clip has the same frame count as the original.

The save replay analyst has separate `replay_sh`, `replay_her` and
`replay_her_end` sounds. Listen to the joins in context. For a studio take,
pass `--recordings <folder>` with the full corrected fragment as `<sample ID>.wav` in mono 16-bit
44100 Hz PCM. The packer uses that recording in place of the splice. Rebuild after changes.

Use `NHL_WOMENS_COMMENTARY_TRACE=1` and a disposable Play Now roster. Give teammates 30100,
30102, a custom head such as 11343 and a regular men's head. Trade passes, take shots and test
saves. Save the log and filter for `[commentary]`. Matched samples log the slot and head. Only a
matching female head should log a replacement offset. Compare the same player after a trade.
Check the original call returns when the pack is absent and that player names still play.

## Engine changes

`tools/codegen/pwhl_sites.py` lists every changed instruction (with the reason); `tools/codegen/pwhl_gen.py` copies
each function from `generated/default/*.cpp`, applies the changes (checking each instruction's text) and writes
`offline/pwhl/pwhl_patched.gen.cpp`. Rerun it after a recompile:

    python tools/codegen/pwhl_gen.py

41 changes in 29 functions. Two of them were already wrapped in `shared/gameplay/overtime.cpp` (`sub_83322870`, `sub_83324440`):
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

### Jailbreak celebration

The goal handler `sub_83408820` keeps the type 34 event’s scorer in `r24` through the call at `0x83409638`.
Save that pointer on entry to `sub_8331AB60` before the register is reused. After a release at `0x8331AF50`,
publish the scorer’s global index (byte +57) together with the released skater in `r28`. A strength check
alone would also fire for a major or a stacked penalty where nobody left the box. The rule stays offline. The
call at the start of `sub_834096A0` cancels any pending shot at face-off.

`offline/pwhl/jailbreak_sequence.h` contains the animation keys. The six `nhl09_nis_pbox_aftergoal_*.cba`
sequences in `gamedata/nis.big` use a 240-tick exit clip (frames 0 through 120 at 30 fps). Jailbreak uses the
same 30 Hz presentation clock. Edit the keys in rink metres and radians. The first camera looks diagonally
across the hinged door to show the recoil. The second looks across the threshold, holds the glove taps and
pulls wide as the scorer turns. Away games mirror Z and heading and use the other door.

The scorer strikes one side of the hinged pane three times. The second skater arrives later for two heavier
knocks on the other side. Each track keys the recoil distance, contact height, shoulder rotation and lean.
Animate the released skater first. Both teammates follow the midpoint of that skater's eyes (joints 33
and 35) as the player stands and steps down. The neck follows the chest lean while the head (joint 10)
turns independently of the shoulders. Each skater shifts their gaze toward the bench after their own tap.

The glove targets stay fixed in rink space through contact. The arm solver bends the elbow toward the target while
preserving the skater's bone lengths. The middle knuckle sets the direction of each punch or tap. The line
from pinky to index knuckle controls wrist roll, keeping the free thumb up and the carrying thumb aligned
with the stick regardless of the original grip. Each skater holds the middle of the shaft, measured
from the butt (joint 160) to the blade heel (joint 163). During the knocks the outside elbow draws back.
The forearm and middle knuckle point in the same direction, perpendicular to the shaft, so the wrist stays
straight as the shoulder turns. As the skater turns away, the stick pivots at the glove and stays upright
with a slight outward tilt through both taps and the first stride toward the bench. The released
player's lead and trailing ankle tracks use rink coordinates so a planted skate can stay put while the hips
move. The knee solver supports the weight transfer, then the player pushes off into a glide. The box floor is
about 27.5 cm above the ice at the top of the kickplate. The pelvis, hands and planted ankles start at that
elevation. The knee follows the blade heading. Align the boot using the ankle-to-blade vector, and pitch it as
a rigid unit. The leading boot tips up over the sill, pitches down and settles onto the ice. Between frames 73
and 81 the rear heel rises around a fixed point on the mat. Blend out of toe contact by frame 84. Keep the
gate open until the trailing blade clears it.

As each player turns toward the bench, the skate rolls about the runner. The hip position relative to the
blade sets the lean across the edge. Move the ankle around that contact line before solving the knee so
the boot and shin lean together. The shin pad faces along the skate through the turn. The pushing skate
rolls onto its inside edge, lifts heel first and turns forward again as the knee comes back under the hip.

The lead skate lands on frame 81 and the first glove tap follows on frame 86. The trailing skate lands on
frame 97 and the second tap follows on frame 98. Both wrists aim at a moving midpoint with room for the
padding. The scorer turns up ice after the first tap and pushes toward the team bench. The released skater
follows and the last teammate turns in behind them. The camera pans with the scorer and cuts at frame 126
(4.2 s) as the pushing skate comes back under the body, before the three skaters take matching strides.
The tracks continue past the cut so the skaters and camera are still moving at the edit.

`offline/pwhl/jailbreak.cpp` plays the sequence after the regular goal reactions. The goal update and its
transition routine both ask `sub_83315808` when the stoppage will finish. When the time remaining reaches the
transition lead in `0x83CBA564`, Jailbreak starts and both callers receive the same deadline, the start tick
plus `kBenchCut`. The director counts its transition lead back from that deadline. A skip (+22) bypasses
the extension.

Seven ticks before the camera cut, the scorebug update in `sub_829BCC18` requests the native hide path
after the call to `sub_829B3D70` at `0x829BCC40`. This lets the HUD finish its exit before the opening frame.
The normal HUD decision resumes on a skip or when the shot ends. The bench goal card uses its own script.

The bench choice happens earlier, on the first stoppage tick. The two calls to `sub_834D3260` from the goal
handler `sub_834D4188` can request a script that goes directly to replay. Script 16 can even target the
defending skater on a deflection. With a pending offline release, pass the credited scorer and request script
13 for home or 18 for away. The game's lookup `sub_834D21C8` maps identifiers 53 and 54 in `nis/scripts.bin`
to those two scripts. STORYTELLER (state 10) plays the corresponding `GC_NHL11_grp_generic_02` bench
animation and replay. The game still selects the appropriate skating direction, handles the goal card and
honors skips. Verify the card visually as well as the script log. In a Mac Play Now capture, script 18
played the bench animation without a card. A repeat with the same script and scorer displayed both.

The sequence binds the released player, goal scorer and another on-ice teammate to the roles. If the scorer
has already changed lines or has no usable skater pose, another on-ice teammate takes the lead. Each actor's
initial skeleton supplies the proportions and handedness. The render pass temporarily replaces pose pointers,
the door angle and other skaters' visibility, and scopes the camera overrides to the rendering thread.
Stoppage ticks drive the animation. The skaters and camera continue moving until the cut to the bench. The
sequence is compiled into both clients. It requires no changes to `nis.big` or to the Play Now helper.

To check it in Play Now, enable Jailbreak and score while serving a single minor. Look for the two teammates
knocking on the moving panel. Check the far skater in profile as well as the scorer. Both should keep their
chins up and watch the player through the glass, then follow the step down through the glove taps. Check that
the thumbs stay up through contact and the scorebug stays hidden throughout the shot. Confirm the
heel lifts, the front blade clears the kickplate and both knees track with the skates. Watch the scorer's
extended leg for a continuous line from the shin into the boot. During the knocks, check that the carrying
glove follows the forearm without a sharp bend at the cuff. Check that each glove stays halfway along
the shaft as the players fall into single file and the cut precedes the scorer's second push. The scorer
in the bench log should match the first teammate after `with` in the camera log. Check the lead skater’s jersey number
against the bench fist bumps and goal card before replay. Switch sides and repeat. Skip during the shot and confirm the face-off camera
returns. A power-play goal and a shorthanded goal with the rule off must leave the broadcast unchanged.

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

HUT: `tools/content/hut_cards.py` cards no PWHL player (it stops if one would get a card) but gives its 12 teams logo
and jersey cards and puts them in `fcc12_leagues` as league 16. My Collection gets a PWHL tab
(`tools/content/ui_patch.py` `HUT_PWHL_TAB`; the client lists league 16's teams and names it, see
[zamboni-hut](../servers/zamboni-hut.md)).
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
(they were zeros before, which the game ignores). The converter takes those zeros on a roster save too: until
2026-12-22 it refused them, so rosters the 32-team upgrade had rewritten before the PWHL update stayed on the old
layout (`[pwhl] ... cannot read (2456984 bytes)`, then `[roster] ... a roster save of another size`).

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
  skaters, Jailbreak and a camera on the penalized roster slot after a shorthanded goal), `-Rules 0` as the control.
- `tools/tests/test_old_roster_upgrade.ps1 -SaveSize 2697804 [-Pwhl -Save <RosterFile>]`: the converted / upgraded
  roster save loaded by the profile's sign-in, no "damaged" popup. 2026-12-17: PASS both.
- `tools/e2e/otp_match.ps1 -Versus -GameRoot <PWHL game> -Env NHL_PWHL_RULES=7,...`: an online Versus match on the
  PWHL roster, no rule line. 2026-12-17: PASS (150 s of play). The first attempt hung both copies at boot before their
  first frame (one logged 76 `tw/td trap hit (type 22)`); not reproduced in three runs since (logs in
  `out/pwhl/online-versus`).
