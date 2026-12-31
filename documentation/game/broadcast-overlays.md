# Classic Broadcast overlays

The community update "RinkSide Classic Broadcast 0.33.7" restyles the match presentation: scorebug, matchup and
opening, goal card, recap, replay, call banners, shootout bug, intermission, stats pairs, plus the replay wipe and
transition videos and a new opening video. It came as a `game/_mods` folder (12 overlay archives, 5 videos). This page
is how it ships as RinkSide's own overlays.

Summary
- Content only: no engine code. The files go in `<game>/_mods` (served over `_compiled`), so they ship in the roster
  pack (`fe/`) and the art pack (`rendering/`), like the PWHL merge's files, and online stays on (packs are not mods,
  [mods.md](mods.md)).
- Tool: `tools/content/broadcast_merge.py` checks the update against our overlays and writes the merged files.
- Test: `tools/e2e/broadcast_check.ps1`.

## Files

| File | What the update changes |
|---|---|
| `fe/ion/game/overlays/overlay_0.big` | scorebug: team codes, power-play strip ("5 ON 3"), shots last PP, "THIS GAME" stat panels (hits, faceoffs, SOG; `NHLGameServices` / `ION_RosterManagement` reads) |
| `overlay_1.big` | matchup / "NHL ON RINKSIDE" open: arena, city, club and logo pieces (4 new 256x256 textures) |
| `overlay_2.big` | goal card: power-play / shorthanded / empty-net / penalty-shot goal headlines, assists, starting goalie |
| `overlay_23.big`, `overlay_24.big` | recap and replay bugs (`rsRecap`, `rsReplay`) |
| `overlay_26.big`, `overlay_32.big`, `overlay_34.big` | call banners (icing, offside, face-off, delayed penalty: `rsCall`) |
| `overlay_27.big` | shootout scorebug: rounds, shooters, goal / miss marks (`rsSO`) |
| `overlay_33.big` | intermission card (`rsBreak`) |
| `overlay_58.big` | opening crests; plays `fe/movies/ntsc/rinkside_open.vp6` (new file) |
| `overlay_64.big` | stats pairs (`rsPair`), PWHL-aware (`rsPwhlMatch`) |
| `fe/movies/ntsc/replaywipe.vp6`, `rendering/transition/transition_{eas,replayin,replayout}.vp6` | replay wipe and transitions |

The scripts only read game state (stat queries, team art); they set nothing the simulation uses, so online matches
cannot split over them.

## How it was made, and the check

The update's overlays were made from our pack's (the ones `tools/content/pwhl_merge.py` put in `_mods`): every
archive entry of ours is in theirs byte for byte, and every instruction of our movie scripts is in theirs, in order,
in the same script block (they inserted code; that moves our bytes, so a byte comparison does not work: the tool
compares disassembly from `tools/re/apt_disasm.py` with addresses and numbers left out). Measured 2026-12-19: 12 of
12 archives keep all of ours, +118 to +17,469 instructions each.

    python tools/content/broadcast_merge.py --ours "<game>/_mods" --broadcast "<update>/game/_mods" --out <folder>

It stops (FAIL lines, nothing written) when a file is missing, unknown, not a VP6 (`MVhd`), when overlay_58 does not
play the new opening, or when anything of ours is not in theirs: then our overlays changed after the update was made,
and the update must be redone on the new files (or our change added to theirs).

Our startup patches still go on top at every launch, because `branding_assets.cpp` `Source()` reads `_mods` first:
the RinkSide logo redraws (`kSlots`, `kScore*`) and the spectating tag on `overlay_0` / `overlay_27`
([../online/spectating.md](../online/spectating.md)).

## Scorebug behavior

[The startup pass](../../shared/frontend/broadcast_art.inc) updates the cached copies of the
combined Classic and PWHL overlays, including when `NHL_NATIVE_MENU_THEME=0`.
User overrides and unfamiliar movie revisions keep their own scripts.

- The Classic and PWHL goal panels split the English clock message on ` - `.
  Ordinary goals have three fields. A special-teams or empty-net goal adds a fourth,
  as in `ANA Goal - B. SENNECKE - PP:  L. CARLSSON, M. GRANLUND - 0:47`.
  Both panels join the two middle fields before splitting on the colon. The tag stays
  with the scorer, the names follow it, and the last field supplies the time.
- Classic accepts both `5-ON-3` and `5 ON 3`, with the same handling for 4 on 3,
  regardless of case. The game supplies the displayed text and countdown.
- Only Broadcast and True Broadcast show the opening lines and defensive pairs.
  The clock reads the Visual camera setting (menu indices 4 and 5) while the panel
  is visible. Switching away hides the current group on the next update. The
  rundown keeps its timing so later faceoff stats still appear on schedule.
- PWHL games use the same shootout board as Classic, including both clubs' crests,
  scores, shooter lists, round number, goal and miss marks, and extra attempts.
  The game supplies the number of regular attempts and reuses the last slot in sudden death.

The in-place edits require the unpacked Apt movie in BIG entry 0 to match the known
length and FNV-1a value. For `overlay_0.big` these are 213940 and `0x243e8685`.
For `overlay_27.big` they are 102892 and `0xb41773af`. Before changing a guard,
disassemble the new movie with `tools/re/apt_disasm.py --raw`. Remap the action
ranges, jump targets, string pointers, camera expression, rail endpoints and text sizing.

## Native RinkSide artwork

With the native theme enabled, [broadcast_art.inc](../../shared/frontend/broadcast_art.inc)
styles the cached movies after the EA logo pass and before the spectator tag is added.
The client leaves the installed roster pack alone. Movies without the corresponding
Classic clip and files supplied by user mods keep their own presentation.

- The regular and shootout clocks load a white RinkSide emblem inside their respective
  scorebug clips. The matchup, replay and intermission marks use a 1024 × 256 texture
  with a corrected horizontal texture transform. The recap uses the round emblem.
- Overlay 26 uses the red emblem for WaitingForUser. Overlays 32 and 34 use a whistle
  for the default warning, including delayed penalties. The existing scripts still
  select offside, icing and face-off by message. The 512 × 512 texture keeps the league
  crest in its original quadrant and contains three 256 × 256 icon cells.
- The translucent offset copies of scoreboard and call text are hidden. The original
  fields still receive the clock, scores and localized messages.
- In the Classic scorebug, a red header names the team on the power play.
  A special strength replaces POWER PLAY in the header.
  The countdown sits below the header, separate from shots on goal. Both
  directions of the shots column animation use the wider panel's edge.
  The two team branches replace only their color assignments. The game still
  computes the advantage, remaining time and shot totals.

Edit the SVGs under `shared/assets/branding` and run `node tools/content/export_menu_logos.cjs`
with `@resvg/resvg-js` 2.6.2 available to refresh the embedded PNGs.
Set `NHL_NATIVE_MENU_THEME=0` before launch to compare the pack's original styling.

## Replay transitions

The [VP6 bridge](../../shared/media/vp6_bridge.cpp) recognizes the Classic roster
and art pack versions of `replaywipe.vp6`, `transition_eas.vp6`,
`transition_replayin.vp6` and `transition_replayout.vp6` by path and size.
[The wipe renderer](../../shared/media/broadcast_wipe.h) draws a white RinkSide
emblem on a dark puck between moving red panels. It renders directly into
the guest's YUV planes, without a second
compression step or a baked-in replay title. The game's alpha track still
reveals the live picture. Its timing and audio are unchanged. The two frame
sizes are 1280 × 720 and 1024 × 512, both displayed at 16:9.

Arcade Threes uses [a star transition](../../shared/media/threes_wipe.cpp)
for the 1024 × 512 replay movies with alpha. The publisher takes the frame
index from the decoder before the recycled slot receives its new timestamp.
The star and title replace the colour planes on Mac and Windows. The movie
still controls transparency, audio and skips. The Threes scorebug and the separate `rsReplay` badge stay hidden
during replay, including when the native HUD reports itself visible.

For highlights, the Classic recap movie reports its live `rsRecap.heading.line.text`
and `rsRecap.copy.line.text` through `RSgrid:recap ` while its alpha is positive.
The bridge clears this input on fade-out and expires it after 120 ms without
an update. Each wipe starts fresh and accepts a caption during its first quarter.
The [caption renderer](../../shared/media/broadcast_caption.h) fits those lines
to the center in Barlow Condensed and Archivo, replacing the puck and emblem
for the rest of the wipe. A lone line is centered. The panels stay open longer
without extending the movie. Empty fields keep the standard logo version.
Text arriving after the cutoff stays on the native card when the wipe clears.

The recap, replay, intermission, goal and stat movies use a sibling clip to
hide their Classic graphics during a wipe. The clip checks `RSgrid:?wipe` via
the synchronous Apt reply path. Only visibility changes, so the original
animation and data updates continue. The flag clears at the tail of the mask
and expires after 100 ms without a published frame if a replay is skipped.

User mods, other movie revisions and the separate opening video keep the
standard decoder. Check the dimensions, mask and frame counts before adding
a new pack revision. To check in a match, watch a goal replay both through
the end and with a skip, then check the period-break highlights and confirm
the recap reappears when the puck clears.

## Test: `tools/e2e/broadcast_check.ps1`

```powershell
powershell -ExecutionPolicy Bypass -File tools\e2e\broadcast_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> -Merged <merge --out>
powershell -ExecutionPolicy Bypass -File tools\e2e\broadcast_check.ps1 -Exe <nhllegacy.exe> -GameRoot <game> -Control
```

A light copy of the game root (junctions, hard links; real folders only on the merged files' paths) gets the merged
files in `_mods`. One offline Play Now match (`bench_playnow.ps1 -Classic`, 640x360) with forced events
(`NHL_TEST_EVENTS` goals at 600 / 1800 live ticks and the clock run out at 3600; `NHL_3V3_TEST_PENALTIES=0g1` a minor
and a power-play goal) and `NHL_LOG_ASSET_OPENS=1`; 40 shots over 240 s. Checks: live play, no exit / dump, the goals
counted, each overlay the match opened came at the merged file's size (or its generated copy's), the generated
`overlay_0` / `overlay_27` hold the broadcast code and `rsSpecPatched`, no `[branding]` / `[spectate-ui]` patch left
stock. `-Control` plays the same match on the root's own overlays (shots to compare; the broadcast-code check is
reversed). Report: `out\broadcast\<tag>\report.txt`, shots `play_NN.png`.

### Scorebug checks

Check both teams on the installed combined pack and repeat with the native theme disabled.

- Compare even-strength, power-play, shorthanded and empty-net goal messages with
  `NHL_APT_TRACE=1`. Verify the scorer, time and both helpers against the logged
  `MESSAGE` field. Follow an assisted goal with an unassisted one to check for stale names.
- For two live minors on the same side, pass
  `NHL_3V3_TEST_LIVE=1,NHL_3V3_TEST_DELAYED=1,NHL_3V3_TEST_PENALTIES=00,NHL_3V3_TEST_GAP=170`
  to the offline Play Now rig's `-Env`. Whistle timing and goals determine whether
  the minors overlap. When they do, check the change to 5-on-3, the countdown,
  the return to a single advantage and expiry.
- Watch the opening in a non-broadcast view, then switch between both TV cameras
  and a non-broadcast view while a line is visible. Check that the normal goal,
  penalty, power-play and stat panels still work in each view.
- In a PWHL shootout, check pending, scored and missed attempts on both rows,
  the lineup and next shooter, a regulation decision and a tie going to extra attempts.
