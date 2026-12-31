// A sibling of cOverlay in the game's own overlay_0 movie. The clock
// serializer and online score reader keep receiving native score updates.
Bytes WithThreesHud(const Bytes& original) {
  AptFile file(original);
  const size_t at = file.Aligned();
  Script a(file, at);
  constexpr uint8_t multiply = 0x0C, logicalAnd = 0x10;
  auto read = [&](const char* field) {
    a.S(std::string("RS3:hud ") + field).Op({0x26});
    CoopAllowed(a);
  };
  auto image = [&](int owner, const std::string& id, const std::string& art, int depth, int x, int y, int width,
                   int height = 0) {
    a.S("artAssets/rs3" + art + ".swf");
    ThreesImage(a, owner, id.c_str(), depth, x, y, width, height);
  };
  auto group = [&](int parent, const char* id, int depth, int reg) {
    a.Int(depth).S(id).Int(2).Reg(parent).CallAny("createEmptyMovieClip").Set(reg);
  };
  RunOnce(a, true, 15, [&] {
    auto done = a.Label();
    read("mode");
    a.S("yes").Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    group(3, "rsThree", 16100, 4);
    group(4, "board", 1, 5);
    image(5, "bar", "bar", 1, 98, 32, 90, 21);
    read("money");
    a.S("yes").Op({K::kEquals}).Set(9);
    a.Reg(5).S("money").Reg(9).Op({K::kSetMember});
    read("target");
    a.Set(6);
    auto periods = a.Label(), tray = a.Label();
    a.Reg(6).S("").Op({K::kEquals});
    a.Branch(K::kIf, periods);
    image(5, "rule", "rule", 2, 104, 83, 85, 12);
    LobbyField(a, 5, "target", 3, 146, 87, 171, 16, 0xffffff, " ");
    a.Reg(5).Mem("target").S("text").Reg(6).Op({K::kSetMember});
    image(5, "tray", "tray", 4, 142, 113, 55, 12);
    a.Int(113).Set(7);
    a.Branch(K::kJump, tray);
    a.Bind(periods);
    image(5, "tray", "tray", 4, 142, 84, 55, 12);
    a.Int(84).Set(7);
    for (int i = 0; i < 3; ++i) {
      const auto n = std::to_string(i);
      image(5, "off" + n, "off", 5 + i, 195 + 13 * i, 33, 4);
      image(5, "on" + n, "on", 8 + i, 195 + 13 * i, 33, 4);
    }
    LobbyField(a, 5, "ot", 11, 203, 32, 39, 12, 0x76faff, "OT");
    a.Bind(tray);
    LobbyField(a, 5, "clock", 12, 189, 48, 81, 19, 0xffffff, "00:00");
    a.Reg(5).Mem("tray").S("_visible").Reg(5).Mem("money").Op({K::kSetMember});
    const auto noQueue = a.Label();
    a.Reg(5).Mem("money").Op({K::kNot});
    a.Branch(K::kIf, noQueue);
    for (int i = 0; i < 4; ++i) {
      const int x = std::array{155, 196, 223, 250}[i];
      image(5, "puck" + std::to_string(i), "p1", 13 + i, x, 0, i ? 8 : 12);
      a.Reg(12).S("_y").Reg(7).Int(i ? 5 : 0).Op({K::kAdd, K::kSetMember});
      if (i) a.Reg(12).S("_alpha").Int(67).Op({K::kSetMember});
    }
    a.Bind(noQueue);
    for (int side : {1, 0}) {
      const std::string team = side ? "away" : "home";
      const int x = side ? 49 : 293, d = 20 + side * 6;
      a.Int(side).Int(1).Reg(2).Mem("ION_GameSetup").CallAny("GetTeam").Set(8);
      for (auto attr : {"ASSET_ID", "TEAM_COLOUR"}) a.Reg(2).Mem("Team").Mem("eAttribute").Mem(attr);
      a.Int(2).Op({K::kInitArray}).Reg(8).Int(2).Reg(2).Mem("ION_Team").CallAny("GetAttributes").Set(9);
      image(5, team + "base", team + "base", d, x, 28, 33, 29);
      a.Reg(12).Int(1).S("Color").Op({K::kNewObject}).Set(10);
      a.Reg(9).Mem("TEAM_COLOUR").Op({K::kToNumber}).Int(1).Reg(10).CallAnyPop("setRGB");
      image(5, team + "rim", team + "rim", d + 1, x, 28, 33, 29);
      a.S("artAssets/teamLogos/t").Reg(9).Mem("ASSET_ID").Op({K::kAdd}).S(".swf").Op({K::kAdd});
      ThreesImage(a, 5, team.c_str(), d + 2, x + (side ? 3 : -8), 9, 36);
      for (int j : {0, 1}) image(5, team + std::to_string(j), "num0", d + 3 + j, 0, 41, 6, 12);
    }
    group(4, "goal", 4, 6);
    image(6, "dash", "big10", 1, -68, -40, 53, 31);
    for (int i = 0; i < 4; ++i)
      image(6, std::string(i < 2 ? "away" : "home") + std::to_string(i % 2), "big0", 2 + i, 0, -273, 111, 213);
    a.Reg(6).S("_visible").Op({K::kFalse, K::kSetMember});
    a.Reg(6).S("_x").Int(640).Op({K::kSetMember});
    a.Reg(6).S("_y").Int(360).Op({K::kSetMember});

    // onEnterFrame ends with the movie. Keep the stock panel transparent
    // across its animation, including when the game unhides it after a replay.
    a.Reg(4).S("onEnterFrame");
    const auto fn = a.Begin({}, 12);
    a.Reg(1).Mem("_parent").Mem("cOverlay").S("_alpha").Int(0).Op({K::kSetMember});
    read("state");
    a.Set(3);
    a.S("|").Int(1).Reg(3).CallAny("split").Set(3);
    auto field = [&](int i) { a.Reg(3).Int(i).Op({K::kGetMember}); };
    auto number = [&](int i) {
      field(i);
      a.Op({K::kToNumber});
    };
    auto setNumber = [&](int owner, const char* key, int i) {
      a.Reg(owner).S(key);
      number(i);
      a.Op({K::kSetMember});
    };
    // Only load a new texture when its value changes.
    auto change = [&](const std::string& prefix) {
      auto same = a.Label();
      a.Reg(8).Mem("rsValue").Reg(9).Op({K::kEquals});
      a.Branch(K::kIf, same);
      a.Reg(8).S("rsValue").Reg(9).Op({K::kSetMember});
      a.S("artAssets/rs3" + prefix).Reg(9).Op({K::kAdd}).S(".swf").Op({K::kAdd}).Int(1).Reg(8).CallAnyPop("loadMovie");
      a.Bind(same);
    };
    // Centre scores on the bar and align the large ones against the dash.
    auto digits = [&](int owner, int index, const std::string& side, const char* style, int x, int stride, int offset) {
      field(index);
      a.Set(6);
      a.Reg(6).Mem("length").Set(7);
      for (int j : {0, 1}) {
        auto skip = a.Label();
        a.Reg(owner).Mem(side + std::to_string(j)).Set(8);
        a.Reg(8).S("_visible").Reg(7).Int(j).Op({K::kGreater, K::kSetMember});
        a.Reg(7).Int(j).Op({K::kGreater, K::kNot});
        a.Branch(K::kIf, skip);
        a.Reg(8).S("_x").Int(x + j * stride);
        if (offset) a.Reg(7).Int(offset).Op({multiply, K::kAdd});
        a.Op({K::kSetMember});
        a.Int(j).Int(1).Reg(6).CallAny("charAt").Set(9);
        change(style);
        a.Bind(skip);
      }
    };
    a.Reg(1).Mem("board").Set(4);
    setNumber(4, "_visible", 0);
    // Update the hidden numbers and next puck during the celebration so
    // asynchronous loads finish before the board returns.
    a.Reg(4).Mem("clock").S("text");
    field(3);
    a.Op({K::kSetMember});
    digits(4, 1, "away", "num", 170, 16, -8);
    digits(4, 2, "home", "num", 256, 16, -8);
    number(4);
    a.Set(6);
    auto noDots = a.Label();
    a.Reg(6).Op({K::kNot});
    a.Branch(K::kIf, noDots);
    for (int i = 0; i < 3; ++i) {
      a.Reg(4).Mem("on" + std::to_string(i)).S("_visible").Reg(6).Int(i).Op({K::kGreater});
      a.Reg(6).Int(4).Op({K::kLess, logicalAnd, K::kSetMember});
      a.Reg(4).Mem("off" + std::to_string(i)).S("_visible").Reg(6).Int(4).Op({K::kLess, K::kSetMember});
    }
    a.Reg(4).Mem("ot").S("_visible").Reg(6).Int(3).Op({K::kGreater, K::kSetMember});
    a.Bind(noDots);
    const auto noPucks = a.Label();
    a.Reg(4).Mem("money").Op({K::kNot});
    a.Branch(K::kIf, noPucks);
    for (int i = 0; i < 4; ++i) {
      a.Reg(4).Mem("puck" + std::to_string(i)).Set(8);
      field(5 + i);
      a.Set(9);
      change("p");
    }
    a.Bind(noPucks);
    a.Reg(1).Mem("goal").Set(5);
    a.Reg(5).S("_visible");
    number(9);
    a.Int(0).Op({K::kGreater, K::kSetMember});
    const auto end = a.Label();
    number(9);
    a.Op({K::kNot});
    a.Branch(K::kIf, end);
    setNumber(5, "_xscale", 9);
    setNumber(5, "_yscale", 9);
    setNumber(5, "_alpha", 12);
    digits(5, 10, "away", "big", -75, 270, -270);
    digits(5, 11, "home", "big", 61, 270, 0);
    a.Bind(end);
    a.End(fn);
    a.Op({K::kSetMember});
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}
