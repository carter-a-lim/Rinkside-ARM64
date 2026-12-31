#include "shared/media/threes_wipe.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <vector>
#include <rex/hook.h>
#include <rex/types.h>
#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"
#include "shared/frontend/branding.h"

namespace nhl::arcade {
namespace {
constexpr int width = 1024, height = 512;

// Distance along a ray to a five-pointed star, sheared like the title.
// Compute once. The movie itself only changes the size of the rings.
struct Star {
  std::vector<float> radius;
  std::vector<uint8_t> title;
  Star() : radius(width * height) {
    try {
      title = branding::ThreesReplayTitle();
    } catch (const std::exception&) {
      // The star still plays if the bundled typeface is missing.
    }
    for (int j = 0; j < height; ++j) {
      const float y = (j + .5f - 256) / 256;
      for (int i = 0; i < width; ++i) {
        const float x = (i + .5f - 512) / 288 + .48f * y;
        const float a = std::abs(std::remainder(std::atan2(x, -y) + .075f, 1.25663706f));
        radius[j * width + i] = std::hypot(x, y) * (std::cos(a) + 2.27f * std::sin(a));
      }
    }
  }
};
}  // namespace

// These transitions have a separate alpha track. Leave that track, audio,
// skip handling and the cut to/from the replay under the movie player's control.
void DrawThreesWipe(uint8_t* base, uint32_t d, int frame) {
  if (frame < 0 || !online::ArcadeThrees() || !REX_LOAD_U32(d + 28) || REX_LOAD_U32(d + 80) != 3 ||
      REX_LOAD_U32(d + 88) == 1) return;
  auto plane = [&](int offset) -> uint8_t* {
    const uint32_t address = REX_LOAD_U32(d + offset);
    return address ? base + address + REX_PHYS_HOST_OFFSET(address) : nullptr;
  };
  auto y = plane(16), u = plane(20), v = plane(24);
  const int yp = REX_LOAD_U32(d + 48), up = REX_LOAD_U32(d + 52), vp = REX_LOAD_U32(d + 56);
  if (!y || !u || !v || yp != width || up != width / 2 || vp != width / 2) return;
  static const Star art;
  const float size = std::min(1.12f, .12f + .075f * frame);
  const float zoom = std::clamp((frame - 6) * .08f, .45f, 1.f);
  for (int j = 0; j < height; ++j) {
    // The VP6 planes are stored bottom-up.
    const int row = height - 1 - j;
    const int ty = 96 + int((j - 256) * 1.68f / zoom);
    for (int i = 0; i < width; ++i) {
      const float r = art.radius[j * width + i];
      const float ring = r - frame * .049f;
      const float band = ring - std::floor(ring);
      const int light = (width - i + 2 * (height - j)) / 20 + int(band * 27);
      int luma = 93 + light, blue = 85 - light / 3, red = 229 - light / 2;
      if (r < size * .82f) {
        luma = (i < 512) == (j < 256) ? 221 : 186;
        blue = 136;
        red = 124;
      } else if (r < size * .89f || std::abs(r - size) < .018f || band < .045f) {
        luma = 35;
        blue = 140;
        red = 136;
      }
      const int tx = 384 + int((i - 512 + .23f * (j - 256)) * 1.55f / zoom);
      if (!art.title.empty() && tx >= -24 && tx < 792 && ty >= -16 && ty < 208) {
        const int ink = tx >= 0 && tx < 768 && ty >= 0 && ty < 192 ? art.title[ty * 768 + tx] : 0;
        luma = 26 + ink * 208 / 255;
        blue = 141 - ink * 13 / 255;
        red = 131;
      }
      y[row * yp + i] = uint8_t(luma);
      if (!((i | j) & 1)) {
        u[row / 2 * up + i / 2] = uint8_t(blue);
        v[row / 2 * vp + i / 2] = uint8_t(red);
      }
    }
  }
}
}  // namespace nhl::arcade

#ifdef __APPLE__
// Windows already intercepts the same publish in vp6_hooks.cpp.
REX_EXTERN(__imp__sub_8277CC98);
extern "C" REX_FUNC(sub_8277CC98) {
  const auto frame = nhl::arcade::MovieFrame(ctx);
  const uint32_t d = ctx.r9.u32;
  const bool transition = ctx.r6.u32 == 1024 && ctx.r7.u32 == 512;
  __imp__sub_8277CC98(ctx, base);
  if (transition) nhl::arcade::DrawThreesWipe(base, d, frame);
}
#endif
