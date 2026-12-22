// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

// Community > Leaderboards: the player card left of the board shows the row the
// cursor is on. The screen's PlayerSummaryDataWrapper hands the card the row's
// cells in column order ({property, value} per column, the Blaze server's
// StatsComponent: # Player Status Rank Elo W L GP); the card's own lookup by
// property (EA's stat ids) finds none of ours. _loadUserAttributes is
// rewritten in its own body to read the cells by position: gamertag, record
// W-L, rank "All-Star (#2)", Elo, games played (in the skill row), no DNF
// row or versus level, and the rank badge (artAssets/ranks/<rank>.swf, see
// WriteRankIcons) loaded into a clip in the empty bottom right of the card
// (card coordinates: centred, 302 x 380). Its new strings take
// the records of trace texts and of the stat-id names only the old body read
// (the class statics keep being assigned, under the new names, unused).
// Push byte (B5) is signed: each below 128. The 256 px art at 38%.
constexpr uint8_t kBadgeX = 40, kBadgeY = 72, kBadgeScale = 38;
Bytes WithRankCard(const Bytes &original) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(),
                          [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(),
                               [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end())
    throw std::runtime_error("player card scripts missing");
  auto actions = Unpack(apt->bytes), pool = Unpack(constants->bytes);
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x06, "Constructor()"}, {0x09, "_visible"}, {0x0A, "mcPlayerData"},
           {0x0B, "mcVersus"}, {0x10, "_initLabels()"}, {0x12, "text"},
           {0x1A, "rank_points_txt"}, {0x1C, "skill_txt"}, {0x1E, "didNotFinish_txt"},
           {0x23, "mData"}, {0x28, "_loadUserAttributes() 3"}, {0x29, "currentLevel_txt"},
           {0x2A, "ENUM_SKILL"}, {0x2B, "maxLevel_txt"}, {0x2C, "/"}, {0x2D, "MAX_SKILL_VALUE"},
           {0x2F, "gamerTag_txt"}, {0x30, "recordData_txt"}, {0x31, "ENUM_WINS"}, {0x32, "-"},
           {0x33, "ENUM_LOSSES"}, {0x34, "ENUM_OT_LOSSES"}, {0x36, "rankData_txt"},
           {0x38, "rpointsData_txt"}, {0x3A, "skillData_txt"}, {0x3B, "notfinishData_txt"},
           {0x3F, "value"}, {0x41, "Shutdown()"}, {0x42, "Shutdown() no more reference"}}) {
    const size_t record = 32 + index * 8;
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() ||
        length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected player card dictionary");
  }
  // The body starts with trace("_loadUserAttributes() 3"); before it, the
  // function's header (register count, flags, body size) and marker.
  const Bytes head = {0x98, 0x76, 0x54, 0x32, 0x12, 0x34, 0x56, 0x78,
                      0xA2, 0x28, 0x5A, 0xB9, 0x01, 0xB2, 0x07};
  const auto found = std::search(actions.begin(), actions.end(), head.begin(), head.end());
  if (found == actions.end() ||
      std::search(found + 1, actions.end(), head.begin(), head.end()) != actions.end())
    throw std::runtime_error("player card _loadUserAttributes not found");
  const size_t body = size_t(found - actions.begin()) + 8, header = body - 28;
  constexpr size_t kSize = 0x129;
  if (body % 4 || body < 28 || Word(actions, header + 16) != kSize || actions[header + 9] != 2 ||
      actions[header + 11] != 0x29)
    throw std::runtime_error("unexpected player card _loadUserAttributes");
  // Registers: 1 this (preloaded), 2 mData, 3 the badge clip.
  Asm a(body);
  const auto cell = [&](uint8_t column) { // mData[column].value
    a({0xB9, 0x02});
    if (column < 2)
      a({uint8_t(0x59 + column)});
    else
      a({0xB5, column});
    a({0x4E, 0xAF, 0x3F});
  };
  const auto text = [&](uint8_t field) { // this.mcPlayerData[field], "text"
    a({0xB9, 0x01, 0xAF, 0x0A, 0xAF, field, 0xA2, 0x12});
  };
  a({0xB9, 0x01, 0xAF, 0x23});
  a.Store(2);
  text(0x2F), cell(1), a({0x4F});
  text(0x30), cell(5), a({0xA2, 0x32, 0x47}), cell(6), a({0x47, 0x4F});
  text(0x36), cell(3), a({0xA2, 0x10, 0x47}), cell(0), a({0x47, 0xA2, 0x41, 0x47, 0x4F});
  text(0x1A), a({0xA2, 0x34, 0x4F});
  text(0x38), cell(4), a({0x4F});
  text(0x1C), a({0xA2, 0x42, 0x4F});
  text(0x3A), cell(7), a({0x4F});
  for (const uint8_t hidden : {uint8_t(0x1E), uint8_t(0x3B)})
    a({0xB9, 0x01, 0xAF, 0x0A, 0xAF, hidden, 0xA2, 0x09, 0x74, 0x4F});
  a({0xB9, 0x01, 0xAF, 0x0B, 0xA2, 0x09, 0x74, 0x4F});
  // r3 = this.createEmptyMovieClip("mcRankIcon", 50) (a new one replaces the
  // last, as ImageLoader does); at (kBadgeX, kBadgeY), scaled;
  // r3.loadMovie("artAssets/ranks/" + rank + ".swf"); return.
  a({0xB5, 50, 0xA2, 0x2C, 0xB5, 0x02, 0xB9, 0x01, 0xA2, 0x29, 0x52});
  a.Store(3);
  a({0xB9, 0x03, 0xA2, 0x2A, 0xB5, kBadgeX, 0x4F,
     0xB9, 0x03, 0xA2, 0x2D, 0xB5, kBadgeY, 0x4F,
     0xB9, 0x03, 0xA2, 0x31, 0xB5, kBadgeScale, 0x4F,
     0xB9, 0x03, 0xA2, 0x33, 0xB5, kBadgeScale, 0x4F, 0xA2, 0x28});
  cell(3);
  a({0x47, 0xA2, 0x06, 0x47, 0x5A, 0xB9, 0x03, 0xB2, 0x2B, 0x76, 0x3E});
  const Bytes code = a.Finish(kSize);
  if (code.size() > actions.size() - body) // a _mods copy may cut the function short
    throw std::runtime_error("player card function runs past the script");
  std::copy(code.begin(), code.end(), actions.begin() + body);
  actions[header + 9] = 4;
  // customlibrary defines the same class first, and the card only defines it
  // `if (!game.custom.leaderboardSummaryCard.LeaderboardPlayerCard)`: always
  // (pop, push false in place of not, not), so this version is the one in use.
  const Bytes guard = {0xAF, 0x04, 0xAF, 0x05, 0x12, 0x12, 0x9D};
  const auto test = std::search(actions.begin(), actions.end(), guard.begin(), guard.end());
  if (test == actions.end() ||
      std::search(test + 1, actions.end(), guard.begin(), guard.end()) != actions.end())
    throw std::runtime_error("player card class guard not found");
  test[4] = 0x17, test[5] = 0x74;
  for (const auto &[index, value] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x28, "artAssets/ranks/"}, {0x06, ".swf"}, {0x10, " (#"}, {0x41, ")"},
           {0x34, "Elo Rating:"}, {0x42, "Games Played:"}, {0x29, "createEmptyMovieClip"},
           {0x2B, "loadMovie"}, {0x2C, "mcRankIcon"}, {0x2A, "_x"}, {0x2D, "_y"},
           {0x31, "_xscale"}, {0x33, "_yscale"}}) {
    Store(pool, 32 + index * 8 + 4, uint32_t(pool.size()));
    pool.insert(pool.end(), value, value + std::strlen(value) + 1);
  }
  apt->bytes = Pack(actions);
  constants->bytes = Pack(pool);
  return Repack(original, entries);
}

// The online player card (Team Play lobby header, the lobby's selected player,
// View Sessions): online/client/profile/otp_card.cpp answers its stat attributes with the
// player's Team Play line, points in the rank attribute and the player level
// (1..100) in the skill level one. Its _Initialize labels those two with
// ltxt("OSDK_CLUBS_COL_RANK") ("Rank") and ltxt("TXT_ONLINE_VS_LVL") ("LVL"):
// the ltxt calls become no-ops (push 0, pop) and the two keys, read nowhere
// else, become the labels themselves.
// The EASHL post-game progress screen (proprogressreportscreen.big; covered by the overlay's level card,
// online/client/profile/level_card.h) goes on to the post-game menu instead of the seasons progress screen: that screen
// asks for season data no server keeps and only ever shows POPUP_SEASONS_DATA_FAILED ("failed to load
// season data", OK -> the post-game menu). The close callback it sets, mOnCloseComplete =
// Delegate.Create(this, _AdvanceToSeasonProgress, "::_AdvanceToSeasonProgress"), takes the screen's own
// _AdvanceToPauseMenu (clearStack, push blank, changeMainScreen(SCREEN.PAUSE.MENU)) and its name instead:
// two constant indexes, same length.
Bytes WithoutSeasonProgress(const Bytes &original) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(), [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(), [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end()) throw std::runtime_error("progress report scripts missing");
  auto actions = Unpack(apt->bytes);
  const auto pool = Unpack(constants->bytes);
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x15e, "::_AdvanceToPauseMenu"}, {0x15f, "_AdvanceToPauseMenu"},
           {0x160, "::_AdvanceToSeasonProgress"}, {0x161, "_AdvanceToSeasonProgress"}}) {
    const size_t record = 32 + index * 8;
    if (record + 8 > pool.size()) throw std::runtime_error("unexpected progress report dictionary");
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() || length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected progress report dictionary");
  }
  // PushConstW 'mOnCloseComplete' #0x14e, PushConstW '::_AdvanceToSeasonProgress' #0x160,
  // PushRegister r1, PushConstW '_AdvanceToSeasonProgress' #0x161
  static const uint8_t kFrom[] = {0xA3, 0x01, 0x4E, 0xA3, 0x01, 0x60, 0xB9, 0x01, 0xA3, 0x01, 0x61};
  const auto at = std::search(actions.begin(), actions.end(), std::begin(kFrom), std::end(kFrom));
  if (at == actions.end() || std::search(at + 1, actions.end(), std::begin(kFrom), std::end(kFrom)) != actions.end())
    throw std::runtime_error("season progress delegate not found once");
  at[5] = 0x5E;   // '::_AdvanceToPauseMenu' #0x15e
  at[10] = 0x5F;  // '_AdvanceToPauseMenu' #0x15f
  apt->bytes = Pack(actions);
  return Repack(original, entries);
}

Bytes WithOtpPlayerCard(const Bytes &original) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(),
                          [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(),
                               [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end())
    throw std::runtime_error("online player card scripts missing");
  auto actions = Unpack(apt->bytes), pool = Unpack(constants->bytes);
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x11, "ltxt"}, {0x14, "TXT_ONLINE_VS_LVL"}, {0x15, "OSDK_CLUBS_COL_RANK"}}) {
    const size_t record = 32 + index * 8;
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() ||
        length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected online player card dictionary");
  }
  // push key; ltxt(key) is: push 1, push r2 (this screen's library), push
  // "ltxt", call method.
  for (const uint8_t key : {uint8_t(0x14), uint8_t(0x15)}) {
    const Bytes call = {0xA2, key, 0x5A, 0xB9, 0x02, 0xA2, 0x11, 0x52};
    const auto found = std::search(actions.begin(), actions.end(), call.begin(), call.end());
    if (found == actions.end() ||
        std::search(found + 1, actions.end(), call.begin(), call.end()) != actions.end())
      throw std::runtime_error("online player card label not found");
    const Bytes none = {0x59, 0x17, 0x59, 0x17, 0x59, 0x17};
    std::copy(none.begin(), none.end(), found + 2);
  }
  for (const auto &[index, value] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x14, "LVL"}, {0x15, "PTS"}}) {
    Store(pool, 32 + index * 8 + 4, uint32_t(pool.size()));
    pool.insert(pool.end(), value, value + std::strlen(value) + 1);
  }
  apt->bytes = Pack(actions);
  constants->bytes = Pack(pool);
  return Repack(original, entries);
}
