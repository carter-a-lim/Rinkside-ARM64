#pragma once
#include <cstdint>

namespace rex::kernel {
class GuestAddressSpace;
}

// The Metal driver runs on a separate thread. Read the same local settings
// as the panel, without touching a guest thread context or the sim.
struct OfficialsHost {
  rex::kernel::GuestAddressSpace* memory;
  bool (*enabled)();
  uint32_t (*goals)();
  int (*shadow_puck)();
  bool (*announcement)();
};

extern "C" __attribute__((visibility("default"))) void RinkSideInstallOfficials(const OfficialsHost* host);
