// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

// Keep room permissions, validation and network callbacks in the original screens.
// Only ask the overlay for text on submit. No credentials in trace messages.
Bytes WithLobbyForm(const Bytes &original, bool create) {
  AptFile file(original);
  if (create) Require(file, {"onCreateRoom","ref_txtRoomName","ref_txtPassword","onSetLogo"}, "create room");
  else Require(file, {"showPasswordKeyboard","onJoinRoomSelected","updateRoomListRow",
                      "initializeFilterCarousel","setFiltersVisible"}, "room list");
  const size_t at = file.Aligned();
  Script a(file, at);
  auto query = [&](const char* key) { a.S(key).Op({0x26}); CoopAllowed(a); };
  auto stop = [&] {
    const auto done = a.Label();
    a.Reg(2).Mem("rsFormTimer").Op({K::kUndefined,K::kEquals});
    a.Branch(K::kIf,done);
    a.Reg(2).Mem("rsFormTimer").Int(1).CallFn("clearInterval").Op({K::kPop});
    a.Reg(2).S("rsFormTimer").Op({K::kUndefined,K::kSetMember});
    a.Reg(2).S("rsFormOwner").Op({K::kUndefined,K::kSetMember});
    a.S("RSgrid:dismiss").Op({0x26});
    a.Bind(done);
  };
  auto start = [&](int owner) {
    stop();
    a.Reg(2).S("rsFormOwner").Reg(owner).Op({K::kSetMember});
    a.S(create ? "RSgrid:create" : "RSgrid:password").Op({0x26});
    a.Reg(2).S("rsFormTimer").Int(75);
    const auto tick = a.Begin({},4);
    const auto cancel = a.Label(), send = a.Label(), done = a.Label();
    a.Reg(2).Mem("rsFormOwner").Set(3);
    query("RSgrid:?cancel");
    a.Branch(K::kIf,cancel);
    query("RSgrid:?submit");
    a.Branch(K::kIf,send);
    a.Branch(K::kJump,done);
    a.Bind(cancel);
    stop();
    if (create) a.Int(0).Reg(2).Mem("gSM").S("goBackScreen").Op({K::kCallMethodPop});
    else a.Int(0).Reg(3).S("abortJoinRoom").Op({K::kCallMethodPop});
    a.Branch(K::kJump,done);
    a.Bind(send);
    if (create) {
      query("RSgrid:?name");
      a.Int(1).Reg(3).Mem("ref_txtRoomName").S("setText").Op({K::kCallMethodPop});
      query("RSgrid:?secret");
      a.Int(1).Reg(3).Mem("ref_txtPassword").S("setText").Op({K::kCallMethodPop});
      a.Int(0).Int(1).Reg(3).S("onSetLogo").Op({K::kCallMethodPop});
      a.Int(0).Reg(3).S("onCreateRoom").Op({K::kCallMethodPop});
    } else {
      query("RSgrid:?secret");
      a.Int(1).Reg(3).S("attemptJoinSelectedRoomWithPassword").Op({K::kCallMethodPop});
    }
    stop();
    a.Bind(done);
    a.End(tick);
    a.Int(2).CallFn("setInterval").Op({K::kSetMember});
  };
  RunOnce(a, create, 4, [&] {
    const auto done = a.Label();
    if (create) {
      query("RSgrid:?full");
      a.Op({K::kNot});
      a.Branch(K::kIf,done);
      a.Reg(3).S("custom_PostOnExitScreen");
      const auto exit = a.Begin({},3);
      stop();
      a.End(exit);
      a.Op({K::kSetMember});
      start(3);
    } else {
      a.Var("online").Mem("screens").Mem("rooms").Mem("RoomListScreen").Mem("prototype").Set(3);
      a.Reg(3).Op({K::kNot});
      a.Branch(K::kIf,done);
      a.Reg(3).Mem("rsKeyboard").Op({K::kUndefined,K::kEquals,K::kNot});
      a.Branch(K::kIf,done);
      auto wrap = [&](const char* method,const char* saved) {
        a.Reg(3).S(saved).Reg(3).Mem(method).Op({K::kSetMember});
        a.Reg(3).S(method);
      };
      if (NativeMenuThemeEnabled()) {
        // Retain the game's filter loading and completion events, including
        // empty and password-protected rooms. Replace only its Xbox-only ad.
        // Hiding mcCarousel once in initializeFilterCarousel is not enough:
        // setStateByRoomCount calls setFiltersVisible(true) when the room
        // list loads, which re-shows the carousel and its l.png picture
        // over the guide. Always hand the original false instead, so the
        // guide is the only thing in the band.
        wrap("setFiltersVisible","rsFiltersVisible");
        const auto filters = a.Begin({},3);
        a.Op({K::kFalse});
        a.Int(1).Reg(1).CallPop("rsFiltersVisible");
        a.End(filters);
        a.Op({K::kSetMember});
        wrap("initializeFilterCarousel","rsInitFilters");
        const auto intro = a.Begin({},5);
        a.Int(0).Reg(1).CallPop("rsInitFilters");
        a.Reg(1).Mem("mcCarousel").S("_visible").Op({K::kFalse,K::kSetMember});
        const auto built = a.Label();
        a.Reg(1).Mem("rsGuide").Op({K::kUndefined,K::kEquals,K::kNot});
        a.Branch(K::kIf,built);
        a.Int(16001).S("rsGuide").Int(2).Reg(1).Call("createEmptyMovieClip").Set(3);
        LobbyField(a,3,"title",1,39,55,870,34,0xffffff,"DROP-IN  /  TEAM PLAY");
        LobbyField(a,3,"subtitle",2,40,99,875,18,0xd7d7db,
                   "Choose a room below, then join a session or start your own.");
        // Keys are the game's own controller icons (x = cross / A,
        // t = triangle / Y, s = square / X) beside the action word, as the
        // footer shows them, not the button's name in words. No text field
        // background: this Apt build draws one as noise, not a solid fill.
        auto card = [&](int col, const char *label, const char *detail,
                        std::initializer_list<std::pair<const char *, const char *>> keys) {
          const int x = 40 + 303*col, depth = 10 + col*4;
          const std::string id = "step"+std::to_string(col);
          LobbyField(a,3,id,depth,x,153,290,20,0xffffff,label);
          LobbyField(a,3,id+"Info",depth+1,x,190,294,16,0xe1e1e3,detail);
          int kx = x, slot = 0;
          for (auto [stem, word] : keys) {
            LobbyIcon(a,3,id+"Icon"+std::to_string(slot),depth+2+slot*2,kx,218,stem);
            LobbyField(a,3,id+"Key"+std::to_string(slot),depth+3+slot*2,kx+32,222,294,16,0xff5167,word);
            kx += 32 + 76 * (slot == 0 && keys.size() > 1 ? 1 : 0) + 30 * (slot == 0 ? 0 : 1);
            ++slot;
          }
        };
        card(0,"  JOIN A ROOM","Pick Team Play or a custom room.",{{"x","JOIN"}});
        card(1,"  HOST A ROOM","Go public or set a password.",{{"t","CREATE"}});
        card(2,"  GAME SESSIONS","Start a game or find one to join.",{{"s","NEW"},{"t","FIND"}});
        a.Bind(built);
        a.End(intro);
        a.Op({K::kSetMember});
      }
      wrap("showPasswordKeyboard","rsKeyboard");
      const auto password = a.Begin({},3);
      const auto stock = a.Label();
      query("RSgrid:?full");
      a.Op({K::kNot});
      a.Branch(K::kIf,stock);
      start(1);
      a.Op({K::kUndefined,K::kReturn});
      a.Bind(stock);
      a.Int(0).Reg(1).S("rsKeyboard").Op({K::kCallMethodPop});
      a.End(password);
      a.Op({K::kSetMember});

      wrap("updateRoomListRow","rsRow");
      const auto row = a.Begin({"mcRow","index"},6);
      a.Reg(4).Reg(3).Int(2).Reg(1).S("rsRow").Op({K::kCallMethodPop});
      a.Reg(4).Int(1).Reg(1).Mem("mRoomList").S("GetRoomByIndex").Op({K::kCallMethod}).Set(5);
      a.S("RSgrid:row ").Reg(4).Op({K::kAdd}).S(" ").Op({K::kAdd}).Reg(5).Mem("IsLocked").Op({K::kAdd});
      a.S(" ").Op({K::kAdd}).Reg(5).Mem("Name").Op({K::kAdd,0x26});
      a.End(row);
      a.Op({K::kSetMember});

      wrap("onJoinRoomSelected","rsJoin");
      const auto join = a.Begin({},4);
      const auto normal = a.Label();
      query("RSgrid:?mouse");
      a.Op({K::kNot});
      a.Branch(K::kIf,normal);
      query("RSgrid:?index");
      a.Op({K::kToNumber}).Set(3);
      a.Reg(3).Int(1).Reg(1).Mem("mcRoomList").S("setSelectedIndex").Op({K::kCallMethodPop});
      a.Reg(3).Int(1).Reg(1).S("refreshRoomDataList").Op({K::kCallMethodPop});
      a.Bind(normal);
      a.Int(0).Reg(1).S("rsJoin").Op({K::kCallMethodPop});
      a.End(join);
      a.Op({K::kSetMember});
    }
    a.Bind(done);
  });
  return FinishScript(file,at,a);
}

// Matches in progress in a room (r3 the timeline, documentation/online/spectate-ui.md):
//   R.rsLiveGame = function () { the selected member's game when it is being played, else undefined };
//   R.rsWatch = function () { trace("RSgrid:watch " + R.getSelectedUser().gameid); R.JoinSessionInProgressTimeOut(); };
//   R.onJoinSelected asks Drop In or Spectate for such a game; Drop In is the stock join (R.onJoinAccepted).
// The member menu (popup/actionpopup.big, run by gEaso.gAPU) gets "Spectate Game Session" by Join Game
// Session: its loaded movie is changed before gAPU fills it, and gAPU is put back when the room goes.
void AddRoomWatching(Script &a) {
  auto selected = [&] { a.Int(0).Reg(2).Mem("rsRooms").S("getSelectedUser").Op({K::kCallMethod}); };
  auto free = [&] { a.Int(0).Reg(2).Mem("rsRooms").CallPop("JoinSessionInProgressTimeOut"); };

  a.Reg(3).S("rsLiveGame");
  const auto live = a.Begin({}, 5);
  {
    const auto none = a.Label();
    selected();
    a.Set(3);
    a.Reg(3).Op({K::kNot});
    a.Branch(K::kIf, none);
    a.Reg(3).Mem("gameid").Int(0).Op({K::kGreater, K::kNot});
    a.Branch(K::kIf, none);
    a.Reg(3).Mem("gameid").Int(1).Int(0).Var("osdk").Mem("api").Mem("Adaptor").S("GetLobbyRoom").Op({K::kCallMethod});
    a.S("GetLobbyGame").Op({K::kCallMethod}).Int(0).Op({K::kGetMember}).Set(4);
    a.Reg(4).Op({K::kNot});
    a.Branch(K::kIf, none);
    a.Reg(4).Mem("RSLIVE").S("1").Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, none);
    a.Reg(4).Op({K::kReturn});
    a.Bind(none);
    a.Op({K::kUndefined, K::kReturn});
  }
  a.End(live);
  a.Op({K::kSetMember});

  a.Reg(3).S("rsWatch");
  const auto watch = a.Begin({}, 3);
  a.S("RSgrid:watch ");
  selected();
  a.Mem("gameid").Op({K::kAdd, 0x26});
  free();
  a.End(watch);
  a.Op({K::kSetMember});

  a.Reg(3).S("rsDropIn");
  const auto drop = a.Begin({}, 3);
  a.Reg(2).Mem("rsRooms").Mem("rsJoinName").Int(1).Reg(2).Mem("rsRooms").CallPop("onJoinAccepted");
  a.End(drop);
  a.Op({K::kSetMember});

  a.Reg(3).S("rsFree");
  const auto cancel = a.Begin({}, 3);
  free();
  a.End(cancel);
  a.Op({K::kSetMember});

  a.Reg(3).S("rsJoinSelected0").Reg(3).Mem("onJoinSelected").Op({K::kSetMember});
  a.Reg(3).S("onJoinSelected");
  const auto join = a.Begin({"name"}, 7);
  {
    const auto stock = a.Label(), out = a.Label();
    a.Int(0).Reg(2).Mem("rsRooms").S("rsLiveGame").Op({K::kCallMethod}).Set(4);
    a.Reg(4).Op({K::kNot});
    a.Branch(K::kIf, stock);
    a.Reg(2).Mem("rsRooms").S("m_bJoinSessionInProgress").Op({K::kTrue, K::kSetMember});
    a.Reg(2).Mem("rsRooms").S("rsJoinName").Reg(3).Op({K::kSetMember});
    auto room = [&](const char *name) { return [&a, name] { a.Reg(2).Mem("rsRooms").Mem(name); }; };
    AskToWatch(a, 5, [&](const char *name) { a.Reg(4).Mem(name); }, room("rsDropIn"), room("rsWatch"), room("rsFree"));
    a.Branch(K::kJump, out);
    a.Bind(stock);
    a.Reg(3).Int(1).Reg(2).Mem("rsRooms").CallPop("rsJoinSelected0");
    a.Bind(out);
  }
  a.End(join);
  a.Op({K::kSetMember});

  // gAPU.onLoad(popup), wrapped while the room is up.
  const auto had = a.Label();
  a.Reg(2).Mem("gEaso").Mem("gAPU").Mem("rsOnLoad0").Op({K::kUndefined, K::kEquals, K::kNot});
  a.Branch(K::kIf, had);
  a.Reg(2).Mem("gEaso").Mem("gAPU").S("rsOnLoad0").Reg(2).Mem("gEaso").Mem("gAPU").Mem("onLoad").Op({K::kSetMember});
  a.Bind(had);
  a.Reg(2).Mem("gEaso").Mem("gAPU").S("onLoad");
  const auto load = a.Begin({"popup"}, 4);
  {
    a.Reg(2).S("rsMember").Reg(3).Op({K::kSetMember});
    a.Reg(3).S("rsSetActions0").Reg(3).Mem("setActions").Op({K::kSetMember});
    a.Reg(3).S("setActions");
    const auto actions = a.Begin({"actions"}, 9);
    {
      const auto stock = a.Label(), loop = a.Label(), other = a.Label(), after = a.Label(), next = a.Label(), end = a.Label();
      auto put = [&](auto item) { item(); a.Int(1).Reg(4).CallPop("push"); };
      auto ours = [&] {
        a.S("ID").S("RS_WATCH_SESSION").S("label").S("RS_WATCH_SESSION");  // the row's own code looks the text up
        a.S("enabled").Op({K::kTrue}).Int(3).Op({K::kInitObject});
      };
      a.Reg(3).Set(4);
      a.Reg(2).Mem("rsRooms").Op({K::kNot});
      a.Branch(K::kIf, stock);
      a.Int(0).Reg(2).Mem("rsRooms").S("rsLiveGame").Op({K::kCallMethod, K::kNot});
      a.Branch(K::kIf, stock);
      a.Int(0).S("Array").Op({K::kNewObject}).Set(4);
      a.Int(0).Set(5);
      a.Op({K::kFalse}).Set(7);
      a.Bind(loop);
      a.Reg(5).Reg(3).Mem("length").Op({K::kLess, K::kNot});
      a.Branch(K::kIf, end);
      a.Reg(3).Reg(5).Op({K::kGetMember}).Set(6);
      a.Reg(6).Mem("ID").S("OSDK_JOIN_SESSION").Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, other);
      a.Op({K::kTrue}).Set(7);
      a.Reg(6).Mem("enabled");
      a.Branch(K::kIf, after);
      put(ours);  // Join can't be chosen (a full match): ours is the row to start on
      put([&] { a.Reg(6); });
      a.Branch(K::kJump, next);
      a.Bind(after);
      put([&] { a.Reg(6); });
      put(ours);
      a.Branch(K::kJump, next);
      a.Bind(other);
      put([&] { a.Reg(6); });
      a.Bind(next);
      a.Reg(5).Op({K::kIncrement}).Set(5);
      a.Branch(K::kJump, loop);
      a.Bind(end);
      a.Reg(7);
      a.Branch(K::kIf, stock);
      put(ours);
      a.Bind(stock);
      a.Reg(4).Int(1).Reg(2).Mem("rsMember").CallPop("rsSetActions0");
    }
    a.End(actions);
    a.Op({K::kSetMember});

    a.Reg(3).S("custom_LocalEventHandler");
    const auto key = a.Begin({"keyCode", "controllerID"}, 6);
    {
      const auto no = a.Label();
      a.Reg(3).Reg(2).Mem("INPUTCODE").Mem("ADVANCE").Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, no);
      a.Reg(2).Mem("rsMember").Set(5);
      a.Reg(5).Mem("m_rowData").Int(0).Reg(5).Mem("m_rows").S("getSelectedIndex").Op({K::kCallMethod, K::kGetMember});
      a.Mem("ID").S("RS_WATCH_SESSION").Op({K::kEquals, K::kNot});
      a.Branch(K::kIf, no);
      a.Reg(2).Mem("GameServices").Mem("eSoundEvent").Mem("PRIMARY_SELECT").Int(1).Reg(2).CallPop("playSound");
      a.Int(0).Reg(2).Mem("gEaso").Mem("gAPU").CallPop("close");
      a.Int(0).Reg(2).Mem("rsRooms").CallPop("rsWatch");
      a.Op({K::kTrue, K::kReturn});
      a.Bind(no);
      a.Op({K::kFalse, K::kReturn});
    }
    a.End(key);
    a.Op({K::kSetMember});
    a.Reg(3).Int(1).Reg(1).CallPop("rsOnLoad0");
  }
  a.End(load);
  a.Op({K::kSetMember});
}

// Publish only metadata for distinct games in the room subscription.
Bytes WithSessionGrid(const Bytes &original) {
  AptFile file(original);
  Require(file, {"custom_LocalEventHandler","custom_SetUserRowAtributes","m_arrUsers","GetLobbyGame","onJoinSelected",
                 "getSelectedUser","custom_PostOnExitScreen","m_iSelectedUser",
                 "onJoinAccepted","JoinSessionInProgressTimeOut"}, "lobby room");
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, true, 4, [&] {
    // r3 is the room timeline. Its timer dies on exit, also on repeat visits.
    auto stop = [&] {
      const auto skip = a.Label();
      a.Reg(2).Mem("rsRoomsTimer").Op({K::kUndefined,K::kEquals});
      a.Branch(K::kIf,skip);
      a.Reg(2).Mem("rsRoomsTimer").Int(1).CallFn("clearInterval").Op({K::kPop});
      a.Reg(2).S("rsRoomsTimer").Op({K::kUndefined,K::kSetMember});
      a.Bind(skip);
    };
    stop();
    if (NativeMenuThemeEnabled()) {
      // Keep the right-hand player card and the chat area free for live data.
      LobbyField(a,3,"rsMembers",15990,171,239,240,17,0xffffff,"ROOM MEMBERS");
      a.S("RSgrid:?sony").Op({0x26});
      CoopAllowed(a);
      const auto sony = a.Label(), ready = a.Label();
      a.Branch(K::kIf,sony);
      LobbyField(a,3,"rsSessionKeys",15991,653,239,471,16,0xffffff,"X   NEW SESSION       Y   FIND SESSION       RB   INVITE");
      a.Branch(K::kJump,ready);
      a.Bind(sony);
      LobbyField(a,3,"rsSessionKeys",15991,653,239,471,16,0xffffff,"SQUARE   NEW SESSION     TRIANGLE   FIND     R1   INVITE");
      a.Bind(ready);
    }
    a.S("RSgrid:open").Op({0x26});
    a.Reg(2).S("rsRooms").Reg(3).Op({K::kSetMember});
    a.Reg(3).S("custom_PostOnExitScreen");
    const auto exit = a.Begin({},3);
    stop();
    a.Reg(2).Mem("gEaso").Mem("gAPU").S("onLoad").Reg(2).Mem("gEaso").Mem("gAPU").Mem("rsOnLoad0").Op({K::kSetMember});
    a.Reg(2).S("rsRooms").Op({K::kUndefined,K::kSetMember});
    a.S("RSgrid:close").Op({0x26});
    a.End(exit);
    a.Op({K::kSetMember});

    // The server shows each game as one member row (online/rust/crates/blazeserver rooms.rs);
    // "Player1's Lobby   " and the game's label (its `band`: "5v5  2/12", "5v5  2nd 12:34") go in the row's wide name
    // field: the skill field the stock row patch uses shows only its first word.
    // Older servers forward the session settings but label every unfamiliar
    // format as 5v5. Read the joined room's actual game attributes in both views.
    auto unlessArcade = [&](auto normal) {
      for (auto [key, value] : {std::pair{"Skaters","33"}, std::pair{"ClubRules","1"}, std::pair{"OSDK_gameMode","3"}}) {
        a.Reg(7).Mem(key).S(value).Op({K::kEquals,K::kNot});
        a.Branch(K::kIf,normal);
      }
    };
    a.Reg(3).S("rsLabelRow");
    const auto label = a.Begin({"index"},9);
    {
      const auto plain = a.Label(), done = a.Label();
      a.Reg(3).Set(5);
      a.Reg(2).Mem("rsRooms").Set(8);
      a.Reg(8).Mem("m_arrUsers").Reg(5).Reg(8).Mem("m_userOffset").Op({K::kAdd,K::kGetMember}).Set(6);
      a.Reg(6).Op({K::kNot});
      a.Branch(K::kIf,done);
      a.Reg(8).S("player").Reg(5).Op({K::kAdd,K::kGetMember}).Set(4);
      a.Reg(4).Op({K::kNot});
      a.Branch(K::kIf,done);
      a.Reg(6).Mem("gameid").Set(7);
      a.Reg(7).Int(0).Op({K::kGreater,K::kNot});
      a.Branch(K::kIf,plain);
      a.Reg(7).Int(1).Int(0).Var("osdk").Mem("api").Mem("Adaptor").S("GetLobbyRoom").Op({K::kCallMethod});
      a.S("GetLobbyGame").Op({K::kCallMethod}).Int(0).Op({K::kGetMember}).Set(7);
      a.Reg(7).Op({K::kNot});
      a.Branch(K::kIf,plain);
      a.Reg(7).Mem("band").Op({K::kUndefined,K::kEquals});
      a.Branch(K::kIf,plain);
      const auto standard = a.Label(), show = a.Label();
      a.Reg(4).Mem("txtGamertag").S("text");
      unlessArcade(standard);
      a.S("THREES ARCADE   ").Reg(6).Mem("name").Op({K::kAdd}).S("   ").Op({K::kAdd});
      a.Reg(7).Mem("iNumPlayers").Op({K::kAdd}).S("/").Op({K::kAdd}).Reg(7).Mem("iMaxPlayers").Op({K::kAdd});
      a.Branch(K::kJump,show);
      a.Bind(standard);
      a.Reg(6).Mem("name").S("'s Lobby   ").Op({K::kAdd}).Reg(7).Mem("band").Op({K::kAdd});
      a.Bind(show);
      a.Op({K::kSetMember});
      a.Reg(4).Mem("txtSkillLevel").S("_visible").Op({K::kFalse,K::kSetMember});
      a.Branch(K::kJump,done);
      a.Bind(plain);
      // Out of a game since the rows were drawn: the plain gamertag again.
      a.Reg(4).Mem("txtGamertag").S("text").Reg(6).Mem("name").Op({K::kSetMember});
      a.Bind(done);
    }
    a.End(label);
    a.Op({K::kSetMember});
    // Each list update writes every row again with the plain name: labelled in the same step, or it
    // shows until the next tick.
    a.Reg(3).S("rsSetRow").Reg(3).Mem("custom_SetUserRowAtributes").Op({K::kSetMember});
    a.Reg(3).S("custom_SetUserRowAtributes");
    const auto drawn = a.Begin({"index","attributes"},5);
    a.Reg(4).Reg(3).Int(2).Reg(2).Mem("rsRooms").CallPop("rsSetRow");
    a.Reg(3).Int(1).Reg(2).Mem("rsRooms").CallPop("rsLabelRow");
    a.End(drawn);
    a.Op({K::kSetMember});

    a.Reg(2).S("rsRoomsTimer").Int(500);
    const auto tick = a.Begin({},9);
    const auto loop = a.Label(), next = a.Label(), done = a.Label();
    const auto skipPoll = a.Label();
    {
      // Redone every tick, so a game list that arrives after the rows, and a match's clock, show too.
      const auto row = a.Label(), rowDone = a.Label();
      a.Int(0).Set(5);
      a.Bind(row);
      a.Reg(5).Int(8).Op({K::kLess,K::kNot});   // VISIBLE_USERS
      a.Branch(K::kIf,rowDone);
      a.Reg(5).Int(1).Reg(2).Mem("rsRooms").CallPop("rsLabelRow");
      a.Reg(5).Op({K::kIncrement}).Set(5);
      a.Branch(K::kJump,row);
      a.Bind(rowDone);
    }
    a.S("RSgrid:?poll").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kNot});
    a.Branch(K::kIf,skipPoll);
    a.S("RSgrid:begin").Op({0x26});
    a.Reg(2).Mem("rsRooms").Mem("m_arrUsers").Set(3);
    a.Int(0).S("Object").Op({K::kNewObject}).Set(4);
    a.Int(0).Set(5);
    a.Bind(loop);
    a.Reg(5).Reg(3).Mem("length").Op({K::kLess,K::kNot});
    a.Branch(K::kIf,done);
    a.Reg(3).Reg(5).Op({K::kGetMember}).Mem("gameid").Set(6);
    a.Reg(6).Int(0).Op({K::kGreater,K::kNot});
    a.Branch(K::kIf,next);
    a.Reg(4).Reg(6).Op({K::kGetMember});
    a.Branch(K::kIf,next);
    a.Reg(4).Reg(6).Op({K::kTrue,K::kSetMember});
    a.Reg(6).Int(1).Int(0).Var("osdk").Mem("api").Mem("Adaptor").S("GetLobbyRoom").Op({K::kCallMethod});
    a.S("GetLobbyGame").Op({K::kCallMethod}).Int(0).Op({K::kGetMember}).Set(7);
    a.Reg(7).Op({K::kNot});
    a.Branch(K::kIf,next);
    a.Reg(7).Mem("bPrivate");
    a.Branch(K::kIf,next);
    const auto regularGame = a.Label(), gameId = a.Label();
    unlessArcade(regularGame);
    a.S("RSgrid:arcade ");
    a.Branch(K::kJump,gameId);
    a.Bind(regularGame);
    a.S("RSgrid:game ");
    a.Bind(gameId);
    a.Reg(6).Op({K::kAdd});
    for (const char* field : {"band","iNumPlayers","iMaxPlayers","RSLIVE","RSNOPEN"})
      a.S(" ").Op({K::kAdd}).Reg(7).Mem(field).Op({K::kAdd});
    a.Op({0x26});
    a.Bind(next);
    a.Reg(5).Op({K::kIncrement}).Set(5);
    a.Branch(K::kJump,loop);
    a.Bind(done);
    a.S("RSgrid:end").Op({0x26});
    a.Bind(skipPoll);
    a.End(tick);
    a.Int(2).CallFn("setInterval").Op({K::kSetMember});

    // The room installs a custom input callback ahead of the member list.
    // X, B and chat keep their native handlers. No member-menu key presses.
    a.Reg(3).S("custom_LocalEventHandler");
    const auto key = a.Begin({"keyCode","controllerID"},9);
    const auto stock = a.Label(), handled = a.Label(), join = a.Label(), scan = a.Label(), advance = a.Label();
    a.Reg(2).Mem("rsRooms").Set(5);
    a.Reg(5).Mem("m_bTransitioning");
    a.Branch(K::kIf,handled);
    for (const char* name : {"LEFT","RIGHT","UP","DOWN","ADVANCE","L2"}) {
      const auto other = a.Label();
      a.Reg(3).Reg(2).Mem("INPUTCODE").Mem(name).Op({K::kEquals,K::kNot});
      a.Branch(K::kIf,other);
      a.S(std::string("RSgrid:?")+name).Op({0x26});
      CoopAllowed(a);
      a.Branch(K::kIf,std::string_view(name) == "ADVANCE" ? join : handled);
      a.Branch(K::kJump,stock);
      a.Bind(other);
    }
    a.Bind(stock);
    a.Op({K::kFalse,K::kReturn});
    a.Bind(join);
    a.Reg(5).Mem("m_arrUsers").Set(6);
    a.Int(0).Set(7);
    a.Bind(scan);
    a.Reg(7).Reg(6).Mem("length").Op({K::kLess,K::kNot});
    a.Branch(K::kIf,handled);
    a.Reg(6).Reg(7).Op({K::kGetMember}).Set(8);
    a.S("RSgrid:?id ").Reg(8).Mem("gameid").Op({K::kAdd,0x26});
    CoopAllowed(a);
    a.Op({K::kNot});
    a.Branch(K::kIf,advance);
    a.Reg(5).S("m_iSelectedUser").Reg(7).Op({K::kSetMember});
    a.Reg(5).S("rsJoin").S("gameid").Reg(8).Mem("gameid").S("name").Reg(8).Mem("name");
    a.Int(2).Op({K::kInitObject,K::kSetMember});
    a.Reg(8).Mem("name").Int(1).Reg(5).CallPop("onJoinSelected");
    a.Branch(K::kJump,handled);
    a.Bind(advance);
    a.Reg(7).Op({K::kIncrement}).Set(7);
    a.Branch(K::kJump,scan);
    a.Bind(handled);
    a.Op({K::kTrue,K::kReturn});
    a.End(key);
    a.Op({K::kSetMember});

    // Roster downloads are asynchronous. Keep the same game if the member
    // list changes order while the confirmation or download is open.
    a.Reg(3).S("getSelectedUser");
    const auto user = a.Begin({},4);
    const auto normal = a.Label();
    a.Reg(2).Mem("rsRooms").Set(3);
    a.Reg(3).Mem("m_bJoinSessionInProgress").Op({K::kNot});
    a.Branch(K::kIf,normal);
    a.Reg(3).Mem("rsJoin").Op({K::kNot});
    a.Branch(K::kIf,normal);
    a.Reg(3).Mem("rsJoin").Op({K::kReturn});
    a.Bind(normal);
    a.Reg(3).Mem("m_arrUsers").Reg(3).Mem("m_iSelectedUser").Op({K::kGetMember,K::kReturn});
    a.End(user);
    a.Op({K::kSetMember});
    AddRoomWatching(a);
  });
  return FinishScript(file,at,a);
}

// Point directly at the clicked row before the game's normal handler runs.
// Both controls own their validation, confirm sound and navigation state.
// Add a local setting to the two native game creation forms. Their own row
// renderer, help, scroll bar and left/right control consume this setting.
// Keep the OSDK setting array intact so it never serializes a file name.
void RosterRow(Script& a, bool versus) {
  a.Var("online").Mem("screens").Mem("matchmaking")
      .Mem(versus ? "MatchmakingScreen" : "CreateSessionScreen").Mem("prototype").Set(3);
  const auto done = a.Label();
  a.Reg(3).Mem("rsReload").Op({K::kUndefined,K::kEquals,K::kNot});
  a.Branch(K::kIf,done);
  auto wrap = [&](const char* key, const char* saved, int reg) {
    a.Reg(reg).S(saved).Reg(reg).Mem(key).Op({K::kSetMember});
    a.Reg(reg).S(key);
  };
  auto finish = [&](size_t fn) { a.End(fn); a.Op({K::kSetMember}); };
  auto query = [&](const char* key) {
    a.S(key).Op({0x26});
    CoopAllowed(a);
    a.Op({K::kToNumber});
  };

  a.Reg(3).S("rsAddRoster");
  const auto add = a.Begin({},9);
  const auto skip = a.Label();
  a.Reg(1).Mem("mSettingManager").Mem("mVisibleSettings").Set(4);
  // ReloadSettings creates a new visible array. A screen can redraw the
  // same array many times. Add exactly one row, outside the settings hash.
  a.Reg(4).Reg(1).Mem("rsRosterRows").Op({K::kEquals});
  a.Branch(K::kIf,skip);
  query(versus ? "RSgrid:?versusRosters" : "RSgrid:?teamRosters");
  a.Set(5);
  a.Reg(5).Op({K::kNot});
  a.Branch(K::kIf,skip);
  a.Reg(1).S("rsRosterRows").Reg(4).Op({K::kSetMember});
  a.Int(0).Op({K::kInitArray}).Set(6);
  a.Int(0).Op({K::kInitArray}).Set(7);
  a.Int(0).Set(8);
  const auto loop = a.Label();
  a.Bind(loop);
  a.S("RSgrid:?rosterOption ").Reg(8).Op({K::kAdd,0x26});
  CoopAllowed(a);
  a.Int(1).Reg(6).CallPop("push");
  a.Reg(8).Int(1).Reg(7).CallPop("push");
  a.Reg(8).Op({K::kIncrement}).Set(8);
  a.Reg(8).Reg(5).Op({K::kLess});
  a.Branch(K::kIf,loop);
  a.Int(0).Op({K::kInitObject}).Int(1).Var("online").Mem("core").Mem("settings").Mem("Setting");
  a.S("CreateFromObject").Op({K::kCallMethod}).Set(8);
  a.Reg(8).S("Label").S("Custom Roster").Op({K::kSetMember});
  a.Reg(8).S("SettingId").S("RSRoster").Op({K::kSetMember});
  a.Reg(8).S("HelpText").S("Choose a roster save for this private game. Off uses the live roster.").Op({K::kSetMember});
  a.Reg(8).S("IsEnabled").Reg(5).Int(1).Op({K::kGreater,K::kSetMember});
  a.Reg(8).S("DataLabels").Reg(6).Op({K::kSetMember});
  a.Reg(8).S("DataValues").Reg(7).Op({K::kSetMember});
  a.Reg(8).S("CurrentValue");
  query("RSgrid:?rosterSlot");
  a.Op({K::kSetMember});
  if (versus) a.Reg(8).Int(0).Int(2).Int(3).Reg(4).CallPop("splice");
  else a.Reg(8).Int(1).Reg(4).CallPop("push");
  a.Bind(skip);
  a.Op({K::kUndefined,K::kReturn});
  finish(add);

  // Versus also refreshes the visible array in place after setting updates.
  if (versus) {
    wrap("OnRefreshAllSettings","rsRefresh",3);
    const auto refresh = a.Begin({},3);
    a.Int(0).Reg(1).CallPop("rsAddRoster");
    a.Int(0).Reg(1).CallPop("rsRefresh");
    finish(refresh);
  }
  wrap("reloadSettingRowControl","rsReload",3);
  const auto reload = a.Begin({"animateIn"},4);
  a.Int(0).Reg(1).CallPop("rsAddRoster");
  a.Reg(3).Int(1).Reg(1).CallPop("rsReload");
  finish(reload);

  wrap("saveCurrentSettingUpdate","rsUpdate",3);
  const auto save = a.Begin({},6);
  const auto other = a.Label();
  a.Reg(1).Mem("rcSettings").Set(4);
  a.Int(0).Reg(4).S("getSelectedIndex").Op({K::kCallMethod});
  a.Int(1).Reg(1).Mem("mSettingManager").S("GetVisibleSettingAtIndex").Op({K::kCallMethod}).Set(3);
  a.Reg(3).Mem("SettingId").S("RSRoster").Op({K::kEquals,K::kNot});
  a.Branch(K::kIf,other);
  a.Int(0).Int(0).Reg(4).S("getHighlightedRow").Op({K::kCallMethod}).Mem("tglValues");
  a.S("getValue").Op({K::kCallMethod}).Set(5);
  a.Reg(3).S("CurrentValue").Reg(5).Op({K::kSetMember});
  a.S("RSgrid:rosterSlot ").Reg(5).Op({K::kAdd,0x26,K::kUndefined,K::kReturn});
  a.Bind(other);
  a.Int(0).Reg(1).CallPop("rsUpdate");
  finish(save);
  a.Bind(done);
}

Bytes WithRosterRow(const Bytes& original) {
  AptFile file(original);
  Require(file, {"reloadSettingRowControl","saveCurrentSettingUpdate","MatchmakingScreen"}, "match settings");
  const size_t at = file.Aligned();
  Script a(file,at);
  RunOnce(a,false,4,[&] { RosterRow(a,true); });
  return FinishScript(file,at,a);
}

Bytes WithPointerRows(const Bytes& original, bool popup) {
  AptFile file(original);
  const char* control = popup ? "rcButtons" : "rcSettings";
  Require(file, {"localEventHandler",control}, "row selection");
  const size_t at = file.Aligned();
  Script a(file,at);
  RunOnce(a,popup,4,[&] {
    if (!popup) RosterRow(a,false);
    const auto done = a.Label();
    if (!popup)
      a.Var("online").Mem("screens").Mem("matchmaking").Mem("CreateSessionScreen").Mem("prototype").Set(3);
    a.Reg(3).Mem("rsRowEvent").Op({K::kUndefined,K::kEquals,K::kNot});
    a.Branch(K::kIf,done);
    a.Reg(3).S("rsRowEvent").Reg(3).Mem("localEventHandler").Op({K::kSetMember});
    if (popup) a.Reg(2).S("rsPopupOwner").Reg(3).Op({K::kSetMember});
    a.Reg(3).S("localEventHandler");
    const auto fn = a.Begin({"keyCode","controllerId"},6);
    const auto stock = a.Label();
    if (popup) a.Reg(2).Mem("rsPopupOwner").Set(5);
    else a.Reg(1).Set(5);
    a.S(popup ? "RSgrid:?dialog" : "RSgrid:?setting").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kNot});
    a.Branch(K::kIf,stock);
    a.S("RSgrid:?index").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kToNumber}).Int(1).Reg(5).Mem(control).CallPop("setSelectedIndex");
    a.Bind(stock);
    a.Reg(4).Reg(3).Int(2).Reg(5).S("rsRowEvent").Op({K::kCallMethod,K::kReturn});
    a.End(fn);
    a.Op({K::kSetMember});
    a.Bind(done);
  });
  return FinishScript(file,at,a);
}

// Interpose before the main menu is handed to the data manager. Preserve
// the installed menu pack and delegate every non-Y key to its own handler.
Bytes WithDirectLobby(const Bytes &original) {
  AptFile file(original);
  Require(file, {"objMainMenu", "handleEvent", "gMenuLoadedCb", "gLoadRoomListCb",
                 "gLoginMenuAction", "selectedFilterId"}, "main menu");
  auto &data = file.data();
  // Replace the final gMenuLoadedCb(objMainMenu) with a handoff to the
  // appended action. Borrow the diagnostic string as a temporary key,
  // preserving the original handler's trace for navigation diagnostics.
  constexpr auto pending = "mainMenuItems::handleEvent()";
  const Bytes trace{0xA3,0x01,0xEB,0x26,0xB9,0x02};
  const Bytes end{0xAE,0x2C,0x5A,0x71,0xA3,0x03,0xDF,0x5D,0x00};
  // The last one: a script patched by appending a changed copy of itself (the PWHL update's main menu holds five,
  // its header pointing at the last) runs the last copy; the stock one has one.
  auto it = std::find_end(data.begin(),data.end(),end.begin(),end.end());
  if (it == data.end() ||
      !file.Has(pending) || std::search(data.begin(),data.end(),trace.begin(),trace.end()) == data.end())
    throw std::runtime_error("unknown main menu handoff");
  const Bytes save{0x71,0xA3,0x01,0xEB,0xAE,0x2C,0x4F,0x00};
  std::copy(save.begin(),save.end(),it);
  const size_t at = file.Aligned();
  Script a(file, at);
  RunOnce(a, false, 4, [&] {
    a.Reg(2).Mem(pending).Set(3);
    a.Reg(2).S(pending).Op({K::kUndefined,K::kSetMember});
    AddOfflineThrees(a);
    a.Reg(3).S("rsOriginalEvent").Reg(3).Mem("handleEvent").Op({K::kSetMember});
    a.Reg(3).S("handleEvent");
    const auto fn = a.Begin({"keyCode"},12);
    const auto other = a.Label();
    a.Reg(3).Reg(2).Mem("INPUTCODE").Mem("OPTION_TOP").Op({K::kEquals,K::kNot});
    a.Branch(K::kIf,other);
    // Direct entry has no menu item to supply the controller ID.
    a.Int(0).Reg(2).Mem("gSLM").S("GetLeadControllerID").Op({K::kCallMethod}).Set(4);
    const auto lobby = a.Label();
    a.S("RSgrid:?tile").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kNot});
    a.Branch(K::kIf,lobby);
    a.S("RSgrid:?index").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kToNumber}).Set(5);
    a.Reg(2).Mem("EA_ZONE").Mem("gMainMenu").Mem("mMenuDataManagerInstance").Set(6);
    // The manager counts hidden entries and header clips. The rail only
    // counts visible options, so map that ordinal before activating.
    const auto skip = a.Label(), loop = a.Label(), next = a.Label(), found = a.Label();
    a.Int(0).Reg(6).S("GetNumMenuItemsInCurrentMenu").Op({K::kCallMethod}).Set(7);
    a.Int(0).Set(8);
    a.Int(0).Set(9);
    a.Reg(2).Mem("EA_ZONE").Mem("gMainMenu").Mem("mCurrentMenuHolder").Set(10);
    a.Bind(loop);
    a.Reg(8).Reg(7).Op({K::kLess,K::kNot});
    a.Branch(K::kIf,skip);
    a.Reg(10).S("mcMenuItem").Reg(8).Op({K::kAdd,K::kGetMember}).Set(11);
    a.Int(0).Reg(11).S("IsVisible").Op({K::kCallMethod,K::kNot});
    a.Branch(K::kIf,next);
    a.Int(0).Reg(11).S("IsHeader").Op({K::kCallMethod});
    a.Branch(K::kIf,next);
    a.Reg(9).Reg(5).Op({K::kEquals});
    a.Branch(K::kIf,found);
    a.Reg(9).Op({K::kIncrement}).Set(9);
    a.Bind(next);
    a.Reg(8).Op({K::kIncrement}).Set(8);
    a.Branch(K::kJump,loop);
    a.Bind(found);
    a.Reg(8).Int(1).Reg(6).CallPop("SetCurrentMenuItemByIndex");
    a.Int(0).Reg(2).Mem("EA_ZONE").Mem("gMainMenu").CallPop("UpdateHighighlight");
    // A direction or hover the overlay mapped (menu_kbm::TakeSelectRequest) only moves the
    // selection: one move in place of stepping through the items between.
    a.S("RSgrid:?select").Op({0x26});
    CoopAllowed(a);
    a.Branch(K::kIf,skip);
    a.Reg(4).Int(1).Reg(6).CallPop("ActivateCurrentMenuItem");
    a.Bind(skip);
    a.Op({K::kUndefined,K::kReturn});
    a.Bind(lobby);
    // Release focus and play the normal single screen-link selection cue.
    for (const char* method : {"OnPreActivateMenuWithScreenLink", "OnActivateMenuWithScreenLink"})
      a.Reg(4).Int(1).Reg(2).Mem("EA_ZONE").Mem("gMainMenu").CallPop(method);
    // Same login gate and arguments as OSDK_LOBBY in mainmenuitems.
    a.S("selectedFilterId").S("default").Int(1).Op({K::kInitObject});
    a.Reg(2).Mem("gLoadRoomListCb").Reg(4);
    a.Int(3).Reg(2).CallPop("gLoginMenuAction").Op({K::kUndefined,K::kReturn});
    a.Bind(other);
    a.Reg(3).Int(1).Reg(1).S("rsOriginalEvent").Op({K::kCallMethod,K::kReturn});
    a.End(fn);
    a.Op({K::kSetMember});
    a.Reg(3).Int(1).Reg(2).CallPop("gMenuLoadedCb");

    // Save & Join goes through the same SaveLoadManager as Edit Rosters.
    const auto started = a.Label();
    a.Reg(2).Mem("rsRosterTimer").Op({K::kUndefined,K::kEquals,K::kNot});
    a.Branch(K::kIf,started);
    a.Reg(2).S("rsRosterTimer").Int(250);
    const auto tick = a.Begin({},3);
    const auto done = a.Label();
    a.S("RSgrid:?saveRoster").Op({0x26});
    CoopAllowed(a);
    a.Op({K::kNot});
    a.Branch(K::kIf,done);
    for (const char* method : {"OnPreActivateMenuWithScreenLink", "OnActivateMenuWithScreenLink"}) {
      a.Int(0).Reg(2).Mem("gSLM").S("GetLeadControllerID").Op({K::kCallMethod});
      a.Int(1).Reg(2).Mem("EA_ZONE").Mem("gMainMenu").CallPop(method);
    }
    a.S("opType").Var("SaveLoadManager").Mem("OPERATION_SAVE");
    a.S("saveGroup").Reg(2).Mem("SaveLoad").Mem("eSaveGroupType").Mem("ROSTERS");
    a.S("bBackout").Op({K::kTrue});
    a.S("backoutCB");
    const auto cb = a.Begin({},3);
    a.S("RSgrid:rosterDone").Op({0x26});
    a.End(cb);
    a.Int(4).Op({K::kInitObject}).Int(1).Reg(2).Mem("gSLM").CallPop("SaveLoadOp");
    a.Bind(done);
    a.End(tick);
    a.Int(2).CallFn("setInterval").Op({K::kSetMember});
    a.Bind(started);
  });
  return FinishScript(file,at,a);
}

// The stock list assigns a slot name immediately before opening its keyboard.
// Change only that suggestion, leaving slot creation and confirmation intact.
Bytes WithRosterName(const Bytes &original) {
  AptFile file(original);
  Require(file, {"showVirKB","m_filename","executeSave"}, "save list");
  const size_t at = file.Aligned();
  Script a(file,at);
  RunOnce(a,true,5,[&] {
    const auto done = a.Label();
    a.S("RSgrid:?rosterName").Op({0x26});
    CoopAllowed(a);
    a.Set(4);
    a.Reg(4).Op({K::kNot});
    a.Branch(K::kIf,done);
    a.Reg(3).S("rsName").Reg(4).Op({K::kSetMember});
    a.Reg(3).S("rsKeyboard").Reg(3).Mem("showVirKB").Op({K::kSetMember});
    a.Reg(3).S("showVirKB");
    const auto fn = a.Begin({},3);
    a.Var("THIS_MOVIE").S("m_filename").Var("THIS_MOVIE").Mem("rsName").Op({K::kSetMember});
    a.Int(0).Var("THIS_MOVIE").CallPop("rsKeyboard");
    a.End(fn);
    a.Op({K::kSetMember});
    a.Bind(done);
  });
  return FinishScript(file,at,a);
}
