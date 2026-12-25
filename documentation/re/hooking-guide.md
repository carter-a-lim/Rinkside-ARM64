# Reverse engineering and hooking guide

This is the practical guide to how RinkSide changes a statically recompiled Xbox 360 game. The game (EA's NHL Legacy,
`default.xex`) was translated once, offline, by the ReXGlue SDK codegen into C++ (`generated/default/`, not tracked in
git). Every PowerPC function became a C++ function `sub_XXXXXXXX(PPCContext& ctx, uint8_t* base)`. RinkSide's own code
(`offline/`, `online/client/` and `shared/`, `shared/gpu/hooks/`, `shared/renderer/`) replaces or wraps those functions at link time, and reads or writes guest memory
through `base`. This file explains that model, how to hook safely, how functions were found, what may never change in
the lockstep simulation, which threads run what, and the pitfalls seen in the code. It also covers the asset-overlay
devices (`shared/filesystem/union_device.*`, `shared/filesystem/loose_tree_device.*`), the texture injection registry, the import tracer and the PCH
fixup header.

Related docs: [function index](function-index.md), [UI scripts and assets](ui-scripts-and-assets.md),
[simulation and netplay](../game/simulation-and-netplay.md), [probes and diagnostics](../game/probes-and-diagnostics.md),
[build and SDK](../build-and-sdk.md), [architecture](../architecture.md), [existing docs map](../existing-docs-map.md).

## Where is ...

| Concept or task | File and symbol |
|---|---|
| Replace or wrap a guest function | `REX_HOOK_RAW(sub_XXXXXXXX)` or `extern "C" REX_FUNC(sub_XXXXXXXX)`; call the original as `__imp__sub_XXXXXXXX(ctx, base)`. Template: `online/client/netplay/det_clock.cpp`, `online/client/netplay/sim_sync_jobs.cpp`, `shared/app/language.cpp` |
| Replace or wrap a kernel/XAM import | `REX_HOOK_RAW(__imp__Name)` (raw) or `REX_HOOK(__imp__Name, CppFn)` (typed). Raw example `shared/diagnostics/thread_probe.cpp`; typed `online/client/netplay/netplay_hooks.cpp` (`REX_HOOK(__imp__XamInputGetCapabilities, ...)`) |
| Implement an import the SDK lacks | `REX_EXTERN(__imp__XUsbcamGetState) { ... }` in `shared/runtime/kernel_stubs.cpp` |
| Call a guest function from host code without disturbing the hooked frame | `rex::CallFrame call(ctx); call.ctx.r3.u32 = ...; sub_XXXXXXXX(call.ctx, base);` (`shared/app/language.cpp`, `shared/rosters/guest_roster.h` `SideFrame`) |
| Call a guest function by runtime address (vtable slot) | `REX_CALL_INDIRECT_FUNC(addr)` with a variable named `ctx` in scope (`shared/runtime/script_stack_guard.cpp` `CallSlot`, `shared/runtime/heap_guard.cpp` `GuestCall`) |
| Read/write guest memory inside a hook | `REX_LOAD_U8/U16/U32/U64`, `REX_STORE_U8/U16/U32/U64` (need a variable `base` in scope; they byte-swap) |
| Read guest memory that may be unmapped | `SafeLoadU32` with `VirtualQuery` in `shared/diagnostics/thread_probe.cpp`, `SafeGuestLoadU32` in `shared/diagnostics/guest_read.h` |
| Read guest memory outside a hook (no `base` argument) | `REX_KERNEL_STATE()->memory()->virtual_membase()` (`online/client/netplay/netplay.cpp` `ReseedGuestRngs`), `REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(addr)` (`shared/runtime/guest_memory.h` `GuestAlloc`) |
| Allocate guest memory from host code | `REX_KERNEL_MEMORY()->SystemHeapAlloc(size)` / `SystemHeapFree` (`shared/runtime/guest_memory.h` `GuestAlloc`) |
| Walk a guest call stack | `GuestStack` in `shared/diagnostics/thread_probe.cpp`, `LogGuestStackHere` in `shared/media/vp6_hooks.cpp` |
| Add a function the scanner missed | `nhllegacy_functions.toml` (`0xADDR = { name = "sub_ADDR" }`), then rerun codegen |
| setjmp/longjmp addresses | `nhllegacy_manifest.toml` (`setjmp_address = 0x830801C0`, `longjmp_address = 0x8307E1B0`) |
| Dump the decompressed guest image | env `NHL_DUMP_IMAGE=1` (`shared/app/nhllegacy_app.h`), writes `guest_image_dump.bin` beside the exe |
| Find who calls an address in a flat image | `tools/re/find_callers.py <image> <hexaddr>` |
| Find the function containing an address, and its callers | `tools/re/func_at.py 0xADDR ...` (reads `generated/default`) |
| Find functions that touch a global | `tools/re/find_global_refs.py 0xADDR ...` |
| Find functions that reference a string | `tools/franchise_re/find_franchise_code.py` (stage 2 resolves decimal `lis/addi` pairs) |
| Trace every kernel import | `shared/diagnostics/import_trace.h`, generated `shared/diagnostics/import_trace.gen.cpp`, `tools/codegen/gen_import_trace.py`; env `NHL_IMPORT_TRACE=1`; CMake `-DNHLLEGACY_IMPORT_TRACE=ON` |
| Guest thread list with stacks | `DumpGuestStacksOnce` in `shared/diagnostics/diag_hooks.cpp` (compile-time flag `g_stacks_on`), annotate with `tools/re/annotate_guest_stacks.py`; sample output `documentation/re/evidence/guest_stacks.txt` |
| Which thread waits where | `shared/diagnostics/thread_probe.cpp`, env `NHL_THREAD_PROBE=1`, writes `thread_probe.txt` |
| Which function writes an address | `shared/diagnostics/dev_watch.cpp`, env `NHL_WATCH=<hex>[:size]` |
| Where is the loose-file overlay mounted | `NhllegacyApp::OnPostSetup` in `shared/app/nhllegacy_app.h` (mounts `\CACHE`, symlink `cache:`) |
| Asset replacement rules (`_compiled`, `_mods`, `_loose_tex`) | `shared/filesystem/loose_tree_device.cpp` (`LooseTreeEntry::Populate`, `BuildSynth`), `shared/filesystem/loose_tree_device.h` |
| Texture address-to-asset map | `shared/renderer/core/injection_registry.*` (`InjectionRegistry`), consumer `shared/renderer/core/nhl_command_processor.cpp` (`MaybeInjectBetaTextures`) |
| Why a PCH fixup header exists | `shared/app/pch_fixup.h`, `CMakeLists.txt` (`target_precompile_headers`, `_nhl_no_pch_regex`) |
| Determinism switches | `online/client/netplay/det_clock.cpp`, `online/client/netplay/sim_sync_jobs.cpp`, `online/client/netplay/sim_camera_gate.cpp`, `online/client/netplay/sim_rng.cpp`, `online/client/netplay/det_log2.*`, `online/client/netplay/netplay_hooks.cpp` |
| Is this code on the sim thread | `InSimPass()` (`online/client/netplay/sim_pass.h`, defined in `online/client/netplay/sim_sync_jobs.cpp`) |

## 1. The recompiled-code model

### 1.1 What the generated code is

- Codegen input: `nhllegacy_manifest.toml` (project, entry point, `setjmp_address`, `longjmp_address`, `includes =
  ["nhllegacy_functions.toml"]`). Output: `generated/default/` (`nhllegacy_recomp.N.cpp`, `nhllegacy_init.h`,
  `nhllegacy_init.cpp`, `nhllegacy_register.cpp`). `generated/` is not in git. A fresh checkout has to run codegen (CMake
  target `nhllegacy_codegen`, see [build and SDK](../build-and-sdk.md)). The manifest's `game_root` / `file_path` hold a
  developer-machine path (known issue in `documentation/archive/status-2026-11-29.md`); do not copy it into docs or commits.
- Every guest function is emitted as `DEFINE_REX_FUNC(sub_XXXXXXXX)`, where `XXXXXXXX` is the guest address in the Xbox
  360 image (base `0x82000000`). There are no symbol names. The original PowerPC mnemonic of each instruction is kept as a
  `//` comment above the C++ statement that implements it, so the generated source is also the disassembly. Example from
  `online/client/gm-connected/gmc32_patched.gen.cpp` (a generated, hand-patched copy of two real functions):

```cpp
// lwz r10,668(r11)
ctx.r10.u64 = REX_LOAD_U32(ctx.r11.u32 + 668);
// cmpw cr6,r4,r10
ctx.cr6.compare<int32_t>(ctx.r4.s32, ctx.r10.s32, ctx.xer);
// bgelr cr6
if (!ctx.cr6.lt) return;
```

- Guest-to-guest calls are direct C++ calls `sub_XXXXXXXX(ctx, base);` (that is what `tools/re/func_at.py` greps for).
  Branch targets inside a function are `loc_XXXXXXXX:` labels reached with `goto`. Indirect calls (`bctrl`, vtables,
  callbacks) go through a function table (`PPCFuncMappings` in `nhllegacy_init.cpp`, `SetFunction(0xADDR, ...)` in
  `nhllegacy_register.cpp`). A target missing from that table is fatal at runtime: "Call to invalid or unregistered
  function at guest address 0x...".
- Addresses are emitted as DECIMAL numbers: `lis r11,-32205` becomes `ctx.r11.s64 = -2110586880`. A hex grep for `82330000`
  finds nothing. Use the tools that reconstruct `lis/addi/ori` pairs (`tools/re/find_global_refs.py`,
  `tools/franchise_re/find_franchise_code.py`).
- `generated/default/nhllegacy_init.h` is about 4 MB: roughly 130,000 `DECLARE_REX_FUNC` lines (declares `sub_X` and
  `__imp__sub_X` for every guest function) plus the memory macros (`REX_LOAD_U32` etc.) and the global-lock block
  (`documentation/workflows/build-speed-src.md`, `documentation/archive/perf-cpu-notes.md`). Source files that touch guest functions include it
  (`#include "generated/default/nhllegacy_init.h"`); it is part of the precompiled header.
- Scale: the earlier NHL 12 reference counts 103,714 functions
  (`documentation/reference/nhl12-decomp-reference/README.md`); NHL Legacy's `nhllegacy_init.h` has 129,935 `DECLARE_REX_FUNC` lines
  (`documentation/workflows/build-speed-src.md`).

### 1.2 Which game this is, and which docs apply

- NHL Legacy `default.xex`: image base `0x82000000`, flat decompressed image `0x1EA0000` bytes
  (`NHL_DUMP_IMAGE` in `shared/app/nhllegacy_app.h`: `kImageBase`, `kImageSize`). Code roughly `0x82450000-0x8398E530`
  (`CODE_LO/CODE_HI` in `tools/re/find_callers.py`); `.rdata` from `0x82000400`, `.data` from `0x83990000`
  (`DATA_RANGES` in `tools/re/find_missing_indirect_targets.py`). The guards in `shared/runtime/script_stack_guard.cpp` and
  `shared/runtime/heap_guard.cpp` treat `0x82000000-0x82400000` as read-only data (vtables) and use `REX_CODE_BASE` / `REX_CODE_SIZE`
  for "is this a code address".
- `documentation/reference/nhl12-decomp-reference/` documents a DIFFERENT game (NHL 12, a 2011 title with a similar EA engine). Its
  addresses do NOT apply to NHL Legacy (for example its `setjmp` is `0x83366050`; NHL Legacy's is `0x830801C0`).
  `documentation/archive/vulkan-enhancements-kickoff-prompt.md` says it is "useful for intuition, not literal answers", and
  `documentation/archive/engine-settings-editor-plan.md` calls it the "4-year-older NHL12 sibling". Use it for method and for what a
  subsystem probably is; confirm every address against this binary.
- Addresses in `documentation/archive/netcode-research/` and in code comments of `offline/`, `online/client/` and `shared/` are NHL Legacy addresses and were checked against
  the dumped image.

### 1.3 PPCContext and registers

`PPCContext& ctx` is the register file of the calling guest thread (SDK header `rex/ppc/context.h`; the SDK is built from
source with the patches in `tools/sdk/`). Fields seen in this repo:

| Field | Meaning | Evidence |
|---|---|---|
| `ctx.r0` ... `ctx.r31` | 64-bit GPRs; views `.u64 .s64 .u32 .s32 .u8` | everywhere |
| `ctx.f0` ... `ctx.f31` | FPRs; value as `.f64` (single-precision values are held as doubles) | `ctx.f1.f64` in `shared/diagnostics/audio_probe.cpp` |
| `ctx.v0` ... `ctx.v127` | VMX128 vectors (inferred; not touched by hand-written code) | `documentation/reference/nhl12-decomp-reference/recompilation/xenondecomp-notes.md` |
| `ctx.lr` | link register: at hook entry, the guest return address of the caller | used as call-site id (`uint32_t(ctx.lr)`) |
| `ctx.ctr` | count register (inferred) | not used in `offline/`, `online/client/` and `shared/` |
| `ctx.cr0` ... `ctx.cr7` | condition fields `.lt .gt .eq .so`; `ctx.crN.compare<int32_t>(a, b, ctx.xer)` | `online/client/gm-connected/gmc32_patched.gen.cpp` |
| `ctx.xer` | `.so` etc. | same |
| `ctx.fpscr.csr` | FP control/status; rounding and flush mode bits mirror host MXCSR | `FpProbe` in `shared/diagnostics/audio_probe.cpp` |
| `ctx.msr`, `ctx.reserved` | MSR copy and the lwarx reservation | `shared/runtime/freelist_lock.cpp` |
| `ctx.last_indirect_target` | target of the last indirect call; shows which unregistered function a fatal tried to call | `AbortContextTap` in `shared/diagnostics/diag_hooks.cpp` |

Notes:
- RexGlue's `PPCContext` adds `vscr_sat` and `last_indirect_target` compared with XenonRecomp's, so layouts differ
  (`documentation/reference/nhl12-decomp-reference/recompilation/rexglue-runtime.md` section 2). You cannot link a XenonRecomp-built object.
- `ctx` is per guest thread. A hook always runs on the thread that made the guest call (see section 5). Never store `ctx`
  past the hook's return.
- Always write results with `.u64` (`ctx.r3.u64 = value;`). Every hook in the repo does; writing `.u32` would leave the
  upper 32 bits of the old value (inferred reason).

### 1.4 Calling convention (as the code uses it)

- Arguments in `r3` .. `r10` in order (a hook of `KeWaitForMultipleObjects` reads the 7th argument from `ctx.r9`,
  `shared/diagnostics/thread_probe.cpp`); floating arguments in `f1` ...; integer/pointer result in `r3` (`ctx.r3.u8` for bool-like
  results, e.g. `online/client/netplay/sim_camera_gate.cpp`; the full 64 bits for 64-bit results, e.g. `sub_8265CAD8` returns nanoseconds);
  a float result in `f1` (inferred).
- Methods: `this` is `r3`; the vtable pointer is the first word of the object; a "vfn 0x280" in comments is the byte
  offset of the slot in the vtable (`CallSlot(obj, slot)` reads `REX_LOAD_U32(REX_LOAD_U32(obj) + slot)`).
- `r1` is the stack pointer. Frame back chain: the old `r1` is stored at `0(r1)`, and a callee's saved LR is at `-8(old
  r1)` (`GuestStack` in `shared/diagnostics/thread_probe.cpp`). That is how guest call chains are walked with no unwind data.
- Callee-saved registers are `r14`-`r31` and `f14`-`f31`. Functions using the `__savegprlr_N` / `__restgprlr_N`
  millicode save them in their frame (`shared/runtime/script_stack_guard.cpp`: "savegprlr_28 frame of 128 bytes, r28-r31 kept by our
  C++ locals instead, so they are restored by hand").
- EA's interlocked idiom: `mfmsr rX; mtmsrd r13,1; lwarx ...; stwcx. ...; mtmsrd rX,1`. The codegen turns `mtmsrd r13`
  into the SDK's one global recursive mutex (`REX_CHECK_GLOBAL_LOCK()` for `mfmsr`). Details in `shared/runtime/freelist_lock.cpp`
  and `documentation/archive/perf-cpu-notes.md`.

### 1.5 Guest memory, `base`, endianness

- `uint8_t* base` is the host pointer to guest address 0. A guest address `A` below `0xA0000000` is `base + A`.
  Physical-range addresses need `+ REX_PHYS_HOST_OFFSET(A)` (as `thread_probe.cpp`, `diag_hooks.cpp`,
  `spectate_ui.cpp` do: `base + a + REX_PHYS_HOST_OFFSET(a)`). The `REX_LOAD_*` / `REX_STORE_*` macros apply the offset
  themselves (inferred from their use on both ranges). `REX_RAW_ADDR(ea)` is the host pointer without byte swapping
  (`shared/runtime/freelist_lock.cpp`).
- Guest memory is BIG-ENDIAN. A raw `*(uint32_t*)(base + a)` reads a swapped value. Use the macros, or `std::byteswap` /
  `_byteswap_ulong`. Helpers outside hooks: `LoadBE32` / `StoreBE32` in `shared/runtime/guest_memory.h`. Floats: swap the 32-bit
  word, then `memcpy` to `float` (`GuestF32` in `shared/diagnostics/diag_hooks.cpp`). Strings are plain bytes (no swap); UTF-16 guest
  strings are big-endian (`online/client/spectating/spectate_ui.cpp`, `shared/diagnostics/dev_watch.cpp` `NHL_WATCH_TEXT`). Data sent to the match server is
  left as guest bytes (`online/client/diagnostics/desync_trace.cpp`: "guest bytes as in guest memory, big-endian").
- The macros reference a variable named exactly `base` (a helper that uses `REX_LOAD_U32` needs a parameter `uint8_t*
  base`, as `SyncHere(uint8_t* base)` in `online/client/netplay/sim_sync_jobs.cpp` does).
- Rough guest layout (from guards and docs; treat as orientation, not a spec): image `0x82000000-0x83EA0000`; heap-ish
  pointers `>= 0x40000000` (the guard's `GuestOk`); guest thread stacks near `0x70000000` (`guest_stacks.txt` shows
  `r1=70030000`..., and `NHL_NETPLAY_HASH_RANGES` defaults to everything except `0x7xxxxxxx` stacks); import thunks near
  `0x8398xxxx` (`0x8398CD6C` is the `XamInputGetState` thunk per `shared/input/input_block.cpp`; `0x8398D35C` KeQuerySystemTime
  per `documentation/archive/netcode-research/a5-wallclock-readers.md`); physical window for GPU memory (a team-colour palette near
  `0x1D2D0000` in `shared/diagnostics/diag_hooks.cpp`).
- Heap addresses differ between copies and runs (`documentation/archive/status-2026-11-29.md` E2: "Heap addresses differ between copies"). Never put a
  pointer into data that other copies compare or that goes in a digest.

### 1.6 Import thunks and the SDK

Kernel and XAM calls are `__imp__Name` functions. The SDK (`rexruntime.dll` / `rexruntimerd.dll`) provides most. The
rest are weak and can be overridden here (section 2.4). Imports the SDK does not implement are stubbed
(`shared/runtime/kernel_stubs.cpp`: `XUsbcamGetState`, `XUsbcamSetConfig`, "report no device").

## 2. Hooking

### 2.1 The mechanism

- Codegen emits each guest function twice: the body as `__imp__sub_XXXXXXXX` and `sub_XXXXXXXX` as a WEAK alias to it
  (exact expansions live in the SDK headers and untracked `nhllegacy_init.h`; this is from the proven hook seam,
  `documentation/archive/highcut-m1-tap-correlation.md`: "the linker wired our strong `sub_X` over the recomp's weak alias";
  `documentation/archive/highcut-hybrid-kickoff.md`: "weak-alias override links cleanly into the recomp").
- A strong definition of `sub_XXXXXXXX` anywhere in the `nhllegacy` target replaces the function for every caller:
  direct calls (`sub_X(ctx, base)` in generated code) and indirect calls (the function table resolves to the symbol, so it
  resolves to the hook: `documentation/archive/phase0-d3d9-hookability.md`). The original stays reachable as `__imp__sub_XXXXXXXX`.
- Macros (SDK `rex/hook.h`; exact expansions are not in this repo, behaviour below is from usage):

| Macro | Use |
|---|---|
| `REX_HOOK_RAW(sub_X) { ... }` | Defines the strong replacement `void sub_X(PPCContext& ctx, uint8_t* base)`. Used for guest functions and for `__imp__Import` overrides. About 100 uses in `offline/`, `online/client/` and `shared/` and `shared/gpu/` (42 in `online/client/network/live_imports.cpp`, mostly import overrides) |
| `extern "C" REX_FUNC(sub_X) { ... }` | Same effect, written as a plain function definition. 348 matching lines in `offline/`, `online/client/` and `shared/`, of which 118 are in the generated `online/client/gm-connected/gmc32_patched.gen.cpp`; a few are inside `#define` helpers that paste the address (`NHL_AUDIO_PROBE_CALL`) |
| `REX_EXTERN(__imp__sub_X);` | Declares the original so the TU can call it. Redundant when `nhllegacy_init.h` is included (it already declares them) but harmless (`shared/diagnostics/audio_probe.cpp`, `shared/diagnostics/diag_hooks.cpp`) |
| `REX_EXTERN(__imp__Import) { ... }` | With a body: DEFINES an import implementation the SDK lacks (`shared/runtime/kernel_stubs.cpp`) |
| `REX_HOOK(__imp__Import, CppFn)` | Wraps a typed C++ function (`u32`, `mapped_u32`, `ppc_ptr_t<T>` parameters, returned value goes to `r3`) as the import. Only 3 uses: `shared/input/input_block.cpp`, `online/client/netplay/netplay_hooks.cpp` |
| `REX_FUNC_PROLOGUE()` | First line of a fully generated body (`online/client/gm-connected/gmc32_patched.gen.cpp`) |
| `rex::ppc::HostToGuestFunction<&SdkEntry>(ctx, base)` | Calls an SDK C++ kernel entry (for example `kx::KeWaitForSingleObject_entry`) with the guest registers; used to chain from an import hook (`shared/diagnostics/thread_probe.cpp`, `online/client/netplay/netplay_hooks.cpp`). The `_entry` signatures are declared locally in the TU because they are not in SDK headers; `rexruntime` exports all symbols |

### 2.2 Replace versus wrap

Pass-through wrapper (most hooks): do work before and/or after, call the original once.

```cpp
REX_HOOK_RAW(sub_828A0360) {                 // online/client/netplay/det_clock.cpp
  if (TickClock()) g_ticks.fetch_add(1, std::memory_order_relaxed);
  nhl::probe::OnSimFrame();
  __imp__sub_828A0360(ctx, base);            // the original
}
```

Fix the result after the original returns (save arguments first, the original clobbers registers):

```cpp
REX_HOOK_RAW(sub_8265CAD8) {                 // online/client/netplay/det_clock.cpp
  const uint32_t stopwatch = ctx.r3.u32;     // saved BEFORE the call
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_8265CAD8(ctx, base);
  if (stopwatch != kNsStopwatch || lr == kTickGeneratorReturn || !g_active) return;
  ctx.r3.u64 = VirtualNs();                  // replace the return value
}
```

Skip the original (answer instead): set `r3` and return (`shared/app/language.cpp` `sub_826F2EC8`: answers "no" to the language
picker when a language is stored; `online/client/spectating/spectate_ui.cpp` `sub_824963E8`). A conditional hook falls back with
`return __imp__sub_X(ctx, base);`.

Full replacement of a body: reproduce the original's visible effects (return value, memory writes, callee-saved
registers, `r1`, `lr`). `shared/runtime/script_stack_guard.cpp` (`sub_8249F0C0`, `sub_8249F160`) and `shared/runtime/heap_guard.cpp`
(`sub_82714390`) do this; both document the original's steps in a comment. `shared/runtime/freelist_lock.cpp` copies the generated
body and removes lock lines. Keep a runtime switch back to the original where one is cheap
(`NHL_FREELIST_LOCK=global`, `NHL_CAM_LOCK=0`, `NHL_COMPOSITE_READBACK=0`).

Hand-patched generated function (changing instructions, not calling out): `tools/codegen/gmc32_gen.py` generates
`online/client/gm-connected/gmc32_patched.gen.cpp` from `tools/codegen/gmc32_sites.py`. It is a full replacement of the function with its
changed instructions (see [GM Connected](../online/gm-connected.md), `documentation/online/gmc-32-teams.md`).

### 2.3 Rules for a safe hook

1. One strong definition per guest function in the whole target. A second one is a duplicate-symbol link error.
   `CMakeLists.txt` says the high-cut D3D9 tap (`shared/gpu/hooks/d3d9_tap.cpp`) and `shared/gpu/hooks/d3d9_resources.cpp` "both override
   the same symbols, so only one may be compiled into the target at a time". When two features need one function, one
   hook calls both (`online/client/netplay/det_clock.cpp` `sub_828A0360` calls `nhl::probe::OnSimFrame()` and
   `nhl::c1::OnSkipCheck`; `online/client/netplay/sim_camera_gate.cpp` exports `CamGateCutIn` etc. that `shared/gameplay/camera_director_lock.cpp`
   calls from inside its own hook).
2. Inside the hook of `sub_X`, never call `sub_X(ctx, base)` (that is the hook: infinite recursion). Call
   `__imp__sub_X`. To read the real value without your own hook's logic, call `__imp__` on a COPY of the context
   (`online/client/netplay/det_clock.cpp` `sub_834D1F98`: `PPCContext real = ctx; ... __imp__sub_8265CAD8(real, base);`).
3. Calling other guest functions from a hook: use a separate context so the hook's own registers survive:
   `rex::CallFrame call(ctx);` gives `call.ctx` (starts as a copy of `ctx`; inferred from `frame.ctx.lr = ctx.lr` in
   `online/client/netplay/netplay_hooks.cpp`). Carve a stack frame below the current one (`call.ctx.r1.u32 -= 0x70`, or
   `(r1 & ~15u) - 256` in `SideFrame`, `shared/rosters/guest_roster.h`) and use scratch space above the callee's frame
   (`text = call.ctx.r1.u32 + 128`). `shared/runtime/heap_guard.cpp` `GuestCall` builds its own copy with an aligned
   192-byte frame: `c.r1.u64 = (outer.r1.u32 - 192u) & ~15u`.
4. Preserve what the caller expects: `r1`, callee-saved `r14`-`r31`, `lr` (restore `ctx.lr` if you set it). When you set
   `ctx.lr` for a side call, some code sets a plausible original return address so the callee's saved LR looks normal
   (`shared/runtime/script_stack_guard.cpp`: `ctx.lr = 0x8249F0F8;`).
5. Save arguments you need after the original runs (it clobbers `r3`-`r12`); `online/client/netplay/sim_camera_gate.cpp` `CamGateCutIn`
   stores `const bool create = ctx.r4.u32 != 0;` before the call.
6. Hooks run on whatever guest thread called. Shared state needs atomics or a mutex (`shared/diagnostics/audio_probe.cpp` uses
   `g_mutex`; `online/client/netplay/det_clock.cpp` uses `std::atomic`). `thread_local` state is per guest thread.
7. Keep the off path cheap. Most diagnostic and determinism hooks are env-gated and read the variable once, into a
   function-local `static const bool` (`shared/diagnostics/diag_hooks.cpp` `NHL_APT_TRACE`, `shared/diagnostics/audio_probe.cpp` `NHL_FP_PROBE`) or a
   namespace-scope `const bool` (`online/client/netplay/sim_sync_jobs.cpp` `g_sync`, `online/client/netplay/sim_camera_gate.cpp` `g_gate`);
   `online/client/diagnostics/probe.cpp`: "Off, every hook below is one load and a branch around the call it wraps". Feature hooks such as
   `shared/app/language.cpp` are always on and gate on game state instead.
8. Hooks cannot intercept something that is not a function entry: code inlined into a caller, a `goto` into the middle
   of another function, or a shared tail (inferred from the model; the codegen shares tails, see the "unresolved"
   notes in `documentation/reference/nhl12-decomp-reference/recompilation/xenondecomp-notes.md`). Hook the entry that the code is reached
   through, or replace a whole function.
9. A hook on a sim-thread function is lockstep-sensitive (section 4). A hook that only draws, logs or shows UI is not,
   but check that it does not write sim memory or call into the sim.

### 2.4 Import hooks

- Raw override that chains to the SDK: `shared/diagnostics/thread_probe.cpp`.

```cpp
REX_HOOK_RAW(__imp__KeWaitForSingleObject) {
  bool has; uint64_t t = ReadTimeout(ctx, base, ctx.r7.u32, &has);   // 5th arg: timeout pointer
  Record(ctx, "KeWaitForSingleObject", has ? &t : nullptr);
  rex::ppc::HostToGuestFunction<&kx::KeWaitForSingleObject_entry>(ctx, base);
  nhl::menu_probe::OnWaitReturned();
}
```

- Typed override: `u32 NhlXamInputGetCapabilities(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_CAPABILITIES> caps)` bound by
  `REX_HOOK(__imp__XamInputGetCapabilities, NhlXamInputGetCapabilities)` (`online/client/netplay/netplay_hooks.cpp`).
- `__imp__VdSwap` is the frame boundary (`online/client/netplay/netplay_hooks.cpp`): netplay frame advance, probes, then the SDK swap.
- Network imports (`__imp__NetDll_*`, `__imp__XNet*`, `__imp__XMsg*`, `__imp__XamUser*`) are overridden in
  `online/client/network/live_imports.cpp`; see [client online](../online/client-online.md).
- Guest account imports (`__imp__XamUserGetName`, `XamUserGetSigninInfo`, `XamUserGetXUID`) in `shared/profile/profile.cpp`.
- Input: `__imp__XamInputGetState` in `shared/input/input_block.cpp` (overlay input block, pad-answer reuse; the thunk is at
  `0x8398CD6C`).

### 2.5 Adding a function the scanner missed

Symptom: the game dies with "Call to invalid or unregistered function at guest address 0xXXXXXXXX" (an indirect call
target the static analysis never saw). `AbortContextTap` in `shared/diagnostics/diag_hooks.cpp` installs a SIGABRT handler that writes
`nullcall_ctx.txt` in the working directory: `lr`, `last_indirect_target`, `r3`, `r4`, `r29`-`r31`. `shared/diagnostics/crash_report.cpp`
also writes `logs/crash_<UTC time>.txt` with the host stack named by guest function (`sub_8351C178+0x1A4`).

Fix: add the address to `nhllegacy_functions.toml`:

```toml
0x826FFF50 = { name = "sub_826FFF50" }
0x8248C190 = { name = "sub_8248C190" }  # data refs: 83B4B1F8
```

then rerun codegen (changes the generated tree; full rebuild). The file's sections: hand-found tail-call targets and
boot fatals (top of file); a batch of vtable/callback-table targets found by `tools/re/find_missing_indirect_targets.py`
(`# data refs: <where the pointer is stored>`); "Batch 2", `lis/addi`-materialised pointers found by
`tools/re/find_missing_materialized_targets.py` after a boot fatal at `0x827747D0` (`# materialized at: ...`; `tools/re/materialized_targets.toml` and
`tools/re/missing_targets.toml` hold raw outputs); and "Batch 3" on-ice path vtable thunks (crash repro: on-ice test load,
invalid call `0x82D042D8`). About 327 entries. Both finder scripts take a flat image and the generated
`nhllegacy_register.cpp`, apply conservative prologue/boundary filters, and print TOML lines. Not every guest function
the game ever calls is statically reachable; this file is the standing fix.

`setjmp_address` / `longjmp_address` in the manifest: EA's CRT setjmp/longjmp pair. Without them the recompiler drops the
register-save body of `setjmp` and every caller sees a "longjmp returned" result. The comment in
`nhllegacy_manifest.toml` explains the NHL Legacy pair; the NHL 12 notes explain the failure mode.

### 2.6 What the SDK patches mean for hooks

`sdk/*.patch` are applied to the ReXGlue SDK source by `tools/build/setup_sdk.ps1`. Several change generated code or codegen
behaviour: `rexglue-codegen-parallel.patch` (faster codegen, byte-identical output), `rexglue-codegen-bcctr-tail-fix.patch`,
`rexglue-global-lock-depth.patch` (the `mfmsr` template reads a thread-local depth; it rewrites the block at about lines
291-313 of `generated/default/nhllegacy_init.h`). After applying a patch, rebuild/install the SDK and RERUN codegen
(`documentation/archive/status-2026-11-29.md`, "Other machines"). Hand-copied bodies such as `shared/runtime/freelist_lock.cpp` mirror the generated text and must be
revisited if the codegen templates change.

## 3. Reading and writing guest structs safely

Pattern used throughout (see `shared/app/language.cpp`, `online/client/spectating/spectate_ui.cpp`, `online/client/netplay/sim_sync_jobs.cpp`):

```cpp
constexpr uint32_t kCurrentGame = 0x83BFE998;           // u32: the current game
const uint32_t game = REX_LOAD_U32(kCurrentGame);       // global pointer, big-endian load
if (game && REX_LOAD_U32(game + 0x2C) == 1) { ... }     // field at +0x2C, 1 = play
REX_STORE_U32(obj + 0x28, 0xFFFFFFFFu);                 // store swaps for you
```

Checklist:
- Name every address and offset as a `constexpr` with a comment saying what it is and where it was found. Offsets are
  byte offsets into the guest struct.
- Check pointers before use (`game && ...`). A garbage guest address can fault the host (the loaders in `shared/diagnostics/diag_hooks.cpp`
  exist for that); what a read of guest address 0 returns is (unknown) here, so test for null.
- When a pointer can be garbage (stack walks, probes of freed objects), use the guarded loaders that `VirtualQuery` the
  host page first (`SafeLoadU32` in `shared/diagnostics/thread_probe.cpp`, `SafeGuestLoadU32` and `ReadGuestBytes` in
  `shared/diagnostics/diag_hooks.cpp`).
- Bulk reads of guest bytes into the host: `std::vector<uint8_t>(base + buffer, base + buffer + size)`
  (`ExportRoster` in `shared/rosters/guest_roster.cpp`). The result is still big-endian.
- Bulk writes of host data into guest memory need guest memory that outlives the call: allocate with
  `REX_KERNEL_MEMORY()->SystemHeapAlloc` (`GuestAlloc`), never a host pointer. Strings handed to the game must be in guest
  memory (`online/client/lobby/session_settings.cpp`, `online/client/network/version_refusal.cpp`: allocate, then `memcpy` to
  `TranslateVirtual<uint8_t*>(p)`).
- The game's own structures hold refcounted objects and vtables. Do not write them by hand; call the game's constructor
  or setter via a side call (`shared/frontend/favorite_team_probe.cpp` builds an Apt record by calling `sub_826EB0E8`,
  `sub_826EB1D8`).
- Named game objects used by several files (addresses are NHL Legacy, from `documentation/archive/netcode-research/`):
  `GameContainer` list `*0x83BFE994`, current game `*0x83BFE998` (+0x2C sub-state: 1 = play), current game data
  `*0x83BFE99C`; SITCOM data `0x83C1D220` (state index, 4 = GAME_ON); main RNG state `0x83B3A88C` (24 bytes); gameplay
  seed `0x83C875B4`; job manager `*0x83BF91A0`; allocator framework `*0x83D945EC` (`shared/runtime/heap_guard.cpp`); camera
  director `*0x83B6DD00`; camera state `[0x83C9152C]`. Full lists: [function index](function-index.md),
  [global state](function-index-globals.md).

## 4. Determinism rules for the lockstep simulation

Background: online matches run the full simulation on every player's PC from a shared input stream (lockstep, see
[simulation and netplay](../game/simulation-and-netplay.md)). All copies must compute the same state tick by tick. A
difference shows up as drift and a forced resync or drop. The relevant facts:

- One guest thread, the NHL Sim Thread, runs a "sim pass" `sub_828ADFD8`: pre-pass work, N back-to-back 60 Hz ticks, then
  post-pass work. Ticks alternate A (AudioModule, AiModule0, AiModule1, PhysicsModule; gameplay at effectively 30 Hz)
  and B (PresentationModule, ReplayModule) (`documentation/archive/netcode-research/digest-3.txt`, T-section).
- Online, a network record carries two ticks. The simulation is fed only by the merged input record; local wall time,
  frame rate and host speed must not reach it.

### 4.1 Never do this in the simulation path

1. Do not read host clocks into sim state or sim decisions: `QueryPerformanceCounter`, `GetTickCount`, `KeQuerySystemTime`,
   the guest timer `0x83BF9220` (ms stopwatch `0x83BF9230`, ns stopwatch `0x83BF9248`), the EA stopwatch
   `sub_8265CAD8`. The ns stopwatch is already driven by the sim tick under `NHL_DET_TICKCLOCK=1` (`online/client/netplay/det_clock.cpp`).
   Details and the full list of wall-clock readers: `documentation/archive/netcode-research/a5-wallclock-readers.md`.
2. Do not add, remove or reorder draws from the main RNG (`0x83B3A88C`, drawn by `sub_82775F58` / `sub_82775E30`) or the
   gameplay LCG (seed `0x83C875B4`, CRT `rand` per thread). Presentation code and the render thread also draw from the
   main RNG (about 250 draw sites), so `online/client/netplay/sim_rng.cpp` re-seeds it at every A tick from the match's relay port mixed
   with the A-tick count since StartMatch (`sub_8313E798`).
3. Do not let render-thread or UI state decide a sim result. Examples fixed: a camera hold flag zeroed by the render
   thread gated human input on some copies only (`online/client/netplay/sim_camera_gate.cpp`, `NHL_DET_CAMGATE`); a profile's camera type
   changed whether the pre-faceoff cut-in existed (`sub_83462FE0` forced to a non-broadcast id inside the sim pass).
4. Do not let worker-thread scheduling order change sim writes: `NHL_DET_SYNCJOBS=1` runs every EA::Jobs job kicked
   inside a sim pass on the sim thread (`sub_826FFA00` hook). Do not add new cross-thread work in a tick whose completion
   order the sim observes.
5. Do not use host libm or CPU-specific math where the result enters sim state. The codegen emits `log2f` for `vlogefp`
   lanes; with CMake `-DNHLLEGACY_DET_LOG2=ON` `online/client/netplay/det_log2.h` (force-included into every generated source) redefines it as
   `nhl_det_log2f` (`online/client/netplay/det_log2.cpp`, correctly rounded, double +,-,*,/ only; `tools/tests/test_det_log2.ps1`).
   The file uses `#pragma clang fp contract(off)`: do not enable FMA contraction in it.
6. Do not put heap addresses, thread ids, pointers or per-copy values into anything the copies compare (sync records,
   digests, milestone data). Digests and the desync trace skip or index pointers (`online/client/diagnostics/probe_digest.cpp`,
   `online/client/diagnostics/desync_trace.cpp`, `documentation/archive/netcode-research/errata.md` item 1).
7. Do not change the number of sim ticks, the tick skip check (`sub_828A0360`) or when pad state enters the sim, per copy.
   Under dev netplay the input thread's `sub_828972A8` calls are dropped and one update runs per frame at the VdSwap hook
   (`online/client/netplay/netplay_hooks.cpp`); `XamInputGetCapabilities` reports pads 0 and 1 connected regardless of hardware, and
   `XamInputGetKeystrokeEx` is silenced.
8. Do not make a rule change on one copy. Every gameplay change must be decided from state all copies share (the Blaze
   game's attributes, set in the lobby before the puck drops) and deployed to all players: `online/client/match/match_rules.cpp`
   (no game misconduct in EASHL), `online/client/match/fight_rules.cpp`, `shared/gameplay/overtime.cpp`, `online/client/match/three_on_three.cpp`,
   `online/client/lobby/lobby_positions.cpp`. Mixed versions part (`online/client/netplay/sim_rng.cpp`: "Every copy of a match has to run it (a game
   release; mixed versions part)"), which is why Blaze refuses mismatched clients (`online/client/network/version_refusal.cpp`).
9. Do not change FP rounding/flush state or SIMD behaviour on the sim thread (`ctx.fpscr.csr` mirrors MXCSR;
   `FpProbe`, `NHL_FP_PROBE=1`, logs changes).
10. Do not touch guest memory the sim owns from another thread without a lock, and do not hold a game lock across a
    guest call that can block on another lock (`shared/gameplay/camera_director_lock.cpp` gives up its lock after a few ms to avoid
    deadlock with game locks).

### 4.2 What is safe

- Render-only and UI-only work: drawing, overlays, branding, name tags, lobby pictures, chat, spectator UI. These run on the
  render thread or in the FE update, and read replay-owned data. They must still not write sim-owned memory
  (`documentation/archive/netcode-research/r6-render-reads.md`: render DOES write NHLCameras `+0x1A0`/`+0x1C8`, anim data and draws from the
  main RNG; these writes are known sources of divergence).
- Changes that alter only thread timing: `shared/runtime/freelist_lock.cpp` (the hooks "are the generated functions with the
  REX_ENTER/LEAVE_GLOBAL_LOCK lines removed ... so only thread timing changes"), `shared/performance/frame_pacing.cpp`
  (`sub_827E2BC8` GPU poll sleep, `sub_827F0D88` swap queue; "Simulation speed does not follow the frame rate").
  Validate with two copies running the same match and comparing per-tick digests (`NHL_PROBE=1`, `tools/analysis/digest_compare.py`,
  `tools/e2e/otp_match.ps1`); `documentation/archive/perf-cpu-notes.md` records such a run.
- Pass-through probes that only read: `shared/diagnostics/thread_probe.cpp`, `shared/diagnostics/audio_probe.cpp`, `shared/diagnostics/diag_hooks.cpp`,
  `online/client/diagnostics/probe.cpp`. Reading sim state from the sim thread at a tick boundary is safe; do not take locks the sim takes.
- "Is this the sim thread": `InSimPass()` (thread-local flag set inside `sub_828ADFD8`). `ReadPlayState` in
  `online/client/netplay/sim_pass.h` reads live play versus stoppage (SITCOM state 4 and sub-state 1).

### 4.3 Determinism switches (all in `offline/`, `online/client/` and `shared/`)

| Switch | Default | File | What |
|---|---|---|---|
| `NHL_DET_TICKCLOCK=1` | off | `online/client/netplay/det_clock.cpp` | ns stopwatch reads `base + sim ticks x 16,666,667 ns`; re-based at the ScriptsManager constructor `sub_834D1F98`, held until the first A tick |
| `NHL_DET_SCRIPTCLOCK` | online queue only by default | `online/client/netplay/det_clock.cpp` | scopes `sub_8265CAD8` virtualization to calls made by `sub_834C6388`; one stream record maps to 33,333,333 ns (two 60 Hz frames) |
| `NHL_DET_SYNCJOBS=1` | off | `online/client/netplay/sim_sync_jobs.cpp` | jobs kicked inside a sim pass in live play run on the sim thread; `NHL_DET_PASS_TIMER=1` logs pass cost |
| `NHL_DET_CAMGATE` | on when `NHL_ONLINE` is set, `=0`/`=1` forces | `online/client/netplay/sim_camera_gate.cpp` | cut-in camera flag shadowed from sim-thread state |
| `NHL_DET_SIMRNG` | on when `NHL_ONLINE` is set, `=0` off | `online/client/netplay/sim_rng.cpp` | main RNG re-seeded each A tick |
| `NHL_DET_RNGSEED=<u32>` | unset | `online/client/netplay/netplay_hooks.cpp` (`sub_82775F68`) | pins the boot RNG seed |
| CMake `NHLLEGACY_DET_LOG2` | OFF | `online/client/netplay/det_log2.*`, `CMakeLists.txt` | deterministic `log2f` for `vlogefp` (recompiles all generated files) |
| `NHL_NETPLAY=host` or `join:<ip>`, `NHL_NETPLAY_CLOCK=...` | off | `online/client/netplay/netplay.h` | dev two-PC lockstep, quantized guest clock, RNG reseed |

See [simulation and netplay](../game/simulation-and-netplay.md) for the online design that these support.

## 5. Threads

Guest threads are real host threads. A hook runs on whichever thread made the guest call. Names and entries below come
from `documentation/archive/netcode-research/digest-2b.txt` and `digest-3.txt` (NHL Legacy, dumped image).

| Thread | Entry / origin | Does | Hook relevance |
|---|---|---|---|
| main thread | CRT init `sub_82899A80` | creates the NHL Sim Thread then sleeps forever | none |
| NHL Sim Thread | entry `0x828B2420`, created by `sub_828B2490`, 256 KB stack; loops `while (!*(u8*)0x83B6F114) sub_828ADFD8(*(u32*)0x83B6F028)` | app init, FE (Apt) update, `sub_8314E1A0` (calls the Blaze/network pump `sub_83145B10` at most every 16 ms), netcode per tick (`sub_831489F8`, `sub_83145AA0`), file-cache pump, the 60 Hz ticks; sleeps 1 ms via `KeDelayExecutionThread` only when no tick ran | LOCKSTEP-SENSITIVE. Hooks: `sub_828ADFD8`, `sub_828A0360`, `sub_8340A670` |
| NHL Render Thread | entry `sub_8345A958`, created by `sub_8345A9C8` from `sub_828B0720`, 64 KB stack | polls RenderTrigger+0x11 every 1 ms (the sim sets it at the end of each pass via `sub_8345AA48`), runs the render task `sub_83612350` under the GameContainer lock `0x83BFEAA0` and draws replay-owned data | render/UI hooks; must not write sim state |
| Input thread | created lazily on the first pad read (`digest-3.txt` D19: created by `sub_8360F458`, entry `0x8360F3F0`, polls in `sub_8360EFA0` then sleeps 8 ms, about 125 Hz) | polls pads via `XamInputGetState`; `online/client/netplay/netplay_hooks.cpp` says the input-manager update `sub_828972A8` runs on the game's input thread on a ~120 Hz timer | `shared/input/input_block.cpp`, `online/client/netplay/netplay_hooks.cpp` |
| Job workers | `AI jobs af0`, `AIRend jobs af1`, `AIRend jobs af2`, `JobManager 4 Audio` (EA::Jobs) | animation and AI fan-out; the sim thread joins them (`sub_834301A8`, `sub_83457C30`) | part of the sim's result: scheduling affects determinism (`online/client/netplay/sim_sync_jobs.cpp`) |
| AssetStream threads | `AssetStream::Load 0x824A39A0`, `Unpack 0x824A3B28`, `Translate 0x824A3A88`; two `rw::core::filesys` threads `0x82767510`; `FileCopier::Thread 0x827662B0` | file and archive I/O | file opens come through the VFS devices (section 6) |
| Audio mixer | frame `sub_830A93D8`, job dispatch `sub_830A7EE8`, post-process `sub_830AB9B0` | mixes and submits the 5.1 frame | `shared/diagnostics/audio_probe.cpp` |
| Host (SDK) threads | GPU Commands, VSync, XMA, timer thread | not guest code | SDK; patched in `tools/sdk/` |
| Host (RinkSide) threads | `online/client/spectating/c1_capture.cpp` (own TCP thread), crash-report log flush (`shared/diagnostics/crash_report.cpp`), `shared/diagnostics/dev_watch.cpp`, `shared/diagnostics/cpu_sampler.cpp`; other `online/client/*` and `src/voice*` threads (unknown, see the feature docs) | not guest code; read guest memory only through `base` | see [client online](../online/client-online.md) |

Practical consequences:
- Handoff sim to render is a flag, not a wait; the render thread never blocks the sim (`digest-2b.txt` H7/H8). At boot the sim
  thread spin-waits for the render task to acknowledge four requests; a build without a render thread must acknowledge them.
- `Sleep`/timer behaviour of guest waits can be seen with `NHL_THREAD_PROBE=1`; `thread_probe.txt` is keyed by guest thread
  start address and return address. `ThreadProbeMark(ctx, "name")` tags an event (used for `VdSwap`,
  `InputManagerUpdate`).
- The host stack of a guest thread mirrors the guest call chain (each guest function is a real C++ function), so a host
  profiler or crash trace shows `sub_XXXXXXXX` names from `nhllegacy.pdb` (`shared/diagnostics/audio_probe.cpp` profiler,
  `shared/diagnostics/cpu_sampler.cpp`, `shared/diagnostics/crash_report.cpp`). `shared/diagnostics/stick_caller_trace.h` uses `RtlCaptureStackBackTrace` plus
  `llvm-symbolizer --obj=nhllegacy.exe <rva>` to name the callers of a file open.

## 6. Asset overlay devices

Summary: the game opens `cache:\<logical path>` before falling back to the `.big` archive under `game:\`
(`shared/filesystem/union_device.h`). RinkSide mounts a `UnionDevice` as `\CACHE` (symlink `cache:`) so loose files in the extracted
`_compiled` tree override archive content without repacking the un-reversed EA `.big` format.

### 6.1 Mount (shared/app/nhllegacy_app.h, `NhllegacyApp::OnPostSetup`)

| Directory | Role |
|---|---|
| `cache_root()/guest` | writable "upper" layer (the game's scratch cache: `809284.ver`, `admanager_cache_images/`, ...). Writes always land here |
| `game_data_root()/_compiled` | read-only "lower" layer: the extracted loose-asset tree (about 45,000 files), via `LooseTreeDevice` |
| `game_data_root()/_mods` | whole-file replacements and additions, served over `_compiled` (see 6.3) |
| `cache_root()/generated` | files generated at startup by `shared/frontend/branding_assets.cpp` (`branding::PrepareAssets(loose_root, generated)`); highest priority overlay. Registered with `LooseTreeDevice::SetGeneratedRoot`. Modern-team wrappers (`shared/frontend/modern_team_assets.cpp`, `modern::PrepareAssets(loose_root, game_data_root()/"_mods")`) are written into `_mods` instead |
| `game_data_root()/_loose_tex` | optional `.dds` texture override root (`override_root`) |

If `_compiled` does not exist the device is a plain `HostPathDevice` on the scratch dir. `OnPostSetup` removes
`cache_dir/fe` first ("Files made at startup never go in the scratch cache: the guest opens files relative to their
folder and a scratch folder wins as a whole, so one file there hid everything else in its folder").

### 6.2 `UnionDevice` (shared/filesystem/union_device.h, .cpp)

- Class `nhllegacy::UnionDevice : rex::filesystem::Device`; members `upper_` (`HostPathDevice`, writable) and `lower_`
  (`LooseTreeDevice`). `Initialize()` succeeds if the upper layer does (the lower layer is best effort); `lower_active()`
  tells whether the loose layer initialised and is what `OnPostSetup` logs (`[loose-overlay] mounted ...` or
  `... UNAVAILABLE`).
- `ResolvePath(path)`: upper wins, else lower. Resolving a parent for a create returns the writable upper entry.
- Gotcha: the guest opens most asset files RELATIVE to a directory handle, which goes through `Entry::GetChild` on the
  directory entry, not through `ResolvePath`. So per-file synthesis lives in `LooseTreeDevice`'s entry tree. And if the
  upper layer has a directory, that whole directory is the upper one's: files that exist only in the lower layer do not
  show through (the reason generated files are not written to scratch).
- `NHL_LOOSE_PROBE=1`: logs each distinct `cache:\` path resolved once, tagged `scratch`, `loose` or `miss`
  (`[loose-probe]`). Volume metadata (`name()`, `attributes()`, allocation units) mirrors the upper layer.

### 6.3 `LooseTreeDevice` (shared/filesystem/loose_tree_device.h, .cpp)

- `class LooseTreeDevice : Device` is read-only (`is_read_only() == true`), name `\Device\LooseTree`. It mirrors the
  `_compiled` tree into `LooseTreeEntry` nodes built once at `Initialize()` (`Populate()` recurses, ~1 s startup over 45k
  files; the overlay folders are listed once per directory, not statted per file).
- Overlay precedence for a file at `rel`: `overlay_roots()` = `[generated root (if set), player mods (<game>/mods/<name>, last on first; documentation/game/mods.md), <game>/_mods]`; the first root that
  has the file wins; else `_compiled/<rel>`. Names match case-insensitively (Windows). `mods_root()` is
  `compiled_root_.parent_path() / "_mods"`. Files only in an overlay are added to the tree (`AddOverlayOnly`, e.g. a new
  player's photo). An empty (0-byte) overlay file is ignored with `[mods] ... is empty` when the game's file is not empty (a
  disk-full write once crashed the game at every start: crash reports 2026-11-08, `_mods\db\nhlng.db`). Startup log:
  `[mods] <root>: N files replace the game's, M added`. Example use: `db/nhlng.db` with an updated roster
  (`tools/content/roster_default.py`).
- `LooseTreeEntry::Open()` decides what the guest receives (checked in this order):
  1. directory -> `HostFile` (reads return EOF; used for relative opens and enumeration);
  2. hooks that observe or serve opens: `nhl::observer::OnAssetOpen`, `nhl::spectate_ui::ServeAsset(path)` (the spectator
     state movie and menu commands, from memory), `nhl::fast_boot::OnAssetOpen`, `nhl::online::OnAssetOpen`;
  3. diagnostics: `NHL_LOG_ASSET_OPENS` (`[asset-open] path (N bytes)`), `nhl::menu_probe::Log`, `NHL_TRACE_STICK_OPEN`
     (writes `stick_caller_trace.txt`, first 8 `stick*.big` opens under `sticks`), `NHL_TRACE_TEXLIB_OPEN` (writes
     `texlib_caller_trace.txt` for `rendering\playerstick\texlib_*`), `.vp6` opens set env `NHL_VP6_LAST_OPEN_HOST` for
     `shared/media/vp6_bridge.cpp`, `.db` opens log `[db-open]` (marked TEMP in the code);
  4. `.rx2` with loose `.dds` override -> synthesized `.rx2` in a `MemFile` (below), when built with `NHLLEGACY_HAVE_RX2FFI`;
     `NHL_INJECT_CAPTURE` also registers the served bytes with the injection registry;
  5. the 3 on 3 outdoor rink: while `nhl::online::ThreeOnThreeOutdoorIce()` is true, `rendering\icesurface\` decals
     `ice_hotspot_0_0_cm.rx2`, `ice_hotspot_1_0_cm.rx2`, `centerlogo_510_cm.rx2` are branded (`PatchArenaTextures`) and then
     served opaque, laid onto white ice (`branding::OntoOutdoorIce`; the frost is drawn only where a decal is opaque);
  6. RinkSide branding: `.rx2` under `rendering\stadium\`, `jumbotron\`, `icesurface\`, `puck\`, `banner\` are passed through
     `nhl::branding::PatchArenaTextures` (EA logos redrawn); files with no EA art are remembered (`unbranded_`) and streamed;
  7. otherwise `HostFile` streams the host file (reads serialised per handle by `read_mu_`).
- `.dds` -> `.rx2` (`BuildSynth`): per texture `<rel>.rx2`, it looks for loose DDS in two layouts: (A) a folder named like the
  `.rx2` WITH extension, `override_root/<rel>/<NN>.dds`; (B) the bulk exporter layout, a folder named after the stem holding
  `<NN>_<name>.dds`, or for a single texture a flat `<stem>.dds` (slot 0). Slot index = leading digits of the DDS stem. Folder
  A wins over B. The original `.rx2` is the template; conversion is `rx2ffi_replace_textures` (Rust static lib `tdb-rx2-ffi`,
  `shared/filesystem/rx2_ffi.h`, linked only when `RX2FFI_LIB` exists, else the feature is off). Logs `[rx2-override] ...`. Errors log
  `conversion failed (rc=...)` and the original is served. Synthesis is cached per entry (`synth_resolved_`), serialised by
  `synth_mutex()`.
- To replace a game file: put it under `<game>\_mods\<same relative path as in _compiled>`; remove it to restore the
  original. Do not put replacement files in the scratch dir.

### 6.4 `InjectionRegistry` (shared/renderer/core/injection_registry.h, .cpp)

Purpose: the owned "beta" D3D12 backend replays captured GPU traces (`.xtr`); textures that were resident BEFORE the capture
are zero-filled on replay. The registry maps guest texture addresses back to loose `.rx2` assets so they can be injected
into guest RAM at replay. This path is reference-only (superseded by the Vulkan backend, `documentation/archive/current-status.md`) but the
code is built into the target.

- `InjectionRegistry::Get()` singleton, thread-safe (mutex): `RegisterRx2(relpath, bytes, len)` decodes each slot with
  `rx2ffi_decode_slot` and stores `hash(first kHashPrefix=4096 bytes) -> {relpath, slot}`; zero prefixes are rejected both on
  register and lookup; hash is FNV-1a 64; a collision between different assets logs `[inject] prefix-hash ... collision`
  (first wins). `ScanDirectory(root, relative_root)` registers every `*.rx2` (case-insensitive) under a directory.
  `LookupBytes`, `RecordResolved(addr, relpath, slot)`, `CorrelateRecord(addr, data, len)`, `registry_size()`,
  `resolved_count()`.
- Sidecar: `WriteSidecar(path)` writes `{"version":1,"captures":[{"addr":"0x...","rx2":"rel/path.rx2","slot":N}, ...]}`
  (forward slashes); `ParseSidecar(path)` reads it with a minimal scanner that keeps each field inside its own `{}` (a
  missing field must not borrow the next entry's: that would inject into the wrong address).
- Callers: `LooseTreeEntry::Open` (register served bytes when `NHL_INJECT_CAPTURE` is set) and
  `shared/renderer/core/nhl_command_processor.cpp`: `NHL_INJECT_CORRELATE` (hash guest RAM at each texture fetch base at draw time;
  hits become sidecar entries; only bases below `0x20000000`), `NHL_INJECT_REGISTRY_ROOT` / `_CATEGORIES` (pre-scan a root),
  `MaybeInjectBetaTextures` (reads `NHL_BETA_INJECT` `"<addr>=<relpath.rx2>[:slot];..."`, `NHL_BETA_INJECT_SIDECAR` or
  `<NHL_REPLAY_XTR>.inject.json`, root `NHL_BETA_INJECT_ROOT`). Linear (non-tiled) ARGB8888 slots are skipped unless
  `NHL_BETA_INJECT_ALLOW_LINEAR` is set. The sidecar is written next to the trace (`<trace>.inject.json`) or as
  `capture.inject.json` under the capture root.

## 7. Finding functions (how agents located things)

Typical workflow, in order of cost:

1. Get a searchable image. The `.xex` on disk is LZX-compressed (string search finds nothing). Either dump the mapped
   image: `NHL_DUMP_IMAGE=1 nhllegacy.exe` writes `guest_image_dump.bin` (`kImageBase 0x82000000`, `kImageSize 0x1EA0000`,
   VA = `0x82000000 + file offset`) and exits without launching the guest (`LaunchModule` override in `shared/app/nhllegacy_app.h`,
   also documented in `documentation/archive/sim-engine-re-plan.md` and `documentation/reference/nhl12-decomp-reference/editplayer-equipment-enumeration.md`
   section 7); or use an offline flat decompressed image (`documentation/archive/sim-engine-re-plan.md` mentions
   `default.decompressed.exe`, "a flat decompressed image, exactly 0x1EA0000 bytes"). The dump holds initial image contents
   only; runtime-built data (heap objects) is not in it.
2. Strings and `__FILE__` handles. Retail asserts left EA source paths in `.rodata` (for example
   `...\nhlfrontend\leaguelogic\GmModeData.cpp`). Locate the string VA in the image, then find the function that loads that
   address: `tools/franchise_re/find_franchise_code.py <image> --generated generated/default --out <file>` (stage 1 scans
   strings by keyword, stage 2 maps string VAs to the enclosing `sub_X` by tracking `lis/addi/ori` arithmetic per register).
   Neighbours in the address space are the same translation unit (`documentation/archive/sim-engine-re-plan.md` "FRANCHISE ENGINE PINNED").
3. Globals: `tools/re/find_global_refs.py 0xADDR ...` (functions whose `lis rX,HI` + displacement reach the address or
   +-0x40 of it; reports load or store).
4. Callers and containment: `tools/re/func_at.py 0xADDR ...` (nearest function start at or below, generated file, direct
   callers); `tools/re/find_callers.py <image> <hexaddr>` scans the flat image for `b/bl` to a target (code range
   `0x82450000-0x8398E530`); `tools/archive/d3d9_probe.py` and `tools/archive/d3d9_label.py` walk the generated call graph (D3D9 cluster);
   `tools/archive/profile_funcs.py` counts fixed-point instruction density to find codec kernels.
5. Register-installer and data-layout hunts (`tools/archive/find_slot_installer.py`, `find_object_around_slot.py`,
   `find_field100_store.py`): patterns over the flat image for `lis rN,HI` followed by `stw`/`addi` with a given
   displacement.
6. Runtime tracing (the generated code does not tell you which path runs):
   - call-count and argument pass-through hooks (the D3D9 tap, `shared/diagnostics/audio_probe.cpp` `NHL_AUDIO_PROBE_CALL`);
   - `shared/diagnostics/thread_probe.cpp`, `shared/diagnostics/menu_probe.cpp`, `online/client/diagnostics/probe.cpp` for pacing;
   - `NHL_WATCH` hardware write watchpoints with the writing function's call chain (`shared/diagnostics/dev_watch.cpp`), `NHL_WATCH_TEXT`
     (who reads a label), `NHL_SAMPLE=<ms>` (guest call chain of each thread, "where a screen waits forever"),
     `NHL_CRASH_STACK=1` (writes `crash_stack.txt`);
   - `NHL_CPU_SAMPLE=<delay s>` (+ `NHL_CPU_SAMPLE_SECONDS`, `NHL_CPU_SAMPLE_STACKS`) writes `cpu_samples.txt`;
   - `NHL_APT_TRACE=1` logs the front end's ActionScript `trace()` (`[apt] ...`, hook `sub_833FBEA0`, which also feeds
     `nhl::online::OnAptTrace` on every build);
   - `NHL_LOG_ASSET_OPENS=1`: which loose assets a screen opens (this is how the stick picker catalog was observed);
   - `guest_stacks.txt`: the in-process stack sampler's output (two snapshots 10 s apart, lines `tid=... name=... lr=...
     r1=...` then `stack: <lr> <-<caller> ...`). Annotate with
     `python tools/re/annotate_guest_stacks.py generated/default/nhllegacy_register.cpp guest_stacks.txt`, which maps each `LR` to
     `sub_XXXXXXXX+offset` using the `SetFunction(0x...)` table. The copy at the repo root is a snapshot from one run, not
     a maintained file; regenerate it rather than trusting it.
   - GPU side: `.xtr` captures and replay (`NHL_CAPTURE_*`, `NHL_REPLAY_XTR`, see `documentation/archive/codex-onboarding.md` section 3).
7. Import trace (what kernel calls a code path starts to use): section 7.1.
8. Static dumps of engine data tables: `NHL_DUMP_TUNABLES` (name catalog of the tweak registry, `shared/gameplay/tunable_registry_dump.h`,
   writes `tunable_registry.txt/.json`), `NHL_DUMP_TUNABLES_RUNTIME` (live values after boot, `NHL_DUMP_DELAY_MS`),
   `NHL_DUMP_OVERALL_WEIGHTS` / `NHL_DUMP_OVERALL_RUNTIME` (`shared/diagnostics/overall_weights_dump.h`), `NHL_ANIM_DECODE` (headless call
   of the real `DctAnimationAsset` decoder, `shared/media/anim_decode.cpp`). The tweak object is the name slot minus 8: type code at
   `+0x10`, a bool's value the byte at `+0x1D`, an int's or float's the word at `+0x28` (`tr_decode_tweak`; the old editor bug of
   reading `record+8` as the value is fixed, commit 7feaa95).

Hand-off conventions: guest addresses are written `0x8XXXXXXX` or `sub_8XXXXXXX`; "vfn 0xNN" is a vtable byte offset; "+0xNN"
is a struct field offset; `*0xADDR` means "the pointer stored at ADDR". The netcode notes mark confidence (high/medium/low)
and `(corrected)` where a verifier changed an earlier claim.

### 7.1 Import tracer (shared/diagnostics/import_trace.h, import_trace.gen.cpp, tools/codegen/gen_import_trace.py)

- What: a logging pass-through for every guest kernel import that no other file overrides. Off by default and not compiled:
  configure with `-DNHLLEGACY_IMPORT_TRACE=ON` (adds `shared/diagnostics/import_trace.gen.cpp`; each wrapper costs a call and an
  atomic per import). At runtime set `NHL_IMPORT_TRACE=1`; `NHL_IMPORT_TRACE_FIRST=<n>` (default 4) is how many calls of each
  import are logged.
- Log line: `[imports] #<n> <Name>(<r3>, <r4>, <r5>, <r6>, <r7>, <r8>) -> <r3 after> lr <lr>` (hex, 8 digits). The arguments are
  read BEFORE the call, the result after.
- `gen_import_trace.py` reads `generated/default/nhllegacy_init.cpp` for the import list (`__imp__<Name> }` entries), removes
  every import already overridden anywhere in `offline/`, `online/client/` and `shared/`, `shared/renderer/`, `shared/gpu/`, `tools/replay` (pattern `REX_[A-Z_]+(__imp__Name`
  and `NHL_(TRACE|SOCKET)_IMPORT(Name`), and writes one `NHL_IT(Name, id)` per remaining import (237 at time of generation,
  `kCount`). Rerun it after adding an import override, or the new override and the tracer collide (duplicate symbol).
- `nhl::import_trace::Call(name, sym, id, ctx, base)` finds the SDK implementation with
  `GetProcAddress(GetModuleHandleA("rexruntimerd.dll") or "rexruntime.dll", "__imp__<Name>")`, caches it per id (arrays of 1024
  slots), and calls it. If the runtime does not export the symbol it logs `[imports] rexruntime does not export <sym>` and
  returns `r3 = 0`. Use it as a model to chain to the SDK from a raw import hook.
- Gotcha: the generated file is checked in; do not edit it by hand (`GENERATED ... do not edit`).

## 8. Common pitfalls (each seen in the code or its notes)

| Pitfall | Where seen | What to do |
|---|---|---|
| Register clobbering: the original overwrites `r3`-`r12`, so an argument read after the call is garbage | `online/client/netplay/sim_camera_gate.cpp` (`create` saved first), `online/client/netplay/det_clock.cpp` (`stopwatch` saved) | copy what you need into locals before `__imp__sub_X` |
| Side call from a hook corrupts the hook's own registers or stack | `shared/app/language.cpp`, `shared/frontend/favorite_team_probe.cpp`, `shared/rosters/guest_roster.cpp` | use `rex::CallFrame`, a fresh frame below `r1`, aligned |
| A full replacement that forgets callee-saved registers, `r1` or `lr` | `shared/runtime/script_stack_guard.cpp` | save and restore by hand |
| Calling `sub_X` from inside its own hook (recursion) or `__imp__sub_X` when you meant the hooked behaviour | `online/client/netplay/det_clock.cpp` uses `__imp__` on a context copy | choose deliberately |
| Stale or freed guest pointers: a vtable word that points at data after the object was freed and reused | prod 2026-11-11 crash class: `sub_8249F0C0` called a "vtable" at `0xFE025E7C`; `shared/runtime/script_stack_guard.cpp` validates object, vtable (in `.rdata`) and slot (in code) before calling; `shared/runtime/heap_guard.cpp` validates the allocator table | validate before indirect calls through objects you did not construct |
| Writing raw host pointers where guest ones are needed, or the reverse | `GuestAlloc` pattern in `shared/runtime/guest_memory.h` | strings and buffers the guest reads go in guest memory |
| Endianness: raw host loads of guest data | `GuestF32`, `LoadBE32` | use macros or `byteswap` |
| Physical-range addresses without `REX_PHYS_HOST_OFFSET` | `shared/diagnostics/thread_probe.cpp`, `shared/diagnostics/diag_hooks.cpp` | add the offset in raw `base + a` code |
| Unmapped pages: raw loads can fault | stack walks, memory scanners | `VirtualQuery`-guarded readers |
| A hook placed on the wrong function: static labels were wrong, frequency decided | `documentation/archive/highcut-m1-tap-correlation.md` (`sub_827EF8E0` was not the draw) | confirm with call counts, not only static shape |
| Hooks added to shared tails or inlined code do not fire | `CMakeLists.txt` comment on `shared/gpu/hooks/anim_capture.cpp`: "the runtime-hook above is dead - never fires" | check the function is a real entry and is reached; add a first-call log |
| Env-gated hook costs on every call | `online/client/diagnostics/probe.cpp` style | read the env once into a `static const bool` |
| Cross-thread state without synchronisation | `shared/diagnostics/audio_probe.cpp`, `online/client/netplay/det_clock.cpp` | atomics/mutex; keep sim-thread-only data marked "Sim thread only" |
| Sim-state difference between copies from per-machine data (profile camera, wall clock, heap address, host libm, job order, render-thread RNG draws) | section 4 | see determinism rules |
| Codegen changed (SDK patch, manifest, functions list) but generated sources were not regenerated | `documentation/archive/status-2026-11-29.md`, `documentation/archive/perf-cpu-notes.md` | rerun codegen, rebuild, check that the compile line for the file appears |
| Adding or removing functions reshuffles which generated `.cpp` holds what (full rebuild) | `documentation/reference/nhl12-decomp-reference/recompilation/xenondecomp-notes.md` section 7 (NHL 12 numbers; the effect is the same) | batch codegen config changes |
| A function hooked by two features (duplicate symbol) | `CMakeLists.txt` d3d9 comment | one hook, call both features |
| Using NHL 12 addresses on this binary | `documentation/reference/nhl12-decomp-reference/` | never; verify in the NHL Legacy image |
| `PCH` changes code in some TUs | section 9 | follow `_nhl_no_pch_regex` and `pch_fixup.h` |
| A committed manifest with a developer path | `documentation/archive/status-2026-11-29.md` "Known bugs" | do not copy it; use the repo's own file |

## 9. Build plumbing that affects hooks

### 9.1 `shared/app/pch_fixup.h`

- Force-included right after the precompiled header into every PCH source (`set_property(SOURCE ... COMPILE_OPTIONS -include
  shared/app/pch_fixup.h)` in `CMakeLists.txt`; generated sources and the sources in `_nhl_no_pch_regex` skip the PCH and the fixup).
- Why: clang with the Microsoft ABI records which copy constructor a `throw` needs, but a PCH does not save that record. An inline
  library function from the PCH that throws (`std::vector` `_Throw_bad_array_new_length`, `std::filesystem`, `std::system_error`,
  ...) then gets "copy bitwise" in its exception tables, which is wrong for classes that own memory (`runtime_error`'s message).
- Content: `namespace nhl_pch_fixup { inline void Throw(const std::<class>& e) { throw e; } ... }` with one overload per class
  thrown by non-template PCH functions (bad_alloc, bad_array_new_length, bad_cast, bad_optional_access, bad_variant_access,
  bad_weak_ptr, runtime_error, range_error, system_error, format_error, ios_base::failure, filesystem_error,
  chrono::nonexistent_local_time, chrono::ambiguous_local_time). The functions are never called, so they emit nothing.
- Maintenance: adding a header to the PCH can add a class; `tools/re/pch_irdiff.py` shows it as an IR difference. Details:
  `documentation/workflows/build-speed-src.md` (about 20 sources keep compiling without the PCH because it changes their code, for example
  `netplay.cpp`, `injection_registry.cpp`).

### 9.2 Source lists

`CMakeLists.txt` lists every source under `NHLLEGACY_SOURCES` and the VK-only block. A new hook file must be added there
(for example `target_sources(nhllegacy PRIVATE src/my_hook.cpp)`). Netcode determinism files are in the VK/online block;
`online/client/netplay/det_log2.cpp` is only added when `NHLLEGACY_DET_LOG2` is ON. There is no hook registration table: the strong symbol is the
registration.

## 10. Worked examples: engine-level hooks read for this guide

Lockstep column: S = runs on the sim thread and is lockstep-sensitive, U = UI/render/diagnostic only, T = changes thread timing only.

| File | Hooked or called guest functions (as the code comments establish) | What it changes | Lockstep |
|---|---|---|---|
| `online/client/netplay/det_clock.cpp` | `sub_828A0360` (skip check at the top of every sim tick, only caller `sub_828ADFD8`); `sub_8265CAD8` (EA stopwatch elapsed, r3 = stopwatch); `sub_834D1F98` (ScriptsManager constructor, at match load via `sub_828AD098` -> `sub_834D22C0`); skips the offline tick generator `sub_8360C2A0` (return address `0x8360C2C4`) when it reads the stopwatch | counts ticks; with `NHL_DET_TICKCLOCK` makes the ns stopwatch `0x83BF9248` follow the tick | S |
| `online/client/netplay/sim_sync_jobs.cpp` | `sub_828ADFD8` (the sim pass); `sub_826FFA00` (job kick); `sub_82E54AC0` (jm vfn 0x2C, FE job flag `0x83BF91A4`); `sub_8340A670` (AiModule0 Module::Update, A tick); calls `sub_826FFB50`, `sub_826FF030`, `sub_826FFBA8` | runs jobs inline on the sim thread in live play (`NHL_DET_SYNCJOBS`); `InSimPass()`; tick timers | S |
| `online/client/netplay/sim_camera_gate.cpp` | `sub_83462E58` (NHLCameras vfn 0x280, "cut-in camera is live"); `sub_83462FE0` (vfn 0x1E8, profile camera id); `sub_834C6C90` (pre-faceoff cut-in); with `shared/gameplay/camera_director_lock.cpp`: `sub_834677A0` (vfn 0xC4), `sub_83467988` (vfn 0x34), `sub_83454748` (camera reset) | shadow flag from sim-thread state; broadcast cameras treated as non-broadcast in the pre-faceoff cut-in | S |
| `shared/gameplay/camera_director_lock.cpp` | `sub_83454748`, `sub_83454C70`, `sub_834665C0`, `sub_834677A0`, `sub_83467988`, `sub_83468230`, `sub_83468D50` | one recursive lock (`NHL_CAM_LOCK=0` off) so sim and render do not race on the director's end orientation | touches camera data both threads use; keep identical results (S/U) |
| `online/client/match/goal_camera.cpp` | `sub_83467E18` (vf+0x28, which camera is on screen), `sub_836673D8` (view build), `sub_834553D8` / `sub_83434790` (its angles and fov) | keeps the celebration cut-in off this copy's screen for a while after a goal (`NHL_GOAL_CAM_HOLD=0` off) | U |
| `online/client/netplay/sim_rng.cpp` | no hook of its own: called from the StartMatch hook (`sub_8313E798`, in `online/client/spectating/observer.cpp`) and AI0's update (`online/client/diagnostics/probe.cpp`) | main RNG re-seeded each A tick (`NHL_DET_SIMRNG`) | S |
| `online/client/netplay/netplay_hooks.cpp` | `sub_82775E30` (RNG generator), `sub_82775F68` (RNG seed), `sub_828972A8` (input manager update), `__imp__VdSwap`, `__imp__XamInputGetCapabilities`, `__imp__XamInputGetKeystrokeEx` | dev lockstep netplay seam; frame boundary hook used by probes too | S (input) and U |
| `shared/runtime/freelist_lock.cpp` | `sub_827009A8` (free-list push), `sub_82700908` (refcount +-1 at obj+4), `sub_82700C20` (pop wrapper), `sub_826FDB20`, `sub_826FE700` (64-bit tagged push); left locked: `sub_827009C8` (pop), `sub_82700A10`, `sub_827005B8`, `sub_826FE778`, `sub_826FDBC8` | lock-free atomics in the game allocator (`NHL_FREELIST_LOCK=global` restores) | T |
| `shared/runtime/heap_guard.cpp` | `sub_82714390` (engine free; asks each of up to 19 allocators `vfn +32` owns, `+28` free; framework `*0x83D945EC`) | `free(NULL)` returns early; corrupt allocator entries are reported and skipped | S (any thread) |
| `shared/runtime/script_stack_guard.cpp` | `sub_8249F0C0` (script stack replace top n), `sub_8249F160` (pop one); interpreter `sub_82483F48`, `sub_82489A18`, `sub_8248CC38`, `sub_82485268` | validated vtable calls; skips bad objects | U (front end) |
| `shared/app/language.cpp` | `sub_826F2EC8` (ION_Platform.GetShowLanguageSelection), `sub_826F53D0` (SetLanguage); calls `sub_8299F578` (service SetLanguage), `sub_8247AE78` | remembers the language in `<user data>\language.txt` | U |
| `shared/performance/frame_pacing.cpp` | `sub_827F0D88` (swap queue), `sub_827E2BC8` (D3D GPU wait poll); D3D Swap is `sub_827F0F38` | fps cap through the presentation interval; polite GPU poll | T |
| `shared/diagnostics/thread_probe.cpp` | imports `KeDelayExecutionThread`, `KeWaitForSingleObject`, `NtWaitForSingleObjectEx`, `KeWaitForMultipleObjects`, `NtYieldExecution`, `NtSetTimerEx` | records waits (`NHL_THREAD_PROBE`) | U |
| `shared/diagnostics/audio_probe.cpp` | `sub_830A7EE8`, `sub_830A93D8`, `sub_830AB9B0`, `sub_827F0F38`, `sub_830B0D70`, `sub_830AE7D0`, `sub_830B88E0` and further `sub_825xxxxx` functions | mix dump (`NHL_MIX_DUMP`), profiler (`NHL_AUDIO_PROF`), FP-mode probe (`NHL_FP_PROBE`) | U |
| `shared/diagnostics/diag_hooks.cpp`, `shared/media/vp6_hooks.cpp`, `shared/frontend/apt_trace.cpp` | Guest base capture, movie decoding and frontend trace dispatch |
| `shared/media/composite_readback.cpp` | `sub_836214A8` (resolve into TargetTexture), `sub_83621610` (screenshot resolve: EASHL pro head picture), `sub_836213E0` (Linearizer) | readback_resolve "full" during a composite so helmets read their own pixels (`NHL_COMPOSITE_READBACK=0` off) | U (render data, CPU readback) |

## 11. Hook inventory by source file (grep, approximate)

This list was built with a search for `REX_HOOK_RAW|REX_FUNC|REX_HOOK|REX_EXTERN` on `sub_XXXXXXXX` / `__imp__Name` in `offline/`, `online/client/` and `shared/`,
`shared/renderer/` and `shared/gpu/`. It misses hooks defined through macros that paste the address (for example `NHL_AUDIO_PROBE_CALL`,
`NHL_SOCKET_IMPORT`). The meaning of each function is in [function-index.md](function-index.md) and the feature docs; the files
under `online/client/` are described in [client online](../online/client-online.md), [spectating](../online/spectating.md) and
[GM Connected](../online/gm-connected.md). I did not read every file in this table for this guide; only the files in section 10
and the headers listed in section 12 were read in full.

| File | Functions |
|---|---|
| `shared/gpu/hooks/anim_capture.cpp` | `sub_82CA7330 sub_82CA7BD0 sub_82CA8B88 sub_82CA8C60 sub_82CA9618 sub_82CA9B20 sub_82CE3750` (DctAnimationAsset decode chain, `NHL_ANIM_CAPTURE`) |
| `shared/gpu/hooks/d3d9_resources.cpp` | `sub_827E2140 sub_827E3140 sub_827E5938 sub_827E5DB8 sub_827E6480 sub_827EB7D0 sub_827EB928 sub_827EF8E0 sub_827F1C88 sub_827FFEC8 sub_82800798 sub_83739050` (D3D9 resource graph, `NHL_HIGHCUT`, reference-only) |
| `online/client/social/chat_hooks.cpp` | `sub_82520218 sub_82E972E8` |
| `shared/frontend/favorite_team_probe.cpp` | `sub_826EB0E8 sub_826EB1D8 sub_826EBA18 sub_826F1948 sub_829F9E18 sub_82A7E588 sub_82ACF1A8 sub_82BAC198 sub_82BD0FE0 sub_82BDB1B0` |
| `shared/profile/save_guard.cpp` | `sub_830685D0` (XamContentClose) |
| `online/client/lobby/lobby_pictures.cpp` | `sub_825AC9D0 sub_825AF500 sub_825AF628` |
| `shared/diagnostics/menu_probe.cpp` | `sub_826FBD68 sub_8299B4A8` (FE update) |
| `online/client/profile/name_tag_hooks.cpp` | `sub_82E2CE90 sub_82E302D0 sub_83610A68 sub_83614068 sub_836589C8 sub_83665BC0` |
| `shared/gameplay/goalie_interference.gen.cpp` (`tools/codegen/goalie_interference_gen.py`) | `sub_8331B1B0` |
| `shared/gameplay/goalie_interference.cpp` | `sub_83488448` (log a held penalty a goal calls), `sub_83485BD0` (rig switch `NHL_TEST_GI_HUMAN`) |
| `shared/gameplay/overtime.cpp` | `sub_829B3BB8 sub_8330BEA0 sub_83311140 sub_83311BA8 sub_8331A180 sub_8331B508 sub_8331E470 sub_83322870 sub_83324440 sub_83384D08 sub_833C25B8 sub_833CC3E0 sub_833CCE18 sub_833FAE30` |
| `shared/gameplay/pro_unlocks.cpp` | `sub_82966270 sub_82A392B0 sub_82ABC138 sub_82BC2238 sub_82BC2B48 sub_82BC2B98` |
| `shared/gameplay/shootout_camera.cpp` | `sub_834469B0 sub_83447300 sub_83447C50` |
| `shared/diagnostics/camera_probe.cpp` | `sub_833FB6E8 sub_83434428 sub_83463040 sub_83463060` |
| `online/client/spectating/spectate_ui.cpp` | `sub_824963E8 sub_824968A8 sub_82496950` |
| `online/client/spectating/c1_capture.cpp` | `sub_8331E8A8 sub_8341C8C8` |
| `online/client/diagnostics/desync_trace.cpp` | `sub_8320EDB0 sub_835443F8` |
| `online/client/match/fight_rules.cpp` | `sub_8330EAB0 sub_833C7BA0 sub_83522198` |
| `online/client/netplay/story_barrier.cpp` | `sub_82E268C0 sub_8330D460 sub_83315EB8 sub_834D52F8` |
| `online/client/gm-connected/gmc_fixes.cpp` | `sub_8298A438 sub_82A2ED68 sub_82A30F58 sub_82A57778 sub_82A5C4D0 sub_82B1FAC8 sub_82B5F560 sub_82E27EC0 sub_82EA3680 sub_82EA3A90 sub_8316D6B8 sub_831746E0 sub_83193BA0 sub_831D0FF8` |
| `online/client/gm-connected/gmc_team_select.cpp` | `sub_82BEA798 sub_82BEB4C0 sub_831AAEA8` |
| `online/client/gm-connected/gmc_trace.cpp` | 17 league-reply functions `sub_82983458 ... sub_831AF0F0` (`NHL_GMC_TRACE`) |
| `online/client/hut/hut_goalie.cpp`, `hut_store.cpp` | `sub_82FCF050`; `sub_82F74128` |
| `online/client/hut/hut_legacy.cpp` | `sub_82B387A8`, `sub_82F7B0E0`, `sub_82F7EA00`, `sub_82F82DE0`, `sub_82F98DC8` |
| `online/client/lobby/lobby_positions.cpp` | `sub_8313D6F0 sub_83147D20` |
| `online/client/match/match_rules.cpp` | `sub_8313A320 sub_8313A340 sub_831408C0 sub_83481650` |
| `online/client/spectating/observer.cpp` | 31 functions in `0x8313xxxx`-`0x8331xxxx` (netcode, queue manager, StartMatch `sub_8313E798`, multi comm `sub_83210B60`, ...) |
| `online/client/spectating/observer_alias.cpp`, `observer_feed.cpp`, `observer_join.cpp`, `observer_versus.cpp` | `sub_831423E0 sub_832122C8 sub_832170E0 sub_8360C910`; `sub_83367988`; `sub_8330C830 sub_8337D6E0 sub_83426430`; `sub_83210EE8` |
| `online/client/network/` | Xbox Live imports, address resolution and tunnel transport. See the [client map](../../online/client/README.md) for roster, session and game hooks. |
| `online/client/diagnostics/probe.cpp` | `sub_8313A8B8 sub_83371880 sub_83438728 sub_8360E098 sub_8360E5B0` |
| `online/client/lobby/session_settings.cpp` | `sub_831E76E0 sub_831E99E8 sub_8326AAB0 sub_8326E018 sub_8326E078 sub_8327BD60 sub_8327BE20 sub_832C19B0` |
| `online/client/netplay/sync_vote.cpp` | `sub_831417E0 sub_8320E8C0 sub_8320ECA0` |
| `online/client/match/three_on_three.cpp` | `sub_832F0240 sub_836110E8 sub_8369D298` |
| `online/client/lobby/club_format.cpp` | `sub_82E7CA00 sub_82EFCA60 sub_832F4808 sub_832F4870` |
| `online/client/network/tunnel_reuse.cpp`, `version_refusal.cpp`, `versus_repeat.cpp` | `sub_82503C18`; `sub_826EAF48 sub_826EF6F8 sub_826F3830 sub_82E63B88 sub_82E64230 sub_82E651C8 sub_82E78330 sub_82EB9208`; `sub_825831F0 sub_8320F170` |

## 12. Files read in full for this guide

`shared/renderer/core/injection_registry.h/.cpp`, `shared/app/pch_fixup.h`, `shared/filesystem/union_device.h/.cpp`, `shared/filesystem/loose_tree_device.h/.cpp`,
`shared/diagnostics/import_trace.h`, `shared/diagnostics/import_trace.gen.cpp` (head and tail; it is generated, 237 `NHL_IT` lines),
`online/client/netplay/det_clock.cpp`, `online/client/netplay/sim_sync_jobs.cpp`, `online/client/netplay/sim_camera_gate.cpp`, `online/client/netplay/sim_rng.cpp`, `online/client/netplay/sim_pass.h`, `online/client/netplay/det_log2.*`,
`online/client/netplay/netplay_hooks.cpp`, `online/client/netplay/netplay.h`, `shared/diagnostics/thread_probe.cpp`, `shared/runtime/freelist_lock.cpp` (first half), `shared/runtime/heap_guard.cpp`,
`shared/runtime/script_stack_guard.cpp`, `shared/runtime/kernel_stubs.cpp`, `shared/diagnostics/stick_caller_trace.h`, parts of `shared/diagnostics/diag_hooks.cpp`,
`shared/diagnostics/audio_probe.cpp`, `shared/app/language.cpp`, `shared/frontend/favorite_team_probe.cpp`, `shared/app/nhllegacy_app.h` (mount and dump sections),
and the header comments of the other files cited. Not covered in depth: `online/client/*` hook bodies, `shared/frontend/branding_assets.cpp`
(2,541 lines, Apt movie patching), `shared/gameplay/tunable_registry_dump.h`, `shared/renderer/` (see [renderer](../renderer.md)).
