# Guest data and other 0x8xxxxxxx addresses

All raw `0x8xxxxxxx` literals (not `sub_` function names) in `offline/`, `online/client/` and `shared/`, `shared/renderer/`, `shared/gpu/`: 244 unique values. Guest memory map as the code shows it: the image is `0x82000000-0x83EA0000` (the data section holds the globals; `online/client/diagnostics/score_probe.cpp` scans the committed image pages `0x82000000-0x84000000`). Function addresses: [function-index.md](function-index.md). Pointer globals are read in code as `REX_LOAD_U32(addr)`; names below are the constants' names in code (`kGameData`, `kNis` ...). "u32:" etc. is the type the code comment states.
The Kind column is inferred from the address range (the host code names guest functions from `0x82460570` to `0x83739050`; `sub_82450000` in `crash_report.cpp` is only an example string): below it read-only data, inside it code, above it `.data`/heap globals. Hex values outside `0x82000000-0x84000000` are error codes, masks or hashes, not guest addresses.

## Where is ...

| Concept | Address (name) |
|---|---|
| Game data `gd` (online game data, local index at +0xA4) | `83BFE99C` kGameData |
| Current game / sub-state (+0x2C) | `83BFE998` kCurrentGame |
| Game state `AD` (tick +0xA8, gameplay seed +0xAC, penalty box +504) | `83C87508` |
| NHLInputSystem / NhlLocal / local slot byte | `83D18BE8`, `83D18BEC`, `83D18BF1` |
| MagnumManager, OCUQ, 'osdk' receiver, OnlineGame facade | `83BC7410`, `83C17054`, `83C19FDC`, `83C175CC` |
| Camera director / camera state | `83B6DD00` kDirector/kCameras, `83C9152C` kCameraState |
| Stopwatches (ms / ns) | `83BF9230`, `83BF9248` kNsStopwatch |
| Main RNG | `83B3A88C` |
| Job manager and FE-update job flag | `83BF91A0` kJobManager, `83BF91A4` |
| Roster (database / setup / manager) | `82D93ADC`, `83BD7188`, `83BD72A0` |
| Online settings tables | `83A968C8` kKeys, `83A97868`, `82179F50/82179FC0/8217A030` |
| Apt argument stack | `83D953D8` kAptTop, `83D953E0` kAptArgs |
| Heap framework | `83D945EC` kFramework |

## Table (sorted by address)

| Address | Name in code | What it is | Kind | Files |
|---|---|---|---|---|
| `80000000` |  | mask/range bound (not an address) | not a guest address | gpu/d3d9_resources.cpp, shared/media/vp6_hooks.cpp |
| `80151000` |  | XONLINE_E_LOGON_NOT_LOGGED_ON | not a guest address | online/client/network/xnet.cpp |
| `82000000` |  | Committed pages of the image (0x82000000-0x84000000), whose data section holds the game's globals. | read-only data / vtables / strings (inferred from address) | anim_decode.cpp, audio_probe.cpp, nhllegacy_app.h ... |
| `8203AC04` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203AEC0` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203AF44` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203C05C` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203C384` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203C6A8` |  | DATE | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203CD54` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203CE18` |  | ASSET_ID | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8203CEE8` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `82056EDC` | kRostersFile | "rosters": what a roster save holds | read-only data / vtables / strings (inferred from address) | shared/rosters/guest_roster.cpp |
| `82057188` | kRosterTableIds | +108 export, +112 size | read-only data / vtables / strings (inferred from address) | shared/rosters/guest_roster.cpp |
| `82087658` |  | 21 groups of up to 5 roster indices at +4, the group sizes at 0x82087658; an index of 40 or more is an empty slot and the lines are invalid). | read-only data / vtables / strings (inferred from address) | online/gmc_trace.cpp |
| `820D73B4` | kPresentationModule | (unknown) | read-only data / vtables / strings (inferred from address) | online/probe.cpp |
| `8217593C` |  | The two reply handlers' failure callbacks that say "not available (error: connection)" on their own (vtable slots at 0x8217593C and 0x8217ACE4, not through sub_8316D6B8). | read-only data / vtables / strings (inferred from address) | online/gmc_fixes.cpp |
| `82179F50` | kDefaults | ... names the setting from the one at 0x83A97868) 0x82179FC0 the row's text key, 0x8217A030 its help text key, 0x82179F50 its default Every view gets a row for each setting the game registers (47 with the generic ... | read-only data / vtables / strings (inferred from address) | online/session_settings.cpp |
| `82179FC0` | kLabels | ...e that includes the table, kAttributeTables, and sub_831ECC80 names the setting from the one at 0x83A97868) 0x82179FC0 the row's text key, 0x8217A030 its help text key, 0x82179F50 its default Every view gets a ... | read-only data / vtables / strings (inferred from address) | online/session_settings.cpp |
| `8217A030` | kHelp | ...ributeTables, and sub_831ECC80 names the setting from the one at 0x83A97868) 0x82179FC0 the row's text key, 0x8217A030 its help text key, 0x82179F50 its default Every view gets a row for each setting the game ... | read-only data / vtables / strings (inferred from address) | online/session_settings.cpp |
| `8217ACE4` |  | The two reply handlers' failure callbacks that say "not available (error: connection)" on their own (vtable slots at 0x8217593C and 0x8217ACE4, not through sub_8316D6B8). | read-only data / vtables / strings (inferred from address) | online/gmc_fixes.cpp |
| `821ED028` | kPhysicsModule | Module vtables (each slot 2 is Module::Update, sub_83438728). | read-only data / vtables / strings (inferred from address) | online/probe.cpp |
| `821ED49C` | kReplayModule | (unknown) | read-only data / vtables / strings (inferred from address) | online/probe.cpp |
| `8221E198` | kAiModule0 | Module vtables (each slot 2 is Module::Update, sub_83438728). | read-only data / vtables / strings (inferred from address) | online/probe.cpp |
| `8221E1BC` | kAiModule1 | Module vtables (each slot 2 is Module::Update, sub_83438728). | read-only data / vtables / strings (inferred from address) | online/probe.cpp |
| `8222ED68` |  | ids 1-0x17 are gameplay cameras (0x8222ED68) | read-only data / vtables / strings (inferred from address) | online/observer_camera.cpp |
| `82233598` |  | That byte is the director's end orientation (director = *(0x83B6DD00), vtable 0x82233598): getter vf+328 sub_83463040 returns byte +458, or +459 while +461 is set. | read-only data / vtables / strings (inferred from address) | camera_director_lock.cpp |
| `8229746C` | kPuckVtable | CPuckTrajectory | read-only data / vtables / strings (inferred from address) | online/trajectory_body.h |
| `822974A0` | kSkelVtable | CSkelTrajectory | read-only data / vtables / strings (inferred from address) | online/trajectory_body.h |
| `822A3940` | kSkatingVtable | Skater movement predictions | vtable | shared/gameplay/hybrid_icing.h |
| `822BD008` | kForecastVtable | Loose puck trajectory and player pickup estimates | vtable | shared/gameplay/hybrid_icing.h |
| `8232DE14` |  | "%d" | read-only data / vtables / strings (inferred from address) | online/client/hut/uniforms.cpp |
| `8232E12C` |  | "%s" | read-only data / vtables / strings (inferred from address) | online/client/hut/uniforms.cpp |
| `8232FA64` |  | r4 is the text (char *). Unprintable bytes show as '.'. Every build hands the lines to online/client/lobby/lobby_positions.cpp (the players' picks). | read-only data / vtables / strings (inferred from address) | shared/frontend/apt_trace.cpp |
| `8234BA38` |  | TYPE: regular season matchup | read-only data / vtables / strings (inferred from address) | favorite_team_probe.cpp |
| `8249F0F8` |  | return address set by script_stack_guard.cpp | code address inside a function (inferred from address) | script_stack_guard.cpp |
| `8249F128` |  | return address set by script_stack_guard.cpp | code address inside a function (inferred from address) | script_stack_guard.cpp |
| `8249F198` |  | return address set by script_stack_guard.cpp | code address inside a function (inferred from address) | script_stack_guard.cpp |
| `825AF4FC` | kDoNothing | a guest function that only returns | code address inside a function (inferred from address) | chat_hooks.cpp |
| `825B7471` |  | XMA output reader: log pre-call args (fn id 0x825B7470) and the return value (separate record, fn id 0x825B7471, return value in r3 slot). | code address inside a function (inferred from address) | audio_probe.cpp |
| `825DAE18` |  | (unknown) address tested in audio_probe.cpp (return address / stage) | code address inside a function (inferred from address) | audio_probe.cpp |
| `825DC914` |  | NHL_VOICE_DUMP also gets each submix bus channel as the matrix mixer (825DC914) reads it: src r4 (256), keyed by matrix r30 + input channel r27, once per block. | code address inside a function (inferred from address) | audio_probe.cpp |
| `825DF5EC` |  | (unknown) address tested in audio_probe.cpp (return address / stage) | code address inside a function (inferred from address) | audio_probe.cpp |
| `825E5EB0` |  | (unknown) address tested in audio_probe.cpp (return address / stage) | code address inside a function (inferred from address) | audio_probe.cpp |
| `826F19C8` |  | (unknown) text key / return address used by favorite_team_probe.cpp (text(addr, value) override) | code address inside a function (inferred from address) | favorite_team_probe.cpp |
| `826FDB28` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FE704` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FE728` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FE74C` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FE754` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FE768` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `826FFA1C` |  | The game's own synchronous path (0x826FFA1C-0x826FFA38). | code address inside a function (inferred from address) | sim_sync_jobs.cpp |
| `826FFA38` |  | The game's own synchronous path (0x826FFA1C-0x826FFA38). | code address inside a function (inferred from address) | sim_sync_jobs.cpp |
| `82700914` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700934` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C3C` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C48` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C64` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C70` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C74` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C80` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C88` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82700C90` |  | instruction inside a lwarx/stwcx. section handled by freelist_lock.cpp (branch target) | code address inside a function (inferred from address) | freelist_lock.cpp |
| `82792FD4` |  | Sentence builder return from the sample lookup | code address inside a function | womens_commentary.cpp |
| `828A3478` |  | Guard on the engine's free (sub_82714390, reached from 0x828A3478 and every delete). | code address inside a function (inferred from address) | heap_guard.cpp |
| `82996840` |  | One step of the ION script runtime: the FE pump (sub_82996650) calls vfn +8 of the object at 0x83D945B4 once per 33,333 us due (0x82996840); that slot is this function. | code address inside a function (inferred from address) | menu_probe.cpp |
| `829A7480` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829AE330` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829CD73C` |  | The game sets the roster up once at boot (the call returning to 0x829CD73C) and after every roster load (sub_82A150B8, sub_82A15228, ...); the boot one leaves the built-in roster before the player can change it. | code address inside a function (inferred from address) | online/client/match/roster_sync.cpp |
| `829EDBFC` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EDC7C` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EDD44` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EE054` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EE928` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EED68` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EEEE4` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EEFFC` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF078` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF1CC` |  | 0x829EF1CC, 0x829EF1FC, then game+0x30 = the saved sub-state at 0x829EF2A4). | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF1D0` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF1FC` |  | 0x829EF1CC, 0x829EF1FC, then game+0x30 = the saved sub-state at 0x829EF2A4). | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF2A4` |  | 0x829EF1CC, 0x829EF1FC, then game+0x30 = the saved sub-state at 0x829EF2A4). | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EF388` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFC38` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFC88` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFCD0` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFCF8` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFE2C` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829EFFD4` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F0188` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F02BC` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F0410` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F0478` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F07EC` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F086C` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `829F13C4` |  | return address of a sub_8360C910 call (own-flag test), kOwnFlagTests in observer_alias.cpp | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `82BB702C` |  | sub_82BB6F98's import of the roster save (it also loads small saves of other kinds). | code address inside a function (inferred from address) | online/client/match/roster_sync.cpp |
| `82BDD2D0` |  | One unlock store (singleton at 0x82BDD2D0) holds two item sets: | code address inside a function (inferred from address) | pro_unlocks.cpp |
| `82C360A0` |  | ...oth teams (*0x83C1D120, 2 x 0x754 B: the per-team game stats, read and written as int16 by the accessors at 0x82C360A0-0x82C36130), except each team's u32 at +0x74C: a guest heap pointer (0xBF9Bxxxx, different ... | code address inside a function (inferred from address) | online/probe_digest.cpp |
| `82C36130` |  | ...*0x83C1D120, 2 x 0x754 B: the per-team game stats, read and written as int16 by the accessors at 0x82C360A0-0x82C36130), except each team's u32 at +0x74C: a guest heap pointer (0xBF9Bxxxx, different in every ... | code address inside a function (inferred from address) | online/probe_digest.cpp |
| `82D93ADC` | kGameDatabase | sub_8256F748's database owner | code address inside a function (inferred from address) | shared/rosters/guest_roster.cpp |
| `82F768C8` |  | 0x82F768C8 and 0x83119E9C the two 0x40 tests a1 left untraced; the 0x829A-0x829F sites are the pause and in-game menu front end. | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `830DD000` |  | RinkSide's own, beside the game: the game's voice stack (DirtySDK VoIP over the XHV headset API, guest 0x830DD000-0x830E6000) stays off. | code address inside a function (inferred from address) | voice.h |
| `830E6000` |  | RinkSide's own, beside the game: the game's voice stack (DirtySDK VoIP over the XHV headset API, guest 0x830DD000-0x830E6000) stays off. | code address inside a function (inferred from address) | voice.h |
| `83119E9C` |  | 0x82F768C8 and 0x83119E9C the two 0x40 tests a1 left untraced; the 0x829A-0x829F sites are the pause and in-game menu front end. | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `83142550` |  | ...record whose slot field equals it as "mine", and in the drop handler sub_831423E0, whose own-slot branches (0x83142550, 0x83142638, sub_8311BD60) would treat player 12's drop as this copy's.... | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `83142638` |  | ... slot field equals it as "mine", and in the drop handler sub_831423E0, whose own-slot branches (0x83142550, 0x83142638, sub_8311BD60) would treat player 12's drop as this copy's.... | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `831429BC` |  | QM byte: merge stopped (0x831429BC) | code address inside a function (inferred from address) | online/observer_feed.cpp |
| `83145B50` | kPumpCaller | (unknown) | code address inside a function (inferred from address) | chat_hooks.cpp |
| `83175870` |  | ...s that date with "the period's start" from the league's info (sub_82E27EC0(out, year, month, day) called at 0x83175870 makes its day number).... | code address inside a function (inferred from address) | online/gmc_fixes.cpp |
| `83175874` |  | return address (lr) tested in gmc_fixes.cpp | code address inside a function (inferred from address) | online/gmc_fixes.cpp |
| `831A3480` |  | (unknown) address read/tested in gmc_trace.cpp | code address inside a function (inferred from address) | online/gmc_trace.cpp |
| `83210FF4` |  | 2-player comm link-down (Versus/HUT): stock posts type-6 drops for slots 0 and 1 (0x83210FF4-0x83211020), which would end the observer's match when only its own DirtySDK link to the relay died. | code address inside a function (inferred from address) | online/observer.cpp |
| `83211020` |  | 2-player comm link-down (Versus/HUT): stock posts type-6 drops for slots 0 and 1 (0x83210FF4-0x83211020), which would end the observer's match when only its own DirtySDK link to the relay died. | code address inside a function (inferred from address) | online/observer.cpp |
| `83217174` |  | CreatedPlayer apply (EASHL club setup): reads gd+0xA4 once, at 0x83217174. | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `8330CA20` |  | 0x8330CA20 is the presentation skip check sub_8330C9B0 (a1 finding 9); | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `833D8F8C` |  | sub_833D8DF0 (big hits, shooter vs goalie) | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `8340A878` |  | AI0 sets jm's FE-job flag through jm vfn 0x2C(1) (sub_82E54AC0, call at 0x8340A878). | code address inside a function (inferred from address) | sim_sync_jobs.cpp |
| `8340A8B0` |  | The milestone driver (AI0, 0x8340A8B0); on R it runs the restore. | code address inside a function (inferred from address) | online/observer_join.cpp |
| `8340A978` |  | The SITCOM driver (AI0, 0x8340A978). | code address inside a function (inferred from address) | online/observer_join.cpp |
| `8341C974` |  | The restore keeps the archive's gameplay LCG (AD+0xAC) only with the online byte set (0x8341C974); without it the copy reseeds from its own main RNG and differs from R on. | code address inside a function (inferred from address) | online/observer_join.cpp |
| `834264A8` |  | Capture point: the restore sub_83426430(mgr) calls sub_8341C8C8(mgr, archive) at 0x834264A8, after its archive swap, so r4 there is exactly the archive about to be read. | code address inside a function (inferred from address) | online/c1_capture.cpp |
| `834264AC` | kRestoreCallReturn | sub_83426430's call of sub_8341C8C8 | code address inside a function (inferred from address) | online/c1_capture.cpp |
| `83466964` |  | return address (lr) tested in camera_probe.cpp | code address inside a function (inferred from address) | camera_probe.cpp |
| `83466994` |  | return address (lr) tested in camera_probe.cpp | code address inside a function (inferred from address) | camera_probe.cpp |
| `834669C4` |  | return address (lr) tested in camera_probe.cpp | code address inside a function (inferred from address) | camera_probe.cpp |
| `83477DFC` |  | sub_83477BA8 | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `83478460` |  | sub_83478358 | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `8347863C` |  | sub_834784D8 | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `834D2AB8` |  | UIN (sub_8351C178) skips all human input on A ticks where NHLCameras vfn 0x280 (sub_83462E58: cut-in id +0x1A0 != 0 and cut-in camera +0x14 != null) is true, and the B-tick ScriptsManager (0x834D2AB8) reads it too. | code address inside a function (inferred from address) | sim_camera_gate.cpp |
| `83522FEC` |  | sub_83522198(player, ...): a human player's input update; its Y check is the call to sub_8330EAB0(input, 30, 2) returning to 0x83522FEC, with the player in r28. | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `83596B30` |  | sub_83596948 | code address inside a function (inferred from address) | online/fight_rules.cpp |
| `8360C2C4` | kTickGeneratorReturn | The offline tick generator sub_8360C2A0 counts due ticks from this same stopwatch; fed the tick clock it would never see a tick fall due. | code address inside a function (inferred from address) | det_clock.cpp |
| `8360D5CC` |  | Kept remote, player 12's controllers never use the local controller blocks 0-7 (0x8360D5CC), get no local-controller setup in setup state 7 (sub_83212A88), fire no local stoppage-skip actions (sub_83514A18, ... | code address inside a function (inferred from address) | online/observer_alias.cpp |
| `8365FDC8` | kLabelDraw | Only that call (return address 0x8365FDC8) is restyled: the tint's RGB is replaced, its alpha (the indicator's fade) is kept. | code address inside a function (inferred from address) | name_tag_hooks.cpp |
| `8365FDF4` | kLabelBind | Glow: the label routine sets constants (sub_836589C8), binds the texture, applies the pass (sub_82E302D0) and draws (sub_82E2CE90). For a label with a glow color, the draw hook first replays constants | code address inside a function (inferred from address) | name_tag_hooks.cpp |
| `8365FE08` | kLabelApply | Glow: the label routine sets constants (sub_836589C8), binds the texture, applies the pass (sub_82E302D0) and draws (sub_82E2CE90). For a label with a glow color, the draw hook first replays constants | code address inside a function (inferred from address) | name_tag_hooks.cpp |
| `8365FE18` | kLabelSubmit | Glow: the label routine sets constants (sub_836589C8), binds the texture, applies the pass (sub_82E302D0) and draws (sub_82E2CE90). For a label with a glow color, the draw hook first replays constants | code address inside a function (inferred from address) | name_tag_hooks.cpp |
| `83918BF1` |  | Only the checker copy (the player slot in the byte at 0x83918BF1: the host) stores and compares them: sub_83141D38 -> sub_831417E0(manager) -> sub_83210890 -> sub_8320E8C0(ring, count, list), each player's record ... | guest data / global (inferred from address) | online/sync_vote.cpp |
| `8398CD6C` |  | The clean seam is the guest-only entry point XamInputGetState: the recomp dispatch table maps guest address 0x8398CD6C -> __imp__XamInputGetState, so defining that symbol here overrides the SDK's. | guest data / global (inferred from address) | input_block.cpp |
| `839ACBC8` |  | 0x83A968C8 the key views name it by ("GPEN", "CLBRULE") 0x839ACBC8 its game attribute ("Penalties", "ClubRules": what the Blaze game carries; one copy per source file that includes the table, kAttributeTables, and ... | guest data / global (inferred from address) | online/session_settings.cpp |
| `839C99B0` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `839CEC40` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A015C0` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A0DA90` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A142D8` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A14D82` |  | ...ums (sub_82B5FDF8, sub_82B5FEB0), the days left (sub_82B58148), the cap (u32 0x83A15328 + 4, used when byte 0x83A14D82 is set; else 1,000,000,000).... | guest data / global (inferred from address) | online/gmc_trace.cpp |
| `83A15328` |  | ...5F478 -> +8, +28), two salary sums (sub_82B5FDF8, sub_82B5FEB0), the days left (sub_82B58148), the cap (u32 0x83A15328 + 4, used when byte 0x83A14D82 is set; else 1,000,000,000).... | guest data / global (inferred from address) | online/gmc_trace.cpp |
| `83A34040` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A367E8` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A5EDA8` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A63610` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A75400` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A79778` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A7DC80` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A7FFB8` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A90F98` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A968C8` | kKeys | 0x83A968C8 the key views name it by ("GPEN", "CLBRULE") 0x839ACBC8 its game attribute ("Penalties", "ClubRules": what the Blaze game carries; one copy per source file that includes the table, kAttributeTables, and ... | guest data / global (inferred from address) | online/session_settings.cpp |
| `83A97868` |  | ...r source file that includes the table, kAttributeTables, and sub_831ECC80 names the setting from the one at 0x83A97868) 0x82179FC0 the row's text key, 0x8217A030 its help text key, 0x82179F50 its default Every ... | guest data / global (inferred from address) | online/session_settings.cpp |
| `83AA2068` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83AA5B20` |  | SitcomData 0x83C1D220 +0, u32, index into the table at 0x83AA5B20 where 4 is GAME_ON (entered at the puck drop by sub_83323B10, left at a whistle by sub_83326280). | guest data / global (inferred from address) | sim_pass.h |
| `83AC5F60` | kGameModeFlags | +0x10: online (the restore keeps the LCG) | guest data / global (inferred from address) | online/observer_join.cpp |
| `83AE83B4` | kSyncRecording | u32 -> byte: sync recording on | guest data / global (inferred from address) | online/observer_join.cpp |
| `83B1E190` | kIceSlotIndex | An ad's id is the presentation's u16 at look + 2 * (index + 2), index = s32 0x83B1E190[slot] (-1: id 0, the blank ad). | guest data / global (inferred from address) | online/three_on_three.cpp |
| `83B3A88C` |  | Seeded by sub_82775F68(seed) from sub_828B0720 with a system-time word; drawn by sub_82775F58 -> sub_82775E30 (36 call sites). | guest data / global (inferred from address) | netplay.cpp, sim_rng.cpp |
| `83B3AA10` |  | ...through a VIRTUAL dispatch from the per-block driver sub_8276AC70: it calls vtable[0] of the singleton at *(0x83B3AA10) (matching the address the code below reads; re-verify via disasm if this probe is ever ... | guest data / global (inferred from address) | shared/media/vp6_hooks.cpp |
| `83B4B028` |  | The Trace opcode (sub_82486E28, slot 0x26 of the interpreter's table at 0x83B4B028) prints through the callback at 0x83D95448+24 with "AptTrace: %s"; retail points it at sub_833FBEA0, the shared empty stub (also ... | guest data / global (inferred from address) | shared/frontend/apt_trace.cpp |
| `83B5CFD8` | kUniformList | ION_Uniform.GetIDs's list | guest data / global (inferred from address) | online/client/hut/uniforms.cpp |
| `83B6DD00` | kCameras, kDirector | u32: NHLCameras | guest data / global (inferred from address) | camera_director_lock.cpp, camera_probe.cpp, online/observer_camera.cpp |
| `83B6DD60` |  | Readers: the method at +40 of the setup object at u32[0x83B6DD60] (sub_831408C0: +9), behind ION_GameSetup.IsClubRulesEnabled (sub_832EFF40, by the game setup service's sub_82AB7AE0) and called straight by ... | guest data / global (inferred from address) | online/match_rules.cpp |
| `83B6DDD8` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83B75184` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83B7AA10` |  | ...ode below reads; re-verify via disasm if this probe is ever revived - an earlier draft of this comment read 0x83B7AA10).... | guest data / global (inferred from address) | shared/media/vp6_hooks.cpp |
| `83BC7290` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83BC7294` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83BC7410` | kMagnum | u32: MagnumManager (+0, +4: the two blobs) | guest data / global (inferred from address) | online/observer.cpp |
| `83BC8564` | kOwnerPointer | The pros (positions 0..5) are the owner's (0x83BC8564 -> owner) records above; each pool is the category's total and the XP spent is kept apart (+580...), so setting the totals to kPoolXp first gives every position ... | guest data / global (inferred from address) | pro_unlocks.cpp |
| `83BCE5B0` |  | Still on wall time (open A5 items 3 and 11): the FE's own stopwatches 0x83BCE5B0 (the FE pump the scripts' render handshake runs) and 0x83BCE740 (Apt), and the handshake's Sleep(1) wait on the render thread. | guest data / global (inferred from address) | det_clock.cpp |
| `83BCE740` |  | Still on wall time (open A5 items 3 and 11): the FE's own stopwatches 0x83BCE5B0 (the FE pump the scripts' render handshake runs) and 0x83BCE740 (Apt), and the handshake's Sleep(1) wait on the render thread. | guest data / global (inferred from address) | det_clock.cpp |
| `83BD7188` | kRosterSetup | what sub_82A14F40 sets up (sub_82BB6F98) | guest data / global (inferred from address) | shared/rosters/guest_roster.cpp |
| `83BD72A0` | kRosterManager | made by sub_82A171A8 | guest data / global (inferred from address) | shared/rosters/guest_roster.cpp |
| `83BD8338` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83BD8464` |  | ...ratings) and the rating weights of the player's position and style (sub_82A66610 sums the table at +212 of *0x83BD8464, sub_82A66948 makes it 0..63, value - 36).... | guest data / global (inferred from address) | online/gmc_fixes.cpp, score_probe.cpp |
| `83BD9784` |  | sub_82A731E0(r3 = kind): the front end makes its "series" (the teams and competitions its menus list, *0x83BD9784) when a mode opens; | guest data / global (inferred from address) | online/gmc32.cpp |
| `83BDC000` | kCalendar | the league calendar (sub_82AF8BF0) | guest data / global (inferred from address) | online/gmc_fixes.cpp |
| `83BDC29D` |  | (unknown) address read/tested in gmc_trace.cpp | guest data / global (inferred from address) | online/gmc_trace.cpp |
| `83BDC7C4` |  | global pointer scanned by score_probe.cpp (NHL_SCORE_PROBE) | guest data / global (inferred from address) | score_probe.cpp |
| `83BF91A0` | kJobManager | NhlJobManager* | guest data / global (inferred from address) | sim_sync_jobs.cpp |
| `83BF91A4` |  | jm vfn 0x2C(on): the FE-update job flag 0x83BF91A4. | guest data / global (inferred from address) | sim_sync_jobs.cpp |
| `83BF9230` |  | The ms stopwatch (0x83BF9230) stays on real time: frozen between ticks it would stall the 16 ms receive pump and the FE pause/quit timeouts. | guest data / global (inferred from address) | det_clock.cpp |
| `83BF9248` | kNsStopwatch | The ns stopwatch (0x83BF9248) feeds the ScriptsManager timeline, the FE watchdog, two camera hold timers and srand(-1). | guest data / global (inferred from address) | det_clock.cpp |
| `83BFA1BC` | kHub | (unknown) | guest data / global (inferred from address) | chat_hooks.cpp |
| `83BFDB70` |  | 0 when two checks pass (sub_8297CAE8 / sub_8297CAF8), else rand() % 100 < a config value (+1000 of the object behind vtable +488 of *0x83BFDB70). | guest data / global (inferred from address) | online/hut_goalie.cpp |
| `83BFE998` | kCurrentGame | u32: +0x2C sub-state | guest data / global (inferred from address) | online/observer_join.cpp, online/probe.cpp, sim_pass.h ... |
| `83BFE99C` | kGame, kGameData | u32: gd | guest data / global (inferred from address) | online/c1_capture.cpp, online/lobby_positions.cpp, online/observer.cpp ... |
| `83C17054` | kOcuq | u32: the OCUQ | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer_feed.cpp |
| `83C172E0` | kSetupClubRules | u32: OSDK_gameMode (1 Versus, 6 HUT; 0x83C172E0 + 4) | guest data / global (inferred from address) | online/match_rules.cpp, online/observer_versus.cpp |
| `83C172E4` | kGameMode | u32: OSDK_gameMode (1 Versus, 6 HUT; 0x83C172E0 + 4) | guest data / global (inferred from address) | online/observer_versus.cpp |
| `83C175CC` | kFacade | u32: the 'OnlineGame' facade | guest data / global (inferred from address) | online/observer_feed.cpp |
| `83C18DF0` |  | The advance's "all went well" flag (byte 0x83C18DF0): set by sub_831599A8, cleared by sub_831596C8 / sub_8316EA08 (any failure); and its last steps, the GM data (sub_83134520) and the states (sub_83114688). | guest data / global (inferred from address) | online/gmc_trace.cpp |
| `83C19FD8` | kSyncCounterBase | u32 -> +0x3C0C, +0x3C0D | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer_join.cpp |
| `83C19FDC` | kOsdk | u32: 'osdk' receiver (+0x14 router) | guest data / global (inferred from address) | online/observer.cpp |
| `83C1A944` |  | attribute table of the online game settings (kAttributeTables, session_settings.cpp) | guest data / global (inferred from address) | online/session_settings.cpp |
| `83C1AB7C` |  | Right before the session is made, as when its settings were listed. | guest data / global (inferred from address) | online/session_settings.cpp |
| `83C1C728` |  | The game's own value, as the native reads it (setup service u32[0x83C1C728], method +104). | guest data / global (inferred from address) | online/three_on_three.cpp |
| `83C1D120` | kGameStats | ...(4 B), +0x1B4 (4 B), all read as integers by the clock getters (sub_83475E08); then GameStats, both teams (*0x83C1D120, 2 x 0x754 B: the per-team game stats, read and written as int16 by the accessors at ... | guest data / global (inferred from address) | online/probe_digest.cpp |
| `83C1D220` | kSitcom | +0 state, +0x1C age | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer.cpp, online/observer_join.cpp ... |
| `83C1D26C` | kTeamSides | the team: +424 its 7 on-ice slots | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer_join.cpp, overtime.cpp |
| `83C1D274` | kPuck | u32: the tPuck | guest data / global (inferred from address) | online/desync_trace.cpp, online/probe_digest.cpp, online/rink_feed.cpp |
| `83C1D278` |  | (unknown) | guest data / global (inferred from address) | overtime.cpp |
| `83C1D318` | kObjects | u32[40]: the other objects | guest data / global (inferred from address) | online/desync_trace.cpp, online/probe_digest.cpp, online/rink_feed.cpp |
| `83C1E89C` | kG | u32: +0x174 the milestone manager, +0x17C the ScriptsManager, +0x1A8 the AI manager | guest data / global (inferred from address) | online/observer_join.cpp, shared/gameplay/hybrid_icing.h |
| `83C60F00` | kTakeByte | a take pending at R | guest data / global (inferred from address) | online/observer_join.cpp |
| `83C716D4` | kFightMachine | u32 -> 16 bytes | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer_join.cpp |
| `83C85EE0` | kRules | Icing state, shooting team +0x3C and phase +0x3D | guest data | shared/gameplay/hybrid_icing.h |
| `83C87508` | kAD, kAd, kGameState | game state ("AD") | guest data / global (inferred from address) | camera_probe.cpp, dev_bench_seed.cpp, online/observer_join.cpp ... |
| `83C875B4` |  | AD 0x83C87508: +0xA8 tick (4 B), +0xAC gameplay seed 0x83C875B4 (4 B), +0x1AA clock (2 B), +0x1AC (2 B, the short in the sync value), +0x1B0 period (4 B), +0x1B4 (4 B), all read as integers by the clock getters ... | guest data / global (inferred from address) | online/probe_digest.cpp |
| `83C876B4` | kShort | i16 added into the state | guest data / global (inferred from address) | online/desync_trace.cpp |
| `83C9152C` | kCameraState | pointer to the camera state | guest data / global (inferred from address) | camera_director_lock.cpp, camera_probe.cpp, online/observer_camera.cpp ... |
| `83C97D40` | kGoalLine | Distance from centre ice to the goal line in metres | guest data | shared/gameplay/hybrid_icing.h |
| `83C988F0` |  | ... and 10 / 11 in some cases) unless the engine's gNeverCallGameMisconducts tunable (byte +29 of the tweak at 0x83C988F0) is set.... | guest data / global (inferred from address) | online/match_rules.cpp |
| `83D095D8` | kPlayableHeightFeet | Puck pickup height in feet | guest data | shared/gameplay/hybrid_icing.h |
| `83D18BE8` | kInputSystem, kNis | u32: NHLInputSystem | guest data / global (inferred from address) | online/c1.h, online/c1_capture.cpp, online/observer_alias.cpp ... |
| `83D18BEC` | kNhlLocal | u32: NhlLocal (+0x1C4 + 8 x slot: own-flag valid byte) | guest data / global (inferred from address) | online/observer.cpp |
| `83D18BF1` | kLocalSlot | u8 | guest data / global (inferred from address) | online/c1_capture.cpp, online/observer.cpp, online/observer_alias.cpp |
| `83D1F7E0` |  | Live render player array, 40 entries of 76 bytes | guest data | womens_commentary.cpp |
| `83D93714` | kAptFalse | the Apt value false | guest data / global (inferred from address) | language.cpp |
| `83D93B08` |  | ...0) and, once its XLSP lookup is done, adds a DirtySock remap {any address -> the site's address} (table at *0x83D93B08 + 8, applied by SocketConnect sub_82587210 / sub_825860E0 before the connect).... | guest data / global (inferred from address) | online/client/gm-connected/league_transport.cpp |
| `83D94190` | kGameSetup | ION_GameSetup's service | guest data / global (inferred from address) | online/client/hut/uniforms.cpp |
| `83D942E8` | kUniformService | ION_Uniform's | guest data / global (inferred from address) | online/client/hut/uniforms.cpp |
| `83D9447C` | kPlatform | ION_Platform's language service | guest data / global (inferred from address) | language.cpp |
| `83D945B4` |  | One step of the ION script runtime: the FE pump (sub_82996650) calls vfn +8 of the object at 0x83D945B4 once per 33,333 us due (0x82996840); that slot is this function. | guest data / global (inferred from address) | menu_probe.cpp |
| `83D945EC` | kFramework | u32: the MemoryFramework G | guest data / global (inferred from address) | heap_guard.cpp |
| `83D953D8` | kAptTop | the Apt natives' argument stack: top index | guest data / global (inferred from address) | language.cpp, online/client/hut/uniforms.cpp |
| `83D953E0` | kAptArgs | ... and its values | guest data / global (inferred from address) | language.cpp, online/client/hut/uniforms.cpp |
| `83D95448` |  | ...ce opcode (sub_82486E28, slot 0x26 of the interpreter's table at 0x83B4B028) prints through the callback at 0x83D95448+24 with "AptTrace: %s"; retail points it at sub_833FBEA0, the shared empty stub (also the ... | guest data / global (inferred from address) | shared/frontend/apt_trace.cpp |
| `83EA0000` |  | Guest image occupies [0x82000000, 0x83EA0000) (base + 0x1EA0000), plus a 0x92... mirror at +0x10000000. | guest data / global (inferred from address) | anim_decode.cpp |
| `84000000` |  | Committed pages of the image (0x82000000-0x84000000), whose data section holds the game's globals. | not a guest address | audio_probe.cpp, score_probe.cpp |
| `883126E9` |  | part of a hash constant table in netplay.cpp (not an address) | not a guest address | netplay.cpp |
| `887A0005` |  | (unknown) | not a guest address | shared/renderer/core/nhl_command_processor.cpp |
| `887A0006` |  | (unknown) | not a guest address | shared/renderer/core/nhl_command_processor.cpp |
| `887A0007` |  | ...COND D3D12 device + swapchain in the same process triggers a GPU device reset (TDR, DXGI_ERROR_DEVICE_RESET 0x887A0007) on this driver - verified live.... | not a guest address | gpu/plume_present.cpp |
| `887A0008` |  | (unknown) | not a guest address | shared/renderer/core/nhl_command_processor.cpp |
| `89525734` |  | (unknown) | not a guest address | branding_assets.cpp |
