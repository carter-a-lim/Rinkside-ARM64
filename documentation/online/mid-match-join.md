# Joining an EASHL match in progress

Spectating first and dropping in later: [spectate-and-drop-in.md](spectate-and-drop-in.md).

Branch `feature/eashl-mid-match-join`. A player takes an open position in a running EASHL match
(Drop-In, lobby session with club rules, or club game) from the game's own lobby and plays from
the next faceoff.

**Status (2026-12-20): ported to the Rust servers, with joins from the launcher and the in-game
Lobbies list (next section).** Off by default (`MidMatchJoins` in `zamboni-config.yml`): with it off
nothing below changes anything. The sections after the next one are the history of the first build
(the C# Blaze server, 2026-11) and still describe the game side.

## The Rust port and joining from a list (2026-12)

Production runs the Rust services, so the join lives there now:

| Piece | Where |
|---|---|
| Positions, claims, outcomes (the C# `MidMatch`) | `online/rust/crates/blazeserver/src/state/midmatch.rs` (unit tests in the file) |
| Match start/end, relay events, the listed `RSOPEN`/`RSWAIT`/`RSJOIN` | `state/midmatch_flow.rs` |
| Stored outcomes (`eashl_outcomes`), substitutes never take a loss | `state/midmatch_results.rs`, `components/eashl_stats.rs` |
| Who may join (below) | `state/join_access.rs` |
| `joinGame` with `RSSEAT`, the spectate join | `components/game_manager.rs` (`join_seat`, `spectate`) |
| The relay's hand-over at the next faceoff checkpoint | `online/rust/crates/relay/src/dedicated/promotion.rs`, `observer/stream.rs` (`'J'`, `'S'`, `RSLU`) |
| `POST /api/join`, the games' `join` info in `/api/lobbies` | `online/rust/crates/matchserver/src/handler.rs`, `presence.rs`, `spectate.rs` (`grant`) |
| The F1 menu's **Lobbies** page | `shared/renderer/core/nhl_overlay_lobbies.cpp`, `online/client/profile/account.cpp` (`RefreshLiveGames`, `JoinLiveGame`) |
| The launcher's Join | `launcher/app/ui/app.js` (`lbJoin`), `launcher/app/src/app.rs` (`join_game`) |

**Who may join a match in progress** (`join_access.rs`):

- **Public**: a matchmade game, or a lobby open to browsing or matchmaking. Anyone may join.
- **Password**: the game's lobby room (`OSDK_roomId`) has a password. Only with the password (the match
  server asks Blaze `POST /{id}/join-grant`, which checks it), or as a member of that room.
- **Friends**: anything else. Only a friend of one of its players (the match server checks its
  friends table, then asks Blaze for the grant), or someone who reached it from a friend's invite or
  session in the game.

A grant holds for 15 minutes. Blaze checks access again in `joinGame`, so a client that skips the
match server gets nothing more.

**Joining from a list.** The launcher's Lobbies page and the F1 menu's Lobbies page list every game
(`GET /api/lobbies`), each with `join: {ok, why, access, in_progress, open, waiting, spectators}` from
Blaze's presence push. A game that can be joined shows **Join lobby** (being set up) or **Join match**
(in progress, with a position: one of `open`, or Any position), and a password field for a private
one; otherwise the reason ("every position is taken", "only Club Rules matches can be joined in
progress", ...). Join sends `POST /api/join {gameId, seat, password}`. The match server checks it and
queues it for the player's running game as a website Watch is queued (`/api/spectate/pending`), with
`seat` set (`"H:RW"`, `"*"` any, `"lobby"` a lobby). The game joins through its accepted-invite flow:
a lobby is joined as usual; a match is watched, and once Blaze lists the position open the game asks
for it on the relay stream (`midjoin::WantSeat`), or opens the chooser for Any or a position taken
meanwhile. From the launcher with the game closed, the launcher starts it online and the game takes
the join once signed in (it retries for 90 s).

Rig: `tools/e2e/otp_match.ps1 -WatchAt 20 -BlazeApi -JoinSeat H:RW -Env RINKSIDE_TEST_SEAT=Nobody:H:RW`
(with `$env:RINKSIDE_SERVERS="rust"`); `-JoinPassword` and `-JoinRefused <text>` for private games.

**The game's own lobby.** A room shows each game, in its lobby or playing, as **one member row**:
its first player's (the room's host if in it, else the earliest to join), reading
**"Player1's Lobby   5v5  2/12"** while it is set up (players / capacity, 3 on 3 out of 8) and
**"Player1's Lobby   5v5  2nd 12:34"** while it plays ("In progress" until a player's scoreboard
reaches the match server). Everyone not in a game is listed as before. Selecting the row shows the
game's players on the right; **A > Join Game Session > OK** joins the lobby, or the match mid-game.

- Blaze: `rooms.rs` keeps what each viewer was sent (`shown`) and every second sends the
  differences (`sync`, log `room <id>: <viewer> sees +A -B`). A match started from the room stays
  listed (`refresh_playing`). The label is the game-list attribute `band` (`game_lists.rs` `band`,
  logged once per change: `game <id> band '5v5  2/12'`).
- The period and clock: each player's copy posts its scoreboard to the match server
  (`POST /api/live`); Blaze's presence post (every 5 s while a game plays) gets `boards`
  (game id -> "2nd 12:34") back (`state/presence.rs` `listed`, matchserver `presence.rs` `boards`).
- A live match's room row carries its lobby's settings (`browser_data`), else Join Game Session
  said "The game session is no longer available" (run r54).
- The game: the stock row patch puts `band` in the narrow skill field, which shows only "5v5";
  the room script (`WithSessionGrid`, `online/client/lobby/lobby_menu_assets.inc`) rewrites each
  game row's name field to the name, "'s Lobby" and the label every 500 ms and hides the skill field. The game writes
  the plain name back at each list update (`custom_SetUserRowAtributes`), so the script wraps that and labels
  the row in the same step (rig: `tools/e2e/room_format_label.ps1`).

- Entering the room: the join answer's population is the members the newcomer is shown (`rooms.rs`
  `join`), not everyone in the room. The game is in only once it has heard of that many: counting the
  players folded into a lobby's row, it gave up after 20 s ("The room you attempted to enter is no
  longer available") and refused every later try, whenever two players shared a lobby (rig
  `-RoomReentry -RoomFormed`: 1 of 7 before, 4 of 4 after).
- The room list's count has everyone in Team Play: players in a match and mid-match joiners, still
  catching up or playing (`rooms.rs` `team_play`).

**Which games.** Only Team Play and EASHL games with Club Rules on (`takes_joins`): never Versus, HUT
or GM Connected. A match with no open position refuses every way in (`midmatch_flow.rs` `full`; Blaze
answers `joinGame` with "game full"); a website Watch still watches.

**Positions update live.** Blaze sends each change of the open and held positions to every copy in the
match (`push_seats`), so an open chooser drops a taken position at once and moves the highlight to that
team's next open one (`seat_request.cpp` `OnSeats`, log `[seat] H:C was taken; choosing H:LW`). The same
change goes to the match server right away (`presence.rs` `SEATS_CHANGED`); the F1 page asks every 2 s
and the launcher every 3 s, and a position picked there that is taken goes back to "Any position" (the launcher asks for the team and the position apart).

**The chooser.** A joiner picks a position on a full-screen page drawn like the game's own Side Select
(`online/client/ui/nhl_join_chooser.cpp`, data from `spectate_ui.cpp` `JoinCard::Chooser`): the logos, names and
number of players with the score, period and clock between them; under each, over the club's darkened logo, Center,
Right Wing, Left Wing, Right Defense, Left Defense and Goalie with who plays there (`midjoin::SeatNames`); the
controller in the middle; the buttons of the pad in use along the bottom. **LEFT/RIGHT** picks the team, **UP/DOWN**
the position, A asks Blaze for it, B cancels (`seat_request.cpp`, which logs `[seat] choosing H:RW` on each
change). While the joiner's copy still replays the match, the score is the match server's (the
players' boards, `GET /api/lobbies`); then the copy's own. Logos come from the club logo art
(`nhl_team_logo.h` `TeamLogoPath`); an EASHL club without one shows its abbreviation.

**The live score and the Classic scorebug.** The live score reader (`online/client/match/live_score.cpp`)
read only the stock scorebug: six 70.5-wide boxes in one row. The Classic Broadcast scorebug
([broadcast-overlays.md](../game/broadcast-overlays.md)) stacks the clock (91 wide) over the period
("2ND", 84) and the away team over the home team (72), each with its score (44) beside it; the reader
now takes both. `NHL_LIVE_SCORE_LOG=1` lists the scorebug-sized boxes when no board reads.

**Why the joiner catches up, and what they see.** A copy can only start from a state every copy
agrees on, and the only one the game can load is the faceoff checkpoint: the joiner's copy loads
the last one and replays every tick since at x8 until live. Saving the game's state in the middle
of play is not something it does safely, so the replay stays; the joiner's screen is covered
instead: "Joining the match / Catching up to live play" with the seconds left:
the backlog over the rate it closed at in the last 8 s, never going up (`observer_session.cpp` `CatchUpSecondsLeft`), and
no number while the match loads or before a rate is known. The replay draws a frame only every 4 ms
(50 ms before 2026-12-20, which let a busy PC replay slower than the match ran, so the time went up)
(`spectate_ui.cpp` `JoinCardNow`, drawn first in `nhl_chat_overlay.cpp`; logs `[join-card] catch-up
cover on/off`). The players see nothing of it. In 4-copy rigs the players' frame rate drops to ~8
during a joiner's catch-up: that is the one test PC running four copies plus an x8 replay (with
three copies they stay at 40-60 fps), not a stall in the protocol.

**Several joiners at one faceoff.** Blaze still announces one joiner at a time (`RSJOIN`), but they no
longer take a faceoff each (run c3 2026-12-21: two were ready before the same faceoff and the second
came in 70 s after the first, at the next one). The relay lets a joiner in during the first 60 ticks
of a faceoff (`promotion.rs` `FACEOFF_TICKS`; the shortest faceoff in the rigs' logs is 117), and only
when every player's copy has said it knows the join and has room for its slot (`c1::SendJoinKnown`,
hello `RSJR 2`; a copy says so once it also holds the player the joiner brings, below, and no join goes
ahead without every copy). It then keeps back the lineups
that show the joiner until every copy's does (`stream.rs` `Seating`, 10 s at most). So Blaze never
announces the next join while a slow copy has still to make this one, which that copy would have
dropped for the next: a split. Before it was only a matter of timing. Run d1: 0.3 s apart, each
hand-over on the same record on all four copies.
A copy that starts from this faceoff's checkpoint learns whose each slot is from the stream (frame
type 5, `OWNER`: the slot and `RSJOIN`'s text, ahead of its first input; `NoteOwner`, `g_named`), and
makes each hand-over on the slot's first record as the players did.

**More than one joiner.** Blaze announces one joiner at a time (`RSJOIN`) and the next only once a
lineup shows the last one seated; the players' copies send that lineup right after a hand-over
(`c1::SendLineup`, "after the hand-over"), not at the next faceoff. Each waiting joiner's copy starts
at the game index it saw (the player count); when another joiner takes that index, it moves its own
past it (`midjoin.cpp` `MoveOwnIndex`). Without that the second joiner refused its own hand-over
and dropped out (run r08). A joiner whose position goes to someone else meanwhile gets the chooser
again (`[seat] the position asked for went to someone else`).

**Rig options for joins in a whole match:** `-ToEnd -PeriodMinutes 1` (period starts give faceoffs),
`-SecondJoiner <seat|any>` (a fourth copy, Player4, joins too: same seat as Player3 tests a race),
`-JoinerQuitAfter <s>` (Player3 is killed that long after it plays). The rig feeds play moves one
step at a time and holds them while a copy's online overlay (intermission, shared pause) is up:
queued moves once walked the intermission menu to Quit (run r09).

| Run | What | Result |
|---|---|---|
| r05 | list join H:RW | in play 2.3 s after the claim |
| r06-r07 | two joiners press Join for H:RW at once | exactly one gets it; the other's chooser opens; catch-up covered |
| r08 | whole match, two joiners, one quits | second joiner dropped out (game index): fixed |
| r09 | same | the rig's moves quit from the intermission menu: rig fixed |
| r14 | whole match, two joiners, one quits | PASS: both played, results "1 left, 1 came in", no copy out of step |
| r15-r16 | private game: wrong / no / right password | a closed room's match went public (#447): fixed; then refused / refused / queued |
| r19 | friends-only game (`-FriendsOnly`) | PASS: a stranger refused ("only friends of its players"), a friend took H:RW |
| r21 | every position taken (`RINKSIDE_TEST_FULL=1`) | PASS: refused "every position is taken" |
| r23 | 3 on 3, any position | PASS |
| r24-r28 | a joiner quits, a fourth player takes the position (`-RejoinAfterQuit`) | took the quitter's old entry for its own, then lost a dropped entry: fixed; PASS |
| r29-r31 | a second joiner after the first plays (`-SecondJoinLate`) | relay hold dropped the game (r29): hold removed; every stoppage after a join waited 90 s (r31): fixed |
| r32-r33 | same | the second joiner's copy missed the first one's hand-over (r32): checkpoints carry the lineup; PASS |
| r34-r35 | whole match, two joiners, one quits (`-ToEnd`) | the joiner there to the end stored as "left" (r34): fixed; PASS, the match took 998 s, not r14's 1212 s |
| r36-r38 | Join pressed with the joiner's game closed, then started (`-ColdJoin`) | the closed game's held poll took the request (r36): fixed; the copy took X one record early (r37): fixed; PASS |
| r39 | private game through the custom lobby | the rig cannot type into a second copy's prompt: `RINKSIDE_TEST_PASSWORD` instead |
| r40 | friends-only | PASS |
| r46 | private game (`-JoinPassword bbb`, `RINKSIDE_TEST_PASSWORD=bbb`) | PASS: wrong and empty passwords refused, the right one plays |
| r47-r49 | quit and rejoin | a checkpoint taken just before a hand-over (r47): fixed; PASS twice, no DESYNC at the relay |
| r45, r50-r52 | late second joiner; whole match; 3 on 3; website Watch | PASS (Watch only watches) |

**Who can join (Blaze `join_access.rs`).** Public: a matchmade game or one open to browsing or
matchmaking. Password: the game's room (`OSDK_roomId`) has one; the room's password is kept for its
match after the room closes (`rooms.rs` `closed_passwords`, issue #447: before, an emptied room's
match took anyone). Friends: anything else, for friends of one of its players. A grant lasts
15 minutes; a wrong password is refused with "wrong password". The rig's `RINKSIDE_TEST_FRIENDS_ONLY=1`
closes a match to browsing when it starts.

**A position someone left.** The relay never gives a joiner the relay slot of a player who left
during the match (`dedicated/mod.rs` `left_in_match`): every copy keeps that slot's game index and
its drop. The position itself opens again in the lobby list.

**Entries a joiner's copy replays.** A joiner's copy sees every entry before its own start for an
earlier joiner's, never its own (`midjoin.cpp` `FeedAdmit`): one before its starting checkpoint gets
its game index only if it still plays after it (`FeedEarlyDrop`), one during the catch-up is admitted
as a slot like any. An entry's hand-over changes the lineup, which the checkpoint archive does not
hold, so each faceoff checkpoint carries the humans' lineup behind the tag `LUP1` (`c1.h`
`HumanEntry`), and a spectator's copy repeats any hand-over it lacks at its starting restore and at
each later faceoff restore (`RepeatHandOvers`, log "repeating the hand-over"). Older relays and games
ignore the tag.

**A hand-over the checkpoint caught still pending.** The relay promotes a joiner at a faceoff and
the players hand the position over a few records after that faceoff's checkpoint. The checkpoint
therefore also carries the announced join not yet handed over (`LUP1` entry with slot 0xFF), and a
copy starting from it makes that hand-over on the same record as the players (`g_other`,
`NoteOther`; run r47).

**Finding X.** A joining copy takes X as the record whose last eight, X's included, are the
players' (`observer_join.cpp` `JoinGate`; `c1.h` `trail`, tag `TRL1`), with every valid slot's 0x10.
Each is a hash of what the record says for every player: sequence byte, positions, flags and pads
(`probe.cpp` `RecordHash`). The copy counts the records itself to know where to look: relay ticks run
ahead of them (20 by record 8266 in run e1), because a tick with nobody's input makes none. When no
record fits it waits for the next faceoff; it never starts on a neighbour.
Until 2026-12-21 the record was told by its sequence byte (run r37: one record early), then by its
place among records in a row with that byte as well (tag `RUN1`; runs t1, q1). See "Starting on the
players' own record".
Sync records come every 10 ticks from the last restore, so none of a copy a record off falls on a
player's game time and its own check cannot see it. A copy whose records nobody matches logs
`sync mismatch: 60 records in a row`, which the rig fails.

**Join with the game closed.** The launcher sends the join and then starts the game; the request
waits 180 s (`SPECTATE_TTL`). A game polls again only after it acked what it took, so a taken
request with no ack is handed to the account's next poll (`spectate.rs` `take`): a closed game's
held poll had taken it (run r36). A joiner whose copy leaves within 15 s of the match's end counts
as having played to the end (`midmatch.rs` `FINISH_GRACE`).

**A joiner who plays publishes its stoppage bits.** Its copy stays an observer's, but the stoppage
gates (`story_barrier.cpp`) and the camera gate (`sim_camera_gate.cpp`) wait on its slot: without
its bits each stoppage after a join opened only by its 90 s fallback. The rig fails a run where any
gate fell back ("no stoppage waited for its fallback"), on any DESYNC line at the relay (a joiner's
slot too), and, for a website Watch, if the watcher took a position.

Rig switches only rigs set: `RINKSIDE_TEST_FRIENDS_ONLY=1` (a match closed to browsing),
`RINKSIDE_TEST_PASSWORD=<pw>` (every game has that lobby password), `RINKSIDE_TEST_FULL=1`.

**The rigs use the default menus**, as players do: `otp_match.ps1` sets `NHL_FULLSCREEN_MENU=0`
unless a full-screen test asks (`-FullScreenMenu`, `-SessionGrid`, `-PointerMenu`, `-CustomLobby`).
`-JoinFromLobby` joins from the room's game row; `-ChooseSeat <seat>` (default H:RW) steers the
chooser by the copy's `[seat] choosing` lines (`PickSeat`); `-RoomCount` keeps Player3 in the room
while Player2 joins Player1's lobby. Window shots (`p3_win_*`) show what only RinkSide draws (the
chooser, the rewritten row labels).

| Run (2026-12-20) | What | Result |
|---|---|---|
| r53 | room join with the full-screen menu still on | rig fixed to the default menus |
| r54 | room join, default menus | one row per game; "session no longer available": fixed (lobby settings) |
| r55-r56 | same; chooser with LEFT/RIGHT teams | PASS; the rig's counted presses overshot: steered by the log now |
| r57, r59-r60 | the Classic scorebug's boxes | no board read: widths found, reader fixed |
| r58, r61 | room join with the new chooser | PASS: logos, score "LA 0 - 0 ANA", period and clock |
| r62 | `-RoomCount` | PASS: "Player1's Lobby  5v5  1/12" then 2/12, Player2 folded into the row |
| r63-r64 | room join, the row mid-match | the rig's pad write failed (r63): append-only now; PASS: "Player1's Lobby  5v5  1st 1.6" |
| r65 | the posted boards | every 5 s, period and clock right; the 1st period's fast clock is the rigs' `NHL_TEST_PERIOD_SECONDS`, not players' |
| r66 | whole match: two joiners race for H:RW, one quits | PASS: one got it, the other chose again, results "1 left, 1 came in" |
| r67-r69 | a website watcher opens the chooser with BACK (`-JoinerMenu`) | the rig pressed BACK before the copy had the match: fixed; PASS |
| s03 | four copies, Player4 joins 60 s after Player3 plays | in step; both hand-overs on the same records on every copy; 45 s from Join to playing |
| s09-s10 | `-RoomReentry -RoomFormed` | the "no longer available" report reproduced (1 of 7), then fixed (4 of 4) |
| s11 | the same with 1-minute periods, every faceoff photographed | PASS in step; the first two players' copies stood 0.25 s (1st period) to 4.7 s (overtime) at each faceoff, on a cut-in camera zoomed in on the ice: a diagnostic's memory queries (`c1_capture.cpp` `GuestReadable`), now cached |
| r70 | 3 on 3 from the room (`-ThreeOnThree -ChooseSeat H:LD`) | PASS: "3v3  1/8" then 2/8, no RD offered, H:LD taken |
| s12, t5, u1 | two joiners, one quits and comes back; a join late in the period | PASS, every copy in step |
| t1 | second joiner's copy started one record early | X's place among records with one sequence byte (`RUN1`): fixed, t5 PASS |
| t2 | two players ask for one seat from open choosers | PASS: one got it, the other's chooser changed and it chose again |
| t3, t6 | the last human of a side quits | the game ends the match for everyone (stock): a join is then refused, rightly |
| v1 | a Versus game (`-BlazeApi`, joins on) | PASS: no Join in the list, the API refuses |
| u3 | friends-only game, penalty kill | PASS, but the joiner (RW) sat on the bench for the whole penalty: fixed below |
| u4 | every position taken | PASS: refused |
| w1 | late second joiner at H:LW | PASS, but his camera looked from the other team's end: fixed below |
| x1-x2 | test penalties on the joiners' team (`NHL_3V3_TEST_PENALTIES=0:1;0:12;1:1`, `NHL_3V3_TEST_EVERY=2300`) | x1: a LW joining on a penalty kill waited for the whistle; x2: he goes straight on |
| w2, y2 | private lobby, password typed | PASS; Coach Feedback stayed over the joiner's game (w2): fixed (y2) |
| w3 | 3 vs 3, two joiners | PASS |
| w4 | a starter quits after Player3 joined, then Player4 joins | out of step after the quit: fixed below |
| w4f | the quit again, per-tick digests | PASS: 7685 ticks identical |
| w6 | Join pressed with the game closed | PASS |
| r1 | one rating changed on one copy | PASS: put right at the faceoff, 0 ticks differ |
| e1 | two joiners, first inputs a tick apart | FAIL: four faceoffs missed, then a split: fixed (the start gate) |
| f1, f2 | the same forced (`-LateFirstInput`), at once and one after the other | in step; each joiner in at the first faceoff |
| p1, p2 | the joiners bring their own players | the same on four copies; name and number redrawn (p2) |
| s1 | goalie joiner, late second joiner, the first one quits | PASS |
| t3 | two joiners ask for the same position | PASS: the list updates on the other screen at once, both play |
| z1 | two joiners, forced penalties, 14 minutes | in step; 5 on 4, 5 on 3 and 4 on 3 with the right skaters (0-0, ran out of time) |
| v1, v2, v3 | packaged 0.34.0: whole match with two joiners; full lobby; join from the room | PASS; refused ("every position is taken"); PASS |
| w1, w2 | packaged 0.34.0 with master of 2026-12-21: late first input with a late second joiner; whole match, quit and rejoin | PASS, PASS |

### A joiner on the ice, and his view

- **Penalty kill.** At a faceoff the game writes each team's line from the lobby's list of humans
  (`sub_833FAE30`), and a joiner is not in it. With a skater in the box its four included CPU forwards
  and no right wing, so a joining RW sat on the bench until the penalty ended. `HumansFirst`
  (`shared/gameplay/overtime.cpp`) puts every human who is not in the box in a CPU's slot, in that line
  and in the stored ones (`sub_833CCE18`, `sub_833CC3E0`).
- **Joining during one.** At the hand-over the players already stand at the dots. If the position's skater
  is on the bench or a human's, the joiner takes a CPU on the ice, one at his end of the rink first
  (`midjoin.cpp` `Give`), and his own position's player again at the next whistle (`HoldFirstLine`,
  `online/client/match/team_play_lines.cpp`).
- **Camera end.** The camera director keeps the side this copy looks from (`+440`: 3 home, 4 away). A
  spectator's is 4, and only a player number above 0 hid that, so a home LW (player 0) attacked down the
  screen. The hand-over sets it (`observer_camera.cpp` `OwnEnd`).
  The game works the end out only as it changes cameras, and the pad's byte 9 is the camera's yaw, which the sim
  steers by. `OwnEnd` logs both as play starts and turns a team camera that faces the wrong end. Run cam1 (3 on 3,
  joined between periods): right in both periods, before and after the teams change ends.
- **A goalie's camera.** Goalies have their own camera settings (ids 12 and 13), which the game changes to at a few
  events (`sub_83454EE8`) if the player is a goalie by then. A joiner can get his goalie after the event and kept his
  skater camera until the next one: `OwnSkater` asks for the goalie camera once he has his goalie.
- **Coach Feedback.** An intermission screen left open while spectating is closed after the hand-over
  (`CloseLeftoverScreen`): it covered half the picture and kept the joiner's pad from the game. It has its
  own state, since Blaze can clear `RSJOIN` in the same instant as the hand-over (run w2: never closed).
- **Countdown.** "Catching up" shows the replay left at the measured speed; it only ever goes down
  (`observer_session.cpp` `NoteBehind`). It can be a few seconds off when the replay changes speed.

- **Pause countdown.** Each copy counts an intermission's 30 s from the moment its own sim opens the
  overlay, so a joiner still catching up showed 30 beside the others' 21 (run w4p). An overlay that opens
  late counts from the relay's clock (`overlay_clock.cpp`, `sub_829EC9B8`).

### A player leaves after someone joined

The drop handler (`sub_831423E0`) gives the leaver's skater his roster ratings back (`sub_83325438`: speed,
shooting, ... at object `+0x4D8`) and finds him by the leaver's record in the copy's own user table
(`0x83C172E0`, lookup `sub_8313DFB8` by team and lineup slot). A join never reaches that table. A joiner's
own record there says team 0, slot 0, so when the home centre left, the joiner's copy changed skater 0
instead of the centre: 1 ulp apart 9 ticks into the next play, again after every rewind, until the match
ended (run w4). When a joiner left, no copy had a record and all of them gave the team's skater 0 a
non-existent created player's ratings. `midjoin_leave.cpp` answers the lookup from the lineup, the same on
every copy, once anyone has joined.

As a net for anything alike, the faceoff checkpoint also carries every skater's ratings (tag `ATR1`): a copy
whose own differ takes the first copy's and warns "our skater ratings differed". Rig fault:
`NHL_C1_TEST_RATING=<object>@<profile name>` (run r1).

After a starting player had left, nobody could join any more (run w4g): Blaze told the newcomer's game of the
leave at once, and its setup, which takes the recorded lobby of every starting player, waited for one who was no
longer in its game ("ParallelSync 0 timed out"). Blaze (Rust) now keeps such a leave until the relay reports that
the newcomer's game has loaded (`observer_loaded`, from the relay through the node; `Ticket::player_left` and
`observers::loaded` in `state/observers.rs`).

A copy that joins drops the players who left before its checkpoint as soon as it loads, before the restore puts
the earlier joiners in its lineup. With the starter of a side gone and a joiner playing there, it saw that side
empty and ended the match for itself (run a4). Until its checkpoint is loaded the count no longer ends the match
(`midjoin_leave.cpp`, `sub_8313ABE8`).

**The leaver's skater, for those who join later** (runs cx1, k4). The drop handler also writes default ratings
over the leaver's roster entry in both team tables (`sub_83149270`) before it reads them again. A copy that
joined later rebuilt the leaver's own player and never took that step, so the two moved apart at that skater's
next collision. The checkpoint names those skaters (tag `LFT1`) and the joining copy repeats the game's step for
each (`midjoin_pro.cpp` `Leave`). A joiner's first restore also used its own height scales instead of the
checkpoint's, which put a changed skater 0.2 off his faceoff spot; `TakeRatings` now takes both.

**What else the checkpoint must carry.** Found with `NHL_PROBE=1` digests of a joiner's copy beside a player's:

| Tag | What | Without it |
|---|---|---|
| `LFT1` | skaters whose human left | the leaver's skater kept his ratings on a later joiner's copy |
| `PEN1` | each skater's part of the last penalty | he steered around it differently |
| `GAU1` | the AI's second normal deviate, kept from the last pair (`0x83C87110`) | the next CPU decision used another number |
| `STP1` | the state of the injured skaters' handling (`sub_833D9578`, 3 = done), and where the last stoppage was | a newcomer's copy starts that handling, which play waits for |
| `LNS1` | both teams' lines and who the lineup manager holds (`team_lines.cpp`, below) | the newcomer's copy put other skaters on while a team was short |
| controllers | the sender's own under his slot's code, not 0, and one for each slot | nobody got the stick of the player whose copy sent it; with a slot given again, a newcomer could take its last player's (run fc3) |

Every skater's height is set at the restore on every copy, not a tick later.

**Who plays on which line** (prod, 2026-12-27 to 12-29). Of 542 games, 23 fell out of step, every one of them after a
mid-match join; 45 other games with joins did not. In the players' sync traces the joiners' copies had two things of
their own:

- *The held rosters.* The lineup manager (`u32[0x83C175C0]`, `sub_8314D5B0`) keeps the roster number of each position's
  human (+228) and the power-play and penalty-kill units (+84), filled once as the match is set up (`sub_8314BFB8`). A
  joiner's copy sets its match up with nobody in place and held roster 0 everywhere (the five bytes at +38090 of the
  team record show it: 0 0 0 0 0 beside 0 1 2 12 13). At full strength nothing reads them. At a faceoff with a team short
  a skater it dressed other skaters, or put the same ones in other places (13296, 13337, 13415).
- *The lines themselves*, on a copy that joined before the first faceoff (next section, "The two teams"): another
  starting goalie stood in the net (13259, 13398).

Tag `LNS1` carries 464 bytes of each team's record from +38036 (the roster's lines and starting goalie, and from +38268
the lines in play), from the sim's records and the match store's, and the manager's 208 bytes from +84. Every copy takes
the first copy's at each faceoff; `[lines] checkpoint X ...: our lines differed` names what was not the same, which on a
player's copy that never joined should not happen. `NHL_JOIN_LINES=0` turns it off (rig).

Two more are not carried but dropped at the faceoff on every copy, for what they held is of no use after it: the computer
skaters' decision agents and their memory of earlier events (spectating.md 3.5, "What every copy forgets at R").

**Control settings** (`midjoin_controls.cpp`). Each copy works out every human's pad with that human's own settings: the
control scheme and five switches (auto back-skate, left stick hitting, ...), in the lineup entry at `+0x20`, `+0x24` and
`+0x2C`..`+0x2F`. `sub_8313D6F0` puts them in the input system and the controllers. The hand-over used to copy another
human's entry, settings and all, and then switch every setting on for everybody, the copy's own player too. The next
match's lineup is built from the input system, so the settings stayed on for later matches. Now:

- a joiner sends their own settings after their player ('P': six more bytes), and every copy writes those in the entry;
- the faceoff checkpoint names each human's (tag `CTL1`, last), for a copy that starts after a pause-menu change;
- nothing else writes them. A copy that had played a match before had empty input system rows (`0x002b`) only because the
  entry it was given had none.

`NHL_TEST_CONTROLS=<six digits>@<profile>[+...]` gives a rig copy its settings (scheme, `+0x24`, then the four). The rig
checks that every copy plays a joiner with the same ones and that nobody's saved settings change.

**The rig's own whistle** (`NHL_TEST_WHISTLE`) used a penalty's stoppage, which takes up the match's last penalty from the
event list again (`sub_833119D8`). A copy that joined since has no such event, so its skaters moved a last bit
differently until the next faceoff (runs pc1, ps1). It now calls an ordinary stoppage, and a penalty's only with a
real one to call (`NHL_TEST_WHISTLE_MINOR=1` calls one before each).

### Leaving and coming back

A player may leave (or crash) and join the same match again, any number of times, in any position.

- **His earlier self.** Blaze replays a match's past to a newcomer's copy: who was in the lobby and who left. A
  returning player's copy was told that he himself had left, and closed the connection ("lost connection", then a
  black screen). In that replay his earlier self now has another id and name (`state/observers.rs`, `Earlier`).
- **Slots.** The game only ever adds player slots, 12 in all. The relay gives a joiner a slot nobody has had while
  there is one, else a leaver's, three seconds or more after he left (`promotion.rs` `free_slot`). Every copy
  reopens it on the same record (`midjoin.cpp` `ReopenSlot`), and `SlotRules` lets a slot in again after 30 frames
  without it. A newcomer to a match whose last slot is taken watches as index 12 (`observer_alias.cpp`).
- **Tokens.** The relay used to refuse a joiner who had left by name for the rest of the match. It now refuses only
  the tokens issued before he left.
- **Joiners are players** for chat, votes to kick and forfeit, reports and XP, and a match goes on while any of
  them plays, also when everyone who started it has left (`state/games.rs`).
- **Too early.** A join pressed while the menus are still coming up after the last match waits for them
  (`midjoin::MenusReady`): the game queued it behind its own change of screen and never ran it (run cx1).

- **Only joiners left.** They send faceoff checkpoints as players do ("joiner's checkpoint X ..." in the log
  compares one with the agreed one). Without that nobody could join once every starter had gone.
- **The lists.** A match counts everyone who plays in it, joiners too, in the website's and the launcher's lists,
  the room's rows and the online status, and an update no longer signs a joiner out in the middle of a match.
- **The thirteenth.** With all 12 slots used a newcomer watches as an alias of index 11, and "is this entry mine"
  must not go by that index alone: his copy took player 12's hand-over for its own, his inputs went out on their
  position, and the game's merge, which takes no two inputs for one position, stopped on every copy (run ch3).
- **A leaver's slot 0.** A round's tick and sequence are read from its lowest slot. The blank rounds in front of a
  reopened slot 0 had tick 0, and each copy took itself for the whole match behind (x8).
- **A short visit.** A copy that catches up reads inputs up to 600 records ahead of its sim. It dropped a pending
  hand-over when it *read* that player's leaving, so one who came and left inside that window was never seated on
  it and it drifted (run al1). It is kept until the slot is given again (`midjoin.cpp` `FeedForget`). In the
  same place the checkpoint's humans are told apart by slot, not by name: a returning player's earlier self has
  the same name.

- **The same place twice.** A join is told by position and name. A copy that replays the match sees the player's earlier
  stay in that position too, took its slot for the announced join's, waited for that hand-over for good and never got to
  its own (run fc3). `FeedForget` lets go of it once that stay is over.
- **The menus' checks.** `RSGO` sends the joiner to the loading page (`NPlayerInterface.StartGame`), on a timer of one
  second. Landing while the side select screen still checked rosters and tuners, it got "The game timed out before
  you were ready", left the match, and the loading page came up all the same with an empty box over it (runs h2,
  m1). `midjoin.cpp` `SetupChecked` waits for `EVENT_TUNER_CHECK_...`, eight seconds at most.
- **A match that is gone.** The game says "This game session is no longer available" itself; RinkSide's "Joining game
  session..." no longer opens over it (`RemoteSpectateRefused`). A match that ends while somebody loads or catches up
  gives them "You have lost your connection to the other player(s)" and the menus.
- **A slow PC.** Live is within a second of the match, or within two for ten seconds in a row. One still catching up
  after four minutes leaves with "This PC could not catch up" (`observer_feed.cpp`; `NHL_TEST_SLOW_PC`).

- **Every opponent left.** The game ends a match once a side has no human left (`sub_8313ABE8`), on every copy. It then
  waited 30 s for a report it never sends for such a match, and said the connection to the opponent was lost.
  `midjoin_report.cpp` ends the wait, the box reads "All opponents have left the game. You win!"
  (`RS_OPPONENTS_LEFT`, `version_refusal.cpp`; `RS_WATCH_ENDED` for someone who was only watching), and the MATCH XP card lies over it (renderer.md). XP: servers/blaze.md.
  The taps that close a joiner's leftover screen in his first 15 s stop then: they closed that box and went on into
  the menu (`CloseLeftoverScreen`, runs wo4 and wo5).
- **Chat.** Whoever plays, joiners too, sends to and hears everyone else who plays. Until a joiner is handed a
  position the server treats them as a spectator: they do not get the lobby's lines, nor it theirs.

The host can turn joining off: Create Session, "Allow Mid-Game Joining" (`MidJoins`, on unless `0`;
`midmatch_flow.rs` `host_allows`). The Join is then refused with "the host turned off mid-game joining".

The Blaze side has its own harness, which plays a 12-player lobby through this in seconds:
`rinkside-blaze-harness midmatch --blaze <rinkside-blaze.exe>`. On the rig: `otp_match.ps1 -Churn`.

### His looks

His skater used to be gone for up to three seconds at his first faceoff: the game lets a model go before it asks
for the next one's files. `DressPro` (`midjoin_pro.cpp`) starts as soon as play has stopped, on a copy of the
team's table, and `UpdateModel` loads the files through a model nobody sees (skater 17's, goalie 19's) while the
old one stays on the ice. What is left is about 0.4 s for the parts made per skater, during the stoppage.

### Random numbers

Every A tick of an online match starts the main RNG from the match's port and the A ticks counted since
StartMatch (`online/client/netplay/sim_rng.cpp`). A joiner counted its own loading and none of the match it had
skipped (3 where the players had 103), so its seeds were never theirs. The checkpoint now carries the count and
the generator's words (tag `RNG1`), taken by joiners, spectators and players alike. Two players' copies differed
too (100 and 103) until the opening faceoff. No drift has been traced to this: the ones first put down to it were
the wrong record X, next.

### Starting on the players' own record

A joiner that starts a record early or late (runs q1, h3, w4h) plays every input a tick off, until a CPU skater
or a goalie reacts to one 220 to 305 ticks later. X was told by one byte of its record, which its neighbours can
share; now by the last eight records, for every player (above). The players' copies and the joiner each log the
eight, and the rig fails a run where they differ ("every joiner started on the players' record X").

**The start gate.** The game counts nobody's inputs until every player has sent one (`sub_83210B60`,
`sub_8320EED0`). The joiner's `SlotRules` let each player in at their own first input. When two players' first
inputs reach the relay a tick apart, every record of the joiner's then held one player's input beside another's
from the next tick, all match. In run e1 both joiners missed four faceoffs in a row that way (X never showed
everybody's 0x10 with the right byte), waited four minutes, then started at the fifth and split. The gate is now
the game's own; `tools/tests/test_observer_feed.cpp` covers it and `-LateFirstInput` on the rig makes it happen.
The rig fails a joiner that misses a faceoff ("every joiner found its first faceoff").

**A pause between X and R.** The players' copies restore one or two records after X, but if somebody has the game
paused they take a record a tick for as long as the pause lasts (game 13621, 2026-12-30: X 3455, R 4196). The joiner
restored at once and then played the paused records as if play were on: 740 records early, with every later faceoff
looked up under the wrong number (`no stream checkpoint for X 6279 (newest 5539 ...): kept ours`), so nothing put him
back in step. The checkpoint has both numbers, and the joiner now leaves the paused records out (`PausedRecords`,
`JoinAct::kSkip`; `[join] the players paused between X ...`). A player who left during the pause leaves in the next record.
How many records a copy takes from X to R (one or two) depends on the flags in them, and the skip counter does not tell it
after a pause: the joiner is given the players' R again and again until it has restored, then goes on from the record after.

Rig: `otp_match.ps1 -Copies 3 -BlazeApi -Picks "LD,RW" -ChangeTeams 3 -Churn "paused 1; wait 22; press 3 H:LW; wait 60" -Env "NHL_TEST_FACEOFF_PAUSE=3"`
(`press` must come late enough that the joiner starts from the paused faceoff: its log has the `[join] the players paused` line).

| Run | Joiner | Result |
|---|---|---|
| pb3 | without the fix | out of step from the first records after the faceoff |
| pf3 | left out by the skip counter | one record too many left in, out of step |
| pf4, pf5 | as above | PASS: no compared record differed, later faceoffs match |

### The joiner's own player

A joiner plays with their own EASHL player for the position they took: ratings, name, number, height, equipment
and face, as if they had been in the lobby (`midjoin_pro.cpp`). Until 2026-12-21 they played as the CPU skater.

1. Live, the joiner's copy builds the player from its profile as the lobby does (`OwnPro`, 556 bytes) and sends
   it on its stream (`P`, u16 length) before `J`. A new seat request asks for both again: another position is
   another build.
2. Each player's copy, on `RSJOIN`, asks the relay for it (`RSJR 2`, `c1_capture.cpp` `AwaitPro`). The relay
   answers once the joiner is live, and counts the copy as ready when it says it holds it (`K`). Spectators get it
   on the stream (frame type 6, `PRO`, right before the slot's `OWNER`).
3. At the hand-over, on the same record everywhere, `SeatPro` writes it over the position's first-line player (a
   goalie's or a 3 on 3 joiner's over the player he controls, `midjoin.cpp` `ProPlace`: a team can start goalie 18 or
   19, and until 2026-12-26 a joiner in front of 19 had his build on 18) as `sub_832170E0` does, in both of the
   match's team tables, and loads the skater's ratings again. It draws no
   random number. It also sets the hand he shoots with (`+0x130` of the skater's object, from the player's record
   `+398`, a goalie's `+438`): the game does so only as it resets skaters for a faceoff, before the hand-over, so a
   joiner of the other hand than the CPU skater held his stick upside down until the next whistle (2026-12-24).
4. The renderer rebuilds that skater's model: his name and number are drawn again on the texture all forty
   jerseys share (`sub_8362E3C0`, done for everyone only while the match loads), his old model goes, the new assets load, and he is not drawn until
   they are in (`UpdateModel`, log `[pro] skater N's model rebuilt in M ms`). Another copy taking longer changes
   nothing in the match.
5. The faceoff checkpoint carries the players brought so far (tag `PRO1`), for a copy that starts later and for
   one that missed one. A player stays when his joiner leaves, as a starter's does.

A profile with no created player, or one that does not fit the position (a skater in goal), brings none and the
CPU skater stays. The rig fails a run where two copies seat different players ("every copy seated the same
player for each joiner").

### The joiner's own grades

The grades on the screen (position, team, stats: `sub_82AC5BD8`, `sub_82AC6A80`) look for this copy's own entry in one
lineup, that of the session's local side (`*0x83B6DCFC` + 108; `sub_82ABC5A8`). A spectator's side is pinned to 0
(`observer.cpp`), so a joiner on the away team was not found, and a player not found has raw grades of 0: an F for the
position, but middling ones for team and stats. The hand-over (`Give`) now sets the side. The grades that count were
always right: the match report finds the player by itself.

### Club scouting

The list of both teams' players (`GetClubScoutingResults` -> `sub_82A83E48`) reads the users table each copy fills before
the match. A joiner's has nobody who plays ("no skaters / goalies to display"), and the players' never listed the joiner.
Once somebody joined, and on every spectator's copy, its two lookups (`sub_8313DFB8` by lineup slot, `sub_8313E000` by
position) answer from the lineup while the list is made (`midjoin_scouting.cpp`). Somebody who was there from the start
keeps their club on the players' copies; a joiner's club, and everybody's on a joiner's copy, is not known.

### Freezes and crashes while a joiner loads

- The loading movie closes as the joined match starts. Its decode thread could be asleep on a picture buffer a
  lost decode job never gave back; the render thread waited for it for ever, the sim crawled at 7 ticks a second
  and the joiner lost the server (run n3). `shared/media/movie_shutdown.cpp` ends both waits after a second.
  Rig: `NHL_TEST_MOVIE_STUCK=1` treats every closing movie that way (runs q1, e1, e2).
- A joiner whose first packet reached the relay before the relay knew it got the match start a second late, when
  the side-select screen was already up. That screen answers it by leaving the game ("The game timed out before you
  were ready"); the match load went on without a game and crashed (runs m1 and h2). A joiner's lobby screens no
  longer get the event (`online/client/spectating/late_start.cpp`). Rig: `NHL_TEST_DROP_FIRST_DATAGRAM=1`.
- At such a load, and twice in production, an AI object was null or held floats in place of its pointers:
  `shared/runtime/ai_tuning_guard.cpp` logs its words and skips it.

The rig checks these on every run: "no human sat on the bench while a CPU played" (10 s of play off the
ice, out of the box), "the joiners' cameras look from their own end", "countdown never went up".

## How it works for players

1. Players make a session in **EASHL > Lobby > Team Play Lobby** as always (OTP Club Rules on;
   Format 5 vs 5 or 3 vs 3) and play.
2. Someone who wants in goes to the same room. The match is one row, "Player1's Lobby   5v5  2nd 12:34"
   (the Rust server; above), so **A on it > Join Game Session > OK** works as for a session in the
   lobby. **Y View Sessions** lists the match too, its row reading **"Mid-Game - N Open"** or
   **"Mid-Game - Full"**. The launcher's and the F1 menu's Lobbies pages have Join too.
3. Their game loads the match as a spectator and catches up. The **chooser opens by itself** once
   a position is open (above: logos, score, LEFT/RIGHT team, UP/DOWN position, A Join, B Cancel).
   BACK opens it again later. A full match is watched ("Match full: watching until a position opens"), and the
   chooser opens by itself when a position frees up.
4. Blaze holds the position; at the **next real faceoff** (never on a timer) every copy hands the
   position's skater to the joiner on the same input record. Everyone sees **"<gamertag> joined
   the match"** in the top-right corner (`renderer/core/nhl_chat_overlay.cpp`, under the update
   notice; `nhl::chat::PostMatchNotice` from `midjoin.cpp Give`).

Rules: any position the CPU plays can be taken (a leaver's too); club games take only the club's
members on its side; 3 vs 3 offers G, C, LD and one wing a side (both wings while neither is a
human's), never RD. Stats: a leaver gets a loss; a joiner who is there at the end gets a win but
not a loss; results are written once (idempotent).

### What a release needs

- Server `zamboni-config.yml`: `ObserverKey: <random>` (spectating; also turns on spectating for
  everyone) and `MidMatchJoins: true`. `tools/deploy/setup.sh` adds both when missing.
- The texts (Mid-Game rows, Join Mid-Game, the chooser's lines) ship in the roster/text pack
  (`tools/content/spectate_texts.py` via `tools/content/roster_default.py`): publish the pack with the release.
- Prod runs the relays in the Blaze process (`StartLocalGameServerProvider`), so joins reach
  Blaze. A separate ZProtocol game server provider has no channel for seat requests, lineups
  or joins: matches behind one can be watched, not joined.

### Fixes made for release (2026-11-12)

- **Spectators' faceoff checkpoints.** The relay now streams the checkpoint the faceoff agreement
  hands out (the first one per X), and spectator and joined copies load it at the restore as the
  players do (`c1_capture.cpp SpectatorAgree`). Run 62: at the hand-over's own faceoff two copies'
  archives were one byte apart; without this the joiner's copy split there.
- **The sync check and joiners.** The game's check compared each record's tag byte, a per-copy
  frame count: a joiner counts from its join, so every one of its records "differed" though the
  digests matched (run 62). `sync_vote.cpp` now compares the game state and time only and treats a
  tag-only difference as agreement (with two players it would have rewound the lobby). The relay's
  vote never used the tag.
- **Arrows.** A joined copy drew every arrow grey, its own too. The draw (`sub_83665BC0`, at
  0x83665FD4) greys an arrow whose skater's team is not the HUD's team, `*(*(*(hud+144)+116)+6744)`,
  which was -1 on a copy that started as a spectator; other humans' colour indices were also unset
  (0xF8). For the draw, the joined copy's HUD team is the joiner's and unset indices are 6, as on a
  player's copy (`midjoin.cpp DrawArrows`). Run 75: own arrow red, as on the players' copies (own red,
  opponents grey). Since 2026-12-20 a hand-over sets the ids as every copy sees them (`Give`): a
  teammate's by position, an opponent's grey.
- **A human's id** (lineup entry +0x1D) picks the arrow's colour and the gamertag drawn over them. The
  side select gives a teammate the entry (C 0, RW 1, LW 2, RD 3, LD 4, G 5) and an opponent the entry
  + 6, on each copy for its own side (78 players' matches, 2026-12-22); `Give` writes the same.
- **Rows are positions.** The game fills a team's lineup entries in join order; with Club Rules on
  nothing moved them, while everything here takes the entry for the position (`RSLU`, RSOPEN, whose
  build goes on which skater). In the first public match with a join (2026-12-22) a LD who was first in
  sat in entry 0: "LD" was offered while he played it, and the joiner's build went onto his skater. The
  rig never saw it, as its two players always picked C. `lobby_positions.cpp PlaceClubRules` now puts
  each human in the entry of their position (+0x18, which every copy has, a joiner's too) before the
  controller pass, and moves the user records' entry (+88) with it.
- **The two teams.** A copy that starts from a checkpoint never had the side select screen, so it played
  with the last two teams it had: other logos, jerseys, CPU players and ratings, and it fell out of
  step. The checkpoint names both teams and jerseys (tag `TMS1`), and the copy sets them as the
  side select does, before its match setup reads the team data (`midjoin_teams.cpp`). A spectator's too.
  Before the first faceoff there is no checkpoint. A copy that joined in the opening kept its last two teams, and was out
  of step as soon as their ratings, lines or goalies mattered (prod games 13259, 13398 and 13415). Every player's copy now
  also sends the four ids to the relay once its match is set up (`RSTD` + `TMS1`, `team_records.cpp` `SendMatchTeams`), and
  a joining copy waits up to 5 s for them (`StreamMatchTeams`; `NHL_JOIN_TEAMS=0` turns that off).
  The jersey is the one set (`SetUniform`): `GetUniform` answers the team's default after a captain picked another.
- **Name tags.** A match draws its twelve gamertags while it loads. A joiner's copy loads without ids, so
  every tag was its team's first entry's. `midjoin_tags.cpp` sets the table and draws a new human's tag again.
- **Lobby listing.** In-match games had no OpenToBrowsing, so the room listed none: the room's
  list keeps a match by its `OSDK_roomId` (`GameManager.FromRoomInProgress`), and live rows use
  the lobby settings (the client said "no longer available" otherwise).

## Built: the Blaze server

| Piece | Where |
|---|---|
| Positions, the claim, who played when, the outcomes | `online/blazeserver/MidMatch.cs` (one per game: `ServerGame.MidMatch`) |
| Stored outcomes and the stats' SQL | `online/blazeserver/MidMatchResults.cs` (table `eashl_outcomes`), `EashlStats.cs` |
| Match start / end, leaves, the club rule | `ServerGame.cs` (`NoteState`, `EndMatch`, `RemoveParticipant`, `MayPlayFor`) |
| The lobby's list and the join | `GameManager.cs` (`ListedAttributes`: `RSOPEN`; `JoinSeat`: `RSSEAT`) |
| Tests | `tools/tests/test_mid_match.ps1` (needs `dotnet build tools/blazeserver/BlazeServer.csproj -c Debug`) |

- **Positions** are `H:` / `A:` (home, away) and `G LD RD LW C RW`, e.g. `H:LW`. An open
  position is one no human holds or waits for: a leaver's, or one the CPU had from the start.
- **The list.** A match in progress that takes joins carries `RSOPEN`, e.g. `H:LD,H:RW,A:G`,
  beside `RSLIVE` in the game browser's entry. Nothing is open until the game's own lineup
  reached the server (`MidMatch.Lineup`).
- **The join.** `joinGame` with the player attribute `RSSEAT=<position>`. The server checks again
  and takes the position in one step (`MidMatch.Claim`): of two players asking at once, one gets
  it. Refusals: `GAMEMANAGER_ERR_INVALID_GAME_STATE_ACTION` (the match ended),
  `GAMEMANAGER_ERR_SLOT_OCCUPIED` (taken first), `GAMEMANAGER_ERR_GAME_ENTRY_CRITERIA_FAILED`
  (a club game's side the player is not a member of), `GAMEMANAGER_ERR_ALREADY_GAME_MEMBER`,
  `GAMEMANAGER_ERR_JOIN_PLAYER_FAILED` (anything else). A player who got the position is set up as
  a spectator of the match, with `RSSEAT` in their setup: they watch until the faceoff.
- **Cancelled** when the waiting player leaves or drops, the match ends, or the game's lineup
  shows a human in the position. A cancelled join leaves no trace in anyone's stats.
- **The faceoff.** `MidMatch.Enter(player)` makes the position theirs. Nothing calls it yet (see
  "Not built").

### Results

**The report.** The game writes a line for each user in the table it fills while a match is set up. A copy that joined
has nobody in it that plays now, and sent a report without any line: no stats, no XP, and an end screen that waited
for them. `midjoin_report.cpp` fills the table from the lineup while the report is made and leaves only this copy's
own line, under the id 1; Blaze puts the sender's in (`reporting.rs` `own_line`). One who left and came back
is reported as a quitter by those who stayed; their own line replaces it.

Decided once, when the match leaves `IN_GAME` (or the game is removed), from who was in play at
the end. Nothing is written while the match is on, so leaving and coming back changes nothing in
between.

| The player | Counts as |
|---|---|
| There at the start and at the end (also after leaving and rejoining) | The game's result, as before: no row stored |
| Played, and not there at the end (replaced or not; a replacement who left too) | A loss: their win does not count, the game is a loss, and they get a line (their position) if no report brings one |
| Came in during the match and there at the end | A win counts; a lost game is a game played, not a loss |
| Only waited for a faceoff | Nothing |

`eashl_outcomes` has one row per game and player (`ON CONFLICT DO NOTHING`), and `MidMatch.TrySettle`
gives the outcomes once, so a repeated end, a repeated event or a restart cannot count twice. As
for every EASHL game, a game counts only once it has a result (someone won, or it was played to
the end).

## Not built

1. **The lineup's way to the server.** The Blaze server and the relay do not know who plays
   where: lineups are lobby messages the relay forwards unread. Plan: each player's copy adds
   its lineup (slot to team and position; CPU positions) to what it already sends the relay at
   every faceoff (`src/online/c1_capture.cpp`, the checkpoint side channel), the relay passes
   it to Blaze over the game server link, and Blaze calls `MidMatch.Lineup`.
2. **The game: giving a skater back to a human.** The faceoff itself is a reliable event: every
   copy leaves the SYNCHING barrier on the same input record (X) and restores on the next (R),
   and a spectator already joins a running match there (`documentation/online/spectating-live-join.md`). What
   does not exist is the reverse of a drop. The stock drop (`sub_831423E0`) marks the slot gone
   in the QueueManager, moves the sync checker, clears the input system's valid byte, recounts
   the humans, gives the slot's lineup entries code -1 and writes the lineup and GameTeam; no
   stock path undoes it. The game does apply a remote lineup write during a match, though: a
   pause-menu lineup change travels as a type-2 lobby message and `sub_832122C8` /
   `sub_82C38DE0` apply it with the entries' controller settings
   (`documentation/archive/netcode-research/r8-feeder-seam.md`, findings 17-19), so a lineup entry can change
   owner mid-match by a stock path. It applies when it arrives, not on a record, so host code
   must hold it and apply it on X on every copy. Plan: the joiner's copy loads and catches up as a spectator; the relay
   names a faceoff; on that X every copy marks the slot present again and writes the lineup with
   the joiner's code, and from R the joiner's copy sends inputs as that slot. To prove on the
   3-copy rig with per-tick digests, as the spectator join was. Until it holds, nothing here is
   reachable by players (`MidMatchJoins` stays off).
3. **The lobby screens.** The game browser row of a match in progress (patched for spectating in
   `src/spectate_ui_assets.inc`) gets the open positions from `RSOPEN`; A offers Join and
   Spectate, then the positions to pick from; the refusals above show the game's message popup.
4. **The relay.** Admit the waiting player's slot at the named faceoff, tell Blaze
   (`MidMatch.Enter`, and the observer becomes a participant), and cancel on a drop.

## Rig findings (2026-11-10)

Probe: `NHL_MIDJOIN_PROBE=1` (`online/client/spectating/midjoin_probe.cpp`) logs the state below at every
FACEOFF enter and around a drop. Two-copy Team Play matches, one human a side
(`scripts\otp_match.ps1 -Env NHL_MIDJOIN_PROBE=1`).

- **Slot list.** `QM+0x4C[0..11]` holds 0..11 from the start; `QM+0x44` is how many are live (2).
  The checker `QM+0xD74` was 0. The input system's 12 flag entries (`NHLInputSystem+0x14`,
  `{u32 flags, u8 valid}`) have valid = 1 for the live slots only. A new slot is therefore the
  count and one valid byte, not a rebuilt list (to prove: nothing else keys on the count).
- **Lineup.** `gd+0x68` / `+0x6C`: six 48-byte entries per team and 4 more bytes (292). An entry:
  +0 the owner (`FFFFFFFF` CPU; 0 the local player; the game index << 8 a remote one, so each
  copy holds its own form), +4 the gamertag, +0x1C 1, +0x1D 0 local / 6 remote, +0x24 1,
  +0x28 1, +0x2C `01010101`. A CPU entry: `FFFFFFFF`, no name, +0x1D `FF`, +0x28 `FFFFFFFF`.
  Both players' entries were entry 0 of their team.
- **Controllers.** The list at `*NHLInputSystem` has one controller per human entry (+0x54 the
  owner code as this copy holds it).
- **A lineup entry can change owner mid-match on every copy alike.** `NHL_MIDJOIN_TEST_LINEUP=1`:
  at the second faceoff both copies wrote team 0's entry 1 as owned by index 3 ("Player3", not
  in the game) with the stock `sub_82C37508(gd, 0, 5, buf, 292)`, the drop's own write. Both
  lineups took it, nothing crashed, and the copies' per-tick digests stayed identical from that
  record (5874) to the end of the run (6273) (`tools\digest_compare.py`). No controller was
  made for the new owner: that, the live-slot count and real inputs for the slot are the next
  steps.

Building in this worktree (no shared build view from a sandboxed session): junctions for
`generated\` and `third_party\*` to the main checkout, `REXGLUE_SDK_SRC` = the patched SDK
(`Downloads\nhl-sdk-fix`), CMake's `FETCHCONTENT_SOURCE_DIR_PLUME_DXC` / `_GLSLANG` = the main
build's `_deps`, and `amd_fidelityfx_vk.dll`, `ffmpeg.exe`, `nhl_enhancements.ini` copied beside
the exe.

### The owner's controller (run 3)

- A controller is made by `sub_8360E0F8(NHLInputSystem, code)` (find it in the list, else
  allocate 100 bytes, construct with `sub_8360DBB8(controller, code)`, link). It is reached only
  through the flag setter `sub_8360E9F0(NHLInputSystem, code, flag, on)` with flag 1, 2 or 4.
- The remote lineup apply `sub_82C38DE0` and the entry setter `sub_82C362D8(lineup, entry,
  code, local index)` only set flags 0x10 to 0x400 on a controller that exists (`sub_8360D598`
  finds it, and an entry without one is skipped), so neither makes one.
- `sub_8313D6F0()` (no arguments; called once, from setup state 3 `sub_83217878`) walks both
  lineups and, for every entry with an owner, sets the owner's flags 1 and 2 (making its
  controller) and applies the entry's settings (+0x20 scheme, +0x24, +0x2C..+0x2F). It finds or
  makes, so running it again is safe.
- **Run 3:** the run 2 write, then `sub_8313D6F0()`, at the second faceoff (X 5949) on both
  copies. Both got a fourth list entry with code `0x300`; the digests stayed identical to the end
  (record 7445, 50 s of play, through the next faceoff at X 7392), and both copies' checkpoints
  for X 5949 and X 7392 had the same archive hash, now with the new controller in them.

So on the copies already in the match the hand-over is: the lineup write, then
`sub_8313D6F0()`, on the same record. Still to do there: make the slot live (`QM+0x44`, the valid
byte) on the record its first input arrives, and prove the skater takes that input.

## Design for the rest of the game side (decided 2026-11-10, not built)

The joiner stays on the relay's spectator stream for everyone's inputs (its own too) and only
sends its own; it never switches to the players' CombinedInputs. Its controls take one more hop
than the others'; converting it to a full player link is a later step only if that is felt.

1. **Who and where, ahead of time.** Blaze sets a game attribute (`RSJOIN`: relay slot, team,
   lineup entry, gamertag) when the claim is made; every copy reads it as it reads `RSWCH`
   (`src/online/match_rules.cpp`).
2. **The relay** (`Dedicated.cs`): on Blaze's word, at the next faceoff checkpoint it receives
   (`RSC1`), the waiting spectator's game connection becomes the player in that slot: roster
   update, its inputs in every tick (CombinedInputs and the spectator stream's TICK frames).
3. **The record.** The slot's first real input marks it: the merged record that first carries a
   valid flag entry for the slot. On that record's staging every copy writes the lineup entry and
   runs `sub_8313D6F0()` (rig-proven above); the valid byte comes with the record's flags.
4. **Players' copies, the merge.** The QueueManager handler `sub_8313E540(QM, message, slot)`
   takes inputs for any slot whose `QM+0x4C[slot]` is not -1 (all 12 are), decodes against
   `QM+0x19C + slot x 0xFC` and pushes to the queue at `QM+8 + 4 x slot` (vtable +0x18 room,
   +0x14 push); only the merge `sub_8313EA38` goes by the live count `QM+0x44`, which it reads
   every pass. The merge pairs each slot's n-th queued record, so the new slot's first input
   must sit as deep in its queue as the same tick's inputs sit in the others'. Plan: the handler
   holds a not-yet-live slot's messages; after the receive `sub_83210B60` returns, the slot's
   queue gets (another live queue's depth - held messages) blank records (0xFC, byte3 2), the
   live count goes up and the held messages go through the stock handler. To settle first: the
   queue object's depth fields, `QM+0x3C`, the human counts and the sync checker's view of the
   new slot.
5. **The joiner's copy.** Its feeder gives the new relay slot a game index and a queue with the
   same blank fill (frames are whole ticks there), and from the record in 3 its local slot and
   index are the new slot's, its lineup entry is the local form (owner 0). Sending: the stock
   input driver `sub_8313A930` -> `sub_83142DF0` is off on a spectator and does much more than
   build and send (sync records, the checker, its own queue push); what of it a joiner runs is
   open.
6. Then: the lineup's way to Blaze, `MidMatch.Enter` and the spectator-to-player change on Blaze,
   the lobby screens, and three-copy rig runs (`otp_match.ps1 -WatchAt` is the base).

## Built since (2026-11-10, evening): the join end to end, not yet run in a match

More facts from the image and probe runs:
- `sub_8313AA50(QM)` is the game's "add a slot": it makes the slot's input queue (200 records)
  at `QM+8 + 4 x count` and raises `QM+0x44`. Setup calls it once per player
  (`sub_83214768`). Queues exist only for live slots, so the handler must never see a message
  for a slot that is not live.
- A slot queue is a ring: +4 the records, +8 a pointer to the read index, +0x18 the write
  index, +0x10 its size (201); vtable `0x822C645C`, push `sub_8360B320(queue, record)`.
- The comm's receive `sub_83210B60` walks the 12 relay slots in order for each round and sends
  the QueueManager one message per row that is active in `comm+0xC60` (the row gives the game
  index): type 3 for an input (an Empty repeats the saved one), type 6 for a slot that is
  disconnected or not in the roster. The recipient's own slot is one of the 12.
- A spectator's copy: local slot = the players' count (free index N + 1), its own comm row is
  row 11 with index -1, and it already has a controller for owner 0.

Code (all behind `NHL_TEST_JOIN=<team>:<entry>:<gamertag>`, the rig's stand-in for the Blaze
attribute; without it nothing runs):
- `online/client/spectating/midjoin.cpp`: players' copies give the joiner's relay slot its comm row, drop
  what comes for it until its first real input, then add the slot, pad its queue with blank
  records and let the input through (`sub_8313E540` hook); every copy hands the lineup entry over
  on the first staged record whose flag entry for the slot is valid (`sub_8360E7D8` hook); the
  joiner's copy starts (`JoinerStart`) when a relay tick lists its slot.
- `observer_feed.cpp`: the feeder admits the new relay slot the same way (`FeedAdmit`).
- `observer.cpp`: a joiner that is in (`midjoin::Playing`) runs the stock input driver and comm
  receive.
- Relay (`Dedicated.cs`): `PromoteAtFaceoff(name, slot)` / `CancelPromotion`; at the first
  faceoff checkpoint after the request the spectator's game connection becomes the player's
  (`Promote`), and that player is sent every slot's entry each round, its own too (its game
  still holds the index it watched under). `NHL_DEDICATED_TEST_PROMOTE=<s>` for rigs.
  Tested: `tools\test_observer_relay.ps1` ("a spectator takes a slot at a faceoff").

Rig command (three copies; needs the PC's GPU to itself, another running game makes the
scripted menu presses miss):
`scripts\otp_match.ps1 -Out <dir> -Exe out\build\win-amd64-vk-ffx\nhllegacy.exe -GameRoot <game> -Seconds 260 -WatchAt 15 -Lock <file> -Env "NHL_PROBE=1,NHL_MIDJOIN_PROBE=1,NHL_TEST_JOIN=0:1:Player3,NHL_DEDICATED_TEST_PROMOTE=20"`

Known gaps before it can pass: the joiner's spectator-only behaviours (camera, HUD tag, pause
menu, intermission A taps, the 0x4 flag answer in `observer_alias.cpp`) are still on; its
lineup and strategy changes are not sent; the sync vote's view of the new slot is untested.

## Rig runs 7-9 (2026-11-10)

- Run 7: relay promotion and the joiner's side worked (the joiner sent inputs, read them back
  through the stream, owned its skater), but players' copies never admitted the slot: DirtySDK's
  input queue (`comm+12`) reads entries only for indices below its player count (+1500) and gives
  kind 5 past the roster it knows (+6799). Fix in `BeforeReceive`: raise +1500 to the joiner's row + 1.
- Run 8: with that fix every copy admitted slot 2 and handed over the skater on the same faceoff
  (X 7893). But the joiner's copy (p3) differed from the players from kickoff (index 187), before
  any join: a spectator-side divergence unrelated to the join, so this run cannot judge the join.
  P1 and p2 stayed identical; the relay's sync vote then flagged the joiner out of step. Also: the
  blank padding differed between p1 (1 record) and p2 (9): the queue-depth alignment is not right
  yet and must be fixed before the copies can agree after a join.
- Run 9 (longer match): failed before the match; not read.

Next: (1) find why the spectator copy diverged from kickoff in run 8 (it matched in run 4);
(2) make the blank padding deterministic: count from relay ticks, not queue depth at receive time.

## Rig runs 10-17 (2026-11-10, evening): the join holds when the joiner's skater is held remote

Fixed along the way:
- Players' copies: DirtySDK's input queue (`comm+12`) only reads entries for indices below its
  player count (+1500); `BeforeReceive` raises it for the joiner's row.
- The joiner's copy crashed (run 11): once in, its own comm receive passed its old spectator
  row (game index -1) to the QueueManager handler. On the joined copy the handler now takes
  nothing (its merge is the feeder's); a spectator that has not joined stays stock (dropping
  those made it drift at its live join, runs 8 and 9).
- Padding: the players' copies pad from another player's queue (their own fills on its own
  clock). The feeder now ends its merge pass when it admits a slot: merging on with the old
  slot list put the joiner's first input 3 ticks late on its own copy (run 14: records 2245 vs
  2248), invisible until a faceoff's flags (runs 12, 13: the joiner missed the SYNCHING exit).
- Relay: a promoted spectator's leftover packets no longer reach the spectator code (it threw
  NullReferenceException).
- Promotion must wait until the joiner's copy is live: promoted while it still fast-forwarded
  after its spectator join (run 16), its first input came 13 s late and the relay dropped it.
  The rig uses `NHL_DEDICATED_TEST_PROMOTE=60`.

Results:
- Run 15: all three copies take the joiner's first input on the same record (4118) and hand the
  skater over there; the joiner's copy then differs from the players 158 records into play,
  first in the joiner's team's skaters.
- Run 17 (`NHL_TEST_JOIN_REMOTE=1`: the joiner's copy holds its own entry in the remote form,
  0x300, as the players do): all three copies identical from the join (X 4296) to the end of the
  match, about 5,500 records and four more faceoffs. So the relay, the admission, the padding
  and the hand-over are right; what differs is the game treating a local (code 0) owner
  differently from a remote one. The remote form is no fix: the joiner's input builder then
  owns no position and sends no pads.

Next: find where a local code 0 owner simulates differently from a stamped remote one (static
read in progress), and make the joiner's local controller behave as a remote one in the sim
while its builder still sends its pads.

## Rig runs 18-27 (2026-11-10, night): in sync; the joiner's stick does not reach its input yet

- The drift of run 15 was the joiner's own controller: its copy reuses the local controller it
  has had since its spectator setup, with that time's pads and heading (+0x58), where the other
  copies make a fresh one (run 18's controller dumps). Reset at the hand-over (pads +0x14..+0x53,
  heading, +0x61 to 0, pad field +0x10 to 0): runs 19-25 all three copies identical from the join
  to the end of the match, through every later faceoff, with the joiner in the local form.
  (+0x61 left at 1, as on a player's own controller, drifted: run 27, record 7560.)
- `otp_match.ps1 -JoinerStick`: once the relay promotes Player3, Player3's pad (and Player1's,
  for comparison) push the left stick around for ~40 s. The joiner's feeder logs every slot's
  sent position mask and pads (`[midjoin] slot N tick T`).
- Result (runs 23-27): Player1's sent pads follow the stick; the joiner's copy sends a pad for
  its position (mask 0002, team 0 entry 1) but it stays neutral. So the joiner's local
  controller is not bound to its pad. Player1's local controller holds live pad values; the
  joiner's does not, even with +0x10 at 0. Lead: the pad-to-controller binding is made in
  `sub_8360E9F0` when flag 1 is set on a local code (from `sub_8313D6F0` in setup), through the
  input objects' vfn 260/40 calls; on the joiner the flag may already be set from its spectator
  setup, so the binding is never redone. Next: clear the local controller's flags 1/2 before
  `sub_8313D6F0` runs at the hand-over (or call the binding directly), then rerun -JoinerStick.
- Run 28: clearing the local code's flags 1/2 (NHLInputSystem + 140: 07E9 -> 07E8) before the
  controller pass: still in sync, the joiner's sent pad changed (no 0x1000 default bit) but still
  carries no stick. The pad sampling path for local controllers needs a trace (which function
  reads XInput into a controller, and what selects the controller per signed-in user), not more
  field guesses.

## Rig runs 29-30 (2026-11-11): the joiner's stick reaches its input

- The local pad path (static trace, then run 29's probe): a reader object per connected pad
  (NhlLocal `*0x83D18BEC` +752, made by `sub_8360EC30`, +20 its code) is sampled on the sampler
  thread (`sub_8360F3F0` -> `sub_8360EFA0`) into a buffer per code (NhlLocal +800). Each frame
  `sub_8360F950` pops code N's pad into a local controller (+0x24, the +0x10 toggle set to 1),
  but zeroes it when NhlLocal +432 ("pad input on") is 0. Staging (`sub_8360E7D8`) then fills
  every controller from the received record, so a joiner's controller only echoes what it sent.
- Run 29: on the joiner's copy NhlLocal +432 was 0 (Player1's: 1). The spectator path turns it
  off: `sub_8314DAE0` (from a countdown in `sub_8314E1A0`) stores 0; only the constructor
  (`sub_8360F1E0`) stores 1.
- Fix (`Give`, own copy): NhlLocal +432 = 1 at the hand-over. Run 28's clearing of the code-0 input
  flags (NHLInputSystem +140) is reverted: it was a guess and the joiner now matches a player.
- Run 30: the joiner's sent pad follows the scripted stick (LX full right/left, `7f`/`81`, with the
  0x1000 button bit and the heading byte as a player's carry), and all three copies stay
  identical from the join to the end of the match.

## Rig run 31 (2026-11-11): the joiner's copy plays as a player

- Once joined (`midjoin::Playing()`), the joiner's copy drops the spectator extras: the menus are
  told it is not spectating (no SPECTATING LIVE tag, a player's pause menu), the intermission
  A taps stop (they would now be passes and shots), and the camera goes back to the profile's,
  with the bumpers and Y left to play. `g_playing` is atomic (read by render and input threads).
- Run 31: the joiner's screen shows the normal scorebug and game camera, no tag; its stick still
  reaches its sent pad (`7f`/`81`). p1/p3 identical throughout. p2 alone differed for 22 records
  inside the faceoff barrier before X 9202 (a 33 ms hitch; it stepped one frame while the others
  waited) and was put back by that faceoff's restore: the stock recovery at work, on a player's
  copy none of these changes touch.

## The join through Blaze (2026-11-11): RSJOIN, the live byte, the lineup feed

What replaces the rig's `NHL_TEST_JOIN` / `NHL_DEDICATED_TEST_PROMOTE`:

1. **Lineup feed.** At each faceoff a player's copy sends, beside its checkpoint, its humans'
   positions: hello `RSLU 1`, u32 length, `"<team>:<entry>:<gamertag>,..."` (team 0 home; entries
   in the side select's order C, RW, LW, RD, LD, G: `SeatId.FromEntry`). The relay takes it from
   players' addresses only and passes each change on (`ObserverStream.Lineup`; managed event
   `lineup`; node link `lineup`); Blaze calls `MidMatch.Lineup` (`MidMatchFlow.Lineup`), which opens
   the CPU's positions in `RSOPEN`.
2. **Claim.** `JoinSeat` queues the position and, before the spectate answer is built,
   `MidMatchFlow.Next` sets the game attribute `RSJOIN = "<team>:<entry>:<gamertag>"` (one join at a
   time; the next goes out when this one ends) and asks the relay (`Dedicated.RequestJoin` in
   process; managed `{"cmd":"promote","name":"@<gamertag>"}`; node link `promote`). Pushed after the
   answer, the joiner's own copy never had it (run 32).
3. **Live.** Every copy takes RSJOIN up between joins (`midjoin::Announce` from the network pump,
   adopted on the game thread). The joiner's copy, once it plays within a second of live at x1,
   sends one `J` on its relay stream (the stream took no bytes before; any other byte still ends
   it). The relay marks the observer `JoinReady`.
4. **Faceoff.** The relay places a `JoinReady` spectator in the first free slot and promotes it at
   the next faceoff checkpoint, then tells Blaze (`Dedicated.Joined`; managed/node `joined` with
   `slot` or null), which calls `MidMatch.Enter` and sends the next join or clears RSJOIN.
5. **Leaving.** A promoted joiner is still a spectator to Blaze. The relay's player-leaving for its
   slot reaches `MidMatchFlow.SlotLeft` (a loss); leaving through Blaze reaches `Observers.Leave`.
   A waiting joiner who leaves, or whose position a human took (`Lineup`), is cancelled at the
   relay (`cancel_promote`) and the next join goes out.

Rig: `RINKSIDE_TEST_SEAT=<gamertag>:<position>` (Blaze) turns joins on in any relay mode and makes
that player's Watch a claim: `otp_match.ps1 ... -Env "NHL_PROBE=1,RINKSIDE_TEST_SEAT=Player3:H:RW"`.
The ZProtocol game server provider path has no channel for these (as for observer revokes).
Tests: `test_mid_match` (entry mapping), `test_observer_relay` (RSLU, `J`, RequestJoin by game id,
the managed commands and events). One older check there ("the players' rounds carry one more
entry") fails now and then on timing.

### Rig runs 32-34 (2026-11-11): the Blaze path end to end

- Run 32: lineup, claim, RSJOIN and the relay request all worked, but the joiner's copy never had
  RSJOIN (pushed after its spectate answer): fixed by announcing first.
- Run 33: every step ran (Watch -> claim -> RSJOIN -> `J` after a ~95 s catch-up -> promotion
  -> `MidMatch.Enter`), but Blaze cleared RSJOIN 6 ms after the promotion, before the slot's first
  input: the players' copies took it as a cancel and gave the relay row up, so nobody admitted
  the slot. Fixed: RSJOIN stays until a faceoff lineup shows the joiner in their seat
  (`MidMatchFlow._entered`; meanwhile their seat counts as held).
- Run 34 (stopped early by the session's memory guard; partial logs): all three copies handed
  team 0 entry 1 to Player3 on record 1934, then RSJOIN was cleared after the next lineup. The
  joiner's copy then split from both players at record 4117 (home team only, a float a bit off,
  ~2,200 records after the hand-over, no faceoff in between); p1 and p2 stayed identical. Suspect:
  clearing RSJOIN also reset the players' join state, which stopped their upkeep of DirtySDK's
  player count for the joiner's row (under `NHL_TEST_JOIN` it never reset). That upkeep now lasts
  the match (`g_count_floor`), and logs if it ever finds the count lowered.
- Run 35 (the same rig, with `g_count_floor`): every step ran again; all three copies handed team
  0 entry 1 to Player3 on record 3310, and Blaze saw the joiner in the lineup at X 4718. The
  joiner's copy split from both players at record 3610 (home skaters first, then puck, away,
  goalies; it never re-converged; its own sync check logged 1-2 ulp state differences), while
  RSJOIN was still out and no count was found lowered, so the count suspicion is ruled out. p1 and
  p2 stayed identical apart from the usual pre-game artifact.
- What differs from the runs that held (29-31, and 33 up to its missing hand-over): there the
  joiner's copy started from the match's first checkpoint (X 192-205, the opening faceoff); in
  run 35 it started from a later one (X 1135). So the lead is state a mid-match checkpoint does not
  carry (spectating-live-join.md section 2: event history older than the take, physics counters,
  OnIceSkater indices), which is harmless while the copy only replays (it matched to 3609) but
  matters once its own skater plays. Next: the probe digest now also hashes each object (columns
  `o0`..`o39`), so the next run names the first skater that differs: the joiner's (team 0 entry 1;
  a control-path difference) or another (missing state).
- Run 36 (the same rig, per-object columns): the joiner's copy started from the opening faceoff's
  checkpoint (X 207) this time, took team 0 entry 1 on record 6959 with the players, and matched
  p2 on every common tick to the end (about 3,800 records as a player). p1 alone differed on
  4 records (10624-10627) in a faceoff wait and re-converged: the stock recovery, as in run 31.
  So the Blaze path holds when the copy starts from the opening checkpoint; the mid-match
  checkpoint lead (run 35) is untested. To test it, Watch after a later faceoff (a larger
  `-WatchAt`), so the joiner's copy starts from a later checkpoint.
- Run 37 (`-WatchAt 90`): the match had no stoppage in its first 89 s, so the joiner's copy again
  started from the opening checkpoint (X 200). It took the seat on record 7431 with the players and
  matched both to the end (about 3,300 records). While it only watched, it drifted twice
  (records 3856-3991: puck and AD tick fields; 7361-7424: home skaters o0 and o12) and each time
  the next faceoff's checkpoint put it right, the spectator's stock repair. Which checkpoint a
  joiner starts from depends on the match's stoppages, so `-WatchAt` cannot force a later one. The
  test switch `NHL_JOIN_MIN_X=<record>` (observer_join.cpp) makes a joining copy skip checkpoints
  before that record, e.g. `NHL_JOIN_MIN_X=400` to wait past the opening faceoff.
- Run 38 (`NHL_JOIN_MIN_X=400`): no stoppage from the opening faceoff to record 7393, so the
  joiner waited about 4 minutes and no faceoff came after it: no hand-over. Faceoffs on demand
  come from period starts: `-PeriodMinutes 2 -Seconds 480 -Budget 900`.
- Run 39 (2-minute periods): the joiner's copy started from X 1682, took the seat on record 2647
  and split at 4564. The first column to differ is `ad_ac`, the gameplay LCG (AD+0xAC); home
  object o1 follows 3 records later. Stepping the LCG (seed*0xBB40E62D+1) between the copies'
  values: on record 4564 the players drew it 11 times and the joiner's copy 12. One extra draw,
  then everything after follows.
- Run 40 (the same, LCG probe on): the joiner's copy started from X 4212, took the seat on record
  8506 and matched both players to the end. So a mid-match start does not always bring the extra
  draw: it waits for some situation in play.
- The LCG is drawn by `sub_8330C2C0` and inline in 16 more functions (the multiplier built by
  `ori rX,rY,58925`); run 40's log of `sub_8330C2C0` alone saw about 1.4 of the ~12 draws per
  record. `src/online/probe_lcg.cpp` (`NHL_PROBE_LCG=1`) now wraps all 17 and logs each call that
  moved the state: "<record> <function> <caller LR> <before> <after>". Run 41 was stopped by the
  session's memory guard before its hand-over.
- Run 42 (the same, all 17 LCG functions logged): the joiner's copy started from X 4201, took the
  seat on record 7207 and split at 7395. This time the first and only column to differ there is
  home object o1 (body position/velocity); the LCG draws matched draw for draw until record 7410.
  So the extra draw in run 39 was a consequence: the root is object o1 moving differently on the
  joiner's copy (likely the joiner's own skater, team 0 entry 1).
- Lighter rig copies: `scripts/online_local.ps1` takes `$env:RINKSIDE_RIG_ARGS` (extra settings
  for every copy, e.g. `--audio_mute`) and `$env:RINKSIDE_RIG_LOW_PRIORITY=1` (below-normal
  priority). The window size comes from `nhl_enhancements.ini` beside the exe (the build's own
  settings; it was borderless fullscreen at 1920x1080), not the command line: the worktree build's
  ini is now windowed 640x360 (`.bak` beside it).
- Next probe: `NHL_PROBE_DUMP=<object>/<object>` writes the raw bytes of those player objects
  (0x2000 from the object, 0x200 of its trajectory body) every 32nd record to
  probe_dump_<pid>.bin; `tools/analysis/dump_compare.py p1 p2 p3` lists the words where the two players
  agree and the third copy does not, and the first record each offset differed, to find the
  field that already differs at the hand-over.
- Run 43 (dumps of objects 1 and 0): the joiner's copy started from X 1136, took the seat on
  record 6426 and split at 6616 (190 records after, as in run 42; run 18's controller drift came
  160 records after). Most dump differences are noise (heap pointers, and 0x2000 bytes reach past
  the object: o0, in sync throughout, shows ~750). In o1, two things first differ at the
  hand-over and stay until the split:
  - byte +0x22C: 01 on the players' copies, 00 on the joiner's;
  - +0x1810..+0x1834, two 5-word records: (5, 1, 0x3E0, 5, 3) and (5, 0, 0x3D0, 4, 3) on the
    players' copies, still the reset form (-1, 0x80000000, -1, 0x80000000, 0) on the joiner's.
  At the split, o1's position, velocity and more fields follow. Next: `SkaterWatch` in
  midjoin.cpp logs those fields of all home skaters before and after each step of the hand-over
  (`sub_82C37508`, `sub_8313D6F0`, the joiner's controller reset) and for 512 stagings after, to
  find which step sets them on the players' copies and not on the joiner's.
- Run 44: none of the hand-over steps touches them; the first staging after the hand-over sets
  o1 +0x22C to 01 on the players' copies and 00 on the joiner's (the other home skaters: FF).
- Run 45 (`NHL_PROBE_WATCH=1`: the functions that store a byte at a player object's +0x22C,
  logged with caller and arguments when they change one): at the hand-over's faceoff (record 9850)
  every copy clears the skater bindings (`sub_83513DD0`) and rebinds them from `sub_83524C68`
  (LR 0x83524D8C) through `sub_83521318(record, skater)`. The records are a table of 0xA0 bytes at
  0x83C86230: +0 team, +1 index (copied into the skater's +0x22C), +148 the skater's index in its
  team (`sub_8299F628(team, i)` = `*(0x83C1D080 + 4 (team*20 + i))`). Player1's skater (o21) goes
  to record 6 on every copy; the joined skater (o1) goes to record 1 on the players' copies and to
  record 0 on the joiner's. This matches run 17 (the joiner's entry held in the remote form, 0x300,
  stayed in sync): the joiner's copy, with its own entry's owner code 0, orders that team's humans
  differently. Next: log the whole table at each step (run 46) to see how records are assigned.
- Run 46 (stopped by Claude Code's memory guard after the hand-over, record 2521): before it,
  record 0 (Player2, team 0 entry 0) holds o1 and record 6 (Player1) o21. The first staging after
  makes record 1 (the joiner; a record's index is team*6 + lineup entry, `sub_8351E500`) with
  +148 = 1: the same skater as record 0. The players' copies move o1 to record 1 (record 0 is left
  with no skater); the joiner's leaves it on record 0. The binding needs the skater's +0x22C
  (+556) to be the record's index or unset (`sub_83521318`), so whichever record binds first wins.
  The bind order comes from a per-copy list (`sub_83521220`: 0x83C85EE0 +2912/+2916, each node -> a
  record), so two records asking for one skater are settled differently on different copies.
- Run 47 (the same, again): the joiner's copy started from X 4230, took the seat on record 8284,
  and every copy moved o1 to record 1: in sync to the end (one differing record, the joiner's first
  before its load). Runs 40 and 47 passed from mid-match checkpoints too: the checkpoint kind is
  not the cause; the conflict is settled the same way only by chance.
- Also a gameplay bug on every copy: every human record asks for team skater 1 (the C; Player1's
  record 6 too), so the joiner at RW takes Player2's C instead of the RW. The fix is to give the
  joiner's record the RW's skater, which also removes the conflict. Run 48 logs each record's +3
  (the on-ice slot `sub_83524C68` falls back to: team object +424 + 4 slot), the on-ice slots, the
  home skaters' +556 and the bind order, to find how a record's skater is chosen.
- Run 48: the bind order differs (players' copies `0 11 10 ... 1`, the joiner's `11 10 ... 1 0`),
  and with it who wins o1: split. Team 1's on-ice slots at a faceoff (team object +424 + 4 slot):
  G 38, LD 32, RD 33, LW 20, C 21 (Player1), RW 22, so the roster holds forward lines as LW, C, RW
  from 0, defence pairs from 12, goalies from 18.
- Run 49 (`NHL_JOIN_SKATER=2`: the joiner's entry +0x28 = 2; stopped by the memory guard at record
  6649): +0x28 is the human's roster skater (its record's +148). Every copy left o1 on record 0
  and bound o2 to the joiner's record 1, whatever its bind order: in sync from the hand-over
  (record 3216) to the stop, 3400 records (the earlier splits came about 190 after).
- The fix (built): `Give` sets the joiner's entry +0x28 to its position's first-line roster index
  (entries C, RW, LW, RD, LD, G -> 1, 2, 0, 13, 12, 18); `NHL_JOIN_SKATER` still overrides it.
  Not yet confirmed in a full run without the switch.
- Run 50 (the fix, no switch; RW): the joiner's copy started from X 3822, took the seat on record
  5793 with roster skater 2 (o2; Player2 kept o1): in sync to the end (record 15381; the only
  differing records are the joiner's two before its load).
- Run 51 (the fix; `RINKSIDE_TEST_SEAT=Player3:H:LD`, entry 4): roster skater 12 (o12), the seat on
  record 5479: the joiner's copy in sync with Player2's to the end (15304). Player1's copy alone
  differed on 3 records in a stoppage (15079-15082, not live play) and recovered: the stock
  faceoff-wait difference of run 36, not the join.

## Rig runs 59-66 (2026-11-12): the lobby flow, 3 on 3, the notice, release fixes

Rig: `scripts\otp_match.ps1 -WatchAt 20 -JoinFromLobby -Env "NHL_PROBE=1,RINKSIDE_TEST_SEAT=Nobody:H:RW,NHL_DEV_PAD_REAL=1"`
(`RINKSIDE_TEST_SEAT=Nobody:...` only turns joins on). New switches: `-ThreeOnThree` (Player1's session
is 3 vs 3: `NHL_TEST_SKATERS=3`), `-JoinRight <n>` (chooser presses; since 2026-12-20 `-ChooseSeat`), `-JoinerStrategy` (d-pad strategy and
line calls by the joiner and Player1), `-JoinerQuitAfter <s>` (the joiner's game is killed), and a window
capture of every copy when the joiner enters (`shots\p<N>_notice.png`, overlay included). Blaze:
`RINKSIDE_TEST_FULL=1` makes every match full.

- Runs 59-61 (screenshots only): the Team Play Lobby room listed no match in progress and its players
  had left the room, so nothing could be joined from it. Fixed in Blaze (`FromRoomInProgress`,
  `RefreshPlaying`, live rows with the lobby settings).
- Run 62: the whole lobby flow (room member > Join Game Session > OK > chooser by itself > Home RW >
  hand-over at record 3211); all three copies' digests identical on every common tick. Found: the
  faceoff archive one byte apart on the joiner's copy at X 3198 and 6330 (fixed by `SpectatorAgree`),
  and Player1's sync check flagging the joiner on every record.
- Run 63 (5 vs 5, d-pad calls): hand-over at record 3050, the notice on all three copies; in sync from
  the join to the end of the run except the stock faceoff-wait blip at X 10606 on every pair (the
  players too), put right by the faceoff agreement. The arrow log showed the stock colours: own 0,
  every other human 6 (teammate or not), so a joined copy now uses 6. The sync check still flagged the
  joiner (its records sit at other ring indices): records are now matched by game time once a joiner
  is in.
- Run 64 (3 vs 3): every copy took Skaters 3 from the game; the players stayed identical to POST_GAME.
  The joiner's copy crashed 2 s into its x8 catch-up: the job scheduler's watchdog ("Job Scheduler has
  timed out") ran its report, whose guest stack walk faulted the host. Fixed in `shared/diagnostics/job_watchdog.cpp`
  (no report; the wait goes on, as with no watchdog). Likely also behind some player crashes on slow PCs.
- Run 65 (3 vs 3, Home LW, d-pad calls, the joiner killed 75 s in): RSOPEN listed no RD and both wings
  until the joiner held LW, then no home wing; the hand-over at record 3065 (roster skater 0); the
  joiner in sync with both players until it was killed; Blaze reopened both home wings; the players
  identical throughout; the sync check counted 1 differing record in 500.
- Seen on the joiner's copy in runs 63, 65 and 66: from the hand-over the EASHL intermission screen
  (Coach Feedback, "A Resume Game") covered half its screen. Run 66: the copy, catching up at x8, went
  through the 1st intermission (SITCOM 10, records 2102-3041) in under a second of real time; the
  spectator's A taps (every 1.5 s) closed none of its screens, the relay handed the position over at the
  next faceoff (X 3046), and a playing copy gets no taps. Its timed screen also ran out, so the joiner's
  own flags carried 0x4000 (`sub_829EC090`) from the hand-over on every copy. A spectator's A taps do not
  reach that screen (runs 67, 70). Fixed: a joiner whose first staging as a player shows that 0x4000
  gets A taps every 0.4 s for 3.6 s (the hand-over faceoff's setup, before the puck drops) and the bit
  is cleared 2.5 s in (`midjoin.cpp CloseLeftoverScreen`, `input_block.cpp`). Runs 71-72: no panel.
- Run 66 (5 vs 5, kept to the end of the run): the joiner's copy identical to both players on every
  common tick, from the hand-over through regulation into overtime (the match was 1-1 in OT when the
  run ended).
- Run 67 (5 vs 5, played to the end): the match went to POST_GAME with the joiner in; every copy, the
  joiner's too, sent its game report and got the result; Blaze settled Player3 as "came in" (a win
  counts, a loss does not). The joiner differed from the players only on its two records before its
  load, 114 ticks of one stoppage (the players differed in the same stoppage; the faceoff agreement at
  X 15255 put it right) and 8 ticks near the end; identical everywhere else.
- Runs 68-71: the leftover-screen fix (68-69 tapped too long, 70 too few taps, 71 as built); 68, 69 and
  71 identical on every common tick on all three copies, the joiner's screen clear.
- Run 72 (`RINKSIDE_TEST_FULL=1`): RSOPEN "-", no chooser, the spectator's line reads "Match full:
  watching until a position opens"; all three copies identical.
- Run 73: the chooser with teams: DOWN switched to "Team: Away (1 playing)", RIGHT x4 gave Away Right
  Wing; hand-over and all three copies identical on every common tick.
- Run 74: the arrows' HUD team was -1 on the joined copy (logged); drawn as the joiner's team.
- Run 75 (normal period length, the join mid-period): the players played on with no stoppage while the
  spectator joined and caught up (18:30:43-18:30:57); it entered at the next natural whistle's faceoff
  (18:32:30); players' window captures every 10 s show normal play. In runs 63-74 every join overlapped
  an intermission only because of the rig: 1-minute periods, and Player3 reaching the match about 56 s
  in, so the 1st period's whistle (record ~1900) came ~3 s before each join. Intermission lengths were
  the same with and without a join (17-33 s, the players' scripted A presses).
- The EASHL pause menu (Club Rules) has no strategy or lines items; strategy and line calls are the
  d-pad's, tested with the joiner in runs 63, 69, 71 and 76.
