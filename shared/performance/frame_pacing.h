// Guest frame-rate cap (see shared/performance/frame_pacing.cpp).

#pragma once

#include <cstdint>

namespace nhl::frame_pacing {

// Applies a frame-rate cap: 0 = Console (the game's interval at 60 Hz), -1 =
// uncapped, otherwise frames per second; capped is a frame limiter at the swap
// (NHL_FRAME_LIMITER=0: by the vblank, Console = pass-through). NHL_FPS_CAP overrides `fps_cap`. Sets
// the SDK guest_vblank_rate cvar, so it must run before the GPU is set up.
// Uncapped disables host V-Sync. Lockstep netplay retains its original pacing.
void Configure(int32_t fps_cap);

// Called on the game thread at the start of D3D Swap (sub_827F0F38): holds the
// frame until its slot when a frame limiter is active.
void BeforeSwap();

// True while a match is being played: the game presents at interval 1 in
// gameplay and 2 in its menus (read before the cap rewrites it).
bool InGameplay();

// The guest GPU read-pointer wait poll (REX_HOOK_RAW(sub_827E2BC8)): how many
// times it was entered and how long it spent inside, since the last call.
// Read and reset by the slow-frame probe.
struct GuestWaitStats {
  uint64_t calls = 0;
  double total_ms = 0.0;
  double max_ms = 0.0;
};
GuestWaitStats TakeGuestWaitStats();

}  // namespace nhl::frame_pacing
