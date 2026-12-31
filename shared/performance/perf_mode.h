// Performance mode: hide cosmetic scene content to save GPU time.
// Only GPU draws are dropped; every guest update (animation, culling jobs,
// replay recording, RNG draws) still runs, so a copy with these settings stays
// in lockstep with a copy without them. See documentation/renderer.md 3.2.
#pragma once

#include <cstdint>

namespace nhl::perf {

// Crowd: 0 full (game default), 1 empty seats (fans and props hidden, seats
// kept), 2 off (fans, props and seats hidden).
enum : int { kCrowdFull = 0, kCrowdEmptySeats = 1, kCrowdOff = 2 };

int GetCrowdMode();           // current mode; reads nhl_enhancements.ini once
void SetCrowdMode(int mode);  // live; does not save (the overlay saves)

// Other cosmetic items, one bit each (key `perf_hide`, env NHL_PERF_HIDE).
enum : uint32_t {
  kHidePostFx = 1u << 0,         // bloom, depth of field, colour effects
  kHideIceReflection = 1u << 1,  // players and arena mirrored in the ice
  kHideGlassReflection = 1u << 2,
  kHideShadows = 1u << 3,        // character, planar and environment shadows
  kHideCoaches = 1u << 4,
  kHideCrowdFlashes = 1u << 5,   // camera flashes in the stands
  kHideParticles = 1u << 6,      // skate spray and Lynx particles (snow, sparks)
  kHideExtraOfficials = 1u << 7,  // keep the game's single referee; saved as `four_officials`, set by default
  kHideAll = (1u << 8) - 1,
};

// Rendering only. Keep the normal-mode preference available to both settings menus.
bool ShowFourOfficials();
uint32_t GetHidden();         // current bits; reads nhl_enhancements.ini once
void SetHidden(uint32_t bits);  // live; does not save

}  // namespace nhl::perf
