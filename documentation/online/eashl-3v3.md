# EASHL 3 on 3

A Team Play session made in the EASHL lobby with OTP Club Rules on can be made with **Format: 3 vs 3**: three
skaters and a goalie a side, 8 players at most, C, one D (left or right) and one wing (left or right), played outdoors with the
EASHL center ice.

## Live format changes

In a standard Club Rules lobby on the updated Rust Blaze server, the host opens Lobby setup
with Back / Select (F6 on keyboard) at Side Select. Move left or right, then apply or cancel.
Going to 3v3 returns all players to the middle, including ready players. Going to 5v5 preserves
the picks. Period length and other session settings stay as created. The board shows the format
and player count. A taken wing or defense position marks its counterpart unavailable in 3v3.

The screen patch in `online/client/lobby/coop_versus_assets.inc` listens for a change of the joined game's
Skaters value using the same native query as the position check. The screen clears a ready
player's position through the arbitrator before returning them to the middle. Session settings
are never driven by simulated direction presses. The server reserves room to expand a standard
8-player session. The browser and join checks still cap 3v3 at eight. Other server versions
do not expose the host control.

## Club matches

A club picks 5 vs 5 (the default) or 3 vs 3 in its dressing room before it searches for a match. The match then
plays as a 3 on 3 lobby session does (the parts below), except for the rink: a club match stays in the normal EASHL
arena, as in 5 vs 5 (`three_on_three.cpp` `Outdoors`).

| Piece | Where |
|---|---|
| The Format choice in the dressing room, its lineup check (C, one D, one wing, G: 4 at most) and how the room's members share it | `tools/content/ui_patch.py`, [ui-scripts-and-assets.md](../re/ui-scripts-and-assets.md) |
| The room's format on each copy: setting 100 of `ION_OnlineSession.SetClubMatchupSetting` / `GetClubMatchupSetting` | `online/client/lobby/club_format.cpp` (`sub_832F4870`, `sub_832F4808`) |
| The search (`sub_82EFCA60`, the club quick match) gets one more matchmaking rule, `Skaters` "3"; a 5 vs 5 search has none, as older builds | `online/client/lobby/club_format.cpp` (`sub_82E7CA00`) |
| The server pairs 3 vs 3 clubs with each other only; the game carries `Skaters` "3" | [blaze.md](../servers/blaze.md) |

Club practice and club challenges are always 5 vs 5. Logs: `[club-format] dressing room: 3 on 3`,
`[club-format] club search: 3 on 3`, then `[3v3] session: 3 skaters a side`. Rig: `tools/e2e/club_3v3.ps1`.

## Arcade Threes in Drop-In

From **EASHL → Lobby**, open Team Play and create a game session. Leave
**Use EASHL Player** on and choose **Format → Arcade Threes**. This lets individual
players use their created pros without belonging to a club. Each side has a centre,
one wing, one defender and a goalie. AI fills the empty positions.

Look for **Threes Arcade** in the [session browser](community-lobby.md).
Use matching Threes builds for every player. The launcher release check alone
cannot tell whether another client understands this format.

The native Format row uses integers. The game sends `Skaters=33` for Arcade,
`3` for regular 3v3 and `5` for 5v5. Arcade requires a joined mode 3 session
with `ClubRules=1` outside club practice. Its format stays fixed through Side Select.
Club searches retain the normal 3v3 and 5v5 choices.

- The opening unit stays on the ice. Both teams use the game's no-line-change
  fatigue model, including faster energy recovery at low effort.
- Offline and EASHL Arcade Threes keep the starting goalie in net. Manual pulls,
  delayed penalties and late deficits cannot add an extra skater. A lopsided
  score cannot trigger a backup substitution. Injuries, stick breaks and
  forced stick drops are disabled so skaters never wait at the bench for
  replacement equipment.
- Each period begins with a contested centre draw. At other restarts both teams line up on their own
  side of centre. The defender starts six metres back and the forwards start wide, 1.5 metres
  from the boards. The defender already owns the puck
  during the one-second hold so the follow camera frames the defending team before play resumes.
  Skaters start from rest and accelerate over their first strides.
  The conceding side gets the puck after a goal. Other stoppages transfer
  possession to the team opposite the last owner, with alternating restarts if there was no owner.
- Tripping, hooking, slashing and delay of game use the native delayed penalty shot.
  A touch by the offending team or any whistle ends the advantage and awards the pending shot.
  The fouled skater shoots, with the opposing centre as fallback for delay of game.
  Contact penalties, fights, offside and icing are disabled. No skater goes to the box.
- Skip the broadcast intro and pre-draw stories. Keep the on-ice celebration
  for at least five seconds unless skipped. Follow it with the skippable goal replay
  without a trip to the bench. Leave the arena announcer and rink sounds enabled.
  The commentary filter applies only to the match and leaves saved volumes intact.
- Offline and EASHL Arcade Threes start each period at 3:00 and count down in real time.
  The simulation uses 180 seconds per period and 30 ticks per second of live play.
  Both use the High Impact preset. The rink builder and the rules reset apply
  `kHighImpact` to match-local settings. The style index at +348 selects tuning
  tables, but the Play Now settings screen also changes individual fields,
  including game speed at +76 (5 for High Impact, 4 for Simulation, 3 for
  Hardcore Simulation). Threes skips that screen. The offline picker supplies
  skill at +0 and Drop-In uses the session skill. Neither changes the profile.

  To verify the preset, compare the 96 big-endian words at `*0x83C1D218`
  (offsets +0 through +380) on entry to `833DBA28` at the opening faceoff.
  Use the same teams and difficulty in three fresh Play Now matches, one per
  style. Keep the High Impact value at each offset that varies across the
  three matches except for the auto-pull override at +360. Check for zero
  at +12 (offside), +16 (icing), +24 (injuries), +360/+364/+368 (auto-pull)
  and +372 (stick break frequency). Check the `[arcade]` log for style 0,
  the selected skill and speed 5.

  To test the goalie lock offline, set `NHL_TEST_EMPTY_NETS=1` and
  `NHL_3V3_TRACE=1` and let both CPUs play. After 60 consecutive live ticks
  check for `[arcade] kept goalie` for both teams. Repeat after several
  unanswered goals and compare the player indices with the opening pair.
  In regular Play Now the same test should show the normal goalie pull
  prompt. The goalie may wait for the puck to clear the zone.
  Metal and Vulkan display one referee
  and preserve the saved crew preference.
- [Game Informer](https://gameinformer.com/games/nhl_18/b/playstation4/archive/2017/06/21/game-informer-nhl-18-preview.aspx)
  reports 75% of regulation size. RinkSide interprets this as the rectangular area and uses
  **170 × 75 ft** (51.816 × 22.86 m). The exact NHL 18 lengths are unconfirmed.
  The boards, goal line, net and goalie move 15 ft inward at each end.
  Both benches move five feet toward the ice and keep their original seat spacing.
- Threes uses three native ice textures. Slot 0 (`ice_lines_*`) holds the clean
  `shared/assets/branding/threes-ice.png` sheet, with 2,048 texels along its length.
  Sponsor panels sample this sheet using the same coordinates. Slot 1 (`centerlogo_*`)
  uses the transparent `threes-center.png` badge with a silver RinkSide emblem at
  1,024 × 1,024. The shader fills transparency with white, so the client fills the corners
  with the matching part of the sheet and filters the badge before compression.
  Slot 2 (`ice_cline_*`) continues the sheet’s centre stripe across the badge. Each
  texture has its own mipmaps. All three use `ColorFit::Projected` to normalize the
  compression axis and avoid halos on high-contrast edges at every zoom level.
  The ice mesh keeps the centre square intact when the rink narrows. Keep the plain
  dashers and ice changes out of the branding cache.
- [Operation Sports](https://www.operationsports.com/nhl-18s-threes-mode-fun-return-arcade-hockey/)
  describes the smaller sheet, simplified rules, shots and optional scoring variants in NHL 18.
  [EGM](https://egmnow.com/nhl-18-review/) describes possession after goals.
  Drop-In Threes skips the coin toss and plays to seven with MoneyPuck enabled.

The rink builder `83405FD0` updates board planes. The guest also caches half lengths and goal
lines in separate translation units at boot. `Resize` saves the original values for the match
and restores them when `8289F930` releases the settings or the next regular game builds its rink.
Rebuild the derived goal areas as well as the net anchor. A visible net alone does not move
the area where the game checks a scoring play.

The normal rink builder derives the straight board planes and all four corner
centres from the live width and length. Some routines, including the movement
predictor at `83386A38`, take the live half-width but halve their own copy of
the full length. Set each matching width/length pair in `kRinkLengths` for the
same lifetime as the half-lengths. The international width override is needed
only while the guest constructs the rink. Check the positive side and end planes
at `83C8495C` and `83C84984` (11.43 and 25.908 m) and the corner offsets at
`83C84988` and `83C8497C` (2.8956 and 17.3736 m).

The native contact pass calls `8337B608` from `8342B438`. Its zone test
(`833FA950`) reads the four corner offsets above. Its board query
(`83401C30` → `83401808`) reads the active half-width and halves the
length at `83AC8AA4`. Set these inputs before rink construction.

The animated player bodies have a separate wall. The guest assigns it
body ID 47 at `83351478`. Its shapes come from `gamedata/anim/anim.cba`.
The regulation side face is at 13 m even if the puck plane already reads
11.43 m. In offline play the game opens the bank as Play Now starts,
before the team picker. Send `RS3:select` from the Quick Modes callback
before entering Play Now. Only the bank uses this early selection.
Gameplay requires `RS3:commit`. Menu reset clears both states. Online
uses the joined Drop-In game's Arcade flag.

`ResizePlayerBoards` transforms a private copy for the open file handle.
Use `tools/re/cba_parse.py` to inspect the little-endian GD records. Each
of three sets contains 47 board boxes. Half extents start at byte 48
and translation at 208, in centimetres, X across the rink and Z along it.
Move each side in 152.4 cm and each end in 457.2 cm. Shorten the straight
sections, keep the bench openings at their original longitudinal positions
and translate each corner as a unit. Move the inverse bind transform of
each matching `part_board_` record with its boxes. This requires projecting
the displacement onto the rotated axes. Leave the floor, nets and player
shapes alone. Fall back to the original file on an unrecognized layout.

For a regression check, play CPU vs CPU in Play Now and Quick Modes →
NHL Threes. Check for the resize log only in Threes. Compare body 47
contact count (+88) and pressure (+84) at `8342B4C4` with the separate
board contact passed to `82DBF450` at event +20. Trace board sound requests
to `82DBEE88` from `82DBF194` and check its return value. Measure each
accepted event's X/Z against the appropriate straight or corner. Ignore
ordinary player hit sounds from `82DBF270`. A correct Threes check
should sound at the smaller glass even if neither skater reaches the
regulation wall.

Run `tools/e2e/otp_match.ps1 -ArcadeThrees` and compare with `-ThreeOnThree`.
Only Arcade should report 141 volumes on 30 parts. Inspect both client logs
for the joined format before rink construction.

Offline and EASHL Arcade Threes use the native High Impact preset for
body checks, including checks along the glass. The paired resolver
(`835A4258`) uses the original matchup score (`8359FE68`), hit power
(`83588BF8`) and relative speed (`834EA7A8`). The smaller collision
shapes determine where the players contact the boards.

A win needs a score above `gScoreForWin` (0.65 at `835A4460`). The
big-hit path tests power against `gSpeedForBig` (0.70 at `835A4538`).
The game can downgrade the reaction when relative closing speed is
below 0.175 m per tick. Both players receive the same power at +156.

To verify, trace the paired results at +64 after
`835A4258`. A big win returns 0 for the hitter and 4 for the target.
Check accepted pairs separately from repeated approach predictions.
Trace the copies at `8357F1C8` returning to `83594644` and `83594690`
or `83588A74` to verify what reached the players.

Two hit paths can still publish a world-space root past the glass. At
`8358C8C8`, check only the animation and collision callers (`83357F60` and
`8342CAE8`) for an active skater during play (SITCOM 4) and after a
whistle (5). A goal stops the clock before the last hit finishes.
Animation can keep advancing both skaters after the collision job
stops publishing their positions. Reserve the live-play check for
scoring a new hit. Keep the centre of the skater at least 12 inches
(0.3048 m) inside the built perimeter, including
the arcs. Keep the extra three inches during contact as well.
This is a skater inset. Leave the shared board planes and puck radius alone.
Keep the caller's transform (r30 or r31 +32) and the current
trajectory sample (+48) together. Leave the previous sample
(+64), velocity (+80) and normal skating alone.

A pin release can also advance the root by 0.89 m in a tick while the
skater's velocity is under 0.2 m/tick. For a step away from the boards
starting within 1.5 m, use the previous position plus the game's velocity
if the step exceeds 0.45 m, velocity is below that limit and the vectors
differ by over 0.25 m/tick. The direction test uses its own offset.
Reusing it for the position correction on an incoming check can place
the skater 1.5 m inside the rink during a pin. The collision job can
skip publication on that tick, so the animation result must already be
valid on its own. This is specific to the two publications above.
No separate pass adjusts skaters before AI or after simulation.

The skinning queue can already contain the penetrating pose. At
`83619A68`, use the interpolated hips and shoulders to detect penetration.
Use the same one-foot hip clearance. Measure the shoulders at the
upper arm pivots (81 and 112) with five inches (0.127 m) of pad clearance.
The clavicle origins (80 and 111) are too close to the neck to detect an
outer shoulder slipping through the glass. Apply the correction to the
whole pose before restoring pin spacing.

Keep fitting both skaters during the whistle, the broadcast sequence
(10) and the transition back to the draw (2 and 3). The first two
ticks of the new formation can still show the outgoing animation.
Fit those poses before saving the planted lineup. During playback
use only the displayed joints for board and pin clearance. A recorded
pose can be several metres from the current simulation body.
Never move that body to match the replay.

Taper the head-on hip spacing from 0.48 m to zero at 0.75 m of lateral
separation. Restore at most the separation lost to the wall correction.
In states 4 and 5, after pair spacing, check for a stale launch in
hit reaction 67 only.
Within 1.5 m of the boards, the visible hips may follow a discarded
animation trajectory for several frames while the physical skater
remains at the glass. Use the closest point along the segment between
the previous and current physical positions. Allow one foot of horizontal
lean beyond this segment. Translate any excess out of the submitted pose
and recheck shoulder and hip clearance. Apply this last so it cannot
push a nearby player. No correction feeds into the physical samples.
Never move a skater in response to the stride of a skate. Feet, stick blades or equipment may still extend
past the glass. Record the visible pose and the trajectory separately.

The corner builder (8359E7F0),
movement limits (835CF688) and puck visibility test (83658D50) all read their own
half-length values. In particular, the board intersection and offscreen indicator
use 83D254D4, which must be 25.908 m while the short rink is loaded.
The current on-ice slots are at team +424.

Restore the stick contact flag at 83C902AD along with the original dimensions. The title
normally masks stick contact with the boards in 83412C40.

The follow presets handled by `8343B6D0` store the two end limits in feet.
The Threes camera stops 15 ft sooner in each direction. Its target stays unchanged
in the middle and the preset still controls the pan, angle and zoom. Test both ends
with `NHL_CAM_PROBE=1` and check the logged limits as the puck moves behind the nets.

The bench position helper `83582C90` supplies the seat to the initial placement
(`83591970`), live updates (`835A3020`) and animation (`8332F850`). In Arcade Threes,
move its returned X coordinate by the same side inset as the bench mesh. Keep the
backup goalie's offset and leave the non-seated roster entries alone. The venue uses
centimetres and the opposite axis convention. Preserve the first 35 ft on either side
of centre along the boards, then shorten the straight section up to the corner. This
keeps the end seats inside the glass partitions.

Use line zero at 833C25B8 even after a whistle. Skip the change decision at 83409958
before skaters head to the bench. For both teams the query at 83514D50 returns false.
This selects the native fixed-line branches in 83386B98 for energy loss (8350BD80)
and recovery (8350B960). The latter uses gNoLineChangeEnergyIncScale at 8350BCA4.
The user’s team settings stay intact.

At a possession restart, `833B7730` stores the release tick at draw +40.
Limit speed and displacement to zero during the hold and at release. For the
next second allow 0.014 m/tick more each tick. Apply this once at the start
of each simulation A tick (`8340A670`). A render pass can batch different
numbers of ticks on each peer. An extra correction at the end of a pass
can therefore change different ticks. Compile the Threes movement math
with floating-point contraction off so arm64 and x64 round the squared
lengths and the corrected positions at the same steps. A period-opening faceoff
retains its normal skating path.

The match requests a native skip at `834D536C` for the introduction and
pre-draw stories. Unskipped goal reactions get at least 150 ticks. The two goal requests
to `834D3260` select script 16, which goes directly to replay. The normal skip
button still works. In `82460570`, decline only the English play-by-play module
(79B7) and pass the arena speech module through.

A delayed penalty lives in the guest rules at offsets 67–68 and 80–84. Whistle `83481038` routes
it through `83485F90`, whose own reason 4 whistle must pass through once.

Both offline and Drop-In Threes compare the running period index at game state +436 with the
last period that completed a centre draw (833DBA28). The field at +432 stops advancing
at overtime and also encodes penalty shots. Ignore attempts when recording a draw and
clear the remembered period on a new rink.

The simulation hooks live in `shared/gameplay/arcade_threes.cpp`. The existing placement
hook in `online/client/spectating/c1_capture.cpp` runs the restart before the referee can
receive the puck. Keep the phase-1 checkpoint and set both puck positions via `833B7428`.
Hold in phase 2 for 30 simulation ticks. Reset each skater's draw state and trajectory
throughout the hold so neither centre moves into a faceoff stance at the boards.
Leave the simulation animation jobs running. Skipping a skater update also
loses the placement correction. At `83619A68`, allow two playback ticks for
the previous poses to clear, then reuse each skater's first planted pose for
the rest of the hold. Ease into live playback over at most eight submitted
frames or six simulation ticks. The buffer is local to presentation and never
enters the relay checkpoint.

During this possession hold, `83467E18` clears the cut-in flag in the render copy
at director +428. The gameplay view should already be visible before release.
Period openers, celebrations, replay playback and penalty attempts keep their own
camera decisions.

After the draw assigns controllers in offline Threes, `83521318` transfers a free
controller from a forward to the unclaimed defender on each side. Check that
player +0x22C and controller +2 refer to one another and kind +3 is 255.
Keep position locks, other local controllers and EASHL pro assignments intact.
The synchronous skip loop at 8335EF88 has no ticks, so release immediately there.
Release the previous carrier via `8337DC88` before puck placement. Call `83312A48`
for the defender before entering phase 2. Both the owner index at puck +180
and the carrier pointer at 83C85EE0 must agree with the defender throughout
the hold and after `833CDC10` releases both teams. The normal camera tracks the
carrier during this time. Compare the player and owner in the formation and
restart logs on both sides of a goal. Check that
all skaters can move when released even when a replay is skipped.

Run Blaze conformance to verify that a browser can distinguish regular 3v3
and Arcade in one room. Use `tools/e2e/otp_match.ps1 -ArcadeThrees` with the usual rig paths
to check that both clients join the same created-pro game. For a visual check enable Four officials, watch the opening draw, score on each
side, freeze the puck and play through intermission. Expect a single referee, one opening draw per period,
then wide restarts with the defender in possession. Check that no ad rectangles cover the ice,
that both nets sit inside the end boards and that shots crossing either line score. Force a
whistle during advantage with `NHL_TEST_WHISTLE_MINOR=1` and `NHL_TEST_WHISTLE=96`.
With `NHL_3V3_TRACE=1`, compare complete units after a goal and a long shift.
Skate into the corners and behind both nets while carrying the puck and during contact.
Pan along both benches. Check the first and last occupied seats against the glass and
the middle seats against the bench plank, including after a restart.
Glide parallel to each wall through the corner at a steady speed. Compare
the frame-to-frame travel with Play Now and with open ice. Watch for alternating
short and long steps as the camera tracks the skater.
Pin a skater along the bench wall and in a corner, then release with the stick neutral
and again while skating parallel to the boards. Check the next half second for a
sudden jump toward the slot. Compare +48 against +64 for both players and
watch their visible positions through the release. Repeat with a check behind
each net and a third skater joining the pin. Look for centres crossing, an
outward velocity at the wall or a pose sliding through the checker.
Check that skaters can turn and build speed away from the boards.
Trigger a goal during a check along the glass. Record both skaters
from the last live tick through the celebration, replay and restart.
Compare the submitted hip and shoulder positions with the rounded
rink boundary throughout. Check physical positions separately during
states 4 and 5. Sampling only while the clock runs misses the failure.
Watch a loose puck behind the near net. The native indicator should appear as the
boards conceal it and fade once the puck is visible. Score at each end, watch one
replay through and skip another. Check for 3:00 at the first and second draws,
one second per second in live play, and no countdown during the replay.
Check that the gameplay view (director +501) stays on and cutaways (+507)
stay off throughout the hold. Check for planted skates and a smooth first
stride even with the left stick held forward. Alternate the side receiving
the puck. The free defending controller should already be on LD or RD,
and switching players should still work after release. Check the public address audio on goals.
Verify that the normal sheet, ads, commentary, intro and crew return in the next regular match.

#### Verification scope

The Rust Arcade Drop-In check covers room labels, settings on eight clients,
the ninth join refusal, the advertised capacity and the Team Play control.
The separate club checks cover standard 3v3 and 5v5. A diagnostic
Apple Silicon build exercised the rules in an offline exhibition with three skaters per side,
a virtual controller and scripted goals and delay of game. The scoring run recorded one
contested drop and five restarts. Each hold lasted 30 simulation ticks. Each restart
put both goalies in front of their nets, the defenders at ±6 m and the wide skaters
at ±9.93 m across the rink. The puck stayed with the intended defender through the first 15 live ticks. A reason 7 whistle awarded one
pending penalty shot while the fouled team still held the puck. Both teams returned
to their opening units after the attempt. All six skaters used the fixed-line energy path.

Two native Mac runs showed 13 skaters and the backup goalie on each bench. The skaters
sat 0.671 m apart and kept their positions after each side scored.

A two-client Drop-In game through the menus, intermission, all four penalty types and
replay restores still need verification.

## Arcade scoring and scorebug

EASHL Arcade Threes always plays to seven with MoneyPuck on and Win by Two off.
In offline Goal Limit games a team must reach or pass the target. With Win by Two
enabled it must also lead by at least two after applying both teams' score changes.
Start another three-minute period at each horn until then,
even if one team leads. In Periods a lead at the third horn wins. A tie starts
sudden death, with extra periods until the next goal and no shootout.

### Offline rematches

Rematch reuses the arena and bypasses the rink builder. The native reset
in `8341CA80` calls `8331E470` with return address `8341CC50`. On this path
an offline Threes game runs the same `BeginMatch` as a new rink. It keeps
the confirmed lineup, difficulty and scoring options. It clears the final
result, pending score animation and previous puck ownership, starts a new
puck queue and allows a contested opening draw even after a first-period win.

To check, finish a first-to-five game and choose Rematch twice. Each game
should show the same target, a 0–0 score, 3:00 and an ordinary opening puck.
Use `NHL_TEST_WHISTLE=178` to stop play at 2:58 and check that play restarts.
With `NHL_TEST_THREES_SEED=29` and MoneyPuck on, three unanswered goals
give one, two and two points. Check that the third one ends each game.

### Puck queue and presentation

With MoneyPuck off every goal counts once, the shadow keeps its ordinary colour
and the queue is hidden. With it on, the large left puck under the score is in play. The smaller three preview the next
goals from left to right. A grey puck adds one and always opens the game. Orange
adds two or three. Blue adds one and takes the displayed value from the opponent,
stopping at zero. The scored puck keeps its shadow through the celebration and replay.
The next colour appears when the game sets up the next draw or free start.

The scorebug hides after the goal and during replays. On the first camera cut
after the celebration, the centre display counts up the scoring side first,
then counts down any deduction. The star transitions into and out of replay.
Skipping to the next draw clears any pending count. Period games light one teal dot per period and show OT in sudden death. Goal races
show the target below the clock.

`shared/gameplay/threes_score.cpp` derives the queue from the Drop-In game ID or a
fresh offline seed. A C1 checkpoint can carry a `PCK1` tail with the seed, goal count,
home score and away score. The optional 16-byte `RST1` extension after `PCK1`
stores the last contested period, the last team in possession and the team
owed the next goal restart. The two team fields encode 0 for unknown and
1 or 2 for the teams. Save those values before placement and reuse them
when the game restores the same take tick, even if the stream index or
restore ordinal has advanced. Otherwise a retry treats the last release
as a new change of possession. Clear the saved tick on every new match,
including rematches. Only a goal advances the queue. The relative weights
for +1, +2, +3, −1, −2 and −3 are 5, 2, 1, 2, 1 and 1. After the native goal update,
adjust the two team totals and goals against, leaving player goal and assist counts
alone. Remove stolen points from the latest period first. All extra periods share
the fourth stats slot. The native Apt movie uses `shared/frontend/threes_hud.inc` and
`threes_art.inc` to draw the Threes panel inside `overlay_0`. Other modes keep their
normal panel.

To reproduce on a native test profile, start CPU vs CPU offline Threes with
`NHL_TEST_THREES_SEED=626` and
`NHL_TEST_EVENTS='80:goal:home;260:goal:away;440:goal:home;600:goal:home'`.
Set Goals to 5. With no other goals, check the opening queue (+1, +2, −2, +3)
and the away–home scores 0–1, 2–1, 0–2 and 0–5. Check that the third goal shows
2–2 before taking away the two points and that the fourth ends the game.
Let a goal play through. Check that the centre count starts on the first
post-celebration camera shot, the star replaces the replay logo in both
directions, and the scorebug returns at the reset with the new puck.
Skip another replay and check that the count never covers the restart.
Repeat with **Goal Limit** set to 1, **Win by Two** on, and **MoneyPuck** off.
Check that the tray disappears and the same four goals produce 0–1, 1–1,
1–2 and 1–3. Only the last goal should end the game. Restore MoneyPuck.
For a separate run, select Periods, set `NHL_TEST_PERIOD_SECONDS=2` and replace
the event list with `NHL_TEST_EVENTS='195:goal:home'`. Expect centre draws for
indices 0 through 3 and a 1–0 home win in period four. Clear test overrides for play.

### Repeated match loads

The lineup and scorebug share the game's 7 MiB ION pool with the rest of the
frontend. After leaving a game there can be enough free memory in total but
no contiguous 64 KiB block for the next read. During offline selection and
active Arcade Threes matches, `shared/runtime/heap_overflow.cpp` uses guest
virtual pages for the segmented read buffer (return address `82821D7C`) and
large Apt runtime blocks (`825AEDF0`, 64 KiB through 4 MiB). The package
payload itself stays on its original allocation path so the GPU can read
textures. Both guest free paths recognize the extra pages even after the
mode resets. If virtual allocation fails, the usual pool walk still runs.

To test, finish a game, exit to the main menu, select Threes again, exit
during the opening sequence and select Threes a third time in the same
process. With `NHL_APT_TRACE=1`, verify each load reaches
`loadingScreenHub::showToggles` and `Overlay_0 Init()`, the last match
reaches the opening draw, and the log has no repeated `[oom]` entries for
`Segmented ReadBuffer`. Use `NHL_MEM_PROBE=1` to check pool fragmentation.

## Offline Threes

Open **Play → Quick Modes → NHL Threes**. Choose sides, teams (including the PWHL)
and uniforms as in Play Now. Side Select assigns controllers to teams. Each side has its
own cursor, including at intermission. A neutral pad cannot edit a team and CPU lineups
are locked. With both sides on CPU, Start accepts the defaults and Back returns to uniforms.

The two outside columns are substitutes. The team colour stays on the number and
position bar. Orange marks the current card and teal marks the first skater in a swap.
READY spans the middle of the four active cards on the confirmed side.

The lineup and intermission screens reserve one portrait movie per dressed
player (`rshead0.big` through `rshead39.big`). Apt caches by URL, so the
movie follows the player when two cards swap. `ThreesPortrait` fits the cutout inside
the circular rim and removes the shoulder fade. Other menus still load the
original player headshots. To check, replace a starter and a substitute and
verify that the photo follows the name, the jersey meets the lower arc and
the shoulders never cover the number or position.
The page hides the profile ticker on level 10 and restores its visibility on exit.
Select a card, release the button and press it again to choose from the dressed roster.
Only the pad that opened the roster can operate it. Players already assigned to a role
or bench spot are unavailable. Goalies are listed separately. To exchange two skaters
on your team, use Swap on each.

Before either team is ready, press **Y / Triangle** for match settings, including in CPU vs CPU.
Use Up / Down to pick a row and Left / Right or Select to change it.
The focused rule has black chevrons on a yellow tab between its label and
value. Fixed rows are skipped and Advance has no chevrons.
Choose **Goal Limit** (1–20, default 7) or **3 Periods + OT**. Period length stays
at three minutes. Period games skip Goal Limit and Win by Two. Both formats
allow changes to MoneyPuck and difficulty. Advance, Start, Back or Y / Triangle
returns to the lineup with the displayed settings. Settings lock at intermission.
The regular Play Now settings popup and pause menu settings are unavailable in Threes.
Button prompts use the active controller art.

Move down from the bottom row to Advance, or press Start / Options. Each human team
must be ready. Back clears a selection or ready state before returning to uniforms.
At a period break choose **Change Players**, then select two skaters to swap.
Only the five original skaters are eligible and the chosen goalie stays in net.
Discard & Resume drops your own changes. In a two-team game the other side still
needs to confirm. During play the game keeps the same unit.
The period menu temporarily routes Start to the lineup handler so a swap is
confirmed before the game unpauses. It restores the old Start lock on exit.

Native Metal checks covered a backup goalie, an NHL and PWHL matchup, two
in-period goal restarts, and changes or cancellations at intermission. A three-period
run logged draws for periods 0, 1 and 2. Missing face or logo art falls back to a
silhouette or abbreviation. Team uniform textures still require the local art pack.

`shared/frontend/offline_threes.inc` builds the native Apt screen and its artwork in
the frontend cache. The team picker supplies player IDs, team colours and portraits.
`offline/threes/lineup.inc` stores the two selections for this match. Resolve IDs against
the 624-byte player records when the match loads, since the game can reorder each team.
The guest reads at 833CCE18 and 833FAE30 apply the active skaters even after a stoppage.
The offline selection is independent of EASHL matchmaking and the saved roster.

For a native check, assign a controller to each side. Hold Select on a starter,
try the other controller while the list is open, then release and press again to pick.
Change a goalie, ready just one side and verify the other side can still edit its unit.
Compare the `[threes]` starters with the team records and the opening lineup.
With `NHL_TEST_EVENTS=160:end`, advance through intermission, swap a reserve for
the centre and verify the next contested draw has the new centre and the same goalie.
Repeat with a PWHL club. Check that ordinary Play Now has its usual lineup options.

## The parts

| Piece | Where |
|---|---|
| The **Format** row (5 vs 5 / 3 vs 3 / Arcade Threes, setting "Skaters" 5 / 3 / 33) in Create Game Session, right under OTP Club Rules; shown, changeable and sent as the game's `Skaters` attribute only while Club Rules is on (off: hidden, back to 5). It is the online setting 20 (EA SPORTS Arena's tournament id, unused since Arena is gone), as Ejections is setting 21. | `online/client/lobby/session_settings.cpp` (`DefineSkaters`, `ShowSkaters`) |
| Its texts (TXT_SKATERS, TXT_SKATERS_5, TXT_SKATERS_3, RS_DROP_IN_FORMAT_HELP, RS_ARCADE_THREES) | `tools/content/roster_default.py`, `tools/content/spectate_texts.py`, `online/client/network/rs_texts.h` |
| Every copy decides from the joined Blaze game's attributes (Skaters "3" with OSDK_gameMode 3 and ClubRules "1", or with OSDK_gameMode 5: a club match) | `online/client/match/match_rules.cpp` -> `SetThreeOnThreeSession` |
| 8 players at most: Skaters 3 or 33 sets Max Number of Players to 8, so the game makes an 8-player session and each side holds 4 (NHLOTPSession's mMaxUsersPerGroup is half the game's size); the server also refuses a 9th join (`ServerGame.PlayerCapacity`) | `online/client/lobby/session_settings.cpp` (`ShowSkaters`), `online/blazeserver/ServerGame.cs`, `GameManager.IsThreeOnThree` |
| Positions: G, C, LD or RD and LW or RW (NHLOTPUser's C 0, RW 1, LW 2, RD 3, LD 4, G 5); a wing is taken when a teammate holds the other one, and a D when a teammate holds the other D (until 2026-12 RD was never offered). Team Play's `IsPositionAvailableByCache` (Side Select's and Position Lock's rows and the arbitrator's check) asks the native `ION_GameSetup.IsSelectPlayNowOnBoot()`, which in any Team Play game answers "3 on 3 session" (the game's own value, a profile setting read at boot, is on for many players and gave 5 on 5 sessions 3 on 3 positions). The side select empties the row a player's cursor leaves (in 3 on 3 a wing reads taken while a teammate holds the other one, which left the player in two rows) | `tools/content/ui_patch.py` (`three_on_three_positions`), `online/client/match/three_on_three.cpp` |
| The strength: three a side the whole game, and a penalty takes the penalized team's skater off with no one in their place (3 on 2, then 3 on 1, then 3 on 0; 2 on 2 when both sides are short), so no CPU skater ever joins the ice. A penalty a team takes with no skater left waits until one of its penalties ends (the game's stacked penalties). A penalty that ends (its time or a power-play goal) gives the skater back, at most 3. At every faceoff and line change the strength is set again from the penalty box, so a period starts 3 on 3 or with the penalties that carry over | `shared/gameplay/overtime.cpp` (`SetBoxStrength`, `sub_83311140`, `sub_8330BEA0`, `sub_83384D08`, `sub_833C25B8`), `online/client/match/three_on_three.cpp` |
| Who skates: only even-strength lines (never the game's 4- and 5-man power-play / penalty-kill units), and of each line only C, the D a human holds (else LD) and the wing a human holds (else LW), less anyone in the box, at most the team's strength; every other spot stays empty, so no bench CPU replaces a penalized player. At 3 on 0 the team plays its goalie alone and the other side takes the faceoff uncontested | `shared/gameplay/overtime.cpp` (`KeepSlots`, `sub_833CCE18`, `sub_833CC3E0`, `sub_833C25B8`) |
| The standard 3v3 Drop-In rink: the Winter Classic's outdoor stadium (700) with the EASHL center ice (510). Its frost is drawn only where an ice piece's decal is opaque, so the ad pieces' see-through ads and the center ice's corners showed as clean white rectangles; in 3 on 3 every ad slot takes the blank ad (id 0) and the blank ads and centerlogo_510 are served opaque, laid onto the ice white (only while a 3 on 3 game is on: other games read them as shipped). Check: `tools/e2e/rink_shots.ps1 -ThreeOnThree` (sheet.png) | `online/client/match/three_on_three.cpp` (`sub_836110E8`, `sub_8369D298`), `shared/filesystem/loose_tree_device.cpp` (`kOutdoorIceDecals`), `shared/frontend/branding_assets.cpp` (`OntoOutdoorIce`) |
| The scorebug banner shows the real strength: "3-ON-2 PP", "3-ON-1 PP", "3-ON-0 PP" (the game only has 5-ON-4 / 5-ON-3 / 4-ON-3 texts) | `shared/gameplay/overtime.cpp` (`sub_829B3BB8`) |

## How the engine counts skaters

The game state (0x83C87508) keeps each team's skaters on the ice at +444 / +448 (getter `sub_83381AE8`, setter
`sub_83381B00` -> `sub_83403400`). Everything on the ice follows it: faceoff lineups, line changes, the AI
(`MyTeamHas3SkatersOnIce`), the strength banner. Its writers: `sub_83311BA8` (5 and 5 at a game's or a period's
start), `sub_83311140` (a penalty), `sub_8330BEA0` (a penalty over), `sub_8331B508` (overtime strength). Rig:
writing 3 and 3 there in a Play Now game made the next faceoff a 3 on 3.

The penalty box is `sub_833FBE90` (game state + 504): per team 20 roster slots of 4 penalties x 12 bytes at
+148 + (team * 20 + slot) * 48 (+1 counts toward the strength, +2 in the box, +3 place in the team's queue of
stacked penalties, 0 = being served, +4 time left), +2171 + team the team's stacked count, +2168 the penalties
called and not yet in the box (`sub_83310128`, put in the box at the stoppage by `sub_83324440`).

## Dev

- `NHL_3V3=1` forces 3 on 3 in any mode (offline Play Now to test the strength).
- `NHL_3V3_TEST_PENALTIES=0,0,1,...` calls a minor on that team (0 home, 1 away) at each of the next stoppages,
  at most one every 20 s (with `NHL_3V3=1` in Play Now: 3 on 2, 3 on 1, 3 on 0, a stacked penalty, 2 on 2).
- `NHL_3V3_TEST_GAP=<ticks>` the shortest gap between those (default 1200); `NHL_3V3_TRACE=1` logs each line kept and the banner.
- `NHL_SESSION_TRACE=1` logs the session settings' rows and flags.
- `tools/e2e/winter_rink_test.ps1 -Open`: the before/after test, two 3 on 3 matches (fix off with `NHL_3V3_OUTDOOR_ICE=0`, then on) and
  `out/bench/winter-rink-test/before_after.png` side by side; it fails unless only the second run laid the decals.
- `tools/e2e/rink_shots.ps1 -ThreeOnThree` plays a 3 on 3 Play Now match and saves rink shots as a contact sheet;
  `-Diag "a;b"` steps `NHL_VK_DIAG_FILE` draw skips (by texture size or address) between shots to find which draws paint
  something in one match.
