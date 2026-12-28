// HUT My Collection: a Logos and a Jerseys tab beside Arenas (documentation/servers/zamboni-hut.md, "Gear tabs").
// Included by shared/frontend/branding_assets.cpp after online/client/spectating/spectate_ui_assets.inc, whose AptFile and
// Script it uses.
//
// The screen is timeline code: functions and variables of the movie, called by name. Each tab is a category of our own,
// opened as the stock Arenas category with another card search: the paging, the card options and Activate Card are the
// Arenas tab's. The category ids are the search types too (_global.MyClub.eSearchType).

constexpr int kGearLogos = 101, kGearJerseys = 102;
constexpr const char *kLogosText = "Badge", *kJerseysText = "FUT_UC_KITS", *kArenaText = "Arena";  // the game's own texts

// name = function (params) { body };   kept as `saved` first
template <class Body>
void WrapTimeline(Script &a, const char *name, const char *saved, std::initializer_list<const char *> params, unsigned registers,
                  Body body) {
  a.S(saved).Var(name).Op({K::kSetVariable});
  a.S(name);
  const size_t f = a.Begin(params, registers);
  body();
  a.End(f);
  a.Op({K::kSetVariable});
}

//   rsGear = 0;   // the open tab: 0 none of ours, else its category
//   initData: after it, mCategories.push({CATEGORY_ID: 101, NAME: "Badge"}, {CATEGORY_ID: 102, NAME: "FUT_UC_KITS"})
//   _storeStatistics: without our two (the game has no statistics of them)
//   _updateStatistics: on the category list, ours show their title
//   _getCategoryName: the open tab's title is ours
//   _requestCardSearch: Arenas' search becomes the open tab's
//   localEventHandler: A on one of ours opens it as Arenas
Bytes WithGearCollection(const Bytes &original) {
  AptFile file(original);
  Require(file, {"initData", "mCategories", "_storeStatistics", "_updateStatistics", "_getCategoryName", "_requestCardSearch",
                 "localEventHandler", "_getSelectedCardIndex", "m_leagueIDs", "mcCollectionDock", "mcStats", "STADIUMS_CATEGORY",
                 "SEARCH_TYPE_STADIUM"},
          "collection screen");
  const size_t at = file.Aligned();
  Script a(file, at);
  const auto category = [&](unsigned index) {  // mCategories[index]
    a.Var("mCategories").Reg(index).Op({K::kGetMember});
  };
  const auto on_summary = [&] {
    a.Int(0).Var("mcCollectionDock").CallAny("getCurrentLevel");
    a.Reg(2).Mem("MyClub").Mem("eSections").Mem("SECTION_SUMMARY").Op({K::kEquals});
  };
  a.S(kMarker).Op({K::kPop});
  a.S("rsGear").Int(0).Op({K::kSetVariable});

  WrapTimeline(a, "initData", "rsInit0", {"collection"}, 4, [&] {
    a.Reg(3).Int(1).CallFn("rsInit0").Op({K::kPop});
    for (const auto &[id, name] : {std::pair{kGearLogos, kLogosText}, std::pair{kGearJerseys, kJerseysText}}) {
      a.S("CATEGORY_ID").Int(id).S("NAME").S(name).Int(2).Op({K::kInitObject});
      a.Int(1).Var("mCategories").CallAnyPop("push");
    }
  });

  WrapTimeline(a, "_storeStatistics", "rsStore0", {"level"}, 6, [&] {
    a.Int(0).Var("mCategories").CallAny("pop").Set(4);
    a.Int(0).Var("mCategories").CallAny("pop").Set(5);
    a.Reg(3).Int(1).CallFn("rsStore0").Op({K::kPop});
    a.Reg(5).Int(1).Var("mCategories").CallAnyPop("push");
    a.Reg(4).Int(1).Var("mCategories").CallAnyPop("push");
  });

  WrapTimeline(a, "_updateStatistics", "rsStats0", {}, 5, [&] {
    const unsigned out = a.Label();
    a.Int(0).CallFn("rsStats0").Op({K::kPop});
    on_summary();
    a.Op({K::kNot});
    a.Branch(K::kIf, out);
    a.Var("mStatsSelection").Var("m_leagueIDs").Mem("length").Op({0x0B}).Set(3);  // Subtract
    a.Reg(3).Int(0).Op({K::kLess});
    a.Branch(K::kIf, out);
    category(3);
    a.Mem("CATEGORY_ID").Int(100).Op({K::kGreater, K::kNot});
    a.Branch(K::kIf, out);
    a.S("TITLE");
    category(3);
    a.Mem("NAME").Int(1).Reg(2).CallAny("ltxt");
    for (const char *list : {"LEFT_DESCRIPTIONS", "LEFT_DATA", "RIGHT_DESCRIPTIONS", "RIGHT_DATA"})
      a.S(list).S("").Int(1).Op({K::kInitArray});
    a.Int(5).Op({K::kInitObject}).Int(1).Var("mcStats").CallAnyPop("showOverallStats");
    a.Bind(out);
  });

  WrapTimeline(a, "_getCategoryName", "rsName0", {"id"}, 4, [&] {
    const unsigned stock = a.Label(), jerseys = a.Label();
    a.Var("rsGear").Op({K::kNot});
    a.Branch(K::kIf, stock);
    a.Var("rsGear").Int(kGearJerseys).Op({K::kEquals});
    a.Branch(K::kIf, jerseys);
    a.S(kLogosText).Op({K::kReturn});
    a.Bind(jerseys);
    a.S(kJerseysText).Op({K::kReturn});
    a.Bind(stock);
    a.Reg(3).Int(1).CallFn("rsName0").Op({K::kReturn});
  });

  WrapTimeline(a, "_requestCardSearch", "rsSearch0", {"query"}, 4, [&] {
    const unsigned stock = a.Label();
    a.Var("rsGear").Op({K::kNot});
    a.Branch(K::kIf, stock);
    a.Reg(3).S("SEARCH_TYPE").Var("rsGear").Op({K::kSetMember});
    a.Bind(stock);
    a.Reg(3).Int(1).CallFn("rsSearch0").Op({K::kPop});
  });

  WrapTimeline(a, "localEventHandler", "rsKey0", {"keyCode", "controllerId"}, 6, [&] {
    const unsigned stock = a.Label();
    on_summary();
    a.Op({K::kNot});
    a.Branch(K::kIf, stock);
    a.S("rsGear").Int(0).Op({K::kSetVariable});
    a.Reg(3).Reg(2).Mem("INPUTCODE").Mem("ADVANCE").Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, stock);
    a.Int(0).CallFn("_getSelectedCardIndex").Var("m_leagueIDs").Mem("length").Op({0x0B}).Set(5);
    a.Reg(5).Int(0).Op({K::kLess});
    a.Branch(K::kIf, stock);
    category(5);
    a.Mem("CATEGORY_ID").Int(100).Op({K::kGreater, K::kNot});
    a.Branch(K::kIf, stock);
    a.S("rsGear");
    category(5);
    a.Mem("CATEGORY_ID").Op({K::kSetVariable});
    category(5);
    a.S("CATEGORY_ID").Reg(2).Mem("MyClub").Mem("eCategory").Mem("STADIUMS_CATEGORY").Op({K::kSetMember});
    a.Reg(4).Reg(3).Int(2).CallFn("rsKey0").Op({K::kPop});
    category(5);
    a.S("CATEGORY_ID").Var("rsGear").Op({K::kSetMember});
    a.Op({K::kUndefined, K::kReturn});
    a.Bind(stock);
    a.Reg(4).Reg(3).Int(2).CallFn("rsKey0").Op({K::kReturn});
  });
  // Frame 0, where the functions are: initGUI_2 (frame 3) calls initData.
  file.AddAction(0, at, a.Build());
  return file.Finish();
}

// A tab's cover, fe/ion/artassets/cards/myclubsfacecards/myclubsfacecards_<category>.big: the Trophies cover with our emblem
// (its dark backing hides the cup). The screen waits for every cover: a tab without one hangs My Collection.
Bytes GearCover(const Bytes &trophies, unsigned resource) {
  const Art art(resource);
  auto entries = Parse(trophies);
  auto entry = std::find_if(entries.begin(), entries.end(), [](const Entry &e) { return e.name == "2" && !e.marker; });
  if (entry == entries.end()) throw std::runtime_error("HUT cover texture missing");
  Bytes texture = Unpack(entry->bytes);
  const Layout layout = Describe(texture);
  if (layout.w != 256 || layout.h != 256 || layout.mips) throw std::runtime_error("unexpected HUT cover texture");
  Image img = Decode(texture, layout);
  constexpr unsigned x = 16, y = 28, w = 128, h = 176;
  Over(img, art.Draw(w, h, false), x, y);
  Encode(texture, layout, img, x, y, x + w, y + h);
  entry->bytes = std::move(texture);
  return Repack(trophies, entries);
}
void WriteGearCovers(const std::filesystem::path &root, const std::filesystem::path &cache) {
#ifndef __APPLE__
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE) throw std::runtime_error("COM unavailable");
#endif
  const std::filesystem::path folder = "fe/ion/artassets/cards/myclubsfacecards";
  const Bytes trophies = Source(root, folder / "myclubsfacecards_16.big");
  for (const auto &[id, resource] : {std::pair{kGearLogos, 10245u}, std::pair{kGearJerseys, 10246u}})
    Write(cache / folder / ("myclubsfacecards_" + std::to_string(id) + ".big"), GearCover(trophies, resource));
}
