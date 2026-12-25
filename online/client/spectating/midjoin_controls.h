// A human's control settings, which the simulation runs on (midjoin_controls.cpp).
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace nhl::midjoin {

// Lineup entry +0x20 (the control scheme), +0x24 and +0x2C..+0x2F (four on/off settings).
using Controls = std::array<uint8_t, 6>;
constexpr Controls kDefaultControls{0, 1, 1, 1, 1, 1};

Controls EntryControls(uint8_t* base, uint32_t entry);
void SetEntryControls(uint8_t* base, uint32_t entry, const Controls& controls);
// This copy's own player's, from the signed-in profile.
Controls OwnControls(uint8_t* base);
// Those `join` ("<team>:<lineup entry>:<gamertag>") brings with his player. Any thread.
void KeepControls(const std::string& join, const Controls& controls);
Controls ControlsOf(const std::string& join);
// Rig only (NHL_TEST_CONTROLS). Any thread, often.
void TestControls(uint8_t* base);

}  // namespace nhl::midjoin
