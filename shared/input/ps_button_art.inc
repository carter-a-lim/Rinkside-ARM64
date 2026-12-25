// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

// --- PlayStation button icons (shared/input/ps_buttons.cpp) ----------------------------
// The menus' button icons are fe/ion/external/ion_sports07/platform/proxy/art/<button>.big,
// each one XPR2 texture (DXT5, 32 or 64 texels a side) drawn 1:1 from its top-left corner:
// the visible part is a smaller rectangle there, the rest is edge padding. Face buttons,
// Start, Back and Guide get RinkSide's own PlayStation pictures (tools/content/ps_button_art.py,
// shared/assets/branding/ps); the shoulder, trigger and stick icons keep the game's white
// shapes and get new lettering (LB -> L1, LS -> L, ...).
namespace {
// Render the Xbox keycaps directly at the target density. Coordinates are
// relative to the cap radius, with a one-texel antialiasing band.
Image XboxFace(char letter, unsigned size) {
  const unsigned ink = letter == 'a' ? 0x83ed59 : letter == 'b' ? 0xff5659 :
                       letter == 'x' ? 0x52afff : 0xffd340;
  Image img{size, size, Bytes(size_t(size) * size * 4)};
  const float step = 2.f / size;
  auto coverage = [step](float d) { return std::clamp(.5f - d / step, 0.f, 1.f); };
  for (unsigned j = 0; j < size; ++j) {
    for (unsigned i = 0; i < size; ++i) {
      const float x = (i + .5f) * step - 1, y = (j + .5f) * step - 1;
      const float r = std::hypot(x, y);
      auto line = [=](float a, float b, float c, float d) {
        const float u = c - a, v = d - b;
        const float t = std::clamp(((x - a) * u + (y - b) * v) / (u * u + v * v), 0.f, 1.f);
        return std::hypot(x - a - t * u, y - b - t * v);
      };
      float dist;
      if (letter == 'a') {
        dist = std::min({line(-.41f,.49f,0,-.49f), line(.41f,.49f,0,-.49f),
                         line(-.26f,.16f,.26f,.16f)});
      } else if (letter == 'b') {
        const float bowl = std::hypot(std::max(0.f, x - .06f), std::abs(y) - .245f);
        dist = std::min(line(-.3f, -.49f, -.3f, .49f), std::max(-.3f - x, std::abs(bowl - .245f)));
      } else if (letter == 'x') {
        dist = std::min(line(-.38f,-.49f,.38f,.49f), line(.38f,-.49f,-.38f,.49f));
      } else {
        dist = std::min({line(-.41f,-.49f,0,.04f), line(.41f,-.49f,0,.04f), line(0,.04f,0,.49f)});
      }
      auto p = img.at(i,j);
      const float base = std::lerp(34 - 19*y, 102 - 55*y, coverage(.91f - r));
      for (unsigned k = 0; k < 3; ++k)
        p[k] = uint8_t(std::lerp(base + k*4, float((ink >> (16 - k*8)) & 255), coverage(dist - .095f)));
      p[3] = uint8_t(255 * coverage(r - .986f));
    }
  }
  return img;
}

enum PsArt : unsigned {
  kCross, kCircle, kSquare, kTriangle, kOptions, kCreate, kPs,
  kLabelL, kLabelR, kLabelL1, kLabelR1, kLabelL2, kLabelR2, kLabelL3, kLabelR3, kPsArtCount
};
constexpr unsigned kPsArtResource = 10220;  // shared/assets/branding/branding.rc.in, in PsArt order
struct PsButton {
  const char *stem;
  PsArt art;
  unsigned w, h;             // the visible rectangle of a replaced picture (0: lettering only)
  PsArt second = kPsArtCount;  // the lettering of a second texture (LB/RB, LT/RT pairs)
};
constexpr PsButton kPsButtons[] = {
    {"a", kCross, 22, 22},     {"b", kCircle, 22, 22},     {"x", kSquare, 22, 22},
    {"y", kTriangle, 22, 22},  {"start", kOptions, 26, 22}, {"select", kCreate, 26, 22},
    {"hud", kPs, 29, 29},      {"lb", kLabelL1, 0, 0},      {"rb", kLabelR1, 0, 0},
    {"lbrb", kLabelL1, 0, 0, kLabelR1}, {"lt", kLabelL2, 0, 0}, {"rt", kLabelR2, 0, 0},
    {"ltrt", kLabelL2, 0, 0, kLabelR2},  {"l3", kLabelL3, 0, 0},      {"r3", kLabelR3, 0, 0},
    {"las", kLabelL, 0, 0},    {"las_all", kLabelL, 0, 0},  {"las_d", kLabelL, 0, 0},
    {"las_l", kLabelL, 0, 0},  {"las_lr", kLabelL, 0, 0},   {"las_none", kLabelL, 0, 0},
    {"las_r", kLabelL, 0, 0},  {"las_u", kLabelL, 0, 0},    {"las_ud", kLabelL, 0, 0},
    {"ras", kLabelR, 0, 0},    {"ras_all", kLabelR, 0, 0},  {"ras_d", kLabelR, 0, 0},
    {"ras_l", kLabelR, 0, 0},  {"ras_lr", kLabelR, 0, 0},   {"ras_none", kLabelR, 0, 0},
    {"ras_r", kLabelR, 0, 0},  {"ras_u", kLabelR, 0, 0},    {"ras_ud", kLabelR, 0, 0},
};
struct PsArtSet {
  std::mutex draw;
  std::unique_ptr<Art> art[kPsArtCount];
};
PsArtSet &PsArts() {
  static PsArtSet set;
  static std::once_flag once;
  std::call_once(once, [] {
#ifndef __APPLE__
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE)
      throw std::runtime_error("COM unavailable");
#endif
    for (unsigned i = 0; i < kPsArtCount; ++i)
      set.art[i] = std::make_unique<Art>(kPsArtResource + i);
  });
  return set;
}
unsigned Luma(const uint8_t *p) { return (p[0] * 299u + p[1] * 587u + p[2] * 114u) / 1000u; }
// The game's dark lettering on a white button shape replaced by `label`: the opaque dark
// texels with light opaque texels on both sides on their row are the letters; their
// rectangle (and its anti-aliased rim) is refilled from the light texels around it, row by
// row, and the label is drawn into it at the letters' height. False when no letters are found.
bool Reletter(Image &img, const Art &label) {
  const unsigned w = img.w, h = img.h;
  auto light = [&](unsigned x, unsigned y) {
    const auto p = img.at(x, y);
    return p[3] >= 200 && Luma(p) >= 170;
  };
  auto dark = [&](unsigned x, unsigned y) {
    const auto p = img.at(x, y);
    return p[3] >= 32 && Luma(p) < 170;
  };
  unsigned x0 = w, y0 = h, x1 = 0, y1 = 0;
  for (unsigned y = 0; y < h; ++y)
    for (unsigned x = 0; x < w; ++x) {
      const auto p = img.at(x, y);
      if (p[3] < 200 || Luma(p) >= 110)
        continue;
      bool left = false, right = false;
      for (unsigned k = 1; k <= 7 && !left; ++k)
        left = x >= k && light(x - k, y);
      for (unsigned k = 1; k <= 7 && !right; ++k)
        right = x + k < w && light(x + k, y);
      if (left && right)
        x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    }
  if (x1 < x0 || y1 < y0)
    return false;
  // The letters: dark texels grown from the detected ones, except the shape's own outline
  // (texels within two of a see-through one), so its notches and edges stay. A flood from
  // the see-through texels would also take letters that touch the outline.
  const unsigned bx0 = x0 > 2 ? x0 - 2 : 0, by0 = y0 ? y0 - 1 : 0;
  const unsigned bx1 = std::min(x1 + 2, w - 1), by1 = std::min(y1 + 1, h - 1);
  const size_t count = size_t(w) * h;
  std::vector<uint8_t> outside(count), mask(count);
  std::vector<size_t> queue;
  for (unsigned y = 0; y < h; ++y)
    for (unsigned x = 0; x < w; ++x) {
      if (img.at(x, y)[3] >= 32)
        continue;
      for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
          const int nx = int(x) + dx, ny = int(y) + dy;
          if (nx >= 0 && ny >= 0 && nx < int(w) && ny < int(h))
            outside[size_t(ny) * w + unsigned(nx)] = 1;
        }
    }
  for (unsigned y = y0; y <= y1; ++y)
    for (unsigned x = x0; x <= x1; ++x) {
      const auto p = img.at(x, y);
      if (p[3] >= 200 && Luma(p) < 110) {
        bool left = false, right = false;
        for (unsigned k = 1; k <= 7 && !left; ++k) left = x >= k && light(x - k, y);
        for (unsigned k = 1; k <= 7 && !right; ++k) right = x + k < w && light(x + k, y);
        const size_t i = size_t(y) * w + x;
        if (left && right && !outside[i]) mask[i] = 1, queue.push_back(i);
      }
    }
  for (size_t i = 0; i < queue.size(); ++i) {
    const unsigned x = unsigned(queue[i] % w), y = unsigned(queue[i] / w);
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const int nx = int(x) + dx, ny = int(y) + dy;
        if (nx < int(bx0) || nx > int(bx1) || ny < int(by0) || ny > int(by1)) continue;
        const size_t j = size_t(ny) * w + unsigned(nx);
        if (!mask[j] && !outside[j] && dark(unsigned(nx), unsigned(ny)))
          mask[j] = 1, queue.push_back(j);
      }
  }
  // Plus a texel all round: the letters' light anti-aliased rim, else left as grey specks.
  for (size_t i : queue) {
    const unsigned x = unsigned(i % w), y = unsigned(i / w);
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const int nx = int(x) + dx, ny = int(y) + dy;
        if (nx < int(bx0) || nx > int(bx1) || ny < int(by0) || ny > int(by1)) continue;
        const size_t j = size_t(ny) * w + unsigned(nx);
        if (!mask[j] && !outside[j] && img.at(unsigned(nx), unsigned(ny))[3] >= 200)
          mask[j] = 2;
      }
  }
  std::vector<std::array<double, 3>> rows(h);
  std::vector<unsigned> samples(h);
  for (unsigned y = 0; y < h; ++y)
    for (unsigned x = 0; x < w; ++x) {
      const size_t i = size_t(y) * w + x;
      if (!mask[i] && light(x, y)) {
        const auto p = img.at(x, y);
        for (unsigned c = 0; c < 3; ++c) rows[y][c] += p[c];
        ++samples[y];
      }
    }
  for (unsigned y = 0; y < h; ++y)
    if (samples[y]) for (double &c : rows[y]) c /= samples[y];
  for (unsigned y = 0; y < h; ++y) {
    if (samples[y]) continue;
    unsigned from = h;
    for (unsigned d = 1; d < h && from == h; ++d) {
      if (y >= d && samples[y - d]) from = y - d;
      else if (y + d < h && samples[y + d]) from = y + d;
    }
    if (from < h) rows[y] = rows[from];
  }
  for (unsigned y = by0; y <= by1; ++y)
    for (unsigned x = bx0; x <= bx1; ++x) {
      if (!mask[size_t(y) * w + x]) continue;
      auto p = img.at(x, y);
      for (unsigned c = 0; c < 3; ++c) p[c] = uint8_t(std::lround(rows[y][c]));
      p[3] = 255;
    }
  // The new letters, as tall as the old ones (narrower when they would not fit the shape).
  unsigned th = y1 - y0 + 1, tw = unsigned(std::lround(th * label.aspect()));
  const unsigned room = bx1 - bx0 + 1;
  if (tw > room)
    tw = room, th = std::max(1u, unsigned(std::lround(tw / label.aspect())));
  if (!th || !tw)
    return false;
  const Image text = label.Draw(tw, th, false);
  const int cx = int(x0 + x1 + 1) / 2, cy = int(y0 + y1 + 1) / 2;
  Over(img, text, unsigned(std::max(0, cx - int(tw) / 2)), unsigned(std::max(0, cy - int(th) / 2)));
  return true;
}
} // namespace
