// Native Quick Modes entry. Keep Play Now's own flow, team and uniform screens.
void AddOfflineThrees(Script& a) {
  a.S("RS3:reset").Op({0x26});
  a.Reg(2).S("rsThrees").Op({K::kFalse, K::kSetMember});
  a.S("name").S("NHL Threes").S("screenID").Op({K::kNull}).S("preempCallback").Op({K::kFalse});
  a.S("preLocalized").Op({K::kTrue});
  a.Int(4).Op({K::kInitObject}).Int(1).Reg(3).Mem("itemSinglePlayer").CallAnyPop("unshift");
  a.Reg(3).S("rsOriginalMenuCallback").Reg(3).Mem("MenuCallback").Op({K::kSetMember});
  a.Reg(3).S("MenuCallback");
  const auto cb = a.Begin({"screenName", "action", "id"}, 7);
  a.S("RS3:reset").Op({0x26});
  a.Reg(3).S("NHL Threes").Op({K::kEquals}).Set(6);
  a.Reg(2).S("rsThrees").Reg(6).Op({K::kSetMember});
  const auto normal = a.Label();
  a.Reg(6).Op({K::kNot});
  a.Branch(K::kIf, normal);
  a.S("RS3:select").Op({0x26});  // Play Now preloads anim.cba before team select.
  a.S("PlayNow").Set(3);
  a.Bind(normal);
  a.Reg(5).Reg(4).Reg(3).Int(3).Reg(1).CallAny("rsOriginalMenuCallback").Op({K::kReturn});
  a.End(cb);
  a.Op({K::kSetMember});
}

void ThreesRead(Script& a, const char* key, int reg) {
  a.S(std::string("RS3:") + key + " ").Reg(reg).Op({K::kAdd, 0x26});
  CoopAllowed(a);
}
// These are ordinary Apt image movies, cached with the rest of the frontend.
// Text field backgrounds sample the last bound texture on Metal, so use real
// textured plates for the card, selection border and page.
void WriteThreesButtons(const Bytes& logo, const std::filesystem::path& cache);
// Keep the 256-unit Apt quad and scale its bitmap fill with the ARGB backing.
void ResizeThreesMovie(auto& entries, Bytes& t, unsigned w, unsigned h) {
  const auto l = Describe(t);
  if (l.format != kArgb || l.max_level || l.w != 256 || l.h != 256)
    throw std::runtime_error("Unexpected Threes movie texture");
  // Entry 3 maps the 256-unit shape into texels. Enlarge its bitmap
  // fill as well, or the stage shows only the top left of the image.
  for (auto& shape : entries) {
    if (shape.marker || shape.name != "3") continue;
    auto quad = Unpack(shape.bytes);
    if (Word(quad, 0x40) != 0x3f800000 || Word(quad, 0x4c) != 0x3f800000)
      throw std::runtime_error("Unexpected Threes bitmap fill");
    Store(quad, 0x40, std::bit_cast<uint32_t>(w / 256.f));
    Store(quad, 0x4c, std::bit_cast<uint32_t>(h / 256.f));
    shape.bytes = std::move(quad);
  }
  Store(t, 8, w * h * 4);
  Store(t, 0x48, (Word(t, 0x48) & ~(0x1ffu << 22)) | ((w / 32) << 22));
  Store(t, 0x50, (w - 1) | ((h - 1) << 13));
  t.resize(l.data + w * h * 4);
}

// Fixed display lettering uses the same condensed face as the scorebug.
// Dynamic names and settings remain native text fields.
void ThreesTitle(Image& img, const stbtt_fontinfo& font, std::string_view text, float width, float height,
                 float slant = .08f) {
  const float scale = stbtt_ScaleForPixelHeight(&font, 240);
  int units = 0;
  for (char c : text) {
    int advance;
    stbtt_GetCodepointHMetrics(&font, c, &advance, nullptr);
    units += advance;
  }
  int cap;
  stbtt_GetCodepointBox(&font, 'H', nullptr, nullptr, nullptr, &cap);
  const float sx = width * img.w / units, sy = height * img.h / cap;
  float start = (1 - width) * img.w / 2;
  for (char c : text) {
    int w, h, left, top, advance;
    auto glyph = stbtt_GetCodepointBitmap(&font, scale, scale, c, &w, &h, &left, &top);
    if (glyph) {
      for (unsigned y = 0; y < img.h; ++y) {
        const float dy = (y + .5f) / img.h - .5f;
        const int row = int((dy - height / 2) * img.h * scale / sy) - top;
        if (row < 0 || row >= h) continue;
        for (unsigned x = 0; x < img.w; ++x) {
          const int col = int((x + .5f - start + dy * img.w * slant) * scale / sx) - left;
          if (col < 0 || col >= w) continue;
          auto* pixel = img.at(x, y);
          const auto alpha = glyph[row * w + col];
          if (alpha > 0) {
            for (int i = 0; i < 3; ++i)
              pixel[i] = pixel[3] ? pixel[i] + (255 - pixel[i]) * alpha / 255 : 255;
            pixel[3] = std::max(pixel[3], alpha);
          }
        }
      }
      stbtt_FreeBitmap(glyph, nullptr);
    }
    stbtt_GetCodepointHMetrics(&font, c, &advance, nullptr);
    start += advance * sx;
  }
}

unsigned ThreesBlue(float x, float y) {
  const float wave = .09f + .083f * std::cos(4.1f * x - .48f);
  const float r = std::hypot((x - .50f) * 1.35f, y - .42f);
  float light = std::max(0.f, 1.f - 1.32f * r);
  // A large watermark behind the two lineups.
  const float a = (x - .51f) * 1.78f + .25f * (y - .54f), b = y - .54f;
  const float theta = std::abs(std::remainder(std::atan2(a, -b), 1.256637f));
  const float star = std::hypot(a, b) * (std::cos(theta) + 2.27f * std::sin(theta));
  if (star > .65f && star < .93f) light += .064f;
  if (y < wave) {
    light -= .17f;
    if (std::hypot(std::remainder(x * 160, 1.f), std::remainder(y * 90, 1.f)) < .15f)
      light += .38f;
  } else if (y < wave + .09f) light += .06f;
  if (y > .913f + .51f * x) return 0xf3f7fe;
  const float rim = y - .88f - 1.18f * (1 - x) * (1 - x);
  if (rim > 0 && rim < .063f) return 0xff5b24 + int(std::max(0.f, .86f - x) * 510) * 256;
  return (int(12 + light * 12) << 16) | (int(50 + light * 108) << 8) | int(137 + light * 90);
}

// Draw in screen units so the stars and corners keep their shape on the wide plate.
void ThreesReadyPixel(uint8_t* pixel, float x, float y) {
  auto distance = [](float x, float y) {
    const float dx = std::abs(x) - (109 - .11f * y) + 6;
    const float dy = std::max(-34 - .062f * x - y, y - 36 - .032f * x) + 6;
    return std::hypot(std::max(0.f, dx), std::max(0.f, dy)) + std::min(0.f, std::max(dx, dy)) - 6;
  };
  const float coverage = std::clamp(.5f - distance(x, y), 0.f, 1.f);
  const float shadow = .38f * std::clamp(.55f - distance(x - 3, y - 6) / 16, 0.f, 1.f);
  const float opacity = coverage + shadow * (1 - coverage);
  if (opacity <= 0) return;
  const float a = std::remainder(x + .12f * y, 42.f), b = std::remainder(y + .025f * x, 23.f);
  const float angle = std::abs(std::remainder(std::atan2(a, -b), 1.256637f));
  const float r = std::hypot(a, b) * (std::cos(angle) + 2.27f * std::sin(angle));
  const float ink = 24 + .053f * x + .08f * y + 12 * std::clamp(13 - r, 0.f, 1.f);
  pixel[0] = pixel[1] = uint8_t(ink * coverage / opacity);
  pixel[2] = pixel[1] + 3;
  pixel[3] = uint8_t(opacity * 255);
}

void ThreesArtwork(const std::filesystem::path& root, const std::filesystem::path& cache) {
  const auto logo = Source(root, "fe/ion/artassets/teamlogos/t0.big");
  WriteThreesButtons(logo, cache / "fe/ion/artassets");
  const auto fontBytes = Resource(10218);
  stbtt_fontinfo font{};
  if (!stbtt_InitFont(&font, fontBytes.data(), 0)) throw std::runtime_error("Missing Threes typeface");
  for (std::string name : {"rsboard", "rsselect", "rschange", "rsvs", "rsready", "rsrules", "rsdisc", "rsframe",
                           "rscard", "rsfocus", "rsmarked", "rsband", "rstable", "rschoice", "rsdpad", "rsgoalies",
                           "rsadjust", "rsadvance", "rsadvancehot", "rsnext", "rsresume", "rsovr"}) {
    auto entries = Parse(logo);
    for (auto& e : entries) {
      if (e.marker || e.name != "2") continue;
      auto t = Unpack(e.bytes);
      if (name == "rsready") ResizeThreesMovie(entries, t, 512, 256);
      if (name == "rsadjust") ResizeThreesMovie(entries, t, 1024, 128);
      if (name == "rsboard") ResizeThreesMovie(entries, t, 1024, 512);
      if (name == "rsrules" || name == "rsselect" || name == "rschange") ResizeThreesMovie(entries, t, 512, 128);
      const auto l = Describe(t);
      Image img{l.w, l.h, Bytes(size_t(l.w) * l.h * 4)};
      for (unsigned y = 0; y < l.h; ++y)
        for (unsigned x = 0; x < l.w; ++x) {
          int u = x * 256 / l.w, v = y * 256 / l.h;
          unsigned c;
          if (name == "rsadvance" || name == "rsadvancehot") {
            const bool hot = name == "rsadvancehot";
            const bool border = u < 3 || u > 252 || v < 13 || v > 242;
            const int shade = std::abs(u - 128) / 2;
            c = hot && border ? 0xff6424 : 0xffffff - shade * 0x010000 - (shade / 2) * 256 - (shade / 6);
          } else if (name == "rsready") {
            ThreesReadyPixel(img.at(x, y), ((x + .5f) / l.w - .5f) * 266, ((y + .5f) / l.h - .5f) * 108);
            continue;
          } else if (name == "rsframe" || name == "rsdisc") {
            const float r = std::hypot(u - 128.f, v - 128.f);
            if (r > 127) continue;
            c = name == "rsframe" && r > 119 ? 0xd7e1eb : 0xffffff;
          } else if (name == "rsband") {
            if (std::hypot(std::max(0, std::abs(u - 128) - 109) * 7, v - 128) > 128) continue;
            c = 0xffffff;
          } else if (name == "rsdpad") {
            const int dx = std::abs(u - 128), dy = std::abs(v - 128);
            if (std::min(dx, dy) > 45 || std::max(dx, dy) > 119) continue;
            c = std::min(dx, dy) < 32 && std::max(dx, dy) < 106 ? 0x172737 : 0xf0f6ff;
          } else if (name == "rsadjust") {
            // One moving plate keeps both chevrons centred between the label and value.
            const float dx = std::abs((x + .5f) * 530 / l.w - 280);
            const float dy = std::abs((y + .5f) * 38 / l.h - 19);
            c = 0xedf4fb;
            if (dx < 21) {
              const bool arrow = dy < 11 && std::abs(dx + .66f * dy - 10) < 1.45f;
              const int light = std::max(0, 100 - v);
              c = arrow ? 0x11131c : 0xffc600 + (light / 3) * 256 + light;
            }
          } else if (name == "rschoice")
            c = u < 3 ? 0xffbd39 : 0x10659b;
          else if (name == "rstable" || name == "rsgoalies") {
            c = 0x081a31;
            if (v >= 50 && v < (name == "rsgoalies" ? 82 : 192) && (name != "rsgoalies" || u < 125) && u >= 14 &&
                u < 243 && (u < 125 || u >= 131))
              c = ((v - 50) / 16) % 2 ? 0x122d49 : 0x0f253e;
            if (v == 32 || v == 195) c = 0x2374a0;
          } else if (name == "rsboard") {
            c = ThreesBlue(float(x) / l.w, float(y) / l.h);
          } else if (name == "rscard" || name == "rsmarked" || name == "rsfocus") {
            const float edge = std::hypot(std::max(0, std::abs(u - 128) - 116), std::max(0, std::abs(v - 128) - 116));
            if (edge > 12) continue;
            const int tone = 254 - std::abs(v - 110) / 6;
            c = tone * 0x010101;
            if (v > 135 && (std::abs(v + u * .56f - 250) < 17 || std::abs(v - u * .55f - 107) < 14))
              c -= 0x0a0a0a;
            if (edge >= 6) c = name == "rsfocus" ? 0xff6020 : name == "rsmarked" ? 0x00c6ec : 0xfafafa;
          } else continue;
          auto* pixel = img.at(x, y);
          pixel[0] = c >> 16;
          pixel[1] = c >> 8;
          pixel[2] = c;
          pixel[3] = 255;
        }
      if (name == "rsnext") ThreesTitle(img, font, "ADVANCE", .91f, .74f);
      if (name == "rsresume") ThreesTitle(img, font, "RESUME", .83f, .74f);
      if (name == "rsovr") ThreesTitle(img, font, "OVR", .98f, .87f, 0.f);
      if (name == "rsselect") ThreesTitle(img, font, "SELECT PLAYERS", .94f, .78f);
      if (name == "rschange") ThreesTitle(img, font, "CHANGE PLAYERS", .94f, .78f);
      if (name == "rsrules") ThreesTitle(img, font, "GAME RULES", .93f, .72f);
      if (name == "rsvs") ThreesTitle(img, font, "VS", .93f, .92f);
      if (name == "rsready") ThreesTitle(img, font, "READY", .33f, .365f, .047f);
      if (name == "rsnext" || name == "rsresume")
        for (size_t i = 0; i < img.rgba.size(); i += 4) {
          img.rgba[i] = 0x15;
          img.rgba[i + 1] = 0x1a;
          img.rgba[i + 2] = 0x26;
        }
      Encode(t, l, img, 0, 0, l.w, l.h);
      EncodeMips(t, l, img, 0, 0, l.w, l.h);
      e.bytes = std::move(t);
    }
    const auto movie = Repack(logo, entries);
    if (name == "rsframe") {
      // Fixed-size templates let the file loader substitute each cutout without
      // touching the headshot movies used elsewhere in the game.
      for (unsigned i = 0; i < 2 * nhl::threes::kPortraitsPerSide; ++i)
        Write(cache / "fe/ion/artassets" / ("rshead" + std::to_string(i) + ".big"), movie);
    } else {
      Write(cache / "fe/ion/artassets" / (name + ".big"), movie);
    }
  }
}

void ThreesImage(Script& a, int parent, const char* name, int depth, int x, int y, int scale, int height = 0) {
  // URL is already on the stack.
  a.Int(depth).S(name).Int(2).Reg(parent).CallAny("createEmptyMovieClip").Set(12);
  for (auto [field, value] : {std::pair{"_x", x}, {"_y", y}, {"_xscale", scale}, {"_yscale", height ? height : scale}})
    a.Reg(12).S(field).Int(value).Op({K::kSetMember});
  a.Int(1).Reg(12).CallAnyPop("loadMovie");
}

// Read the same controller set as the platform proxies. Some legacy Cafe
// movies embed the Xbox artwork even when the proxy is PlayStation.
void ThreesButton(Script& a, int id, int x, const char* button, const char* text, int y = 556, int parent = 7) {
  const auto key = "help" + std::to_string(id);
  if (std::string_view(button) == "dpad")
    a.S("artAssets/rsdpad.swf");
  else {
    a.S(std::string("RS3:button ") + button).Op({0x26});
    CoopAllowed(a);
  }
  ThreesImage(a, parent, (key + "Icon").c_str(), 50 + id * 2, x, y, 11);
  LobbyField(a, parent, key, 51 + id * 2, x + 34, y + 2, 292, 18, 0xffffff, text);
}

// The full roster lives on the same Apt timeline. Build the rows once per
// selection and move the focus plate without reloading any of the photos.
void ThreesRoster(Script& a) {
  constexpr std::array<int, 5> columns{22, 86, 148, 364, 463};
  a.Reg(2).S("rsRow");
  auto fn = a.Begin({"list", "index", "x", "y"}, 14);
  ThreesRead(a, "C", 4);
  a.Set(8);
  const auto empty = a.Label();
  a.Reg(8).Op({K::kNot});
  a.Branch(K::kIf, empty);
  a.Int(20).Reg(4).Op({K::kAdd}).S("row").Reg(4).Op({K::kAdd}).Int(2).Reg(3).CallAny("createEmptyMovieClip").Set(7);
  a.Reg(7).S("_x").Reg(5).Op({K::kSetMember});
  a.Reg(7).S("_y").Reg(6).Op({K::kSetMember});
  for (int i = 0; i < 5; ++i) {
    auto key = std::array{"U", "P", "N", "O", "S"}[i];
    LobbyField(a, 7, key, i + 1, columns[i], 5, std::array{64, 62, 215, 84, 106}[i], i == 4 ? 16 : 20, 0xffffff, " ");
    a.Reg(7).Mem(key).S("text");
    ThreesRead(a, key, 4);
    a.Op({K::kSetMember});
    a.Reg(7).Mem(key).S("textColor").Reg(8).Op({K::kToNumber, K::kSetMember});
  }
  a.Bind(empty);
  a.End(fn);
  a.Op({K::kSetMember});

  a.Reg(2).S("rsRoster");
  fn = a.Begin({}, 14);
  a.Reg(2).Mem("rsCanvas").Set(3);
  a.Int(0).Set(4);
  auto focus = a.Label();
  a.Reg(2).Mem("rsInList");
  a.Branch(K::kIf, focus);
  a.Reg(2).S("rsInList").Op({K::kTrue, K::kSetMember});
  a.Int(100).S("listPage").Int(2).Reg(3).CallAny("createEmptyMovieClip").Set(7);
  ThreesRead(a, "B", 4);
  ThreesImage(a, 7, "base", 1, -5, -3, 504, 284);
  a.S("artAssets/rschoice.swf");
  ThreesImage(a, 7, "focus", 2, 0, 0, 220, 16);
  LobbyField(a, 7, "header", 3, 80, 38, 1000, 32, 0xffffff, " ");
  a.Reg(7).Mem("header").S("text");
  ThreesRead(a, "H", 4);
  a.Op({K::kSetMember});
  auto controls = a.Label();
  for (int col = 0; col < 2; ++col) {
    if (col) {
      ThreesRead(a, "G", 4);
      a.S("yes").Op({K::kEquals});
      a.Branch(K::kIf, controls);
    }
    const int x = 65 + 589 * col;
    for (int i = 0; i < 5; ++i) {
      const int d = 4 + 5 * col + i;
      LobbyField(a, 7, "label" + std::to_string(d), d, x + columns[i], 105, 110, 16, 0x7cdfff,
                 std::array{"NO.", "POS", "PLAYER", "OVR", "IN USE"}[i]);
    }
    for (int i = 0; i < 9; ++i)
      a.Int(141 + i * 45).Int(x).Int(i + col * 9).Reg(7).Int(4).Reg(2).CallAnyPop("rsRow");
  }
  a.Bind(controls);
  ThreesButton(a, 0, 340, "dpad", "MOVE");
  ThreesButton(a, 1, 515, "a", "SELECT PLAYER");
  ThreesButton(a, 2, 782, "b", "CANCEL");
  a.Bind(focus);
  a.Int(0).Set(4);
  for (auto [field, key] : {std::pair{"_x", "X"}, {"_y", "Y"}}) {
    a.Reg(3).Mem("listPage").Mem("focus").S(field);
    ThreesRead(a, key, 4);
    a.Op({K::kToNumber, K::kSetMember});
  }
  a.End(fn);
  a.Op({K::kSetMember});
}

void ThreesScreen(Script& a, bool pause) {
  if (!pause) ThreesRoster(a);
  constexpr std::array ruleFields{"condition", "length", "limit", "margin", "money", "skillLevel"};
  constexpr int ruleTop = 279, rowHeight = 39;
  a.Reg(2).S("rsCard");
  auto fn = a.Begin({"board", "slot", "x", "y"}, 14);
  auto unchanged = a.Label();
  ThreesRead(a, "d", 4);
  a.S("yes").Op({K::kEquals, K::kNot});
  a.Branch(K::kIf, unchanged);
  a.Reg(4).Int(20).Op({K::kAdd}).S("p").Reg(4).Op({K::kAdd}).Int(2).Reg(3).CallAny("createEmptyMovieClip").Set(7);
  a.Reg(7).S("_x").Reg(5).Op({K::kSetMember});
  a.Reg(7).S("_y").Reg(6).Op({K::kSetMember});
  // Keep a common card coordinate system for the active and reserve rows.
  ThreesRead(a, "z", 4);
  a.Op({K::kToNumber}).Set(10);
  for (auto axis : {"_xscale", "_yscale"})
    a.Reg(7).S(axis).Reg(10).Op({K::kSetMember});
  auto field = [&](const char* name, int depth, int x, int y, int w, int size, int color, const char* query) {
    LobbyField(a, 7, name, depth, x, y, w, size, color, " ");
    a.Reg(7).Mem(name).S("text");
    ThreesRead(a, query, 4);
    a.Op({K::kSetMember});
  };
  ThreesRead(a, "h", 4);
  ThreesImage(a, 7, "bg", 1, 0, 0, 62, 71);
  a.Int(2).S("stripe").Int(2).Reg(7).CallAny("createEmptyMovieClip").Set(8);
  a.S("artAssets/rsband.swf");
  ThreesImage(a, 8, "band", 1, 10, 83, 54, 8);
  a.Reg(8).Int(1).S("Color").Op({K::kNewObject}).Set(9);
  ThreesRead(a, "c", 4);
  a.Op({K::kToNumber}).Int(1).Reg(9).CallAnyPop("setRGB");
  ThreesRead(a, "p", 4);
  ThreesImage(a, 7, "portrait", 3, 41, 35, 30);
  field("surname", 4, 6, 7, 320, 19, 0x10151f, "n");
  for (auto [prop, query] : {std::pair{"_x", "x"}, {"_xscale", "w"}}) {
    a.Reg(7).Mem("surname").S(prop);
    ThreesRead(a, query, 4);
    a.Op({K::kToNumber, K::kSetMember});
  }
  field("number", 8, 12, 84, 36, 14, 0xffffff, "u");
  field("pos", 9, 121, 84, 34, 14, 0xffffff, "s");
  for (auto field : {"number", "pos"}) {
    a.Reg(7).Mem(field).S("textColor");
    ThreesRead(a, "i", 4);
    a.Op({K::kToNumber, K::kSetMember});
  }
  // Reuse the HUD digits in a single dark-tinted rating group.
  a.Int(6).S("rating").Int(2).Reg(7).CallAny("createEmptyMovieClip").Set(8);
  for (int j : {0, 1}) {
    ThreesRead(a, j ? "r" : "q", 4);
    ThreesImage(a, 8, j ? "ones" : "tens", j + 1, 31 + 19 * j, 121, 7, 13);
  }
  a.S("artAssets/rsovr.swf");
  ThreesImage(a, 8, "unit", 3, 74, 121, 21, 13);
  a.Reg(8).Int(1).S("Color").Op({K::kNewObject}).Set(9);
  a.Int(0x10131a).Int(1).Reg(9).CallAnyPop("setRGB");
  a.Bind(unchanged);
  a.End(fn);
  a.Op({K::kSetMember});

  a.Reg(2).S("rsRender");
  fn = a.Begin({}, 14);
  a.Reg(2).Mem("rsCanvas").Set(3);
  for (auto name : {"homeStatus", "awayStatus", "level"}) {
    if (pause && std::string_view(name) == "level") continue;
    const bool status = std::string_view(name) != "level";
    a.Reg(3).Mem(name).S(status ? "_visible" : "text");
    a.S(std::string("RS3:") + (name[0] == 'h' ? "home" : name[0] == 'a' ? "away" : "level")).Op({0x26});
    CoopAllowed(a);
    if (status) a.S("yes").Op({K::kEquals});
    a.Op({K::kSetMember});
  }
  if (!pause) {
    const auto cards = a.Label(), redraw = a.Label(), noSettings = a.Label();
    a.S("RS3:settings").Op({0x26});
    CoopAllowed(a);
    a.S("yes").Op({K::kEquals}).Set(5);
    a.Reg(3).Mem("settings").S("_visible").Reg(5).Op({K::kSetMember});
    a.Reg(5).Op({K::kNot});
    a.Branch(K::kIf, noSettings);
    a.S("RS3:ruleIndex").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kToNumber}).Set(7);
    a.Reg(3).Mem("settings").Mem("highlight").S("_y");
    a.Reg(7).Int(rowHeight).Op({0x0c}).Int(ruleTop).Op({K::kAdd, K::kSetMember});
    for (int i = 0; i < int(ruleFields.size()); ++i) {
      const auto key = ruleFields[i];
      if (std::string_view(key) == "length") continue;  // Fixed at three minutes.
      a.Reg(3).Mem("settings").Mem(key).S("text");
      a.S(std::string("RS3:") + key).Op({0x26});
      CoopAllowed(a);
      a.Op({K::kSetMember});
      // The focused row uses dark ink on ice white. Restore both fields on exit.
      const auto normal = a.Label();
      a.Int(0xffffff).Set(8);
      a.Reg(7).Int(i).Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, normal);
      a.Int(0x101828).Set(8);
      a.Bind(normal);
      for (const auto& field : {"label" + std::to_string(i), std::string(key)})
        a.Reg(3).Mem("settings").Mem(field).S("textColor").Reg(8).Op({K::kSetMember});
    }
    a.Reg(7).Int(ruleFields.size()).Op({K::kEquals}).Set(6);
    a.Reg(3).Mem("settings").Mem("hot").S("_visible").Reg(6).Op({K::kSetMember});
    a.Reg(3).Mem("settings").Mem("highlight").S("_visible").Reg(6).Op({K::kNot, K::kSetMember});
    a.S("RS3:goals").Op({0x26});
    CoopAllowed(a);
    a.S("yes").Op({K::kEquals}).Set(6);
    for (auto name : {"label2", "label3", "limit", "margin"})
      a.Reg(3).Mem("settings").Mem(name).S("_alpha").Reg(6).Int(56).Op({0x0c}).Int(44).Op({K::kAdd, K::kSetMember});
    a.Op({K::kTrue, K::kReturn});
    a.Bind(noSettings);
    a.S("RS3:list").Op({0x26});
    CoopAllowed(a);
    a.S("yes").Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, cards);
    a.Int(0).Reg(2).CallAnyPop("rsRoster").Op({K::kTrue, K::kReturn});
    a.Bind(cards);
    a.Reg(2).Mem("rsInList").Op({K::kNot});
    a.Branch(K::kIf, redraw);
    a.Int(0).Reg(3).Mem("listPage").CallAnyPop("removeMovieClip");
    a.Reg(2).S("rsInList").Op({K::kFalse, K::kSetMember});
    a.Bind(redraw);
  }
  a.S("RS3:advance").Op({0x26});
  CoopAllowed(a);
  a.S("yes").Op({K::kEquals}).Set(5);
  a.Reg(3).Mem("advanceHot").S("_visible").Reg(5).Op({K::kSetMember});
  for (int s : {0, 1}) {
    for (int i = 0; i < 6; ++i) {
      const int x = i >= 4 ? (s ? 81 : 1079) : (s ? 235 : 718) + 170 * (i % 2);
      const int y = i == 4 ? 202 : i < 2 ? 160 : 372;
      a.Int(y).Int(x).Int(s * 6 + i).Reg(3).Int(4).Reg(2).CallAnyPop("rsCard");
    }
  }
  a.End(fn);
  a.Op({K::kSetMember});

  a.Reg(2).S("rsInput");
  fn = a.Begin({"key", "controller"}, 8);
  const auto close = a.Label(), back = a.Label(), done = a.Label();
  for (auto [key, action] : {std::pair{"UI_LEFT", "left"},
                             {"UI_RIGHT", "right"},
                             {"UI_UP", "up"},
                             {"UI_DOWN", "down"},
                             {"ADVANCE", "choose"},
                             {"OPTION_LEFT", "swap"},
                             {"OPTION_TOP", "settings"},
                             {"START", "start"},
                             {"BACK", "cancel"}}) {
    const auto next = a.Label();
    a.Reg(3).Reg(2).Mem("INPUTCODE").Mem(key).Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, next);
    a.S("RS3:input ").Reg(4).Op({K::kAdd}).S(std::string(" ") + action).Op({K::kAdd, 0x26});
    CoopAllowed(a);
    a.Set(6);
    for (auto result : {"commit", "back"}) {
      a.Reg(6).S(result).Op({K::kEquals});
      a.Branch(K::kIf, close);
    }
    a.Reg(6).S("render").Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.Int(0).Reg(2).CallAnyPop("rsRender");
    a.Branch(K::kJump, done);
    a.Bind(next);
  }
  a.Branch(K::kJump, done);
  a.Bind(close);
  a.Int(0).Reg(2).Mem("rsCanvas").CallAnyPop("removeMovieClip");
  a.Reg(2).Mem("rsOwner").Set(5);
  if (pause) a.Reg(2).Mem("rsStartLocked").Int(1).Reg(2).CallAnyPop("gLockStartButton");
  a.Var("_level10").S("_visible").Reg(2).Mem("rsTickerVisible").Op({K::kSetMember});
  a.Int(0).Reg(2).Mem("gESPNTicker").CallAnyPop("ShowHelp");
  a.Int(0).Reg(2).Mem("gHelpManager").CallAnyPop("ContextSwitch");
  if (pause)
    a.Op({K::kNull});
  else
    a.Reg(5).Mem("localEventHandlerJersey");
  a.Int(1).Reg(2).Mem("EA_ZONE").Mem("gEH").CallAnyPop("setLocalEventHandler");
  a.Reg(6).S("back").Op({K::kEquals});
  a.Branch(K::kIf, back);
  a.S("RS3:commit").Op({0x26});
  if (!pause) {
    // Keep jersey validation and uniform writes. Skip Play Now's settings
    // popup (and its Edit Lines route) for this one confirmation only.
    a.Reg(2).Mem("showFlowPopup").Set(7);
    a.Reg(2).S("showFlowPopup").Reg(2).Mem("goToGame").Op({K::kSetMember});
    a.Int(0).Reg(5).CallAnyPop("rsConfirm");
    a.Reg(2).S("showFlowPopup").Reg(7).Op({K::kSetMember});
  }
  a.Bind(back);
  if (pause) a.S("Resume").Int(1).Reg(5).CallAnyPop("rsCb0");
  for (auto key : {"rsCanvas", "rsOwner"})
    a.Reg(2).S(key).Op({K::kUndefined, K::kSetMember});
  a.Op({K::kTrue, K::kReturn});
  a.Bind(done);
  a.Op({K::kTrue, K::kReturn});
  a.End(fn);
  a.Op({K::kSetMember});

  a.Reg(2).S("rsOpen");
  fn = a.Begin({"movie"}, 14);
  // Pause normally consumes Start before the local handler can commit a swap.
  if (pause) {
    a.Reg(2).S("rsStartLocked").Int(0).Reg(2).CallAny("gIsStartButtonLocked").Op({K::kSetMember});
    a.Op({K::kTrue}).Int(1).Reg(2).CallAnyPop("gLockStartButton");
  }
  a.Reg(2).S("rsInList").Op({K::kFalse, K::kSetMember});
  a.Reg(2).S("rsOwner").Reg(3).Op({K::kSetMember});
  // The profile ticker is a separate level above zoneMain. Preserve its
  // visibility across this full-screen page, including during intermission.
  a.Reg(2).S("rsTickerVisible").Var("_level10").Mem("_visible").Op({K::kSetMember});
  a.Var("_level10").S("_visible").Op({K::kFalse, K::kSetMember});
  a.Int(15700).S("rsLineup").Int(2).Reg(2).Mem("EA_ZONE").CallAny("createEmptyMovieClip").Set(7);
  a.Reg(2).S("rsCanvas").Reg(7).Op({K::kSetMember});
  a.S("artAssets/rsboard.swf");
  ThreesImage(a, 7, "base", 1, -5, -3, 504, 284);
  a.S(pause ? "artAssets/rschange.swf" : "artAssets/rsselect.swf");
  ThreesImage(a, 7, "hdr", 2, 59, 25, 83, 18);
  a.S("artAssets/rsvs.swf");
  ThreesImage(a, 7, "vs", 3, 589, 297, 40, 48);
  for (int s : {0, 1}) {
    a.S("artAssets/rsready.swf");
    ThreesImage(a, 7, s ? "awayStatus" : "homeStatus", 60 + s, s ? 266 : 749, 304, 104, 42);
  }
  if (!pause) {
    LobbyField(a, 7, "level", 65, 941, 35, 328, 18, 0xffffff, " ");
    a.Int(110).S("settings").Int(2).Reg(7).CallAny("createEmptyMovieClip").Set(8);
    a.S("artAssets/rsboard.swf");
    ThreesImage(a, 8, "panel", 1, -5, -3, 504, 284);
    a.S("artAssets/rsrules.swf");
    ThreesImage(a, 8, "title", 2, 465, 134, 137, 33);
    LobbyField(a, 8, "subtitle", 3, 530, 224, 350, 18, 0xc5ecff, "NHL THREES   /   HIGH IMPACT");
    a.S("artAssets/rsadjust.swf");
    ThreesImage(a, 8, "highlight", 4, 375, ruleTop, 207, 15);
    int i = 0;
    for (auto key : ruleFields) {
      const auto label = std::array{"End of Game Criteria", "Period Length", "Goal Limit", "Win by Two", "MoneyPuck",
                                    "Difficulty"}[i];
      const int colour = i == 1 ? 0x98c9ef : 0xffffff;
      LobbyField(a, 8, "label" + std::to_string(i), 5 + i, 405, ruleTop + 7 + i * rowHeight, 261, 20, colour, label);
      LobbyField(a, 8, key, 12 + i, 686, ruleTop + 7 + i * rowHeight, 217, 20, colour, i == 1 ? "3 Minutes" : " ");
      ++i;
    }
    for (int hot : {0, 1}) {
      a.S(hot ? "artAssets/rsadvancehot.swf" : "artAssets/rsadvance.swf");
      ThreesImage(a, 8, hot ? "hot" : "next", 20 + hot, 375, 540, 207, 24);
    }
    a.S("artAssets/rsnext.swf");
    ThreesImage(a, 8, "done", 22, 577, 554, 49, 13);
    ThreesButton(a, 0, 410, "dpad", "CHANGE", 646, 8);
    ThreesButton(a, 1, 587, "a", "SELECT", 646, 8);
    ThreesButton(a, 2, 755, "b", "BACK", 646, 8);
  }
  a.Int(0).Reg(2).Mem("gESPNTicker").CallAnyPop("clearHelpIcons");
  a.Int(0).Reg(2).Mem("gESPNTicker").CallAnyPop("HideHelp");
  ThreesButton(a, 0, 240, "dpad", "MOVE", 650);
  ThreesButton(a, 1, 398, "a", pause ? "PICK TWO TO SWAP" : "SELECT", 650);
  a.S("artAssets/rsadvance.swf");
  ThreesImage(a, 7, "advance", 40, 533, 582, 84, 20);
  a.S("artAssets/rsadvancehot.swf");
  ThreesImage(a, 7, "advanceHot", 41, 533, 582, 84, 20);
  // Options uses our 256px art. The stock Start movie is only 32px.
  const auto standardStart = a.Label(), startReady = a.Label();
  a.S("RS3:optionsButton").Op({0x26});
  CoopAllowed(a);
  a.S("yes").Op({K::kEquals, K::kNot});
  a.Branch(K::kIf, standardStart);
  a.S("artAssets/rsoptions.swf");
  ThreesImage(a, 7, "startIcon", 42, 558, 592, 13);
  a.Branch(K::kJump, startReady);
  a.Bind(standardStart);
  a.S("external/cafe/artassets/icons/str.swf");
  ThreesImage(a, 7, "startIcon", 42, 558, 592, 105);
  a.Bind(startReady);
  a.S(pause ? "artAssets/rsresume.swf" : "artAssets/rsnext.swf");
  ThreesImage(a, 7, "proceed", 43, 599, 591, 43, 12);
  if (pause)
    ThreesButton(a, 3, 745, "b", "DISCARD & RESUME", 650);
  else {
    ThreesButton(a, 2, 563, "x", "SWAP", 650);
    ThreesButton(a, 3, 720, "y", "RULES", 650);
    ThreesButton(a, 4, 876, "b", "BACK", 650);
  }
  for (int s : {0, 1}) {
    a.Int(s * 6).Set(4);
    const int center = s ? 142 : 1139;
    a.Int(18 + s).S(s ? "awayDisc" : "homeDisc").Int(2).Reg(7).CallAny("createEmptyMovieClip").Set(8);
    a.S("artAssets/rsdisc.swf");
    ThreesImage(a, 8, "fill", 1, center - 34, 89, 27);
    a.Reg(8).Int(1).S("Color").Op({K::kNewObject}).Set(9);
    ThreesRead(a, "c", 4);
    a.Op({K::kToNumber}).Int(1).Reg(9).CallAnyPop("setRGB");
    auto fallback = a.Label(), ready = a.Label();
    ThreesRead(a, "t", 4);
    a.Set(8);
    a.Reg(8).Op({K::kNot});
    a.Branch(K::kIf, fallback);
    a.Reg(8);
    ThreesImage(a, 7, s ? "away" : "home", 32 + s, center - 38, 85, 30);
    a.Branch(K::kJump, ready);
    a.Bind(fallback);
    const auto badge = s ? "awayText" : "homeText";
    LobbyField(a, 7, badge, 32 + s, center - 23, 108, 72, 21, 0xffffff, " ");
    a.Reg(7).Mem(badge).S("text");
    ThreesRead(a, "a", 4);
    a.Op({K::kSetMember});
    a.Bind(ready);
    for (int i = 0; i < 5; ++i) {
      const int x = i == 4 ? center - 56 : (s ? 235 : 718) + 170 * (i % 2) + std::array{14, 12, -1, 16}[i];
      const int y = i == 4 ? 181 : i < 2 ? 133 : 557;
      LobbyField(a, 7, "title" + std::to_string(s * 6 + i), 7 + s * 5 + i, x, y, 190, 16, 0xd6f1ff,
                 std::array{"ACTIVE CENTER", "ACTIVE WINGER", "ACTIVE DEFENSEMAN", pause ? "GOALIE LOCKED" : "ACTIVE GOALIE",
                            "SUBSTITUTES"}[i]);
    }
  }
  a.Int(0).Reg(2).CallAnyPop("rsRender");
  a.Reg(2).Mem("rsInput").Int(1).Reg(2).Mem("EA_ZONE").Mem("gEH").CallAnyPop("setLocalEventHandler");
  a.End(fn);
  a.Op({K::kSetMember});
}

// The pause movie is loaded when play begins. Check the actual period
// clock each time the menu builds its rows, just as PauseMenuScreen does.
void ThreesPause(Script& a) {
  auto done = a.Label();
  a.S("RS3:active").Op({0x26});
  CoopAllowed(a);
  a.S("yes").Op({K::kEquals, K::kNot});
  a.Branch(K::kIf, done);
  ThreesScreen(a, true);
  a.Reg(4).S("rsOldCallback").Reg(4).Mem("MenuCallback").Op({K::kSetMember});
  a.Reg(4).S("MenuCallback");
  auto fn = a.Begin({"name"}, 6);
  auto other = a.Label();
  a.Reg(3).S("Change Players").Op({K::kEquals, K::kNot});
  a.Branch(K::kIf, other);
  a.S("RS3:break").Op({0x26});
  a.Var("objOfflinePauseMenu").Int(1).Reg(2).CallAnyPop("rsOpen");
  a.Op({K::kUndefined, K::kReturn});
  a.Bind(other);
  a.Reg(3).Int(1).Var("objOfflinePauseMenu").CallAny("rsOldCallback").Op({K::kReturn});
  a.End(fn);
  a.Op({K::kSetMember});
  a.Reg(4).Mem("arrRootMenu").Set(5);
  a.Int(0).Set(6);
  auto loop = a.Label(), next = a.Label(), insert = a.Label();
  a.Bind(loop);
  a.Reg(6).Reg(5).Mem("length").Op({K::kLess, K::kNot});
  a.Branch(K::kIf, insert);
  auto remove = a.Label();
  for (auto item : {"TeamManagement", "Settings"}) {
    a.Reg(5).Reg(6).Op({K::kGetMember}).Mem("name").S(item).Op({K::kEquals});
    a.Branch(K::kIf, remove);
  }
  a.Branch(K::kJump, next);
  a.Bind(remove);
  a.Int(1).Reg(6).Int(2).Reg(5).CallAnyPop("splice");
  a.Branch(K::kJump, loop);
  a.Bind(next);
  a.Reg(6).Op({K::kIncrement}).Set(6);
  a.Branch(K::kJump, loop);
  a.Bind(insert);
  a.S("name").S("Change Players").S("preLocalized").Op({K::kTrue}).S("screenID").Op({K::kNull});
  a.S("preempCallback").Op({K::kTrue}).S("isHidden");
  fn = a.Begin({}, 4);
  a.Int(0)
      .Reg(2)
      .Mem("ION_GameState")
      .CallAny("GetCurrentGameTime")
      .Mem("NUMERIC_TIME")
      .Op({K::kToNumber})
      .Int(0)
      .Op({K::kEquals, K::kNot, K::kReturn});
  a.End(fn);
  a.Int(5).Op({K::kInitObject}).Int(0).Int(1).Int(3).Reg(5).CallAnyPop("splice");
  a.Bind(done);
}

Bytes WithThreesPicker(const Bytes& original) {
  AptFile file(original);
  Require(file, {"confirmedAdvanceFromJersey", "advanceToJerseys"}, "Play Now");
  const auto at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 4, [&] {
    const auto regular = a.Label();
    a.Reg(2).Mem("rsThrees").Op({K::kNot});
    a.Branch(K::kIf, regular);
    a.Reg(3).S("m_gameMode").S("NHL THREES").Op({K::kSetMember});
    a.Reg(3).Mem("m_gameTitleTeam").Int(1).Reg(2).CallAny("ltxt");
    a.Reg(3).Mem("m_gameMode").Int(2).Reg(3).Mem("mainFrameTitle").CallAnyPop("SetTitle");
    ThreesScreen(a, false);
    a.Reg(3).S("rsConfirm").Reg(3).Mem("confirmedAdvanceFromJersey").Op({K::kSetMember});
    a.Reg(3).S("confirmedAdvanceFromJersey");
    const auto fn = a.Begin({}, 14);
    a.S("RS3:new").Op({0x26});
    for (int pad = 0; pad < 4; ++pad) {
      a.S("RS3:side " + std::to_string(pad) + " ");
      a.Int(pad).Int(1).Reg(2).Mem("EA_ZONE").Mem("ssm").CallAny("getControllerSide").Op({K::kAdd, 0x26});
    }
    a.S("RS3:skill ").Reg(2).Mem("Settings").Mem("eSetting").Mem("SKILL_LEVEL");
    a.Reg(2).Mem("Settings").Mem("eCategory").Mem("QUICK").Int(2).Reg(2).Mem("ION_Settings")
        .CallAny("GetCurrentSettingValue").Op({K::kAdd, 0x26});
    for (int side : {0, 1}) {
      a.Int(side).Int(1).Reg(2).Mem("ION_GameSetup").CallAny("GetTeam").Set(4);
      const auto msg = [&](const char* verb) { a.S(std::string("RS3:") + verb + " " + std::to_string(side) + " "); };
      msg("team");
      for (auto attr : {"ASSET_ID", "TEAM_COLOUR", "ABBR_NAME"})
        a.Reg(2).Mem("Team").Mem("eAttribute").Mem(attr);
      a.Int(3).Op({K::kInitArray}).Reg(4).Int(2).Reg(2).Mem("ION_Team").CallAny("GetAttributes").Set(11);
      a.Reg(11).Mem("ASSET_ID").Op({K::kAdd});
      for (auto attr : {"TEAM_COLOUR", "ABBR_NAME"})
        a.S(" ").Op({K::kAdd}).Reg(11).Mem(attr).Op({K::kAdd});
      a.Op({0x26});
      auto line = [&](int n) { a.Int(side).Int(n).Int(2).Reg(2).Mem("ION_RosterManagement").CallAny("GetLineup"); };
      msg("pick");
      for (auto [l, i] : {std::pair{0, 1}, {0, 0}, {4, 0}, {16, 0}, {0, 2}, {4, 1}}) {
        line(l);
        a.Int(i).Op({K::kGetMember, K::kAdd}).S(" ").Op({K::kAdd});
      }
      a.Op({0x26});
      a.Int(0).Set(9);
      auto unit = a.Label(), end = a.Label();
      a.Bind(unit);
      a.Reg(9).Int(8).Op({K::kLess, K::kNot});
      a.Branch(K::kIf, end);
      auto goalies = a.Label(), read = a.Label();
      a.Reg(9).Int(7).Op({K::kEquals});
      a.Branch(K::kIf, goalies);
      a.Reg(9);
      a.Branch(K::kJump, read);
      a.Bind(goalies);
      a.Int(16);
      a.Bind(read);
      a.Set(10);
      a.Int(side).Reg(10).Int(2).Reg(2).Mem("ION_RosterManagement").CallAny("GetLineup").Set(5);
      auto loop = a.Label(), done = a.Label();
      a.Int(0).Set(6);
      a.Bind(loop);
      a.Reg(6).Reg(5).Mem("length").Op({K::kLess, K::kNot});
      a.Branch(K::kIf, done);
      for (auto k : {"ASSET_ID", "PLAYER_RATING", "UNIFORM_ID", "FIRST_NAME", "LAST_NAME", "PLAYER_STATUS"})
        a.Reg(2).Mem("Player").Mem("eAttribute").Mem(k);
      a.Int(6)
          .Op({K::kInitArray})
          .Reg(5)
          .Reg(6)
          .Op({K::kGetMember})
          .Reg(4)
          .Int(3)
          .Reg(2)
          .Mem("ION_Player")
          .CallAny("GetAttributes")
          .Set(8);
      msg("player");
      a.Reg(5).Reg(6).Op({K::kGetMember, K::kAdd});
      for (auto k : {"ASSET_ID", "PLAYER_RATING", "UNIFORM_ID", "PLAYER_STATUS", "LAST_NAME"})
        a.S(" ").Op({K::kAdd}).Reg(8).Mem(k).Op({K::kAdd});
      a.S("|").Op({K::kAdd}).Reg(8).Mem("FIRST_NAME").Op({K::kAdd, 0x26});
      a.Reg(6).Op({K::kIncrement}).Set(6);
      a.Branch(K::kJump, loop);
      a.Bind(done);
      a.Reg(9).Op({K::kIncrement}).Set(9);
      a.Branch(K::kJump, unit);
      a.Bind(end);
    }
    a.Reg(1).Int(1).Reg(2).CallAnyPop("rsOpen");
    a.End(fn);
    a.Op({K::kSetMember});
    a.Bind(regular);
  });
  return FinishScript(file, at, a);
}
