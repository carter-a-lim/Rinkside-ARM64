RinkSide for Windows on ARM (ARM64)
===================================

This is the native Windows ARM64 build of RinkSide 0.41.0 (NHL Legacy port):
the game executable, the runtime DLL and the launcher are all compiled for
aarch64-pc-windows-msvc. It is built and tested on a Snapdragon X Elite
laptop with Adreno X1-85 graphics (Vulkan) running Windows 11 ARM64. Other
ARM64 machines and drivers are untested.

This download contains NO game files: you need your own legally dumped copy
of NHL Legacy for Xbox 360 (a raw .iso of the disc).

What's new in 0.41.0
--------------------
- NHL Threes offline: Play > Quick Modes > NHL Threes, arcade three-on-three
  with NHL and PWHL teams, a smaller rink, big hits and MoneyPucks. Pick
  three starters, two substitutes and a goalie, then play to a goal limit
  (default 7) or three periods.
- The December 30 rosters: 137 new teams (30 ECHL clubs, 62 NCAA men's and
  45 NCAA women's programs), updated transactions, ratings and draft picks,
  and the new HUT lineup editor (website, launcher HUT tab, F1 menu).
- Referee announcements at centre ice for penalties.
- Direct renderer: the game now prepares its 315 shader pipelines in the
  background at start (about 13 s on the first launch, about 3 s after that,
  with the pipeline cache in direct_shaders), so the first cutscene shows its
  players and arena at once; the Adreno X1-85 celebration-shader workaround
  and the pacing-thread priority from the ARM64 port are kept.

Requirements
------------
- Windows 11 ARM64 (Snapdragon X / Adreno X1-85 tested)
- A Vulkan-capable ARM64 graphics driver
- About 10 GB of free disk space

Getting started
---------------
1. Extract this zip anywhere (e.g. C:\Games\RinkSide-ARM64) and keep the
   files together - the launcher needs the payload folder next to it.
   SmartScreen may warn about an unrecognized app: More info -> Run anyway.
2. Run RinkSide.exe.
3. Install tab: click "Choose ISO..." and pick your NHL Legacy .iso, choose
   an install folder, then click Install. It takes a few minutes.
   Alternatively, copy payload\nhllegacy.exe and payload\rexruntime.dll into
   an existing install folder (over the x64 nhllegacy.exe / rexruntime.dll).
4. Play tab -> "Play offline" to play on your own, or "Play online" to play
   on the RinkSide server (sign in on the Account tab first). Online play
   needs this newest release: the server only gives a game ticket to the
   newest version, so an older ARM64 zip cannot play online.

Updates
-------
This ARM64 build updates itself from the RinkSide server's ARM64 channel
(/updates/arm64): on every start the launcher checks for a newer ARM64 release
and installs it, the launcher and the ARM64 game program and runtime included.
Settings -> Check for updates checks now. The x64 release and the x64 RinkSide
Setup downloader are separate and are not used by this build.

Known issues in this build
--------------------------
- Online play needs the newest release (0.41.0); any mod you turn on also
  disables online play (the game's own rule).
- Some cutscenes show broken character models.
- The referee sometimes does not come in close enough for the centre dot
  on the faceoff.
- Puck and physics movement can feel off: the game runs uncapped (70-85 fps)
  while the simulation was authored for a 60 Hz tick. Try the FPS cap
  setting at 60.
- Occasional 1-3 s frame-rate collapses during gameplay (Adreno driver/GPU
  bound; not yet fixed).
- Models in wrong spots / twitchy in some scenes.
- FidelityFX (FSR/CAS) is disabled on ARM64; the bilinear path is used.
- ffmpeg.exe (for the intro movies) is the x64 binary running under Windows
  emulation.
- First match with a new team or jersey compiles Adreno pipelines on demand
  (noticeable hitches); later runs use the cached pipelines. The 0.41.0
  preparation covers the menus, the LA/ANA faceoff and Threes; a new team or
  arena is still built on first use and prepared from then on.
- The first launch after installing this build prepares those pipelines for
  about 13 s (the title screen stays at 100-120 fps); later launches take
  about 3 s.

Requirements: you must own NHL Legacy and dump your own copy. This project is
not affiliated with or endorsed by EA or Microsoft. See THIRD-PARTY-NOTICES.txt
for bundled component licenses.
