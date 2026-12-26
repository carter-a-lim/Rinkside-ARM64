RinkSide for Windows on ARM (ARM64)
===================================

This is the native Windows ARM64 build of RinkSide 0.36.4 (NHL Legacy port):
the game executable, the runtime DLL and the launcher are all compiled for
aarch64-pc-windows-msvc. It is built and tested on a Snapdragon X Elite
laptop with Adreno X1-85 graphics (Vulkan) running Windows 11 ARM64. Other
ARM64 machines and drivers are untested.

This download contains NO game files: you need your own legally dumped copy
of NHL Legacy for Xbox 360 (a raw .iso of the disc).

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

Updates - important
-------------------
This ARM64 build does NOT update from the RinkSide server. The public update
channel is x64 only and would replace the ARM64 game with an x64 build, so
the launcher refuses server updates and shows a note on the Settings page.
To update, download a newer RinkSide ARM64 zip from this release page.
Settings -> Check for updates only shows that note; it does not download the
server's x64 release. The official RinkSide Setup downloader is x64 too and
must not be used.

Known issues in this build
--------------------------
- Online play needs the newest release (0.36.4); any mod you turn on also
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
  (noticeable hitches); later runs use the cached pipelines.

Requirements: you must own NHL Legacy and dump your own copy. This project is
not affiliated with or endorsed by EA or Microsoft. See THIRD-PARTY-NOTICES.txt
for bundled component licenses.
