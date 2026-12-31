# Renderer, in-game overlays and GPU hooks (`shared/renderer/`, `shared/gpu/`)

This area is everything RinkSide adds on the host side of the GPU: the Vulkan and D3D12 command-processor
subclasses that sit on top of the ReXGlue SDK's guest-GPU front end, the present back-pressure, the
persisted graphics settings file, and every ImGui overlay drawn over the game (the F1 menu, the chat box, the
rating card, lobby pictures, the FPS counter, invite prompts). It also holds `shared/gpu/`: guest D3D9 hooks, the
Xenos-to-SPIR-V translator port and the plume "high-cut" experiments. The shipping path is
`NhlVkCommandProcessor` (Vulkan, host render targets) plus the ImGui dialogs; the D3D12 "beta/high-cut" code and
the plume code are env-gated experiments that do nothing unless a variable is set.
Related docs: [architecture.md](architecture.md), [build-and-sdk.md](build-and-sdk.md),
[re/hooking-guide.md](re/hooking-guide.md), [online/spectating.md](online/spectating.md),
[servers/matchserver.md](servers/matchserver.md), [existing-docs-map.md](existing-docs-map.md).

## Referee announcements

The [offline announcement](game/referee-announcements.md) uses the native official’s skinning rows during the original penalty cut-in and the new announcement after the player reaction. With four officials enabled, the renderer bypasses crew replacement for those frames and keeps the mesh cache for the replay.

## Four on-ice officials

Vulkan and Mac Metal games can show two referees and two linesmen, including in online games and direct netplay. This is off by default, which keeps the original referee. Turn on **F1 → Graphics → Performance → Four officials** on PC or **F1 → Four officials** in the [Mac Performance panel](macos.md#in-game-performance). Each client saves its own choice in `nhl_enhancements.ini` (`four_officials`). The game still runs its original officiating logic. No crew state or setting is sent to peers. [Arcade Threes](online/eashl-3v3.md#arcade-threes) always shows one referee. Both renderers call `perf::ShowFourOfficials()` without changing the saved setting.

The renderer applies changes between frames. Turning the crew off clears the cached meshes and local replay history. When enabled, the crew appears once the game draws the required referee meshes. A recording made entirely with the option off has no saved four-official poses.

- `shared/renderer/core/officials.h` assigns the regulation openers to a referee facing the penalty boxes (−X), with the second referee in front of the boxes. Linesmen drop the rest. Every centre draw uses the rendered hip position to put the official on the bench side facing the penalty boxes, including after a goal and in overtime. The first broadcast angle rotates the native referee and held puck before gameplay uniforms are cached. An end-zone draw assigns the near wall to the dropping linesman and the opposite side to the low referee and high linesman. After an end-zone draw, the dropper backs to the near wall before heading up ice. Each linesman waits just inside his end and steps to the neutral side when the puck enters.
- The crew is visual. Calls, collisions and puck physics stay with the game. The renderer reads the zone and team warning bytes written by `834877D8` at `83C952C8 + team` and `83C85EE0 + 112 + team`. Team +196 gives attack direction (`834020C8`). An active in-zone warning raises the linesman’s arm even if the puck left and re-entered between rendered frames. Clearing a delay lowers the arm without a washout. A washout requires the linesman to see a fresh, clean crossing from outside the zone. The dropper must also return to his line. Disabled offsides suppress both signals. Both referees signal during live play while the game's pending penalty count (penalty box +2168) is nonzero.
- On a penalty whistle the nearer referee skates toward the announcement spot, facing the scorer’s table as he stops. The renderer keeps all four crew members on the ice and applies the game’s infraction-specific upper-body motion only to the reporting referee. His hips and skates follow his own path. If the original actor disappears, he holds the last valid gesture or raises his arm if no gesture was captured. The game still picks the camera and handles puck releases. A newly occupied box slot catches immediate calls that skip the delayed signal.
- Shootouts (game state `0x83C87508 + 432` equals `0xFF`) and penalty shots (byte +440 set) have their own formation, including during the faceoff setup phase. These are the two attempt conditions in `83403848`, excluding the `0xEE` warm-up. One referee watches each goal line and the linesmen stand by opposite boards near centre. Only their heads follow the puck. The next regular draw restores ordinary coverage.
- During live play referees follow the boards and round the corner to reach or leave the goal line. The high station is 11.55 m from the centre axis. Between the corners, steering and late collision corrections keep the ref at least 10.2 m out once he reaches that lane. The opening dropper skates out from the dot at normal speed. A referee blocked on his way up the wall can hop and tuck his skates even when the puck is far away. Linesmen work at |x| = 12.15 m and hop onto the boards for an approaching skater on a collision course. At the top of the hop they sit 0.18 m farther back than a referee and pull their blades another 0.11 m underneath them. On either hop the official turns into the rink and sits on the dasher with bent knees and skates on the ice side of the boards. He waits for following traffic before landing. After an end-zone whistle the linesmen approach opposite sides of the crease. Each one tracks the nearest group on his side, favours opposing skaters and moves between them if there is room. After a goal, the high linesman returns to centre for the next draw. The low linesman follows the players on either side at a slower pace. Officials have no effect on player physics.
- The referees bracket the skaters, excluding goalies. The low referee uses the [golden triangle](https://southeastrefs.org/library/BasicManual.pdf#page=23) for end-zone coverage. He works between the faceoff dot’s goal-line extension, the net and a short escape along the boards. He waits for the last skater to clear before following the puck out.
- If a player closes from the net side, the referee skates up his own wall. He can hop when traffic comes within 1.6 m and he is within 0.5 m of the boards. If braking opens a gap as he approaches the wall, he remembers the obstruction for up to one second and checks for nearby traffic again at takeoff. When both routes are crowded he stays on his own side. A corner puck alone never starts a switch.
- The low referee considers going behind the net only after a skater crowds the wall side for more than 0.15 seconds. He checks the approach, the back of the net and the far exit against skater and puck positions and predicted movement. He stays at least 29.1 m from centre ice when passing between the posts behind the goal. If the lane closes, he brakes and returns to the original side. Clearing the far post changes only the low referee’s assignment. The high referee and both linesmen stay on their walls. Both referees can temporarily be on the same side until the next faceoff or another clear escape behind a net. A two-second pause after a crossing or retreat prevents an immediate retry. A new faceoff resets the assignments.
- The existing goal hook (`sub_83408820`) increments `scorer_banner::GoalSequence()` for the renderer. The referee on the scoring end approaches the near post along the goal line and lifts his bent arm before extending it down toward the net. Replay stores the elbow bend separately so the arm can relax without repeating the windup. After the gesture he peels away from the crease and reports to the scorer’s table on the penalty-box side of centre ice.
- The game can enter live play while the puck is still on the dot. The other officials hold their starting stations through the release, with a one-second limit on a tied draw. Each moving official then plays the original referee’s full-body motion with an independent playhead, including hip, knee and blade rotations. Strides advance with distance and blend between forward and backward motion. The live game pose can take over when its direction and pace match.
- Complete forward and backward strides use 14–30 frames of native skinning matrices at 30 Hz. A local Mac test build can preload both directions by setting `NHL_OFFICIALS_STRIDES` to a folder containing `official-forward-v1.bin` and `official-backward-v1.bin` when running `tools/build/macos/package.sh`. These are private captures from the local game. Keep them out of source control and release packages. The Mac wrapper checks `Contents/Resources/officials` first. Both renderers also look in the working directory's `cache` folder. Each frame contains the 128 pelvis-relative joint transforms in host byte order (four vectors of three floats per bone). Keep unused padding rows 122–127 neutral when removing rink translation. Check lengths, finite transforms, hip height and alternating skate leads before use.
- Without a cached stride for a direction, live play reads the original referee’s pose each rendered frame, including any glides. A valid pose can be used even if the game dropped the actor’s position pointer. A full stride captured with both hands down can then play independently, fade in over eight ticks and be saved in the local cache for later starts. Replay uses a single pose per recorded tick and only plays a newly captured stride after its capture time. A sideways glide keeps the current direction until forward or backward speed exceeds 0.6 m/s.
- Raised arms, washouts and goal points blend into the upper body while the hips, legs and skates follow the native stride. During a hand call the last clean upper body follows the moving pelvis, so other officials do not copy the original referee’s gesture. If the first available pose already has a raised hand, the legs can play immediately under a neutral upper body or a crew signal. The renderer rejects sudden hip height jumps and fades out the last clean sample when the source disappears. Without a usable source or recorded loop it holds a stopped stance. Referee delayed penalties and linesman delayed offsides use the same raised-arm pose. The clavicle pivots at the sternum. The arm straightens at the elbow as the upper sleeve, forearm and hand pitch forward together at the shoulder. Their roll offsets stay fixed throughout the lift so the cuff and palm do not spin. Shoulder, elbow and wrist pivots are shared across the skin rows. The dropper uses the original puck release animation.
- `shared/renderer/core/puck_shadow.h` tints only the six-index puck shadow in Arcade Threes. Metal, Metal 4 and Vulkan temporarily replace the RGBA components of pixel constant 44 (`shadowColour` in `puck.fxo`) for the shadow vertex shader `d47e58069bc07b98`. Scale the native alpha by 1.65, capped at 1, keeping the texture fade and depth test. Restore all four components immediately after the draw. The host callback is independent of the four-official preference. Regular pucks use the original material.
- `shared/renderer/core/officials_vk.inl` reads the puck, skater and official trajectories on the Vulkan or Metal command thread. Each new recorded frame saves the formation in a 4096-entry ring. During play, whistles and replay, the two decoded replay keys (bucket and index at 0x83BE37A4 and 0x83BE37B0) and the fraction at 0x83BE3778 interpolate the crew on the skaters' timeline. Even when paused, the decoder can briefly publish unrelated keys while seeking. The renderer holds the previous formation until both keys are consecutive and the fraction is valid. A jump larger than eight ticks requires a second reading near the destination. A missing replay key or a temporary drop in the recording head keeps the last formation on screen. A second ring stores a skating pose or a tagged reporting pose per tick for 1024 ticks (6 MiB). The renderer keeps those poses separate and skips interpolation across changes in reporter or shot mode. Playback samples the two surrounding poses or falls back to the stride loops. This keeps skating independent of the original actor’s visibility. The render palette updates every frame. There is no extra replay file.
- Vertex texture 16 holds 384 by 160 texels. Constant 248 selects rows 120–122 for the official. The renderer keeps gameplay and close-up meshes separate by shader, including each mesh’s primitive type and skin constants. The 240-index rink mesh with shader `20eeb84c09ffe162` starts each high-detail opaque pass. It draws the crew with the current camera and private palette even when a tight zoom culls every player. If the skater pass uses a different view-projection matrix, it draws the crew for that camera too. Visibility is evaluated per view. Save and restore the strip restart index along with the mesh or strips connect across the rink. Replays keep the captured materials fixed. The officials share the game's model and number. The linesman texture continues the stripes over the armbands on both the gameplay and replay jerseys. Mesh bindings and shader IDs are game-specific.
- Run `tools/e2e/bench_playnow.ps1 -CpuVsCpu -Seconds 39 -Shots 5 -Tag crew-test` with the usual game, build and profile paths. The crew is off by default, so add `NHL_FOUR_OFFICIALS=1` to `-Env` here and in the checks below, unless they set it or `NHL_PERF_HIDE`. Compare with `NHL_FOUR_OFFICIALS=0`. With `NHL_OFFICIALS_TRACE=1` the log gives live keys, displayed keys, interpolation fraction, dropper (0–1 referees, 2–3 linesmen), longitudinal positions in metres, return route and arm weights. Look for `[officials-ready]` for each preloaded direction or `[officials-stride]` for a newly captured direction. After a puck drop, `[officials-feet]` logs original and rendered ankle heights for the first 180 ticks. Compare `source` and `blades` while the original stands still. A fast-moving official with a loaded stride should alternate pushes independently of the original. In the seed 1 CPU matchup with no test events, watch the end-zone draw after the first goalie cover. The dropper should reach `|x| > 11.25` before heading up the boards and show no washout on the return. In Instant Replay check both sleeves on the blue lines and the full jersey at the dot. Use `NHL_TEST_EVENTS=215:goal:home` in the seed 1 matchup to check the goal-line point and replay. Expect `point=1.00/0.00` for the negative end. When the arm lowers, `refX` and `refs` should approach −11.55 and 0 for that referee. In `lineX` and `lines`, one linesman should settle at (0.9, 0) while the other follows players near the net. `perch` and `lineHop` track hops by referees and linesmen respectively. To exercise a tag-up on the seed 1 ANA/Utah CPU matchup, use `NHL_TEST_EVENTS=165:reentry`. This sends the puck back across the attacking line without touching the offside flags. Check the first linesman's raised arm while `zone=true/false off=true/false`, then the arm lowering with `wave=0.0/0.0` on clearance. Check for a 1.2 s washout on a separate clean entry. For delayed penalties add `NHL_3V3_TEST_LIVE=1,NHL_3V3_TEST_DELAYED=1,NHL_3V3_TEST_PENALTIES=0,NHL_3V3_TEST_GAP=650`. Verify `refsUp=1.0/1.0` during the delay and a `reporting` slot of 0 or 1 at the penalty whistle. It returns to −1 on the next draw. To see the broadcast cut in the seed 1 ANA/Utah game, use `-Env 'NHL_OFFICIALS_TRACE=1,NHL_TEST_EVENTS=102:minor;230:penalty-whistle'` alone. The minor goes through the rules engine so the broadcast can identify the penalized skater. The event calls the game’s penalty whistle only if a delayed penalty is pending. Broadcast shot selection still belongs to the game. Also open Instant Replay from pause, rewind past the first zone entry and watch the opening draw.
- With `NHL_OFFICIALS_TRACE=1`, follow a corner battle using `refs` (depth), `refX` (side) and `perch` (hop). When a skater cuts between the low referee and the goal, check that the low referee clears toward the wall and the high referee holds his side. With pressure on the wall side and space behind the goal, check that the low referee emerges at the far post and the high referee stays on his wall. Follow both officials through a change of possession and check that each rounds the corner at his own end. A late skater blocking the exit should cancel the switch.
- Watch a delayed penalty through the whistle and replay it in Free Roam. Check that the referee who signals stays on his skating path, the other three keep their own poses, and all four remain visible in a wide shot. Pause on the hand signal, change cameras and scrub back through it. Check for a steady torso and uninterrupted jersey and shadow draws.
- In a shootout, watch successive shooters from both teams. Repeat with a penalty shot in regulation. With `NHL_OFFICIALS_TRACE=1`, check for `attempt=true`, refs at (−9, −27.1) and (9, 27.1), and linesmen at (12.15, −1.5) and (−12.15, 1.5). The positions should hold through the rush and its replay. Check for `attempt=false` and a working puck drop on the next regular draw.
- To check replay culling, pause the seed 1 CPU matchup after the first rush, rewind to the opening draw and pan Free Roam to a linesman at the boards. Zoom until the other skaters leave the frame, then scrub both ways and change the angle. For the seed 1 opener, frame the stationary linesman near (−12.15, −8.4) at replay key 285. In the scripted pad, repeat `LT 1150`, `wait 160`, `RT 1150`, `wait 160` four times, then stay paused for eight seconds. Expect an intact unbanded jersey throughout. The trace should stay near keys 180–285 with no one-frame excursion to the scoring end. For the goal test pause the celebration and scrub through the point from the side. The forearm should rise and straighten downward with the palm vertical. The upper arm and forearm rotate about the shoulder and elbow with fixed lengths.
- To check the raised sleeve, run the seed 1 CPU matchup with `-Env 'NHL_OFFICIALS_TRACE=1,NHL_TEST_EVENTS=102:minor;430:penalty-whistle' -Seconds 6 -PauseMenu -LeaveRunning`. Open Instant Replay and zoom toward the referee by the goal line. Step forward and backward through the raise with short trigger taps. Check the shoulder seam, elbow and cuff at rest, at chest height and overhead. The stripes should follow the arm without spiralling and the palm should face inward throughout. Repeat with `NHL_TEST_EVENTS=165:reentry` at the blue line for a delayed offside. Compare the same tick in play and replay. The linesman should have no orange band. Check the side views too. The dark mesh panel faces inward and the outside of the raised sleeve shows stripes.
- For a PWHL uniform check, select Boston Fleet away and Minnesota Frost home, then move the controller to the middle. Compare the previews with live play and the opening faceoff in Instant Replay. Boston wears white with green trim and Minnesota wears purple with white shoulders. The referees have purple bands and the linesmen have uninterrupted stripes. Both keep the league crest.
- To compare gameplay, run the same build twice with the same profile, game root and `-CpuVsCpu -Seed 1 -FpsCap 60 -Seconds 45 -Tag crew-test`. Use `-Env NHL_FOUR_OFFICIALS=0` then `-Env NHL_FOUR_OFFICIALS=1` with no scripted calls. Keep the first digest outside the run folder until the second run completes. Compare both with `python tools/analysis/bench_pair.py <off.csv> <on.csv> --ticks 1350`. Check the reported frame times, hitches and command thread CPU separately from simulation time.
- For a mixed online match, set `NHL_TEST_P1_ENV=NHL_PERF_HIDE=0` and `NHL_TEST_P2_ENV=NHL_PERF_HIDE=128`. Leave `NHL_FOUR_OFFICIALS` unset. Run `tools/e2e/otp_match.ps1 -Versus -ToEnd -PeriodMinutes 1 -Seconds 470 -Budget 680 -Env 'NHL_PROBE=1,NHL_OFFICIALS_TRACE=1'` with the build, game root and a clean test output path. Check for `perf_hide=0x0` and live `[officials]` rows on P1, `perf_hide=0x80` and no crew rows on P2. Each regulation opener on P1 should show `drop=0`. Check `digest_p1_p2.txt` for identical ticks from kickoff and `summary.txt` for both match reports and zero differing or out-of-step sync records.

## Where is ...

| Concept / task | File and symbol |
|---|---|
| Which graphics backend is used, env switches at launch | `shared/app/nhllegacy_app.h` (`OnPreSetup`: `NHL_VK_BACKEND` default-on, `NHL_VK_BACKEND_OFF`), see "Backend selection" below |
| Vulkan graphics system / command processor | `shared/renderer/core/nhl_vk_backend.{h,cpp}`: `NhlVkGraphicsSystem`, `NhlVkCommandProcessor` |
| Per-draw hook (alpha-to-coverage fix, diagnostics) | `NhlVkCommandProcessor::IssueDraw` in `shared/renderer/core/nhl_vk_backend.cpp` |
| Per-present hook (fps/draw stats, pacing, F9 capture) | `NhlVkCommandProcessor::IssueSwap` in `shared/renderer/core/nhl_vk_backend.cpp` |
| Perf numbers shown in the menu | `PublishVkPerf` / `ReadVkPerf` / `VkSwapCount` (`nhl_vk_backend.h`), `ui::PerfSnapshot` (`nhl_overlay.h`) |
| Present back-pressure (game vs screen) | `shared/renderer/core/nhl_present_pacing.h`, impl in `nhl_vk_backend.cpp`: `WaitForPresenter`, `NotePresentedSwap`, `NHL_PRESENT_AHEAD` |
| Legacy D3D12 graphics system / command processor | `shared/renderer/core/nhl_graphics_system.{h,cpp}`, `shared/renderer/core/nhl_command_processor.{h,cpp}`: `NhlD3D12GraphicsSystem`, `NhlD3D12CommandProcessor` |
| Persisted settings file (`nhl_enhancements.ini`) | `shared/renderer/core/nhl_settings.h` (`LoadSettings`, `SaveSetting`, `Load*`/`Save*`) |
| Startup, main menu, online rooms and side selection | `shared/renderer/core/nhl_frontend.inc`, `shared/input/menu_kbm.cpp`, `online/client/lobby/lobby_pictures.cpp` |
| F1 menu (tabs, rows, theming, drag/resize) | `shared/renderer/core/nhl_overlay.{h,cpp}`: `NhlEnhancementsDialog` |
| F1 menu's HUT page (teams, auctions, packs, My Team on the ice) | `shared/renderer/core/nhl_overlay_hut.cpp`, `nhl_overlay_hut_lineup.cpp`; its data and pictures `online/client/hut/hut_site.*`, `hut_pictures.*` ([servers/zamboni-hut.md](servers/zamboni-hut.md)) |
| F1 menu look (palette, toggle, segmented, buttons) | `shared/renderer/core/rinkside_style.h`, namespace `rinkside` |
| FPS / ping corner readout | `NhlEnhancementsDialog::DrawFpsCounter`, `UpdatePresentStats`, `DrawCounterSettings` |
| Game invite prompt / invite picker / in-match card | `DrawInvitePrompt`, `DrawInvitePicker`, `DrawGamePopupList`, `DrawInviteCard` in `nhl_overlay.cpp` |
| Chat box, pop-ups, voice pills, update notice | `shared/renderer/core/nhl_chat_overlay.{h,cpp}`: `NhlChatDialog`, `DrawUpdateNotice` |
| Post-game rating card | `online/client/ui/nhl_rating_card.{h,cpp}`: `NhlRatingCard`, `DrawRankIcon`, `DecodePngResource`; `nhl_rank_card.{h,cpp}`: `DrawRankCard` |
| EASHL scorer banner | `online/client/ui/nhl_scorer_banner.{h,cpp}`: `NhlScorerBanner`; the card `nhl_scorer_card.{h,cpp}`: `DrawScorerCard`; backgrounds `nhl_scorer_backgrounds.{h,cpp}`; state, goal detection and scorer position `online/client/match/scorer_banner.{h,cpp}` |
| Discord pictures beside gamertags, verified badge | `shared/renderer/core/nhl_lobby_pictures.{h,cpp}`: `NhlLobbyPictures`, `DrawPicture`, `DrawPerson`, `DrawVerifiedBadge` |
| Block the game's pad while a menu or chat is open | `shared/renderer/core/nhl_input_gate.h` (`g_block_guest_input`, `g_chat_typing`), consumed in `shared/input/input_block.cpp` (`NhlXamInputGetState`) |
| Engine tunables store interface | `shared/renderer/core/nhl_tunable_store.h` (`ITunableStore`), impl `shared/gameplay/tunable_runtime.h` |
| Color-grade compute shader | `shared/renderer/shaders/nhl_grade.comp`, compiled blob `shared/renderer/shaders/nhl_grade_cs.h` |
| Guest D3D9 resource/present hooks | `shared/gpu/hooks/d3d9_resources.cpp` (compiled), `shared/gpu/hooks/d3d9_tap.cpp` (reference only) |
| Animation decode hooks | `shared/gpu/hooks/anim_capture.cpp` |
| plume Vulkan frame renderer (H-2 / C-5 / C-6) | `shared/gpu/hooks/plume_present.cpp` |
| High-cut draw packet wire format | `shared/gpu/hooks/highcut_draw_packet.h` (`DrawPacketHeader`, `TexturePacketDesc`, `SamplerPacketDesc`, `ResolveMarker`) |
| Xenos microcode to SPIR-V translator | `shared/gpu/spirv/*.cc` (`SpirvShaderTranslator`, `SpirvBuilder`, `SpirvShader`) |
| plume standalone smoke test | `shared/gpu/smoke/` |
| Hotkeys | F1 / F2 / F11 in `NhlEnhancementsDialog` ctor; F6 / F7 in `NhlChatDialog` ctor; see "Hotkeys" below |

## Overview: how the pieces connect

```
guest (recompiled PPC) --PM4--> SDK GPU front end (ring buffer, PM4 parser, register file)
                                   |  IssueDraw / IssueCopy / LoadShader / IssueSwap callbacks
                                   v
   NhlVkCommandProcessor  (shared/renderer/core/nhl_vk_backend.cpp)      <- default, Vulkan
   NhlD3D12CommandProcessor (shared/renderer/core/nhl_command_processor.cpp) <- NHL_VK_BACKEND_OFF fallback + experiments
                                   |
                                   v
                    SDK presenter -> window (Vulkan swapchain)
                                   ^
   ImGui drawer (SDK rex::ui::ImGuiDrawer) draws every rex::ui::ImGuiDialog subclass each present:
   NhlEnhancementsDialog (F1 menu + FPS counter + invite prompts), NhlChatDialog, NhlRatingCard, NhlLobbyPictures
```

* The SDK builds the guest GPU front end. `NhlVkGraphicsSystem::CreateCommandProcessor` (and the D3D12 twin)
  is the single seam that substitutes RinkSide's command processor. Nothing else in the SDK is replaced.
* `shared/app/nhllegacy_app.h` (`NhllegacyApp`) is the glue: `OnPreSetup` picks the backend and applies saved
  settings; `OnConfigureFonts` adds fonts/icons to the ImGui atlas; `OnCreateDialogs` constructs the dialogs.
* The overlays are not part of the game's own rendering: they are ImGui draw lists the SDK renders over the
  already-composed guest image in the presenter. They never touch the simulation.
* The CMake gate: `NHLLEGACY_VULKAN_BACKEND` (CMake option, OFF by default) defines `NHL_HAVE_VULKAN_BACKEND` and
  adds `nhl_vk_backend.cpp`, `nhl_overlay.cpp`, `nhl_chat_overlay.cpp`, `nhl_rating_card.cpp`,
  `nhl_lobby_pictures.cpp` (and `shared/input/input_block.cpp`) to the target. Always compiled (non-VK builds too):
  `nhl_graphics_system.cpp`, `nhl_command_processor.cpp`, all of `shared/gpu/` listed in `CMakeLists.txt`.

### Backend selection (in `shared/app/nhllegacy_app.h`, `OnPreSetup`)

Not in `shared/renderer/` but it decides which of the classes below run.

* When built with `NHL_HAVE_VULKAN_BACKEND` and neither `NHL_VK_BACKEND` nor `NHL_VK_BACKEND_OFF` is set, the app
  sets `NHL_VK_BACKEND=1` itself (Vulkan is the default). `NHL_VK_BACKEND_OFF=1` selects the D3D12 fallback
  (for GPUs without fragment shader interlock, per the code comment).
* Vulkan: `config.graphics = NhlVkGraphicsSystem`. Render-target path from `NHL_VK_RT_PATH` (`fbo` default = host
  render targets, `fsi` = EDRAM emulation with fragment shader interlock); non-`fsi` also enables the SDK cvar
  `execute_unclipped_draw_vs_on_cpu`. Other launch env switches set there: `NHL_CLEAR_PAGE_STATE` (frame-end
  page refresh, off by default), `NHL_VK_PRESENT_IMMEDIATE` (default prefers mailbox present), `NHL_VK_NO_VSYNC`,
  `NHL_VK_NO_READBACK`, `NHL_VK_READBACK_MODE` (`some` default; `full|fast|some`), `NHL_VK_READBACK_MAX_LEN`
  (default 3000000 bytes), `NHL_AUDIO_MAXQFRAMES` (default 16), `NHL_VK_SS`, `NHL_VK_SS_ALLOW_UNSAFE`,
  `NHL_VK_WINDOW=<w>x<h>`, `NHL_VK_FULLSCREEN` (0/1/2), `NHL_VK_MONITOR`, `NHL_VK_SHADOW_FILTER`,
  `NHL_VK_SHADOW_BLUR`. It also sets SDK cvar `guide_button=true` so the Guide/PS button can be read host-side.
* D3D12: `config.graphics = NhlD3D12GraphicsSystem`. `NHL_BETA_D3D12_DEBUG` sets the SDK cvar `d3d12_debug`.
  `NHL_BACKEND=beta` also forces `d3d12_bindless=false`, `d3d12_pipeline_creation_threads=0` (override
  `NHL_BETA_PSO_SYNC=<n>`) and `d3d12_tiled_shared_memory=false` (unless `NHL_BETA_TILED`).
* Both paths: the SDK cvar `vsync` is set true unless `NHL_VK_NO_VSYNC` is set; the saved `vsync` key is applied
  after that. `NHL_LOG_LEVEL=debug|trace` raises SDK log verbosity.
* `OnCreateDialogs` returns early (no overlays) unless `NHL_VK_BACKEND` is set, so **all overlays exist only on
  the Vulkan path**. It also unregisters the SDK's developer binds (`bind_debug_overlay`, `bind_settings`,
  `bind_console`) unless `NHL_DEV_OVERLAYS=1`.

---

## 1. Vulkan backend: `shared/renderer/core/nhl_vk_backend.{h,cpp}`

Purpose: the shipping command processor. A thin subclass of the SDK's `VulkanCommandProcessor` that forwards
every call to the base class and adds measurement, present back-pressure and one rendering fix.

Key types and functions:

| Symbol | What it is |
|---|---|
| `NhlVkGraphicsSystem` | `VulkanGraphicsSystem` subclass; `name()` returns "nhl-vulkan (rexglue ROV + fps tap)"; `CreateCommandProcessor()` makes `NhlVkCommandProcessor`. |
| `NhlVkCommandProcessor` | Inherits the base constructor; overrides `IssueSwap` and `IssueDraw` only. |
| `NhlVkPerfSnapshot` | `fps`, `frame_ms`, `draws_per_frame`, `frames_total`, `valid`. Published once per 1 s window by `IssueSwap` (CP thread), read by the UI thread through the mutex-guarded `PublishVkPerf` / `ReadVkPerf`. |
| `VkSwapCount()` | Lock-free atomic count of guest swaps processed. The overlay compares it between presents to tell a new game frame from a repaint. |
| `WaitForPresenter(swap)`, `NotePresentedSwap(swap)` | Present back-pressure, declared in `nhl_present_pacing.h`, defined here. |

### `IssueDraw` (command-processor thread, per guest draw)

* Counts the draw (`draws_this_frame_`), counts alpha-test / alpha-to-mask / blend draws for logs.
* If `nhl::menu_probe::g_on` (env `NHL_MENU_PROBE`, see `shared/diagnostics/menu_probe.h`): hashes the draw's float shader
  constants, the first 512 bytes of each bound vertex buffer and the layout (index counts, bound textures)
  into `g_probe_consts`, `g_probe_verts`, `g_probe_layout`, and per-draw hashes for "changed draws" (`ProbeHashDraw`).
  Equal hashes on two swaps mean the same image again. Output goes through `nhl::menu_probe::Log`.
* **Alpha-to-coverage fix (on by default).** The SDK's FSI render-target path does not cull on alpha-to-coverage,
  so draws whose only alpha mechanism is alpha-to-mask (the rink net) rendered opaque. For any draw with
  `RB_COLORCONTROL.alpha_to_mask_enable && !alpha_test_enable`, the hook temporarily rewrites the guest registers
  `RB_COLORCONTROL` (low 5 bits set to `0x0C`: alpha test enabled, func Greater, a2m cleared) and the alpha
  reference register `0x210E` (`atoc_ref_`, default 0.5), calls the base `IssueDraw`, then restores all saved
  register values. Opt out: `NHL_VK_NO_ATOC_FIX`; cutoff: `NHL_VK_ATOC_REF`.
  This runs on the CP thread inside the render pipeline, not in the guest simulation: it changes only host drawing.
* Diagnostic experiments (all env, resolved once; whole block skipped unless one is set, `diag_active_`):
  `NHL_VK_DRAWLOG` (per-window texture inventory and draw category logs `[nhl-vk-draw]`), skips
  `NHL_VK_SKIP_DXT3`, `NHL_VK_SKIP_ALPHATEST`, `NHL_VK_SKIP_BLEND`, `NHL_VK_SKIP_ADDR=<hex>`, net-target
  experiments `NHL_VK_NET_SKIP`, `NHL_VK_NET_NOBLEND`, `NHL_VK_NET_REF`, `NHL_VK_NET_FORCE_AT=<ref>`,
  `NHL_VK_NET_ADDR=<hex>` (default `0x191CB000`), and `NHL_VK_DIAG_FILE=<path>` which is re-read about once a
  second and accepts tokens `addr=<hex> dims=<w>x<h> blend alphatest dxt3 noatoc log`.

### `IssueSwap` (command-processor thread, per presented guest frame)

1. Increments the global swap counter (`g_swap_count`) and then calls the base `IssueSwap` (the SDK presents); counting first
   means the UI thread never shows this frame while the count still names the one before (which would leave step 5 waiting).
2. `PollHotkeyCapture()`: with `NHL_HOTKEY_CAPTURE` set, F9 (polled with `GetAsyncKeyState`) toggles
   `BeginTracing`/`EndTracing`, writing a streaming `.xtr` trace to `gpu_trace/scene_NN/` (index continues after
   existing dirs). The `.xtr` is backend-agnostic PM4, replayable with `NHL_REPLAY_XTR` / `NHL_REPLAY_BENCH`.
3. Resets per-frame counters.
4. Menu probe logging (`swap <n> <draws> <changed> <hashes>`) when `menu_probe::g_on`.
5. `WaitForPresenter(swap)`: holds the game until the screen has caught up (see section 2).
6. Frame statistics: the first call only starts the window. After that, per-frame ms goes into
   `window_frame_ms_`; frames of 50 ms or more log `[nhl-vk-hitch]`. Once a second it logs
   `[nhl-vk-fps] fps frame_ms max_ms draws/frame ... p50_ms p99_ms jank cp_cpu_ms` (`jank` = frames over 1.5x the
   median; `cp_cpu_ms` = CP thread CPU time per frame via `GetThreadTimes`), then calls `PublishVkPerf`.
   `NHL_FRAME_CSV=<file>` writes one row per frame (`frame,t_ms,frame_ms,draws`), flushed once a second.

Gotchas:
* The perf snapshot counts guest swaps (before presentation). What reaches the screen is counted separately in the
  overlay (`UpdatePresentStats`). They differ when the window is repainted without a new game frame.
* `nhl_vk_backend.h` still carries "SPIKE Phase A/B" comments; the class is the production backend now.

---

## 2. Present pacing: `shared/renderer/core/nhl_present_pacing.h` (+ impl in `nhl_vk_backend.cpp`)

Problem it solves (from the header): the guest swaps into a 3-image mailbox; nothing tied the game's frame rate to
what was shown, so uncapped play drifted far ahead and on-screen rates decayed (measured about 200 down to 10 fps).

* `NotePresentedSwap(swap)` (UI thread): called from `NhlEnhancementsDialog::UpdatePresentStats` once per present
  that showed a new guest swap. Stores `g_presented_swap`, notifies a condition variable, records the time.
* `WaitForPresenter(swap)` (CP thread, after each guest swap): waits until `swap < presented_swap + ahead`.
  `ahead` = env `NHL_PRESENT_AHEAD`, default and minimum 1 (cannot be turned off; the comment says without it menus
  render thousands of frames per second). Timeout: 50 ms while presents are arriving (a present within the last
  250 ms), otherwise 16 ms (about one 60 Hz frame), so a minimized or hidden window still holds the game to roughly 60.
* Because the overlay's `OnDraw` is what reports progress, **pacing depends on `NhlEnhancementsDialog` being
  registered** (it always is on the Vulkan path, even hidden).

---

## 3. Settings file: `shared/renderer/core/nhl_settings.h`

Header-only helpers in namespace `nhl`. The file is `nhl_enhancements.ini` next to the exe
(`SettingsPath()` uses `rex::filesystem::GetExecutableFolder()`), plain `key=value` lines, no sections.
`LoadSettings()` reads the whole file into a `std::map` (last value wins, strips `\r`); `SaveSetting(key, value)` is a
read-modify-write of the whole file (other keys preserved; keys written back in sorted order), written to
`nhl_enhancements.ini.tmp` and renamed over the ini; it skips the save when the file exists but can't be opened (so a
read during the launcher's write can't drop every other key), and strips line breaks from keys and values. Typed readers:
`LoadInt(key, fallback, lo, hi)` (out of range returns fallback), `LoadBool` (`1` or `true`), `LoadString`,
`LoadDouble`. Every `Load*` re-reads the file (no cache).

Used from: `NhllegacyApp::OnPreSetup` (reads at launch), the overlay (writes on change), `online/client/social/voice.cpp`,
`nhl_chat_overlay.cpp`, and the launcher, which writes the same file
(`launcher/core/src/game_settings.rs`; keys set in `launcher/app/src/app.rs`:
`fps_cap`, `display_mode` + `fullscreen`, `window_width/height`, `supersampling` + `render_1080p`, `ffx_effect`, `anisotropic`, `fxaa`, `voice`).

| Key | Values / default | Applied | Set by | Meaning |
|---|---|---|---|---|
| `supersampling` | 1..2 (cap 2x) | restart (OnPreSetup sets `draw_resolution_scale_x/y`) | F1 Graphics > Image quality | Internal render scale. Capped at 2x because 3x/4x scaled buffers exceed 4 GB `maxStorageBufferRange`. `NHL_VK_SS` overrides. |
| `render_1080p` | bool | restart (OnPreSetup sets SDK cvar `draw_resolution_scale_1_5x` and `half_pixel_offset=false`) | F1 Graphics > Internal render resolution; launchers | 1080p render (1.5x, section 3.1). Wins over `supersampling`, which is saved as 1 with it, so older builds draw 720p. `LoadRenderResolutionIndex`/`SaveRenderResolutionIndex` map 720p/1080p/1440p to both keys. `NHL_VK_SS=1.5` turns it on, any other `NHL_VK_SS` off. |
| `shadow_filter_linear` | bool, default on | live (SDK cvar `shadow_filter_linear`) | Soft shadows | Bilinear filtering of depth/shadow maps. |
| `shadow_softness` | 0..4 | live (SDK cvar) | Developer > Shadows (advanced) | Extra depth-domain blur passes. |
| `anisotropic` | 0..5 (0 off, 1..5 = 1x..16x), default 5 | live (`anisotropic_override`) | Texture filtering | Anisotropic filtering. |
| `fxaa` | bool | restart (`swap_post_effect=fxaa`) | Anti-aliasing | FXAA on the swap. |
| `crowd` | 0 full (default), 1 empty seats, 2 off | live (`nhl::perf::SetCrowdMode`) | Performance > Crowd | Hides crowd draws (section 3.2). `NHL_CROWD` overrides. |
| `perf_hide` | bits, default 0 | live (`nhl::perf::SetHidden`); Coaches marked Restart (cached lists) | Performance > item toggles | Hidden cosmetic items (section 3.2). `NHL_PERF_HIDE` overrides. The officials bit (128) is ignored here. |
| `four_officials` | bool, default off | live (`nhl::perf::SetHidden`) | Performance > Four officials | Two referees and two linesmen. `NHL_FOUR_OFFICIALS` and `NHL_PERF_HIDE` override. |
| `window_width`, `window_height` | 640..7680, 360..4320; default 1920x1080 | live via `set_window_size`; at launch | Render resolution; launcher | Windowed size. The guest renders at 1280x720, 1920x1080 (`render_1080p`) or 2560x1440 (`supersampling=2`) and is scaled to it. `NHL_VK_WINDOW` overrides. |
| `fullscreen` | bool | legacy; written by `SaveDisplayMode` | launcher (with `display_mode`) | Older single flag. |
| `display_mode` | 0 windowed, 1 borderless, 2 fullscreen (exclusive) | live (`set_display_mode`) | Display; F11 | `enum DisplayMode`. Falls back to `fullscreen` if absent. `NHL_VK_FULLSCREEN` overrides. |
| `fullscreen_kind` | 1 or 2 | - | `SaveFullscreenKind` | The kind F11 goes to from windowed. |
| `monitor` | 0..16 (0 = default) | restart | hand-edit / env `NHL_VK_MONITOR` | Display index. No overlay or launcher control. |
| `vsync` | bool | restart (SDK cvar `vsync`) | V-Sync | Overlay writes the cvar live too, but it is marked Restart. |
| `fps_cap` | -1 uncapped (default `kDefaultFpsCap`), 0 game pacing, else fps (max 500) | restart (`nhl::frame_pacing::Configure`) | Frame rate | See `shared/performance/frame_pacing.cpp`. |
| `ffx_effect` | `bilinear` (default) / `cas` / `fsr` / ... | restart | Upscaling (only when SDK has `REX_HAS_FIDELITYFX_SDK`) | Present-time FidelityFX effect. The F1 menu offers `bilinear`, `fsr`, `cas`. |
| `ffx_cas_sharpness`, `ffx_fsr_sharpness` | double | restart | - | Sharpness cvars `present_cas_additional_sharpness`, `present_fsr_sharpness_reduction`. |
| `grade_enable`, `grade_exposure`, `grade_contrast`, `grade_saturation`, `grade_brightness`, `grade_temperature`, `grade_tint`, `grade_tonemap` | bool + doubles; identity defaults 0/1/1/0/0/0/0 | copied to `present_grade_*` cvars at launch only if `grade_enable`; sliders set them live | F1 Developer > Color grade | Color grade compute pass (section 7). With the current SDK build the cvars are not consumed, so this has no visible effect. |
| `discord_presence` | bool, default on | restart | F1 Profile > Show on Discord | Discord Rich Presence ([game/frontend-and-assets.md](game/frontend-and-assets.md) 7.1). `NHL_DISCORD` overrides. |
| `show_fps` | bool, default on | live | Counter FPS; F2 | |
| `show_ping` | bool, default on | live | Counter | Ping line (the server, or the other player in a peer-to-peer match). |
| `hud_corner` | 0 TL, 1 TR (default), 2 BL, 3 BR | live | Counter > Position | `enum HudCorner`. |
| `hud_box` | bool | live | Counter > Background box | |
| `hud_details` | bool | live | Counter > Frame details | Adds slowest ms and the game's own fps/draws. |
| `goal_cards` | bool, default on | live | Goal cards | The card over a player who scores in EASHL (`ShowGoalCards`); this screen only. |
| `menu_theme` | `light` (default) / `dark` / `system` | live | Header theme picker | `enum MenuTheme`. `system` reads Windows' app theme (re-checked every 5 s). |
| `fullscreen_menu` | bool, default off | live | Graphics > Menu > Full-screen menu | Also selects full-screen settings on supported screens. Independent of F11 and display mode. |
| `menu_scale` | 60..160, default 100 | live | Menu size (80/90/100/110/125) | |
| `menu_x`, `menu_y`, `menu_w`, `menu_h` | 0..10000 (1/10000 of screen), -1 = centred/default | live | drag/resize; Position > Reset | Panel centre and size as screen fractions. |
| `chat_theme` | `dark` (default) / `light` / `menu` | live | Chat > Theme | `enum ChatTheme`. |
| `chat_scale` | 60..160, default 100 | live | Chat size | |
| `chat_opacity` | 10..100, default 30 | live | Chat > Background (20/30/50/70/90) | |
| `chat_hidden` | bool | live | F6; Chat > Pop-up messages | Written via `SaveSetting` directly in `nhl_chat_overlay.cpp`. |
| `voice`, `voice_mode`, `voice_ptt_key`, `voice_sensitivity`, `voice_volume`, `voice_mic_volume`, `voice_muted`, `voice_mic_muted`, `voice_input_device` | see `online/client/social/voice.cpp` | live | F1 Voice | Not defined in `nhl_settings.h`; defined in `online/client/social/voice.cpp`, stored in the same file. |

Other files used by this area, next to the exe: `tunables_schema.tsv` (read by the overlay, section 5.6),
`nhl_tunables.json` (override file, handled by `shared/gameplay/tunable_runtime.h`), `stick_list_scan.txt` (dev scan output).

Gotchas:
* Each `Load*` call re-reads and each `Save*` rewrites the whole file; do not call them per frame.
* `SaveFullscreenKind` is written by the app when changing mode (`shared/app/nhllegacy_app.h`), not by the overlay.
* `monitor`, `ffx_*_sharpness` have no overlay or launcher control in the current code (only read; set them by editing the file).

### 3.1 1080p render (1.5x)

The SDK only had integer draw resolution scales (1x = 720p, 2x = 1440p). 1080p is 1.5x, added by
`tools/sdk/rexglue-vk-resolution-scale-1-5x.patch` (Vulkan, both render target paths) and the shaders in
`tools/sdk/shaders-1_5x/` (`setup_sdk.ps1` step 2b copies `generated/*.h` into the SDK).

* Carried as the integer scale 3 with the process-wide flag `rex::graphics::g_draw_resolution_scale_3_2`
  (set from cvar `draw_resolution_scale_1_5x` in `VulkanCommandProcessor::SetupContext`). The 3-bit scale
  fields passed to shaders hold 3; the `*_scaled_3_2` shader variants read it as 3/2. Every C++ guest -> host
  conversion goes through `ScaleAxis` / `StorageAxis` / `ScaleAxisFactor`
  (`include/rex/graphics/util/resolution_scale.h` in the SDK).
* Mapping: a guest boundary G is at host floor(3G/2) (EDRAM tiles 80x16 -> 120x24, resolve rectangles 8 -> 12
  pixels). Host pixel H belongs to guest pixel (2H+1)/3: even guest pixels own one host pixel, odd ones two.
  Viewports are corrected so guest positions land exactly at 1.5x (`Correct3_2ViewportAxis` in `draw.cpp`).
* Resolved data keeps the 2x layout of the scaled resolve buffer: host pixel H of guest pixel g is stored at
  2x position 2g + (H - floor(3g/2)). Horizontally, the second position of an even guest pixel gets a copy;
  vertically, the second row of an even guest row is never written.
* 1x readback (what the guest CPU reads, e.g. the equipment composites of `shared/media/composite_readback.cpp`): the
  SDK's `resolve_downscale` shader is replaced by `tools/sdk/shaders-1_5x/src/resolve_downscale_units.cs.glsl`
  (`resolve_downscale_units_cs.h`). The scaled buffer stores runs of N guest pixels that are consecutive in
  tiled memory (N = 8, 8, 4, 2 at 8, 16, 32, 64 bpp) as N-wide host rows, column-major; the SDK shader took
  `pixel * scale_x * scale_y` as each pixel's block, which at 32 bpp gave odd-X pixels pixel X-1's second
  row. At 1.5x that row is unwritten for even Y, so composites got a dark dot every other texel (goalie pads,
  blockers, sticks: reported at 1080p). Mode 2 of the shader (set by the 1.5x patch) takes, per guest pixel,
  position 0 for even and 1 for odd X and Y: the written host pixel nearest the guest pixel's center.
  Guest parity comes from the address: X from the pixel's place in its run, Y from byte bit 4 of the tiled
  address. The integer scales (2x, 3x) use the same corrected layout.
  E2E: `tools/e2e/composite_1080p_test.ps1` (dumps via `NHL_VK_READBACK_DUMP_DIR`).
* Shaders (`tools/sdk/shaders-1_5x/src`, Xenia canary 04d5c40d, the version of the SDK's precompiled shaders,
  with texture loads on push constants): `resolve_full_3_2` / `resolve_fast_3_2` (one thread = 6 host pixels
  = 8 storage positions, 16x4 groups), `resolve_clear_3_2`, `host_depth_store_3_2` (each 4-sample run
  addressed on its own: 8-sample runs can cross a 120-sample tile), and the texture loads gathering per block
  (`XE_TEXTURE_LOAD_3_2_GATHER16`). `tools/sdk/shaders-1_5x/build.ps1` rebuilds `generated/` and checks that the
  integer-scale variants of the same sources still compile to the SDK's code.
* The half-pixel offset is a 0.75-pixel shift at 1.5x, so the app turns `half_pixel_offset` off with 1080p:
  with it on, scene copies sampled on texel edges and repeated columns (board ads read "ZAMMBONI").
* Known: thin texture detail (board scratches) shimmers more than at 720p or 1440p, since 1080p is shown 1:1.
  Memory: the scaled resolve buffer is 2 GB of address space (as at 2x).

### 3.2 Performance mode: hidden cosmetic items (`src/perf_mode.{h,cpp}`)

* Keys: `crowd` (0 full, 1 empty seats, 2 off) and `perf_hide` (bits `nhl::perf::kHide*`: 1 post FX, 2 ice reflections,
  4 glass reflections, 8 shadows, 16 coaches, 32 camera flashes, 64 particles, 128 extra officials). Both live in F1 Graphics > Performance.
  Rigs can set `NHL_CROWD=0|1|2` and `NHL_PERF_HIDE=<bits>` or names (`postfx,ice,glass,shadows,coaches,flashes,particles,officials,all`).
  The officials bit skips the extra Vulkan or Metal draws. It is saved as its own key, `four_officials` (default off), because
  v0.33.15 shipped with the crew on and a clear `perf_hide` bit does not show a choice. `NHL_FOUR_OFFICIALS=0|1` overrides just that bit at launch.
* How a draw is hidden: the D3D draws `sub_827EED20` (r7 index count) and `sub_827EE908` (r6 vertex count) are called
  with a count of 0, so the device's state flush and command-buffer bookkeeping are unchanged.
  `NhlVkCommandProcessor::IssueDraw` returns at once for a zero-count draw that is not a copy.
* Crowd: by call site of `sub_827EED20`: `0x836901F4` fans, `0x83691648` props, `0x83692318` special fans, `0x836754E8` seats.
* Render-script passes: a hidden `dispatchbin` (`sub_8362F268`, method `BE32(r5+12)&255`: 2 ice_reflect, 3/4
  glass_reflect, 14 screen_space_shadow) is skipped and answers 1, as the original always does. The script's
  `waitforcharacterdata` and the reflection textures' clears and resolves are other commands and still run.
  Gotcha (0.32.2): these dispatches used to run inside a suppress scope, and with Ice reflections off players vanished
  at random (sticks, puck and arrow still drawn; Ice on fixed it live): main-pass character draws were recorded while the
  ice dispatch was on the render thread's stack and got zeroed too. Do not put a scope around a dispatch that can do that.
* Other items: a hook on the item's render function raises a per-thread suppress scope around the original, and draws made
  inside it are zeroed: `sub_83632AA0` (dispatchshadowbin), `sub_836368E8` (EnvironmentShadows), `sub_836B4BD0` with
  vtable `0x822DECC4` (coach), `sub_83675100` (flash mesh), `sub_83643D58` (skate spray), `sub_83678F10` (Lynx).
* Logging: `[perf-mode] perf_hide=0x.. crowd=N` once per launch and on every change, so sent logs show the settings.
  Rigs can change both live through `NHL_VK_DIAG_FILE` tokens `perf=<bits>` and `crowd=<n>` (`tools\e2e\rink_shots.ps1 -Diag`).
* Deferred EacGfx lists: most scene draws are recorded into 8-byte command entries and played back later by a job
  (`sub_82E30CE8` opcode 22 -> `sub_82E2D8F8` -> `sub_827EED20` at LR `0x82E2D958`), maybe on another thread. The
  indexed-draw writer `sub_82E2BCC8(recorder, mesh)` stores payload mesh+28; inside a scope the hook gives it a shared
  guest payload with count 0 instead. Gotcha: a list recorded while hidden stays empty if the game caches it (coaches),
  so a live toggle can need a new match to fully apply.
* Post FX: `gEnablePostFX`'s value byte `0x83D2085D` (record `0x83D20840` + 29) is set to 0 only for the call to
  `sub_836827B0` and put back, so guest memory outside that call is the same on every copy. The game still tone maps and
  runs its FXAA pass.
* Determinism: only GPU work is dropped; culling, anim jobs, replay Load/Save and the flash RNG draws (`sub_83673E50`)
  still run. Proven by `tools\e2e\determinism_check.ps1 -Env2 "NHL_PERF_HIDE=all;NHL_CROWD=2"` (2026-12-03: 2185 ticks
  identical). Do not hide anything by skipping those updates.
* Dev probe: `NHL_DRAW_SITES=1` logs draws per call site and parent LR plus the zeroed count per item (`[draw-sites]`);
  `NHL_HIDE_LR=<hex,...>` hides any call site, to see what it draws.
* Not covered: bench players (no bench-only draw scope found; the character bins mix bench and on-ice players) and the
  stadium's 2D crowd cards (`crowd2d`, `sub_836AE4A8` only binds materials).

---

### 3.3 Equipment composites and the async shader compiler

The game colours each piece of gear (helmets, gloves, goalie pads, blockers, trappers, jerseys) once per load: it
draws the piece's zone template in the player's colours, resolves it, and the CPU (Linearizer) reads the result into
the texture used until the next load (`shared/media/composite_readback.cpp` has the steps and guest addresses). The
SDK's `async_shader_compilation` cvar (on by default) draws with a placeholder pixel shader while a new pipeline
compiles. On screen that is one frame; in a composite it bakes an empty texture (all zeros) into the piece for the
whole match: a black blocker. It happens only with a cold pipeline cache (first match after an update or a driver
change). Measured 2026-12-19, ANA @ EDM, fresh cache: 2 of 43 composite readbacks all zero, Devon Levi's blocker
(model 52) among them; warm cache, `--async_shader_compilation=false`, or the fix: 0 of 43.

Fix: from the composite's target texture (`sub_836A2F28`, before its draws are queued) until its Linearizer
(`sub_836213E0`) the cvar is off, so a new pipeline is built before the draw that needs it; the same window that
forces `readback_resolve=full`, same 5 s watchdog. Gameplay keeps the async compiler. Logged
`[composite-readback] composite #N: shaders compile before its draws` (first 4). `NHL_COMPOSITE_SYNC_SHADERS=0`
turns it off. Check: a Play Now match with a fresh cache (`tools/e2e/bench_playnow.ps1 -Classic`) and
`NHL_VK_READBACK_DUMP_DIR=<dir>`; decode the dumps with `tools/e2e/composite_readback_compare.py`'s `load()` and
count the 512x512 / 1024x512 ones that are all zero (must be 0).

### 3.4 Cheaper render target passes (host render target path)

`tools/sdk/rexglue-rt-cheaper-passes.patch` removes emulation passes around the game's small targets
without changing a pixel. Cvar `cheaper_render_target_passes`: `auto` (default) turns it on only for Intel
integrated GPUs, `on` / `off` force it. Intel UHD at 720p (2026-12-22, focused, on mains, 4 interleaved runs a
side, shipped against patched SDK): 55.2 to 67.3 fps, median frame 18.23 to 14.98 ms, p99 20.20 to 16.79 ms. The log says which: `Cheaper render target passes: off (auto)`. NVIDIA is
left out on purpose: on an RTX 2050 (2026-12-22, focused, 4 interleaved runs a side) the GPU was less busy (87% to
72%), but the average frame rate stayed the same (133.6 and 132.8 fps) and the median frame got longer (7.31 to
7.95 ms). AMD and Intel Arc cards have not been measured:

* **Constant depth** (cvar `forward_constant_depth_clears`): the game clears a target with a 4x MSAA
  rectangle of half its size, then draws at 2x. Moving that depth between the two layouts was a full copy.
  `RenderTargetCache` now remembers which EDRAM tiles hold a single known value (D24S8, depth exactly 0 or
  1, one stencil value, whole tile rows) and clears the new target with `vkCmdClearAttachments`. Any other
  depth or stencil write to those tiles forgets the value. If only the stencil is known, only the stencil
  passes are replaced.
* **Rectangle rows** (cvar `claim_only_rectangle_rows`): a 640x360 target's last tile row has a clear
  rectangle of its own. It used to move the whole target to 1x MSAA and back; now rows of tiles more than two
  pixels above the rectangle stay where they are.
* **Direct resolve** (cvar `direct_host_resolve`): a resolve was image -> EDRAM buffer -> shared memory. When
  one render target with the resolve's pitch and MSAA (1x or 2x) covers the whole range, and it is 8888 or
  D24S8 at 1x draw scale, one compute pass does both. Anything else, including 1080p and higher scales, takes
  the old path.

At 1080p (1.5x) and other scales the constant depth and rectangle row parts still apply; only the direct resolve
falls back. None of it runs on the interlock path (`NHL_VK_RT_PATH=fsi`), which has no host render targets to copy.

To switch off one part only, set its cvar to false. To check them in play (slow; compared on the GPU, results
logged every 500 operations as `[nhl-direct-resolve]` and `[nhl-depth-forward]`, both must end with
`different 0`): `NHL_VK_DIRECT_RESOLVE_CHECK=1` runs the old resolve too and compares,
`NHL_VK_DEPTH_FORWARD_CHECK=1` reads the depth buffer a clear stands in for.
`NHL_VK_GPU_PROFILE=1` lists these passes by name (resolve dump, depth transfer, texture load, ...).

## 4. Input gate: `shared/renderer/core/nhl_input_gate.h`

Two `inline std::atomic<bool>` globals in namespace `nhl`:

* `g_block_guest_input`: set every frame by `NhlEnhancementsDialog::OnDraw` while settings or an invite prompt/picker owns input.
  After closing settings, wait for buttons and stick to return to neutral to prevent a second action in the game.
* `g_chat_typing`: set by `NhlChatDialog::OnDraw` to `open_` while the chat text box is open; cleared in its destructor.
  Also read by `online/client/social/voice.cpp` (push-to-talk is ignored while typing).

Consumer: `NhlXamInputGetState` in `shared/input/input_block.cpp` (override of the guest `XamInputGetState` import; VK builds
only). The same neutral-pad block also applies when `NHL_INPUT_FOCUS=1` and the game window is not in front (two local
copies, one pad). When either flag is set it returns the pad as still connected but zeroed (neutral buttons and sticks), so the
game does not see pads join/leave. Order inside that function matters (gotcha): **netplay input (`nhl::netplay::GetState`)
is checked first**, before the block, because a local overlay must not change what the lockstep simulation sees or the
two machines diverge. The scripted dev pad (`nhl::dev_pad`) is gated the same as a real pad. The overlay reads the
controller itself through `rex::input::InputSystem` (the `poll_pad` lambda in `OnCreateDialogs`), which the gate does not affect.

---

## Keyboard settings

The native Controller Settings title bar has a **Keyboard settings** button in Customize and
in the pause menu. `menu_kbm::OnMenuTrace` recognizes the shared `mcControllerSettings`
list in the transition manager and the Customize screen's named callbacks. Leaving the
screen or resuming play clears it. The standalone editor consumes clicks before `FeedKeys`.
Back or Esc closes it. It has no shortcut or F1 tab and disappears when the native screen closes.

`shared/renderer/core/nhl_keyboard.h` draws the key selectors and resolves gameplay input
from the same layout. Each selection takes effect immediately and saves `keyboard_bindings`
in `nhl_enhancements.ini` as comma-separated ImGui key names in `match_keys::Action` order.
The last entry is **Open chat (online)**. Older layouts keep their bindings and use Enter for chat.
Assigning a key in use swaps bindings. Missing, invalid or duplicate entries restore the
[default layout](../README.md#keyboard-controls) on load. Reset leaves controller remaps alone.

## 5. F1 menu: `shared/renderer/core/nhl_overlay.{h,cpp}` (`nhl::ui::NhlEnhancementsDialog`)

`NhlEnhancementsDialog` derives from `rex::ui::ImGuiDialog`. It is registered with the SDK `ImGuiDrawer` at all
times so `OnDraw` runs on every present (UI thread), even hidden. That per-present tick does: count presented
frames, apply the theme, draw the FPS counter, poll the pad for the Guide button, drive the invite prompts, set the
input gate, and draw the front end or settings.

### Full-screen front end

`NhlEnhancementsDialog::DrawFrontEnd` in `nhl_frontend.inc` uses an opaque canvas with a 1280x720
layout. The game continues handling navigation, keyboard mappings, matchmaking and ready actions.
F1 or Guide opens settings. LB/RB change pages and B or Escape closes full-screen settings when
no popup or text box is active. Input stays captured until the controller returns to neutral.
Graphics > Menu > Full-screen menu persists as `fullscreen_menu` in `nhl_enhancements.ini` (default off: the native menu). `NHL_FULLSCREEN_MENU=1` or `0` overrides it for one copy (the rigs share one exe folder and its ini: `tools/e2e/three_humans.ps1` and `otp_match.ps1` set 0, and 1 only for the switches that drive the RinkSide menu).
Switching it off restores the original menus and compact F1 panel after closing settings.

* Full-screen startup draws Press any button during the splash, legal phase and title.
  The guest initializes normally. `menu_kbm::TitleAnyButton` remembers the first controller
  that pressed early and pulses Start once the title opens. Loading and the title use the centered
  `rinkside-ice-logo.png` (10236). Online headings start at the left content margin without a corner logo.
  The welcome movie calls its Continue handler at transition completion. Connection checks
  and the game's loading hub show RinkSide loading. Session confirmations stay interactive.
* `lobby_pictures::MenuFrame()` publishes up to 256 text fields per frame and expires after 120 ms.
  The main strip omits the top-left logo. It uses the single repeated row label as the focus marker. The old selection
  can briefly be larger during a change. Scale is the fallback when there is no unique marker.
  Set `NHL_TILE_TRACE=1` to record changes as `[tile-focus]` lines. The menu uses `schedule::Selected()` for the matchup and
  `SelectedClub()` for club art when the schedule is unavailable. The horizontal strip has a wide
  featured tile above two shortcuts and pairs of full-height modes on plain white panels, each name
  and its line centered in its panel. With Lobby available it occupies the lower left. Otherwise both
  lower tiles follow the game list. The Lobby tile is not in the game's list, so its focus is the
  overlay's (`menu_kbm::LobbyFocus`, applied at the pad read in `TitleAnyButton`): directions follow the
  picture, not the game's one-line list: from the featured tile Down is the Lobby tile, Right is
  the full-height panel beside the pair (item 2), and Up and Left do nothing (the list has a hidden
  entry above it);
  from the tile beside Lobby, Left is Lobby; from Lobby, Right is that tile and Up the featured
  tile. While Lobby has focus no direction reaches the game and A (Enter, Space, a click) is Y.
  ImGui time drives the scroll and raised focus. Left/right on controller 1 and keyboard map to the
  native up/down list on live menu pages.
  Settings, invite prompts, retained frames and side selection turn that mapping off.
  The draw pass registers the hovered target in design coordinates each frame. On a tile page,
  moving the mouse makes it the input: the tile under the pointer becomes the game's selection (red
  and raised, as with the controller) at once (`g_mouse_tile`). On the main menu every mapped move
  and hover selects in one move: `menu_kbm::TakeSelectRequest` / the hovered index ->
  `online::PointAt("?tile", i, true)` and a short Y; the generated main menu handler
  (`WithDirectLobby`) sets the item and, on `RSgrid:?select`, returns before activating it, so no
  item between is stepped through (one move, one sound). Other tile pages step there with the
  wheel's timed up/down pulses. The Lobby tile takes focus when hovered. While the mouse is the input
  (`g_mouse_mode`: moved or wheeled since the last key or controller press) the strip stops
  following the game's selection, so a resting pointer at the screen edge cannot chase tiles that
  scroll under it; the wheel scrolls the strip itself one tile per notch and never moves the
  selection. The strip draws no Game Manual command, and Back is held from the game on tile pages.
  The menu screens follow Settings > Menu theme (`menu_theme`: light, dark, or the system's, as
  resolved by `rinkside::SetDark` for the F1 menu). `FrontCanvas` picks its palette per frame:
  `paper`/`paper2` surfaces, `ink`/`muted` type, `divider`, `rule`, `stripe` and `tileType`
  (unselected tile names) have light and dark values; `white` (type on red and club colors),
  `ice`, `red`, `burgundy` and `night` are fixed. Red selections, club panels and the walkout
  intro look the same in both. A key or controller
  press (seen at the game's own pad read, `menu_kbm::TakePadActivity`) hands selection back
  until the mouse moves again. While another program is in front (the
  foreground window's process is not the game's), the overlay blanks the mouse each frame and
  sends the game no keys or mouse at all, so a pointer over the game's window acts on nothing. Player names in the header and on side
  select use the player's rank / role color from the match server (`name_tags::ForGamertag`), or
  the old color until it is fetched or when it would not read on that background. A click acts on the visible
  target. Session cards resolve by game ID and position requests still check availability.
  Enter or Space confirms, Esc or right-click goes back, and I invokes the left-stick action.
  Click a free position from center, another available position on your side to move, your row
  to ready or unready, and the middle to leave your side. Captains can click their team or
  jersey when the corresponding command is available. The picker arrows and wheel browse.
  On the main menu Y (Xbox), Triangle (PlayStation), keyboard Y and the Lobby tile
  invoke the room-list action through the generated main menu movie. The action uses the
  lead controller, one primary select cue and the normal login check. There is no cursor
  walk or simulated confirmation. Players choose their own room. The side selector keeps club colors, crest watermarks and jerseys.
  Start / Options opens full-screen Settings on recognized menu pages. The General page contains
  menu, language and chat options. Use the bumpers for other pages and B / Circle to return.
  Guide and F1 remain shortcuts. Tab opens Settings and H opens the manual.
  Page Up and Page Down switch settings pages or leagues in the team picker. Side Select reserves Back / Select
  for a host's Lobby setup on supported servers. Its opaque Format row cycles left or right, A applies
  and B cancels. See [live format changes](online/eashl-3v3.md). Input filtering runs before guest
  reads so opening these pages cannot also operate the game. During gameplay Start still pauses.
  Incoming game invitations use the sender's banner and profile image. In a match the compact
  invitation leaves the controller with the game and uses F3 / F4. Outside a match the footer uses
  the player's controller art and also offers Enter / Escape.
  The side selector marks the signed-in player with red trim. Empty slots keep their position and a dash.
  Occupied slots, unassigned players, room members and the highlighted member's profile use
  `FrontCanvas::banner`. It resolves `scorer_backgrounds::ForGamertag` for the local or remote profile
  and draws the same animated art as the scorer card, clipped to the row. The position and READY badge
  have solid backings for contrast. Missing art uses Classic. On 16-bit lists without vertex offsets,
  later rows fall back to Classic above 54,000 vertices to leave space for names and controller prompts.
* A complete online page stores its text fields, heading and user. During a move between teams, frames
  with zero or two copies of the local player replay the last valid layout. This also covers fading buttons,
  missing positions and partially loaded headings. Side selection commits the players and button strip
  together. An empty action strip or duplicate binding keeps the previous complete page.
  Replays never advance the timestamp. After 1.25 seconds of incomplete fields, the opaque
  loading screen holds until a destination arrives. A distinct unsupported destination gets
  350 ms and a change to gameplay interval gets 300 ms. Setup and recognized GM Connected
  destinations bypass the hold. Invite prompts draw over the active page.
  `NHL_FRONT_TRACE=1` logs changes as `[front-coverage]` with the gameplay flag. Values are
  0 disabled, 1 native, 2 settings, 3 tile navigation, 4 online snapshot and 5 other covered frames.
  It also logs `[front-why] <branch>` (home, home-fade-in, online-page, replay, hold-recognized,
  hold-between, loading-page, title-hold, release) with the native text under the frame, on each
  change (with each field's alpha and scale).
* Play Now has RinkSide pages. `DrawPlayNowTeams` draws Select Teams as the Drop-In Side Select
  board (team headers, one unlabeled slot a side for the player, both jerseys and VS in the middle,
  "Choose a side" while the controller is neutral) and Select Jerseys as Drop-In's kit picker. The
  controller's side comes from the screen's Apt trace (`online::ControllerSide`). Jerseys use the
  shirt-only kit art (`jersey_0_<team>_<kit>`) in place of the full-player art the page loads
  (`jersey_1_...`); `menu_kbm::OnMenuTrace` reads the kit from the trace on every change. The
  pre-game options popup (options at x 218 with no message) is drawn as an OPTIONS list.
* Play Now's match: the loading hub waits for START once loaded ("Press START"). The rink loading
  page stays up, `menu_kbm` pulses START on controller 1 until the game reports
  `Notification.eSubState.INGAME`, and the Drop-In matchup intro plays over the game's opener
  (`LoadingHubLeft`), then wipes in. Teams come from Select Teams (`g_play_now_away/home`).
* Confirm dialogs report the drawn row to the popup's key handler every frame
  (`online::PointAt("?dialog", row)`, answered through `WithPointerRows`'s `RSgrid:?dialog`), so A and
  the d-pad act on the row drawn. The guest's default row is not always the first: Play Now's quit
  prompt starts on No, and A on the drawn Yes used to cancel it.
* The jersey picker's preview (`KitFor`) binds each kit name to the jersey file that opened after it
  was chosen. The game opens a kit's file only the first time it shows it, so returning to a kit
  seen before used to leave the previous kit's picture up.
* `ClubLogo` swaps the art of list entries 24 (Sharks) and 25 (Blues): the game's logo files number
  St. Louis 24 and San Jose 25.
* A guest dialog whose message slot (193,450) holds no text but has buttons (Leaderboards' error
  box) shows as a RinkSide NOTICE with those buttons, never under the loading page.
* While the native main menu fades back in (its rows and Game Manual present but faint), the last
  main menu drawn (`g_home_items`, `g_home_picked`; only the MAIN MENU section) is drawn over it.
* Title preload: on the PRESS START title, when nobody has pressed yet, `menu_kbm` queues START for
  controller 1 itself (`[menu-kbm] title preload`), so the save, profile and main menu load behind
  the RinkSide title. `menu_kbm::AwaitingPress()` keeps the title drawn (`DrawFrontEnd`) and zeroes
  every pad state until the first real press, which only reveals the menu and stays hidden from
  the game until released. A press while the title still pulses START counts as that press. The
  player who presses is not the one the game took START for when several controllers are on.
  Measured 2026-12-16: the main menu is ready about 3 s after the title appears, and shows within
  one frame of the press. `NHL_TITLE_PRELOAD=0` restores START on the player's press.
* Menu clock: while the front end covers the native menu (title, loading, menu pages, dialogs),
  the guest clock runs at `NHL_MENU_CLOCK` (default 4; 1 turns it off) through
  `rex::chrono::Clock::set_guest_time_scalar`, so the native fades, timers and script steps
  finish sooner, and the frontend update and ION script step (`sub_8299B4A8`, `sub_826FBD68`,
  hooked in `shared/diagnostics/menu_probe.cpp`) run `NHL_MENU_REPEAT` times per call (default 4; 1 off), through
  `menu_kbm::SetMenuRepeat`: above about x4 the clock alone stops helping, because the pump runs
  one script step per call and the main loop catches up in bursts (x16 was slower than x4). It is x1 in gameplay, a match's loading and intro, game session pages (Team Play
  and Drop-In lobby, Side Select) and with the settings page open. Logged as `[menu-clock]`.
  Measured with `menu_online_bench.ps1` on local Rust servers (2026-12-16): title until START is
  accepted 6.3 -> 2.3 s, START to the main menu 4.9 -> 2.4 s, open Lobby 2.05 -> 0.59 s, back to the
  main menu 1.7 -> 0.52 s; with 4 steps per call: open Lobby 0.21 s, back 0.23 s, title until START
  1.41 s, START to the main menu 1.98 s (now CPU: about 450 ms of scripts, building the main menu and
  its player models). Server replies take under 1 ms; the time was the native menu's pacing.
* The lobby choice page (a Team Play or Drop-In lobby card beside a Custom lobby card) is a focus pair: Left and Right move the highlight (`menu_kbm::MarkChoicePair`, marked each painted frame), the mouse focuses the card it is over, and A opens the focused card (A on the Custom card reaches the game as Y).
* In the full-screen Team Play Lobby, `DrawSessions` renders [the live game list](online/community-lobby.md)
  with one fixed 376 by 201 design-unit card per session at every population. The selected card
  is red. Each shows the format and available places. The empty state offers session creation.
  The lobby entrance offers Team Play and custom room creation. Named rooms show lock status, population and room details.
  `DrawLobbyForm` handles typed characters, clickable keys and controller entry. While the form is
  open, chat shortcuts and guest controls are blocked. `FrontCanvas::target` resolves pointer positions in
  the same letterboxed design coordinates used to render the rows, footer actions and session cards.
* The member action menu and session confirmations use the popup text and track controller
  direction changes. They do not send an automatic confirmation. The lobby list, team play and matching drop-in rooms, session editor and six-position
  side selector use live menu fields. The side selector places unassigned players between the teams.
  Team marks, jersey previews and controller glyphs come from `branding::LoadMenuImage`. The render thread
  creates textures from asynchronously decoded pixels and caches up to 48 entries. Side Select shows
  both jerseys above the waiting players. Team Play and the installed Drop-In route share this
  board. The center column reserves 27 design pixels per row for up to twelve unassigned players.
  The jerseys shrink as the list fills. The team columns retain six positions each. The team and jersey
  pickers reuse the last board to identify the local side and draw the opponent alongside the selection.
  Y/Triangle changes team and X/Square changes jersey. The game handles cycling and confirmation.
* Online team loading carries the last two side-select club names into `FrontCanvas::matchRink`.
  It draws the red line and faceoff circle with the launcher Play page's timing, then animates
  the puck. `menu_kbm::OnAssetOpen` tracks entry into the loading hub and the matchup intro movie.
  Opening the matchup movie preloads it on pause. The Vulkan command processor waits for the
  parked pregame view, its fade pass and the movie draw before publishing a live frame. Only
  a full-screen matchup with both teams requests this. `BuildArenaView` moves the camera inside
  the loaded stadium by replacing view, projection, inverse view and view-projection constants
  for individual arena draws. Restore registers after each draw. The fade and fog overrides are
  scoped to the matchup shader. The overlay omits the movie plane and stock team ribbons while
  the game continues decoding the movie and playing its own music. The game's chosen stadium
  can be a shared Team Play venue. The crowd and player entrances may load later.
  `FrontCanvas::matchIntro` starts on the first live frame. Show each club for 2.8 seconds,
  then both together until the movie ends. Team crests sit inside animated faceoff circles
  over the live arena. The market labels, abbreviations and colors share the club index
  with the logos. Keep the market list in sync with `kClubNames` when updating teams.
  All graphic motion uses elapsed presentation time. The first frame without playback removes the
  team graphics. A moving diagonal wipe covers the native white flash before the tunnel
  shot. A skip straight to the scoreboard releases the presentation immediately.
  A dialog, a return to menus or the 45-second safety timeout can also end the presentation.
* Unrecognized layouts, language selection, profile setup, GM Connected and gameplay
  use the game's entire screen. Recognition depends on English text and field positions. There are no
  windows into the underlying frame. Use a window capture to check the overlay because dev-pad `shot`
  captures the game before ImGui.

Constructor arguments (all wired in `NhllegacyApp::OnCreateDialogs`, `shared/app/nhllegacy_app.h`):
`poll_pad` (aggregated `PadState` over pads 0..3, buttons OR-ed, left stick from the most deflected pad),
`perf` (`PerfSnapshot` from `ReadVkPerf` plus `VkSwapCount`), `on_exit` (clean quit), `set_display_mode` /
`display_mode` (marshalled to the UI thread by the app), `set_window_size`, `tunables` (`ITunableStore*`, the app's
`TunableRuntimeStore`), `dev_scan_stick_list` (dev hook).

### 5.1 How ImGui draws over the game

* The SDK presenter composes the guest image, then the `ImGuiDrawer` renders each registered dialog's ImGui frame on
  top. Fonts live in the drawer's single atlas; they must be added in `NhllegacyApp::OnConfigureFonts` in this
  order: `NhlChatDialog::AddFont`, `NhlEnhancementsDialog::AddFonts`, `NhlRatingCard::AddIcons` (last: it builds the
  atlas).
* Draw-list layers used: `GetBackgroundDrawList` (FPS counter, lobby pictures, chat messages/pop-ups, voice pills; under
  every window), regular windows (the menu `##rinkside_menu`, chat header/input `##nhl_chat_header`/`##nhl_chat_input`,
  invite prompt `##nhl_invite`, in-match invite card `##nhl_invite_card`), `GetForegroundDrawList` (rating card, invite
  picker popup, update notice, muted-microphone icon).
* Textures: pictures are made with `ImGuiDrawer::immediate_drawer()->CreateTexture` (see section 7); fonts and icons use the atlas.
* The menu only changes ImGui style for its own window: `OnDraw` copies `ImGuiStyle`, applies `rinkside::ApplyStyle`,
  scales it, and restores the saved style at the end, so SDK dialogs and the chat keep theirs.
* The menu is laid out for 1080p and scales: `g_menu_scale = clamp(DisplaySize.y / 1080, 1, 2) * menu_scale_ / 100`.
  `U(v)` multiplies by it. Fonts are baked once (`kMenuFontSize` 19 px; bold at `kBoldBakeSize` 56 px and drawn smaller).
* Fonts: Archivo from exe resources `10212` (regular), `10213` (semibold), `10214` (extra bold); fallback Segoe UI
  files in `C:\Windows\Fonts`.
  Full-screen sports headings use Barlow Condensed Bold (10218, with SIL OFL 1.1 in 10219), falling back to
  Archivo ExtraBold. The atlas includes 22, 44 and 88 px versions for labels, headings and matchups. Player names
  and control captions use Archivo SemiBold. Small Archivo ExtraBold labels use a 24 px bake. The compact settings panel keeps its original fonts.
  (Resource ids are defined by `shared/assets/branding/branding.rc.in`.)

### 5.2 Opening, closing and input

| Action | Mechanism |
|---|---|
| Toggle menu | `F1` (`rex::ui::RegisterBind("bind_nhl_overlay", "F1", ...)`; rebindable via the SDK keybind cvars) or Guide/PS button rising edge (`kPadGuide = 0x0400`). |
| Toggle fullscreen | `F11` (`bind_nhl_fullscreen`): windowed to `nhl::LoadFullscreenKind()` and back. |
| Toggle FPS counter | `F2` (`bind_nhl_fps_counter`), saved as `show_fps`. |
| Resume | footer "Resume" button, F1, Guide. |
| Quit | footer "Quit game" then confirm "Quit" calls `on_exit_`. |
| Page change | click tabs, or LB/RB (`ImGuiKey_GamepadL1/R1`). |
| Gamepad navigation | While open: `ImGuiConfigFlags_NavEnableGamepad`; `FeedGamepadNav` queues D-pad, A (activate), B, X, Y, shoulders, Start/Back and left stick (deadzone 0.25). `ImGuiBackendFlags_HasGamepad` follows `pad.connected`. |
| Invites opening the menu | If an invite is pending when the menu opens, the Friends page is selected. |

While the menu is open the game keeps running but ignores the pad (`g_block_guest_input`).

### 5.3 Pages (tabs)

`tab_` holds a stable page ID. Graphics, Friends, Lobbies, Profile and Voice
are always available. General appears in full-screen settings.
Match appears in the compact menu during online matches. Developer appears with `NHL_DEV_OVERLAYS=1`. The Friends tab label becomes
"Friends (invite)" while an invite is pending. The header (`DrawHeader`) shows the page
segmented control, the theme picker (in the header if it fits, else on the Graphics page: `theme_in_header_`), the signed-in
user's picture (click opens Profile), a hint line, and "N players online" (from `nhl::account::GetFriends().online`).
A new page fades in (`tab_anim_`); opening animates over 0.22 s (`open_anim_`). The footer (`DrawFooter`) has Resume, Quit and the hint
"F1 or Guide closes the menu".

#### Graphics page (`DrawGraphicsTab`)

Top line: "On screen: N FPS, slowest frame X ms. Game: N FPS (...)" from `presented_fps_` and `PerfSnapshot`. Sections in
order, each row is a `RowBegin(label, help, control_width, restart)` / `RowEnd()` pair (a red-tinted "Restart" chip appears when
`restart` is true):

| Section | Row | Control | Effect and storage |
|---|---|---|---|
| Menu | Theme (only when not in header) | Light/Dark/System | `SaveMenuTheme` |
| Menu | Full-screen menu | toggle | `fullscreen_menu` |
| Menu | Menu size | 80/90/100/110/125 % | `menu_scale` |
| Menu | Position | Reset button | clears `menu_x/y/w/h`, recentres |
| Language | Ask at launch | toggle | `nhl::language::Remember(!ask)` (`shared/app/language.h`) |
| Chat | Theme | Dark/Light/Like the menu | `chat_theme`, `SetChatLook` |
| Chat | Chat size | 80..125 % | `chat_scale`, `SetChatLook` |
| Chat | Pop-up messages | toggle | `ShowChatPopups` (`chat_hidden`) |
| Chat | Background | 20/30/50/70/90 % | `chat_opacity`, `SetChatOpacity` |
| Frame rate | Frame rate (Restart) | Game default (30/60), 60, 120, 144, 165, 240, Uncapped | `fps_cap` (values 0,60,120,144,165,240,-1) |
| Frame rate | V-Sync (Restart) | toggle | SDK cvar `vsync` + `vsync` key |
| Goal cards | Show goal cards | toggle | `ShowGoalCards` (`online/client/ui/nhl_scorer_banner.cpp`), key `goal_cards` (default on); live, this copy's screen only |
| On-screen counter | FPS, Ping, Position, Background box, Frame details | toggles/combo | `DrawCounterSettings`; keys `show_fps`, `show_ping`, `hud_corner`, `hud_box`, `hud_details` |
| Display | Display | Windowed/Borderless/Fullscreen | `set_display_mode_(mode)` (live, persisted by the app) |
| Display | Render resolution | 720p/1080p/1440p | `SaveWindowSize` + `set_window_size_` |
| Image quality | Internal render resolution (Restart) | 720p / 1080p / 1440p | keys `render_1080p` + `supersampling` (`SaveRenderResolutionIndex`); shows the saved choice |
| Image quality | Upscaling (Restart) | Off / FSR 1 / CAS | only with `REX_HAS_FIDELITYFX_SDK`; cvar `present_effect`, key `ffx_effect` |
| Image quality | Texture filtering | Off,1x..16x | cvar `anisotropic_override`, key `anisotropic` |
| Image quality | Anti-aliasing (Restart) | Off / FXAA | key `fxaa` |
| Image quality | Soft shadows | toggle | cvar `shadow_filter_linear` |
| Performance | Crowd | Full / Empty seats / Off | `nhl::perf::SetCrowdMode`, key `crowd` (section 3.2) |
| Performance | Post effects, Ice reflections, Glass reflections, Shadows, Coaches, Camera flashes, Particles, Four officials | toggles (on = shown) | `nhl::perf::SetHidden`, keys `perf_hide` and `four_officials` (off by default) (section 3.2) |

#### Friends page (`DrawFriendsTab`)

Needs a launcher sign-in (`nhl::account::Available()`, `online/client/profile/account.h`); otherwise shows a sign-in note. Shows a pending
invite block (Accept/Decline, or OK for a GM Connected league invite via `nhl::online::AnswerInvite`), friend requests
(Accept = `AddFriend`, Decline = `RemoveFriend`), the friends list with status and Remove, "Waiting for" outgoing
requests, "Players online" with Add, and an "Add a friend" text field. Presence refreshes every 15 s while this tab is open
(`friends_polled_at_`), on opening the menu, and every 30 s from the header's "players online" line on any page. Data and actions all come from `nhl::account::*` (see
[online/client-online.md](online/client-online.md)).

#### Profile page (`DrawProfileTab`)

From `nhl::account::GetProfile()`: picture (`DrawFace`), username, rank chip or placement progress, rating, record
cards (Record, Games, Win rate, Goals for:against), and a Recent games table (Result W/L/D, Opponent, Score, Rating
change; "Unranked"/"Pending" states). Refresh button calls `nhl::account::RefreshProfile`. Rank colours/thresholds come from
`rinkside::EloRankIndex` (0 Rookie, 900 Prospect, 1100 Starter, 1300 All-Star, 1500 Hall of Fame).

#### Voice page (`DrawVoiceTab`) and Match page (`DrawMatchTab`)

Voice (`online/client/social/voice.h`): Voice chat on/off, Microphone (Open mic / Push to talk), Push-to-talk key (V, Caps Lock, Left Alt,
Mouse 4, Mouse 5) or Sensitivity (Low/Medium/High), Input device (System default or by name), Voice chat volume and
Microphone volume sliders (0..200 %, apply as dragged, saved on release), Mute microphone (F7), and a status text.
Match page (only in an online match): players of the match, your team first, each with Mute/Unmute
(`nhl::voice::SetMuted`); muting hides their chat messages too.

#### Developer page (`DrawDeveloperTab`, `NHL_DEV_OVERLAYS=1` only)

Collapsing headers: Color grade (enable + 7 sliders, keys `grade_*`, SDK cvars `present_grade_*`), Shadows (advanced)
(`shadow_softness` 0..4). Engine Tunables and Developer Tools appear **only in games against a friend**
(`nhl::online::InFriendGame()`); otherwise a disabled note says so.

### 5.4 Overlays drawn while the menu is closed

All in `OnDraw` before the `if (!visible_) return;`:

* FPS counter (`DrawFpsCounter`): lines "N FPS" (green at 143+, amber at 59+, else red), optional "slowest X ms" and
  "game N fps, N draws", and "Ping N ms" (`nhl::online::CounterPingMs()`: the server, or the other player in a peer-to-peer match; green below 80, amber below 150; -2 shows "no answer").
  Drawn on the background draw list in the chosen corner with a shadow or optional box.
* `UpdatePresentStats`: counts `OnDraw` calls and counts a present as a frame only when `perf_().swaps_live` advanced; logs
  `[nhl-present] fps max_ms paints focus` each second and calls `NotePresentedSwap` (pacing).
* Invite UI (only when the menu is closed): `DrawInvitePicker` (invite-friends popup in Online Team Play/Versus lobbies,
  active while `nhl::online::InvitePickerOpen()`: Up/Down choose with repeat, LB/RB or PageUp/PageDown page, A/Enter invites
  via `nhl::online::InviteToGame(xuid)`, B/Esc closes, wheel scrolls and clicking an online friend invites them) and `DrawInvitePrompt` (a pending friend game invite: A/Enter accept,
  B/Esc decline). Both ignore the keyboard while the chat box is typing (`g_chat_typing` or `io.WantTextInput`): its Enter
  and Esc are the chat's. Both block the pad until the answering button is released. `InMatch()` (gameplay, joined online game or live
  score shown) changes the prompt into a small top-right card taking no input: F3 accepts (leaves the game), F4 declines; league
  invites only show an OK note.
* Engine tunables: if the store is ready and friend-game state changed, `tunables_->SetApplied(friend_game)` (overrides only play in friend games).

### 5.5 Style helpers: `shared/renderer/core/rinkside_style.h` (namespace `rinkside`)

Header-only ImGui look. Palette struct `Palette` (`LightPalette`,
`DarkPalette`, `SetDark`, `P()`), `Fonts`/`GetFonts()`, `ApplyStyle`, `Px`, `Approach`, `EaseOutBack`, typography
(`Section`, `Note`, `Rule`, `Chip`), controls (`Toggle`, `Segmented`, `SegmentedWidth/Height`, `Combo`, `ComboChevron`, `Button` with
`Kind::{Primary, Solid, Line, Ghost, Danger}`, `ButtonWidth/Height`, `Avatar`, `ScrollFade`), rank helpers (`EloRankIndex`,
`EloRankName`, `EloRankColor`). `CurrentWindow()` exists because the SDK DLL does not export `GImGui`. Brand colours: light ground
`#F5F5F2`, dark ground `#0E0E0D`, red `#C8102E` / `#E3203D`, blue `#0033A0` / `#5482FF`.
Local helpers in `nhl_overlay.cpp` (anonymous namespace): `RowBegin/RowEnd`, `PersonBegin/PersonEnd/NextButton`, `ToggleWidth`, `PillWidth`.

### 5.6 Engine tunables (inside Developer, friend games only)

* Interface: `shared/renderer/core/nhl_tunable_store.h` `ITunableStore` (backend free). States `kIdle`, `kBuilding`, `kReady`,
  `kUnavailable` (`GetState()`). `RequestBuild()` starts a worker that scans the game image (about 30 MB, each region under SEH) for the
  tweak objects of the engine's `gXxx` tweak constants (the object is the name slot minus 8: vtable at +0, type code at +0x10,
  a bool's value the byte at +0x1D, an int's or float's the word at +0x28). Entries are `TunableEntry`
  (`name`, `group`, `label`, `type` float/int/bool/unknown, `scalar`, `captured_bits` = stock value). Methods `Count`, `Info`, `Get`, `Set`, `Reset`,
  `IsOverridden`, `GroupCount`, `Group`, `SetApplied`, `OverrideCount`, `Save` (writes `nhl_tunables.json`), `ClearAll`.
  Concrete class is `nhllegacy::TunableRuntimeStore` in `shared/gameplay/tunable_runtime.h` (outside this doc's scope).
* `NhllegacyApp` also builds the index at start (after `NHL_DUMP_DELAY_MS`, default 12000 ms) if `nhl_tunables.json` exists, so saved overrides load without opening the menu.
* UI: `DrawTunables` (Build index button, count, Save, Revert all), friendly panels from `tunables_schema.tsv`
  (`EnsureSchemaLoaded`, `DrawSchemaPanels`, `DrawSchemaRow`) and an "Advanced - raw list" tree
  (`DrawTunableAdvanced`, `RebuildTunableTree`, `RenderTunableTreeNode`, `RenderTunableRow`; group path split on `/`).
* `tunables_schema.tsv` (next to the exe, lines parsed with up to 11 tab-separated columns): `name, panel, section, label,
  type (f|i|b), widget (c checkbox | s slider | t stepper), min, max, step, unit, help`. Needs at least the first six; panels
  sorted alphabetically with `Misc` last. Overridden rows draw in orange with a revert arrow. Related data files live in `docs/`
  (`tunables_schema.json`, `tunables_schema.auto.json`, `tunable_values_runtime.json`).
* "Developer Tools" (`DrawDevTools`): one button, "Scan stick list", runs the app's `dev_scan_stick_list` (writes `stick_list_scan.txt`; must be clicked while the create-player stick picker is on screen).

Gotchas:
* Static state in `nhl_overlay.cpp` (`DrawInvitePrompt`, `DrawInvitePicker`, `g_menu_scale`, font pointers, `cap_index`): single dialog instance assumed.
* Keys `F3` and `F4` are used as invite answers in a match; the SDK's own F3/F4 developer binds are unregistered unless `NHL_DEV_OVERLAYS=1`.
* F3 accepts an invite in a match. Enter opens chat by default.

---

## 6. Chat overlay: `shared/renderer/core/nhl_chat_overlay.{h,cpp}` (`NhlChatDialog`)

Draws the text chat box, voice indicators and the update/restart notice. Message state lives in `online/client/social/chat.h`
(`nhl::chat`: `CurrentRoom`, `GameOpen`, `GlobalOpen`, `Select`, `Recent`, `Count`, `Revision`, `Post`, `CanSend`, `kMaxLength`,
`UpdateNotice`); voice state in `online/client/social/voice.h`.

* Rooms: `Room::kGame` and `Room::kGlobal` (and `kNone`). In an online session the box has GAME and GLOBAL tabs.
  Tab (or a click) switches; unread counts per room show on the tab.
* **Open chat (online)** defaults to Enter. T also works in menus with the default binding
  and serves as the fallback when a menu action needs the configured key. Enter sends, Esc cancels. An empty box closes itself after `kIdleCloseSeconds` (8 s). While open,
  `g_chat_typing` is true (the game gets no pad input). Max length `nhl::chat::kMaxLength` shown as "n/max".
* Pop-ups: with the box closed, recent lines of both rooms show at the lower left for `kHoldSeconds` 5 s plus `kFadeSeconds` 1.5 s (up to `kShownClosed` 5 lines;
  8 when open). F6 or the HIDE button toggles pop-ups (`chat_hidden`).
* Look: `g_theme` (dark glass, light glass, or the F1 theme), `g_size` (60..160 %), `g_opacity` (10..100 %), set with `SetChatLook`,
  `SetChatOpacity`; read from settings once at construction (`std::call_once`) and updated live by the F1 menu. Fonts: Bahnschrift 26 px
  (`AddFont`), fallback Segoe UI Semibold/Regular; the Archivo menu fonts are reused for the card text through `rinkside`.
* Names are coloured by `nhl::name_tags::ForGamertag` (rank/role); a leaderboard leader's (`lobby_pictures::LeaderColor`) also has a
  halo (`NameText`, `DrawNameHalo` in `nhl_lobby_pictures`), as on the player cards. Pictures use `DrawPerson` from `nhl_lobby_pictures`.
* Binds registered once (`std::call_once`): `bind_nhl_chat_hide` = `F6`, `bind_nhl_voice_mic` = `F7` (toggles `nhl::voice::SetMicMuted`).
* `DrawVoice`: pills at the left for each talking player (picture, name, lit microphone, fade after the voice stops), "You" while
  transmitting, and a crossed-out microphone at the top-left while muted. Nothing when voice is off or not in a game.
* `DrawUpdateNotice` (top-right): shows `nhl::chat::UpdateNotice(&heading)` (a newer release, or a server restart countdown) for
  `kNoticeSeconds` 15 s, returns when the text changes. In a match the scorebug shows it instead (`nhl::spectate_ui::HudShowsNotices()`).
* Public helpers: `ChatFont()`, `SetChatLook`, `SetChatOpacity`, `ChatPopupsShown`, `ShowChatPopups`.

---

## 7. Rating card, lobby pictures, color grade

### EASHL scorer banner: `online/client/ui/nhl_scorer_banner.{h,cpp}` (`NhlScorerBanner`), `online/client/match/scorer_banner.{h,cpp}`

When a human scores in an EASHL / Team Play game (`nhl::online::TeamPlayGame()`), a broadcast-style card opens right above the
scorer and follows them. The card is `DrawScorerCard` in `online/client/ui/nhl_scorer_card.{h,cpp}`, for the game and the F1
menu's preview alike:

- A gold GOAL plate, then a dark one with which goal it is (FIRST GOAL, SECOND GOAL, HAT TRICK, NTH GOAL) and three lights, one
  per goal. From the hat trick on, that plate is red and the card's frame turns from steel to gold.
- The scorer's picture (Discord picture, else initial, `DrawPerson`) in a metal ring on a leaning plate in their name-tag colour
  (RinkSide orange without one).
- The gamertag (only it in the name-tag colour, lightened until it reads on the dark; white without one, or for a near-black one) over
  their card background, and on a dark strip the career line: goals (gold), assists, points, games. A tag with a glow is lit like a
  neon sign (`Pen::Halo`): the glow's colour in a soft halo, a thin dark edge, the letters nearly white, so any glow colour reads.
- The player level badge on the right (`online/client/ui/nhl_level_badge.{h,cpp}`, below; a dash until the career line arrives),
  its peak or crown standing over the top edge, and a pointer under the card at the player.

The lettering is Barlow Condensed (`rinkside::GetFonts().display`). In its first second the card opens from the picture outwards, the
plate flashes with the goal light's glow, a sheen crosses it and the goal count jumps; a camera cut doesn't replay that.
470x96 at 1080p (`kScorerCardWidth/Height`, scaled by height/1080). Timings: pop 0.25 s, 6 s on screen (time hidden
in a shot without the scorer does not count), at most 10 s after the goal, fade 0.6 s; it goes at the end of those 6 s, or 6 s after
the goal once the celebration is over (replay, faceoff). `[scorer-banner] card gone A s after it came, on screen for B s`. Foreground
draw list, no input. `python3 tools/content/card_previews/card_previews.py goal` draws every state and the opening without the
game (`out/card-previews/goal.png`). `tools/e2e/scorer_banner_test.ps1` finds the card by the plate's gold (F5C518): keep it.

* Level badge (`nhl::ui::level_badge::Draw`): the EASHL player level (Blaze `EashlStats.Level`, `OtpLine::level`) on a metal
  shield. The emblem is a picture, one a tier (`shared/assets/level-badges/<tier>.png`, in the exe as `BADGE_<TIER>`; made by
  `tools/content/card_art/card_art.py badges`, documentation/tools/card-art.md; `level_badge::ArtOf` in `nhl_card_pictures.cpp` makes
  its texture at the full, half or quarter size). Drawn over it: the number, four gems that light up (one per 5 levels into the
  tier, the newest breathing) and glints. The metal changes every 20 levels and each tier adds a piece: Bronze 1-19 plain and
  riveted, Silver 20-39 wings, Gold 40-59 a peak with a ruby and a laurel, Platinum 60-79 crossed sticks behind, Diamond 80-99 ice
  shards and a glint running round, Legend 100 black and gold with a crown and an orange glow. Without its picture it is a bare
  shield (`[level-badge] <TIER>: its picture is missing ...`). `card_previews.py badges` draws them all without the game.
  `ExtentOf` gives how far wings / peak / crown reach (the card fits its text to it). Also on the F1 menu's Profile tab:
  the badge, "Level N", the tier, a bar and "x / y XP to level N+1" (logs `[player-level] profile shows level ...`).
  `NHL_LEVEL_BADGE_SHEET=1` draws every tier's badge in a grid over the screen (logs `[level-badge] sheet`);
  `NHL_SCORER_BANNER_LEVEL=<n>|cycle` gives preview cards that level (cycle: 1, 20, 40, 60, 80, 100).
* Post-match XP card (`online/client/ui/nhl_level_card.{h,cpp}` `DrawLevelCard`, state `online/client/profile/level_card.{h,cpp}`):
  replaces the game's own EASHL progress screen. After an online Team Play / EASHL match, when the APT trace's `changeMainScreen`
  goes to `game/screens/online/ProProgressReportScreen` (after Coach Feedback + A), the overlay covers the whole screen: the level
  badge and its tier on the left; on the right "LEVEL N", the match's total, the level bar and the parts Game played / Win / Grade /
  Stats (the server's `last_xp_*`). The tier's metal is the one accent. The native screen still runs underneath and takes the A
  press: its next screen closes the card. That is the post-game menu (`PauseMenuScreen`): `WithoutSeasonProgress`
  (`shared/frontend/branding_assets.cpp`) points the progress screen's close callback at its own `_AdvanceToPauseMenu` instead of
  `_AdvanceToSeasonProgress`, so the seasons screen and its "failed to load season data" pop-up (`POPUP_SEASONS_DATA_FAILED`, no
  server keeps season data) never come. The line comes from `FetchOtpLine(tag, 4000, fresh=true)` (`?fresh=1`: the match server
  skips its OTP cache), polled every 2 s for up to 45 s until `last_game` differs from the line fetched at the match start.
  - Timeline (`StoryOf`; everything follows from the card's `shown_at`, `counted_at` and `closed_at`, nothing is kept between frames):
    the backdrop covers the screen in 0.22 s, before the native screen has loaded, and the content eases in by 0.6 s. Once the XP is
    in, each part lands (0.38 s apart) and sends a light to the total, which counts up while the bar shows what is coming; then the
    fill runs. A level gained: the badge moves to the middle and draws in, the new level is stamped with a flash and a burst, "LEVEL
    UP" (1.75 s), and the card settles back with the bar filling the new level. A new tier holds 2.9 s, its name revealed in its
    own metal. Several levels run through the bar quickly and share one stamp (`1 > 5`). About 3.6 s without a level, 7 s with one,
    8 s with a tier.
  - Waiting for the server: empty parts, light along the bar, "COUNTING YOUR MATCH"; without a start line a dimmed badge with a dash;
    given up: "YOUR XP IS ON ITS WAY". Level 100: a full bar, "TOP LEVEL REACHED".
  - Closing (`kFadeOut`, 0.75 s): the content stops where it is and goes in 0.22 s, the backdrop stays solid until 0.35 s, while the
    game's next screen comes up, then fades. `level_card::Showing()` is true until that is over: the rank card waits for it.
  - Logs `[level-card] shown over ...`, `... counted after K asks ...`, `drawn`, `level up: A -> B`, `bar done`, `closed (screen ...)`,
    `faded out`.
  - When every opponent has left, the card shows over the box that says so, headed "YOU WIN!", with only the Game played and
    Win parts; it goes when the box closes. The pad is held for its first 3.5 s, since the match ends in the middle of play.
  - `NHL_LEVEL_CARD=0` turns it off; `NHL_LEVEL_CARD_TEST=<s>` (+ `NHL_LEVEL_CARD_TEST_LINE`) shows a preview card (10 s or more to
    see a level up through). `DrawLevelCardAt` draws any moment of any card without the game.
* Progress kit (`online/client/ui/nhl_progress_kit.{h,cpp}`): what the level card and the rank card are built from, so both look
  like the scorer card's package: easing, gradient lettering with a halo, glow, light shafts, the leaning plate, sheen, the burst, the
  progress bar. Pure functions of the time passed in. Lettering over 46 pixels uses the 88 pixel bake of Barlow Condensed
  (`rinkside::Fonts::display_large`). Animate `TextStyle::scale` or `Transform`, not a font size: letters land on whole pixels.

* Placement: right above the scorer's head, projected each frame the way the game places its on-ice labels. The indicator
  update (`sub_83665BC0`, r3 = indicator renderer, r4 = view; hooked in `online/client/profile/name_tag_hooks.cpp` -> `NoteIndicators`)
  projects bone 8 (the head: bone matrices at *(player + 128), 64 bytes each, translation at +48), plus a head-room height
  (f32 at 0x82014BE8, added to y), through the view-projection at view + 864 + 256 * u32(view + 5360) (4 rows of 4 floats,
  w = 1, divided by w: `sub_83611040`). The scorer's player object is the goal event's +48, so the head works for CPU
  scorers and in every shot, celebration cut-ins included. Without it, the card falls back to the indicator table
  (renderer+3488, 14 x `{float x, float y, u32 placed, u32 id}`, player = s8 at renderer+2448+24*id). x and y run -1..1 (y up);
  a point is used for 250 ms. The card sits 10 px (at 1080p) over it, eased toward it (12/s), clamped to the screen; never
  placed, it sits at the top centre. `[scorer-banner] card at x X y Y w W h H of WxH, over the scorer at PX,PY (background B,
  cut N)` logs where it went, 1 s after it shows and 0.5 s into each camera cut.
* Celebration: the celebration shots are camera cut-ins (vf+0xC4 `sub_834677A0` with an id; cut-in 32, then 25 / 32 / 35,
  all targeting the scorer's global player, the first about 0.7 s after the goal). `shared/gameplay/camera_director_lock.cpp` ->
  `scorer_banner::OnCutIn` counts those within 8 s of the goal (`Banner::cuts`); on each one the card jumps to the scorer's
  place in the new shot and pops in again (0.18 s) instead of gliding across the screen, so it seems to hang over him
  throughout. `[scorer-banner] cut-in N T s after the goal on TARGET (player P, scorer S): ...` logs each.
  While the goal camera (next bullet) keeps a cut-in off the screen the card stays over the scorer in the gameplay camera, and
  follows the cut when the shot is really shown (`scorer_banner::OnShotShown`, log `shot on screen T s after the goal: ...`).
* Goal camera hold (`online/client/match/goal_camera.{h,cpp}`): the game cuts to a close-up 0.7 s after the goal, too soon to read the
  card. In EASHL (club games, Drop-In, lobby sessions; not matchmade Online Team Play) the gameplay camera stays on for `NHL_GOAL_CAM_HOLD` seconds (2.8; 0 = off) after a goal in play while it
  slowly turns and zooms towards the scorer (not one over 80 degrees round; `NHL_GOAL_CAM_PUSH=0`: never), then cuts to the first celebration shot that starts
  after that (about 3.3 s), or to the one running at 3.6 s. It ends at once when the cut-in is killed or ended (a skip), a replay starts or the
  play state leaves play / after-whistle, and does not run for shootouts, penalty shots or a goal given after a review. It only changes what
  this copy draws, and the scorer's own celebrations play on under it (game/simulation-and-netplay.md 7.1a). `NHL_GOAL_CAM_HOLD_ANYMODE=1` runs it in every mode (offline rigs). Logs:
  `[goal-camera] goal by player ...`, `hold start ...`, `hold end: <why> T s after the goal, held H s (...), view turned D degrees, zoom Zx`, `no hold: ...`.
* Shots on someone else: a cut-in whose target (r5: a global player, or a player object whose +57 is one) is not the
  scorer, such as the shot of the beaten goalie, sets `Banner::off_scorer` and the card fades out for that shot even when
  the scorer's head projects into it; the next cut-in on the scorer, or the end of the cut-in (id 0, back to the main camera), brings it back with the same
  pop as any cut. The place log says
  `shot on another player, hidden`.
* Out of the shot: when the scorer's point is beside or below the frame (a cut that frames someone else), the card fades
  out (0.15 s) and comes back when he is in it again; above the frame is fine (a face close-up puts the head-room point
  there) and the card rests at the top over him. The place log then says `scorer off screen at X,Y, hidden`.
* Assisters: the goal event's +52 and +56 are the assisters' player objects (0 when none); offline tests log them
  (`probe: assists:`). Only heap pointers (0xA0000000 up) are read: other event words are floats and flags.
* Backgrounds (`online/client/ui/nhl_scorer_backgrounds.{h,cpp}`; the painted ones `nhl_card_art.{h,cpp}`; shared helpers and the
  `Scene` struct `nhl_card_draw.h`): the panel behind the text is a `Background{id, name, draw,
  challenge, stat, need}` in `kBackgrounds`; each draws on a `Canvas` (rect, scale, alpha, time, accent,
  picture colour). Ids are saved in settings and never reused. Classic (dark satin in the profile picture's colour) is everyone's;
  the others unlock by the player's career EASHL line or player level (`Stat`, `kLevel` = the line's `level`) or by a grant: the match server's profile lists the
  player's granted cards (`scorer_cards`, set on the admin page's Cards dialog), fetched with the career line every minute
  while the Profile tab is open; a granted card is unlocked whatever its challenge, and a `kGranted` one (tournaments) only
  that way:

  | Background | Challenge |
  |---|---|
  | Classic | default |
  | Frozen Pond | 25 EASHL games |
  | Retro Arcade | 25 EASHL goals |
  | Neon | 50 EASHL assists |
  | Zamboni | 50 EASHL wins |
  | Broadcast | 150 EASHL points |
  | Tournament Champion | win a RinkSide tournament |
  | Frutiger Aero | player level 10 |
  | Frutiger Metro | player level 20 (the late-2000s vector-art style the name means online, not the phone tiles) |
  | Y2K Chrome | player level 35 |
  | Vaporwave | player level 50 |
  | Northern Lights | 100 EASHL games |
  | Goal Light | 100 EASHL goals |
  | Piracy Screen | secret: the Konami code in the menus (a frame of the "anti-piracy screen" clip itself, `shared/assets/card-backgrounds/piracy_screen.jpg`, opening zoomed in and blurred as the clip does, then a slow breath and the eyes' red pulsing) |

  Random backgrounds (`Stat::kRandom`, the server's `"random"`; 40 of them) have no challenge: the launcher's
  Profile page redeems one for every 5 EASHL games (launcher-and-release.md; servers/matchserver.md,
  `/api/card-backgrounds/redeem`), and the server keeps it as a grant, so in the game they unlock like a granted one. The F1
  picker shows a locked one with where to redeem it.

  Every one but Piracy Screen is a painted picture (`shared/assets/card-art/<id>.jpg`; how they are made and their look:
  `documentation/tools/card-art.md`). `Paint` in `nhl_card_art.cpp` moves its layers: the scene behind drifts
  slowly, the hero cut out of it bobs, sways and turns a little, and particles, a glow and a sheen go over it, all from the
  card's row in `kLooks`; Thunderstorm fades to its lit scene for the lightning, Goal Light has turning beams, Northern Lights
  curtains. On a card with text the picture is centred on the centrepiece's place and its ends fade into its own dark.

  Adding one: the picture, a row in `kLooks` and a function (`nhl_card_art.{h,cpp}`), a row at the end of `kBackgrounds`, the same id in
  `card_bg.rs`, `accounts.rs` `SCORER_CARDS`, `matchserver.py` and `web/admin.html`, then
  `python3 tools/content/card_previews/card_previews.py launcher`: it draws every background from this source with no game (any
  machine with a C++20 compiler), checks them (its picture is there, vertices, movement, no two alike, the server lists), writes a contact
  sheet `out/card-previews/sheet.png`, and the launcher's pictures and names (`launcher/app/ui/assets/banners/`, `banners.js`), which are committed.
  `Canvas::bare` is that picture: the scenery alone, centred, no room kept for text.

  Secret backgrounds (`Stat::kSecret`, the server's `"secret"`) are listed nowhere until unlocked: `Listed()` hides a locked one
  from the picker (no padlock, no hint, not in the "N of M" count) and the server leaves it out of `/api/card-backgrounds`.
  `online/client/profile/konami.h` watches pad 0-3 where the guest reads the pad (`shared/input/input_block.cpp`, after the overlay/chat blocks, outside a
  match only): the latest ten presses of the D-pad, B and A; any other button breaks the run. Up, up, down, down, left, right,
  left, right, B, A (keyboard: arrows, Esc, Space through `menu_kbm`) calls `UnlockSecret("UUDDLRLRBA")`, which posts it to
  `/api/card-backgrounds/secret` on a thread; the server keeps it as a grant. The scorer card overlay then shows the background
  on a 16:9 panel, "SECRET UNLOCKED" and "Equip it in F1 > Profile" for ~7 s (`DrawSecretReveal`), or why it didn't take
  (signed out, server unreachable). Logs: `[konami] code entered on pad <n>`, `[scorer-card] secret <code>: unlocked <id>|<why>`,
  `[konami] reveal <id>|failed: <why>`; `NHL_KONAMI_LOG=1` logs each press taken in.

  Pictures (`online/client/ui/nhl_card_pictures.cpp`), decoded with WIC and made textures on first use through the drawer `SetDrawer`
  was given (the scorer card overlay, at start): `ArtOf` for the painted ones, resources `CARD_<ID>` (CMake lists the folder into
  `card_art.rc`), split into layers by `nhl_card_sheet.h`, one card a frame, at the full, half or quarter size nearest above
  the height it is drawn at (the textures have no mipmaps, so a larger one would shimmer); logs `[card-bg] <id>: picture <W>x<H>, hero` or why it is
  missing (the card is then plain dark). `PictureOf` for Piracy Screen's frame, a JPEG embedded as bytes
  (`shared/renderer/core/piracy_screen_jpg.inc`, written by `py -I tools/embed_card_picture.py`).

  Shared helpers: `StageOf` (where the centrepiece goes: `fx` on the scorer card is left of the level badge that covers its right
  end; on the lobby card, the `Canvas` focus), `Scrim` (darkens where the text goes). Vertex budget: the game's ImGui has 16-bit indices and no vertex offsets, so one draw list holds at most
  65535 vertices and more corrupt every card on it (stray lines, missing cards); the lobby draws a background per player, so keep
  one under 4000 (`tools/e2e/card_backgrounds_sheet.ps1` checks). `NHL_SCORER_BG_SHEET=1` draws every background as a scorer
  card and a lobby card, 12 to a page, a page every 6 s, and logs `[card-bg] sheet: <n> backgrounds, <W>x<H>: <ids>` once and
  `[card-bg] sheet page <p> of <n>: <id>=<vertices>,...` as each page opens.

  The F1 menu's Profile tab has a "Scorer card" section (`scorer_card_picker` in `nhl_overlay.cpp`): a live preview of your card,
  `<` / `>` (or the controller's Y) to browse, dots for the list (filled = unlocked), Equip (or X) for an unlocked one,
  and for a locked one its challenge, your progress and a bar. The progress is your `FetchOtpLine`, fetched on a thread when the
  tab opens and each minute after. `[scorer-card] showing <id> unlocked|locked [equipped]` and `[scorer-card] equipped <id>` log the picker.
* Above it, "Name color" (`online/client/ui/nhl_name_colors.cpp`): a tile a color, your name on the ice in it; pressing an unlocked
  one picks it (servers/matchserver.md, Name colors). Asked for on a thread each minute while the tab is open; not shown until the
  server answers. `[name-color] pick <id>: ok|<why>` logs a pick.
* The match server keeps the backgrounds (servers/matchserver.md, `/api/card-backgrounds`): which one you equipped (your
  profile's `card_bg`, which every other game reads) and what's unlocked (it checks the challenges against your EASHL line and
  keeps the granted ones). `Equipped()` / `Unlocked()` ask it on a thread (`account::FetchCardBackgrounds`, again each minute and
  after an equip) and follow its answer; until it answers, the settings file's `scorer_card_bg` (a copy kept in step with the
  server, written on the UI thread only) and the local progress stand in. `Equip` posts on a thread (`account::EquipCardBackground`;
  `[scorer-card] server equip <id>: ok|<why>`), names the new one at once, and `EquipError()` says why one didn't take (the
  picker shows it). The first answer after this came in (`scorer_card_bg_synced` unset) sends the server the background
  equipped in the settings file before, if the server agrees it's unlocked. `ForGamertag` gives you yours and every other
  player the `card_bg` of their profile (`name_tags::CardBackground`, fetched with their name tag, again each minute);
  Classic until it's fetched. `PictureColorOf(gamertag)` is Classic's colour for a player (cached per picture).
* Goal detection is the game's goal handler (`sub_83408820`, hooked in `online/client/match/scorer_banner.cpp`), which runs on the sim thread the
  moment the puck goes in. Inside it, the lookup of the goal event (`sub_833BC458(events, &type, 0)`, type 34) returns the event,
  whose +48 is the scorer's player object (+48 team, +57 global player, team * 20 + roster index). The gamertag is the one the
  on-ice indicator drew over that global player this game (`online/client/profile/name_tag_hooks.cpp` -> `NoteGamertag(tag, r28)`, r28 = the
  indicator's global player); a player with no gamertag indicator (a CPU) gets no banner. The player object holds no name
  (nothing reachable within two pointers): offline, `NHL_SCORER_BANNER_ANYMODE=1` names the banner "PLAYER <n>". The same scorer
  within 3 s is the same goal. `[scorer-banner] player N is TAG` and `lineup humans: ...` log the mapping (the indicator's
  player should be one the lineup holds a human to; not yet checked in an online match).
* The banner used to read the game's goal pop-up (`"NAME (N)"` over `"1:16   Even Strength Goal"`): that pop-up comes 5 to 9 s after
  the goal, after the celebration, and not at all when the presentation is skipped (most online goals), so the banner was late and rare.
* Career line: `name_tags::FetchOtpLine` (`/api/players/<name>/otp`, which Blaze counts from finished games), with this game's goals
  so far added to G and PTS. It is fetched in the background once per player per game as soon as the player's gamertag shows on an
  indicator, so the banner normally has it at once; otherwise the banner shows "-" and fills the line in place when it arrives
  (`Banner::revision`).
* Env: `NHL_SCORER_BANNER=0` off, `NHL_SCORER_BANNER_TEST=<gamertag>` (a banner every 20 s; `NHL_SCORER_BANNER_TEST_SECONDS=<n>`,
  at least 3, changes the interval), `NHL_SCORER_BANNER_ANYMODE=1` (every mode, any scorer, "PLAYER <n>"; offline tests),
  `NHL_SCORER_BANNER_BG=<id>|cycle` (every card in that background, or the next one each time), `NHL_SCORER_CARD_PROGRESS=games,wins,goals,assists,points[,level,level_xp,level_next]`
  (the picker's progress, for tests).

### Rating card: `online/client/ui/nhl_rating_card.{h,cpp}` (`NhlRatingCard`), its picture `online/client/ui/nhl_rank_card.{h,cpp}`

After a ranked game is counted, a leaning metal plate in the rank's colour opens from the rank's icon at the top of the screen, and
leaves by itself. It never takes input; foreground draw list. `DrawRankCard(draw, result, t, display)` is pure draw code (a function of the
time, no state) on the kit it shares with the level card (`nhl_progress_kit.{h,cpp}`); `NhlRatingCard` gets the result and says when.

| State (`RankCardKind`) | When | What happens (seconds) | Up |
| --- | --- | --- | --- |
| `result` | same rank | opens 0-0.45; rating counts and the bar moves (a loss drains it in red) 0.55-1.65; `NO CHANGE` for 0; a full bar and `TOP RANK` for Hall of Fame | 5.5 s |
| `placement` | still unranked | an empty shield, a light per placement game, this one's comes on at 0.55 | 5.5 s |
| `demoted` | rank below `rank_before` | the bar drains 0.6-1.6, a quiet change to the lower rank and `RANK DOWN` 1.9-2.3 | 6.5 s |
| `promoted` | rank above `rank_before` | in the old rank the bar fills 0.6-1.7, the icon trembles, at 2.0 a flash: the plate grows, the new icon is stamped on with sparks, `PROMOTED` and the rank's name | 8 s |
| `revealed` | `rank_before` is Unranked | the last placement light 0.6, then the same moment at 1.7 with `RANK REVEALED` | 8 s |

The last `kRankCardExit` (0.45 s) is the way out. The tab on top says `RANKED RESULT`, or `WON BY FORFEIT` / `LOST BY FORFEIT` from the change's sign.
700x100 at 1080p, 940x196 for a new rank, scaled by height/1080 (at least 0.42).

A result waits (`[rating-card] held until ...`) while `nhl::level_card::Showing()` and until play (`nhl::chat::Connected()` and
`nhl::frame_pacing::InGameplay()`) has been over for 1.5 s; a card the level card comes up over steps back and starts again after it;
one that play starts under goes straight to its way out. Logs for the rigs: `[rating-card] drawn: <state>, ...`, `[rating-card] done: ...`.

`python3 tools/content/card_previews/card_previews.py progress` draws this card and the level card without the game, every state at
its key moments and on five screen sizes (640x360 to 4K and ultrawide), as contact sheets in `out/card-previews/`. It exits 1 when a state
draws nothing, passes 24000 vertices, has lettering or pictures past the screen's edge, or the rank card reaches the middle of the screen.
Run it after touching either card or the kit.

A detached poller thread (`NhlRatingCard::Poll`, `shared_` is a `shared_ptr` so it can outlive the card) calls
`nhl::name_tags::LastRanked(user, 3000)` (`online/client/profile/name_tags.h`) every 4 s for 3 minutes after an online match's play stops
(no result can come while it's on), otherwise every 60 s.
The moment play stops it polls at once (the 60 s wait scheduled during the match is dropped): before that, the first poll after
the final whistle could come up to a minute late, and a player who left the post-game screens sooner never saw the card. Only a result whose `match_id` differs from the one seen at start is shown.
Env: `NHL_PROFILE_NAME` (the username to look up; without it the poller exits), `NHL_RATING_CARD_TEST` (show the latest game immediately),
`NHL_RATING_CARD_TEST_LINE` (made-up results without a server: every state, see [env-vars.md](game/env-vars.md)).
Ranks: names, lower bounds and colours in `nhl_rank_card.cpp` `kRanks` (Rookie 0, Prospect 900, Starter 1100, All-Star 1300, Hall of Fame 1500), icon resources 10206..10210 in `nhl_rating_card.cpp`.
`AddIcons(atlas)` decodes PNG resources into the atlas (192 px) and builds the atlas; `DecodePngResource(resource, size)` uses WIC (COM must be initialized);
`DrawRankIcon` is also used by the F1 menu.

### Lobby pictures: `shared/renderer/core/nhl_lobby_pictures.{h,cpp}`

* `NhlLobbyPictures::OnDraw` draws what `online/client/lobby/lobby_pictures.h` (`nhl::lobby_pictures::Current()`) reports: a round Discord
  picture or the first letter beside each gamertag on the game's menus, in the 1280x720 game space scaled to the window (letterboxed
  at the presenter's scale), on the background draw list, no input. Verified badge via `DrawVerifiedBadge`.
* Player card backgrounds: on the online player cards (the Team Play lobby's own card and the selected member's) `OnDraw`
  first draws the card's player's card background (`scorer_backgrounds::ForGamertag`, as on their scorer card; clipped to
  the card, over black) over the whole card `lobby_pictures::Cards()` reports: EA's avatar placeholder (the SportsWorld
  avatar has no data here) and the stats panel. The old picture square (`Card::picture_x1`) is the canvas's `focus`: a
  background with a centrepiece draws it there, off the text (Tournament Champion's cup, with the gold side of its
  gradient, its glow, rays and confetti around it; without a focus, as on the scorer card, the cup stays at 70% across). The overlay can't go under the game's text, so it then draws the card's
  text again over the background (`Card::texts`: the gamertag in the menu bold font, white; PTS and GP in semibold light
  grey; the numbers white; each with a soft shadow) where the game draws it; the gamertag picture and badge come after.
  A card is found by its gamertag field: a 20-point left-aligned field whose box runs -2..237.9 x -2..25.7 (only the cards'
  gamertags have it); the card is at a fixed offset from the field's origin (`kCardRect`: -117,-8.5 to 322,64.5, from the
  lobby's field at 309.2,120.5 and card 192..631 x 112..185) and so are its other fields (`kCardFields`: PTS, points,
  W-L-OTL, GP, games, each known by its box and alignment, found within 2 units of its offset). The gamertag's copy moves
  with the name when the gamertag pictures move it. A card is dropped when a label drawn after it in the same frame covers
  30% of it (a popup's text: the closed "Sort by" list's items are drawn, masked, over the own card). EASHL's Player Stats
  board gets the same card on its summary card's header (`kStatsCardRect`, known by its name field's box -2..273.5 x
  -2..30.5): background, gamertag with its picture, and the record and level line the Blaze server sends
  (servers/blaze.md); there any text drawn inside the header hides it, the board's open dropdown list. `NHL_CARD_BACKGROUNDS=0` turns it off. Logs:
  `[card-bg] card <name> square ...` and `card <name> covered by '<text>'` (with `NHL_LOBBY_PICTURES_LOG`), and
  `[card-bg] <name> shows <id> (<n> texts)` whenever a card's background or its text count changes. In the light test copies' 640x360 window the overlay and
  the game image don't line up (the gamertag pictures too); the rig uses 1280x720.
* Free functions: `DrawPicture(draw, drawer, url, center, diameter, alpha)` (false until downloaded), `DrawPerson(...)` (picture by username or initial on a disc),
  `DrawVerifiedBadge`. Textures are cached per picture URL (`kMaxTextures` 256; past that the least recently drawn one is released, never one drawn
  in the current ImGui frame, whose draw lists still point at it) and are created on the UI thread. The decoded pictures behind them
  (`online/client/lobby/lobby_pictures.cpp`, 128) drop the least recently used one when full; online players' pictures are fetched ahead only while
  there is room, after that only pictures something draws are fetched, and a URL that failed three times is not asked for again.

### Color grade: `shared/renderer/shaders/nhl_grade.comp`, `nhl_grade_cs.h`

GLSL compute shader (16x8 groups) that grades the guest-output image in place (`rgb10_a2` storage image) after the swap gamma-apply.
Push constants: `width`, `height`, `exposure` (linear multiplier; CPU passes `exp2(EV)`), `contrast`, `saturation`, `brightness`, `wb_r/g/b`, `tonemap`.
Order: exposure and white balance, optional ACES filmic blend, contrast about 0.5 plus brightness, saturation toward Rec.709 luma, clamp. Compile command is in the file:
`glslangValidator -V --vn nhl_grade_cs nhl_grade.comp -o ../nhl_grade_cs.h`; `nhl_grade_cs.h` is the generated SPIR-V array `nhl_grade_cs[]` (do not edit by hand).
The shader's own comment says it is dispatched from the SDK's `VulkanCommandProcessor::IssueSwap`, but that SDK-side code was never captured in the SDK patches
(`tools/sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch` has no `present_grade` hunks). `shared/media/present_grade_compat.cpp` therefore defines the `present_grade_*` cvars game-side so
the game links; per its comment **the grade pass is a no-op in the current runtime** until it is reimplemented SDK-side, and `nhl_grade_cs[]` is not referenced by any
compiled code. The overlay and `OnPreSetup` only set the cvars. How temperature/tint would map to `wb_*` is (unknown; the code is not in this repo).

---

## 8. Legacy D3D12 path: `nhl_graphics_system.*`, `nhl_command_processor.*`

`NhlD3D12GraphicsSystem` (`std::string name()` = "nhl-d3d12 (rexglue front-end + log-and-delegate)") builds `NhlD3D12CommandProcessor`.
In the default D3D12 mode (no `NHL_BACKEND`) every override logs and delegates to `D3D12CommandProcessor`: rendering is the stock SDK path.
Overrides: `SetupContext`, `ShutdownContext`, `IssueDraw`, `IssueCopy`, `LoadShader`, `IssueSwap`, `TracePlaybackWroteMemory`, `RestoreEdramSnapshot`.
`IssueSwap` logs `[nhl-gpu] frame N swap: draws=... copies(resolves)=... shader_loads=...` every frame under beta takeover, else every 60th frame. The file is about 7500 lines of mostly bring-up
diagnostics for the "Tier-1 beta" and "high-cut" experiments (docs: `documentation/archive/tier1-backend-build-order.md`, `documentation/archive/highcut-c-plume-renderer-plan.md`,
`documentation/archive/plume-exclusive-pivot-plan.md`, `documentation/archive/mt-producer-stage1-plan.md`). It is not used by the Vulkan build's runtime path.

### Mode switches (read in `SetupContext` and `InitCaptureArmingOnce`)

| Env | Effect |
|---|---|
| (none) | alpha path: log-and-delegate. |
| `NHL_BACKEND=beta` | `BuildBetaCaches()` constructs the CP's own `D3D12SharedMemory`, texture/RT cache, primitive processor, pipeline cache, `DxbcShaderTranslator`; live drawing still delegates. On failure it tears down and stays on the alpha path. |
| `NHL_BETA_TAKEOVER` (with beta) | `IssueDraw` stops delegating and renders into the CP's own offscreen RT (`RenderBetaOwnedDraw`); one frame is captured and written as PNG at `IssueSwap` (`FinalizeBetaTakeoverCapture`). |
| `NHL_BETA_EDRAM` | route owned draws through the SDK `D3D12RenderTargetCache` (EDRAM, multi-pass resolve, `BetaResolveEdram`). |
| `NHL_BETA_LIVE` | render every frame and present the CP's RT through the SDK presenter (`PresentBetaLiveFrame`); start via `NHL_BETA_LIVE_START_FRAME=N` or the F10 key (`NHL_BETA_LIVE_HOTKEY`); F11 dumps the offscreen RT once. |
| `NHL_BETA_FLAT` | multi-pass flat path: on each guest resolve copy the offscreen RT into a host texture keyed by the resolve destination address (`BetaFlatResolve`). |
| `NHL_BETA_DEPTH` | lazily created depth target (`EnsureBetaDepthTarget`). |
| `NHL_BETA_SSAA`, `NHL_BETA_MSAA` | internal-resolution scale (1..4) and true MSAA (1/2/4, forces SSAA off). |
| `NHL_BETA_RENDERDOC`, `NHL_BETA_RDOC_ORACLE` | RenderDoc frame bracketing around the takeover/base frame. |
| `NHL_BETA_D3D12_DEBUG` | enables the D3D12 debug layer (`d3d12_debug` cvar in `OnPreSetup`) and drains the info queue to the log. |
| `NHL_DRAW_INVENTORY` | aggregated per-draw state inventory (prim types, MSAA, depth, blend, cull) printed by `PrintInventory`. |
| `NHL_CAPTURE_FRAME=N`, `NHL_CAPTURE_STREAM=a:b`, `NHL_HOTKEY_CAPTURE` (F9), `NHL_CAPTURE_FULL` | GPU trace (`.xtr`) capture to `gpu_trace/`; `NHL_CAPTURE_FULL` re-dirties all guest RAM so the trace is self-contained. |
| `NHL_CAPTURE_TRIGGER=<file>` (Vulkan) | Unattended `.xtr` capture without a key press: write `<folder> <frames>` to the file and that many frames are traced to `<folder>/454109EC_stream.xtr`; the file is removed when done. Marks all guest RAM dirty first, so the trace replays on its own (`NHL_REPLAY_XTR`; add `--async_shader_compilation=false`, or a cold shader cache skips the picture). |
| `NHL_DRAW_REFERENCE=<file>`, `NHL_SHADER_REFERENCE=<file>`, `NHL_TEXTURE_REFERENCE=<file>` (Vulkan) | Test aids for the [direct renderer](renderer-direct.md): the state of every draw, shader results from the SDK's CPU interpreter, and hashes of every unpacked texture level. |
| `NHL_REPLAY_XTR`, `NHL_SHOT_FRAME`, `NHL_SHOT_CONTINUOUS`, `NHL_DUMP_ADDRS`, `NHL_DUMP_FRAME`, `NHL_DUMP_TILED` | replay a captured frame through the live backend and dump images (`replay_frame.png`, `live_frame.png`); see `tools/replay/` and `NhllegacyApp::LaunchModule`. |
| `NHL_BETA_INJECT`, `NHL_BETA_INJECT_ROOT`, `NHL_BETA_INJECT_SIDECAR`, `NHL_INJECT_CORRELATE` | loose `.rx2` texture injection into guest RAM for replay (`MaybeInjectBetaTextures`, `CorrelateTexturesForInjection`, `WriteInjectSidecar`; registry in `shared/renderer/core/injection_registry.*`). |
| `NHL_BETA_*_DIAG`, `NHL_BETA_NO*`, `NHL_BETA_SKIP_*`, `NHL_BETA_ONLY_DRAW`, `NHL_BETA_GPUDUMP`, `NHL_BETA_EDRAMDUMP` | per-draw isolation and readback dumps. About 100 distinct `NHL_BETA_*` and `NHL_HIGHCUT_*` variables exist in this file; read the `getenv` call plus the comment above it to see one. |

### High-cut live feed (inside `RenderBetaOwnedDraw` / `ProduceLiveDrawPacket`)

With `NHL_HIGHCUT_LIVE_FEED` (and `NHL_HIGHCUT_FRAME_CAPTURE` for disk capture), each owned draw is turned into a self-describing packet
(`shared/gpu/hooks/highcut_draw_packet.h`, version 12): translated VS/PS SPIR-V (via `SpirvShaderTranslator`), constants, untiled texture blobs,
samplers, indices, with shader/texture/geometry IDs so repeated resources stream once. The CP pushes packets with `HighcutLivePushDraw`,
`HighcutLivePushResource`, and commits per guest present with `HighcutLiveCommitFrame` (all in `shared/gpu/hooks/plume_present.cpp`).
`NHL_HIGHCUT_MT_PRODUCER` moves packet production onto a worker thread (`HcLiveWorker`, `HcDrawTask`); `NHL_HIGHCUT_MT_SYNC` runs it synchronously.
Frame delimiter: `HighcutGuestPresentCount()` (bumped in the guest present hook). Probes: `NHL_HIGHCUT_F4PROBE`, `NHL_HIGHCUT_BUSYPROBE`,
`NHL_HIGHCUT_SNAPPROBE`, `NHL_HIGHCUT_PROFILE`, `NHL_HIGHCUT_DRAWCACHE`, `NHL_HIGHCUT_GEOM_BYID`, `NHL_HIGHCUT_XLAT_TEST`.

Gotchas:
* `ReadCpViewHeapChecked` reads a private member of the SDK `D3D12CommandProcessor` at fixed offset `+0xCE8` under SEH; `beta_access::Thief` reaches the private
  `BeginSubmission`/`submission_open_`. Both are pinned to SDK 0.8.0 and must be re-verified on any SDK bump (stated in the code comments).
  `beta_reg::kColorInfo` / `kBlendControl` register tables have the same warning.
* The default Vulkan path never creates this CP, so none of this code runs there (the file is still compiled in every build). `HighcutSpirvProbe()` is called only from this class's `SetupContext`.

---

## 9. Guest hooks in `shared/gpu/hooks/`

All use `REX_HOOK_RAW(sub_XXXXXXXX)` from `generated/default/nhllegacy_init.h` and call the real body via `__imp__sub_XXXXXXXX(ctx, base)`
(a strong `sub_X` overrides the weak alias; see [re/hooking-guide.md](re/hooking-guide.md)). Output goes to the log via `REXLOG_*`. All are
pass-through (they observe, do not change guest behaviour) and are inert unless their env var is set. Registered args: PPC `r3..r10` in `ctx.r3.u32` etc.
Identities below are from the file comments and `documentation/archive/highcut-m1-tap-correlation.md` / `documentation/archive/phase0-d3d9-entry-points.txt`; "(inferred)" marks labels the docs
call tentative.

### `shared/gpu/hooks/d3d9_resources.cpp` (compiled; gate `NHL_HIGHCUT`)

Builds a logical render-target/texture/resolve graph at the guest's D3D9 layer (renderer-side observation, no simulation effect). `DumpFrameGraph` logs it on frame 1 and every 120th.

| Guest function | What it is | Hook behaviour |
|---|---|---|
| `sub_827E3140` | device / resource allocator (startup only) | logs args `[highcut] alloc` |
| `sub_827E6480` | viewport / 2D-transform setter (corrects an earlier "SetRenderTarget" label); args (device, index, block*, count); carries the logical extent 1280x720 | records `g_vportW/H` |
| `sub_827E5938` | fetch-constant builder (SetTexture/SetVertexBuffer class), ~137/frame; args (device, slot, resource*) | `Track(...)` resources |
| `sub_827E2140` | second fetch-constant builder, ~48/frame | tracks as unknown kind |
| `sub_827EF8E0` | Resolve, ~2/frame (the code elsewhere calls it the guest EDRAM resolve) | records a resolve with the best dest candidate |
| `sub_827F1C88` | Present / Swap (VdSwap), 1/frame | **always** bumps `g_guestPresentCount` (read by `HighcutGuestPresentCount()`), calls `HighcutPlumeTick()` and `DrawTapFrame()`, then optional graph dump; the frame delimiter for the high-cut capture |
| `sub_827FFEC8`, `sub_82800798`, `sub_83739050`, `sub_827E5DB8`, `sub_827EB7D0`, `sub_827EB928` | candidate DRAW_INDX_2 emitters found by static scan | `NHL_DRAW_TAP`: call-count taps (`DrawTapHit`) |

Decoding: a D3D resource object carries a fetch-constant style header at object `+28`: `+28` dword0 (pitch `(d0>>22)&0x1FF <<5`, tiled bit 31),
`+32` dword1 (format, base), `+36` dword2 (width:13, height:13, stack:6, each minus 1); `G32` byte-swaps big-endian guest reads.
All these run on guest threads in whatever order the game calls them; they are render-submission functions, not simulation logic (inferred from their identities).
The swap hook runs every game-loop iteration (per the code comment), so keep it cheap: with no env set it only does an atomic increment and two self-gated tick calls.

### `shared/gpu/hooks/d3d9_tap.cpp` (NOT compiled by default)

Call-counting taps over a long list of candidate D3D9 functions (`TAP_LIST`, swap function `sub_827F1C88` drives a dump every 120 frames); gate `NHL_D3D9_TAP`.
`CMakeLists.txt` says it is kept for reference: it overrides the same symbols as `d3d9_resources.cpp`, so only one may be in the target.

### `shared/gpu/hooks/anim_capture.cpp` (compiled; gate `NHL_ANIM_CAPTURE`)

Hooks the `DctAnimationAsset` decode chain to log decoded poses; `NHL_ANIM_CAPTURE=<path>` also writes tagged raw records (`'CLPS'`, `'ASET'`, `'POT0'`, `'POT1'`)
to that file (opened `wb` on first use, so each run overwrites it; raw dumps are uncapped), a bare `1`/`on` logs only. Logging is capped at `kLogCap` 256 per hook. Without the env every hook only calls the original; with it, a one-time "HOOK ACTIVE" line names the first hook hit.

| Guest function | Role (from comments) |
|---|---|
| `sub_82CA9B20` | clip-sample entry: time to tick/key (FPS/FPSScale math); r3 = controller |
| `sub_82CA9618` | per-track orchestration (3 surrounding keyframes, calls core decompressor x3, blends) |
| `sub_82CA7BD0` | core decompress + dequantize + key-interpolate; r3 = decode context (`[r3+0]` asset), r4/r5 output pose pointers; dumped AFTER the call |
| `sub_82CA8C60`, `sub_82CA8B88` | one-time prime/unpack helpers (asset = r4) |
| `sub_82CE3750` | descriptor-D builder (asset = r4) |
| `sub_82CA7330` | size-calc leaf (asset = r3) |

The file states the top chain is "proven dead in the live path" (does not fire live); only the lower helpers may. Whether any of these run inside the lockstep simulation
is (unknown); the hooks only read memory and log, so they are neutral for determinism when the env is unset (inferred).

### `shared/gpu/hooks/highcut_spirv_probe.cpp`

`extern "C" void HighcutSpirvProbe()`: self-gated on `NHL_HIGHCUT_SPIRV_PROBE`; builds an empty SPIR-V module with glslang `spv::Builder` and constructs a
`SpirvShaderTranslator` to prove link/compile. Called from `NhlD3D12CommandProcessor::SetupContext`.

### `shared/gpu/hooks/highcut_draw_packet.h`

Wire format only (see section 8). Constants: `kDrawPacketMagic = 'H3DP'`, `kDrawPacketVersion = 12`, `kResolveSidecarMagic = 'H3RV'`. Enums `DrawTopology`, `PacketTexFormat`,
`PacketBlendFactor`, `PacketBlendOp`. Structs: `TexturePacketDesc` (size, format, `fetch_base_addr`, `tex_id`, `array_layers` for cube maps), `SamplerPacketDesc` (raw Xenos filter/clamp values),
`ResolveMarker` (`after_draw`, `dest_addr`, depth flag, source surface key), `DrawPacketHeader` (shader ids, counts, viewport, scissor, blend, depth/stencil/cull, surface identity, index format, `vtx_id`, `idx_id`).
Payload order is documented at the top of the header; any change needs both producer (`nhl_command_processor.cpp`) and consumer (`plume_present.cpp`) updated.

### `shared/gpu/hooks/plume_present.cpp` (compiled; gate `NHL_HIGHCUT_PRESENT`)

An in-process **plume** (third_party RHI) renderer that runs beside the game on its own thread and window. Default backend Vulkan; `NHL_HIGHCUT_PRESENT=d3d12` forces D3D12
(documented to reset the GPU because rexglue already owns a D3D12 device). `HighcutPlumeTick()` (called from the guest present hook) lazily starts `PlumeThreadMain`, which waits for
`kInitAfterGuestFrames` (30) guest presents, then renders one frame per guest present (`RenderClear`, the main per-frame function).
Entry points (all `extern "C"`): `HighcutPlumeTick`, `HighcutPublishTranslatedVS`, `HighcutLivePushDraw`, `HighcutLivePushResource`, `HighcutLiveCommitFrame`.
Structure: `PlumeCtx` (device, swapchain, depth target, by-ID caches `shaderCache`, `texCache`, `layoutCache`, `pipelineCache`, `resourceBytes`, `c5draws`, `c5surfaces`), `RenderableDraw`,
`CreateTexturedDraw` (packet to GPU objects), enum mappers (`toPlumeBlend`, `toPlumeCompare`, `xenosFilter`, ...). Debug: `NHL_HIGHCUT_C5` (replay captured frame from disk),
`NHL_HIGHCUT_LIVE_FEED`, `NHL_HIGHCUT_PERF`, `NHL_HIGHCUT_C5_SHOT=<png>`, `NHL_HIGHCUT_FILMSTRIP=<dir>` and `_EVERY`, `NHL_HIGHCUT_DEBUG_PS`/`_DRAW`, `NHL_HIGHCUT_C5_COMPOSITE`, `NHL_HIGHCUT_NO_COMPOSITE`,
`NHL_HIGHCUT_NO_HUD`, `NHL_HIGHCUT_C5_NOSPLIT`, `NHL_HIGHCUT_C5_OFFSCREEN`, `NHL_HIGHCUT_C5_PRIMARY_PITCH/_DEPTH`, `NHL_HIGHCUT_C5_MINDRAW/_MAXDRAW`, `NHL_HIGHCUT_NOCULL`, `NHL_HIGHCUT_FLIP_FACE`, `NHL_HIGHCUT_NO_SCISSOR`,
`NHL_HIGHCUT_BC5_NO_SNORM`, `NHL_HIGHCUT_C5_CUBE`, `NHL_HIGHCUT_C5_CLEAR`, `NHL_HIGHCUT_C3` (build a test pipeline from the translated VS; `empty` = no descriptor sets). A built-in minimal PNG writer (stored deflate, `WriteImagePNG`) dumps frames without zlib.
Embedded shaders: `shared/gpu/hooks/shaders/triangle.hlsl` (bring-up triangle, `VSMain`/`PSMain`) and `solid.hlsl` (solid orange PS that atomically counts fragments into a UAV, used to prove geometry).
The compiled blobs are generated at build time by plume's shader CMake into `${CMAKE_BINARY_DIR}/shaders` (`CMakeLists.txt`).
Intent per `documentation/archive/plume-exclusive-pivot-plan.md`: eventually make plume the sole renderer; today it is additive scaffolding, all env-gated.
Closing the plume window hides it (the render thread has no exit path). A resize rebuilds the framebuffers but keeps `c5surfaces` (guest-sized; loaded
draws' descriptor sets point at them); while minimised nothing is rebuilt. A texture whose bytes don't cover its footprint is neither copied nor cached.
Packets with `vertex_count` over 2^24 or sampler counts past the packet's end are rejected; an indexed draw never uses more indices than its blob holds.
Known gap: the live-feed id caches (`texCache`, `resourceBytes` here, `s_sentRes`/`s_sentGeo` in the producer) are never evicted.

---

## 10. SPIR-V translator port: `shared/gpu/spirv/`

A port of Xenia's Xenos-microcode-to-SPIR-V translator into the `rex::` namespace, because the SDK ships the headers (`rex/graphics/pipeline/shader/spirv*.h`) but not the `.cc` files. All files carry the Xenia
license header plus a `@modified` note. Bodies are from Xenia commit `95a5c3e` (kVersion-6); the SDK header is a ReXGlue-enhanced kVersion-12 API, so kVersion-12-only features are **not** implemented
(stated in `CMakeLists.txt`). Used by `NhlD3D12CommandProcessor::ProduceLiveDrawPacket` (and `NHL_HIGHCUT_XLAT_TEST`) to turn guest VS/PS microcode into SPIR-V for plume.

| File | Contents |
|---|---|
| `spirv_builder.cc` | `SpirvBuilder` (extends glslang `spv::Builder`): `createQuadOp`, `createNoContractionUnaryOp/BinOp`, etc. |
| `spirv_shader.cc` | `SpirvShader` ctor and `CreateTranslationInstance` (returns `SpirvTranslation`). |
| `spirv_shader_translator.cc` | core: modifications (`GetDefaultVertexShaderModification`, `GetDefaultPixelShaderModification`), `StartTranslation`, `CompleteTranslation`, exec/loop/jump control flow, VS/PS prologue and epilogue, operand load/store, PWL gamma helpers. |
| `spirv_shader_translator_alu.cc` | `ProcessAluInstruction`, `ProcessVectorAluOperation`, `ProcessScalarAluOperation`, `KillPixel`. |
| `spirv_shader_translator_fetch.cc` | vertex and texture fetch (`ProcessVertexFetchInstruction`, `ProcessTextureFetchInstruction`, `FindOrAddTextureBinding`, `FindOrAddSamplerBinding`, `SampleTexture`, `QueryTextureLod`). |
| `spirv_shader_translator_memexport.cc` | `ExportToMemory` (memory export from shaders). |
| `spirv_shader_translator_rb.cc` | render-backend side: `CompleteFragmentShaderInMain`, `LoadMsaaSamplesFromFlags` (EDRAM/blend/ROV-FSI output). Largest file. |
| `spirv_translator_tables.cc` | constant tables the SDK headers declare (`kAluVectorOpcodeInfos`, etc.) but whose definitions the SDK does not export (from `ucode.cc`, `draw_util.cc`). |

Do not reformat these files: they track upstream for easy diffing.

---

## 11. plume smoke test: `shared/gpu/smoke/`

Standalone program, isolated from the main build: `main.cpp` creates a Win32 window, plume device and swapchain, clears the backbuffer and presents.
Usage `plume_smoke.exe [--vulkan] [--frames N]` (N=0 runs until closed); prints "SMOKE OK ..." and exits 0 when headless-verified. `CMakeLists.txt` adds
`third_party/plume` and links `d3d12 dxgi dxguid user32 gdi32`. `_build_smoke.bat` is a Windows batch script with hard-coded absolute paths from another machine
(VS 2022 BuildTools vcvars64, Ninja, source and output folders): edit the paths before use. Not run by the normal build or tests.

---

## 12. Hotkeys (all sources)

| Key | Where | Action |
|---|---|---|
| F1 | `NhlEnhancementsDialog` (`bind_nhl_overlay`) | open/close the menu |
| Guide / PS button | same `OnDraw` | open/close the menu |
| F2 | `bind_nhl_fps_counter` | FPS counter |
| F11 | `bind_nhl_fullscreen` | windowed / last fullscreen kind (the D3D12 beta-live F11 raw-RT dump is a separate `GetAsyncKeyState` poll in the D3D12 CP only) |
| F6 | `bind_nhl_chat_hide` | hide/show chat pop-ups |
| F7 | `bind_nhl_voice_mic` | mute/unmute microphone (saved as `voice_mic_muted`) |
| Open chat (default Enter, also T in menus) / Tab / Esc | `NhlChatDialog` | open box / switch room / cancel |
| F3 / F4 | invite card in a match | accept (leaves game) / decline; F3/F4 also SDK debug/settings overlay when `NHL_DEV_OVERLAYS=1` |
| F9 | `NHL_HOTKEY_CAPTURE` in both CPs | start/stop `.xtr` GPU trace capture |
| F10 | D3D12 beta live only (`NHL_BETA_LIVE_HOTKEY`) | arm the takeover |
| LB / RB | F1 menu | previous / next page |

## 13. Environment variable index (this area)

Settings and runtime: `NHL_DEV_OVERLAYS`, `NHL_PROFILE_NAME`, `NHL_RATING_CARD_TEST`, `NHL_MENU_PROBE`, `NHL_PRESENT_AHEAD`, `NHL_FRAME_CSV`, `NHL_HOTKEY_CAPTURE`.
Vulkan backend: `NHL_VK_BACKEND`, `NHL_VK_BACKEND_OFF`, `NHL_VK_RT_PATH`, `NHL_VK_NO_ATOC_FIX`, `NHL_VK_ATOC_REF`, `NHL_VK_DRAWLOG`, `NHL_VK_DIAG_FILE`, `NHL_VK_SKIP_DXT3|ALPHATEST|BLEND|ADDR`,
`NHL_VK_NET_SKIP|NOBLEND|REF|FORCE_AT|ADDR`, plus the launch-time ones listed under "Backend selection". D3D12/plume variables: see sections 8 and 9
(`NHL_BACKEND`, `NHL_BETA_*`, `NHL_HIGHCUT_*`, `NHL_CAPTURE_*`, `NHL_DUMP_*`, `NHL_INJECT_*`, `NHL_D3D9_TAP`, `NHL_DRAW_TAP`, `NHL_ANIM_CAPTURE`).

---

## 14. Header reference: the four `shared/renderer/core/nhl_*.h` headers (gap fill)

Sections 6, 7 and 8 describe behaviour from the `.cpp` files; this section records what each header itself declares (the public surface other files include).

### `online/client/ui/nhl_chat_overlay.h`

* Includes `rex/ui/imgui_dialog.h` and `online/client/social/chat.h`. Namespace `nhl::ui`.
* Free functions: `ChatFont()` (Bahnschrift 26 px `ImFont*`, null before `AddFont` or if the font is missing), `SetChatLook(int theme, int scale_percent)`
  (theme is an `nhl::ChatTheme`, set from the F1 menu's Chat settings; the chat reads the saved values once at start), `SetChatOpacity(int percent)`,
  `ChatPopupsShown()` / `ShowChatPopups(bool)` (pop-ups of new messages at the bottom left while the box is closed; F6 toggles; saved as `chat_hidden`).
* `class NhlChatDialog : rex::ui::ImGuiDialog`: ctor takes `rex::ui::ImGuiDrawer*`; `static AddFont(ImFontAtlas*)` is called from the app's `OnConfigureFonts`;
  `OnDraw(ImGuiIO&)` dispatches to private `DrawMessages`, `DrawHeader`, `DrawInput`, `DrawVoice` (who is talking).
* Private state: `open_`, `focus_pending_`, `closed_frame_` (the frame the box closed; its Enter must not reopen it), `last_typed_` (ImGui time of last keystroke, for idle close),
  `buffer_[128]` (input buffer, so at most 127 characters here; `nhl::chat::kMaxLength` is the send limit), `messages_` cache keyed by `messages_revision_`,
  `messages_limit_`, `messages_room_`, `seen_[3]` (per-room count when last shown in the open box, for the unread numbers), `game_was_open_`.
* The header comment is the user-facing summary: the configured chat key opens, Enter sends, Esc cancels, controller ignored while open, GAME/GLOBAL tabs online,
  pop-ups hide a few seconds after arriving, styled after the game's menus (navy panels, orange accent, white input bar, Bahnschrift).

### `shared/renderer/core/nhl_graphics_system.h`

* `nhl::graphics::NhlD3D12GraphicsSystem : rex::graphics::d3d12::D3D12GraphicsSystem` with a defaulted ctor/dtor, `std::string name() const override`, and
  protected `CreateCommandProcessor()` returning `std::unique_ptr<rex::graphics::CommandProcessor>` (it builds `NhlD3D12CommandProcessor`, section 8).
* Purpose per its header comment: the "Sprint-1 injection seam" of the renderer plan. The SDK builds the guest GPU front end (ring buffer, PM4 parser, `RegisterFile`, MMIO trap)
  and `CreateCommandProcessor` is the single protected hook choosing which backend receives the decoded `IssueDraw` / `IssueCopy` / `LoadShader` / `IssueSwap` callbacks.
  The comment also says the build itself was the experiment (are the concrete `D3D12CommandProcessor` constructor and protected virtuals exported from `rexruntime.dll`;
  "open question 1" of the plan). The comment's "log-and-delegate" description is the default alpha mode in section 8.

### `online/client/ui/nhl_lobby_pictures.h`

* Includes `rex/ui/imgui_dialog.h`, `rex/ui/immediate_drawer.h`, `imgui.h`. Namespace `nhl::ui`.
* `bool DrawPicture(ImDrawList*, ImGuiDrawer*, const std::string& url, ImVec2 center, float diameter, float alpha = 1)`: a Discord picture (address comes from the match server)
  as a circle; returns false while not downloaded or with no address, so the caller draws the initial. `drawer` creates the texture on first use.
* `void DrawPerson(draw, drawer, name, center, diameter, alpha, ImU32 disc, ImU32 ink, ImFont* font)`: picture by username (online players), else the initial in `ink` on `disc`.
* `void DrawVerifiedBadge(draw, center, diameter, alpha = 1)`: blue seal with a white check.
* `class NhlLobbyPictures : rex::ui::ImGuiDialog` (ctor takes the drawer, stored in `drawer_`; `OnDraw` override). Header comment: it draws what `online/client/lobby/lobby_pictures.h` found,
  in the gap the game left before each name; under every other overlay window; never takes input. `<unordered_map>` is included, the texture cache itself is in the `.cpp`.
* Used by: the chat overlay (`DrawPerson` for voice pills and names, section 6) and the F1 menu (inferred from the shared helpers; check `nhl_overlay.cpp`).

### `online/client/ui/nhl_rating_card.h`

* Includes `online/client/profile/name_tags.h` (type `nhl::name_tags::RankedResult`) and `rex/ui/imgui_dialog.h`. Namespace `nhl::ui`.
* `std::vector<uint8_t> DecodePngResource(int resource, int size)`: a PNG from the exe's resources (`shared/assets/branding/branding.rc.in`) scaled to size x size straight RGBA;
  empty if missing; COM must be initialized.
* `void DrawRankIcon(ImDrawList*, int rank, ImVec2 center, float size, float alpha = 1)`: rank 0 Rookie .. 4 Hall of Fame from the UI atlas; valid only after `AddIcons` ran.
* `class NhlRatingCard : rex::ui::ImGuiDialog`: `static AddIcons(ImFontAtlas*)` (call from `OnConfigureFonts` after every font; puts icons in the atlas and builds it),
  `OnDraw` override, private `struct Shared { atomic<bool> stop; mutex; optional<RankedResult> pending; }` held by `shared_ptr` because the poller (`static Poll(shared_ptr<Shared>)`)
  is not waited for (it may sit in a request of up to 6 s per the comment) and finishes after the card is gone. `shown_` and `shown_at_` hold the displayed result and its start time.
* Header comment behaviour: result from the match server via `online/client/profile/name_tags.h` `LastRanked`, polled every few seconds in an online game and for a while after; only a game counted
  after the game started shows a card. `NHL_RATING_CARD_TEST_LINE` shows made-up ones. `NHL_RATING_CARD_TEST=1` shows the latest counted game at once. (Section 7 has the exact timings from the `.cpp`; the header says "up to 6 s" for a request
  where section 7 passes a 3000 ms argument, so the 6 s figure is the comment's, not verified against the call.)
