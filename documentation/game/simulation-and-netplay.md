# Match simulation, determinism and lockstep netplay

What this is: the host-side C++ in `offline/`, `online/client/` and `shared/` that wraps the recompiled game's match simulation. It (1) makes every copy of an online match compute the same state (determinism hooks), (2) fixes crashes and races in the engine's allocator, camera and script stack (guards), (3) changes rules (overtime, EASHL 3 on 3, pro unlocks), (4) paces frames and CPU threads, and (5) holds the original direct-UDP two-peer lockstep transport (`online/client/netplay/netplay.cpp`). Everything here is a hook on a guest function `sub_XXXXXXXX` (a recompiled Xbox 360 PowerPC function) or a host helper called from one. The online relay/Blaze/spectator code is in `online/client/` and is documented in `documentation/online/client-online.md`, `documentation/online/spectating.md` and `documentation/servers/zamboni.md`; this file explains the simulation they sit on and links to them.

Related docs: `documentation/re/hooking-guide.md` (how `REX_FUNC` / `REX_HOOK_RAW` hooks work, "one hook per guest function"), `documentation/re/function-index.md` (all `sub_` names), `documentation/game/probes-and-diagnostics.md` (probes), `documentation/online/spectating.md`, `documentation/architecture.md`.
Source docs this summarizes: `documentation/archive/netcode-plan.md`, `documentation/archive/netcode-plan-detail.md`, `documentation/archive/netcode-research/` (especially `facts.md`, `a5-wallclock-readers.md`, `a8-camera-gating.md`, `d11-job-census.md`, `r9-alloc-census.md`, `sync-check-silence.md`, `digest-3.txt`).

Conventions: "guest address" = Xbox 360 virtual address (0x82xxxxxx code and data, 0x83xxxxxx globals). Guest memory is big-endian; `REX_LOAD_U32`/`REX_STORE_U32` byteswap. "Sim thread" = the guest thread "NHL Sim Thread". "(inferred)" / "(unknown)" mark what the code does not establish.

---

## 1. The simulation model (as established by the code and research docs)

- One pass of the sim thread is `sub_828ADFD8` (hooked in `online/client/netplay/sim_sync_jobs.cpp`): pre-pass work, then N back-to-back 60 Hz ticks, then post-pass work. Each tick starts with the skip check `sub_828A0360` (hooked in `online/client/netplay/det_clock.cpp`; its only caller is `sub_828ADFD8`).
- The six sim modules each run on every second tick, in two alternating phases. **A tick**: Audio, AI0 (`Module::Update` of AiModule0; rules, whistles, clock, SITCOM, line changes, milestones; update `sub_8340A670`), AI1 (locomotion/animation, human input "UIN" `sub_8351C178`), Physics. **B tick**: Presentation (ScriptsManager), Replay (`sub_83371880`, records the render frame). So gameplay is effectively 30 Hz with a constant physics dt of 1/30 s. (`digest-3.txt` T1-T8.)
- `Module::Update(module)` is `sub_83438728`; the module is identified by vtable (`kAiModule0` etc. in `online/client/diagnostics/probe.cpp`). The hook there calls `nhl::det::SimRngBeforeATick()` and `nhl::dev::BenchSeedBeforeATick()` at the start of every AI0 update.
- Online, the game runs lockstep over DirtySDK NetGameDist: each merged network record covers 2 sim frames, a record is built only when every present slot has an input queued (merge `sub_8313EA38`), and a pass can run up to 10 sim frames back to back (fast-forward). There is no wall-clock gate. Each copy builds one 0xFC-byte PlayerInput about every 32 ms. (`documentation/archive/netcode-research/facts.md` section "How online play works today".)
- Live play vs stoppage: `PlayState` / `ReadPlayState` in `online/client/netplay/sim_pass.h`. SITCOM state is the u32 at `SitcomData` 0x83C1D220 (index into the table at 0x83AA5B20, 4 = GAME_ON, entered at the puck drop by `sub_83323B10`, left at a whistle by `sub_83326280`); sub-state is the u32 at `*(0x83BFE998) + 0x2C` (current game; 1 = play, physics only steps in 1). `PlayState::live()` = sitcom 4 and substate 1.
- Key guest globals used by this area: `AD` (gameplay state block) 0x83C87508; current game pointer 0x83BFE998; current game data 0x83BFE99C (roster at +0x68); main RNG state 0x83B3A88C; ns stopwatch 0x83BF9248; job manager `*0x83BF91A0`; camera director `*0x83B6DD00`; camera state `*0x83C9152C`; tPuck `*0x83C1D274`; player objects `0x83C1D318` (u32[40]); `NhlInputManager` update `sub_828972A8`.

### 1.1 Lockstep, milestones, sync checks and digests (what the code implements)

There are three separate things called "lockstep" in this repo. Do not mix them.

1. **The game's own lockstep** (always the case online): every copy simulates the whole match from the shared input stream. Inputs travel through the game's DirtySDK NetGameDist, through the Blaze/ZamboniDedicated relay (team modes, 30 Hz tick, never waits) or peer to peer through the match server's UDP tunnel (Versus, HUT; symmetric, merge waits). RinkSide's hooks for this are in `online/client/` (see `documentation/online/client-online.md`).
2. **The game's own desync check and milestones** (engine feature, RinkSide hooks only adjust it):
   - A *sync record* is made every ~10 A ticks (12 bytes: tag byte u8 counter, 3 more bytes, then two big-endian u32: game state and game time). The state is the puck's x+y+z float bits plus floor(x)+floor(z) of the 40 objects at 0x83C1D318 plus the short at 0x83C876B4 (`sub_83210970` -> `sub_83557E38` -> `sub_835443F8`; see `online/client/diagnostics/desync_trace.cpp`). The checker copy (lowest present slot; slot byte in the QueueManager) compares every player's record with its own (`sub_83141D38` -> `sub_831417E0(manager)` -> `sub_83210890` -> `sub_8320E8C0(ring, count, list)`; ring = 1280 records per player).
   - A mismatch counts a desync (`sub_8313AFA8`); with 2 players every copy restores its own last *milestone* at a forced faceoff and the 5th desync (`gNumDesyncsBeforeDisconnect`) disconnects everyone. RinkSide changes this with 3+ players: `online/client/netplay/sync_vote.cpp` makes the checker log and play on, and the relay's SyncVote drops the player whose records disagree with everyone else's.
   - A *milestone* is the game's own checkpoint: MilestoneManager at `*(0x83C1E89C)+0x174`, an untagged field-serialized blob of about 20 KB in a 22,000-byte buffer (tick, gameplay RNG seed, game clock, period, stats, SITCOM flow state, team AI, per-player AI scalars). It does not hold positions, velocities or animation. It is taken once per stoppage, patched in place during the stoppage and restored on every faceoff enter (via the SYNCHING barrier, same tick on all copies). RinkSide captures and exchanges these at faceoffs: `online/client/spectating/c1.h`, `online/client/spectating/c1_capture.cpp` ("faceoff agreement", `NHL_C1_AGREE`). The restore draws the gameplay seed (AD+0xAC) from the main RNG, which is why RNG determinism (section 3.3) matters.
   - The faceoff's SYNCHING barrier is the game's only one; STORYTELLER and PRE_FACEOFF before it waited on each copy's own presentation (`sub_834D52F8`), so copies ran different states for up to 40 records around every stoppage. `online/client/netplay/story_barrier.cpp` gives both states a barrier of their own in the flag word (`documentation/online/client-online.md` section 8.1).
3. **`online/client/netplay/netplay.cpp`: the original two-peer UDP lockstep** (dev/test transport, section 2). It is unrelated to Blaze and the relay. It is on only when `NHL_NETPLAY` is set.

Digests for debugging (NHL_PROBE builds): `online/client/diagnostics/probe_digest.cpp` hashes pointer-free sim state (puck, home/away skaters, goalies, AD fields, GameStats) after every A tick, keyed by the online stream index, and writes `probe_digest_<pid>.csv` (compare with `tools/analysis/bench_pair.py`, `tools/analysis/digest_compare.py`). `online/client/diagnostics/desync_trace.cpp` keeps the bytes behind every sync record and uploads them (`POST /api/desync`, compare with `tools/analysis/desync_compare.py`). Details: `documentation/game/probes-and-diagnostics.md`.

---

## 2. Where is ...

| Concept / task | File and symbol |
|---|---|
| Direct-UDP two-peer lockstep (host/join, input delay, hash check) | `online/client/netplay/netplay.cpp`, `online/client/netplay/netplay.h` (`nhl::netplay::Init`, `OnFrame`, `GetState`) |
| Frame boundary hook for netplay (guest `VdSwap`) | `online/client/netplay/netplay_hooks.cpp` `REX_HOOK_RAW(__imp__VdSwap)` |
| Pad polling override used by netplay / dev pad / overlay block | `shared/input/input_block.cpp` `NhlXamInputGetState` (`__imp__XamInputGetState`) |
| Report pads 0,1 connected under netplay | `online/client/netplay/netplay_hooks.cpp` `NhlXamInputGetCapabilities` |
| Guest RNG seeds / draws | `online/client/netplay/netplay_hooks.cpp` `sub_82775F68` (seed), `sub_82775E30` (draw); `online/client/netplay/netplay.cpp` `kGuestRngs`, `ReseedGuestRngs` |
| RNG re-seed at every A tick online | `online/client/netplay/sim_rng.cpp` `SimRngStartMatch`, `SimRngBeforeATick` |
| RNG re-seed at every A tick for benchmarks | `shared/diagnostics/dev_bench_seed.cpp` `BenchSeedBeforeATick`, `BenchATicks` |
| Guest ns stopwatch driven by sim tick | `online/client/netplay/det_clock.cpp` (`NHL_DET_TICKCLOCK`) |
| Deterministic `log2f` for `vlogefp` | `online/client/netplay/det_log2.cpp`, `online/client/netplay/det_log2.h` |
| "Is this thread inside a sim pass" | `online/client/netplay/sim_sync_jobs.cpp` `InSimPass()`; declared in `online/client/netplay/sim_pass.h` |
| Run EA::Jobs jobs on the sim thread during live play | `online/client/netplay/sim_sync_jobs.cpp` `sub_826FFA00`, `sub_82E54AC0` (`NHL_DET_SYNCJOBS`) |
| Cut-in camera gating of human input | `online/client/netplay/sim_camera_gate.cpp` (`NHL_DET_CAMGATE`) |
| Camera director lock (render vs sim thread) | `shared/gameplay/camera_director_lock.cpp` (`NHL_CAM_LOCK`) |
| Shootout / penalty-shot camera mirroring fix | `shared/gameplay/shootout_camera.cpp` (`NHL_SO_CAM_ORIG`, presence) |
| Overtime 3 on 3 rule, EASHL 3 on 3 penalty/lines logic | `shared/gameplay/overtime.cpp` |
| Goalie interference called only if a goal follows | `shared/gameplay/goalie_interference.cpp`, `shared/gameplay/goalie_interference.gen.cpp` |
| Lock-free atomics in the game allocator | `shared/runtime/freelist_lock.cpp` (`NHL_FREELIST_LOCK`) |
| Crash guard for free() through a corrupt allocator | `shared/runtime/heap_guard.cpp` `sub_82714390` |
| Crash guard for a damaged AI object at the match load | `shared/runtime/ai_tuning_guard.cpp` `sub_8332AF40` |
| Closing a movie never waits for ever | `shared/media/movie_shutdown.cpp` `sub_8278AFD8`, `sub_827BEC68` |
| Crash guard for the FE script value stack | `shared/runtime/script_stack_guard.cpp` `sub_8249F0C0`, `sub_8249F160` |
| FPS cap / present interval / GPU wait poll | `shared/performance/frame_pacing.cpp`, `shared/performance/frame_pacing.h` |
| Intel P-core pinning, 1 ms timer | `shared/performance/cpu_affinity.cpp` |
| Faster boot screens | `shared/app/fast_boot.cpp` (`NHL_FAST_BOOT`) |
| Scripted controller for unattended tests | `shared/diagnostics/dev_pad.cpp`, `shared/diagnostics/dev_pad.h` (`NHL_DEV_PAD`) |
| All Hockey Shop / Be A Pro unlocks | `shared/gameplay/pro_unlocks.cpp` |
| Engine tweak ("gXxx tunable") scan, store, overlay editor backend | `shared/gameplay/tunable_registry_dump.h`, `shared/gameplay/tunable_runtime.h` |
| Skater overalls, skating and hands | [Calculation and Play Now check](skater-overalls.md), `shared/gameplay/skater_overall.cpp` |
| Card-overall weight arrays scan | `shared/diagnostics/overall_weights_dump.h` |
| Create-player stick picker research tools | `shared/diagnostics/stick_list_scan.h`, `shared/diagnostics/stick_caller_trace.h` |
| Animation decode harness | `shared/media/anim_decode.cpp`, `shared/media/anim_decode.h` |
| Xbox Live Vision camera stubs | `shared/runtime/kernel_stubs.cpp` |
| Sim pass timing | `online/client/netplay/sim_sync_jobs.cpp` (`NHL_DET_PASS_TIMER`) and `online/client/diagnostics/probe.cpp` (`NHL_PROBE`) |

### Guest functions hooked in this area (one hook per guest function)

A guest function can have only one `REX_FUNC` / `REX_HOOK_RAW` definition, so several features share functions by calling each other. Sim = runs on the sim thread inside the simulation (lockstep-sensitive). UI = not simulation.

| Guest function | What it is | Hooked in | Runs in |
|---|---|---|---|
| `sub_828ADFD8` | sim pass (pre, N ticks, post) | `online/client/netplay/sim_sync_jobs.cpp` (calls `nhl::probe::SimPass`, which calls the original) | Sim |
| `sub_828A0360` | per-tick skip check at top of each tick | `online/client/netplay/det_clock.cpp` (also calls `probe::OnSimFrame`, `menu_probe::Log`, `c1::OnSkipCheck`) | Sim |
| `sub_8340A670` | AI0 update (A ticks only) | `online/client/netplay/sim_sync_jobs.cpp` (`OnATick`, `observer::SpectatorATick`) | Sim |
| `sub_83438728` | `Module::Update(module)` | `online/client/diagnostics/probe.cpp` (calls `det::SimRngBeforeATick`, `dev::BenchSeedBeforeATick`) | Sim |
| `sub_8313E798` | netcode StartMatch prep | `online/client/spectating/observer.cpp` (calls `det::SimRngStartMatch`) | Sim |
| `sub_8265CAD8` | EA stopwatch elapsed time | `online/client/netplay/det_clock.cpp` | Sim and others |
| `sub_834D1F98` | ScriptsManager constructor (match load) | `online/client/netplay/det_clock.cpp` | Load |
| `sub_82775F68` | guest RNG seed (r3 = seed) | `online/client/netplay/netplay_hooks.cpp` | Boot |
| `sub_82775E30` | guest RNG draw (r3 = state) | `online/client/netplay/netplay_hooks.cpp` | Sim and render (diagnostic count only) |
| `sub_828972A8` | input manager update (reads 4 pads) | `online/client/netplay/netplay_hooks.cpp` | Input thread / frame thread |
| `__imp__VdSwap` | guest present (import) | `online/client/netplay/netplay_hooks.cpp` | Render/present thread |
| `__imp__XamInputGetState` | guest pad poll (import) | `shared/input/input_block.cpp` | Any |
| `__imp__XamInputGetCapabilities`, `__imp__XamInputGetKeystrokeEx` | pad capabilities / keystrokes (imports) | `online/client/netplay/netplay_hooks.cpp` | Any |
| `sub_826FFA00` | EA::Jobs kick (start a job) | `online/client/netplay/sim_sync_jobs.cpp` | Sim |
| `sub_82E54AC0` | job manager vfn 0x2C(on): FE-update job flag | `online/client/netplay/sim_sync_jobs.cpp` | Sim |
| `sub_83462E58` | NHLCameras vfn 0x280: "cut-in camera live" | `online/client/netplay/sim_camera_gate.cpp` | Sim |
| `sub_834C6C90` | pre-faceoff cut-in creation | `online/client/netplay/sim_camera_gate.cpp` | Sim |
| `sub_83462FE0` | NHLCameras vfn 0x1E8: requested (profile) camera id | `online/client/netplay/sim_camera_gate.cpp` | Sim |
| `sub_83487298` | hybrid icing race after the goal-line crossing | `shared/gameplay/hybrid_icing.cpp` | Sim |
| `sub_834665C0`, `sub_83468230`, `sub_83468D50`, `sub_834677A0`, `sub_83467988`, `sub_83454C70`, `sub_83454748` | camera director functions | `shared/gameplay/camera_director_lock.cpp` | Sim and render |
| `sub_834469B0`, `sub_83447300`, `sub_83447C50` | shootout camera updates 1/2/3 | `shared/gameplay/shootout_camera.cpp` | Camera update, not sim state (thread inferred: render) |
| `sub_8331B508`, `sub_83311140`, `sub_8330BEA0`, `sub_83384D08`, `sub_83322870`, `sub_833CCE18`, `sub_833CC3E0`, `sub_833FAE30`, `sub_829B3BB8`, `sub_83311BA8`, `sub_8331E470`, `sub_833C25B8`, `sub_8331A180`, `sub_83324440` | overtime, penalty box, lines | `shared/gameplay/overtime.cpp` | Sim (except `sub_829B3BB8`: HUD text, UI) |
| `sub_8331B1B0` | goalie interference: hold as a potential penalty or call now | `shared/gameplay/goalie_interference.gen.cpp` (generated copy, one change) | Sim |
| `sub_827009C8`, `sub_82700A10` | Mac free-list pop and detach | `shared/runtime/freelist_lock.cpp` | Sim and all threads |
| `sub_827009A8`, `sub_82700908`, `sub_82700C20`, `sub_826FDB20`, `sub_826FE700` | allocator atomics | `shared/runtime/freelist_lock.cpp` | Sim and all threads |
| `sub_82714390` | engine `free` | `shared/runtime/heap_guard.cpp` | All |
| `sub_8249F0C0`, `sub_8249F160` | FE script value stack push/pop | `shared/runtime/script_stack_guard.cpp` | UI (frontend) |
| `sub_827F0D88`, `sub_827E2BC8` | D3D swap queue, GPU wait poll | `shared/performance/frame_pacing.cpp` | Render |
| `sub_82966270`, `sub_82A392B0`, `sub_82ABC138`, `sub_82BC2B48`, `sub_82BC2B98`, `sub_82BC2238` | pro XP / Hockey Shop | `shared/gameplay/pro_unlocks.cpp` | UI |

---

## 3. Determinism hooks

### 3.1 `online/client/netplay/det_log2.h`, `online/client/netplay/det_log2.cpp` (deterministic log2f)

Both online clients compile the same scalar implementation for every lane of `vlogefp` and `vlogefp128`.
The Windows SDK emits scalar `log2f` calls, which can round differently under Wine and the Windows CRT.
The Metal SDK emits `rex::ppc::simd::Log2Estimate`, which rounds to a much coarser grid.
`rinkside_guest_math()` in `tools/build/engine.cmake` force-includes `det_log2.h` in generated sources
after SDK setup. This covers offline play in those binaries too. Renderer and UI math stay unchanged.

- `extern "C" float nhl_det_log2f(float)` (in `det_log2.cpp`) implements PowerPC `vlogefp` semantics: NaN input is quieted (`bits | 0x400000`), denormals/zero return `-inf` (flush-to-zero), negatives return default NaN `0x7FC00000`, `+inf` returns `x`; otherwise `float(nhl::det::Log2Double(x))`.
- `nhl::det::Log2Double`: a correctly rounded log2 built from IEEE double `+ - * /` only (atanh series, `#pragma clang fp contract(off)` so `a*b+c` is two roundings).
- Test: `tools/tests/test_det_log2.ps1` (with `test_det_log2.cpp`, `test_det_log2.py`) checks every positive float against a high-precision reference (named in the file header).
- Look for `[det] vlogefp uses the deterministic log2f` on both players. Older clients can still diverge.
- The other vector and estimate instructions: `[entrypoint.vector_math]` in `nhllegacy_manifest.toml` and
  `nhllegacy_macos_manifest.toml` picks `fast` or `exact` for each one. Both files must hold the same table, or a
  match between a Mac and a PC computes different positions. Compare with `NHL_PROBE=1` digests of one seeded match.
- A Versus rewind alone cannot identify which calculation diverged. Compare both players' traces by game ID and input index. Keep the two-player sync check and checkpoint recovery enabled.

### 3.2 `online/client/netplay/det_clock.cpp` (ns stopwatch follows the sim tick)

- `NHL_DET_SCRIPTCLOCK` enables the narrow ScriptsManager stream clock by default when `NHL_ONLINE` is set and not `0`. Automatic mode uses it during the online loading hold and, after StartMatch, **only while the active input queue** (`*0x83D18BE8 +0x10`) **is the online controller update queue** (`*0x83C17054`). `NHL_ONLINE` enables services in offline modes too; it does not establish an advancing online input stream. Offline, replay and post-game queues use the original wall clock so presentations can finish without consuming online records. The former unconditional stream clock could freeze them; its offline fallback released the hold but still read a stationary stream index.
- Clock-domain changes rebase ScriptsManager's previous timestamp (`+0x580`) before the next delta read, avoiding wall-minus-stream underflow and the guest's five-frame clamp. Logs: `[det] script clock domain: wall|stream at stream index N`. During an online load, the reset clock stays held before queue installation until StartMatch. Offline loads clear a previous hold and use wall time immediately, even when online services are enabled. This ports the upstream `9225e28` loading correction into this checkout. Shared story barriers and the sub-state hold remain active online.
- `NHL_DET_SCRIPTCLOCK=0` disables the stream clock; `=1` explicitly forces the former unconditional clock for diagnostic comparisons (can freeze offline presentations). `sub_834C6388` scopes `sub_8265CAD8` virtualization to its delta read. Stream time is index times 33,333,333 ns; an epoch handles backwards indices. The constructor holds time at zero and seeds `+0x580`; `ScriptClockMatchStart` releases it at queue installation. The old 300-A-tick hold fallback and comparison switches remain (`NHL_SCRIPT_CLOCK_MATCH_RESET=0`, `NHL_TEST_SCRIPT_HISTORY=<index>`). Other stopwatch callers retain their original behavior.
- `NHL_DET_TICKCLOCK=1` (any non-empty value other than `0`) remains off by default. The global ns stopwatch affects the offline tick generator and unrelated readers; a three-copy rig also froze FE loading presentation while it was held from the ScriptsManager constructor until the first A tick. The ms stopwatch remains real for receive pumping and FE pause/quit timeouts.
- Validation (2026-11-24): `tools/e2e/presentation_clock_e2e.ps1` reproduced the old offline stall (2,700 A ticks, zero live ticks, stream index zero); automatic queue selection reached live play without skipping (209 live ticks, index still zero). Multiplayer validation is **not clean**: an automatic-mode run diverged on Player3 after kickoff and a repeat did not reach kickoff; the forced-original-clock control passed 60 s. Neither automatic run logged a clock-domain change during the online match. The specific referee review and Stanley Cup ceremony have not been exercised. Keep this as a candidate fix pending a reproducing save/log and further online validation; artifacts are under `out/e2e/presentation-clock-verified`, `replay-clock-online-queue-verified`, `replay-clock-online-control` and `replay-clock-online-final`.

- Problem (plan A5, `documentation/archive/netcode-research/a5-wallclock-readers.md`): gameplay and presentation read wall time through the guest timer 0x83BF9220, whose ns stopwatch is at 0x83BF9248. It feeds the ScriptsManager timeline, the FE watchdog, two camera hold timers and `srand(-1)`.
- Hooks:
  - `sub_834D1F98` (ScriptsManager constructor, at match load): after the original, re-bases the virtual clock to the next multiple of 2^40 ns above the current reading (`kBaseAlign`) and holds it (`g_held`) until the first A tick.
  - `OnATick()` (called from the `sub_8340A670` hook in `online/client/netplay/sim_sync_jobs.cpp`): releases the hold; from then on the stopwatch reads `base + ticks since that tick * 16,666,667 ns` (`kNsPerTick`).
  - `sub_8265CAD8(stopwatch)`: after the original, replaces `r3` with `VirtualNs()` when the stopwatch is 0x83BF9248, the clock is active, and the caller is not the offline tick generator (`kTickGeneratorReturn` = 0x8360C2C4, `sub_8360C2A0`, which counts due ticks from the same stopwatch).
  - `sub_828A0360` (per-tick skip check): `g_ticks++` when the switch is on; then calls `probe::OnSimFrame()`, `menu_probe::Log("tick")`, `c1::OnSkipCheck(ctx, base)`, then the original.
- The ms stopwatch 0x83BF9230 stays on real time (frozen between ticks it would stall the 16 ms receive pump and FE pause/quit timeouts).
- Still on wall time (A5 open items 3 and 11): FE stopwatches 0x83BCE5B0 and 0x83BCE740, and the render thread's `Sleep(1)` handshake wait.
- Sim-sensitive.

### 3.3 Main RNG: `online/client/netplay/netplay_hooks.cpp`, `online/client/netplay/netplay.cpp`, `online/client/netplay/sim_rng.cpp`, `shared/diagnostics/dev_bench_seed.cpp`

The main guest RNG state lives at 0x83B3A88C (6 big-endian words). It is seeded by `sub_82775F68(seed)` (called from `sub_828B0720` at boot with a system-time word) and drawn by `sub_82775F58` -> `sub_82775E30` (36 call sites; about 250 draw sites in presentation code, 43 in the camera band 0x8343-0x8346 and 20 in 0x834C-0x834D).

- `online/client/netplay/netplay.cpp` `kGuestRngs[]`: one entry `{"main", 0x83B3A88C, seed_offsets[6]}`; `ReseedGuestRngs(seed, log)` writes `byteswap(seed + seed_offsets[i])` into the six state words. Public as `nhl::netplay::ReseedRngs(seed, log)`.
- `online/client/netplay/netplay_hooks.cpp`:
  - `sub_82775F68` (seed): if `NHL_DET_RNGSEED=<u32>` is set, replaces `r3` with it (a referee rebuilding a match from a tick log; the only call is `sub_828B0720`'s at boot). Then, if netplay is active and synced (`SharedRngSeed`), replaces the seed with `shared ^ (n * 0x9E3779B9)` where n counts calls.
  - `sub_82775E30` (draw): only counts calls per (state pointer, return address) when netplay is active; dumped by `DumpRngCallers` into `netplay_rng_<frame>_<side>.txt` when `NHL_NETPLAY_DUMP` is set.
- `online/client/netplay/sim_rng.cpp` (**online matches**): on by default when `NHL_ONLINE` is set and not `0`; `NHL_DET_SIMRNG=0` forces it off, any other non-empty value forces it on. `nhl::det::SimRngStartMatch()` (from the `sub_8313E798` hook in `online/client/spectating/observer.cpp`, every copy) sets seed `Mix(0x52534E47 ^ relay_port)` (`observer::RelayPort()`), arms and flags a restart. `nhl::det::SimRngBeforeATick()` (from the `sub_83438728` hook in `online/client/diagnostics/probe.cpp`, only when the module is AI0) calls `netplay::ReseedRngs(Mix(seed + ticks * 0x9E3779B9), false)`. Result: the sim's draws do not depend on how many times render-thread code or B ticks drew from the same generator. Motivation recorded in the file header: prod 2026-11-09 games 2680, 2681, 2682, 2709 (copies out of step after a faceoff, "blue helmets"). Every copy of a match must run it (a game release; mixed versions part). Sim-sensitive.
- `shared/diagnostics/dev_bench_seed.cpp` (**offline benchmarks**): `NHL_DEV_BENCHSEED=<u32>` (invalid value logs a warning and stays off). `nhl::dev::BenchSeedBeforeATick(base)` (called from `online/client/diagnostics/probe.cpp`'s `sub_83438728` hook only when the probe is on, i.e. `NHL_PROBE`) re-seeds the main RNG from `seed + n * 0x9E3779B9` at every A tick, and at the first A tick also writes the gameplay seed at AD+0xAC (0x83C87508 + 0xAC) to the seed. `nhl::dev::BenchATicks()` returns A ticks since the first; `dev_pad.cpp`'s `tick <n>` command uses it. Declared in `online/client/diagnostics/probe.h`. Used by `tools/e2e/bench_playnow.ps1` (see `documentation/workflows/testing-and-rigs.md`).

### 3.4 `online/client/netplay/sim_sync_jobs.cpp` (`InSimPass`, sync jobs, pass timer)

- Defines `bool InSimPass()` (thread-local `t_in_pass`, declared in `online/client/netplay/sim_pass.h`). Used by `sim_camera_gate.cpp`.
- `extern "C" REX_FUNC(sub_828ADFD8)`: sets `t_in_pass`, remembers the entry `r1` (`g_pass_sp`), calls `nhl::probe::SimPass(ctx, base)` (the probe's timing around `__imp__sub_828ADFD8`), clears the flag, logs every 600 passes when the switches are on.
- `NHL_DET_SYNCJOBS=1` (D11, `documentation/archive/netcode-research/d11-job-census.md`): every EA::Jobs job kicked inside a sim pass during live play (sub-state 1, `SyncHere`) runs at once on the sim thread, so sim-state writes land on that thread in submission order. Load, intro, pause and other sub-states keep the worker threads.
  - `sub_826FFA00(scheduler, job)` (the single kick function): in the synchronous case runs the game's own sync path: `sub_826FFB50` (context), `sub_826FF030` (run), `sub_826FFBA8` (release). Kicks to the audio scheduler (`*(jm+0x50)`'s impl pointer, `kAudioScheduler` = 0x50) still go to workers (`g_audio_kicks`). Tracks nesting depth and peak guest stack.
  - `sub_82E54AC0` (jm vfn 0x2C(on), FE-job flag at 0x83BF91A4): with the switch on and inside a pass in live play, `r4` is forced to 0 so the FE update runs inline in the pre-pass (`sub_82E56D98`) as offline.
- `NHL_DET_PASS_TIMER=1`: logs wall time and thread cycles of sim passes (overall and for passes that ran an A tick) every 600 passes or 120 A ticks.
- `sub_8340A670` (AI0 update): calls `OnATick()` (starts the tick clock), counts A ticks for the timer, `nhl::observer::SpectatorATick(base)`, then the original.
- Constants: job manager `0x83BF91A0`, current game `0x83BFE998` (`+0x2C` sub-state).
- Sim-sensitive.

### 3.5 `online/client/netplay/sim_camera_gate.cpp` (A8: cut-in camera gating of human input)

- On by default in every online game (`NHL_ONLINE` set and not `0`); `NHL_DET_CAMGATE=1` / `=0` forces on/off. Every copy must run it.
- Problem (`documentation/archive/netcode-research/a8-camera-gating.md`): UIN (`sub_8351C178`) skips all human input on A ticks where NHLCameras vfn 0x280 (`sub_83462E58`: cut-in id +0x1A0 != 0 and cut-in camera +0x14 != null) is true. That flag is per copy: the render thread zeroes +0x1A0 and clears the kill flag +0x1C8 at render-timed moments, and a copy whose own camera is Broadcast (5) or TrueBroadcast (0xB) never gets the pre-faceoff cut-in. Seen in prod 2026-11-07 game 2228 (two of seven copies out of step at the first sync record).
- With the switch on, inside a sim pass (`InSimPass()`):
  - `sub_83462E58` (vfn 0x280) returns the shadow flag `g_cut_in` instead (counts `g_gate_reads`, `g_gated`, `g_differs`; logs every 600 reads).
  - `CamGateCutIn` (vfn 0xC4 `sub_834677A0`, id != 0 sets, id 0 clears), `CamGateCutInKill` (vfn 0x34 `sub_83467988`, clears while play runs: byte `0x83C87508 + 0xC9` == 0) and `CamGateReset` (`sub_83454748`) maintain it. These three are NOT hooked here: `shared/gameplay/camera_director_lock.cpp` hooks the guest functions and calls these helpers inside its lock; each calls the original itself.
  - `CamGateReset` clears the flag only inside a sim pass. The reset also runs on the render thread at render-timed moments that differ per copy; clearing the shared flag there let one copy apply human input on ticks the others still gated. Off the sim pass it logs `[det] camgate: camera reset off the sim pass left the shared flag alone (cut-in on|off, N times)` (first 8, then every 100) and leaves the flag. `CamGateMatchStart()` clears the flag at the match load (`sub_834D1F98` hook in `online/client/netplay/det_clock.cpp`) and at netcode StartMatch (`sub_8313E798` hook in `online/client/spectating/observer.cpp`), the same point on every copy.
  - Shared release (online team games; `NHL_CAMGATE_RELEASE=0` turns it off). During a stoppage (AD+0xC9 set) nothing above clears the flag before GAME_ON, so a cut-in started then (a penalty call, prod 2026-11-18, `nhllegacy_065.log`) kept every human's input ignored until the next faceoff while the screen showed play: the skater coasted and his arrow went away. At each sim read each copy writes bit `0x08000000` into its own flag word (`*0x83D18BEC + 0x1C0 + 8 * slot`) while the flag is set, the cut-in started 10 or more stream records ago and its own camera (the original vfn 0x280) says no cut-in. The flag clears on the first read where every valid staged entry (`*0x83D18BE8 + 0x14`) shows the bit, which is the same read on every copy. Logs `[det] camgate: every copy's cut-in ended, input back at index A (set at B, N times)`. The 10-record settle keeps bits still in flight from an earlier cut-in from opening a new one. A copy whose camera never ends the cut-in keeps the old behaviour.
  - `sub_834C6C90` (pre-faceoff cut-in creation): sets thread-local `t_pre_faceoff`.
  - `sub_83462FE0` (vfn 0x1E8, profile camera id): calls `nhl::observer::NoteCamera`; while `t_pre_faceoff`, ids 5 and 0xB read as 1, so every copy creates and clears the cut-in on the same ticks (a Broadcast player now sees the pre-faceoff camera). When `nhl::observer::On()` (a spectator), ids 5/0xB read as 2 (the observer camera in `online/client/spectating/observer_camera.cpp` keeps +0x1BC out of {5, 0xB}).
- `uint8_t CamGateTakeCounts()` (declared where used, `online/client/diagnostics/desync_trace.cpp`): low nibble = gated reads since the last desync-trace record, high nibble = reads where the copy's own camera disagreed; each saturates at 15.
- Sim-sensitive.

---

## 4. Lockstep netplay: `online/client/netplay/netplay.h`, `online/client/netplay/netplay.cpp`, `online/client/netplay/netplay_hooks.cpp`

Purpose: the original direct two-peer lockstep. Two PCs exchange controller input per frame over UDP and each runs the full simulation, so to the guest it is an ordinary local two-pad game (host pad = user 0, guest pad = user 1). No Blaze/XNet/Xbox Live code path. Off unless `NHL_NETPLAY` is set. Started by `nhl::netplay::Init()` from `NhllegacyApp::OnPreSetup` (`shared/app/nhllegacy_app.h`, Vulkan build only). Driven by `tools/e2e/netplay_local.ps1`; analysis tools `tools/re/netplay_page_diff.py`, `tools/archive/netplay_shot_diff.py`, `tools/re/find_global_refs.py`.

### 4.1 Model

- Frame boundary = guest `VdSwap`. With input delay D, the pad sampled at the end of frame F is applied on frame F+1+D on BOTH machines; the swap blocks until the peer's input for the next frame has arrived. Frames [0, D] start neutral.
- Packets carry a redundant window of recent frames (up to `kMaxWindow` = 32), so loss is covered by the next send; no retransmit protocol. An `ack` field (contiguous remote frames held) trims the window; `OnFrame` resends every 16 ms while waiting.
- Guest time is virtualised (section 4.4) so both peers read identical time.
- Pads reach the guest only through `GetState`, which reads `inputs[user][frame % kRing]`.

### 4.2 Types and protocol (`online/client/netplay/netplay.cpp`)

- Constants: `kMagic` 'NHLN' 0x4E484C4E, `kProtocolVersion` 3, `kDefaultPort` 47700, `kRing` 256 frames of input history per slot, `kMaxWindow` 32, `kHashRing` 64.
- Packet header `Header{magic u32, version u8, type u8}`; `PacketType`:
  - `kHello` (guest to host): `{u64 guest_ticks}`
  - `kHelloAck` (host to guest, 21 bytes): `{u8 delay, u32 hash_every, u64 time_base, u64 clock_base}`
  - `kInput`: `{u32 first_frame, u8 count, u32 ack, Pad[count]}`
  - `kHash`: `{u32 frame, u64 hash}`
  - `kBye`
- `Pad` (12 bytes, host endian): buttons u16, left/right trigger u8, thumbs lx ly rx ry i16.
- `State g`: role (`kOff/kHost/kGuest`), socket, peer address, `delay`, `hash_every`, `clock_mode`, `fps`, `rng_seed`, `synced`, tick constants, `inputs[2][kRing]`, `tag[2][kRing]` (valid when `tag == frame+1`), `local_slot`/`remote_slot` (host 0/1, guest 1/0), `peer_ack`, `frame` (atomic, the frame the guest is simulating), `hashes[kHashRing]`, `desyncs`. A single mutex `g_mu` guards everything except `frame`.
- Handshake (`Handshake()` called from the first `OnFrame`): `ComputeClockConstants` (after the SDK retunes the guest tick frequency; `ticks_per_vblank = freq/60`, `ticks_per_frame = ticks_per_vblank * (60/fps)`), the guest sends `kHello` every 100 ms until acked; the host sets `clock_base = max(host guest clock, guest ticks) + ticks_per_frame`. After connect: virtual clock engages (unless mode off), `rng_seed = low32(clock_base) ^ high32(clock_base)`, `synced = true`, guest RNGs re-seeded (`ReseedGuestRngs`).
- Only the established peer address may send once connected. Protocol version mismatch is logged and ignored.

### 4.3 Public API (`online/client/netplay/netplay.h`)

| Function | Meaning |
|---|---|
| `Init()` | read env, open the socket; idempotent (`std::call_once`) |
| `Active()` | role != off |
| `OnFrameThread()` | calling thread is the one that calls `VdSwap` |
| `SharedRngSeed(&seed)` | false before the handshake completes |
| `ReseedRngs(seed, log)` | re-seed every `kGuestRngs` entry (also used by `sim_rng.cpp`, `dev_bench_seed.cpp` with netplay off) |
| `OnFrame()` | called from the `VdSwap` hook once per presented frame: samples the local pad for frame `next+delay`, sends, blocks until the remote pad for `next` is valid (warns after 3 s), runs hash check every `hash_every` frames, optional screenshot, then advances `frame` |
| `GetState(user, out, &result)` | replacement for `XamInputGetState`; false when inactive; users above 1 return `0x48F` (not connected); `packet_number = frame + 1` |
| `IsUserConnected(user, &c)` | users 0 and 1 connected when active |
| `DumpRngCallers(FILE*)` | defined in `netplay_hooks.cpp` |

If the peer leaves (`kBye`), `OnFrame` stops waiting for it and keeps advancing `frame` (so the virtual guest clock keeps running), with the peer's pad neutral. The host takes the first `kHello` sender as its peer and later packets are filtered by source address only: there is no shared secret, so run dev netplay only on a trusted network.

### 4.4 Virtual guest clock

`NHL_NETPLAY_CLOCK`: `quantized` (default), `strict`, `loose`, `off`. `NetplayGuestTicks()` is installed with `rex::chrono::Clock::set_guest_tick_source`. Time is `clock_base + frame * (ticks_per_frame + 1)`.

- `strict`: advances only at frame boundaries.
- `quantized`: on the VdSwap thread, time inside a frame advances in whole vblanks of real time capped at one frame (so the guest's limiter still presents at 30 fps); other threads read the frame start.
- `loose`: also advances with host time inside the frame, capped one tick short of the next boundary (for busy-waiting code).
- `off`: SDK clock (host time).
`NHL_NETPLAY_FPS` (1-60, default 30) is guest frames per second of virtual time. Frame pacing caps are ignored under netplay (`shared/performance/frame_pacing.cpp`).

### 4.5 Desync detection and debugging output

- Every `NHL_NETPLAY_HASH_EVERY` frames (default 60, 0 = off) `DoHashCheck(frame)` hashes committed guest memory with XXH3-64 (`HashGuestMemory`) over `HashRanges()` (default `"00010000-70000000,80000000-C0000000"`: everything except 0x7xxxxxxx thread stacks; 0xC0000000+ re-views physical memory already covered) and exchanges it (`kHash`). A mismatch logs `DESYNC at frame ...`; matches log every tenth check.
- Files (current directory): `netplay_pages_<frame>_<host|guest>.txt` (per-64 KiB-page hash, `NHL_NETPLAY_DUMP=1`), `netplay_rng_<frame>_<side>.txt` (RNG callers, with DUMP), `netplay_raw_<frame>_<side>.bin` (raw bytes of `NHL_NETPLAY_RAW` ranges), `netplay_shot_<frame>_<side>.png` (`NHL_NETPLAY_SHOT_EVERY=<n>`, presented image via `Presenter::CaptureGuestOutput`), `netplay_polls_<side>.txt` (`NHL_NETPLAY_POLL_LOG=1`, run-length "thread frame user count" of pad polls; thread tagged `F` frame thread or `T`).
- `NHL_NETPLAY_HASH_FROM` / `NHL_NETPLAY_HASH_TO` limit checks to a frame window.

### 4.6 Input sources

- Default: `SampleController` reads local controller 0 through `InputSystem::GetState(0)`. On Windows and Proton it merges [keyboard input](frontend-and-assets.md#keyboard-input-during-play) into that same local sample before recording and sending it. Playback and the guest's reads of the synchronized pads skip the merge.
- `NHL_NETPLAY_PAD=none`: idle pad (two copies on one PC, one controller).
- `NHL_NETPLAY_PAD=replay:<file>`: lines `frame buttons(hex) lt rt lx ly rx ry`.
- `NHL_NETPLAY_RECORD=<file>`: appends the same format for every sampled frame (flushed every 300 frames).

### 4.7 Environment variables (netplay)

| Variable | Meaning | Default |
|---|---|---|
| `NHL_NETPLAY` | `host` or `join:<ip>`; unset = off | off |
| `NHL_NETPLAY_PORT` | UDP port | 47700 |
| `NHL_NETPLAY_DELAY` | input delay in frames (clamped below `kRing/4`) | 3 |
| `NHL_NETPLAY_HASH_EVERY`, `_HASH_FROM`, `_HASH_TO`, `_HASH_RANGES` | hash check period / window / ranges | 60 / 0 / max / see above |
| `NHL_NETPLAY_DUMP`, `_RAW`, `_SHOT_EVERY`, `_POLL_LOG` | diagnostics (4.5) | off |
| `NHL_NETPLAY_CLOCK`, `_FPS` | virtual clock (4.4) | quantized, 30 |
| `NHL_NETPLAY_PAD`, `_RECORD` | input sources (4.6) | controller |

### 4.8 Hooks in `online/client/netplay/netplay_hooks.cpp`

Vulkan build only (alongside `shared/input/input_block.cpp`). Every override passes straight through to the SDK when netplay is off.

- `__imp__VdSwap` (`REX_HOOK_RAW`): in order: `ThreadProbeMark`, `ThreadProbeOnFrame()` (`shared/diagnostics/thread_probe.cpp`), `netplay::OnFrame()`, `ScoreProbeOnFrame()` (`online/client/diagnostics/score_probe.cpp`), `probe::OnPresent()`; then, if netplay is active and an input manager was captured, runs one `sub_828972A8` input update for the frame (on a copy of the call frame, `rex::CallFrame`); then calls the SDK `VdSwap_entry` (declared locally; exported from `rexruntime.dll`). Note: this hook runs for all games, not only netplay (the probe calls matter online).
- `sub_828972A8` (input manager update, reads all four pads and folds them into device-state objects; the game runs it on its own input thread at ~120 Hz): under netplay, calls off the frame thread are dropped (the manager pointer `r3` is captured in `g_input_manager`), and the VdSwap hook runs exactly one update per frame. Otherwise the original.
- `NhlXamInputGetCapabilities`: under netplay reports exactly pads 0 and 1 connected (a standard gamepad, all controls present), independent of local hardware; otherwise `SystemGetCapabilities`, which caches the SDK answer per thread and pad for `nhl::input_poll::ReuseTicks()` (see 5.1).
- `NhlXamInputGetKeystrokeEx`: returns `X_ERROR_EMPTY` under netplay (keystrokes come from local hardware outside the stream).
- `sub_82775F68`, `sub_82775E30`: RNG, see 3.3.

---

## 5. Input path: `shared/input/input_block.cpp`, `shared/diagnostics/dev_pad.cpp`

### 5.1 `shared/input/input_block.cpp`

- Overrides the guest import `__imp__XamInputGetState` (`NhlXamInputGetState`; the dispatch table maps 0x8398CD6C to it). Same flag/user handling as the SDK (`kXInputFlagGamepad`, `kXInputFlagAnyUser`; user 0xFF or any-user maps to user 0).
- Order of checks: (1) `nhl::netplay::GetState` (checked before the overlay block so a local overlay cannot change what the guest sees); (2) `nhl::dev_pad::GetState` (scripted pad, zeroed if the overlay or chat is capturing input); (3) the SDK path through `SystemGetState`, which reuses an answer per thread and pad for a few ms; the result is zeroed when `nhl::g_block_guest_input` (overlay open), `nhl::g_chat_typing`, or (with `NHL_INPUT_FOCUS=1`) the window is not in front, but the pad stays "connected".
- Side effects on the dev-pad and SDK paths (the netplay path returns before them): `NoteInviteButton` (right-stick press: `nhl::online::NoteInviteButton`; left-stick press on an online setup screen with `LeftStickInvites()` opens the invite list and is removed from the pad), `TapSpectatorConfirm` (spectator: pad 0 taps A for 150 ms every 1.5 s while `observer::AutoConfirm()`). `menu_probe::PadSampled` is called only on the SDK path, for user 0 with a successful read.
- The override is installed with `REX_HOOK(__imp__XamInputGetState, NhlXamInputGetState)` (an import replacement, not `REX_FUNC`). The file is compiled only in the Vulkan build (`CMakeLists.txt`: the default D3D12 build's input path is unchanged).
- Env: `NHL_INPUT_POLL_MS=<ms>` (default 4; 0 = answer every call). Reason: the SDK's SDL driver posts an event pump to the UI thread per call; the sim thread paid a `PostMessage` per poll. `NHL_INPUT_FOCUS=1`: only the focused copy reads the controller (two test copies on one PC, `tools/e2e/online_local.ps1`).
- Public helpers `nhl::input_poll::ReuseTicks()` / `Now()` (QPC ticks) are also used by `netplay_hooks.cpp`.
- Sim-sensitive: the pad is what the sim consumes; online the answer is what feeds the input record.

### 5.2 `shared/diagnostics/dev_pad.cpp`, `shared/diagnostics/dev_pad.h` (scripted controller)

- `nhl::dev_pad::GetState(user, out, &result)`: replacement for pad 0 when `NHL_DEV_PAD=<command file>` is set (false otherwise; users other than 0 fall through). A detached worker thread polls the file every 50 ms; it takes the file away by renaming it to `<file>.taken` (a leftover `.taken` is finished first), reads that (opened without sharing, so a line still being written is not read half done), deletes it and runs its lines in order, so a driver script's later appends land in a fresh file. Pad 0 reads the scripted state alone (a real controller would reach every test copy). `NHL_DEV_PAD_REAL=1` merges the real controller; with `NHL_INPUT_FOCUS=1` only when the window is in front.
- Commands (one per line): button names `A B X Y START BACK GUIDE UP DOWN LEFT RIGHT LB RB LS RS [ms]` (tap, default 120 ms; GUIDE is 0x0400, the F1 menu); `LT`/`RT [ms]`; `LX LY RX RY <v> [ms]` (hold axis, default 500 ms); `wait <ms>`; `tick <n> [button [ticks]]` (wait until A tick n started, requires `NHL_DEV_BENCHSEED`; with a button holds it from A tick n for `ticks` A ticks, default 4); `shot <name>` (PNG beside the command file); `mark <text>` (logs `[dev-pad] mark`); `say <text>` (`nhl::chat::Post`); `accept` / `decline` (`nhl::online::AnswerInvite`).
- Calls `probe::OnPress`, `probe::OnPadSampled`, `menu_probe::Log/PadSampled` so probes can time scripted presses.

---

## 6. Rules: overtime, EASHL 3 on 3, pro unlocks, hybrid icing

### 6.1 `shared/gameplay/overtime.cpp`

Two features in one file. State: `g_three_on_three` (NHL overtime being played), `WholeGame()` = `nhl::online::ThreeOnThree()` (a lobby session made with Skaters 3: EASHL 3 on 3, `online/client/match/three_on_three.cpp`; `NHL_3V3=1` forces it in any mode, dev only). All Sim.

**NHL overtime (offline and online, regular season):** 5 minutes of 3 on 3 then shootout; a penalty gives the other team a skater (4 on 3, 5 on 3); the game's own rule was 4 on 4 (2014-15). Game state AD 0x83C87508: +444/+448 skaters on ice per team (`sub_83381AE8` get, `sub_83381B00` set), +432 overtime phase.
- `sub_8331B508()`: the overtime strength, called at overtime start and at stoppages in overtime for 4 on 4 tie breaks only; hook sets 3 on 3 plus the edge of any power play (at most 5), sets `g_three_on_three`. Under `WholeGame()` it calls `SetBoxStrength` instead.
- `sub_833849E8(team)`: how many skaters a Team Play lineup line gets (`sub_8314D5B0`: 5, 4 or 3). The game counts the first stored line's players; a lobby roster's power-play units have no RW, so in 5 on 5 the team on the power play had 4 skaters (2026-12-21, joiner or not), and a team whose player was boxed as a period ended kept 5, which left him no place when his penalty ran out. The hook answers the team's strength. `WatchBench` (`team_play_lines.cpp`) logs a team that plays short of it; the rig fails on that line.
- `sub_83311140(team)`: a penalty; in 3 on 3 overtime the team above 3 loses a skater, else the other team gains one (up to 5), else the original runs.
- `sub_83311BA8`, `sub_8331E470`: reset to 5 on 5 / new game; clear `g_three_on_three`.
- Test env: `NHL_OT_TEST_PENALTY=1` (overtime starts as if away took a penalty), `NHL_OT_TEST_START=1` (play with the overtime strength from the first line choice).

**EASHL 3 on 3** (penalised team plays short: 3 on 2, 3 on 1, 3 on 0; no CPU skater joins):
- Penalty box: `kPenaltyBox` = `0x83C87508 + 504` (`sub_833FBE90`): per team 20 roster slots of 4 penalties x 12 bytes at `+148 + (team*20+slot)*48`; per penalty `+0` flag, `+1` counts toward strength, `+2` in box, `+3` queue place (0 = being served), `+4` time left; `+2171 + team` = stacked count. `Serving(base, team)` counts penalties that take a skater off. The box's clock is `sub_8331A180`; a power-play goal ends the shortest via `sub_8331AB60`.
- `SetBoxStrength(why)`: sets skaters to `3 - Serving` per team and `RebuildLines` (`sub_833D9E00`) for teams that changed; skipped while `g_releasing`. Called at overtime strength and in `sub_833C25B8`.
- `sub_83311140` (under `WholeGame`): penalised team loses a skater; with none left the penalty stacks (latest, most time left).
- `sub_8330BEA0(team)`: penalty over, skater returns, at most 3, and the team's lines are rebuilt (`g_releasing` set). Both callers release before the box entry clears: the box clock (`sub_8331A180`, 0x8331A7E4) with the expired entry at time 0 and its player not yet on the ice (rig 2026-12-05: a human RD whose penalty ran out was left off every line); a power-play goal (`sub_8331AB60`, 0x8331AF24) after putting the player back on the ice (`sub_833FF810`). While `g_releasing`, `InBox` (used by `KeepSlots` and the lineup line hook) counts as out an entry with no time left and a boxed player already back on the ice (game state +216).
- `sub_834DCC90(&hold_any)`: the box clock's (`sub_8331A180`) hold on the local pro (game state +460, `sub_834DC8A8`) once his time has run out, until `sub_8335ED20(n)` says the elapsed game time is n ticks past a presentation tick (object `*0x83B6DCC0` vf+80). That tick could be ahead of the clock, which kept a human C in the box for the rest of a game (3 on 2, no faceoff taker). The hold also depends on the local player, so copies disagreed. Under `WholeGame` it returns 0: a human's penalty ends when its time runs out, as a CPU's does.
- `sub_83384D08` ("team is down to 3?"): forced to 0 so the game never gives the other team a skater.
- `sub_83322870(team, slot, counts, time, ...)`: every timed penalty (more than 60 s and at most 600 s) becomes 60 s; ejections (99999) stay.
- `sub_833CCE18(team, line, slot, flag)` (roster line player for a slot) and `sub_833CC3E0(team, line)` (trim a stored line to strength) use `KeepSlots`: which of a line's skater slots (1 LD, 2 RD, 3 LW, 4 C, 5 RW) play: humans' positions first (from the lineup, game data +0x68 + 4*team, 6 entries of 48 bytes; a human's roster index at entry +0x28), then C, a D (the one a human holds, else LD), a wing (likewise, else LW), the other D, the other wing; boxed players skipped. A human sits at his held position's slot, or where the line has him when that slot is empty (the trim sees the slot hook's line, where `CenterFrom` may have moved a winger to C; placed by his held position he was dropped and the team lined up a skater short with nobody at C). `CenterFrom` finds who plays C when C is not kept.
- `sub_833FAE30(team, line, LW, C, RW, LD, RD, ...)`: EASHL lineup line (the opening faceoff and after intermissions), written from the lobby's join-order lineup. Under `WholeGame` it is rebuilt as `KeepSlots` picks: each human's held player at his position, a slot left empty or boxed takes that position's player from the next roster line, then the strength and `CenterFrom`. Before, it put boxed players out (an empty ice at every faceoff after an intermission at 1 on 1) and benched humans for CPUs.
- `sub_833C25B8(team, line, &line, &unit)`: line choice at every faceoff and line change; under `WholeGame` sets box strength and forces the even-strength line (returns 1).
- `sub_829B3BB8(hud, text, size)`: HUD banner text; digits of the first `<d>-ON-<d>` are replaced with the skaters on ice, larger first (UI only).
- Test env: `NHL_3V3_TRACE=1` (log each line set, and from the box clock each change of who is on the ice: `[3v3] ice: team <t> (<strength>): ice G LD RD LW C RW box <slot>:<time left>`, roster indices, `*` boxed, `q` stacked; the on-ice list is game state +216, 6 a team by position, `OnIce`), `NHL_3V3_TEST_PENALTIES` (tokens `<team>`, `<team>:<roster>`, `g<team>` for a power-play goal in live play, `sub_8331AB60(team, 1)`; calls a minor on that team at each next stoppage via `sub_83324440` / `sub_83310128`), `NHL_3V3_TEST_GAP=<ticks>` (default 1200 box-clock ticks), `NHL_3V3_TEST_ROSTER=<n>` (a roster slot only), `NHL_3V3_TEST_SECONDS=<n>` (penalty length instead of 60 s, so penalties called minutes apart overlap), `NHL_3V3_TEST_DELAYED=1` (call them in live play from the box clock `sub_8331A180`: the game signals a delayed penalty and boxes it at its whistle). Rig: `tools/e2e/three_on_three_penalties.ps1`, checked by `tools/analysis/penalty_check.py`.
- Club Rules off Team Play lobby sessions move each held human to the line that is out ([FollowLines](../../online/client/match/team_play_lines.cpp) after every A tick, see online/client-online.md "Every line"). There `NHL_3V3_TRACE=1` logs `[lines] ice:` from the team object's 7 on-ice slots (`*0x83C1D26C[team] + 424`: the goalie, then the skaters in no fixed order) after every A tick (`OvertimeAfterATick`, called from the AI0 hook in `online/client/netplay/sim_sync_jobs.cpp`), on a change and every 1200 calls; `NHL_3V3_TEST_DELAYED` penalties are called there too (`tools/e2e/three_humans.ps1 -ClubRulesOff` uses them for the whistles that change lines).
- Gotcha: log lines `[3v3]` and `[overtime]` are the quickest check. Every copy must apply the same rules (a release); it changes sim state.

### 6.1a Goalie interference only on a goal (`shared/gameplay/goalie_interference.cpp`)

Every mode, offline and online. A goalie interference (penalty type 13) is penalized only if the offender's team scores after it, for human offenders as for CPU ones. Before, a human goalie who ran into a human skater got that skater a minor on the spot (EASHL players' report).

- `sub_83485BD0(_, offender, victim, flags, type, info, potential_ok)` calls a penalty. With `gEnablePotentialPenalties` (byte +29 of the tweak at `0x83C95E8C`) and `potential_ok` it first asks `sub_8331B1B0(offender, victim, flags, type, info)`; an answer of 1 means "held": nothing is called now.
- `sub_8331B1B0` answers 0 for every type but 13. For 13 it answers 1, posting `GameEvent::PotentialPenalty` (event 116), when the victim is in state 15 (`sub_8350C728`), when the offender's team had the puck in the last few frames (`gPotentialPenaltiesPreviousControlSearchTime`), when the offender is near the puck and goalie, or when the offender is a CPU (`gPotentialPenaltiesAlwaysCPU`, byte +29 of the tweak at `0x83C1F3A4`; CPU = offender byte +556 >= 128). Every type 13 path ends at `0x8331B444`, which picks the answer from r27.
- `sub_83310E68(type, ...)`, from the goal path, walks the held events (history type 63) and calls a held type 13 through `sub_83488448` (`sub_83485BD0` with `potential_ok` 0, so it is not held again).
- The change (`tools/codegen/goalie_interference_gen.py`, emitted as `sub_8331B1B0` itself): at `0x8331B444` a type 13 call answers 1 whatever the game decided, through `nhl_goalie_interference_hold`, which logs `[goalie interference] team <t> <human|CPU> offender (player <r>): held until a goal (game: held|penalty now)` (team and roster from offender byte +57, `team * 20 + roster`). The goal's call, `sub_83488448`, is wrapped to log `[goalie interference] goal: held penalty type 13 called on team <t> ...`.
- Test switches (rig only): `NHL_TEST_GI_HUMAN=1` wraps `sub_83485BD0` so a CPU's type 13 call that may be held is decided with the offender's controller byte (+556) reading 0, as a human's; `NHL_TEST_GI_STOCK=1` makes `nhl_goalie_interference_hold` return the game's own answer (the control run). Rig: `tools/e2e/goalie_interference_test.ps1` plays a control and a fixed CPU-vs-CPU 3 on 3 Play Now and checks the box log (`[3v3] penalty on team ...`).
- Online: every copy runs the same change, so the call stays in step; a copy without it (an older build) calls a penalty the others hold and splits the game.
### 6.2 `shared/gameplay/pro_unlocks.cpp`

All open from the start; UI-side (frontend), but values are saved with the pro.
- Constants: `kGameStartXp` 500, `kPoolXp` 2500 per category (Offense, Defense, Athleticism) for every pro.
- `sub_82966270(owner, 1, pro, slot, ...)`: after the original, a new pro's three XP words (record: `owner + 0x10000 - 30072 + 4 + 604*slot + 568`; slot -1 = current, index at array start) change from 500 to 2500.
- `sub_82A392B0(level, ?, full, out[3])`: total XP is `kPoolXp` per category when `full`, a level adds none.
- `sub_82ABC138`: before the Edit Attributes table fills (owner at `*0x83BC8564`, 6 positions), pools in `(0, 1000000)` and not 2500 are set to 2500.
- Hockey Shop: unlock store singleton at 0x82BDD2D0 (163 boost-type entries, 132 other items). Answers "unlocked": `sub_82BC2B48(store, item)` (0..162), `sub_82BC2B98(store, type, slot)` (always 1), `sub_82BC2238(store, item)` (0..131). The equipped-boost check `sub_82958E68` is therefore satisfied.

---

### 6.3 Hybrid icing

`shared/gameplay/hybrid_icing.cpp` replaces the race decision in `sub_83487298`. The caller
at 834877B0 checks the Hybrid setting, icing eligibility and goal-line crossing first.
Other modes, shorthanded exemptions, touches and goalie waivers stay with the game.

The original comparison subtracted `gAIRules_Hybrid_DefenceTolerance` from the defender's
pickup tick. With the default six ticks, an attacker arriving at tick 20 lost to a defender
arriving at tick 25. The new comparison waves off any strictly earlier offensive arrival.
Equal pickup ticks go to the defense.

`shared/gameplay/hybrid_icing.h` reads the following forecasts from the simulation.

- The world at 83C1E89C points to the AI manager at offset 0x1A8. Its +0x20 module
  holds the puck path at +0x30 and 14 player entries at +0xF40. The 150 positions
  from 835E1D00 include slowing down and bouncing off the boards.
- For each active non-goalie, compare the playable puck's 3D position on each tick
  with the skater's projected centre and pickup radius from the manager's +0x1C module.
  The first 60 samples account for skating momentum. After tick 59 the radius expands
  at that skater's predicted speed. There is no extra stick-length adjustment.
  Beyond the puck path, use the guest's long-range estimate. If skating predictions
  are unavailable, compare the selected pair's pickup times. Without a usable race,
  defer to the original routine.
- Decide once either team's fastest skater reaches the line through the faceoff dots,
  20 feet from the goal line. Body position approximates skate position. For a rim
  returning up ice, being within 20 feet of the puck also qualifies. This works on
  both wings without the original signed lateral test. The game signals pending or
  waved off via `sub_83484E60` and calls icing via `sub_83484AA0`.

#### Verification

From a VS developer command prompt in the repo root, run the following.

```bat
if not exist out\hybrid-icing mkdir out\hybrid-icing
cl /nologo /std:c++20 /EHsc /W4 /WX /O2 /fp:strict /I. /Foout\hybrid-icing\test.obj /Feout\hybrid-icing\test.exe tools\tests\test_hybrid_icing.cpp
out\hybrid-icing\test.exe > out\hybrid-icing\checks.txt
type out\hybrid-icing\checks.txt
```

The controlled forecasts exercise 91 cases. Check these failure modes when changing the rule.

- Teams, ends or wings reversed, a trailing skater with more momentum, a skater moving
  away, a one-tick win lost to the stock tolerance, or a tie waved off.
- A stationary-puck shortcut, direction changes off the boards, a puck above playable
  height, and a race beyond the skater or puck forecast.
- An inactive player or goalie winning, a missed extra skater, or an early decision
  from a slower teammate. Check co-leaders, both sides of the dots and returning rims.
- Missing players, invalid pointers, disabled predictions, incomplete time estimates,
  a stale phase or an invalid shooting side. Check the fallback for the same tie rule.
- In game, check the pending signal, wave-off and whistle, and that unrelated modes and
  goalie waivers still work. For lockstep, both peers need the same simulation code.

---

## 7. Engine robustness guards and threading

### 7.1 `shared/gameplay/camera_director_lock.cpp` (NHL_CAM_LOCK)

- Bug: follow cameras mirror their target when camera state byte +833 (`[0x83C9152C]`) is 1; that byte is the director's end orientation (director `*(0x83B6DD00)`, vtable 0x82233598; getter vf+328 `sub_83463040` returns +458, or +459 while +461 is set). The render thread's director update (`sub_83468230`, via `sub_834665C0`) and the sim thread's cut-in creation/kill (`sub_834677A0`, `sub_83467988`, `sub_83468D50`, shootout setup `sub_83454C70`) race through `sub_834665C0`, which writes +458 temporarily; a reader in that window stores the wrong end for good. Symptoms: shootouts and penalty shots, Test on Ice with an EASHL pro, goal camera not following the scorer.
- Fix: all of these run under one recursive timed mutex `g_director` (`Locked<Original>`); if the lock is not had within 4 ms the call runs unlocked ("no deadlock with game locks"; warns). `NHL_CAM_LOCK=0` disables.
- Camera context (`*0x83C927AC`, made at start-up by `sub_834542F0` in `sub_828B0720` and handed to the director's constructor `sub_83462C68`; replaced by vf `sub_83434080`; cleared by the destructor `sub_83463298`): the refresh calls its vfs +40..+60 in a loop. Crash reports 2026-11-08..20 (six, 0.23-0.29, after the end-of-game win cut-scene, render thread `sub_834674D8 -> sub_834672F8 -> sub_834665C0`) read a vtable of `000157C8` mid-loop: the object was replaced or freed under the refresh. Now the refresh runs only when the context is in committed memory (one `VirtualQuery` per new region, the last region cached per thread), its vtable is in the read-only data below the code (0x82000000..`REX_CODE_BASE`) and vfs +40..+60 are inside the code (else `[camera-lock] camera context X is not valid ...; refresh skipped`), `sub_83434080` takes the lock (logs `camera context A -> B`), and the engine free hook (`shared/runtime/heap_guard.cpp`) calls `CameraContextFreed`: freeing the live context or the one a refresh is using logs `freed while live` / `freed while a refresh uses it (lr ...)`, takes the director lock (1 s at most) and holds it across the free, so a locked refresh neither runs during the free nor starts on the block mid-free, and also waits (1 s at most) for a refresh that ran unlocked after the 4 ms timeout (a refresh-in-progress count). The free itself still goes ahead and `0x83C927AC` keeps the pointer: a later refresh is stopped only by the vtable check when the block has been reused.
- Hook points: `sub_834665C0` (`Locked<CheckedRefresh>` -> `ObserverCameraRefresh`, then `CamProbeRefreshed`), `sub_83434080`, `sub_83468230`, `sub_83468D50` (`CamProbeCutInOrientation` first), `sub_834677A0` (`CamProbeCutIn` then `Locked<CamGateCutIn>`), `sub_83467988` (`Locked<CamGateCutInKill>`), `sub_83454C70`, `sub_83454748` (`Locked<CamGateReset>`). `ObserverCameraRefresh` is in `online/client/spectating/observer_camera.cpp`; probes are in `shared/diagnostics/camera_probe.cpp` (`NHL_CAM_PROBE=1`).
- Sim and render threads.

### 7.1b `online/client/match/camera_side.cpp` (NHL_CAMERA_OWN_SIDE)

- The game's CameraPerspective option (profile setting 9, `0x83BEF4E0` + 452) picks the end the camera looks from. Director vf+0x6C
  (`sub_83454E18`) turns it into the side at +440 (3 home, 4 away, 2 one end all match) as a match starts and as the option changes.
- Online it is read as PreferUp, so every player attacks up the screen; offline play follows the option. The saved option is not changed.
- Each call online logs `[camera-side] perspective option <saved>, used <n>: side <+440>`.
- Rig: `coop_friend_versus.ps1 -OneVsOne` with `NHL_TEST_CAMERA_PERSPECTIVE=1` (and `NHL_CAMERA_OWN_SIDE=0` to see the reports' view).

### 7.1a `online/client/match/goal_camera.cpp` (NHL_GOAL_CAM_HOLD)

- The gameplay camera lingers after an EASHL goal (club games, Drop-In, lobby sessions; not matchmade Online Team Play) before the celebration close-up (renderer.md 7). Presentation only: the sim
  thread creates, updates and kills the cut-in on its own schedule, so skipping, the input gate (vf+0x280, director +416 / +20) and the
  replay's timing are untouched, and copies with and without the hold stay in sync (`tools/e2e/goal_camera_online.ps1`).
- The scorer's own celebrations do not depend on that input gate: the game takes them up to the end of the hold, over a live cut-in
  too (`tools/e2e/goal_celebration_test.ps1`). From the goal a human scorer is in state 24 (+0x90); 20 A ticks (0.67 s) after it
  `sub_833A6AE8` starts the automatic arms-up (action 50, `sub_833A6768`), after which nothing of his own comes, unless the right stick is
  pushed up or he celebrates already (`sub_834E9E28`: animation states 54-59). Seen: LT rides the stick (56), X 58, Y and B 54.
- How a cut-in reaches the screen: each A tick the sim's cut-in view is snapshotted (`sub_8336E8A8`); the render thread blends two
  snapshots into its own copy (`sub_83373118`: director +336 position, +352 angles, +368 fov, byte +428 = a cut-in is live). Each frame
  `sub_83467E18` (vf+0x28, render thread) reads +428 and sets +507 "cut-in on screen", which the view getters read. The hold zeroes +428
  just before that call, the game's own "no cut-in" path; the next frame's blend writes it again.
- The slow turn towards the scorer changes the angles (`sub_834553D8`) and fov (`sub_83434790`) only inside the renderer's view build
  `sub_836673D8`, on that thread, so nothing else that asks the director sees it.
- One sim-visible side path: `sub_834665C0` stores +501 (gameplay camera shown) in camera state +832, read by a camera's
  constructor; during a hold a sim pass gets 0 there, as it would with the cut-in on screen (`camera_director_lock.cpp`).

### 7.2 `shared/gameplay/shootout_camera.cpp` (NHL_SO_CAM_ORIG)

- Shootout cameras (`Camera_GameplayShootout1/2/3`, constructors `sub_834467E0` / `sub_83447178` / `sub_83447AC8`, updates `sub_834469B0` / `sub_83447300` / `sub_83447C50`) frame the shooter (`sub_83431398()` returns the goalie on the ice he shoots at; 0..19 home, 20..39 away) and mirror along the rink when state byte +833 is set. The game's orientation was wrong online.
- Hook: each update is wrapped by `UpdateFacingShooter<Update, which>`: sets +833 to `goalie_team ^ ends_swapped` (ends swapped = byte `0x83C87508 + 424`, `sub_833FB6D8`), calls the original, restores the old value. Calls `CamProbeSeenShootout(which)`. `NHL_SO_CAM_ORIG` set to any value (presence check, even `0`) keeps the game's value.
- Camera only (not sim state); that it runs on the render thread is (inferred).

### 7.2a `shared/gameplay/camera_spring.cpp` (NHL_CAM_SPRING)

- Bug: the follow cameras depend on the frame rate. `sub_834396B0` springs the distance left to the target with `sub_83430FB8` in `floor(frame time x 600)` steps, and passes the speed as a length: its sign is lost, so the first step of each frame moves away from the target. Net steps per frame: 8 of 10 at 60 fps, 3 of 5 at 120, 0 of 2 at 200-300 (the camera stands still), -1 of 1 at 300-600 (it runs the other way). Seen as penalty shots and shootouts watched from centre ice or from the wrong end (issues 375, 653). 18 cameras use it.
- Fix: the sign is put back (from the velocity and the direction to the target), the stiffness is scaled by 0.8 so the cameras follow as at 60 fps, and the part of a step a frame leaves over is one shorter step instead of being dropped. Not inside a sim pass (`InSimPass()`): the simulation's own calls are unchanged. `NHL_CAM_SPRING=0` disables.
- Test: `tools/e2e/penalty_camera_test.ps1` (60, 240 and unlimited fps against each other; `-Off` shows the bug).

### 7.3 `shared/runtime/freelist_lock.cpp` (NHL_FREELIST_LOCK)

- Apple Silicon: `REX_ENTER_GLOBAL_LOCK` updates the guest MSR without locking. The Mac hooks stripe 64 mutexes by list head address. Push (`sub_827009A8`), pop (`sub_827009C8`) and exchange to zero (`sub_82700A10`) hold the same mutex for one generated operation on a given head. This covers the read of the next link through removal and clearing it. The counter switch never disables list protection.
- Windows background: the game wraps every `lwarx/stwcx.` in `mtmsrd r13` (interrupts off on its hardware thread); the codegen maps `mtmsrd r13` to the SDK's one global recursive mutex and `stwcx.` to a value CAS. On the console `mtmsrd` excludes nothing across hardware threads, so only each reservation pair being atomic matters; a value CAS is that except for ABA, which only matters when the stored value depends on memory read inside the section. A scan of 802 `lwarx/ldarx` sections found one such: the free-list pop `sub_827009C8` (reads `head->next`).
- Windows hooks are copies of the generated functions with the global lock removed. The pop stays locked. Hooked: `sub_827009A8` (free-list push), `sub_82700908` (refcount +1/-1 at obj+4; at zero tail-calls `sub_826FE778`), `sub_82700C20` (pop wrapper), `sub_826FDB20` (count +1 at `[r4+4]+32`), `sub_826FE700` (push onto a 64-bit tagged list head). Left locked: `sub_827009C8` pop, `sub_82700A10` exchange-to-0, `sub_827005B8`, `sub_826FE778`, `sub_826FDBC8`.
- On Windows `NHL_FREELIST_LOCK=global` restores the global-lock path (logged as `[freelist]`).
- Whole engine, all threads. Gotcha: these are line-by-line transcriptions of generated code; regenerate carefully if the SDK emitter changes.

### 7.4 `shared/runtime/heap_guard.cpp`

- Guards the engine `free` `sub_82714390` (reached from 0x828A3478 and every delete). It asks each MemoryFramework allocator (G = `*0x83D945EC`; list at `G+0x211C8`, count at `G+0x23C9C` (i32, capped at 64), shutdown byte `G+0x23CA0`) whether it owns the pointer (vtable +32) and calls the owner's vtable +28. Allocator objects sit at the start of their arenas; an overwrite makes the walk call through a garbage vtable. Prod 2026-11-08 game 2520, 2026-11-09 game 2707 (all 8 copies, ~4 min in) died at once with "Call to invalid or unregistered function at guest address 0x00000000" for `free(NULL)` from the netcode's message copy (`sub_831459B0` -> `sub_83148680` -> `sub_83142DF0`); 2026-11-10 game D95 (single copy) from `sub_8272BAD0`.
- Hook behaviour: `free(NULL)` returns at once (no table check); each other free first validates the allocator table (`AllocatorOk`: vtable in 0x82000000..0x82400000, owns/free slots in code; a slot whose vtable passed before and is unchanged is not re-read, `g_vtable_ok`); the first corrupt entry is logged once (`[heap]`) with the bytes from 0x40 before it (not before its own 4 KB page) to 0x40 after; with a corrupt table a non-null pointer is freed through its own walk that skips corrupt allocators (`GuestCall`), and an unowned pointer is leaked and logged.
- All threads; no env switch.

### 7.5 `shared/runtime/script_stack_guard.cpp`

- Guards the front end's script value stack (recursive interpreter `sub_82483F48` / `sub_82489A18` / `sub_8248CC38` / `sub_82485268`): `sub_8249F0C0(stack, n, value)` (replace the top n values with `value`: `value->vfn0` add reference, each popped `obj->vfn4` drop reference) and `sub_8249F160(stack)` (pop one). Stack layout: `+0` count, `+8` u32 slot array.
- Prod 2026-11-11 (0.24.1): two crashes in GM Connected menus minutes after a burst of roster reads ("Call to invalid or unregistered function at guest address 0xFE025E7C / 0xFE014200", `sub_8249F0C0+0x152`): a popped value freed and reused so its "vtable" pointed at data.
- Hook: calls only when `GuestOk(obj)`, the vtable is in 0x82000000..0x82400000 and the slot points into code (`CallSlot`); otherwise skipped and logged (`[script-guard]`, at most 4 reports). Reimplements the original's frame by hand (savegprlr_28 frame of 128 bytes, r28-r31 restored manually).
- UI (frontend) only. Related: `documentation/online/gm-connected.md`.

### 7.6 `shared/performance/cpu_affinity.cpp` (host threads)

- Windows headers are kept in this TU; `nhllegacy_app.h` forward-declares `void rex_pin_pcores_if_hybrid(); void rex_request_timer_resolution();`, called from `OnPreSetup`.
- `rex_pin_pcores_if_hybrid()`: on Intel hybrid CPUs (more than one `EfficiencyClass`) sets the process default CPU set to the highest class (P-cores) with `SetProcessDefaultCpuSets`, so guest and SDK threads avoid E-cores. No-op on non-hybrid CPUs and on hybrid CPUs whose top class has fewer than 8 logical processors (2P+8E laptops: every thread on 2 cores would cost more than the E-cores). `NHL_PIN_PCORES=0|off|false|no` disables (default on). Logs `[nhl-affinity]` to stderr.
- `rex_request_timer_resolution()`: `timeBeginPeriod(1)` plus `SetProcessInformation(ProcessPowerThrottling)` opting out of execution-speed throttling and timer-resolution ignoring, because the SDK paces with `Sleep(1)`; when that call fails (Windows 10 does not know the timer-resolution flag) it is repeated with execution speed alone. `NHL_TIMER_RESOLUTION=0` skips. Logs `[nhl-timer]`.

### 7.7 `shared/performance/frame_pacing.cpp`, `shared/performance/frame_pacing.h`

- API: `nhl::frame_pacing::Configure(int32_t fps_cap)` (0 = the game's own pacing, -1 = uncapped, otherwise fps; `NHL_FPS_CAP` overrides) and `InGameplay()` (the last present interval the game asked for is 1; menus use 2). `Configure` is called from `nhllegacy_app.h` with `nhl::LoadFpsCap(nhl::kDefaultFpsCap)` (restart-required; sets the SDK cvar `guest_vblank_rate`, read once at GPU setup, so it must run before the GPU is set up). Under lockstep netplay the cap is ignored (virtual time advances per `VdSwap`). `InGameplay()` is also used by `online/client/lobby/lobby_pictures.cpp`, `online/client/social/friends_invites.cpp` (`LeftStickInvites`), `online/client/spectating/observer_session.cpp`.
- Mechanism: the game caps itself via the D3D presentation interval, not a timer: swap `sub_827F0F38` packs `PRESENTINTERVAL` (device+14000) into bits 8-11 of a swap descriptor and queues `sub_827F0D88`; the vblank interrupt `sub_827F0C58` flips. A cap is applied by running the guest vblank at a multiple (2) of it and rewriting the interval bits (`kVblanksPerFrame` = 2; max vblank rate 1000 Hz). Uncapped = interval 1 at 1000 Hz and host V-Sync off (`REXCVAR_SET(vsync, false)`; saved choice kept).
- Hook `sub_827F0D88` (swap queue, `r3` = descriptor): records the asked interval (`g_guest_interval`), rewrites the interval bits (menus uncapped: `kUncappedMenuInterval` = 7 of 1000 Hz vblanks, about 143 fps, unless `NHL_MENU_UNCAPPED=1`), calls the original, then `rex::graphics::RequestEarlyGuestVblank()` when uncapped and not a capped menu (`NHL_EARLY_VBLANK=0` disables; reason: avoids ~0.5 ms average GPU stalls per frame waiting for the flip flag).
- Hook `sub_827E2BC8` (D3D GPU wait poll; `r3 = 1` while the GPU has not caught up): the console delays ~512 cycles; here a wait spins with pauses for 50 us then sleeps 100 us on a high-resolution timer (`NHL_GPU_POLL_SLEEP=0` keeps pause-only spin). Reason: render thread sat at 97% of a core at a 60 fps cap (2026-11-06 profile).
- Gotcha (file header): simulation speed does not follow the frame rate (the game times play from the guest clock; checked CPU-vs-CPU with 120 fps cap). Online correctness at uncapped fps is not claimed validated in the research notes (`facts.md` item 8).

### 7.8 `shared/app/fast_boot.cpp`, `shared/app/fast_boot.h`

- `NHL_FAST_BOOT=<speed>` (> 1.0; off by default): `fast_boot::Start()` (from `NhllegacyApp::OnPreLaunchModule` in `nhllegacy_app.h`) sets `rex::chrono::Clock::set_guest_time_scalar(speed)` until the main menu. `fast_boot::OnAssetOpen(path)` (called by `shared/filesystem/loose_tree_device.cpp` on every loose asset open) ends it when the path contains `nhlmainmenubackground.big` (scalar back to 1.0). Splash clouds and title animation play faster, hence off by default.

---

## 8. Engine data tools and research helpers (not simulation behaviour)

These are developer tools for the reverse-engineering workflow; none changes match behaviour.

### 8.1 `shared/gameplay/tunable_registry_dump.h`, `shared/gameplay/tunable_runtime.h`, `shared/diagnostics/overall_weights_dump.h`

- Engine "tweak" tunables are `gXxx` globals (`gGoalieMassMultiplier`, ...) registered by a packed record stream in `.rodata` (`record ::= [category]? name [default|label]? terminator`; names `g[A-Z]\w*`; 4-byte aligned; category propagates). `EnumerateTunables(img, base_va, size)` finds the pools by record density (names are LZX-compressed on disk; the decompressed image is mapped at 0x82000000, size `0x1EA0000`). Helpers: `tr_looks_like_name`, `tr_infer_type`, `tr_group`, `DumpTunableRegistry(img, base, size, txt, json)`, `DumpTunableValuesRuntime(vbase, txt, json, catalog)`.
- Live tweak layout (`tr_decode_tweak`): each tweak is a static object in the image's data, found through its big-endian pointer to the name string at +8; +4 category, +0x10 type code (1 bool, 2 int, 4 float; 7 and 11-14 are sliders, curves and arrays, listed but not editable), +0x1D the live byte of a bool, +0x28 the live big-endian word of an int or float. (Until 2026-11-23 the tools read the word 8 bytes past the name pointer, which is the type code.) Checked: `sub_83481650` reads `gNeverCallGameMisconducts` as byte +0x1D of 0x83C988F0; float tweaks are read with `lfs` at +0x28. The scans walk only the image's committed pages, each region inside an SEH guard (`tr_scan_region_safe`) so a page that turns unreadable mid-scan ends that region, not the game.
- `class nhllegacy::TunableRuntimeStore final : nhl::ui::ITunableStore` (`shared/gameplay/tunable_runtime.h`): the overlay's "Engine Tunables" store. `RequestBuild()` builds on a worker thread (scan of the ~30 MB image once the guest registers tweaks; `vbase_provider` is invoked at build time, not construction), `Get/Set/Reset/SetApplied/ClearAll/Save`. Overrides persist to `nhl_tunables.json` beside the executable (`TunablesOverridePath()`; entries `{name, bits, value, type}`); reapplied at boot after a 12 s delay (`NHL_DUMP_DELAY_MS`) if the file exists (a file cut off after a `"name"` key stops the parse there). Overrides saved before 2026-11-23 were edited against the type code, not the value; loading them now writes those bits to the real value. Threading: `Build` on the worker; the render thread touches entries only once state is `kReady`.
- `nhllegacy_app.h` launch switches (all fast-exit unless noted): `NHL_DUMP_OVERALL_WEIGHTS` (static scan `DumpOverallWeights` -> `overall_weights_dump.txt`), `NHL_DUMP_OVERALL_RUNTIME` (boot first, then `DumpOverallWeightsRuntime` -> `overall_weights_runtime.txt`), `NHL_DUMP_TUNABLES` (-> `tunable_registry.txt/.json`), `NHL_DUMP_TUNABLES_RUNTIME` (-> `tunable_values_runtime.txt/.json`, `tunables_catalog.json`), `NHL_DUMP_IMAGE` (-> `guest_image_dump.bin`), `NHL_DUMP_DELAY_MS`. Committed outputs: `tools/tunables/data/tunable_values_runtime.json/.txt`, `docs/tunables_schema*.json/.tsv`.
- `overall_weights_dump.h`: finds the card-overall weight arrays `gCardOverallWeights_{Forwards,Defense,Goalie}` (category `HUT/CardOverall`); provides `be_u32`, `be_f32`, `rt_readable`, `find_bytes` used by the other two headers. Anchor-name search, name-pointer xref and a normalised-float-array fingerprint scan (finite floats in ~[0, 0.6], at least 3 distinct, sum ~1.0).

### 8.2 `shared/diagnostics/stick_list_scan.h`, `shared/diagnostics/stick_caller_trace.h`

- `nhllegacy::ScanStickList(vbase, out_path)`: scans committed guest pages (u8/u16/u32 big-endian windows of 32, at least 16 distinct of the 23 shown stick ids in `sls_shown_ids()`) while the create-player stick picker is open; triggered from the overlay's Developer Tools; writes `stick_list_scan.txt`. Background: `documentation/reference/nhl12-decomp-reference/editplayer-equipment-enumeration.md` (23 of 106 stick assets are shown; the list is built at runtime).
- `nhllegacy::CaptureStickCaller(name, out_path)`: records the host call stack as RVAs into the main module for a `stickN.big` open (at most 8), symbolized offline with `llvm-symbolizer`. Enabled by `NHL_TRACE_STICK_OPEN`; called from `shared/filesystem/loose_tree_device.cpp`; writes `stick_caller_trace.txt`.

### 8.3 `shared/media/anim_decode.h`, `shared/media/anim_decode.cpp`

- Headless animation-decode harness (`documentation/reference/nhl12-decomp-reference/animation/cba-format.md` section 6). `RunAnimDecode(mem, out_path)` (milestone 0): builds a synthetic asset in guest RAM and calls the two leaf decoders `sub_82CE3750` (descriptor builder) and `sub_82CA7330` (size calc) through `CallGuest`, asserts hand-derived results; `RunAnimScan(vbase, out)` (milestone 1): scans for resident GD records (magic 0x030E6205, both byte orders) and `DctAnimationAsset` (0xF8FF03E3) hits, writes `anim_scan_report.txt`; `WaitForAnimData(vbase, timeout_ms)` waits (3 s polls) until `anim.cba` is resident (a clip-name string in heap).
- Env (in `nhllegacy_app.h` `LaunchModule`): `NHL_ANIM_DECODE=1` or `<report path>` runs milestone 0 and exits; `NHL_ANIM_DECODE=scan` boots the guest and scans (get into an on-ice game; timeout `NHL_DUMP_DELAY_MS`, default 300000 ms).

### 8.4 `shared/runtime/kernel_stubs.cpp`

- `REX_EXTERN(__imp__XUsbcamGetState)` returns 0 (no camera) and `__imp__XUsbcamSetConfig` returns `0x48F` (device not connected), for imports not implemented by the SDK (rexruntime 0.8.0).

---

## 9. Gotchas collected

- One hook per guest function. `sub_828A0360`, `sub_828ADFD8`, `sub_8340A670`, `sub_83438728` each host several features by calling helpers. Adding a second `REX_FUNC` for the same `sub_` fails to link or silently replaces. See `documentation/re/hooking-guide.md`.
- Determinism features (`sim_rng`, `sim_camera_gate`, `NHL_DET_*`) must be on in every copy of a match; mixed versions part. They are on by default only when `NHL_ONLINE` is set (the launcher sets it). `NHL_DET_TICKCLOCK`, `NHL_DET_SYNCJOBS` and `NHL_DET_PASS_TIMER` are off by default (research/benchmark switches).
- `online/client/netplay/netplay.cpp` hashes all committed guest memory (a heavy check); it is a debug transport, not the production path.
- `sub_82775F68` boot seed hook uses the shared seed only after the netplay handshake; online relay matches rely on `sim_rng` instead.
- `ReadPlayState` reads guest memory without bounds checks and is for the sim thread.
- Camera state +833 is a shared byte touched by render and sim threads; the lock gives up after 4 ms by design.
- Generated code and `*.gen.cpp` files (`generated/`, `online/client/gm-connected/gmc32_patched.gen.cpp`, `shared/diagnostics/import_trace.gen.cpp`) are SDK/tool output and are not documented here.

## 10. Source files in this area not covered here

- `shared/diagnostics/thread_probe.cpp`, `shared/diagnostics/camera_probe.cpp`, `online/client/diagnostics/score_probe.cpp`, `shared/diagnostics/menu_probe.cpp`, `shared/diagnostics/audio_probe.cpp`, `shared/diagnostics/cpu_sampler.cpp`, `shared/diagnostics/dev_watch.cpp`, `shared/diagnostics/diag_hooks.cpp`, `shared/diagnostics/crash_report.cpp`: probes and diagnostics, see `documentation/game/probes-and-diagnostics.md`. They are referenced above only where they are called from a hook in this area.
- `online/client/diagnostics/probe.cpp`, `probe_digest.cpp`, `desync_trace.cpp`, `sync_vote.cpp`, `c1*.cpp`, `observer*.cpp`: online; see `documentation/online/client-online.md` and `documentation/online/spectating.md`.
- `shared/app/nhllegacy_app.h`, `shared/app/main.cpp`: application shell; only the call sites relevant above are described (see `documentation/architecture.md`).
