# Live mid-match spectator join at a faceoff

Design for a spectator ("observer", `NHL_OBSERVER=1`) that joins a match in progress and watches it live, instead of replaying it from kickoff. It waits for a faceoff, skips every record before it without simulating them, and starts at that faceoff's restore. At the restore it loads a checkpoint that a player's copy captured and the relay delivered.

Names: "C1" here is the faceoff checkpoint (f3/f5), not observer-spec contract C1. X is the barrier-exit record, R the restore record (X+1, or X+2 under the team-mode frame skip), and an "index" is a count of popped records. `mgr` = `*(*0x83C1E89C+0x174)`, `S` = SitcomData 0x83C1D220, `AD` = 0x83C87508, `game` = `*0x83BFE998`, NHLInputSystem = `*0x83D18BE8`.

Status: built and on by default (`NHL_LIVE_JOIN=0` turns it off). Phases 1 and 2 ran (live-j2: digests equal to the players' on all 628 ticks from the restore). Phase 3's transport is built as "As built" in section 4 describes (relay-1: equal for 8033 ticks from the restore, across a later whistle's faceoff). Section 3.8 is not needed: once joined, the spectator is the players' copy.
- After a whistle it takes its own milestone, as the players do.
- At a period end, STORYTELLER parks until the FE runs its callback (f5 finding 6); the FE shows the intermission screens and holds the intermission (sub-state 3) until its own input entry shows 0x4 and then every valid one does (sub_829EF0F8). The spectator's screens get A taps (`shared/input/input_block.cpp`), and its own-entry 0x4 test answers the all-valid one (`observer_alias.cpp`, `sub_8360C910`), so it leaves the intermission on the players' record and the period transition (`sub_8331F150`, which also ends the render's replay mode) runs as on theirs (runs pd-3, pd-4). An earlier forced join at the next faceoff kept the sim right but froze the picture in that replay mode.
- X is found by the checkpoint's sequence byte on an all-valid 0x10 record within 48 records of its index: relay ticks and the players' record indices drift apart by a few records over a match (relay-4: 8 by record 8212). "(verified here)" marks claims re-checked in the image for this doc with `ppc.py`. Every other claim cites the research note it comes from, and its confidence is the note's.

The spectator never waits for a faceoff to come: it starts at the latest one already played and fast-forwards (x8) from there to live. It waits only before the opening faceoff, when no checkpoint exists yet.

What already works (runs on 2026-11-05): the observer's mid-match setup and match load, the pre-match lobby replay, the GameTeam skip, and per-tick digests equal to the players' through the pre-game, at a constant index offset (call it Δ).

## 1. What C1 carries, and where it is captured

Arcade Threes appends an optional 20-byte `PCK1` block after the other extensions.
Its four 32-bit words are the match seed, number of goals scored, home points
and away points. Restore these alongside the simulation RNG in `AgreeRng` to
rebuild the four-puck queue. Team points alone cannot identify the current puck,
since one goal can change both scores. No presentation timing travels with it.

**Capture point (verified here).** On the player, C1 is captured on R at the entry of `sub_8341C8C8` when it is called from `sub_83426430` (call at 0x834264A8, LR 0x834264AC). The archive argument there is `*(mgr+4)` after the restore-count swap (0x83426464-0x8342649C), so it is exactly what the player is about to load. The order on the player is:
1. X's A tick: SYNCHING exit, then FACEOFF enter, which requests the restore (0x8331E914).
2. R's A tick: the milestone driver runs any pending take first (0x8337D724; this happens in the GOOF_OFF skip chain, f5 8.4), then the restore (0x8337D750 → `sub_83426430`), then the capture.
3. After `sub_83410D90` (SynchFrameData) returns on the same tick: a check digest.

The player sends both after that tick. Taking C1 earlier would be wrong, because patches keep landing through X and on R (f1-f2 10, f3 14).

**Contents.**

| Item | Guest location | Bytes | Source |
|---|---|---|---|
| Milestone archive | buffer `*(*(mgr+4)+4)`, capacity 0x55F0 | `used`, about 19.8 KB | f1-f2 1, 13 |
| Used length | `*(archive+8) − *(archive+4)`, recorded after each take (`sub_83410CC0` after) | 4 | f1-f2 13 |
| Take tick | mgr+0xC (NHLSimTimer; written by the restore at 0x8341C920) | 4 | f1-f2 21 |
| SitcomData | 0x83C1D220 +0x00..+0x47 (never +0x48, a descriptor pointer) | 72 | f5 5 |
| Line-path bytes | `*(0x83C1D26C+4t)+0x148`, t = 0, 1 | 2 | f3 9 |
| FightMachine | `*0x83C716D4`, 16 bytes | 16 | f5 11 |
| Sync-record counter | `(*0x83C19FD8)+0x3C0C`, +0x3C0D | 2 | f5 23 |
| PlayerAI kept fields | `*(0x83C60F08+4i)` +0x34..+0x4B, i < 41 (table verified here: 0x83410E54-0x83410E78) | 984 | f3 6, 12 |
| LineChangeHUD pending | +0xDC/+0xDD per team (base not traced) | 4 | f3 12 |
| Adaptive holder | +0x919D, +0x91C8..+0x91D3 (base from `sub_83575F18`) | 13 | f3 6 |
| Key | X_p (player index), R_p − X_p, seqX (merged byte 2 of record X), S+0x44 after FACEOFF enter, sender slot | 12 | §3 |
| Checks | section-name hash (f1-f2 12); setup digest: GameTeam 2 × 0x9678 at `*0x83C1D610`, lineups, GameModeFlags 0x83AC5F60..+0x2F (f3 18); game+0x2C/+0x30/+0x38; frame-skip counter at X; post-restore digest of AD+0x138[12], +0x1F8 of 0x83C1D318[0..40] and the trajectories | ~64 | f3 18 |

The last three data rows (PlayerAI, LineChangeHUD, adaptive holder) are added by this design to cover f5 finding 20. Before PlayerAI is carried, check that +0x34..+0x4B holds no pointers. Copy the whole archive buffer, but hash only `used` bytes: the tail differs between copies, because takes alternate between two buffers (f1-f2 8).

**Load on the spectator (verified here).** At its own `sub_83426430` entry on R (LR 0x8337D754):
1. Compare the section hash and setup digest, and abort on a mismatch.
2. Write the archive bytes into `*(*(mgr+4)+4)`. Set mgr+0xC from C1 and mgr+0x10 = 0, so the swap at 0x8342646C cannot divert the load.
3. Write the SitcomData range, line bytes, FightMachine, counter, PlayerAI, HUD and holder fields.
4. Call the original.

Nothing else needs setting: `sub_8341C8C8` calls `sub_82E28100(archive, 1, 0)` at 0x8341C930, which sets read mode and resets the cursor to the buffer (0x82E2810C). The spectator holds a manager and an archive because its game-start reset took a milestone (0x833261D4, f5 22).

## 2. RNGs and state each copy keeps for itself

| State | Breaks a never-simulated spectator? | Action |
|---|---|---|
| Gameplay LCG AD+0xAC (0x83C875B4) | No, because it is inside the archive. Online, the restore keeps it. (Verified here: 0x8341C974 reads GameModeFlags+0x10, with r29 = 0x83AC5F60 from 0x8341C8E8, and skips the main-RNG draw and store at 0x8341C9A4/0x8341C9A8.) | Precondition: the spectator's online flag is 1 at R, otherwise its restore reseeds from its own main RNG. Log 0x83AC5F70 and AD+0xAC around `sub_8341C8C8`. |
| Main RNG 0x83B3A88C (24 B) | Probably not. It already differs between players (boot seed, presentation and render draws), and players stay identical (STATUS E2: 3.2 min; digest-1a: 0 of 600 sync records). No gameplay consumer on direct paths (f1-f2 16). Verified here: the story pick it feeds (0x83C1D3D0+0x238) and the CRT-rand pick (+0x1C8, 0x83325FE8-0x83326004) are read through getter 0x83314BB8 only by script and presentation code (`sub_82E44638`, `sub_83455FE0`, `sub_83456068`, `sub_834CD1F0`). The one gameplay-band reader, `sub_83335950`, reads index 4 (+0x10), not the picks. | Not carried. |
| CRT rand (per thread) | Probably not; its one gameplay caller is that script pick. | Not carried. |
| OnIceSkater indices +0x1F8/+0x1FC | Yes when players have permuted slots (goalie pull, penalty); otherwise the spectator's fresh history gives the same position order plus the referee alias (f3 10 slot model). +0x1FC is a slot pointer, so C1 cannot just copy it. | f3's shared fix on every copy: after `sub_83426750`, clear +0x1F8 = −1 and +0x1FC = 0 on 0x83C1D318[0..40], then `sub_8341EF48(referee)`. That changes the players' build too, so add it only if phase 1 shows +0x1F8 differing. |
| Event history older than the take | Unknown; readers not traced (f3 11). The spectator has none. | Measure (phase 1). This is a heap list, so it cannot be carried cheaply. |
| PlayerAI +0x34.., LineChangeHUD, adaptive holder | Unknown; all are plain fields. | Carried (§1). |
| Physics counters (engine step +0x17264, collision +0x9888) | Unknown, low (f3 5). | Add them to the check digest; carry them if they differ. |
| Heap layout | No evidence: heap addresses differ between players already (STATUS E2). | None. |
| Director target, cut-in camera, S+0x16 on X | Presentation, but the cut-in gates UIN input for 75-89 A ticks (a8). | Every copy runs `NHL_DET_CAMGATE=1`; f5 12b's director reset at FACEOFF enter on every copy only if phase 1 shows a UIN difference. |

Nothing needs resetting on all copies up front. The slot-index fix is the only shared change in view.

## 3. The spectator's sequence

One path serves every observer, whether it joins before kickoff or mid-match. A spectator always starts at a faceoff.

1. **Load and pre-game (works today).** The relay stream still starts at record 1 (§4). The spectator simulates the match's first records normally until its game-start take has run (mgr+0x15 = 1).
2. **Hold.** At the first pass boundary after that, the feeder holds: a hook on the OCUQ count `sub_8313A808` returns 0, so no ticks run. Passes end on a pair boundary, so X's first frame will be an A tick (f5 17). The screen shows the pre-game scene.
3. **Choose X.** The feeder has a SNAP (§4). If the latest is under 20 s old, it uses that one: x8 catch-up runs at about 1.75x real time on this PC (9.5 ms ticks), so a 20 s gap costs about 27 s. Otherwise it waits for the next SNAP.
4. **Find X in its own records.** The decoder copies wire byte 1 (the sender's sequence) into record byte 2 (verified here: 0x8314552C), and the merge keeps the first present slot's sequence (r8 6, 7).
   - X is the newest record with relay tick n ≤ the SNAP's arrival tick whose merged byte 2 = seqX and whose flags show 0x10 in every valid slot.
   - The sequence wraps every 128 records (about 4 s), and Empty repeats the same sequence (r8 2). With 0 or 2+ candidates, skip this SNAP and wait for the next.
   - Later SNAPs check that X_p − (own index of X) stays a constant Δ.
5. **Skip records before X** (f5 16), in batches of about 2000 per net pump. For each record:
   - peek through OCUQ vfn 0xC (`sub_8313D9E0`, which runs the drop handlers);
   - copy its 12 flag entries to NHLInputSystem+0x14;
   - apply each lineup position's pad with `sub_8360E5B0` (this keeps the heading +0x58 right);
   - call `sub_828A0360` twice, one call per frame. Verified here: it counts frames whose (*0x83D18BE8)+0x14 shows all-valid 0x200, skips on counts 5 and 6, and resets at 6 or on any other frame (0x828A03C8-0x828A03FC). It needs the same argument its caller `sub_828ADFD8` passes;
   - pop twice (vfn 0x10);
   - advance the probe index;
   - release LOBBY frames up to the record's tick (lineups, drops).
6. **X.** The feeder stops the skip with X at the OCUQ head and lifts the hold. On X's A tick (f5 8):
   - when the milestone driver returns, set AD+0xC9 = 1;
   - at `sub_8330C830`: if scripts are busy, run `sub_834D51B8(SM)` then `sub_834D2630(SM, 0)`. Run `sub_833D8FF8` only in states 6-8. Clear 0x83C60F00 and `**0x83AE83B4`;
   - if S+0 ≠ 2, call `sub_8330C890(2)` and add 1 to S+0x1C; otherwise run the original driver;
   - abort if the staged flags lack all-valid 0x10, or if game+0x2C ∉ {0,1,2}.
   - From SYNCHING exit on, the stock path runs, and the restore is requested on X. Each starting state's exit is in f5 9.
7. **R.** Load C1 (§1). R − X must equal C1's R_p − X_p, otherwise abort and log. Set the probe index to X_p + (own index − own X) so that digests line up with the players' unshifted. Then feed normally, with the existing x8 catch-up.
8. **Later faceoffs.** A live spectator receives TICK frames before the players simulate them, so it reaches X ahead of the SNAP. It applies C1 at every faceoff, which also repairs drift:
   - In SYNCHING, the count hook stops before any all-valid-0x10 record that no SNAP has confirmed yet (f5 14).
   - A wrapper on `sub_8330D2C8` runs only the non-exit branch except on the confirmed X (f5 13), so stale GOOF_OFF-skip 0x10 records cannot let it out early (f5 6).
   - A spectator that is not in SYNCHING when a confirmed X comes up is forced as in step 6.

This replaces the presentation-latch shortcut. The latch hooks in `online/client/spectating/observer.cpp` can stay: being early into SYNCHING is now harmless.

## 4. Transport

**Player to relay: a TCP side channel, never the game's protocol.** Every route through the game's router puts other players at risk. A lobby message with a new router type would reach the other players' `sub_8313D6C0`, which dispatches router+0x18+4×type unchecked (see `Deliverable` in observer.cpp) if any relay forwarded it. A side channel also keeps the 22 KB off the players' DirtySDK reliable channel. The design:
- Only the copy whose local slot (0x83D18BF1) is the lowest present QueueManager slot (QM+0x4C[i] ≠ −1) sends C1. Each copy decides this at R, so when that player drops, the next one takes over with no negotiation. A rig switch makes every player send, for the cross-check in phase 1.
- Sim thread at R: copy about 23 KB into a buffer and hand it over (microseconds). A sender thread connects to the relay's observer TCP port and sends `RSC1 1 <slot>\n`, then `u32 length + body`. It paces to 64 KB/s, which is about 0.35 s per faceoff, inside the stoppage, so it does not burst the uplink. It times out after 5 s, drops a C1 it cannot send, and logs.
- The relay address: `NHL_C1_SINK=ip:port` in the rig. In production, use the relay endpoint the game already connected to (assumption: online.cpp has it).
- New files: `online/client/spectating/c1_capture.cpp` (player capture and sender) and `online/client/spectating/observer_join.cpp` (hold, skip, force, load). `observer_feed.cpp` gains the SNAP parse and the count hook.

**Relay** (`online/zamboni/ZamboniDedicated`; new `C1Sink.cs`; `ObserverStream.cs` gains the frame type):
- Accept `RSC1` only from the address of a connected player whose slot matches, with the existing hello rate limit and a 64 KB cap. A forged C1 can only mislead spectators, and players behind one NAT share an address, so the slot check is best effort.
- The receiver thread queues each C1. The tick thread, the log's only writer, appends it as **SNAP (type 4): u32 relay tick at arrival, u8 sender slot, the C1 body**, and keeps a copy as `latestSnap`. Old observers ignore it: the feeder warns only on types ≤ 3, and 22 KB is under its 1 MB frame cap.
- A new observer gets `latestSnap` first, then the log from offset 0 as today. Later SNAPs arrive inline.
- With every player sending, the relay logs whether the slots' archive hashes agree (F2 at no cost).

**As built** (simpler than the above, for the same result):
- Every player's copy in a relay game captures each C1 and sends it (`online/client/spectating/c1_capture.cpp`). Blaze gives a relay game's players RSREL; a copy sends to RSREL's port at the address its game reaches the relay on (the Blaze server's, as XNetServerToInAddr answers), from the address it plays from. TCP, its own thread, 5 s limits, no retry. TCP because the 22 KB must arrive whole and nothing waits on it; the players' inputs stay on UDP.
- The relay (`ObserverStream.cs`) takes `RSC1 1\n`, u32 length, the checkpoint, only from a connected player's address, up to 64 KB, and answers `OK`. The tick thread appends the first checkpoint per X as SNAP (type 4): the checkpoint bytes alone (X is inside). A joiner gets the newest SNAP right after `OK`, then the log.
- The spectator's stream thread keeps the newest checkpoint by X; `JoinGate` takes it at the hold. `NHL_C1_DIR` still works for the rig (files, then the stream).
- The record index X is counted with `NHL_PROBE` off too (`probe.cpp`).

**Why the byte stream still starts at record 1.** The sim starts at the latest X, but the spectator needs the history before it:
- the decode bases: Versus sends changed pads as deltas, and team-mode Empty re-posts saved bytes (r8 2, 4, 5);
- each controller's heading +0x58, which can date from any earlier record (f5 16);
- the pre-game records that produce its own game-start take;
- the lobby messages (lineups, drops).

Skipping costs only decode, merge and pop per record. An hour of match is about 11 MB and about 108k records. Starting the byte stream at X would also need, from the capturing player: decode bases as of X − 1 (its QM's are ahead of X), controller states at X's staging, lineups and the QM slot list. That is phase 4, and only if join time demands it.

## 5. Build phases

**Phase 1: the cheapest test that proves or disproves C1, on the existing rig, with no relay change.**
- Players capture C1 at every R and write `c1_<X_p>.bin` (written, then renamed) to `NHL_C1_DIR`. Every player writes one.
- The observer keeps today's replay path, which runs from record 1 at x8, so it is behind and the files exist when it gets there. At each faceoff it finds X (§3.4), forces it (§3.6) and loads C1 (§3.7).
- Probes: X, R, seqX, the archive hash, 0x83AC5F70, AD+0xAC around the restore, the check digest, and Δ.
- Runs:
  - `tools\e2e\otp_match.ps1 -Out <dir> -Observer -Env NHL_PROBE=1,NHL_DET_CAMGATE=1,NHL_C1_DIR=<dir>`;
  - the same with `-ObserverJoinAt 60`, where the observer's history diverged from kickoff;
  - then `python tools\analysis\digest_compare.py` for player 1 against player 2, and player 1 against the observer.
- **Pass:**
  - the two players' C1 hashes are equal at every faceoff;
  - X is found uniquely every time;
  - the observer's digests re-converge to player 1's at R and stay equal until the next whistle, for at least 3 faceoffs in a row, in both runs.
- **Fail:**
  - players' hashes differ: there is no canonical C1, risk 3;
  - the observer differs from R+1: the first differing group, plus the check digest, names the missing state. Carry it, or apply the slot-index fix (§2), and repeat;
  - it converges then drifts later in play: a residual read only in play.
- Needs `digest_compare.py` to accept the index shift until §3.7's re-indexing lands.

**Phase 2: hold and skip.** Add §3.1-3.5 and use the latest file as the SNAP. Run `-ObserverJoinAt 60` and `-ObserverJoinAt 0`.
- Pass: as in phase 1 from the first R; X's controller bytes (+0x14..+0x43, +0x58) and frame-skip counter equal the player's; time from stream open to R under 30 s plus the wait for a faceoff.
- Fail: equal after R in phase 1 but not here means the skip is not equivalent (risk 6).

**Phase 3: relay transport and later faceoffs.** `RSC1`, SNAP, latest-SNAP-first, and §3.8.
- Pass: phase 2's result with `NHL_C1_DIR` unset; the observer reaches live and stays equal across a whole period; the players' tick logs (input delay, hold rate) and digests are unchanged against a run without capture.

**Phase 4 (optional): start the byte stream at X.** Only if join time is too long.

## 6. Risks and unknowns, ranked

1. **C1 is not sufficient for a copy that never simulated the match** (high likelihood that something is missing). Candidates: slot indices, event history, PlayerAI, physics counters, the holder, `*(G+0x18C)` (f5 21), and UIN outputs written on X. Settled by phase 1 `-ObserverJoinAt 60`: the first differing digest group after R, plus the check digest.
2. **The spectator's online switches differ from a player's** (medium). GameModeFlags+0x10 comes from the INHLOnlineState byte, set only by FE mode 0x10 (f1-f2 18); the observer's RSGO/StartGame route may skip it. The frame-skip gate (`*0x83B6DCFC`, `*0x83B6DD60` vfn 0x40, 0x828A0388-0x828A03B4, verified here) may also differ. Either one makes R reseed AD+0xAC, or skip different frames, so it diverges at once. Settled by phase 1's logs of 0x83AC5F70 at R, AD+0xAC before and after the restore, and `sub_828A0360` returns on both copies.
3. **Players' own archives differ at R** (medium; f1-f2 10, f3 14). CPU-coach patches follow AD+0xA8, which stalls in sub-state 2; FE goalie pulls and timeouts race R. Then no single C1 is right. Settled by phase 1's hash comparison with every player capturing; on a mismatch, log the patch LRs (`sub_82E28AC0`, `sub_82E289F0`).
4. **X identification** (medium). The 7-bit sequence wraps, Empty repeats it, stale 0x10 tails exist, and Δ may not be constant. A wrong X loads C1 at the wrong record. Settled by the phase 1 log: candidates per SNAP and Δ per faceoff. If ambiguous, add a hash of records X−7..X, with padding and drop bits masked (r8 6, 14), to the key.
5. **The forced transition misbehaves in some starting state** (medium):
   - script busy bits survive into R (f5 10);
   - sub-state 2 is re-requested on X's B tick;
   - the cut-in gates UIN after R on one copy (a8);
   - the period-end STORYTELLER park (f5 6), less likely here because a spectator has an FE.
   Settled by phase 1 logs of game+0x2C/+0x30, SM +0x3EC/+0x568/+0x57A on X..R+10, and vfn 0x280 per A tick. Use joins at 0, 60 and 120 s to hit different states.
6. **The skip is not equivalent to staging** (medium-low; f5 16, 17): the heading, the frame-skip counter, A/B phase, or drop handling. Settled by phase 2's comparison of controllers and the counter at X.
7. **Setup outside the milestone differs**: GameTeam beyond 120 B, lineups, ControllerSettings, the QM slot list after drops (f5 22). Settled by the setup-digest check at R. A mismatch aborts the join, and needs a setup snapshot (A3) to fix.
8. **Capture disturbs players** (low): about 23 KB per faceoff on the lowest slot's uplink, and a memcpy on the sim thread. Settled by phase 3's tick-log comparison.
9. **Restores that reuse an old milestone** (low): the 7th and later restore of one milestone swaps to mgr+8, which is the spectator's own stale buffer (f1-f2 8), and desync rewinds do the same. Add mgr+8 to C1 only if a run logs such a restore on a spectator.
10. **Sync-record self-check** (low): the spectator sends no sync records, so the counter matters only for its own check. It is carried anyway (2 bytes).

## Assumptions

- The setting is an online normal game, refereed, with the 2-player rewind off (as in f5). Versus/HUT differ only in the decode details covered by r8.
- Every copy runs a build with capture and `NHL_DET_CAMGATE=1`. Players on an old build send no SNAP, and the spectator then waits.
- The relay endpoint is available to online.cpp for `NHL_C1_SINK` in production.
- The rig's player copies have distinct addresses for the relay's address check.
- A 20 s "latest SNAP" limit and x8 catch-up at about 1.75x real speed (STATUS E1: 9.5 ms ticks).
- PlayerAI +0x34..+0x4B, the LineChangeHUD and holder bases and pointer-freedom are not traced.
- Merged byte 2 of record X is the same on the spectator's feeder as on players: same base slot, same decode (r8 6, 7; decode copy verified here).
