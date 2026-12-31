// HUT My Team: Home Jersey, Away Jersey, Logos and Arena after Head Coach, each showing what the club wears and changing it, and Equip Best
// Team in Line Assistant's place (documentation/servers/zamboni-hut.md, "Gear tabs" and "Equip Best Team"). Included by
// shared/frontend/branding_assets.cpp after hut_collection_assets.inc.
//
// The screen's pages are "roster type|lineup id" values. Ours use Head Coach's layout, one big card (the lines' small slots
// only draw player cards), with lineup ids of our own. What the club wears is asked of the server each time (the search for
// active cards), and the picker is the head coach's.

// Our pages; rsGear is the open one's place here, from 1.
constexpr struct {
  const char *id, *title, *kind, *search;
} kGearPages[] = {{"g1", "RS_HUT_HOME_JERSEY", "KIT_HOME", "SEARCH_TYPE_KIT"},
                  {"g2", "RS_HUT_AWAY_JERSEY", "KIT_AWAY", "SEARCH_TYPE_KIT"},
                  {"g3", kLogosText, "BADGE", "SEARCH_TYPE_BADGE"},
                  {"g4", kArenaText, "STADIUM", "SEARCH_TYPE_STADIUM"}};
constexpr int kGearPageCount = int(std::size(kGearPages));
constexpr int kEquipBestSearch = 900;                   // the server's hut/best.rs EQUIP_BEST

template <class Body>
void Method(Script &a, const char *name, std::initializer_list<const char *> params, unsigned registers, Body body) {  // r3: the prototype
  a.Reg(3).S(name);
  const size_t f = a.Begin(params, registers);
  body();
  a.End(f);
  a.Op({K::kSetMember});
}
void KeepMethod(Script &a, const char *name, const char *saved) {
  a.Reg(3).S(saved).Reg(3).Mem(name).Op({K::kSetMember});
}
void ThisDelegate(Script &a, const char *method) {  // cafe.utility.Delegate.Create(this, this.method)
  a.Reg(1).Mem(method).Reg(1).Int(2).Var("cafe").Mem("utility").Mem("Delegate").CallAny("Create");
}
void OnEvent(Script &a, const char *event, const char *method) {  // _global._setupCallback(event, this.method)
  ThisDelegate(a, method);
  a.S(event).Int(2).Reg(2).CallAnyPop("_setupCallback");
}
// ION_MyClub.SearchForCollectedCards({COLLECTION_ID, SEARCH_TYPE: what type() pushes, STATE: state}); done / failed after.
template <class Type> void SearchCollection(Script &a, Type type, int state, const char *done, const char *failed) {
  OnEvent(a, "EVENT_CARDS_STICKER_BOOK_SEARCH_SUCCESS", done);
  OnEvent(a, "EVENT_CARDS_STICKER_BOOK_SEARCH_FAILURE", failed);
  a.S("COLLECTION_ID").Reg(2).Mem("MyClub").Mem("eCollectionType").Mem("COLLECTIONS_FUT2");
  a.S("SEARCH_TYPE");
  type();
  if (state) a.S("STATE").Int(state);
  a.Int(state ? 3 : 2).Op({K::kInitObject}).Int(1).Reg(2).Mem("ION_MyClub").CallAnyPop("SearchForCollectedCards");
}
void LoadSquad(Script &a, const char *done, const char *failed) {
  OnEvent(a, "EVENT_SQUAD_LOAD_SUCCESS", done);
  OnEvent(a, "EVENT_SQUAD_LOAD_FAILURE", failed);
  a.S("EVENT_SQUAD_LOAD_FAILURE").S("EVENT_SQUAD_LOAD_SUCCESS").Int(2).Reg(2).Mem("FUT_SquadManagement").CallAnyPop("LoadActiveSquad");
}
// for (i = 0; i < list.length; i++) { card = list[i]; body }: the list in r3, i in r4, the card in r5.
template <class Body> void EachResult(Script &a, Body body) {
  a.Int(0).Reg(2).Mem("ION_MyClub").CallAny("GetSearchResults").Set(3);
  a.Int(0).Set(4);
  const unsigned loop = a.Label(), next = a.Label(), end = a.Label();
  a.Bind(loop);
  a.Reg(4).Reg(3).Mem("length").Op({K::kLess, K::kNot});
  a.Branch(K::kIf, end);
  a.Reg(3).Reg(4).Op({K::kGetMember}).Set(5);
  body(next);
  a.Bind(next);
  a.Reg(4).Op({K::kIncrement}).Set(4);
  a.Branch(K::kJump, loop);
  a.Bind(end);
}
void CardKind(Script &a, unsigned card) {  // ION_Card.GetSpecialCardInfo(card).TYPE
  a.Reg(card).Int(1).Reg(2).Mem("ION_Card").CallAny("GetSpecialCardInfo").Mem("TYPE");
}
void Kind(Script &a, const char *name) { a.Reg(2).Mem("Card").Mem("eSpecialCardType").Mem(name); }

// game.screens.cards.rosters.Core.HUTLineups, the screen's model:
//   UpdateLineupCardData(viewData, ...): on our pages, asks what the club wears, then goes on (rsShow); nothing while a
//     card is being equipped (rsBusy; the screen shows the page again after it)
//   _InitManagerData: our pages' card
//   TriggerBestLines: the server picks the squad and coach, the squad loads, then the stock one builds the lines
Bytes WithGearLineups(const Bytes &original) {
  AptFile file(original);
  Require(file, {"HUTLineups", "UpdateLineupCardData", "_InitManagerData", "TriggerBestLines",
                 "mScreenEventListener", "FUT_SquadManagement", "LoadActiveSquad", "_setupCallback"},
          "HUT cards library");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, false, 4, [&] {
    const unsigned done = a.Label();
    a.Var("game").Mem("screens").Mem("cards").Mem("rosters").Mem("Core").Mem("HUTLineups").Mem("prototype").Set(3);
    a.Reg(3).Op({K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(3).Mem("rsUpdate0").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.S(kMarker).Op({K::kPop});
    KeepMethod(a, "UpdateLineupCardData", "rsUpdate0");
    KeepMethod(a, "_InitManagerData", "rsManager0");
    KeepMethod(a, "TriggerBestLines", "rsBest0");

    Method(a, "UpdateLineupCardData", {"view", "animate", "single", "flag"}, 8, [&] {
      const unsigned ours = a.Label(), out = a.Label();
      a.S("|").Int(1).Reg(3).CallAny("split").Int(1).Op({K::kGetMember}).Set(7);
      a.Reg(1).S("rsGear").Int(0).Op({K::kSetMember});
      for (int i = 0; i < kGearPageCount; ++i) {
        const unsigned next = a.Label();
        a.Reg(7).S(kGearPages[i].id).Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, next);
        a.Reg(1).S("rsGear").Int(i + 1).Op({K::kSetMember});
        a.Bind(next);
      }
      a.Reg(1).Mem("rsGear");
      a.Branch(K::kIf, ours);
      a.Reg(6).Reg(5).Reg(4).Reg(3).Int(4).Reg(1).CallAnyPop("rsUpdate0");
      a.Branch(K::kJump, out);
      a.Bind(ours);
      a.Reg(1).Mem("rsBusy");
      a.Branch(K::kIf, out);
      a.Reg(1).S("rsView").Reg(3).Op({K::kSetMember});
      a.Reg(1).S("rsWorn").Int(0).Op({K::kInitObject, K::kSetMember});
      SearchCollection(a, [&] { a.Reg(2).Mem("MyClub").Mem("eSearchType").Mem("SEARCH_TYPE_ALL"); }, 255, "rsShowWorn", "rsShow");
      a.Bind(out);
    });
    Method(a, "rsShowWorn", {}, 6, [&] {
      EachResult(a, [&](unsigned) {
        a.Reg(1).Mem("rsWorn");
        CardKind(a, 5);
        a.Reg(5).Op({K::kSetMember});
      });
      a.Int(0).Reg(1).CallAnyPop("rsShow");
    });
    Method(a, "rsShow", {}, 3, [&] {
      a.Op({K::kFalse, K::kFalse, K::kTrue}).Reg(1).Mem("rsView").Int(4).Reg(1).CallAnyPop("rsUpdate0");
    });
    // rsItem(kind): a page's card; without one, the empty coach card (the game has no empty jersey, logo or arena).
    Method(a, "rsItem", {"kind"}, 6, [&] {
      const unsigned have = a.Label();
      a.Reg(1).Mem("rsWorn").Reg(3).Op({K::kGetMember}).Set(4);
      a.Op({K::kFalse}).Set(5);
      a.Reg(4);
      a.Branch(K::kIf, have);
      a.Reg(2).Mem("Card").Mem("eCardType").Mem("EMPTY_HEADCOACH").Int(1).Reg(2).Mem("ION_Card").CallAny("GetEmptyCardId").Set(4);
      a.Op({K::kTrue}).Set(5);
      a.Bind(have);
      a.S("card").Reg(4).S("isEmptyCard").Reg(5).S("posName").S("").S("Id").Int(-1).S("isCaptain").Op({K::kFalse});
      a.S("isAsstCaptain").Op({K::kFalse}).Int(6).Op({K::kInitObject, K::kReturn});
    });
    Method(a, "_InitManagerData", {}, 3, [&] {
      for (int i = 0; i < kGearPageCount; ++i) {
        const unsigned next = a.Label();
        a.Reg(1).Mem("rsGear").Int(i + 1).Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, next);
        Kind(a, kGearPages[i].kind);
        a.Int(1).Reg(1).CallAny("rsItem").Op({K::kReturn});
        a.Bind(next);
      }
      a.Int(0).Reg(1).CallAny("rsManager0").Op({K::kReturn});
    });
    Method(a, "TriggerBestLines", {"done"}, 4, [&] {
      a.Reg(1).S("rsBestDone").Reg(3).Op({K::kSetMember});
      SearchCollection(a, [&] { a.Int(kEquipBestSearch); }, 0, "rsBestPicked", "rsBestFailed");
    });
    Method(a, "rsBestPicked", {}, 3, [&] { LoadSquad(a, "rsBestLoaded", "rsBestFailed"); });
    Method(a, "rsBestLoaded", {}, 3, [&] { a.Reg(1).Mem("rsBestDone").Int(1).Reg(1).CallAnyPop("rsBest0"); });
    Method(a, "rsBestFailed", {}, 3, [&] { a.S("Unknown_FCC_Error").Int(1).Reg(1).Mem("mScreenEventListener").CallAnyPop("OnFailure"); });
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}

// game.screens.cards.rosters.HUTLineupsScreen:
//   OnToggleDataReady(values, names): our pages after the stock ones (not in a read-only look at a squad)
//   _ShowCardOptions(card): on our pages one option, Swap with My Collection
//   onNewManagerSelected(card), the picker's answer: on our pages the card is made active and the squad loaded again
Bytes WithGearPages(const Bytes &original) {
  AptFile file(original);
  Require(file, {"HUTLineupsScreen", "OnToggleDataReady", "_ShowCardOptions", "onNewManagerSelected", "mcLineupComponent",
                 "mcCardOptions", "ApplyManagerCard", "_OnManagerFailure", "_OnCardOptionsComplete", "STATE_CARD_OPTIONS",
                 "TXT_CARDS_BEST_LINES", "TXT_CARDS_BEST_LINES_CONFIRM"},
          "HUT lineups screen");
  file.Rename("TXT_CARDS_BEST_LINES", "RS_HUT_EQUIP_BEST");
  file.Rename("TXT_CARDS_BEST_LINES_CONFIRM", "RS_HUT_EQUIP_BEST_CONFIRM");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, false, 4, [&] {
    const auto screen = [&] { a.Var("game").Mem("screens").Mem("cards").Mem("rosters").Mem("HUTLineupsScreen"); };
    const auto gear = [&] { a.Reg(1).Mem("mHutLineup").Mem("rsGear"); };
    const auto busy = [&](bool on) { a.Reg(1).Mem("mHutLineup").S("rsBusy").Op({on ? K::kTrue : K::kFalse, K::kSetMember}); };
    const unsigned done = a.Label();
    screen();
    a.Mem("prototype").Set(3);
    a.Reg(3).Op({K::kNot});
    a.Branch(K::kIf, done);
    a.Reg(3).Mem("rsToggle0").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, done);
    a.S(kMarker).Op({K::kPop});
    KeepMethod(a, "OnToggleDataReady", "rsToggle0");
    KeepMethod(a, "_ShowCardOptions", "rsOptions0");
    KeepMethod(a, "onNewManagerSelected", "rsSelected0");

    Method(a, "OnToggleDataReady", {"values", "names"}, 5, [&] {
      const unsigned stock = a.Label();
      a.Int(0).Reg(1).Mem("mHutLineup").CallAny("GetIsReadOnly");
      a.Branch(K::kIf, stock);
      for (const auto &page : kGearPages) a.S(std::string("501|") + page.id).Int(1).Reg(3).CallAnyPop("push");
      // names is the class's own list: a new one.
      for (int i = kGearPageCount; i-- > 0;) a.S(kGearPages[i].title);
      a.Int(kGearPageCount).Op({K::kInitArray});
      a.Reg(4).Int(2).Var("cafe").Mem("utility").Mem("ArrayUtil").CallAny("Merge").Set(4);
      a.Bind(stock);
      a.Reg(4).Reg(3).Int(2).Reg(1).CallAnyPop("rsToggle0");
      OnEvent(a, "EVENT_RS_LINEUP_READ", "rsReread");
    });

    // The lineup was read again because it changed outside this screen (hut_squad_reload.cpp): draw it. Not over an open menu of a card,
    // nor on another club's lineup.
    Method(a, "rsReread", {}, 3, [&] {
      const unsigned show = a.Label(), out = a.Label();
      a.Reg(1).Mem("mHutLineup").Op({K::kNot});
      a.Branch(K::kIf, out);
      OnEvent(a, "EVENT_RS_LINEUP_READ", "rsReread");  // a listener hears one event
      a.Int(0).Reg(1).Mem("mHutLineup").CallAny("GetIsReadOnly");
      a.Branch(K::kIf, out);
      for (const char *state : {"STATE_SCREEN", "STATE_DOCK"}) {
        a.Reg(1).Mem("mCurrentState");
        screen();
        a.Mem(state).Op({K::kEquals});
        a.Branch(K::kIf, show);
      }
      a.Branch(K::kJump, out);
      a.Bind(show);
      a.Int(0).Reg(1).Mem("mHutLineup").CallAnyPop("_InitDockRoster");
      a.Int(0).Reg(1).CallAnyPop("RefreshDock");
      a.Int(0).Reg(1).CallAnyPop("_OnToggleChanged");  // as after a turn of the page: RefreshScreen leaves the cards on the ice
      a.Bind(out);
    });

    Method(a, "_ShowCardOptions", {"card"}, 4, [&] {
      const unsigned stock = a.Label(), out = a.Label();
      gear();
      a.Op({K::kNot});
      a.Branch(K::kIf, stock);
      a.Reg(1).Mem("mCurrentState");  // a reserve's card, from the dock below our page
      screen();
      a.Mem("STATE_DOCK").Op({K::kEquals});
      a.Branch(K::kIf, stock);
      a.Op({K::kTrue}).Int(1).Reg(1).CallAnyPop("DimScreen");
      a.Reg(1).S("mIsSwapWithDock").Op({K::kFalse, K::kSetMember});
      a.Reg(1).Mem("mcPageToggle").S("_visible").Op({K::kFalse, K::kSetMember});
      a.Int(0).Reg(1).Mem("mcDock").CallAnyPop("AnimateOff");
      a.Int(0).Reg(1).Mem("mcCardOptions").CallAnyPop("reset");
      a.Reg(1).Mem("mCurrentState").Int(1).Reg(1).Mem("mCachedStates").CallAnyPop("push");
      a.Reg(1).S("mCurrentState");
      screen();
      a.Mem("STATE_CARD_OPTIONS").Op({K::kSetMember});
      a.Int(0).Reg(2).Mem("gHelpManager").CallAnyPop("ContextSwitch");
      // ShowCardOptions(card, done, false, false, undefined, [{label, cbFunction}], undefined, undefined, false)
      a.Op({K::kFalse, K::kUndefined, K::kUndefined});
      a.S("label").S("FUT_SWAP_WITH_MY_CLUB").Int(1).Reg(2).CallAny("ltxt").S("cbFunction");
      ThisDelegate(a, "rsPick");
      a.Int(2).Op({K::kInitObject}).Int(1).Op({K::kInitArray, K::kUndefined, K::kFalse, K::kFalse});
      ThisDelegate(a, "_OnCardOptionsComplete");
      a.Int(0).Reg(3).CallAny("GetObjForAdaptor").Int(9).Reg(1).Mem("mcCardOptions").CallAnyPop("ShowCardOptions");
      a.Branch(K::kJump, out);
      a.Bind(stock);
      a.Reg(3).Int(1).Reg(1).CallAnyPop("rsOptions0");
      a.Bind(out);
    });

    Method(a, "rsPick", {}, 4, [&] {
      a.Reg(1).Mem("mcCardOptions").S("m_CloseOnPress").Op({K::kFalse, K::kSetMember});
      a.Reg(1).Mem("mcCardOptions").S("m_bSettingManager").Op({K::kTrue, K::kSetMember});
      for (int i = 0; i < kGearPageCount; ++i) {
        const unsigned next = a.Label();
        gear();
        a.Int(i + 1).Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, next);
        a.Reg(1).S("rsWant");
        Kind(a, kGearPages[i].kind);
        a.Op({K::kSetMember});
        a.Reg(2).Mem("MyClub").Mem("eSearchType").Mem(kGearPages[i].search).Set(3);
        a.Bind(next);
      }
      SearchCollection(a, [&] { a.Reg(3); }, 0, "rsPicker", "rsNothing");
    });
    Method(a, "rsPicker", {}, 7, [&] {
      const unsigned none = a.Label(), out = a.Label();
      a.Int(0).Op({K::kInitArray}).Set(6);
      EachResult(a, [&](unsigned next) {
        a.Reg(5).Mem("IS_ACTIVE");
        a.Branch(K::kIf, next);
        CardKind(a, 5);
        a.Reg(1).Mem("rsWant").Op({K::kEquals, K::kNot});
        a.Branch(K::kIf, next);
        a.Reg(5).Int(1).Reg(6).CallAnyPop("push");
      });
      a.Reg(6).Mem("length").Op({K::kNot});
      a.Branch(K::kIf, none);
      a.Reg(6).Int(1).Reg(1).Mem("mcCardOptions").CallAnyPop("ApplyManagerCard");
      a.Branch(K::kJump, out);
      a.Bind(none);
      a.Int(0).Reg(1).CallAnyPop("rsNothing");
      a.Bind(out);
    });
    Method(a, "rsNothing", {}, 3, [&] {
      a.S("message").S("FUT_MyClub_NoCards").S("nButtons").Int(1).S("defaultBtn").Int(0).S("btnLabel0").S("Okay_abbr2");
      a.S("callbackFunction0");
      ThisDelegate(a, "_OnManagerFailure");
      a.Int(5).Op({K::kInitObject}).Int(1).Reg(2).Mem("EA_ZONE").Mem("gStdPopup").CallAnyPop("showByObj");
    });

    Method(a, "onNewManagerSelected", {"card"}, 4, [&] {
      const unsigned stock = a.Label(), out = a.Label();
      gear();
      a.Op({K::kNot});
      a.Branch(K::kIf, stock);
      busy(true);
      ThisDelegate(a, "rsEquipFailed");
      ThisDelegate(a, "rsEquipped");
      a.Reg(3).Int(3).Reg(2).CallAnyPop("OSDKCards_ActivateCard");
      a.Branch(K::kJump, out);
      a.Bind(stock);
      a.Reg(3).Int(1).Reg(1).CallAnyPop("rsSelected0");
      a.Bind(out);
    });
    Method(a, "rsEquipped", {}, 3, [&] { LoadSquad(a, "rsEquipDone", "rsEquipFailed"); });
    Method(a, "rsEquipDone", {}, 3, [&] {
      busy(false);
      a.Op({K::kFalse}).Int(1).Reg(1).CallAnyPop("RefreshScreen");
    });
    Method(a, "rsEquipFailed", {}, 3, [&] {
      a.Int(0).Reg(1).CallAnyPop("rsEquipDone");
      a.S("Unknown_FCC_Error").Int(1).Reg(1).CallAnyPop("OnFailure");
    });
    a.Bind(done);
  });
  return FinishScript(file, at, a);
}

void PrepareHutGearAssets(const std::filesystem::path &root, const std::filesystem::path &cache) {
  bool covers = true;
  try {
    WriteGearCovers(root, cache);
  } catch (const std::exception &e) {
    covers = false;
    REXLOG_WARN("[hut-gear] My Collection's covers: {}", e.what());
  }
  using Patches = std::vector<std::pair<const char *, Bytes (*)(const Bytes &)>>;
  // My Team's two movies need each other: both or neither.
  for (const Patches &patches : {Patches{{"fe/ion/game/screens/cards/cardshop/sa1_stickeralbum.big", WithGearCollection}},
                                 Patches{{"fe/ion/game/pods/cards/cardsmain.big", WithGearLineups},
                                         {"fe/ion/game/screens/cards/rosters/hutlineupsscreen.big", WithGearPages}}}) {
    try {
      if (!covers && patches[0].second == WithGearCollection) throw std::runtime_error("no covers");
      std::vector<std::pair<std::filesystem::path, Bytes>> out;
      for (const auto &[rel, apply] : patches) out.emplace_back(cache / rel, apply(Source(root, rel)));
      for (const auto &[path, bytes] : out) Write(path, bytes);
    } catch (const std::exception &e) {
      for (const auto &[rel, apply] : patches) {
        std::error_code ec;
        std::filesystem::remove(cache / rel, ec);
      }
      REXLOG_WARN("[hut-gear] {} unchanged: {}", patches[0].first, e.what());
    }
  }
}
