# Direct renderer (`shared/renderer/direct/`)

Our own renderer for the game's graphics commands. It contains no ReXGlue code and does not include ReXGlue
headers. The game still runs on ReXGlue, and the shipping renderer is still the one in
[renderer.md](renderer.md). `direct_renderer=1` in `nhl_enhancements.ini` (beside the game) runs the game with this one instead; it is off by
default, and `NHL_DIRECT_RENDERER=1` or `0` overrides it. The launcher shows it as Settings > Graphics > Graphics engine: Standard or New (Beta).

It has four parts plus a command line tool that runs them on graphics recordings (`.xtr` files, see
`NHL_CAPTURE_TRIGGER` in [renderer.md](renderer.md)):

| Part | Files | Job |
|---|---|---|
| Command reader | `command_reader.*` | Reads the Xbox 360 GPU command packets and keeps the register state for each draw |
| Shader converter | `shader_converter.*` | Turns the console's shader programs into Vulkan GLSL |
| Texture unpacker | `texture.*` | Turns the console's tiled, byte-swapped textures into plain images |
| Renderer | `renderer.*` | Draws with Vulkan 1.3: targets, copies, clears, pipelines, texture and vertex uploads |
| Recording reader | `trace.*` | Reads `.xtr` files, only for the tool |

The hardware is documented by its public descriptions and by the comments in the ReXGlue SDK. We take facts from
there (bit positions, opcode numbers), never code.

## How each part can fail

Written before the code. The check that catches each failure is in the last column.

### Command reader

| Failure | Result | Check |
|---|---|---|
| Wrong packet length or a missed packet | Every later packet is garbage | Each recorded packet must be used up exactly; draw counts match |
| Constants written to the wrong place or not byte-swapped | Wrong shapes and colours | Register hash at every draw equals the shipping renderer's |
| Skipped side effects (read-modify-write, conditional write, load from memory) | State drifts slowly | Same register hash |
| Predicated packets run when they should be skipped, or the reverse | Extra or missing draws | Draw by draw comparison |
| Wrong shader bound | Wrong material | Shader hashes at every draw |
| Unknown packet ignored silently | Hidden differences | Unknown packets are counted and make the tool fail |
| Damaged or cut off recording | Crash | Bounds are checked on every read; the tool stops with the file offset |

### Shader converter

| Failure | Result | Check |
|---|---|---|
| Unknown instruction or control flow | Missing effect | Conversion fails with the instruction; every recorded shader must convert |
| Wrong operand (swizzle, negate, absolute, relative) | Wrong geometry or colour | Same inputs run on the GPU and in the SDK's CPU interpreter, outputs compared |
| Second operation reads the first one's result | Rare wrong values | Same comparison |
| `0 * infinity` gives NaN (the console gives 0) | Black or flickering pixels | Same comparison, inputs include zeros |
| Vertex format unpacked wrongly | Exploded meshes | Same comparison on the recorded vertex data |
| Loop count or loop address wrong | Broken skinning | Same comparison, on shaders with loops |
| Invalid SPIR-V | Driver crash | `spirv-val` on every module |

### Texture unpacker

| Failure | Result | Check |
|---|---|---|
| Wrong tiling or pitch | Scrambled picture | Unpacked images equal the shipping renderer's; contact sheet by eye |
| Wrong byte order | Wrong colours or block noise | Same |
| Wrong mip address, or small mips read outside their shared tile | Shimmering at distance | Every mip level is compared with the level above it, scaled down |
| Size read past the end of memory | Crash | Bounds are checked before unpacking |
| Format not handled | Missing texture | Unknown formats make the tool fail |

### Drawing

Written down before the code:

| Failure | Result | Check |
|---|---|---|
| A state the renderer does not know (format, primitive, copy mode, several colours) | Something missing or wrong | It is counted and named; any makes `render` fail |
| Wrong Vulkan use | Works here, breaks on another card | `render` runs with the validation layer; any message makes it fail |
| Contents of console video memory reused under another layout | Garbage or leftovers from an older pass | Reported when a pass starts on contents another layout wrote and no clear covers it |
| Clear applied to the wrong place or time | Old frame shines through | Picture compared with the shipping renderer's |
| Texture or vertices changed after a draw already used them | Draw shows the later data | Same picture check, on the last of several frames |
| Copy to a texture not found when sampled | Reads stale guest memory | `render` counts samples of a copied address that did not use the copy |
| Both screen halves drawn in one go although their draws differ | Objects missing in one half | Picture must be identical with and without it |
| Wrong viewport, half pixel, culling, depth or blending | Shifted or missing objects | Picture check |
| Runs out of ring or table space | Crash or wrong draws after a while | `render` repeats the recording many times |

### In the game

| Failure | Result | Check |
|---|---|---|
| A packet runs past the end of the command ring | Garbage state, then a hang | Malformed packet count in the log stays 0 |
| A wait that never ends, or ends too early | Hang, or the CPU overwrites data in use | Match plays through; hang watchdog |
| Fences or interrupts missed or sent before the data they guard is read | Hang, flicker | Same; data is copied when the draw is read, before the fence |
| Memory changes missed (page watched too late, or never again) | Old textures, exploding meshes | Watch first, then copy; pictures of the same moment against the shipping renderer |
| Watching costs more than drawing | Slower than the shipping renderer | Graphics thread time per frame in `[nhl-vk-fps]` |
| Memory changes between two draws of one frame that use the same page | First draw shows the second one's data | Counted: `page changed within a frame` |
| Memory of a copied picture reused for a normal texture | Old picture shown on another object | Writes to a copy's own pages end the copy |
| Copies the CPU reads never reach guest memory | Black or wrong helmets and goalie gear | Pictures of players and goalie |
| Shaders compile while playing | Stutter | Compiled on other threads and saved; draws wait only while gear is painted |
| Known pipelines not saved, because closing the window ends the process at once | Every launch compiles everything again | Saved while playing; second launch in `tools/e2e/shader_start_test.ps1` starts with them |
| Half a file saved, a damaged one, or one from another version | Crash (the driver believes its cache) or wrong shaders at start | Written under another name first; size, version and a hash of the contents are checked |
| Preparing holds back a pipeline the picture needs now | Things missing for longer than before | What a draw asks for goes first; `late` and `left_out` in the log |
| Preparing slows the start or the menus | Longer start, stutter in the menus | Start-up time and worst menu frame with and without, same test |
| The driver crashes on a prepared pipeline | The game dies at every launch | `direct_shaders/preparing` counts unfinished tries; after three in a row nothing is prepared for a day |
| A shader in the list is not in the player's files (mod, other version) | Wrong shader | The program's hash must match, else it is left out |
| Queue used by two threads at once | Device lost | Submit under the SDK's queue lock |
| Picture handed over before its work is submitted | Tearing, black frames | Same submission draws the frame and the shown picture |
| Memory or descriptors grow during a long session | Crash after some matches | Counts in the log over a full match |
| The card's fast writable memory is full or missing | Crash at start or in a long session | `render` with `DIRECT_TOOL_NO_FAST_MEMORY=1`: normal memory is used, the picture is the same |
| A device without the needed features | Crash at start | Checked first; falls back to the shipping renderer |
| `shaderc_shared.dll` missing | Pictures without most objects | A small shader is compiled first; falls back |
| The driver crashes while starting | The game never opens again | `direct_shaders/starting` is left behind; the next launch uses the shipping renderer |

## State

Draws whole frames of four recordings (menu and three match scenes), and runs in the game with
`NHL_DIRECT_RENDERER=1`. Tested on one card (RTX 4090, Windows). Not tested: Linux, the Steam Deck, AMD and Intel.
macOS has no Vulkan, so the Mac build does not have it.

Online matches on one PC (2026-12-27, Rust servers, one-minute periods): this renderer on both copies, on one of them, and
on neither. All reached the end screen with both results in, and the game state was the same on both copies in every tick of
live play (2,420 per match).

Average picture difference from the shipping renderer, of 255: menu 0.000, match1 0.024, match2 0.032, match3 0.005.
What is known to differ:

- **Goal net.** The shipping renderer replaces the console's alpha to mask with a hard alpha test, so a distant net
  disappears. This one draws the console's pattern. References are made with `NHL_VK_NO_ATOC_FIX=1`, which turns the
  replacement off; the nets are then the same.
- **Soft shadows.** RinkSide's option of that name (`shadow_filter_linear`, on by default) blends neighbouring depths of
  the shadow maps where the game asks for single values. Both renderers support it, and it can be switched while playing.
  In match3 it causes stripes on the player's sleeve and collar, in both. References are made without it
  (`NHL_VK_SHADOW_FILTER=0`); `DIRECT_TOOL_SOFT_SHADOWS=1` turns it on in the tool. With it on in both, match3 differs by
  0.006. The advanced "Shadow softness" slider (`shadow_softness`) has no effect here.
- Single pixels along edges.

Easy to get wrong, found by comparing pictures: a clear in depth-only mode must leave colour alone; the sampler's level
bias is part of the answer when a shader asks for the level, and must be taken out there; the console's first of two
samples is Vulkan's second; with several samples, inputs are taken at the centroid when the register says so.

### In the game

`shared/renderer/core/nhl_direct_backend.cpp` connects the renderer to the game. It is the only file that includes both
ReXGlue headers and the renderer.

- **Commands.** `DirectCommandProcessor` takes the place of the SDK's command processor and hands the command ring to
  `CommandReader`. If the card lacks a needed feature, the shader compiler is missing or the
  renderer can't start, the shipping renderer starts instead and the log says so.
- **Going back.** When the player's setting chose this renderer (not `NHL_DIRECT_RENDERER`) and it doesn't work, the game
  writes `direct_renderer=0` and `direct_renderer_failed=1`, and the launcher says so. That happens when it can't start,
  when the graphics device is lost, and when the last launch ended without showing 60 frames (the file
  `direct_shaders/starting` is then still there; closing the game normally removes it).
  `tools/e2e/engine_fallback_test.ps1` checks it with four starts.
- **Memory.** `MemoryWatch` write-protects pages the renderer has copied, so that a write by the game marks them as
  changed. Each caught write is slow, so memory and textures that change in nearly every frame are not watched but
  copied whenever new commands arrive.
- **Copies for the CPU.** `DirectCommandProcessor::CpuReads` normally skips copies over
  `NHL_VK_READBACK_MAX_LEN` (3,000,000 bytes) to avoid waiting for the GPU on every frame. For pro photos
  and equipment, [composite_readback.cpp](../shared/media/composite_readback.cpp) temporarily sets
  `readback_resolve_ignore_size_gate` until the game can read the pixels. This includes the 1280×720 frame
  (3,686,400 bytes) cropped for Live the Life and EASHL portraits, and 1024×1024 custom jerseys. Otherwise
  the game can save leftover bytes as the portrait. An already damaged photo needs a new capture.
  On Windows, run `tools\e2e\pro_head_test.ps1 -Out out\pro-direct -Env 'NHL_DIRECT_RENDERER=1,NHL_TEST_P1_ENV=NHL_VK_SS=1.5'`
  to check the shared capture path via Edit Pro and inspect the saved PNG. For Live the Life, apply a player
  appearance change and check Career Statistics before and after reloading the career.
- **Shaders** are compiled on worker threads and saved in the folder `direct_shaders`, or `NHL_DIRECT_SHADERS`. A draw
  whose shader is not ready is left out. Compiling needs `shaderc_shared.dll` beside the game. Everything drawn with
  before is made again when the game opens, behind the intro and menus (a few seconds): `known.bin` lists the pipelines
  with their programs, `pipelines.bin` is the driver's own cache. What a draw needs goes first. A first launch uses the
  list in `known_pipelines.inc`, which holds no programs, only where they are in the player's own files; make it with
  `tools/build/known_pipelines.py <game folder> <known.bin>...`. `NHL_DIRECT_PREPARE=0` turns preparing off. Test:
  `tools/e2e/shader_start_test.ps1`.
- **Showing frames.** The window's own thread shows each frame, which takes Windows 1 ms or more. The next frame is
  drawn meanwhile, and waits just before it is handed over, so none is lost. Waiting after the hand-over, as the
  shipping renderer does, was about 20% slower when the two were switched every quarter second in a match. More
  swapchain images and `NHL_PRESENT_AHEAD=2` do not help; the second loses frames.
- **Sending work.** The window's thread also holds the GPU queue during that time. Work is therefore sent from the SDK's
  submission thread. Sent directly, each frame waited 0.9 ms (up to 3 ms on a slow card) for the queue.
- **Log.** `idle_ms` is time without commands from the game, `present_wait_ms` time waiting for the window. `[nhl-vk-fps]` has the same fields for both renderers. `[nhl-direct] per frame` counts draws, uploads and
  caught writes once a second.

Slot 0 of every texture table holds a permanent blank texture. Draws with an unset texture read slot 0, and when it
could be freed the card hung about 9 s into play.

When comparing speed, use live play only: menus, stoppages and replays are capped at 143 fps for both renderers.

### Speed

Processor and GPU time for one run of a recording (2 swaps, 2 to 3 scenes), RTX 4090, 720p, with the cost of reading the
recording taken out:

| Recording | Graphics thread, shipping | Direct | Whole process, shipping | Direct | GPU, shipping | Direct |
|---|---|---|---|---|---|---|
| match1 | 10.8 ms | 4.7 ms | 18.9 ms | 4.8 ms | 14.1 ms | 1.7 ms |
| match2 | 8.1 ms | 2.7 ms | 18.8 ms | 2.7 ms | | |
| match3 | 7.4 ms | 3.4 ms | 16.3 ms | 3.4 ms | 11.5 ms | 2.3 ms |

In a live match (the same seeded match, computer against computer, seven seconds of uncapped play per run, RTX 4090,
means of five runs of each renderer at 720p and two at the other resolutions):

| Resolution | Fps, shipping | Direct | Graphics thread per frame, shipping | Direct | Whole process per frame, shipping | Direct |
|---|---|---|---|---|---|---|
| 720p | 321 | 462 | 2.11 ms | 1.35 ms | 11.4 ms | 9.0 ms |
| 1080p | 253 | 382 | 2.32 ms | 1.34 ms | 13.8 ms | 9.1 ms |
| 1440p | 181 | 377 | 2.34 ms | 1.23 ms | 18.2 ms | 8.9 ms |
| 4K | not possible | 341 | | 1.37 ms | | 9.5 ms |

The shipping renderer stops at 1440p (`NHL_VK_SS_ALLOW_UNSAFE`).

All of the tables here except the next one were measured before the SDK patch `exclusive-only-if-allowed`
([build-and-sdk.md](build-and-sdk.md)), which removed a wait in the NVIDIA driver from every frame. The
same match in borderless at 1440p, before and after it:

| Renderer | Fps before | After |
|---|---|---|
| Direct (three runs each) | 373 | 663 |
| Shipping (two runs each) | 156 | 266 |

Exclusive fullscreen still has the wait (about 350 fps with the direct renderer).

On slower hardware, imitated on the same PC (one match each, so differences under about 15% mean nothing). The card was
held at 510 MHz and half memory speed with `nvidia-smi -lgc 510,510 -lmc 5001`, which leaves about a quarter of its
speed. A real GTX 1070 is somewhat slower than that, and a Steam Deck's GPU has about a tenth of the slowed card's power:
only the processor side of the second table (4 cores, 8 threads, 2.2 GHz) resembles a Deck.

| Slowed card | Fps, shipping | Direct |
|---|---|---|
| 720p | 131 | 307 |
| 1080p | 88 | 297 |
| 1440p | 60 | 250 |
| 4K | not possible | 159 |

| Slowed card and processor | Fps, shipping | Direct |
|---|---|---|
| 720p | 131 | 292 |
| 1440p | 58 | not measured |
| 4K | not possible | 163 |

Clocks below about 510 MHz are reported but do not make the card slower.

A replay is harder on the shipping renderer than the game is: recorded memory arrives between draws and makes it
upload and split passes. In a live match it needs 2.2 to 2.8 ms on the graphics thread and 1.8 ms on the GPU per frame,
so the gain in the game is smaller. GPU time is the busy share Windows reports, times the length of a run.

## Tool

Needs the Vulkan SDK, with its `Bin` folder on `PATH`.

```
cmake -G Ninja -S shared/renderer/direct -B out/dr/tool -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build out/dr/tool
direct_tool draws <recording.xtr> [reference]
direct_tool shaders <output folder> <recording.xtr>...
direct_tool results <recording.xtr> <shader reference>
direct_tool textures <output folder> <recording.xtr> [texture reference]
direct_tool memory <recording.xtr> <draw> <file>
direct_tool survey <recording.xtr>
direct_tool render <recording.xtr> <picture.png> [repeats] [shader folder] [no-validation]
direct_tool bench <recording.xtr> <shader folder> <seconds> [read]
python shared/renderer/direct/tool/compare.py <reference.png> <picture.png> <difference.png> [allowed average]
```

`shared/renderer/direct/tool/check.sh <direct_tool> <recordings> <references> <output>` runs all checks on all
recordings and writes `report.txt`.

Every check ends with a line starting with `PASS` or `FAIL`, and returns 0 or 1.

- `draws` reads the commands. With a reference file it compares the draw arguments, both shaders, all context
  registers and all shader constants of every draw with the shipping renderer's.
- `shaders` converts every shader the recordings draw with, compiles it and runs the SPIR-V validator. The GLSL is
  written to the output folder.
- `results` runs the converted shaders on the GPU with the inputs of the reference file and compares every output.
  Textures read as 0 on both sides, so this covers arithmetic, constants, control flow and vertex formats, not
  sampling, screen-space derivatives or the final position transform.
- `textures` unpacks every texture the draws sample and writes contact sheets (PNG) to the output folder. With a
  reference file it compares every mip level and cube face of every texture constant with the same blocks read
  through the SDK's layout functions. Pictures the GPU draws itself are left out: what memory holds for them depends
  on when the shipping renderer copies them back. It also lists mips that look unlike the level above. The few it
  finds are mostly 1x1 levels and are like that in the game's files.
- `render` draws the recording, with the validation layer unless told otherwise (set `VK_LAYER_PATH` to the SDK's `Bin`),
  and saves what the last swap shows. For debugging: `DIRECT_TOOL_STOP=<draws>` stops early, `DIRECT_TOOL_COPIES=1` also
  saves every copied picture, `DIRECT_TOOL_SKIP=<pixel shader hash>` leaves out the draws with that shader,
  `DIRECT_TOOL_SCALE=<halves>` draws at a higher resolution (2 is 720p, 3 is 1080p, 4 is 1440p, 6 is 4K).
  `DIRECT_TOOL_TIMES=1` prints the GPU time of each kind of pass, `DIRECT_TOOL_NO_FAST_MEMORY=1` acts as if the card had
  no fast writable memory.
- `compare.py` (needs Pillow and numpy) compares two pictures and saves both next to their difference.
- `survey` lists the passes, copies and state a recording uses; `DIRECT_TOOL_DRAW=<n>` prints one draw's shaders,
  constants and textures.
- `bench` prints processor time per run, and how long the driver took to accept the submissions. With `read` it only reads the recording, to subtract that. The game prints the
  same numbers with `NHL_REPLAY_BENCH=<runs>`, and its reading cost with `NHL_REPLAY_LOAD_ONLY=1` added.
- `memory` saves guest memory and registers at one draw, for looking into a difference.

To make reference files, replay the same recording in the game with `NHL_REPLAY_XTR=<recording.xtr>`,
`--async_shader_compilation=false`, and `NHL_DRAW_REFERENCE=<file>`,
`NHL_SHADER_REFERENCE=<file>` or `NHL_TEXTURE_REFERENCE=<file>`. For the reference picture (`<name>.png`) add
`NHL_VK_NO_ATOC_FIX=1` and `NHL_VK_SHADOW_FILTER=0`, and take the `replay_frame.png` it writes.

### The SDK's interpreter has bugs

`NHL_SHADER_REFERENCE` uses the SDK's `ShaderInterpreter`, which gets three things wrong. Build the game that writes
the reference with `shared/renderer/direct/tool/reference-interpreter.patch` applied to the SDK, or `results`
reports differences that are not ours:

- Unsigned packed vertex values are not shifted down to their position.
- The position of the first packed component is never set, so signed values are shifted by a random amount.
- The absolute value flag of constants is ignored (the SDK's shader translator does honour it).

The shipping renderer uses the interpreter only to estimate how much of the screen a draw covers.
