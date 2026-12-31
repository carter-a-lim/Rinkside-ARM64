// Classic Broadcast uses one-frame Apt sprites. Edit their placements, keeping
// the names and depths that the game's animation and stats scripts address.
namespace broadcast {
struct Movie {
  Bytes data;
  uint32_t root;

  explicit Movie(std::vector<Entry> &entries)
      : data(Unpack(native_menu::Find(entries, "0").bytes)),
        root(Word(Unpack(native_menu::Find(entries, "1").bytes), 20)) {}

  uint32_t character(unsigned id) const {
    if (id >= Word(data, root + 28))
      throw std::runtime_error("missing broadcast character");
    return Word(data, Word(data, root + 32) + 4 * id);
  }
  template <typename F> void visit(F fn) {
    const auto count = Word(data, root + 28);
    if (count > 2048)
      throw std::runtime_error("invalid broadcast dictionary");
    for (unsigned i = 0; i < count; ++i) {
      auto ch = character(i);
      if (!ch || Word(data, ch) != 5 || Word(data, ch + 16) != 1)
        continue;
      auto frame = Word(data, ch + 20), items = Word(data, frame + 4);
      for (unsigned j = 0; j < Word(data, frame); ++j) {
        auto p = Word(data, items + 4 * j);
        if (Word(data, p) != 3)
          continue;
        std::string_view name;
        if (Word(data, p + 4) & 32) {
          const auto s = Word(data, p + 52);
          if (s && s < data.size()) {
            name = std::string_view(
                reinterpret_cast<const char *>(data.data() + s),
                data.size() - s);
            name = name.substr(0, name.find('\0'));
          }
        }
        fn(i, p, Word(data, p + 12), name);
      }
    }
  }
};

// Keep the league crest at (0,0) and use the remaining three quadrants
// for the native warning sprites. Nothing has to load when a call fires.
void Calls(std::vector<Entry> &entries, Movie &movie, bool waiting) {
  auto &texture = native_menu::Find(entries, "23");
  auto bytes = Unpack(texture.bytes);
  auto layout = Describe(bytes);
  auto quad = Unpack(native_menu::Find(entries, "24").bytes);
  if (layout.w != 256 || layout.h != 256 || layout.format != kArgb ||
      layout.max_level || quad.size() != 288 || Word(quad, 52) != 22 ||
      Word(quad, 64) != 0x3f800000)
    throw std::runtime_error("unexpected call atlas");
  auto &d = movie.data;
  Image atlas{512, 512, Bytes(512 * 512 * 4)};
  Over(atlas, Decode(bytes, layout), 0, 0);
  auto icon = [&](unsigned owner, unsigned first, unsigned resource, unsigned x,
                  unsigned y) {
    const Art art(resource);
    unsigned w = 228, h = 228;
    if (art.aspect() > 1)
      h = unsigned(w / art.aspect());
    else
      w = unsigned(h * art.aspect());
    auto image = art.Draw(w, h, false);
    if (resource == kWhiteEmblem) {
      for (size_t i = 0; i < image.rgba.size(); i += 4) {
        image.rgba[i] = 0xd4;
        image.rgba[i + 1] = 0x16;
        image.rgba[i + 2] = 0x39;
      }
    }
    Over(atlas, image, x + (256 - w) / 2, y + (256 - h) / 2);
    auto shape = movie.character(first);
    if (Word(d, shape) != 1 || Word(d, shape + 32) != first)
      throw std::runtime_error("unexpected call shape");
    // Use the original textured quad's bounds and bitmap reference.
    auto templateShape = movie.character(23);
    for (unsigned at : {8, 16, 20, 24, 28})
      Store(d, shape + at, Word(d, templateShape + at));
    Store(quad, 80, std::bit_cast<uint32_t>(float(x)));
    Store(quad, 84, std::bit_cast<uint32_t>(float(y)));
    native_menu::Find(entries, std::to_string(first + 1)).bytes = quad;
    bool placed = false;
    movie.visit(
        [&](unsigned clip, unsigned p, unsigned child, std::string_view) {
          if (clip != owner)
            return;
          if (child != first) {
            Store(d, p + 40, 0);
            Store(d, p + 44, 0);
            return;
          }
          placed = true;
          Store(d, p + 16, std::bit_cast<uint32_t>(30.f / 256));
          Store(d, p + 28, std::bit_cast<uint32_t>(30.f / 256));
          Store(d, p + 32, std::bit_cast<uint32_t>(4.f));
          Store(d, p + 36, std::bit_cast<uint32_t>(3.f));
          Store(d, p + 40, 0xffffffff);
          Store(d, p + 44, 0);
        });
    if (!placed)
      throw std::runtime_error("missing call placement");
  };
  icon(55, 52, waiting ? kWhiteEmblem : 10242, 256, 0);
  icon(42, 36, 10243, 0, 256);
  icon(51, 43, 10244, 256, 256);
  Store(bytes, 80, (Word(bytes, 80) & ~0x3ffffffu) | (511u << 13) | 511u);
  Store(bytes, 72, (Word(bytes, 72) & ~(0x1ffu << 22)) | (16u << 22));
  Store(bytes, 8, unsigned(atlas.rgba.size()));
  bytes.resize(96 + atlas.rgba.size());
  Encode(bytes, Describe(bytes), atlas, 0, 0, 512, 512);
  texture.bytes = std::move(bytes);
}

void Logo(std::vector<Entry> &entries, unsigned id, bool emblem) {
  auto &entry = native_menu::Find(entries, std::to_string(id));
  auto data = Unpack(entry.bytes);
  auto layout = Describe(data);
  if (layout.w != 256 || layout.h != 256 || layout.format != kArgb ||
      layout.max_level)
    throw std::runtime_error("unexpected broadcast logo");
  // These square textures are stretched by the movie to a 4.54:1 slot.
  // Render a full 1024 samples along the long edge, preserving the SVG aspect.
  if (!emblem) {
    auto &shape = native_menu::Find(entries, std::to_string(id + 1));
    auto fill = Unpack(shape.bytes);
    if (fill.size() != 288 || Word(fill, 52) != id - 1 ||
        Word(fill, 64) != 0x3f800000 || Word(fill, 80))
      throw std::runtime_error("unexpected broadcast logo transform");
    Store(fill, 64, std::bit_cast<uint32_t>(4.f));
    shape.bytes = std::move(fill);
    Store(data, 80, (Word(data, 80) & ~8191u) | 1023u);
    Store(data, 72, (Word(data, 72) & ~(0x1ffu << 22)) | (32u << 22));
    Store(data, 8, 1024 * 256 * 4);
    data.resize(96 + 1024 * 256 * 4);
    layout = Describe(data);
  }
  Art art(emblem ? kWhiteEmblem : kWhiteHorizontal);
  double ratio = art.aspect() / (emblem ? 1. : 4.54);
  unsigned w = unsigned(layout.w * std::min(1., ratio)),
           h = unsigned(layout.h * std::min(1., 1. / ratio));
  Image image{layout.w, layout.h, Bytes(layout.w * layout.h * 4)};
  Over(image, art.Draw(w, h, true), (layout.w - w) / 2, (layout.h - h) / 2);
  Encode(data, layout, image, 0, 0, layout.w, layout.h);
  entry.bytes = std::move(data);
}

// Parent the badge to the game's scorebug so it fades and moves with the
// clock and stays hidden whenever the league-specific scorebug takes over.
Bytes WithScoreMark(const Bytes &original, bool shootout) {
  AptFile file(original);
  auto at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 6, [&] {
    auto done = a.Label();
    a.Reg(3).Mem("cOverlay").Mem(shootout ? "rsSO" : "rs").Set(4);
    a.Reg(4).Op({K::kNot});
    a.Branch(K::kIf, done);
    a.Int(16003).S("rsBadge").Int(2).Reg(4).Call("createEmptyMovieClip").Set(5);
    a.Reg(5).S("_x").Int(-36).Op({K::kSetMember});
    a.Reg(5).S("_y").Int(21).Op({K::kSetMember});
    for (const char *axis : {"_xscale", "_yscale"})
      a.Reg(5).S(axis).Int(11).Op({K::kSetMember});
    a.S("artAssets/rinkside/broadcast.swf").Int(1).Reg(5).CallPop("loadMovie");
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}

// The two Classic movies use aligned absolute string pointers in the
// inserted actions. Keep every edit inside the original instruction range.
struct ScoreActions : Asm {
  explicit ScoreActions(size_t at) : Asm(at), start(at) {}
  size_t start;

  void Push(uint32_t offset) {
    (*this)({0xa1});
    Align();
    (*this)({uint8_t(offset >> 24), uint8_t(offset >> 16),
             uint8_t(offset >> 8), uint8_t(offset)});
  }
  void Member(uint32_t key) {
    Push(key);
    (*this)({K::kGetMember});
  }
  void WriteTo(Bytes &data, size_t end) {
    const auto resume = Label();
    Branch(K::kJump, resume);
    BindAt(resume, end - start);
    const auto patch = Finish(end - start);
    std::copy(patch.begin(), patch.end(), data.begin() + start);
  }
};

// Both clocks already split MESSAGE on " - " and require at least three
// fields. "ANA Goal - A. NAME - PP:  B. HELPER - 3:07" has four. Rejoin the
// middle pair before splitting at ':' and put the time back in parts[2].
// Keep the existing team checks, unassisted fallback, and text fitting.
void GoalMessage(Bytes &data, size_t start, size_t end, uint32_t clip,
                 uint32_t players) {
  ScoreActions a(start);
  a.Push(clip);
  a({0x1c, K::kDup, K::kDup}); // clip for the two assignments and parts
  a.Member(0x1d70c); // parts
  a.Store(0); // scratch in both functions, before update's category switch
  a.Push(0x1d728); // prefix
  a({0xb9, 0, 0x59, K::kGetMember, K::kSetMember}); // parts[0]
  a.Push(players);
  a.Push(0x1d3b0); // ":"
  a({0x5a, 0xb9, 0, 0x5a, K::kGetMember}); // one argument, parts[1]
  const auto split = a.Label();
  a({0xb9, 0});
  a.Member(0x1d3bc); // length
  a({0xb5, 4, K::kEquals, K::kNot});
  a.Branch(K::kIf, split);
  a.Push(0x1d714); // " - "
  a({K::kAdd, 0xb9, 0, 0xb5, 2, K::kGetMember, K::kAdd});
  a({0xb9, 0, 0xb5, 2, 0xb9, 0, 0xb5, 3, K::kGetMember, K::kSetMember});
  a.Bind(split);
  a.Push(0x1d3b4); // split
  a({K::kCallMethod, K::kSetMember});
  a.WriteTo(data, end);
}

// Check at the end of update, after the rundown animation starts and
// before measuring the visible panels for the attack fade. This also clears
// a line when switching views and preserves the schedule for faceoff stats.
void StartingLines(Bytes &data) {
  ScoreActions a(0x2d4b0);
  auto score = [&] { a.Push(0x1bb50); a({0x1c}); }; // rs
  auto rail = [&](uint32_t key) { a({0xb9, 0}); a.Member(key); };
  constexpr uint32_t line = 0x181d4, visible = 0x1cf30;
  score();
  a.Member(0x1af94); // rail
  a.Store(0);
  const auto measure = a.Label();
  rail(line);
  a.Member(visible);
  a({K::kNot});
  a.Branch(K::kIf, measure);

  // Reuse the movie's aligned Number(ION_Settings.GetCurrentSettingValue(
  // VISUAL, CAMERA_SETTING)) expression. These are menu indices, not camera IDs.
  a.Raw(std::span<const uint8_t>(data).subspan(0x2d668, 0x2d6ae - 0x2d668));
  a.Store(3);
  for (uint8_t camera : {4, 5}) { // Broadcast, True Broadcast
    a({0xb9, 3, 0xb5, camera, K::kEquals});
    a.Branch(K::kIf, measure);
  }
  rail(line);
  a.Push(visible);
  a({K::kFalse, K::kSetMember});

  // The same five tests as the original rs.extended assignment, with
  // the panel duplicated on the stack to make room for the camera check.
  a.Bind(measure);
  score();
  a.Push(0x1d838); // extended
  constexpr uint32_t stat = 0x1b89c;
  for (uint32_t key : {line, 0x198d8u, 0x1a030u, 0x1a240u, stat}) {
    if (key == stat) {
      score();
      a.Member(stat);
    } else {
      rail(key); // line, info, goal, record
    }
    a({K::kDup});
    a.Member(visible);
    a({0x4d}); // StackSwap
    a.Member(0x1d1c8); // _alpha
    a({K::kToNumber, 0xb5, 2, K::kGreater, 0x10}); // visible && alpha > 2
    if (key != line)
      a({0x11}); // Or
  }
  a({K::kSetMember});
  a.WriteTo(data, 0x2d61a);
}

void Strength(Bytes &data) {
  // 5On3PP and 4On3PP use hyphens. Fold case once, reusing the two
  // lowercase literals for these spellings. The heading reads raw PP_TEXT.
  std::memcpy(data.data() + 0x1d46c, "5-ON-3", 6);
  std::memcpy(data.data() + 0x1d474, "4-ON-3", 6);
  ScoreActions a(0x2272e);
  a({0x59, 0xb9, 2}); // zero arguments, oData
  a.Member(0x1d454); // PP_TEXT
  a.Push(0x1d28c); // toUpperCase
  a({K::kCallMethod});
  a.Store(0);
  for (unsigned key : {0x1d45c, 0x1d464, 0x1d46c, 0x1d474}) {
    a({0xb9, 0});
    a.Push(key);
    a({K::kEquals});
    if (key != 0x1d45c)
      a({0x11}); // Or
  }
  const auto normal = a.Label();
  a({K::kNot});
  a.Branch(K::kIf, normal);
  a.BindAt(normal, 0x229de - a.start);
  a.WriteTo(data, 0x22780);
}

// Replace only the colour assignments inside the away/home branches. Keep
// the game's PP_TEAM selection, strength overrides, timer and shot counters.
void PowerPlayTeam(Bytes &data, size_t start, size_t end, uint32_t team) {
  ScoreActions a(start);
  auto score = [&] { a.Push(0x1bb50); a({0x1c}); }; // rs
  auto heading = [&] {
    score();
    a.Member(0x18d68); // power
    a.Member(0x18ba4); // top
    a.Member(0x181d4); // line
    a.Push(0x1d17c);   // text
  };
  // rs.power.top.line.text = rs.{aCode,hCode}.line.text + "   " + old heading
  heading();
  score();
  a.Member(team);
  a.Member(0x181d4);
  a.Member(0x1d17c);
  a.Push(0x116b4);
  a({K::kAdd});
  heading();
  a({K::kGetMember, K::kAdd, K::kSetMember});
  a.WriteTo(data, end);
}

void PowerPlay(Movie &movie) {
  auto &data = movie.data;
  constexpr int width = 144;
  // The two rail animation endpoints must match the panel, including on
  // exit. The collapsed position (246) is the end of the team scores.
  for (unsigned p : {0x216f0, 0x223c1})
    Store(data, p + 1, 246 + width);
  Store(data, 0x223f3, 0xc81035); // common header colour
  Store(data, 0x224fc, 0x11668); // PP -> POWER PLAY
  PowerPlayTeam(data, 0x229fc, 0x22ada, 0x18560);
  PowerPlayTeam(data, 0x22ba0, 0x22c8a, 0x18830);

  // Each text-fit block resets the field's origin and width. Widen all
  // three title cases (normal, special strength, neutral) and the countdown.
  for (unsigned p : {0x22554, 0x22804, 0x22dd4, 0x272c0}) {
    Store(data, p + 1, uint32_t(2 - width / 2));
    Store(data, p + 7, width - 12);
    Store(data, p + 0x61, (width - 12) * 100);
    Store(data, p + 0xb5, uint32_t(2 - width / 2));
  }
  auto number = [&](unsigned p, float v) { Store(data, p, std::bit_cast<uint32_t>(v)); };
  auto field = [&](unsigned id, float size) {
    auto p = movie.character(id);
    number(p + 24, width - 2);
    number(p + 28, size * 1.32f + 2);
    number(p + 44, size);
  };
  field(259, 16);
  field(261, 30);
  movie.visit([&](unsigned clip, unsigned p, unsigned child, std::string_view name) {
    if (clip == 258 && child == 5) {
      // The fill and backing both use a 2 x 2 solid quad.
      number(p + 16, width / 2);
      number(p + 28, 14);
    } else if (clip == 263 && child == 5) {
      number(p + 16, width / 2);
      Store(data, p + 44, 0x161619);
    } else if (clip == 263 && (name == "top" || name == "timer")) {
      number(p + 32, width / 2);
      number(p + 36, name == "top" ? 14.f : 49.f);
    } else if (clip == 260 || clip == 262) {
      number(p + 32, 2 - width / 2);
      number(p + 36, clip == 260 ? -9.6f : -18.f);
    }
  });
}

// Keep the native recap's own fade, text, and position animation running
// behind the wipe. A sibling checks visibility even when the card is hidden.
// The watcher leaves with its movie, including when a replay is skipped.
Bytes WithCaptionGate(const Bytes &original, const char *clip) {
  AptFile file(original);
  auto at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 5, [&] {
    a.Int(16004).S("rsWipeGate").Int(2).Reg(3).Call("createEmptyMovieClip").Set(4);
    if (std::string_view(clip) == "rsReplay") {
      a.Reg(4).S("threes");
      a.S("RS3:hud mode").Op({0x26});
      CoopAllowed(a);
      a.S("yes").Op({K::kEquals, K::kSetMember});
    }
    a.Reg(4).S("onEnterFrame");
    auto tick = a.Begin({}, 5);
    auto done = a.Label();
    a.Reg(1).Mem("_parent").Mem("cOverlay").Mem(clip).Set(3);
    a.Reg(3).Op({K::kNot});
    a.Branch(K::kIf, done);
    if (std::string_view(clip) == "rsReplay") {
      const auto normal = a.Label();
      a.Reg(1).Mem("threes").Op({K::kNot});
      a.Branch(K::kIf, normal);
      a.Reg(3).S("_visible").Op({K::kFalse, K::kSetMember});
      a.Branch(K::kJump, done);
      a.Bind(normal);
    }
    if (std::string_view(clip) == "rsRecap") {
      // ShowOverlay populates both lines before fading in. The clip retains
      // their text after HideOverlay, so only report it while animated in.
      auto inactive = a.Label();
      auto reported = a.Label();
      a.Reg(3).Mem("_alpha").Int(0).Op({K::kGreater, K::kNot});
      a.Branch(K::kIf, inactive);
      a.Reg(1).S("hadRecap").Op({K::kTrue, K::kSetMember});
      a.S("RSgrid:recap ").Reg(3).Mem("heading").Mem("line").Mem("text")
          .Op({K::kAdd}).S("|").Op({K::kAdd})
          .Reg(3).Mem("copy").Mem("line").Mem("text").Op({K::kAdd, 0x26});
      a.Branch(K::kJump, reported);
      a.Bind(inactive);
      a.Reg(1).Mem("hadRecap").Op({K::kNot});
      a.Branch(K::kIf, reported);
      a.Reg(1).S("hadRecap").Op({K::kFalse, K::kSetMember});
      a.S("RSgrid:recap ").Op({0x26});
      a.Bind(reported);
    }
    a.S("RSgrid:?wipe").Op({0x26});
    CoopAllowed(a);
    a.Set(4);
    a.Reg(1).Mem("wasWiping").Op({K::kNot, K::kNot}).Reg(4).Op({K::kEquals});
    a.Branch(K::kIf, done);
    a.Reg(1).S("wasWiping").Reg(4).Op({K::kSetMember});
    a.Reg(3).S("_visible").Reg(4).Op({K::kNot, K::kSetMember});
    a.Bind(done);
    a.End(tick);
    a.Op({K::kSetMember});
  });
  return FinishScript(file, at, a);
}

// Patch only the known combined roster movies, before changing any artwork.
bool Scorebug(Movie &movie, bool shootout, bool themed) {
  auto &data = movie.data;
  uint32_t revision = 2166136261u;
  for (uint8_t byte : data)
    revision = (revision ^ byte) * 16777619u;
  if (shootout ? (data.size() != 102892 || revision != 0xb41773af)
               : (data.size() != 213940 || revision != 0x243e8685)) {
    REXLOG_WARN("[broadcast] unfamiliar scorebug, retaining its scripts");
    return false;
  }
  if (shootout) {
    // updateScore: use the full rsSO board for PWHL as well. Its existing
    // AnimateIn, updateLineup and message handlers all follow this flag.
    ScoreActions a(0x11d4c);
    a({K::kTrue});
    a.WriteTo(data, 0x11dc1); // rsSO.classic = true
  } else {
    GoalMessage(data, 0x275d0, 0x27656, 0x1bb50, 0x1d738); // rs.scoring
    GoalMessage(data, 0x31054, 0x310da, 0x10030, 0x116e0); // pw.players
    Strength(data);
    StartingLines(data);
    if (themed)
      PowerPlay(movie);
  }
  return true;
}

struct Panel {
  unsigned id;
  const char *clip;
  unsigned logo = 0;
};
constexpr Panel panels[] = {
    {0, "rs"}, {1, "rsArena", 173}, {23, "rsRecap", 39}, {24, "rsReplay", 80},
    {26, "rsCall"}, {27, "rsSO"}, {32, "rsCall"}, {33, "rsBreak", 79}, {34, "rsCall"},
    {2, "rsCard"}, {64, "rsPair"}};

Bytes Style(const Bytes &original, const Panel &panel, bool themed) {
  auto entries = Parse(original);
  Movie movie(entries);
  const auto id = panel.id;
  const bool score = id == 0 || id == 27;
  unsigned parent = 0;
  movie.visit([&](unsigned, unsigned, unsigned child, std::string_view name) {
    if (name == panel.clip)
      parent = child;
  });
  if (!parent)
    return {}; // Stock and older roster packs have no Classic clips.
  auto &d = movie.data;
  const bool patched = score && Scorebug(movie, id == 27, themed);
  if (!themed) {
    if (!patched)
      return {};
    native_menu::Find(entries, "0").bytes = std::move(d);
    return Repack(original, entries);
  }
  if (std::string_view(panel.clip) == "rsCall") {
    if (parent != 58)
      throw std::runtime_error("unknown call layout");
    Calls(entries, movie, id == 26);
  }
  if (panel.logo)
    Logo(entries, panel.logo, id == 23);
  movie.visit([&](unsigned clip, unsigned p, unsigned, std::string_view name) {
    // Keep the fields alive for stat updates. The second text pass is
    // offset by less than half a pixel and smears the real glyph edges.
    if (name.ends_with("InkPass")) {
      Store(d, p + 40, 0x00ffffff);
      return;
    }
    if (clip != parent && !(id == 1 && clip == 174) &&
        !(id == 0 && clip == 343))
      return;
    if (Word(d, p + 40) != 0xff000000)
      return;
    switch (Word(d, p + 44)) {
    case 0x00c4f1:
      Store(d, p + 44, 0xd41639);
      break;
    case 0x021932:
    case 0x25292d:
      Store(d, p + 44, 0x161619);
      break;
    }
  });
  native_menu::Find(entries, "0").bytes = std::move(movie.data);
  auto result = Repack(original, entries);
  if (id == 2 || id == 23 || id == 24 || id == 33 || id == 64)
    return WithCaptionGate(result, panel.clip);
  return score ? WithScoreMark(result, id == 27) : result;
}

bool Prepare(const std::filesystem::path &root,
             const std::filesystem::path &cache) {
  const bool themed = native_menu::Enabled();
  bool complete = true;
  if (themed) {
    try {
      Write(cache / "fe/ion/artassets/rinkside/broadcast.big",
            LogoMovie(Source(root, "fe/ion/artassets/teamlogos/t0.big"),
                      kWhiteEmblem));
    } catch (const std::exception &e) {
      REXLOG_WARN("[broadcast] badge unavailable: {}", e.what());
      complete = false;
    }
  }
  for (const auto &panel : panels) {
    if (!themed && panel.id != 0 && panel.id != 27)
      continue;
    const auto path =
        "fe/ion/game/overlays/overlay_" + std::to_string(panel.id) + ".big";
    if (nhl::mods::Provides(path))
      continue;
    try {
      const auto output = cache / path;
      // The logo pass has cleared EA roundels already. Always start the
      // stand-alone call banners and stat cards from the current roster pack.
      const bool standalone = std::string_view(panel.clip) == "rsCall" ||
                              panel.id == 2 || panel.id == 64;
      auto result =
          Style(!standalone && std::filesystem::exists(output) ? Read(output)
                                                         : Source(root, path),
                panel, themed);
      if (!result.empty())
        Write(output, result);
      else if (standalone)
        std::filesystem::remove(output);
    } catch (const std::exception &e) {
      REXLOG_WARN("[broadcast] {} unchanged: {}", path, e.what());
      complete = false;
    }
  }
  return complete;
}
} // namespace broadcast
