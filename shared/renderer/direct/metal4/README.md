# Native Metal 4 Direct

## Verification plan

Use the Direct command reader and game-local shader inventory on a Metal 4 device.
Keep all data derived from the player's game under the ignored build directory.

| Possible failure | Observable check |
| --- | --- |
| Wrong device or unexpected graphics dependency | Require a Metal 4 queue and compiler. Check the linked libraries and report the device. |
| Missing game, mismatched shader hashes, or partial shader inventory | Check the count against the shipped list and fail an incomplete run. |
| Unsupported guest shader, swapped stages, invalid interpolators or texture bindings | Convert both stages, link each real pipeline on the GPU, report the failing shader pair and error. |
| Pipeline reused with a different sample count, blend mode or color mask | Include all Direct pipeline fields in the key. Verify the full list twice, with zero additional compilations on the second pass. |
| Wrong attachment format, channel order, command submission, residency or completion | Submit an offscreen draw, wait with a deadline and compare pixel values including a masked channel. |
| A synthetic test passes while a real match is wrong | Keep the launcher choice experimental and opt-in. Compare captured game draws and CPU vs. CPU matches with the original renderer before promoting it. |

For the textured draw, check tiled addressing, byte order, vertical orientation,
sampling at pixel centers and stale texture contents after reusing the same
guest address. Use a different color pattern on each frame, mask no channels
and compare every pixel after the three-slot queue has wrapped twice.

For geometry, alternate automatic triangle strips and indexed triangle lists.
Read 16-bit and 32-bit big-endian indices from the same guest address and
exercise a nonzero base vertex. Verify both triangle interiors and the shared
edge against the same reference image. Reject a guest index range that extends
past the buffer before reading it.

## Live acceptance checks

Run on an isolated profile using the launcher helper. Confirm Metal 4 on the
GPU worker, swaps, the guest gamma ramp, correct colors in screen captures,
no invalid API calls and no unhandled draw types. Check a CPU vs CPU faceoff
with both teams unassigned. Watch transitions into stoppages, equipment
composites and the same texture address being overwritten. Check that a normal
launch still uses the original Metal driver, including when the helper is
absent. Check both launcher settings after restarting. Use the same resolution,
V-Sync, frame limit and scene for performance runs.

## 720p, 1080p and 1440p presentation checks without a window

Run the live command reader through the Metal 4 backend and the presenter's
queue. An uninitialized attachment, missed clear, wrong depth swizzle or
fallback to stale CPU memory after a page notification can darken a frame.
Use a changing, known depth across the whole screen and verify the resolved
color. Also stream changed texture contents at a fixed address across both
frame slots. Check for stale frames, unsafe reuse while the GPU is busy,
red/blue swaps, misplaced edges, broken gamma, invalid API calls or a
missing queue handoff. Compare every output pixel after draining the queue.
This does not cover game lighting shaders, guest video decoding or timing.

## Repeatable performance comparison

Use the same device, power mode, build flags and pixel checks on both builds.
Time full batches of the 1440p packet stream after warmup, including the
last completion. Keep API validation on for correctness and off for timing.
Check opaque overdraw and normal presentation separately. Alpha-tested
draws must still reject fragments, independent of the preceding pipeline.
Switching the destination texture must not overwrite an older frame, and
partial copies must preserve neighboring pixels. Capture the elapsed time,
frame count and pixel result. These packets do not measure match FPS.

After running `tools/e2e/macos_metal4.sh`, time the same offscreen renderer
without the validation layer. Set `DYLD_LIBRARY_PATH` to the shader library
directory if the libraries use a local prefix.

```bash
out/metal4/metal4_check out/game/_compiled/shaders --benchmark
```

Each workload warms eight frames and measures 128 more. Compare the
medians across several alternating runs. Cold pipeline creation occurs
before the timed batches. Use the regular check for alpha rejection,
split copies, resolved output and pipeline inventory validation.


Set `RINKSIDE_BENCH_SPLIT=1` for a single-layer timing run with two
half-width copies per frame. This exercises the two-sample compute
resolve. Check the `tiles` count and the readback in addition to timing.
