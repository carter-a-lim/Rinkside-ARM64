#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace nhl::puck_shadow {
// puck.fxo's shadow quad uses pixel c44 (shadowColour). Change only its
// colour and opacity for this draw. Scale the native fade, including zero.
inline constexpr uint64_t kVertex = 0xd47e58069bc07b98ULL;

template <class Registers, class Write, class Draw>
bool Tint(int value, Registers& registers, Write write, Draw draw) {
  constexpr unsigned color = 0x4400 + 4 * 44;
  const auto rgb = value < 0 ? std::array{0.f, .22f, 1.f} : std::array{1.f, .16f, .005f};
  uint32_t saved[4];
  for (unsigned i = 0; i < 3; ++i) {
    saved[i] = registers[color + i];
    write(color + i, std::bit_cast<uint32_t>(rgb[i]));
  }
  saved[3] = registers[color + 3];
  const float opacity = std::min(1.f, 1.65f * std::bit_cast<float>(saved[3]));
  write(color + 3, std::bit_cast<uint32_t>(opacity));
  const bool ok = draw();
  for (unsigned i = 0; i < 4; ++i) write(color + i, saved[i]);
  return ok;
}
}  // namespace nhl::puck_shadow
