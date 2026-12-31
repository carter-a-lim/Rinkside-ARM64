// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

// --- EA logos in menus and broadcast overlays --------------------------------
// Each slot is one XPR2 texture inside a frontend BIG. The EA art in it is
// erased and the RinkSide art is drawn into the same footprint (the opaque
// bounding box of the original), so animations built from several frames,
// like the spinning roundels, keep their motion.
struct Image {
  unsigned w = 0, h = 0;
  Bytes rgba; // straight alpha
  uint8_t *at(unsigned x, unsigned y) { return &rgba[(size_t(y) * w + x) * 4]; }
};
#ifdef __APPLE__
#include "shared/app/macos/branding_art.inc"
#else
void Check(HRESULT hr) {
  if (FAILED(hr))
    throw std::runtime_error("RinkSide art decode failed");
}
class Art {
public:
  explicit Art(unsigned resource) {
    auto module = GetModuleHandleW(nullptr);
    const auto found =
        FindResourceW(module, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10));
    if (!found)
      throw std::runtime_error("RinkSide art resource missing");
    const DWORD length = SizeofResource(module, found);
    auto data = static_cast<BYTE *>(LockResource(LoadResource(module, found)));
    if (!data || !length)
      throw std::runtime_error("invalid RinkSide art resource");
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                           CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_)));
    ComPtr<IWICStream> stream;
    Check(factory_->CreateStream(&stream));
    Check(stream->InitializeFromMemory(data, length));
    ComPtr<IWICBitmapDecoder> decoder;
    Check(factory_->CreateDecoderFromStream(
        stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder));
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(decoder->GetFrame(0, &frame));
    ComPtr<IWICFormatConverter> converter;
    Check(factory_->CreateFormatConverter(&converter));
    Check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPRGBA,
                                WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom));
    // The art carries a faint, nearly transparent haze around the logo that
    // would darken whatever it is drawn over: clear it. Then trim the
    // transparent margin so the art's own edges meet the footprint.
    UINT w, h;
    Check(converter->GetSize(&w, &h));
    pixels_.resize(size_t(w) * h * 4);
    Check(converter->CopyPixels(nullptr, w * 4, UINT(pixels_.size()), pixels_.data()));
    for (size_t i = 0; i < pixels_.size(); i += 4)
      if (pixels_[i + 3] <= 24)
        std::fill_n(&pixels_[i], 4, uint8_t(0));
    const auto &all = pixels_;
    WICRect box{INT(w), INT(h), 0, 0};
    for (UINT y = 0; y < h; ++y)
      for (UINT x = 0; x < w; ++x)
        if (all[(size_t(y) * w + x) * 4 + 3] > 24) {
          box.X = std::min(box.X, INT(x));
          box.Y = std::min(box.Y, INT(y));
          box.Width = std::max(box.Width, INT(x) + 1);
          box.Height = std::max(box.Height, INT(y) + 1);
        }
    if (box.Width <= box.X)
      throw std::runtime_error("RinkSide art is empty");
    box.Width -= box.X;
    box.Height -= box.Y;
    ComPtr<IWICBitmap> bitmap;
    Check(factory_->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPRGBA, w * 4,
                                           UINT(pixels_.size()), pixels_.data(),
                                           &bitmap));
    ComPtr<IWICBitmapClipper> clipper;
    Check(factory_->CreateBitmapClipper(&clipper));
    Check(clipper->Initialize(bitmap.Get(), &box));
    source_ = clipper;
    width_ = unsigned(box.Width);
    height_ = unsigned(box.Height);
  }
  double aspect() const { return double(width_) / height_; }
  Image Draw(unsigned w, unsigned h, bool white) const {
    ComPtr<IWICBitmapScaler> scaler;
    Check(factory_->CreateBitmapScaler(&scaler));
    Check(scaler->Initialize(source_.Get(), w, h, WICBitmapInterpolationModeFant));
    // The scaler may hand back its own channel order (BGRA); pin it to RGBA.
    ComPtr<IWICFormatConverter> rgba;
    Check(factory_->CreateFormatConverter(&rgba));
    Check(rgba->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPRGBA,
                           WICBitmapDitherTypeNone, nullptr, 0,
                           WICBitmapPaletteTypeCustom));
    Image out{w, h, Bytes(size_t(w) * h * 4)};
    Check(rgba->CopyPixels(nullptr, w * 4, UINT(out.rgba.size()), out.rgba.data()));
    for (size_t i = 0; i < out.rgba.size(); i += 4) {
      const unsigned a = out.rgba[i + 3];
      for (unsigned c = 0; c < 3; ++c)
        out.rgba[i + c] =
            white ? 255 : uint8_t(a ? std::min(255u, out.rgba[i + c] * 255 / a) : 0);
    }
    return out;
  }

private:
  ComPtr<IWICImagingFactory> factory_;
  ComPtr<IWICBitmapSource> source_;
  Bytes pixels_; // premultiplied RGBA, haze cleared
  unsigned width_ = 0, height_ = 0;
};
#endif

// Xenos texture formats handled here (fetch constant dword 1, low 6 bits).
constexpr unsigned kDxt1 = 0x12, kDxt3 = 0x13, kDxt5 = 0x14, kArgb = 0x06;
struct Layout {
  unsigned format;
  size_t data;          // offset of the base level in the buffer
  unsigned w, h, pitch; // pitch in elements (4x4 blocks for DXT)
  unsigned pitch_div32 = 0, max_level = 0;
  bool packed = false;  // mips 16 texels and smaller share one packed tail
  size_t mips = 0;      // offset of mip level 1 in the buffer (0: no mips)
  size_t size = 0;      // .rx2 only: bytes of the base level plus mips
  unsigned bytes() const { return format == kDxt1 ? 8 : format == kArgb ? 4 : 16; }
  unsigned log2_bytes() const { return format == kDxt1 ? 3 : format == kArgb ? 2 : 4; }
  bool blocks() const { return format != kArgb; }
};
// From the texture fetch constant whose dword 0 is at `fetch`.
Layout FromFetch(const Bytes &t, size_t fetch, size_t data) {
  const uint32_t d0 = Word(t, fetch), d1 = Word(t, fetch + 4), d2 = Word(t, fetch + 8);
  const unsigned format = d1 & 0x3F, endian = (d1 >> 6) & 3;
  if (!(d0 >> 31) || !(((format == kDxt1 || format == kDxt3 || format == kDxt5) && endian == 1) ||
                       (format == kArgb && endian == 2)))
    throw std::runtime_error("unsupported texture format");
  Layout l{format, data, (d2 & 0x1FFF) + 1, ((d2 >> 13) & 0x1FFF) + 1, 0};
  const unsigned wide = l.blocks() ? (l.w + 3) / 4 : l.w;
  l.pitch_div32 = (d0 >> 22) & 0x1FF;
  l.pitch = std::max(l.pitch_div32 * 32 / (l.blocks() ? 4 : 1), (wide + 31) & ~31u);
  l.max_level = (Word(t, fetch + 16) >> 6) & 15;
  l.packed = (Word(t, fetch + 20) >> 11) & 1;
  return l;
}
Layout Describe(const Bytes &t) {
  if (t.size() < 96 || Word(t, 0) != 0x58505232 || Word(t, 4) != 84)
    throw std::runtime_error("not an XPR2 texture");
  return FromFetch(t, 0x48, 96);
}
// DXT blocks are stored with their 16-bit words byte-swapped (endian 8in16).
// `a` is the DXT5 alpha half (nullptr for DXT1), `c` the colour half.
void DecodeBlock(const uint8_t *a, const uint8_t *c, Image &img, unsigned bx,
                 unsigned by) {
  uint8_t alpha[8] = {255, 255, 255, 255, 255, 255, 255, 255};
  uint64_t ai = 0;
  if (a) {
    alpha[0] = a[0], alpha[1] = a[1];
    for (unsigned i = 2; i < 8; ++i)
      alpha[i] = alpha[0] > alpha[1]
                     ? uint8_t(((8 - i) * alpha[0] + (i - 1) * alpha[1]) / 7)
                     : i < 6 ? uint8_t(((6 - i) * alpha[0] + (i - 1) * alpha[1]) / 5)
                             : uint8_t(i == 6 ? 0 : 255);
    for (unsigned i = 0; i < 6; ++i)
      ai |= uint64_t(a[2 + i]) << (8 * i);
  }
  uint8_t color[4][3];
  unsigned ends[2];
  for (unsigned e = 0; e < 2; ++e) {
    const unsigned v = ends[e] = c[2 * e] | (c[1 + 2 * e] << 8);
    color[e][0] = uint8_t((v >> 11) * 255 / 31);
    color[e][1] = uint8_t(((v >> 5) & 63) * 255 / 63);
    color[e][2] = uint8_t((v & 31) * 255 / 31);
  }
  const bool three = !a && ends[0] <= ends[1]; // DXT1 3-colour + transparent mode
  for (unsigned k = 0; k < 3; ++k) {
    color[2][k] = uint8_t(three ? (color[0][k] + color[1][k]) / 2
                                : (2 * color[0][k] + color[1][k]) / 3);
    color[3][k] = uint8_t(three ? 0 : (color[0][k] + 2 * color[1][k]) / 3);
  }
  const uint32_t ci = c[4] | (c[5] << 8) | (c[6] << 16) | (uint32_t(c[7]) << 24);
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
    if (x >= img.w || y >= img.h)
      continue;
    auto p = img.at(x, y);
    const unsigned index = (ci >> (2 * i)) & 3;
    std::copy_n(color[index], 3, p);
    p[3] = three && index == 3 ? 0 : alpha[(ai >> (3 * i)) & 7];
  }
}
// Preserve the existing encoding for cached art and unrelated game modes.
enum class ColorFit { Legacy, Projected };
// Always the 4-colour mode, so DXT1 output is opaque.
void EncodeBlock(Image &img, unsigned bx, unsigned by, uint8_t *a, uint8_t *b, ColorFit fit) {
  float px[16][4] = {};
  float mean[3] = {}, weight = 0;
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned x = std::min(bx * 4 + (i & 3), img.w - 1),
                   y = std::min(by * 4 + (i >> 2), img.h - 1);
    const auto p = img.at(x, y);
    for (unsigned c = 0; c < 4; ++c)
      px[i][c] = p[c];
    const float w = p[3] ? 1.f : 0.f;
    for (unsigned c = 0; c < 3; ++c)
      mean[c] += px[i][c] * w;
    weight += w;
  }
  // Alpha: 8 interpolated levels between the block's extremes.
  if (a) {
    float amin = 255, amax = 0;
    for (auto &p : px)
      amin = std::min(amin, p[3]), amax = std::max(amax, p[3]);
    a[0] = uint8_t(amax);
    a[1] = uint8_t(amin);
    uint64_t ai = 0;
    for (unsigned i = 0; i < 16 && amax > amin; ++i) {
      const float t = (amax - px[i][3]) / (amax - amin) * 7;
      const unsigned step = unsigned(t + 0.5f);
      const unsigned index = step == 0 ? 0 : step == 7 ? 1 : step + 1;
      ai |= uint64_t(index) << (3 * i);
    }
    for (unsigned i = 0; i < 6; ++i)
      a[2 + i] = uint8_t(ai >> (8 * i));
  }
  // Colour: endpoints at the extremes along the principal axis.
  for (auto &m : mean)
    m = weight ? m / weight : 0;
  float axis[3] = {1, 1, 1}, cov[6] = {};
  for (auto &p : px)
    if (p[3]) {
      const float d[3] = {p[0] - mean[0], p[1] - mean[1], p[2] - mean[2]};
      cov[0] += d[0] * d[0], cov[1] += d[0] * d[1], cov[2] += d[0] * d[2];
      cov[3] += d[1] * d[1], cov[4] += d[1] * d[2], cov[5] += d[2] * d[2];
    }
  for (unsigned k = 0; k < 8; ++k) {
    const float n[3] = {cov[0] * axis[0] + cov[1] * axis[1] + cov[2] * axis[2],
                        cov[1] * axis[0] + cov[3] * axis[1] + cov[4] * axis[2],
                        cov[2] * axis[0] + cov[4] * axis[1] + cov[5] * axis[2]};
    const float len = std::max({std::abs(n[0]), std::abs(n[1]), std::abs(n[2])});
    if (len < 1e-3f)
      break;
    for (unsigned c = 0; c < 3; ++c)
      axis[c] = n[c] / len;
  }
  // Power iteration scales by the largest component. Projecting onto a
  // non-unit vector and back would triple the contrast on grey edges.
  if (fit == ColorFit::Projected) {
    const float norm = std::sqrt(axis[0]*axis[0] + axis[1]*axis[1] + axis[2]*axis[2]);
    for (float &component : axis) component /= norm;
  }
  float lo = 1e9f, hi = -1e9f;
  for (auto &p : px)
    if (p[3]) {
      const float t = (p[0] - mean[0]) * axis[0] + (p[1] - mean[1]) * axis[1] +
                      (p[2] - mean[2]) * axis[2];
      lo = std::min(lo, t), hi = std::max(hi, t);
    }
  if (lo > hi)
    lo = hi = 0;
  auto pack = [&](float t) {
    unsigned v[3];
    for (unsigned c = 0; c < 3; ++c)
      v[c] = unsigned(std::clamp(mean[c] + axis[c] * t, 0.f, 255.f));
    return uint16_t(((v[0] * 31 + 127) / 255) << 11 | ((v[1] * 63 + 127) / 255) << 5 |
                    (v[2] * 31 + 127) / 255);
  };
  uint16_t c0 = pack(hi), c1 = pack(lo);
  if (c0 < c1)
    std::swap(c0, c1);
  b[0] = uint8_t(c0), b[1] = uint8_t(c0 >> 8), b[2] = uint8_t(c1), b[3] = uint8_t(c1 >> 8);
  uint8_t palette[4][3];
  const uint16_t ends[2] = {c0, c1};
  for (unsigned e = 0; e < 2; ++e) {
    palette[e][0] = uint8_t((ends[e] >> 11) * 255 / 31);
    palette[e][1] = uint8_t(((ends[e] >> 5) & 63) * 255 / 63);
    palette[e][2] = uint8_t((ends[e] & 31) * 255 / 31);
  }
  for (unsigned c = 0; c < 3; ++c) {
    palette[2][c] = uint8_t((2 * palette[0][c] + palette[1][c]) / 3);
    palette[3][c] = uint8_t((palette[0][c] + 2 * palette[1][c]) / 3);
  }
  uint32_t ci = 0;
  for (unsigned i = 0; i < 16 && c0 != c1; ++i) {
    unsigned best = 0;
    float best_d = 1e9f;
    for (unsigned k = 0; k < 4; ++k) {
      float d = 0;
      for (unsigned c = 0; c < 3; ++c)
        d += (px[i][c] - palette[k][c]) * (px[i][c] - palette[k][c]);
      if (d < best_d)
        best_d = d, best = k;
    }
    ci |= best << (2 * i);
  }
  for (unsigned i = 0; i < 4; ++i)
    b[4 + i] = uint8_t(ci >> (8 * i));
}
// One block of any DXT format (16-bit words already swapped to little endian).
// DXT3 is a 4-bit explicit alpha half followed by an always-4-colour half.
void DecodeAny(unsigned format, const uint8_t *block, Image &img, unsigned bx, unsigned by) {
  if (format == kDxt5)
    return DecodeBlock(block, block + 8, img, bx, by);
  if (format == kDxt1)
    return DecodeBlock(nullptr, block, img, bx, by);
  static const uint8_t opaque[8] = {255, 255};
  DecodeBlock(opaque, block + 8, img, bx, by);
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
    if (x < img.w && y < img.h)
      img.at(x, y)[3] = uint8_t(((block[i / 2] >> (4 * (i & 1))) & 15) * 17);
  }
}
void EncodeAny(unsigned format, Image &img, unsigned bx, unsigned by, uint8_t *block, ColorFit fit) {
  if (format == kDxt5)
    return EncodeBlock(img, bx, by, block, block + 8, fit);
  if (format == kDxt1)
    return EncodeBlock(img, bx, by, nullptr, block, fit);
  EncodeBlock(img, bx, by, nullptr, block + 8, fit);
  std::fill_n(block, 8, uint8_t(0));
  for (unsigned i = 0; i < 16; ++i) {
    const unsigned x = std::min(bx * 4 + (i & 3), img.w - 1),
                   y = std::min(by * 4 + (i >> 2), img.h - 1);
    block[i / 2] |= uint8_t(((img.at(x, y)[3] + 8) / 17) << (4 * (i & 1)));
  }
}
Image Decode(const Bytes &t, const Layout &l) {
  Image img{l.w, l.h, Bytes(size_t(l.w) * l.h * 4)};
  if (l.blocks()) {
    for (unsigned by = 0; by < (l.h + 3) / 4; ++by)
      for (unsigned bx = 0; bx < (l.w + 3) / 4; ++bx) {
        const size_t off = l.data + Tiled(bx, by, l.pitch, l.log2_bytes());
        uint8_t block[16];
        for (unsigned i = 0; i < l.bytes(); i += 2)
          block[i] = t.at(off + i + 1), block[i + 1] = t.at(off + i);
        DecodeAny(l.format, block, img, bx, by);
      }
  } else {
    for (unsigned y = 0; y < l.h; ++y)
      for (unsigned x = 0; x < l.w; ++x) {
        const size_t off = l.data + Tiled(x, y, l.pitch, 2);
        auto p = img.at(x, y);
        p[0] = t.at(off + 1), p[1] = t.at(off + 2), p[2] = t.at(off + 3);
        p[3] = t.at(off);
      }
  }
  return img;
}
// Re-encodes only the elements inside [x0, x1) x [y0, y1) (texels).
void Encode(Bytes &t, const Layout &l, Image &img, unsigned x0, unsigned y0,
            unsigned x1, unsigned y1, ColorFit fit = ColorFit::Legacy) {
  if (l.blocks()) {
    for (unsigned by = y0 / 4; by < std::min((y1 + 3) / 4, (l.h + 3) / 4); ++by)
      for (unsigned bx = x0 / 4; bx < std::min((x1 + 3) / 4, (l.w + 3) / 4); ++bx) {
        const size_t off = l.data + Tiled(bx, by, l.pitch, l.log2_bytes());
        uint8_t block[16];
        EncodeAny(l.format, img, bx, by, block, fit);
        for (unsigned i = 0; i < l.bytes(); i += 2)
          t.at(off + i) = block[i + 1], t.at(off + i + 1) = block[i];
      }
  } else {
    for (unsigned y = y0; y < std::min(y1, l.h); ++y)
      for (unsigned x = x0; x < std::min(x1, l.w); ++x) {
        const size_t off = l.data + Tiled(x, y, l.pitch, 2);
        const auto p = img.at(x, y);
        t.at(off) = p[3], t.at(off + 1) = p[0], t.at(off + 2) = p[1],
        t.at(off + 3) = p[2];
      }
  }
}

// Native menu exports from tools/content/export_menu_logos.cjs.
constexpr unsigned kWhiteEmblem = 10238, kWhiteWordmark = 10239,
                   kWhiteStacked = 10240, kWhiteHorizontal = 10241;
enum ArtId { kEmblem, kWordmark, kTitle, kZamboni, kGmConnected, kZamboniIcon };
enum class Fit {
  kStretch, // fill the EA art's footprint exactly (roundels, spin frames)
  kContain, // keep the art's proportions inside the footprint
  kPanel,   // keep the footprint's shape and colour, art inside it
  kBackdrop, // logo baked into an opaque picture: refill the clip from its
             // border, art inside it
  kTile,    // logo on a plain panel: repaint the clip in its border colour,
            // art inside it
  kErase,   // as kTile, without art
  kClear,   // fully transparent, without art
  kPlain,   // the clip filled with its outline's average colour, without art
  kDisc,    // centre-ice disc: the clip is the disc's inner square bound; the
            // disc is repainted (fill colour, or the colour just inside its
            // rim) and the art drawn inside
  kBareDisc, // as kDisc, without art: plain ice where the logo was
  kSplash,   // full-screen boot picture: rebuilt at twice its size (see Splash),
             // the clip refilled from its sides and the art centred on screen
};
struct Slot {
  const char *archive, *entry;
  ArtId art;
  Fit fit;
  bool white = false;   // single-colour art for single-colour originals
  unsigned clip[4] = {}; // x0, y0, x1, y1: only this part holds the logo
  unsigned area[4] = {}; // kBackdrop: the picture the clip sits in (default: all)
  uint32_t fill = 0;     // kDisc: 0xRRGGBB repaint colour (0: sample the rim)
  unsigned grow = 0;     // kContain: art at this % of the old logo's size (0: 100),
                         // left edge kept, within the clip
  bool lossless = false; // store the texture uncompressed (8888, no DXT blocks)
};
// The boot clouds and Play Now loading panels are light. Use the same
// silhouette in black, preserving anti-aliased coverage at the edges.
Image DrawSlotLogo(const Art &art, const Slot &slot, unsigned w, unsigned h) {
  auto logo = art.Draw(w, h, slot.white);
  if (slot.archive && (slot.fit == Fit::kSplash ||
      std::string_view(slot.archive).starts_with("fe/ion/game/screens/playnow/loadingscreen/")) &&
      NativeMenuThemeEnabled()) {
    for (size_t i = 0; i < logo.rgba.size(); i += 4)
      logo.rgba[i] = logo.rgba[i + 1] = logo.rgba[i + 2] = 0;
  }
  return logo;
}

constexpr const char *kPause = "fe/ion/game/components/dataviz/pausemenuheader.big",
                     *kMatchup = "fe/ion/game/components/nhlmatchuppanel.big",
                     *kScore17 = "fe/ion/game/overlays/overlay_17.big",
                     *kScore27 = "fe/ion/game/overlays/overlay_27.big",
                     *kScore0 = "fe/ion/game/overlays/overlay_0.big",
                     *kScore1 = "fe/ion/game/overlays/overlay_1.big",
                     *kScore24 = "fe/ion/game/overlays/overlay_24.big",
                     *kScore28 = "fe/ion/game/overlays/overlay_28.big",
                     *kScore29 = "fe/ion/game/overlays/overlay_29.big",
                     *kScenario = "fe/ion/game/screens/playnow/loadingscreen/subscreens/"
                                  "subscreenscenariomodedescription.big",
                     *kSave = "rendering/boot/texlib_3.rx2";
const Slot kSlots[] = {
    // Main-menu title above the cup (independent of the press-start logo).
    {"fe/ion/game/components/menu.big", "118", kTitle, Fit::kClear},
    {"fe/ion/external/ion_sports07/components/ticker/logo/logo_ea.big", "3", kEmblem, Fit::kStretch},
    {"fe/ion/external/ion_sports07/components/ticker/logo/logo_ea.big", "7", kEmblem, Fit::kStretch},
    // Menu footer "EA SPORTS": the text fills the top 16 rows, a faded
    // reflection of it the rest. The RinkSide wordmark goes where the text
    // was, as tall as the menu shows (rows 0-17, 18 rows); the reflection is
    // cleared. (kErase smeared the text: it touches the texture's edges, which
    // kErase fills from.)
    {"fe/ion/external/ion_sports07/components/stdticker.big", "64", kWordmark, Fit::kContain,
     false, {0, 0, 128, 18}, {}, 0, 113, true},
    {"fe/ion/external/ion_sports07/components/stdticker.big", "64", kWordmark, Fit::kClear,
     false, {0, 18, 128, 32}},
    {kPause, "111", kEmblem, Fit::kStretch}, {kPause, "119", kEmblem, Fit::kStretch},
    {kPause, "123", kEmblem, Fit::kStretch}, {kPause, "127", kEmblem, Fit::kStretch},
    {kPause, "131", kEmblem, Fit::kStretch}, {kPause, "135", kEmblem, Fit::kStretch},
    {kPause, "139", kEmblem, Fit::kStretch}, {kPause, "141", kEmblem, Fit::kStretch},
    {kMatchup, "44", kEmblem, Fit::kStretch}, {kMatchup, "52", kEmblem, Fit::kStretch},
    {kMatchup, "56", kEmblem, Fit::kStretch}, {kMatchup, "60", kEmblem, Fit::kStretch},
    {kMatchup, "64", kEmblem, Fit::kStretch}, {kMatchup, "68", kEmblem, Fit::kStretch},
    {kMatchup, "72", kEmblem, Fit::kStretch}, {kMatchup, "74", kEmblem, Fit::kStretch},
    {kScore17, "42", kEmblem, Fit::kClear}, {kScore17, "45", kEmblem, Fit::kClear},
    {kScore17, "47", kEmblem, Fit::kClear}, {kScore17, "50", kEmblem, Fit::kClear},
    {kScore17, "54", kEmblem, Fit::kClear}, {kScore17, "58", kEmblem, Fit::kClear},
    {kScore17, "61", kEmblem, Fit::kClear}, {kScore17, "63", kEmblem, Fit::kClear},
    {"fe/ion/game/overlays/overlay_23.big", "22", kEmblem, Fit::kClear},
    {kScore27, "93", kEmblem, Fit::kClear}, {kScore27, "96", kEmblem, Fit::kClear},
    {kScore27, "98", kEmblem, Fit::kClear}, {kScore27, "101", kEmblem, Fit::kClear},
    {kScore27, "105", kEmblem, Fit::kClear}, {kScore27, "109", kEmblem, Fit::kClear},
    {kScore27, "112", kEmblem, Fit::kClear}, {kScore27, "114", kEmblem, Fit::kClear},
    {"fe/ion/game/overlays/overlay_33.big", "43", kWordmark, Fit::kPanel},
    {"fe/ion/game/screens/playnow/loadingscreen/loadingscreenhub.big", "59", kEmblem, Fit::kStretch},
    {"fe/ion/game/screens/playnow/loadingscreen/subscreens/subscreendynamicmsg.big", "15", kTitle, Fit::kContain},
    {"fe/ion/online/components/gameinfocomponent.big", "13", kEmblem, Fit::kContain, true, {0, 0, 95, 95}},
    // In-game scoreboards of the other broadcast styles: the same spinning
    // roundel, eight frames each.
    {kScore0, "124", kEmblem, Fit::kClear}, {kScore0, "127", kEmblem, Fit::kClear},
    {kScore0, "129", kEmblem, Fit::kClear}, {kScore0, "132", kEmblem, Fit::kClear},
    {kScore0, "136", kEmblem, Fit::kClear}, {kScore0, "140", kEmblem, Fit::kClear},
    {kScore0, "143", kEmblem, Fit::kClear}, {kScore0, "145", kEmblem, Fit::kClear},
    {kScore1, "86", kEmblem, Fit::kClear}, {kScore1, "94", kEmblem, Fit::kClear},
    {kScore1, "98", kEmblem, Fit::kClear}, {kScore1, "102", kEmblem, Fit::kClear},
    {kScore1, "106", kEmblem, Fit::kClear}, {kScore1, "110", kEmblem, Fit::kClear},
    {kScore1, "114", kEmblem, Fit::kClear}, {kScore1, "116", kEmblem, Fit::kClear},
    {kScore24, "49", kEmblem, Fit::kClear}, {kScore24, "52", kEmblem, Fit::kClear},
    {kScore24, "54", kEmblem, Fit::kClear}, {kScore24, "57", kEmblem, Fit::kClear},
    {kScore24, "61", kEmblem, Fit::kClear}, {kScore24, "65", kEmblem, Fit::kClear},
    {kScore24, "68", kEmblem, Fit::kClear}, {kScore24, "70", kEmblem, Fit::kClear},
    {kScore28, "34", kEmblem, Fit::kClear}, {kScore28, "37", kEmblem, Fit::kClear},
    {kScore28, "39", kEmblem, Fit::kClear}, {kScore28, "42", kEmblem, Fit::kClear},
    {kScore28, "46", kEmblem, Fit::kClear}, {kScore28, "50", kEmblem, Fit::kClear},
    {kScore28, "53", kEmblem, Fit::kClear}, {kScore28, "55", kEmblem, Fit::kClear},
    {kScore29, "54", kEmblem, Fit::kClear}, {kScore29, "57", kEmblem, Fit::kClear},
    {kScore29, "59", kEmblem, Fit::kClear}, {kScore29, "62", kEmblem, Fit::kClear},
    {kScore29, "66", kEmblem, Fit::kClear}, {kScore29, "70", kEmblem, Fit::kClear},
    {kScore29, "73", kEmblem, Fit::kClear}, {kScore29, "75", kEmblem, Fit::kClear},
    {"fe/ion/game/custom/leaderboardsummarycard/leaderboardplayercard.big", "26", kEmblem,
     Fit::kStretch},
    {kScenario, "17", kTitle, Fit::kContain}, {kScenario, "20", kTitle, Fit::kContain},
    {"fe/ion/ion/component/branded/carouselitemonlinetrophyimage.big", "92", kEmblem,
     Fit::kContain, true, {0, 0, 95, 95}},
    // EA SPORTS Hockey League: shields, badge, playoff titles ("EASHL" /
    // "LHEAS" line only; the trophy and "PLAYOFFS" / "SERIES" stay).
    {"fe/ion/artassets/onlineclubs/eashl_logo_eng.big", "6", kTitle, Fit::kContain},
    {"fe/ion/artassets/onlineclubs/eashl_logo_fre.big", "6", kTitle, Fit::kContain},
    {"fe/ion/artassets/onlineclubs/eashllogosmalleng.big", "4", kWordmark, Fit::kContain},
    {"fe/ion/artassets/onlineclubs/eashl_playoffs_eng.big", "4", kWordmark, Fit::kContain,
     false, {50, 36, 172, 70}},
    {"fe/ion/artassets/onlineclubs/eashl_playoffs_fre.big", "8", kWordmark, Fit::kContain,
     false, {50, 58, 172, 100}},
    {"fe/ion/artassets/onlineclubs/eashl_joincreateclub_eng.big", "2", kTitle, Fit::kContain,
     false, {80, 0, 800, 320}},
    {"fe/ion/artassets/onlineclubs/eashl_joincreateclub_fre.big", "2", kTitle, Fit::kContain,
     false, {80, 0, 800, 320}},
    // Boot splash shown before language select (16:9 and 4:3, two copies
    // each), and the save/load indicator. Entries of a .rx2 are its rasters
    // in dictionary order.
    {"rendering/boot/texlib_0.rx2", "0", kTitle, Fit::kSplash, false, {416, 148, 868, 476}},
    {"rendering/boot/texlib_5.rx2", "0", kTitle, Fit::kSplash, false, {416, 148, 868, 476}},
    {"rendering/boot/texlib_1.rx2", "0", kTitle, Fit::kSplash, false, {152, 92, 488, 336}},
    {"rendering/boot/texlib_6.rx2", "0", kTitle, Fit::kSplash, false, {152, 92, 488, 336}},
    {kSave, "0", kTitle, Fit::kBackdrop, false, {0, 0, 160, 176}},
    {kSave, "1", kEmblem, Fit::kStretch, true}, {kSave, "2", kEmblem, Fit::kStretch, true},
    {kSave, "3", kEmblem, Fit::kStretch, true}, {kSave, "4", kEmblem, Fit::kStretch, true},
    {kSave, "5", kEmblem, Fit::kStretch, true}, {kSave, "6", kEmblem, Fit::kStretch, true},
};

void Over(Image &dst, const Image &src, unsigned x0, unsigned y0) {
  for (unsigned y = 0; y < src.h && y0 + y < dst.h; ++y)
    for (unsigned x = 0; x < src.w && x0 + x < dst.w; ++x) {
      const auto s = &src.rgba[(size_t(y) * src.w + x) * 4];
      auto d = dst.at(x0 + x, y0 + y);
      const unsigned sa = s[3], da = d[3] * (255 - sa) / 255, a = sa + da;
      for (unsigned c = 0; c < 3; ++c)
        d[c] = uint8_t(a ? (s[c] * sa + d[c] * da) / a : 0);
      d[3] = uint8_t(a);
    }
}
// Reflects i into [lo, hi) (bouncing off both ends).
unsigned Fold(int i, int lo, int hi) {
  const int n = hi - lo, period = 2 * n;
  int k = ((i - lo) % period + period) % period;
  return unsigned(lo + (k < n ? k : period - 1 - k));
}
// Erases the rectangle of a soft picture (clouds): fills it with the picture
// mirrored in from its left and right, cross-faded, then adds a Coons patch
// of the edge mismatch so the fill meets the surrounding pixels exactly on all
// four edges while keeping their texture. Only columns [ax0, ax1) of the
// picture are mirrored in (the part of an atlas the rectangle belongs to).
void FillFromSides(Image &img, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                   unsigned ax0, unsigned ax1) {
  if (x0 <= ax0 || x1 >= ax1)
    throw std::runtime_error("backdrop rectangle touches the edge");
  const unsigned w = x1 - x0, h = y1 - y0;
  std::vector<float> fill(size_t(w) * h * 4);
  for (unsigned y = y0; y < y1; ++y)
    for (unsigned x = x0; x < x1; ++x) {
      const float u = (x - x0 + 0.5f) / w;
      const auto l = img.at(Fold(int(2 * x0) - 1 - int(x), int(ax0), int(x0)), y),
                 r = img.at(Fold(int(2 * x1) - 1 - int(x), int(x1), int(ax1)), y);
      for (unsigned c = 0; c < 4; ++c)
        fill[((y - y0) * w + x - x0) * 4 + c] = (1 - u) * l[c] + u * r[c];
    }
  // Mismatch along each edge, taken before any correction is applied.
  auto miss = [&](unsigned x, unsigned y, unsigned c) {
    return float(img.at(x, y)[c]) - fill[((y - y0) * w + x - x0) * 4 + c];
  };
  std::vector<float> top(w * 4), bottom(w * 4), left(h * 4), right(h * 4);
  for (unsigned i = 0; i < w; ++i)
    for (unsigned c = 0; c < 4; ++c)
      top[i * 4 + c] = miss(x0 + i, y0, c), bottom[i * 4 + c] = miss(x0 + i, y1 - 1, c);
  for (unsigned i = 0; i < h; ++i)
    for (unsigned c = 0; c < 4; ++c)
      left[i * 4 + c] = miss(x0, y0 + i, c), right[i * 4 + c] = miss(x1 - 1, y0 + i, c);
  const float W = float(w - 1), H = float(h - 1);
  for (unsigned j = 0; j < h; ++j)
    for (unsigned i = 0; i < w; ++i) {
      const float u = i / W, v = j / H;
      for (unsigned c = 0; c < 4; ++c) {
        const float edges = (1 - v) * top[i * 4 + c] + v * bottom[i * 4 + c] +
                            (1 - u) * left[j * 4 + c] + u * right[j * 4 + c];
        const float corners = (1 - u) * (1 - v) * top[c] + u * (1 - v) * top[(w - 1) * 4 + c] +
                              (1 - u) * v * bottom[c] + u * v * bottom[(w - 1) * 4 + c];
        fill[(size_t(j) * w + i) * 4 + c] += edges - corners;
      }
    }
  for (unsigned y = y0; y < y1; ++y)
    for (unsigned x = x0; x < x1; ++x)
      for (unsigned c = 0; c < 4; ++c)
        img.at(x, y)[c] =
            uint8_t(std::clamp(fill[((y - y0) * w + x - x0) * 4 + c] + 0.5f, 0.f, 255.f));
}
// Draws the slot's art into img; returns the redrawn region {x0, y0, x1, y1}.
std::array<unsigned, 4> Paint(Image &img, const Slot &slot, const Art &art) {
  if (slot.clip[2] > img.w || slot.clip[3] > img.h)
    throw std::runtime_error("texture smaller than expected");
  const unsigned rx0 = slot.clip[2] ? slot.clip[0] : 0, ry0 = slot.clip[2] ? slot.clip[1] : 0,
                 rx1 = slot.clip[2] ? slot.clip[2] : img.w,
                 ry1 = slot.clip[2] ? slot.clip[3] : img.h;
  if (slot.fit == Fit::kClear) {
    for (unsigned y = ry0; y < ry1; ++y)
      for (unsigned x = rx0; x < rx1; ++x)
        std::fill_n(img.at(x, y), 4, uint8_t(0));
    return {rx0, ry0, rx1, ry1};
  }
  unsigned x0 = rx1, y0 = ry1, x1 = 0, y1 = 0;
  for (unsigned y = ry0; y < ry1; ++y)
    for (unsigned x = rx0; x < rx1; ++x)
      if (img.at(x, y)[3] > 40)
        x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1),
        y1 = std::max(y1, y + 1);
  if (x1 <= x0 && slot.fit != Fit::kErase && slot.fit != Fit::kPlain)
    throw std::runtime_error("texture holds no logo");
  if (slot.fit == Fit::kPlain) {
    unsigned sum[4] = {}, n = 0;
    for (unsigned y = ry0; y < ry1; ++y)
      for (unsigned x = rx0; x < rx1; x += (y == ry0 || y + 1 == ry1) ? 1 : rx1 - rx0 - 1, ++n)
        for (unsigned c = 0; c < 4; ++c)
          sum[c] += img.at(x, y)[c];
    if (slot.fill)
      sum[0] = (slot.fill >> 16 & 255) * n, sum[1] = (slot.fill >> 8 & 255) * n,
      sum[2] = (slot.fill & 255) * n, sum[3] = 255 * n;
    for (unsigned y = ry0; y < ry1; ++y)
      for (unsigned x = rx0; x < rx1; ++x)
        for (unsigned c = 0; c < 4; ++c)
          img.at(x, y)[c] = uint8_t(sum[c] / n);
    return {rx0, ry0, rx1, ry1};
  }
  if (slot.fit == Fit::kDisc || slot.fit == Fit::kBareDisc) {
    const float cx = (rx0 + rx1) / 2.f, cy = (ry0 + ry1) / 2.f, r = (rx1 - rx0) / 2.f;
    uint8_t colour[3] = {uint8_t(slot.fill >> 16), uint8_t(slot.fill >> 8), uint8_t(slot.fill)};
    if (!slot.fill)
      std::copy_n(img.at(rx0 + 2, unsigned(cy)), 3, colour);
    for (unsigned y = ry0; y < ry1; ++y)
      for (unsigned x = rx0; x < rx1; ++x) {
        const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
        if (dx * dx + dy * dy <= r * r)
          std::copy_n(colour, 3, img.at(x, y));
      }
    if (slot.fit == Fit::kBareDisc)
      return {rx0, ry0, rx1, ry1};
    // The art in the disc's inscribed square, slightly inset.
    const unsigned half = unsigned(r * 0.68f);
    x0 = unsigned(cx) - half, x1 = unsigned(cx) + half;
    y0 = unsigned(cy) - half, y1 = unsigned(cy) + half;
  } else if (slot.fit == Fit::kTile || slot.fit == Fit::kErase) {
    // Repaint with the smooth surface (Coons patch) spanned by the clip's
    // outline, so a panel's gradient continues through it.
    x0 = rx0, y0 = ry0, x1 = rx1, y1 = ry1;
    const unsigned w = x1 - x0, h = y1 - y0;
    std::vector<float> top(w * 4), bottom(w * 4), left(h * 4), right(h * 4);
    for (unsigned i = 0; i < w; ++i)
      for (unsigned c = 0; c < 4; ++c)
        top[i * 4 + c] = img.at(x0 + i, y0)[c], bottom[i * 4 + c] = img.at(x0 + i, y1 - 1)[c];
    for (unsigned i = 0; i < h; ++i)
      for (unsigned c = 0; c < 4; ++c)
        left[i * 4 + c] = img.at(x0, y0 + i)[c], right[i * 4 + c] = img.at(x1 - 1, y0 + i)[c];
    for (unsigned j = 0; j < h; ++j)
      for (unsigned i = 0; i < w; ++i) {
        const float u = float(i) / (w - 1), v = float(j) / (h - 1);
        for (unsigned c = 0; c < 4; ++c) {
          const float edges = (1 - v) * top[i * 4 + c] + v * bottom[i * 4 + c] +
                              (1 - u) * left[j * 4 + c] + u * right[j * 4 + c];
          const float corners = (1 - u) * (1 - v) * top[c] + u * (1 - v) * top[(w - 1) * 4 + c] +
                                (1 - u) * v * bottom[c] + u * v * bottom[(w - 1) * 4 + c];
          img.at(x0 + i, y0 + j)[c] = uint8_t(std::clamp(edges - corners + 0.5f, 0.f, 255.f));
        }
      }
    if (slot.fit == Fit::kErase)
      return {rx0, ry0, rx1, ry1};
    const unsigned margin = std::min(x1 - x0, y1 - y0) / 10;
    x0 += margin, y0 += margin, x1 -= margin, y1 -= margin;
  } else if (slot.fit == Fit::kBackdrop) {
    x0 = rx0, y0 = ry0, x1 = rx1, y1 = ry1;
    const unsigned ax0 = slot.area[2] ? slot.area[0] : 0,
                   ax1 = slot.area[2] ? slot.area[2] : img.w;
    if (x0 > ax0 && x1 < ax1)
      FillFromSides(img, x0, y0, x1, y1, ax0, ax1);
    else // whole picture: the art goes on its own background colour
      for (unsigned y = y0; y < y1; ++y)
        for (unsigned x = x0; x < x1; ++x)
          std::copy_n(img.at(0, 0), 4, img.at(x, y));
  } else if (slot.fit == Fit::kPanel) {
    // Repaint the panel in its dominant colour, then inset by its height so
    // slanted ends stay clear.
    std::vector<unsigned> votes(1 << 15);
    for (unsigned y = y0; y < y1; ++y)
      for (unsigned x = x0; x < x1; ++x)
        if (const auto p = img.at(x, y); p[3] > 200)
          ++votes[(p[0] >> 3) << 10 | (p[1] >> 3) << 5 | p[2] >> 3];
    const unsigned key = unsigned(std::max_element(votes.begin(), votes.end()) - votes.begin());
    const uint8_t colour[3] = {uint8_t((key >> 10) << 3 | 4), uint8_t(((key >> 5) & 31) << 3 | 4),
                               uint8_t((key & 31) << 3 | 4)};
    for (unsigned y = y0; y < y1; ++y)
      for (unsigned x = x0; x < x1; ++x)
        std::copy_n(colour, 3, img.at(x, y));
    const unsigned inset = (y1 - y0) / 6;
    if (x1 - x0 <= 3 * (y1 - y0))
      throw std::runtime_error("panel too narrow");
    x0 += (y1 - y0), x1 -= (y1 - y0), y0 += inset, y1 -= inset;
  } else {
    for (unsigned y = ry0; y < ry1; ++y)
      for (unsigned x = rx0; x < rx1; ++x)
        std::fill_n(img.at(x, y), 4, uint8_t(0));
  }
  unsigned w = x1 - x0, h = y1 - y0;
  if (slot.fit != Fit::kStretch) {
    if (w > h * art.aspect())
      w = std::max(1u, unsigned(h * art.aspect() + 0.5));
    else
      h = std::max(1u, unsigned(w / art.aspect() + 0.5));
  }
  if (slot.grow) {
    // Scaled from the old logo's left edge and vertical centre, kept in the clip.
    const unsigned cy = (ry0 + ry1) / 2;
    h = std::min({h * slot.grow / 100, 2 * (cy - ry0), 2 * (ry1 - cy)});
    w = std::min(unsigned(h * art.aspect() + 0.5), rx1 - x0);
    h = std::min(h, unsigned(w / art.aspect() + 0.5));
    x1 = x0 + w, y0 = cy - h / 2, y1 = y0 + h;
  }
  Over(img, DrawSlotLogo(art, slot, w, h), x0 + (x1 - x0 - w) / 2, y0 + (y1 - y0 - h) / 2);
  return {rx0, ry0, rx1, ry1};
}
// Rebuilds mip levels 1.. inside the region [x0, x1) x [y0, y1) (base-level
// texels) from the redrawn base level, so the old art does not return at a
// distance. Addresses follow the SDK's own guest layout (packed mip tail
// included).
void EncodeMips(Bytes &t, const Layout &l, const Image &base, unsigned x0, unsigned y0,
                unsigned x1, unsigned y1, ColorFit fit = ColorFit::Legacy) {
#ifdef __APPLE__
  namespace tu = rex::xenos;
  namespace xe = rex::xenos;
#else
  namespace tu = rex::graphics::texture_util;
  namespace xe = rex::graphics::xenos;
#endif
  if (!l.mips || !l.max_level)
    return;
  const auto format = static_cast<xe::TextureFormat>(l.format);
  const auto guest = tu::GetGuestTextureLayout(xe::DataDimension::k2DOrStacked, l.pitch_div32,
                                               l.w, l.h, 1, true, format, l.packed, false,
                                               l.max_level);
  Image prev = base;
  for (unsigned level = 1; level <= guest.max_level; ++level) {
    // 2x2 box filter of the previous level.
    Image img{std::max(l.w >> level, 1u), std::max(l.h >> level, 1u), {}};
    img.rgba.resize(size_t(img.w) * img.h * 4);
    for (unsigned y = 0; y < img.h; ++y)
      for (unsigned x = 0; x < img.w; ++x)
        for (unsigned c = 0; c < 4; ++c) {
          const unsigned sx = std::min(2 * x + 1, prev.w - 1), sy = std::min(2 * y + 1, prev.h - 1);
          img.at(x, y)[c] = uint8_t((prev.at(2 * x, 2 * y)[c] + prev.at(sx, 2 * y)[c] +
                                     prev.at(2 * x, sy)[c] + prev.at(sx, sy)[c] + 2) / 4);
        }
    const unsigned stored = std::min(level, guest.packed_level);
    const unsigned pitch = guest.mips[stored].row_pitch_bytes / l.bytes();
    uint32_t ox = 0, oy = 0, oz = 0;
    const bool tail = level >= guest.packed_level;
    if (tail)
      tu::GetPackedMipOffset(l.w, l.h, 1, format, level, ox, oy, oz);
    // The region at this level, whole blocks; the packed tail is redone whole.
    const unsigned qx0 = tail ? 0 : (x0 >> level) & ~3u, qy0 = tail ? 0 : (y0 >> level) & ~3u,
                   qx1 = tail ? img.w : std::min(img.w, ((x1 >> level) + 4) & ~3u),
                   qy1 = tail ? img.h : std::min(img.h, ((y1 >> level) + 4) & ~3u);
    Layout at = l;
    at.data = l.mips + guest.mip_offsets_bytes[stored];
    at.pitch = pitch;
    at.w = img.w, at.h = img.h;
    if (l.blocks()) {
      for (unsigned by = qy0 / 4; by < (qy1 + 3) / 4; ++by)
        for (unsigned bx = qx0 / 4; bx < (qx1 + 3) / 4; ++bx) {
          const size_t off = at.data + Tiled(bx + ox, by + oy, pitch, l.log2_bytes());
          uint8_t block[16];
          EncodeAny(l.format, img, bx, by, block, fit);
          for (unsigned i = 0; i < l.bytes(); i += 2)
            t.at(off + i) = block[i + 1], t.at(off + i + 1) = block[i];
        }
    } else {
      for (unsigned y = qy0; y < qy1; ++y)
        for (unsigned x = qx0; x < qx1; ++x) {
          const size_t off = at.data + Tiled(x + ox, y + oy, pitch, 2);
          const auto p = img.at(x, y);
          t.at(off) = p[3], t.at(off + 1) = p[0], t.at(off + 2) = p[1], t.at(off + 3) = p[2];
        }
    }
    prev = std::move(img);
  }
}
// Rewrites a whole DXT XPR2 texture (no mips) as tiled 8888 holding `img`: small
// art shows DXT's 4x4 block artifacts (fetch format and endianness, data size).
void StoreLossless(Bytes &texture, const Layout &layout, Image img) {
  if (layout.mips || layout.data != 96)
    throw std::runtime_error("lossless: unsupported texture layout");
  // The texels' own pitch: a DXT texture's is in 32-block steps (128 texels for a 64-texel
  // icon), which the fetch constant would otherwise keep for the 8888 one.
  Layout argb = layout;
  argb.format = kArgb;
  argb.pitch = (layout.w + 31) & ~31u;
  const size_t size = size_t(argb.pitch) * ((layout.h + 31) & ~31u) * 4;
  texture.resize(std::max(texture.size(), 96 + size), 0);
  Store(texture, 8, uint32_t(std::max<size_t>(Word(texture, 8), size)));
  Store(texture, 0x48, (Word(texture, 0x48) & ~(0x1FFu << 22)) | (argb.pitch / 32) << 22);
  Store(texture, 0x48 + 4, (Word(texture, 0x48 + 4) & ~0xFFu) | kArgb | 2u << 6);
  // The fetch constant's swizzle (kept from the DXT texture) reads 8888 texels
  // with red and blue the other way round from Encode's order.
  for (size_t i = 0; i < img.rgba.size(); i += 4)
    std::swap(img.rgba[i], img.rgba[i + 2]);
  Encode(texture, argb, img, 0, 0, img.w, img.h);
}
void Redraw(Bytes &texture, const Layout &layout, const Slot &slot, const Art &art) {
  auto img = Decode(texture, layout);
  const auto r = Paint(img, slot, art);
  if (slot.lossless && layout.blocks())
    return StoreLossless(texture, layout, std::move(img));
  Encode(texture, layout, img, r[0], r[1], r[2], r[3]);
  EncodeMips(texture, layout, img, r[0], r[1], r[2], r[3]);
}
// The n-th raster of a RenderWare 4 (.rx2) texture library: its arena
// dictionary pairs each raster (0x00020003) with the base resource
// (0x00010031) listed just before it, which holds the texels.
// Rasters in a format this file can't redraw come back with size 0.
std::vector<Layout> Rx2Rasters(const Bytes &rx2) {
  if (rx2.size() < 0x48 || Word(rx2, 0) != 0x89525734)
    throw std::runtime_error("not an RW4 file");
  const uint32_t count = Word(rx2, 0x20), dict = Word(rx2, 0x30), base = Word(rx2, 0x44);
  if (count > 4096)
    throw std::runtime_error("invalid RW4 dictionary");
  std::vector<Layout> rasters;
  for (uint32_t i = 1; i < count; ++i) {
    const size_t e = dict + size_t(i) * 24, prev = e - 24;
    if (Word(rx2, e + 20) != 0x00020003 || Word(rx2, prev + 20) != 0x00010031)
      continue;
    const size_t raster = Word(rx2, e), texels = base + size_t(Word(rx2, prev)),
                 size = Word(rx2, prev + 8);
    // D3D texture header: the fetch constant follows ff ff 00 00 ff ff 00 00.
    if (Word(rx2, raster + 0x14) != 0xFFFF0000 || Word(rx2, raster + 0x18) != 0xFFFF0000)
      throw std::runtime_error("unexpected RW4 raster layout");
    if (texels > rx2.size() || size > rx2.size() - texels)
      throw std::runtime_error("RW4 texels out of bounds");
    Layout l{};
    try {
      l = FromFetch(rx2, raster + 0x1C, texels);
    } catch (const std::runtime_error &) {
      rasters.push_back(l);
      continue;
    }
    l.size = size;
    // The fetch constant's mip address is relative to the texel resource.
    if (const size_t mips = Word(rx2, raster + 0x1C + 20) & ~0xFFFu; l.max_level && mips) {
      if (mips >= size)
        throw std::runtime_error("RW4 mips out of bounds");
      l.mips = texels + mips;
    }
    rasters.push_back(l);
  }
  return rasters;
}
Layout Rx2Raster(const Bytes &rx2, unsigned index) {
  const auto rasters = Rx2Rasters(rx2);
  if (index >= rasters.size() || !rasters[index].size)
    throw std::runtime_error("RW4 raster missing");
  return rasters[index];
}
