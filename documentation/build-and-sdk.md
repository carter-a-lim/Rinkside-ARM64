# Build system, ReXGlue SDK patches and codegen

How RinkSide is built: the toolchain, `CMakeLists.txt`, the scripts under `tools/`, the pinned and
patched ReXGlue SDK (`sdk/*.patch`, `tools/build/setup_sdk.ps1`), the code generator that turns the
game's `default.xex` into `generated/`, and the build caches. The whole-system picture is in
[architecture.md](architecture.md). This page covers the Windows game (Clang, Ninja and MSVC libraries).
Linux runs that build through Proton or Wine. See [Apple Silicon](macos.md) for the native Metal build.

The build has three stages, in this order:

1. **SDK**: fetch the public ReXGlue SDK at a pinned commit, apply `sdk/*.patch`, build and install it (`setup_sdk.ps1`, `_ffx_sdk_configure.bat`, `_ffx_dll_build.bat`, `_ffx_sdk_build_install.bat`).
2. **Codegen**: run `rexglue.exe codegen nhllegacy_manifest.toml` on the vanilla `default.xex`. This writes `generated/` (about 181-185 recompiled `.cpp` files, `nhllegacy_init.h`, `rexglue.cmake`).
3. **Game**: CMake configure and build `nhllegacy.exe` against the SDK install (`_game_ffx_build.bat` dev, `_build_vk_opt.bat` optimized, `_build_vk_pgogen.bat` / `_build_vk_pgo.bat` PGO).

## Shared engine sources

Register gameplay, saves, rules and online logic in
[tools/build/engine.cmake](../tools/build/engine.cmake). The Apple Silicon and
Vulkan clients both consume the core and game groups. The minimal D3D target
continues to use only the core group. Keep rendering, platform services and
SDK-specific generated code in the platform configurations. The shared
[Opus dependency](../tools/build/opus.cmake) pins the same codec for both devices.

Mac configuration checks the gameplay and client directories for unassigned
C++ files. If it fails, put the new source in the combined list. For a genuinely
platform-specific implementation, classify it in
[the Mac configuration](../tools/build/macos/engine.cmake) and describe its
counterpart. This catches omitted files. It cannot detect a conditional inside
a shared file or prove that two machines stay synchronized at runtime.

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Clean-machine setup walkthrough | `documentation/bootstrap.md` ("Build order (first time)") |
| Older developer guide (partly stale paths) | `documentation/archive/dev-readme.md` |
| Fetch, pin and patch the SDK | `tools/build/setup_sdk.ps1` (`$Pin`, `$patches`) |
| The SDK pin | `bd9b51918faa71f962fa38af6d5f744af9aba2ce` (v0.8.1.31-dev, nightly-20260603), `setup_sdk.ps1` parameter `-Pin` |
| Add a new SDK change | add `tools/sdk/rexglue-<name>.patch` and append it to `$patches` in `setup_sdk.ps1` (order matters; patches stack on the same files) |
| Change the SDK's precompiled Vulkan shaders | only the 1.5x ones live as source: edit `tools/sdk/shaders-1_5x/src`, run `tools/sdk/shaders-1_5x/build.ps1` (needs the Vulkan SDK; writes `generated/`), re-run `setup_sdk.ps1` (step 2b copies them). See renderer.md 3.1 |
| Shared build environment (paths, vcvars, ccache, mirrors) | `tools/build/_env.bat` |
| Configure the SDK | `tools/build/_ffx_sdk_configure.bat` |
| FidelityFX DLL (Visual Studio generator, one time) | `tools/build/_ffx_dll_build.bat` |
| Build and install the SDK | `tools/build/_ffx_sdk_build_install.bat [Release]` |
| Dev build of the game | `tools/build/_game_ffx_build.bat` -> `out/build/win-amd64-vk-ffx/nhllegacy.exe` |
| Optimized build | `tools/build/_build_vk_opt.bat configure`, then `tools/build/_build_vk_opt.bat` -> `out/build/win-amd64-vk-opt` |
| PGO profile | `tools/build/_build_vk_pgogen.bat`, `tools/e2e/pgo_capture.ps1` -> `tools/build/pgo/nhllegacy.profdata`, used by the optimized build |
| Build caches and the junction "view" | `tools/build/build_view.ps1`, `tools/build/_env.bat` (`RINKSIDE_CACHE_DIR`, `RINKSIDE_BUILD_VIEW`), `documentation/workflows/build-speed.md` |
| CMake options and the source list | `CMakeLists.txt` (`NHLLEGACY_SOURCES`, `NHLLEGACY_VULKAN_BACKEND`, ...) |
| Precompiled header and its exceptions | `CMakeLists.txt` last block (`_nhl_no_pch_regex`), `shared/app/pch_fixup.h`, `documentation/workflows/build-speed-src.md` |
| Codegen config | `nhllegacy_manifest.toml` |
| Functions the scanner missed | `nhllegacy_functions.toml`; finders `tools/re/find_missing_indirect_targets.py`, `tools/re/find_missing_materialized_targets.py` |
| Where the recompiled code is documented | this file, "generated/ and codegen" |
| Fetch plume / XenosRecomp, ffmpeg | `tools/build/fetch_thirdparty.ps1`, `tools/release/fetch_ffmpeg.ps1` |
| CMake presets | `CMakePresets.json` (generic, no Vulkan; see below) |
| CI | `.github/workflows/ci.yml`, `ci-linux.yml` (no game build) |

## Toolchain and prerequisites

From `documentation/bootstrap.md` (verified there against the public SDK on 2026-07-06):

| Piece | Notes |
|---|---|
| ReXGlue SDK source | <https://github.com/rexglue/rexglue-sdk> (BSD-3), fetched by `setup_sdk.ps1` into `third_party/rexglue-sdk` |
| Vanilla `default.xex` | You provide it. Any folder holding the vanilla xex works (an extracted dump or a builder install's `game/`). The builder hash-validates it. |
| Visual Studio 2022 Build Tools | "Desktop development with C++". `_env.bat` finds `vcvars64.bat` under BuildTools, Community, Professional, Enterprise (both Program Files roots), or `VCVARS64`. |
| LLVM/Clang 20+ | Standalone preferred (`C:\Program Files\LLVM`); `_env.bat` puts it ahead of the VS-bundled clang on PATH. |
| CMake 3.25+, Ninja | on PATH |
| Vulkan SDK | LunarG; dev used 1.4.350.0. `_env.bat` honours `VULKAN_SDK`, else takes the last folder under `C:\VulkanSDK`. |
| Git for Windows | its CA bundle (`%ProgramFiles%\Git\mingw64\etc\ssl\certs\ca-bundle.crt`) is used as `CMAKE_TLS_CAINFO` by `CMakeLists.txt` so FetchContent HTTPS works |
| Rust 1.92+ | for `launcher/` and `online/rust`: the launcher, setup and installer (`launcher/build.ps1`) and the servers and tools (`cargo build --release --workspace` there) |
| .NET 8 SDK | only for `online/blazeserver` |

`_env.bat` defines: `REPO_ROOT`, `REXGLUE_SDK_SRC` (`%REPO_ROOT%\third_party\rexglue-sdk`),
`REXGLUE_SDK_BUILD` (`...\out\build\win-amd64-ffx`), `REXGLUE_SDK_INSTALL`
(`...\out\install\win-amd64-ffx`), `REXGLUE_FFX_PREBUILT` (`...\out\ffx-prebuilt\vk`), `VULKAN_SDK`,
`VCVARS64`, `RINKSIDE_CACHE_DIR`, `CCACHE_ARGS`, `THINLTO_LINK_FLAGS` and local git mirrors. Only
`REXGLUE_SDK_SRC` is overridable as an env var before the call (the other three are always derived
from it); everything else can be set beforehand where the script tests `if not defined`.

## First-time build order

(`documentation/bootstrap.md` steps 1-6; run from the repo root.)

```bat
powershell -ExecutionPolicy Bypass -File tools\build\setup_sdk.ps1   :: 1. clone, pin, patch the SDK; fetch plume and XenosRecomp
tools\build\_ffx_sdk_configure.bat                                   :: 2. first run downloads FidelityFX and may fail at the FFX step: expected
tools\build\_ffx_dll_build.bat                                       :: 3. build amd_fidelityfx_vk.dll once with the VS generator
tools\build\_ffx_sdk_configure.bat                                   :: 4. reconfigure (imports the prebuilt FFX)
tools\build\_ffx_sdk_build_install.bat                               ::    build + install SDK (Release and RelWithDebInfo)
third_party\rexglue-sdk\out\install\win-amd64-ffx\bin\rexglue.exe codegen nhllegacy_manifest.toml   :: 5. emit generated/
tools\build\_game_ffx_build.bat                                      :: 6. configure + build the game
```

Smoke test the dev build: `set NHL_VK_BACKEND=1` then
`out\build\win-amd64-vk-ffx\nhllegacy.exe --game_data_root "<install>\game"`. Codegen must run
before the first game configure because `CMakeLists.txt` does `include(generated/rexglue.cmake)`.
After a manifest or XEX change refresh with
`cmake --build out\build\win-amd64-vk-ffx --target nhllegacy_codegen` (see the build-view caveat
below before running cmake directly).

## `CMakeLists.txt`

Project `nhllegacy` (C and CXX; C is enabled for plume's embedded shader blobs), C++23. Top of file:

- `CMAKE_TLS_CAINFO` is set to Git for Windows' CA bundle when present (Opus/glslang FetchContent).
- With Clang, `-Xclang -fno-pch-timestamp` is appended to the PCH create/use options so precompiled headers are byte-identical across checkouts and ccache can reuse them.
- `include(generated/rexglue.cmake)` brings the SDK boilerplate: `rexglue_setup_target`, the `nhllegacy_codegen` target, `REXGLUE_ENTRYPOINT_GENERATED_SOURCES`, `REXGLUE_ENTRYPOINT_INCLUDE_DIR` (all from generated code, not tracked).

Both online builds call `rinkside_guest_math()` after SDK target setup. It force-includes
`online/client/netplay/det_log2.h` in generated sources so Windows, Wine and native Mac
use the same [vector log2](game/simulation-and-netplay.md#3-determinism-hooks).
This replaces the optional `NHLLEGACY_DET_LOG2` setting. Reconfigure and rebuild both clients together.

### Options and cache variables

| Name | Default | Meaning |
|---|---|---|
| `NHLLEGACY_VULKAN_BACKEND` | OFF | The "real" game build. Defines `NHL_HAVE_VULKAN_BACKEND=1` and adds nearly every file in `online/client/`, the overlay, netplay, voice, observers, determinism patches, crash reports. Needs an SDK built with `REXGLUE_USE_VULKAN=ON`. **All build scripts turn it ON.** With it OFF only the base list is built (no online mode, no overlay). |
| `NHLLEGACY_IMPORT_TRACE` | OFF | Compile `shared/diagnostics/import_trace.gen.cpp` (`NHL_IMPORT_TRACE=1` at runtime logs first calls of guest imports). Regenerate with `tools/codegen/gen_import_trace.py` after adding an import override. |
| `NHLLEGACY_BUILD_TRACE_TOOLS` | ON | Build `nhl-trace-replay` (`tools/replay`), Windows only. |
| `RX2FFI_LIB` | empty | Rust static lib from a private sibling repo (runtime `.dds` -> `.rx2`); `_build_vk_opt.bat` / `_build_vk_pgo.bat` pass it from the `RX2FFI_LIB` environment variable (a build dir keeps its cached value). If missing a warning prints and loose `.dds` overrides are off; defines `NHLLEGACY_HAVE_RX2FFI=1` when present. |
| `NHLLEGACY_REQUIRE_RX2FFI` | OFF | ON in `_build_vk_pgo.bat`, and in `_build_vk_opt.bat` when `RX2FFI_REQUIRE=ON` (`release.ps1` sets it and configures every time): the configure fails when `RX2FFI_LIB` does not name an existing file, so a release cannot silently ship without loose `.dds` overrides; `release.ps1 -NoTextureOverrides` builds one without them by choice. |

### Targets

| Target | Output | Notes |
|---|---|---|
| `nhllegacy` | `nhllegacy.exe` (WIN32 subsystem, `shared/assets/windows/rinkside.rc`) | The game. Links `rexglue_setup_target`, plume, SPIRV (glslang), `snappy*.lib` from the SDK, `ws2_32`, `winhttp`, `winmm`, `windowscodecs`, `ole32`, `dbghelp`, Opus. POST_BUILD copies `tools/release/vendor/ffmpeg/ffmpeg.exe` beside it if fetched. |
| `nhl-trace-replay` | `.xtr` replay tool | `tools/replay`; shares `nhl_graphics_system.cpp` and `nhl_command_processor.cpp`. |
| `plume` (static lib) | | `add_subdirectory(third_party/plume)`; unconditional. |
| `nhllegacy_codegen` | | From `generated/rexglue.cmake`; re-runs codegen. |

### Source groups in `NHLLEGACY_SOURCES` (always built)

`favorite_team_probe`, `favorite_schedule`, `language`, `account`, `http_session`, `name_tags`,
`name_tag_hooks`, `lobby_pictures`, `live_score`, `chat`, `chat_filter`, `chat_hooks`, `main`,
`kernel_stubs`, `diag_hooks`, `vp6_bridge`, `present_grade_compat` (defines the `present_grade_*`
cvars because the SDK-side colour-grade pass was never captured in the title patch; the shader is
`shared/renderer/shaders/nhl_grade.comp`), `cpu_affinity`, `shared/gpu/hooks/d3d9_resources.cpp`,
`shared/gpu/hooks/anim_capture.cpp`, `anim_decode`, `shared/gpu/hooks/plume_present.cpp`,
`shared/gpu/hooks/highcut_spirv_probe.cpp`, `shared/gpu/spirv/*.cc` (a port of Xenia's Xenos-to-SPIR-V
translator, upstream Xenia `95a5c3e`, "kVersion-6" reconciled to the SDK's "kVersion-12" header),
`union_device`, `loose_tree_device`, `injection_registry`, `shared/renderer/core/nhl_graphics_system.cpp`,
`shared/renderer/core/nhl_command_processor.cpp`, `tools/replay/src/xtr_player.cpp`,
`tools/replay/src/image_dump.cpp`. `shared/gpu/hooks/d3d9_tap.cpp` is not compiled (it overrides the same
symbols as `d3d9_resources.cpp`; "only one may be compiled"). Under `WIN32` also
`shared/frontend/branding_assets.cpp`, `shared/frontend/modern_team_assets.cpp` and two configured `.rc` files
(`branding.rc.in`, `logos.rc.in` embed the PNGs from `shared/assets/`).

Inside `if(NHLLEGACY_VULKAN_BACKEND)` (the shipping build): `shared/renderer/core/nhl_vk_backend.cpp`,
`nhl_overlay.cpp`, `nhl_chat_overlay.cpp`, `nhl_rating_card.cpp`, `nhl_lobby_pictures.cpp`;
`input_block`, `dev_pad`, `fast_boot`, `dev_bench_seed`, `netplay`, `netplay_hooks`, `det_clock`,
`thread_probe`, `menu_probe`, `profile`, `voice`, `voice_wasapi`, every `online/client/*.cpp` except the
generated import tracer and `gmc32_patched.gen.cpp` (that one is included), `spectate_ui`,
`overtime`, `shootout_camera`, `camera_probe`, `camera_director_lock`, `composite_readback`,
`pro_unlocks`, `dev_watch`, `crash_report`, `audio_probe`, `cpu_sampler`, `score_probe`,
`frame_pacing`, `freelist_lock`, `shader_seed`, `sim_sync_jobs`, `sim_camera_gate`, `sim_rng`,
`heap_guard`, `script_stack_guard`. Opus 1.5.2 is fetched with `FetchContent` (URL hash pinned) and
linked statically.

### Third-party fetched at configure or by scripts

| Dependency | How | Pin |
|---|---|---|
| ReXGlue SDK | `tools/build/setup_sdk.ps1` | commit `bd9b5191...` |
| plume RHI (`third_party/plume`) | `tools/build/fetch_thirdparty.ps1` (called by `setup_sdk.ps1`) | `4f556be1531698174a597e7e0a215c22d3238a24` |
| XenosRecomp (`tools/xenos_recomp`) | same script | `990d03b28a27b50277ee5d8d942e1c5f873869d1` |
| glslang | `FetchContent` in `CMakeLists.txt` | tag `14.3.0`; `_env.bat` redirects the GitHub URL to a local mirror |
| plume's DXC binaries | plume's own CMake (`dxc-bin`) | mirrored the same way |
| Opus | `FetchContent` | 1.5.2, SHA256 pinned |
| ffmpeg (VP6 bridge) | `tools/release/fetch_ffmpeg.ps1` | BtbN LGPL static build into `tools/release/vendor/ffmpeg` (git-ignored, ~109 MB) |

**glslang patch at configure time.** glslang 14.3.0's `Builder::createAccessChain` takes its result
type from stateful access-chain state; Xenia's translator calls it statelessly and hit a `NoResult`
assert. `CMakeLists.txt` rewrites `SPIRV/SpvBuilder.cpp` in the fetched glslang (guarded by the
marker `nhl high-cut P-3`, idempotent) to compute the type from base and offsets. glslang's own
caller is unaffected. This belongs to the superseded high-cut path but is still on the configure
path.

### Precompiled header

`target_precompile_headers(nhllegacy ...)` precompiles `generated/default/nhllegacy_init.h` (4 MB,
about 130,000 `DECLARE_REX_FUNC` lines), common SDK headers and 15 STL headers for the hand-written
sources only. Generated sources skip it (`SKIP_PRECOMPILE_HEADERS`), so their compile commands and
ccache keys are unchanged. Sources in `_nhl_no_pch_regex` (account, chat, cpu_affinity,
cpu_sampler, dev_watch, favorite_schedule, image_dump, injection_registry, live_score,
modern_team_assets, name_tags, netplay, nhl_lobby_pictures, nhl_rating_card, plume_present,
present_grade_compat, shader_seed, spirv_builder, vp6_bridge, windowed_app_main_win) compile without
it because the PCH changed their code. The rest get `shared/app/pch_fixup.h` force-included (records which
copy constructors thrown standard exceptions need; clang's Microsoft ABI does not store that in a
PCH). After editing the PCH list delete `CMakeFiles/nhllegacy.dir/cmake_pch.hxx.pch` in the build
dir. Details and measurements: `documentation/workflows/build-speed-src.md`.

In `RelWithDebInfo` the generated sources get `-gline-tables-only` (stack traces keep names and
lines; locals and types are dropped).

### Other build facts

- `set_source_files_properties(... INCLUDE_DIRECTORIES ...)` adds `third_party/rexglue-sdk/thirdparty/tomlplusplus/vendor` for `favorite_schedule.cpp`, `name_tags.cpp`, `account.cpp` (they include `json.hpp` from there).
- The renderdoc header dir under the SDK include tree is added so `rex/ui/renderdoc_api.h` finds `renderdoc_app.h`.
- `shared/renderer/shaders/nhl_grade_cs.h` is the grade shader precompiled to SPIR-V words (`const uint32_t nhl_grade_cs[]`); no game source includes it (only a comment in `present_grade_compat.cpp` names it) because the SDK-side pass that would use it is missing. `nhl_grade.comp` is its source.

## `CMakePresets.json`

Version 6 presets: hidden bases `windows-base` and `linux-base` (generator Ninja, `clang`/`clang++`
or `clang-20`/`clang++-20`, binary dir `out/build/<preset>`, conditional on host OS) and ARM64 bases
that add `-march=armv8-a`. Visible presets: `{win,linux}-{amd64,arm64}-{debug,release,relwithdebinfo}`
with matching build presets. **They set neither `CMAKE_PREFIX_PATH` nor `NHLLEGACY_VULKAN_BACKEND`,
so they do not produce the shipping game.** The canonical builds ("vk-ffx", "vk-opt", "vk-pgo")
have no preset: the `.bat` scripts configure them directly (`documentation/archive/dev-readme.md`, `documentation/archive/current-status.md`).

## Build scripts (`scripts/_*.bat`, `build_view.ps1`)

Always run from the repo root or by full path; each calls `_env.bat` first. `*.bat` files are CRLF
(`.gitattributes`); an LF `.bat` mis-parses `^` continuations.

| Script | Does | Output / build dir |
|---|---|---|
| `_env.bat` | Environment: finds vcvars64, Vulkan SDK, LLVM; defines the variables above; sets `CCACHE_ARGS` (ccache launcher with `cache_dir=%RINKSIDE_CACHE_DIR%\ccache;max_size=20G;depend_mode=true;sloppiness=pch_defines,time_macros`) and `THINLTO_LINK_FLAGS` (`/lldltocache`, 10 GB cap, `/opt:lldltojobs=all`); makes mirror clones of glslang and dxc-bin under `%RINKSIDE_CACHE_DIR%\git` and redirects their URLs with `GIT_CONFIG_COUNT` | exits 1 if no Vulkan SDK or no vcvars |
| `_ffx_sdk_configure.bat` | Configures the SDK: Ninja Multi-Config (Debug; Release; RelWithDebInfo), clang, `-march=x86-64-v3 -flto=thin`, lld, C++23, `REXGLUE_USE_D3D12=ON`, `REXGLUE_USE_VULKAN=ON`, `REXGLUE_ENABLE_FIDELITYFX=ON`, `REXGLUE_FIDELITYFX_BACKEND=vk`, `REXGLUE_FIDELITYFX_PREBUILT_DIR=%REXGLUE_FFX_PREBUILT%`, `REXGLUE_ENABLE_TRACY=OFF`, `REXGLUE_ENABLE_PERF_COUNTERS=OFF`, install prefix `win-amd64-ffx`. Deletes a poisoned cache that set `CMAKE_GENERATOR_PLATFORM` (Ninja rejects it) but keeps `_deps`. | `third_party/rexglue-sdk/out/build/win-amd64-ffx` |
| `_ffx_dll_build.bat` | Builds `amd_fidelityfx_vk.dll` out of tree with the Visual Studio 2022 generator (`FFX_API_BACKEND=VK_X64`) in `%USERPROFILE%\_ffxbuild\vk` (short path: FFX shader-permutation rule files nest ~145 characters deep and MSBuild fails past MAX_PATH 260), then copies DLL and `.lib` into `REXGLUE_FFX_PREBUILT`. `FFX_BUILD_DIR` overrides. | `...\out\ffx-prebuilt\vk` |
| `_ffx_sdk_build_install.bat [Release]` | Builds and installs Release (`rexruntime.dll`, no `rd` suffix, the shipped runtime) then RelWithDebInfo (`rexruntimerd.dll`, what the dev build links); the argument `Release` stops after the first. | `...\out\install\win-amd64-ffx` |
| `_sdk_build_rexruntime.bat` | Builds only the Release `rexruntime` target (A/B tests); no install | `...\out\win-amd64\Release\rexruntime.dll` |
| `_game_ffx_build.bat` | Dev build. Re-runs itself through `build_view.ps1`; configures only a new build dir (Ninja re-runs CMake by itself afterwards; delete the dir to change options): `-G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo`, clang, `-fuse-ld=lld` plus ThinLTO cache flags (required: the SDK's static libs are LLVM bitcode that `link.exe` cannot read), ccache, `CMAKE_PREFIX_PATH=SDK install`, `NHLLEGACY_VULKAN_BACKEND=ON`; builds target `nhllegacy` | `out/build/win-amd64-vk-ffx` |
| `_build_vk_opt.bat [configure]` | Optimized build, with the PGO profile when `tools/build/pgo/nhllegacy.profdata` exists. Release base with flags overridden to `-O3 -DNDEBUG -march=x86-64-v3 -flto=thin`, lld, ccache; packager and trace tools OFF. Without `RX2FFI_LIB` it warns; with `RX2FFI_REQUIRE=ON` (as `release.ps1` sets) the configure fails instead. `configure` argument only configures; no argument builds `nhllegacy`. Prints `CONFIGURE_EXIT=n` / `BUILD_EXIT=n`. Goes through the view. | `out/build/win-amd64-vk-opt` |
| `_build_vk_pgogen.bat [configure]` | PGO stage 1: same base plus `-fprofile-generate` and `-DNHL_PGO_INSTRUMENT` (C++ only); no ThinLTO (instrumentation plus LTO is slow and unnecessary). Runs slower by design. The instrumented exe flushes its profile on Exit Game, on `OnShutdown`, after `NHL_PGO_DUMP_AFTER=<seconds>`, or once the file named by `NHL_PGO_DUMP_FILE` exists. Builds in place (no view). | `out/build/win-amd64-vk-pgogen` |
| `_build_vk_pgo.bat [configure]` | Older separate PGO build (`_build_vk_opt.bat` now covers it): `-fprofile-use=%REPO_ROOT%/pgo/nhllegacy.profdata` plus ThinLTO; warnings for unprofiled/out-of-date silenced; packager ON, trace tools OFF; requires `RX2FFI_LIB` (`NHLLEGACY_REQUIRE_RX2FFI=ON`); builds `nhllegacy` and `nhl-legacy-builder` so both link the same runtime DLL. Builds in place (no view). | `out/build/win-amd64-vk-pgo` |
| `_build_vkffx_incr.bat` | Calls `_game_ffx_build.bat` (incremental dev build alias) | |
| `_build_vk.bat` | DEPRECATED shim (2026-06-17): the plain non-FFX `-vk` build is retired; calls `_game_ffx_build.bat` | |
| `_build_beta.bat`, `_build_highcut_ffx.bat` | Stale: hard-coded `e:\Repositories\nhl-legacy-recomp` paths; reference build dirs that were deleted in the 2026-06-17 consolidation. Do not use. | |
| `_anim_compile.bat` | Configures the dev dir and compiles only `shared/gpu/hooks/anim_capture.cpp.obj` (a compile check) | |
| `build_view.ps1 <script.bat> [args]` | Runs a build script through the junction view (below) | |

PGO: `_build_vk_opt.bat configure` uses `tools/build/pgo/nhllegacy.profdata` when it exists, so `release.ps1` does too;
`NHL_PGO=0` (set for the configure) builds without it. To capture a profile: `_build_vk_pgogen.bat configure`,
`_build_vk_pgogen.bat`, then `tools\e2e\pgo_capture.ps1 -GameRoot <game> -Profile <dir>` (unattended: two seeded
CPU-vs-CPU matches with the menus on the way and the pause menu; about 5 minutes). The profile holds execution counts, no
game data. CMake (`NHLLEGACY_PGO_PROFILE`) decides at configure time:
- no profile: the normal build, no message.
- a profile this clang cannot read (corrupt, or written by a newer LLVM): a warning, then the normal build.
- the profile's `.id` file (clang major version, names and sizes of the generated sources) does not match: a warning, and the
  profile is still used. Clang checks each function's control-flow hash and drops the counts of changed ones, which
  are then built as without a profile. Recapture after a codegen change or a clang upgrade.

Static functions are named without their source path (`-static-func-full-module-prefix=false` in both builds), so a profile
fits any checkout and the build view. PGO is given to the game target only, not to the vendored libraries. It changes
no floating-point flag; `tools\e2e\determinism_check.ps1 -Exe <normal> -Exe2 <pgo>` proves both builds play the same match
and must pass before a release with a new profile.

Measured 2026-12-23 (i5-13420H, RTX 2050, 640x360 lowest settings, same source with and without the profile, interleaved runs,
same match): simulation CPU per tick -10.1% +- 4.2% (3 runs a side), and -9.1% +- 8.7% with the game limited to 4 logical
processors (5 a side). Fps rose 1.4% (near the 144 Hz display rate) and 3.9% (not significant). Same match on seeds 3, 5
and 7, over 2700 ticks each.

**ISO volatile was dropped** (`-fno-ms-volatile` for `generated/`, 2026-12-22; never measured in the game). On Windows clang
gives volatile acquire/release meaning, so no guest register can move across a guest load or store. The flag lifts that,
but the generated code relies on it: `lwsync`, `sync` and `eieio` emit nothing (504 sites), and 84,207 vector accesses, 802
`lwarx`/`ldarx` loads and 128 `dcbz` clears are not volatile at all. It would need codegen changes for all of them,
too large a threading risk for lockstep play.

**Never `-march=native`.** On an AMD dev box it enables SSE4a and LLVM then emits `EXTRQ`/`INSERTQ`,
which raise `#UD` (0xC000001D) on Intel CPUs (commit `49e6650`, from an end-user crash dump). All
builds use the portable floor `-march=x86-64-v3` (AVX2/BMI/MOVBE), so the game and `rexruntime.dll` need a CPU with AVX2
(Haswell / Excavator or later). Nothing in the game can check this: the DLL's own start-up code runs before
the exe's, and either may already use AVX2. On an older CPU the game ends with 0xC000001D and no report; the
launcher (Rust, built without `target-cpu`) is the place to check before it starts the game.

Optimized-build facts (`documentation/archive/dev-readme.md`): the shipped runtime DLL is the SDK's Release config
(Tracy and perf counters off, `REXGLUE_ENABLE_TRACY=OFF`); the FFX build makes `rexruntime`
hard-import `amd_fidelityfx_vk.dll`, so the game needs it beside its exe or the loader fails
with `STATUS_DLL_NOT_FOUND` (`0xC0000135`); `tools/release/package_online.ps1` copies it from the SDK
install's `bin/`.

### Build variants at a glance

| Variant | Script | Build type and flags | Used for |
|---|---|---|---|
| dev ("vk-ffx") | `_game_ffx_build.bat` | RelWithDebInfo, line tables only for generated code, ThinLTO-bitcode link | day-to-day iteration, tests, rigs |
| opt ("vk-opt") | `_build_vk_opt.bat` | Release `-O3 -march=x86-64-v3 -flto=thin` | the shipped release (`tools/release/release.ps1`), benchmarks |
| pgogen | `_build_vk_pgogen.bat` | Release `-O3 -march=x86-64-v3 -fprofile-generate -DNHL_PGO_INSTRUMENT` | capture a profile |
| pgo | `_build_vk_pgo.bat` | opt flags plus `-fprofile-use` | the perf lever; v0.1.0 shipped the PGO flavour (`documentation/archive/dev-readme.md`) |
| FFX | all of the above | SDK always built with FidelityFX (`REX_HAS_FIDELITYFX_SDK`); FSR/CAS is opt-in at runtime (`present_effect`, default `bilinear`) | |
| legacy D3D12 | presets only | `NHLLEGACY_VULKAN_BACKEND` OFF, `NHL_VK_BACKEND_OFF` at runtime | reference/A-B only |

## The build view and caches (`documentation/workflows/build-speed.md`)

Why: every worktree builds from the same absolute path so that object files and link inputs are
byte-identical across checkouts and the caches hit.

- `build_view.ps1` points a junction (default `<drive>:\rinkside-view`, env `RINKSIDE_BUILD_VIEW`; value `off` builds in place) at the checkout being built and re-runs the `.bat` through it. A lock file `<view>.lock` serializes builds (waits up to 60 minutes; message `[view] waiting ...`). `RINKSIDE_IN_VIEW=1` is the loop guard.
- Game scripts that use it: `_game_ffx_build.bat`, `_build_vk_opt.bat`. PGO scripts do not.
- Caches live in `RINKSIDE_CACHE_DIR` (default `%LOCALAPPDATA%\rinkside-build-cache`): `ccache\` (20 GB), `thinlto\` (10 GB), `git\*.git` mirrors of glslang and dxc-bin. `CCACHE_DISABLE=1` bypasses ccache. Cache settings are baked in at configure: delete the build dir after installing or removing ccache.
- Mirrors are never refreshed; if CMake or plume moves glslang/dxc-bin to a new tag run `git -C <dir>\git\<name>.git fetch` once.
- **Caveats.** An existing build dir configured at the checkout path keeps building there; delete `out\build\<dir>` once to move it onto the view (CMake refuses to reconfigure a dir created at another path). Do not run `ninja` or `cmake --build out\build\<dir>` by hand: `build.ninja` names sources by the view path, so a direct build compiles whichever checkout the view points at (check `(Get-Item <view>).Target`). Script arguments containing spaces break; a checkout on `C:` cannot create the default lock at the drive root (`documentation/archive/status-2026-11-29.md` known bugs). Embedded `__FILE__` paths name the view, not the checkout.
- Measured (i7-8700K, `documentation/workflows/build-speed.md`): new-worktree first build opt 563 s to 31 s, dev 551 s to 24 s; one-line change opt 186 s to 12 s; cold clean build ~545 s (dominated by the 183 generated files at -O3, ~4,000 CPU-seconds).

## `nhllegacy_manifest.toml`

The ReXGlue codegen project file (header: "Generated by ReXGlue v0.8.0 on 2026-06-04").

| Key | Value / meaning |
|---|---|
| `[project] name` | `nhllegacy` (file prefix of generated files, `nhllegacy_init.h`) |
| `[project] sdk_version` | `0.8.1` |
| `[project] game_root` | Defaults to `out/game` under the checkout. Keep local overrides out of commits. |
| `[entrypoint] file_path` | Defaults to `out/game/default.xex`. Update both paths together when changing the dump location. |
| `[entrypoint] out_directory_path` | `generated/default` (all output goes here) |
| `[entrypoint] includes` | `["nhllegacy_functions.toml"]`: merged function declarations |
| `[entrypoint] setjmp_address` | `0x830801C0`: EA CRT `setjmp`. Optional hook slot check at `0x83E022E0` (statically zero), then a full save of f14-f31, r13-r31, VMX128. Before this entry the recompiler treated the hook's `bnectr` as a block terminator and dropped the save body, so setjmp returned its r3 (nonzero) and every caller took the "longjmp returned an error" path: boot self-destruct. (`tools/sdk/rexglue-codegen-bcctr-tail-fix.patch` fixes the scanner side of the same issue generally.) |
| `[entrypoint] longjmp_address` | `0x8307E1B0`: matching restore (`lfd f14,0(r7)...`, `ld r13,0x98...`) |

## `nhllegacy_functions.toml`

`[functions]` table: `0xADDR = { name = "sub_ADDR" }` lines declaring guest functions the codegen
scanner did not find on its own. 327 entries, hand-curated and appended after boot fatals of the form
"Call to invalid or unregistered function at guest address 0x...". Sections by header comment:

| Block | Origin |
|---|---|
| First five (`0x82E902A0`, `0x82EC5338`, `0x82E80F78`, `0x82E5EE98`, `0x826FFF50`) | unconditional-branch (tail-call) targets the scanner missed, one reached only indirectly after the IGA ad stream was disabled, one a runtime-computed target found during `.big` mount |
| "data-referenced (vtable/callback-table) code targets" | `tools/re/find_missing_indirect_targets.py`: scans `.rdata` / `.data` pointers into code with a conservative prologue and boundary filter (code range `0x82450000`-`0x8398E530`; `.rdata` `0x82000400` size `0x3B03CC`; `.data` `0x83990000` size `0x472800`); trailing comment lists the data references |
| Batch 2 (2026-06-04) | `tools/re/find_missing_materialized_targets.py`: `lis`/`addi` or `lis`/`ori`-materialized function pointers (runtime-installed callbacks, vtable thunks, job continuation labels); found after a boot fatal at `0x827747D0` |
| Batch 3 (2026-06-04) | on-ice path vtable thunks without an `mflr` prologue; crash repro: an on-ice test load calling invalid `0x82D042D8` |

`tools/re/missing_targets.toml` and `tools/re/materialized_targets.toml` are raw finder outputs
(`materialized_targets.toml` is UTF-16, from a PowerShell redirect). The finder scripts read a flat
decompressed image (`xex extract` output) and the generated `nhllegacy_register.cpp` (`SetFunction`
lines); their default paths are the original developer's. To add a function: append a line, then
rerun codegen. The image base is `0x82000000`, image size `0x1EA0000` (used by `NHL_DUMP_IMAGE`).

## `guest_stacks.txt` (sample in `documentation/re/evidence/`)

A captured diagnostic, not an input to the build. Written by the guest call-stack sampler in
`shared/diagnostics/diag_hooks.cpp` (`DumpGuestStacksOnce`, gated by the compile-time constant `g_stacks_on = false`;
flip and rebuild to use). The sample (`documentation/re/evidence/guest_stacks.txt`) is one snapshot ("snapshot A (t=30s)", 28 guest threads):
`tid=XXXX name='' lr=<return addr> r1=<stack ptr>` then `stack: a <-b <-c ...` (each entry the saved LR
of the next frame up). Annotate addresses with `tools/re/annotate_guest_stacks.py <nhllegacy_register.cpp>
guest_stacks.txt` (finds the nearest preceding `sub_` function). Thread names are empty in the dump;
common tail `83074164 <-00000000` is the guest thread entry. Recurring leaf return addresses are
`8289D810` (threads parked in a wait helper, inferred), `830676E4`, `827FA9C8`/`827FA914`.

## `generated/` and codegen

`rexglue.exe codegen nhllegacy_manifest.toml` (the exe is in the SDK install `bin/`) lifts the PPC
image to C++ and writes under `generated/default/`:

| File | Content |
|---|---|
| `nhllegacy_recomp.<N>.cpp` (about 181-185) | the recompiled functions, each `sub_XXXXXXXX` (about 130,000 functions; 13.4 million lines in total) |
| `nhllegacy_init.h` | 4 MB: `DECLARE_REX_FUNC` for every function, `PPCImageConfig`, memory macros (`REX_LOAD_U32`, `REX_STORE_U32`, `REX_CALL_INDIRECT_FUNC`, ...), the global-lock helpers (`ppc_global_lock_depth_`, generated from the SDK template `resources/templates/codegen/init_h.inja`) |
| `nhllegacy_register.cpp` | function registration (`SetFunction(0xADDR, ...)`) |
| `rexglue.cmake` | CMake boilerplate: `rexglue_setup_target`, `nhllegacy_codegen`, `REXGLUE_ENTRYPOINT_*` |

All generated code is git-ignored (`/generated/`, about 374 MB) and must never be edited; regenerate.
Everything the project changes about game behaviour lives in `offline/`, `online/client/` and `shared/` as strong overrides of the
weakly-defined generated functions (see [re/hooking-guide.md](re/hooking-guide.md)), never in
`generated/`. Notes:

- Codegen takes ~22-25 CPU-seconds with `tools/sdk/rexglue-codegen-parallel.patch` (was 963 CPU-seconds / 18-39 minutes), output byte-identical; an unchanged rerun touches no file, so a rebuild stays incremental.
- Re-run codegen after: a manifest or functions-toml change; applying or changing `rexglue-codegen-bcctr-tail-fix.patch` or `rexglue-global-lock-depth.patch` (they change emitted code).
- A stale `generated/` from another SDK build mismatches `PPCContext` layout; never mix.
- `tools/release/release.ps1` links `generated\` and `third_party\` as junctions from `NHL_DEV_TREE` because git does not hold them.
- `documentation/reference/nhl12-decomp-reference/recompilation/` (ABI fork, import surface, runtime) is the background reading.

## `tools/sdk/` patches

The ReXGlue SDK is pinned at `bd9b5191` and patched by 40 `rexglue-*.patch` files in `tools/sdk/`. `setup_sdk.ps1` applies
40 of them in the order below (the title patch first). The patches stack on the same files, so they
are checked against a scratch git index, not one by one against a partly patched tree; only files
that differ from the patched index are rewritten (a top-up keeps the SDK rebuild incremental), and
files with edits that are not from the patches abort the run (discard with `git checkout -- <file>`
and re-run). Idempotent: "all N patches already applied - OK".

After pulling changes under `tools/sdk/`, other PCs run `tools\build\setup_sdk.ps1`, rebuild and reinstall the SDK
(`_ffx_sdk_build_install.bat`), and rerun codegen if a codegen/template patch changed.

Runtime knobs are SDK cvars (set by `shared/app/nhllegacy_app.h` or the command line) or environment
variables read inside the SDK.

| # | Patch (`tools/sdk/rexglue-...`) | What it changes in the SDK | Why |
|---|---|---|---|
| 1 | `vulkan-nhl-legacy-bd9b519` (title patch) | FFX: `cmake/rexglue_fidelityfx.cmake` imports a prebuilt `amd_fidelityfx_<backend>.dll/.lib` via `REXGLUE_FIDELITYFX_PREBUILT_DIR` instead of building in-tree; `rexglue_install.cmake` installs those files; `src/system/CMakeLists.txt` makes `REX_HAS_FIDELITYFX_SDK` PUBLIC on `rexruntime` (ABI: `Presenter` layout depends on it). Texture: BC5 signed pair (`BC5_SNORM`) for equipment normal maps; `exp_adjust` read from fetch-constant word 3 not word 4 (`spirv_translator_fetch.cpp`; `SpirvShaderTranslator::kVersion` bumped to 14 to invalidate cached SPIR-V); VP6 fix: non-tiled `k_8` textures whose guest row pitch exceeds the packed host pitch are repacked with a GPU multi-region buffer copy instead of the load shader; shadow maps: cvars `shadow_filter_linear` (bilinear on `k_24_8` depth) and `shadow_softness` (0-4 blur passes via `vkCmdBlitImage` through a half-resolution scratch, `SoftenDepthShadowLevel0`); `NHL_VK_SHADOW_PROBE`. Readback: `NHL_VK_READBACK_MODE` (none/fast/some/full), size-gated readback `NHL_VK_READBACK_MAX_LEN`, `NHL_VK_RB_STATS`. Device selection prefers a discrete GPU (`vulkan_provider.cpp`). | Jersey name/number font atlas (lod_bias -0.75) sampled at ~2^-12 and blacked out; green speckle on goalie equipment; green blocks in VP6 movie chroma planes; hard "striped" shadows; GPU drain per resolve was the dominant CP stall (framebuffer-class resolves are GPU-consumed only; small runtime-composited equipment textures need CPU readback); builds with clang + Ninja cannot use upstream FFX CMake |
| 2 | `codegen-bcctr-tail-fix` | `function_scanner.cpp`: a conditional `bcctr` (`bnectr`/`beqctr`) no longer ends a block; the fall-through is scanned (upstream `10cf1ad`, postdates the pin) | Conditional indirect branches silently dropped the rest of a function (also why the manifest has a `setjmp_address`) |
| 3 | `netplay-clock` | `Clock::set_guest_tick_source(fn)` and `Clock::QueryRealGuestTickCount()` in `chrono/clock.h`, `core/clock.cpp`; guest vblank generation uses real time | Deterministic lockstep: every peer reads identical guest time per frame (`online/client/netplay/netplay.cpp`, `online/client/netplay/det_clock.cpp`) while vblanks keep firing in real time |
| 4 | `guest-vblank-rate` | cvar `guest_vblank_rate` (0-1000 Hz, restart-required; 0 = the video mode's rate) in `graphics_system.cpp` | NHL Legacy caps itself through the D3D present interval, which only flips on guest vblanks, so this bounds its frame rate (`shared/performance/frame_pacing.cpp`) |
| 5 | `vulkan-perf` | No unread "some"-mode resolve copies; optional async occlusion queries (cvar `vulkan_async_occlusion_queries`, default off: NHL Legacy waits on some results and hitched more); Vulkan-on-D3D12 devices ("Microsoft Direct3D12...") ranked last; `NHL_VK_GPU_PROFILE=1` per-draw GPU timestamps; `NHL_VK_RT_TRACE=<seconds>` EDRAM claim trace; fewer constant re-uploads (rewritten-with-same-value constants skipped) and register lookups | CPU/GPU cost of the command processor |
| 6 | `vblank-precise-timer` | The guest vblank thread sleeps on a high-resolution waitable timer (Windows 10 1803+) instead of `Sleep(1)`; sleeps until the next deadline instead of polling | Uneven frame pacing at high frame-rate caps (up to 1000 Hz uncapped) |
| 7 | `vk-async-submit` | `VulkanDevice::EnqueueSubmission` worker: command-buffer replay (`DeferredCommandBuffer::TakeStream/ExecuteStream`) and `vkQueueSubmit` run in order on a background thread; `REX_VK_ASYNC_SUBMIT=0` disables; fences read unsignalled until the job ran | The replay alone was ~a quarter of the command-processor thread |
| 8 | `cp-cpu-round2` | `timer_queue.cpp` blocking wait strategy (sleep, then spin near the deadline); bulk register-range writes (shader constants as one byte-swapping copy) and unchanged-constant skip in `ExecutePacketType0`; no per-draw vector allocation in `SharedMemory::RequestRanges` | The timer thread spun at half a core; per-register virtual calls; heap traffic |
| 9 | `vk-texture-descriptor-reuse` | Texture descriptor sets reused when a draw's bindings (counts and image infos) are unchanged, tracked by `written_texture_set_*` | Allocating and writing a set per draw |
| 10 | `cp-wait-stats` | `REX_CP_WAIT_STATS=1` logs what `WAIT_REG_MEM` packets wait on | Diagnosing command-processor stalls |
| 11 | `early-vblank` | `rex::graphics::RequestEarlyGuestVblank()`: fire the next guest vblank now | Uncapped: a flip queued just after a vblank otherwise waits a whole period (`shared/performance/frame_pacing.cpp`) |
| 12 | `present-prefer-mailbox` | cvar `vulkan_prefer_present_mode_mailbox` (default false): mailbox ahead of immediate where offered | Immediate windowed on NVIDIA goes through a slow copy path (gaps up to 412 ms vs 41 ms); set true by the game unless `NHL_VK_PRESENT_IMMEDIATE` |
| 13 | `rt-skip-overwritten-transfers` | cvar `skip_transfers_into_full_overwrites` (default true, hot-reload): `RenderTargetCache::SetNextDrawPixelShader`, `DrawExtentEstimator` rectangle detection; skip EDRAM-to-RT copies a full-screen clear rectangle overwrites; `NHL_VK_RT_TRACE` shows the draw | The game clears small targets at 4x MSAA between 2x passes over the same EDRAM |
| 14 | `display-modes` | `VK_EXT_full_screen_exclusive` (`rex::ui::vulkan::SetFullscreenExclusive`, `RetryFullscreenExclusive`); refused exclusive mode stays borderless for the session; checks that the monitor is on the rendering GPU; the keyboard/mouse driver gives back the app's cursor visibility (auto-hide) | Windowed / borderless / exclusive fullscreen (`NhllegacyApp::OnCreateDialogs`) |
| 15 | `vk-pipeline-log` | `REX_VK_PIPELINE_LOG=1`: command-thread time of new shaders and pipelines, presents skipped while one compiles | Pipeline compile hitches |
| 16 | `vk-vertex-buffer-recheck` | `SharedMemory::invalidation_generation()` and `IsRangeValid()`; cached vertex buffers rechecked after CPU writes | The draw path skipped buffers whose fetch constant was unchanged and drew stale vertices |
| 17 | `shmem-stats` | `REX_SHMEM_STATS=1`: once a second, per-frame averages of guest-memory uploads, write-protection calls, invalidations, render passes ended | Measuring shared-memory cost |
| 18 | `vk-hoist-uploads` | `REX_VK_HOIST_UPLOADS=1` (opt-in, default off): `DeferredCommandBuffer::CmdHoistSlot/AddToHoistSlot` run guest-memory upload copies before the render pass when no earlier draw reads those bytes | Halves render passes ended (~120 to ~47/frame) but showed no measurable frame-rate change on an RTX 4090; kept for GPUs where pass breaks cost more |
| 19 | `protect-new-pages-only` | `MakeRangeValid` arms write protection only for pages that become valid | Re-arming already-watched pages walked three heaps under the global lock |
| 20 | `vk-stencil-bit-transfer` | `render_target_cache.cpp`: a depth source in stencil-bit mode now tests the source stencil (`packed = source_stencil[0]`) | NVIDIA (no `VK_EXT_shader_stencil_export`): every stencil bit pass wrote its bit, so transferred stencil became 0xFF and the scoreboard's masked panels showed through |
| 21 | `imgui-texture-access` | `ImGuiDrawer::immediate_drawer()` accessor | The overlay makes textures while the game runs (`online/client/ui/nhl_lobby_pictures.cpp`) |
| 22 | `codegen-parallel` | `FunctionGraph::notifyFunctionAdded` keeps a jump-target index (`unresolvedJumpSources_`); `cleanupAbsorbedGapFills` sorts by base and walks back; `CodegenWriter::write` removes old files only after writing and skips unchanged ones | Two all-pairs scans dominated codegen (name is older than the fix; nothing runs in parallel). Detail: `documentation/workflows/build-speed-codegen.md` |
| 23 | `xma-decoder-fixes` | Upstream XMA fixes backported: decode kicked contexts inline (`29eaa8a`), loop-wrap garbage and dropped loop-end frame (`e5c3554`), flush ffmpeg buffers on context release (`a7638a5`), last 192 loop samples (`f24299f`), drop the previous wave's MDCT tail on recycle (`f96d31a`) | Robotic/buzzy gameplay audio after stoppages |
| 24 | `xma-output-valid` | `output_buffer_valid` cleared only when a decode pass filled the ring (upstream `bd833a2`) | NHL Legacy's source voice (`sub_825B7C00`) treats equal offsets plus not-valid as a FULL 6144-byte ring and replayed it (~430 rewinds in 5 minutes): robotic effects |
| 25 | `fullscreen-exclusive-alttab` | Only ask for exclusive mode while the window is in front; release it before the swapchain is retired; never present with a refused exclusive swapchain; no old-swapchain hand-over to or from an exclusive one | Alt-tab out of exclusive fullscreen lost the device (crash) |
| 26 | `global-lock-depth` | Template `resources/templates/codegen/init_h.inja`: `ppc_global_lock_depth_()` (thread-local); `mfmsr` reads the thread's own depth instead of taking the lock. **Rerun codegen after applying.** | ~25% of the sim tick waited on the global lock which `mfmsr` took just to read a counter; every `lwarx/stwcx.` free-list operation locked twice (`documentation/archive/perf-cpu-notes.md`: tick -12-14%) |
| 27 | `timer-queue-hires` | Timer thread sleeps the last 1.5 ms on a high-resolution timer instead of spinning | The 1 ms `KeTimeStampBundle` timer put every deadline in the spin tail: a full core |
| 28 | `presenter-resize-during-paint` | `Presenter` defers a surface resize/monitor change that arrives during `PaintFromUIThread` until after the paint; the paint drops its frame if the swapchain was replaced | Reconnecting mid-paint destroyed the swapchain being painted (crash on alt-tab or display change) |
| 29 | `audio-device-fallback` | SDL audio driver: if WASAPI cannot open, try DirectSound, else run silent consuming frames at the device rate | Title crashed at boot on machines whose output device failed to open |
| 30 | `no-resize-mid-paint` | SDL input driver pumps events via `CallInUIThreadDeferred` always | `SDL_PumpEvents` dispatched `WM_SIZE` of a minimize under an ImGui drawer mid-paint (device lost) |
| 31 | `xma-zero-output-buffer` | `XmaContext::Work` returns early for a context with 0 output blocks or null buffer | Integer divide by zero in `RingBuffer::set_read_offset`; the title enables such contexts while setting up/tearing down voices |
| 32 | `intel-no-dynamic-rendering` | Intel proprietary Windows driver: `dynamicRendering` forced off (render passes instead) | `vkCmdBeginRendering` crash in `igvk64.dll` (UHD 630, driver 101.3111) |
| 33 | `sdl-gamepads-on-ui-thread` | Gamepads opened and closed only on the UI thread; guest threads apply axis/button events and leave adds/removes queued | Prod 0.24.x crashes (DualSense, Switch Pro, 8BitDo): device setup ran on a guest thread's stack in the middle of an XInput call |
| 35 | `sdl-player-one-slot` | SDL input driver: a new pad takes the first free slot (not SDL's player index, i.e. its Windows XInput slot); a real pad (SDL joystick type `GAMEPAD`) arriving takes slot 0 from a guitar, drum kit, wheel, stick or dance pad; a real pad's button press takes slot 0 when it is empty, not a real pad, or never pressed since added (`SwapSlotsLocked`, keystroke state reset; no SDL call off the UI thread). Log: `SDL: player 1 and player N swapped devices.` E2E: `tools/e2e/late_controller.ps1` | A pad plugged in after start (or after a guitar/keyboard/virtual pad) came in as player 2; the game signs in only user 0, so the player got "error connecting to Xbox servers" and could not reach RinkSide |
| 37 | `rosetta-vdswap-scalar-zero` | `VdSwap_entry` (`xboxkrnl_video.cpp`) builds its 64-dword swap packet on the stack and writes it into the guest ring buffer with 32-bit volatile stores, instead of `Zero()` plus `as_array` writes (which compiled to 256-bit AVX `vmovups` stores) | Under Rosetta (Apple Silicon Macs running the game through Wine) a write fault on an AVX store can't be resumed (`rosetta error: unexpectedly need to EmulateForward on a synchronous exception`): the ring page is write-watched, the store faulted, and the guest render thread died, freezing the game mid-match |
| 38 | `rt-cheaper-passes` | Host render target path, same pixels with fewer passes. `forward_constant_depth_clears`: a D24S8 depth buffer a rectangle has just cleared to one value is cleared in the next render target too, not copied. `claim_only_rectangle_rows`: a rectangle draw leaves the tile rows above it where they are. `direct_host_resolve` (existing cvar, now used by Vulkan at 1x): 8888 and D24S8 resolves go from the image to shared memory without the EDRAM buffer. All of it only on Intel integrated GPUs unless cvar `cheaper_render_target_passes` (`auto`, `on`, `off`) says otherwise. Shaders: `tools/sdk/shaders-1_5x/`. Checks and profiler passes: renderer.md section 3.4 | The game clears each small target with a rectangle in another MSAA layout, so depth was copied between layouts about 11 times a frame, with 8 more passes each on NVIDIA for stencil |
| 39 | `arm64` | Windows ARM64 (`win-arm64`): ARM64 `ExceptionHandlerCallback` context copy/writeback (`exception_handler_win.cpp`) and `<windows.h>` before `pe_image.h` (`xex_module.cpp`); `DrainSubmissions()` before the blocking `vkWaitForFences` in `CheckSubmissionFenceAndDeviceLoss` and the `VkResult` in the error log; `swapchain_effect_pipeline.swapchain_format` assigned after `CreateGuestOutputPaintPipeline`; `Presenter::ForceUIThreadPaintTick` notifies the UI-tick condition; `XThread::AllocateStack` high guard page read-only; `NHL_PERF_TRACE=1` `[vk-paint]`/`[vk-cp]` timing lines; PPC `lwsync`/`sync`/`eieio` fences (`system.cpp`, upstream `bd833a2a`); pipeline-creation stall fix (`pipeline_cache.{h,cpp}`, `command_processor.cpp`: no `EndSubmission` wait, async real pipelines, no placeholders); `[vk-wait]`/`[vk-guestout]` wait trace (`wait_trace.h`, `submission_tracker.*`, `presenter.h`, `vulkan_presenter.cpp`) | The Adreno driver hangs on a fence whose `vkQueueSubmit` has not run yet (jersey-select hang); the paint pipeline was destroyed and recreated every paint; guest stack walkers read the trampoline back chain at `stack_base_` (match-load crash); the UI thread waited for the next DXGI vblank tick instead of the guest paint; ARM64 build and exception handling; PPC barriers were x86 no-ops (models in wrong spots/twitchy); the CP thread waited on pipeline creation (stall clusters); stall-cluster diagnosis (`documentation/windows-arm64.md`) |
| 40 | `x64-free-threads` | x64: guest threads are not tied to one CPU each again (`ignore_thread_affinities` true); the `arm64` patch had turned that on everywhere. ARM64 keeps it. A patch of its own, so that an SDK with `arm64` applied is topped up instead of refused. |
| 41 | `exclusive-only-if-allowed` | `VulkanPresenter` passes `VkSurfaceFullScreenExclusiveInfoEXT` only after `AllowFullscreenExclusive()`, which the app calls at startup when the display mode is Fullscreen | Given that structure, even as DISALLOWED, NVIDIA's driver (610.88) shows the frames through a Direct3D 12 device of its own and every submission waits for it: 373 instead of 663 fps with the direct renderer, 156 instead of 266 with the shipping one (1440p, RTX 4090). A window shown without it is refused exclusive mode, so Fullscreen picked in the menu starts with the next launch |
| 42 | `vk-texture-table` | `VulkanDevice` enables descriptor indexing (runtime arrays, partly bound tables, update after bind) and BC textures when supported | The direct renderer (`shared/renderer/direct/`) keeps all textures in one table; the shipping renderer does not use it |
| 43 | `new-frame-wakes-window` | A new frame wakes the window thread even when a repaint is already pending or it is waiting for the monitor's refresh | It could sleep until the next refresh with a frame ready. No change in a normal match, but it limits the frame rate once frames are short enough |
| SDL3 | `sdl3-audio-device-fixes` (applied inside the SDK's `thirdparty/sdl3` submodule by `setup_sdk.ps1` step 2c) | Upstream SDL commits 613635884 (zombie stages), 774728b6f (disconnect callback by device id), 5ff9c119f (linked-list `prev` when logical devices move to a new default) and c4cfa42f2 (format-change crash), cherry-picked onto the pinned snapshot 8bf3b7215; only `src/audio/SDL_audio.c` changes. E2E: `tools/e2e/audio_device_switch_test.ps1` (default-output flips, `-Remove` disables and re-enables the default device) | Prod 0.32.10-0.33.2, 7 players: access violation on the `SDLAudioP*` thread 1-11 s after a lone `XamVoiceSetMicArrayIdleUsers STUB` (an output device changed); calguy98's site `mov 0x38(%r15),%r15; mov 0x10(%r15)` walks a freed `SDL_LogicalAudioDevice` (`next` +0x38, `paused` +0x10) |
| - | `vp6-sharedmem-fixes` (**not applied** by `setup_sdk.ps1`) | Historical (VP6 investigation, commits `af40b81`, `ef504a6`): overlaps the title patch (shadow, BC5, readback, VP6 pitch fix) and adds (a) in-place, locked `valid := valid_and_gpu_written` (the old swap raced guest invalidation callbacks), (b) torn-upload re-copy until two passes match, (c) resolve copy-out declared as WRITE usage in `VulkanSharedMemory::GetUsageMasks`, (d) `NtCreateFile` exports the last opened `.vp6` guest path as `NHL_VP6_LAST_OPEN`, plus `NHL_VP6_SM`/`NHL_VP6_REQ`/`NHL_VP6_TAP` traces | (unknown) whether a rebuilt tree still needs (a)-(c); the game's bridge also reads `NHL_VP6_LAST_OPEN_HOST` exported by `shared/filesystem/loose_tree_device.cpp`, so (d) is only a fallback. Applying it on top of the others would conflict. |

`documentation/archive/rexglue-vulkan-nhl-legacy.patch` is the original historical title patch (against the dev's own
tree); the canonical one for the public pin is `tools/sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch`
(regenerated with one include-list hunk fixed).

### `tools/build/setup_sdk.ps1` steps

1. Clone `rexglue-sdk` recursively into `third_party/rexglue-sdk` (`-SdkDir` overrides), fetch the pin by SHA if absent (it is not reachable from a branch tip), `git checkout $Pin`, update submodules.
2. Apply the patch list (above) with the scratch-index method.
3. Materialize git symlinks that Windows git checks out as plain text files: `thirdparty\libmspack` (`cabextract/mspack/*` point at `../../libmspack/mspack/`) and `thirdparty\o1heap`; without this the build compiles "files" that contain only a path. (This was the unexplained `-dirty` submodule state of the original tree.)
4. Run `tools/build/fetch_thirdparty.ps1` (plume, XenosRecomp at pinned commits).

## Gotchas

- **Do not use `-march=native`** (see above).
- **FFX DLL beside both exes**: `rexruntime` hard-imports `amd_fidelityfx_vk.dll`; missing means `0xC0000135`.
- **Colour grade is a no-op in rebuilt runtimes**: the SDK-side `present_grade_*` compute pass was never captured in the title patch; `shared/media/present_grade_compat.cpp` only defines the cvars (`documentation/bootstrap.md`).
- **Loose `.dds` texture override** needs the private `tdb-rx2-ffi` static lib (`RX2FFI_LIB`); without it the build prints a warning and the feature is off (`release.ps1` and `_build_vk_pgo.bat` fail the configure instead; `release.ps1 -NoTextureOverrides` ships without the feature by choice).
- **PCH**: edit the PCH list then delete `cmake_pch.hxx.pch` in the build dir; verify a PCH change with `tools/re/pch_irdiff.py` (compares per-source IR with and without the PCH; a differing file goes in `_nhl_no_pch_regex`).
- **ccache and the PCH**: PCH sources are only cached with `sloppiness=pch_defines,time_macros` and `-Xclang -fno-pch-timestamp`, else ccache logs `could_not_use_precompiled_header`.
- **Dev builds link ThinLTO bitcode** from the SDK, so lld is required for every game build, not only optimized ones.
- **`documentation/archive/dev-readme.md` and `documentation/archive/current-status.md` still mention `E:\Tools\rexglue-sdk` paths**; the repo-local `third_party\rexglue-sdk` set up by `setup_sdk.ps1` is current (`documentation/bootstrap.md`).
- **CI does not build the game.** `ci.yml` runs the match server tests, tools tests, a Windows job for the C# ranked display and the Blaze build; `ci-linux.yml` builds the Rust launcher AppImages. Game builds are manual (`documentation/archive/status-2026-11-29.md`).
