// Native 256px Apt movies. Render the numbers from the bundled Barlow
// Condensed face once during asset preparation, never on the render thread.
void ThreesHudArt(const std::filesystem::path& root, const std::filesystem::path& cache) {
  const auto logo = Source(root, "fe/ion/artassets/teamlogos/t0.big");
  const auto fontBytes = Resource(10218);
  stbtt_fontinfo font{};
  if (!stbtt_InitFont(&font, fontBytes.data(), 0)) throw std::runtime_error("Missing Barlow Condensed");
  auto paint = [](uint8_t* pixel, unsigned rgb, float alpha = 1) {
    pixel[0] = rgb >> 16;
    pixel[1] = rgb >> 8;
    pixel[2] = rgb;
    pixel[3] = uint8_t(255 * std::clamp(alpha, 0.f, 1.f));
  };
  auto mix = [](unsigned from, unsigned to, float t) {
    unsigned result = 0;
    for (int shift : {0, 8, 16})
      result |= unsigned(std::lerp(float(from >> shift & 255), float(to >> shift & 255), std::clamp(t, 0.f, 1.f)))
                << shift;
    return result;
  };
  auto movie = [&](std::string name, auto draw) {
    auto entries = Parse(logo);
    for (auto& e : entries) {
      if (e.marker || e.name != "2") continue;
      auto t = Unpack(e.bytes);
      const auto l = Describe(t);
      Image img{l.w, l.h, Bytes(size_t(l.w) * l.h * 4)};
      for (unsigned y = 0; y < l.h; ++y)
        for (unsigned x = 0; x < l.w; ++x) draw(img.at(x, y), (x + .5f) * 2 / l.w - 1, (y + .5f) * 2 / l.h - 1);
      Encode(t, l, img, 0, 0, l.w, l.h);
      EncodeMips(t, l, img, 0, 0, l.w, l.h);
      e.bytes = std::move(t);
    }
    Write(cache / "fe/ion/artassets" / ("rs3" + name + ".big"), Repack(logo, entries));
  };
  movie("bar", [&](auto p, float x, float y) {
    const float edge = std::abs(y) + .14f * x * x;
    if (edge > 1) return;
    const int stripe = int((x + 1) * 14 + (y + 1) * 1.5f) % 2;
    int lum = int(35 - 9 * y + stripe * 3);
    if (edge > .9f) lum = int(185 + 58 * std::cos(10 * x));
    paint(p, lum * 0x010101 + 0x03000a, .96f);
  });
  for (bool light : {false, true}) {
    movie(light ? "tray" : "rule", [&](auto p, float x, float y) {
      if (std::abs(x) + .055f * (y + 1) > 1) return;
      paint(p, light ? 0xe6f2ff : 0x11101a, light ? .61f : .96f);
    });
    movie(light ? "on" : "off", [&](auto p, float x, float y) {
      const float r = std::hypot(x, y);
      paint(p, light ? (r < .43f ? 0xafffff : 0x18fdfc) : 0x758398, r < .47f ? 1.f : light ? (1 - r) * 1.2f : 0.f);
    });
  }
  // The team tint goes on a separate layer below the bevel and silver star.
  for (int flip : {-1, 1}) {
    for (bool trim : {false, true}) {
      movie(std::string(flip < 0 ? "home" : "away") + (trim ? "rim" : "base"), [&](auto p, float x, float y) {
        x *= flip;
        const float u = x - .06f, v = y + .01f;
        const auto radius = [&](float h) { return std::hypot(.98f * u + .34f * h, 1.66f * (h - .4f * u)); };
        const float r = radius(v), edge = radius(v - .17f);
        if (!trim) {
          if (std::min(r, edge) < .86f) paint(p, 0xffffff);
          return;
        }
        if (r < .8f)
          paint(p, 0xffffff, .1f - .17f * y);
        else if (r < .86f || edge < .86f)
          paint(p, r < .86f || edge > .78f ? 0xd9e5f7 : 0x030319, .79f);
        // Four tapered points, leaning into the ice at the outside of each logo.
        const float b = y - .30f, a = x + .58f - .58f * b;
        const float diamond = std::sqrt(std::abs(a) * 2.3f) + std::sqrt(std::abs(b) * 1.43f);
        if (diamond < 1.04f) paint(p, diamond > .98f ? 0x748196 : (a * b < 0 ? 0xffffff : 0xcdd7e6));
      });
    }
  }
  for (int digit = 0; digit <= 10; ++digit) {
    const int code = digit == 10 ? '-' : '0' + digit;
    int x0, y0, x1, y1, w, h;
    stbtt_GetCodepointBox(&font, code, &x0, &y0, &x1, &y1);
    const float scale = 384.f / (y1 - y0);
    auto mask = stbtt_GetCodepointSDF(&font, scale, code, 16, 128, 8, &w, &h, &x0, &y0);
    if (!mask) throw std::runtime_error("Missing Threes digit");
    auto glyph = [&](float x, float y) {
      const float u = (w - 1) * .5f + x * (w - 32) * .5f, v = (h - 1) * .5f + y * (h - 32) * .5f;
      if (u < 0 || v < 0 || u >= w - 1 || v >= h - 1) return 0.f;
      const auto p = mask + int(v) * w + int(u);
      return std::lerp(std::lerp(float(p[0]), float(p[1]), u - int(u)),
                       std::lerp(float(p[w]), float(p[w + 1]), u - int(u)), v - int(v));
    };
    if (digit != 10)
      movie("num" + std::to_string(digit), [&](auto p, float x, float y) {
        paint(p, 0xfffaff, (glyph(x * (digit == 1 ? 1.86f : 1.19f), y * 1.15f) - 114.f) / 20);
      });
    movie("big" + std::to_string(digit), [&](auto p, float x, float y) {
      // Expand the condensed face inside its distance field. Use the direction
      // of each bevel for the reflection instead of a uniform white stroke.
      const float u = x * (digit == 1 ? 1.96f : 1.17f), v = y * 1.13f;
      const float d = digit == 10 ? 128 + 665 * std::min(.89f - std::abs(x), .89f - std::abs(y)) : glyph(u, v);
      const float boundary = digit == 10 ? 119 : digit == 1 ? 54 : 48;
      if (d < boundary - 22) return;
      const float seam = y + .65f * x;
      const bool gold = seam < -1.02f || seam > .33f;
      unsigned color =
          gold ? mix(0xff9917, 0xffcf28, .4f + y * .54f - x * .32f) : mix(0x007daa, 0x16c2eb, .4f + y * .5f + x * .16f);
      if (seam < -.99f || (seam < -.38f && x + .64f * y < -.43f)) color = mix(0x004469, 0xffbc1a, (-seam - .94f) * 5);
      if (seam > -.13f && seam < .33f && y + .18f * x > -.02f) color = mix(0x32d5f7, 0x0079b0, x * .72f + .38f);
      if (seam > .33f && y + .2f * x < .57f) color = mix(0xff9a0b, 0xffcf23, .7f - x * .6f);
      if (seam > .18f && seam < .33f && x < 0 && y < .52f) color = mix(color, 0xffffff, .64f);
      const float gloss = std::max(0.f, 1 - std::abs(seam - .33f) * 12);
      color = mix(color, 0xfff8c9, gloss * .48f);
      const float dots = std::cos(110 * x) + std::cos(219 * y);
      color = mix(color, 0xffffff, (dots - .99f) * .34f);
      const float light = digit == 10 ? .5f - .55f * (x + y) : .5f + (glyph(u + .04f, v + .02f) - d) / 58;
      const unsigned bevel = mix(0x071727, gold ? 0xffed7d : 0x59ecff, light);
      paint(p, mix(bevel, color, (d - boundary - 29) / 8), (d - boundary + 22) / 15);
    });
    if (digit >= 1 && digit <= 3) {
      for (int sign : {1, -1}) {
        movie("p" + std::to_string(sign * digit), [&](auto p, float x, float y) {
          // Extrude a tilted face along its short axis. The knurled sidewall
          // stays visible along the lower right, including on the plain puck.
          const bool blue = sign < 0, plain = !blue && digit == 1;
          const float u = .84f * x - .543f * y, v = .543f * x + .84f * y;
          const float face = std::hypot(u, (v + .15f) * 1.31f);
          const float body = std::hypot(u, (v - std::clamp(v, -.15f, .18f)) * 1.31f);
          if (body > .96f) return;
          const unsigned dark = plain ? 0x090b16 : blue ? 0x002764 : 0x761223;
          const unsigned mid = plain ? 0x363c49 : blue ? 0x057aca : 0xe43a12;
          const unsigned shine = plain ? 0xbac3d0 : blue ? 0x7efaff : 0xffed67;
          unsigned color = mix(dark, mid, .52f + .34f * std::cos(5 * u) + .13f * std::cos(49 * u));
          if (face < .92f) {
            color = mix(mid, shine, .62f - .48f * v - .24f * u);
            if (!plain) {
              const float streak = x + .72f * y;
              color = mix(mid, shine, .26f - .49f * y + .25f * std::sin(5 * streak));
              if (face > .67f && x * y > 0) color = mix(dark, mid, .38f);
              if (face > .76f && x * y < 0) color = shine;
              if (face < .78f) {
                const float letter =
                    glyph((x + .09f + .32f * (y + .13f)) * (digit == 1 ? 4.3f : 3.06f), (y + .13f) * 2.22f);
                color = mix(color, dark, (letter - 39) / 26);
                color = mix(color, 0xffffff, (letter - 76) / 22);
              }
            }
            if (face > .865f) color = mix(dark, shine, .18f - .74f * v);
          }
          paint(p, color, (.96f - body) * 80);
        });
      }
    }
    stbtt_FreeSDF(mask, nullptr);
  }
}
