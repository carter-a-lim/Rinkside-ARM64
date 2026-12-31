// Populate a new offline dynasty before its first league reader builds player caches.
// Player, ratings and equipment IDs in the league are independent of roster IDs.
#include "offline/franchise/career_roster.h"
#include "generated/default/nhllegacy_init.h"
#include "online/client/gm-connected/gmc32.h"
#include "shared/rosters/guest_roster.h"
#include "shared/rosters/tdb.h"

#include <rex/logging.h>
#include <atomic>
#include <algorithm>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nhl::career {
namespace {
using namespace tdb;
bool pending = false;
std::atomic<int> staleRookies{0};
using Index = std::unordered_map<int, int>;

struct Rows : View {
  Rows(Db& db, const char* tag) : View{&db, db.find(tag)} {
    if (!t || !t->rec_len || Be16(db.bytes->data() + t->start + 24))
      throw std::runtime_error(std::string("Expected dense table ") + tag);
  }
  int size() const { return t->rows; }
  int add() {
    if (size() >= t->room) throw std::runtime_error(t->tag + " full");
    int row = t->rows++;
    std::memset(Rec(*db, *t, row), 0, t->rec_len);
    return row;
  }
  Index by(const char* tag) const {
    Index result;
    for (int i = 0; i < size(); ++i) result[get(i, tag)] = i;
    return result;
  }
  void sortByKey() {
    auto index = by("qEfv");
    if (index.size() != size()) throw std::runtime_error("Duplicate key in " + t->tag);
    std::vector<int> keys;
    for (auto [k, unused] : index) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    const auto bytes = t->rec_len;
    std::vector<uint8_t> ordered(bytes * size());
    for (int i = 0; i < size(); ++i)
      std::memcpy(ordered.data() + bytes * i, Rec(*db, *t, index.at(keys[i])), bytes);
    std::memcpy(Rec(*db, *t, 0), ordered.data(), ordered.size());
  }
  // Exhibition fields share tags with the equivalent league fields. Never copy
  // club keys (the NCAA and ECHL don't have simulation teams) or biased IDs.
  int copy(const Rows& from, int src, int key) {
    int row = add();
    for (const auto& [tag, field] : from.t->fields) {
      if (tag == "BSXd" || tag == "zIBw" || !t->fields.contains(tag)) continue;
      auto& dest = t->fields.at(tag);
      if (field.is_string()) {
        if (!dest.is_string() || field.bits != dest.bits || (field.offset | dest.offset | field.bits) % 8)
          throw std::runtime_error("Incompatible text " + tag);
        std::memcpy(Rec(*db, *t, row) + dest.offset / 8, Rec(*from.db, *from.t, src) + field.offset / 8, field.bits / 8);
      } else {
        auto v = from.get(src, tag.c_str());
        if (!fits(tag.c_str(), v)) throw std::runtime_error("Incompatible value " + tag);
        set(row, tag.c_str(), v);
      }
    }
    set(row, "qEfv", key);
    return row;
  }
};

// Each group is current / start / effective / modifier, from nhlng-meta.xml.
// Initialize all three views of an attribute, with neutral modifiers (bias 16).
constexpr const char* skater[] = {
    "HvjeJpUsPGuJIJNK", "gUByXHHOKErghcWL", "KrwVWOCiVjiIlvpX", "ujcWXxsaciSpEcqO", "ShqXagijmkToIeHi",
    "VlLdldlDvmdZxcMS", "YqOXpgeTCXowehgr", "TUtyUHLOpEHgKcaf", "seUBEfcNcjNeShRc", "kIjDDQVRXaGfmvxh",
    "ckxFgcbrmnjxAROy", "DCvJEZFZhCFnKuUY", "oskOIVcagpBxOnpr", "fRaZhNASZcuOSKlV", "pyYqYMIaTPOpbNGW",
    "POYrrrSIIqaewehx", "YqXzGscbFZevguhB", "bEdAFAzblRFfKXGw", "KQBBWULbovPBmliu", "iCvNJTIJRvMfAoNg",
    "zRrSnthstidWXQId", "oRUdhDkxSAaeuGiB", "OTvpmLdDkAlNqmQu", "oiswUaKyKpCEMbnT", "ObeEZAookfUWPTFd", nullptr};
constexpr const char* goalie[] = {
    "vcIlZTAdrdwCaeYy", "mshmQfleiNtBTqlx", "DTrqdMXiHSfdupvt", "ejuxEYKpiCGWXBKm", "KzvQABscDcWIivZa",
    "LMNxFPXKcTFgBeIp", "nMNRNQPedNNiCDyp", "fdgBpXbdiytJzZqr", "seUBEfcNcjNeShRc", "kIjDDQVRXaGfmvxh",
    "SiKHIwxhSvDkVUon", "oskOIVcagpBxOnpr", "UqhPbeXlHkMrOhzN", "fRaZhNASZcuOSKlV", "oLxjiBqrpQYfAPXR",
    "pyYqYMIaTPOpbNGW", "NhuqCNIcWXTqHSkU", "bEdAFAzblRFfKXGw", "miXHNToLNrgtEAtm", "oRUdhDkxSAaeuGiB", nullptr};

struct Ratings {
  Rows source, gear, ai, kit;
  Index player, equipment, league;
  bool goal;
  Ratings(Db& r, Db& d, bool g)
      : source(r, g ? "yuHm" : "yvSd"), gear(r, g ? "lVMf" : "ajmx"),
        ai(d, g ? "kPCA" : "wiLv"), kit(d, g ? "lqNn" : "CwnF"),
        player(source.by("zIBw")), equipment(gear.by("zIBw")), league(ai.by("qEfv")), goal(g) {}

  void insert(int id, int key) {
    int i = ai.copy(source, player.at(id), key);
    kit.copy(gear, equipment.at(id), key);
    league[key] = i;
    for (auto group = goal ? goalie : skater; *group; ++group) {
      std::string tags(*group);
      auto v = ai.get(i, tags.substr(0, 4).c_str());
      ai.set(i, tags.substr(4, 4).c_str(), v);
      ai.set(i, tags.substr(8, 4).c_str(), v);
      ai.set(i, tags.substr(12, 4).c_str(), 16);
    }
    ai.set(i, "FUWe", 0); // overall is calculated by the league
    if (goal) ai.set(i, "mLWv", 16);
  }

  void growth(int id, int key, int age) {
    int src = player.at(id), dst = league.at(key);
    int tier = int(source.get(src, "AMoQ")) - 1;
    if (tier < 0 || tier > 9) return;
    for (auto tag : {"AMoQ", "feBm", "EsZw", "LbnH", "hozt"}) ai.set(dst, tag, source.get(src, tag));
    int ovr = source.get(src, "FUWe"), pot = source.get(src, "koEt");
    // Some inherited cards have 41 POT even at 70+ OVR. Use the tier's
    // lower bound for young players only, never decrease a current rating.
    constexpr int floors[] = {93, 87, 83, 80, 77, 74, 71, 68, 65, 36};
    if (pot < ovr) pot = age <= 23 ? std::max(ovr, floors[tier] - 36) : ovr;
    ai.set(dst, "koEt", pot);
  }
};
// The stock setup can reuse the last CHL keys for unattached prospects, and
// then reuse one key for many generated prospects. Their ratings and equipment
// are written in bio order within each position group. Preserve any key used
// by an NHL or AHL lineup. Juniors only carry a club on the bio.
int UniqueKeys(Db& db, Rows& bio, Ratings& skaters, Ratings& goalies) {
  Rows remap(db, "kKzq");
  int next = 0;
  for (int i = 0; i < bio.size(); ++i) next = std::max(next, 1 + int(bio.get(i, "qEfv")));
  Rows lineups(db, "rgQY");
  Index assigned, keep;
  for (int i = 0; i < lineups.size(); ++i) assigned[lineups.get(i, "TWSX")] = lineups.get(i, "BSXd");
  for (int i = 0; i < bio.size(); ++i) {
    int key = bio.get(i, "qEfv"), team = int(bio.get(i, "BSXd")) - 1;
    if (!keep.contains(key) || (assigned.contains(key) && assigned.at(key) == team)) keep[key] = i;
  }
  int skaterRow = 0, goalieRow = 0, changed = 0;
  for (int i = 0; i < bio.size(); ++i) {
    int key = bio.get(i, "qEfv");
    bool g = bio.get(i, "aljv") == 4;
    auto& stats = g ? goalies : skaters;
    int j = g ? goalieRow++ : skaterRow++;
    if (j >= stats.ai.size() || j >= stats.kit.size() ||
        stats.ai.get(j, "qEfv") != key || stats.kit.get(j, "qEfv") != key)
      throw std::runtime_error("Unexpected league player order");
    if (keep.at(key) == i) continue;
    if (next >= bio.t->room) throw std::runtime_error("No free player key");
    bio.set(i, "qEfv", next);
    stats.ai.set(j, "qEfv", next);
    stats.kit.set(j, "qEfv", next);
    for (int m = 0; m < remap.size(); ++m)
      if (remap.get(m, "qFky") == key && remap.get(m, "qEfv") == bio.get(i, "zIBw"))
        remap.set(m, "qFky", next);
    ++next;
    ++changed;
  }
  if (changed) {
    skaters.league = skaters.ai.by("qEfv");
    goalies.league = goalies.ai.by("qEfv");
    REXLOG_INFO("[career-roster] separated {} duplicate prospect keys", changed);
  }
  return next;
}

// The CPU drafts from leaguerookiedata, built before the roster import. A
// draftable bio alone never reaches this list. The stock setup can also put
// several prospects under one player ID and price them on the old ratings.
void DraftBoard(Db& db, Rows& bio, Ratings& skaters, Ratings& goalies, int year) {
  Rows board(db, "cpwZ");
  auto players = bio.by("qEfv");
  Index boardRow;
  int used = 0;
  for (int i = 0; i < board.size(); ++i) {
    int key = board.get(i, "qFky");
    if (!players.contains(key) || boardRow.contains(key)) continue;
    int b = players.at(key);
    if (bio.get(b, "WBbd") || !bio.get(b, "QPrV") || bio.get(b, "uWgv")) continue;
    if (i != used) std::memcpy(Rec(db, *board.t, used), Rec(db, *board.t, i), board.t->rec_len);
    boardRow[key] = used++;
  }
  board.t->rows = used;

  // Match the native board's value range. Keep scouting error separate from
  // true upside. Readiness breaks ties between prospects with similar ceilings.
  struct Candidate { int row, value; };
  std::vector<Candidate> candidates;
  for (int i = 0; i < bio.size(); ++i) {
    if (!bio.get(i, "QPrV") || bio.get(i, "WBbd") || bio.get(i, "uWgv")) continue;
    int key = bio.get(i, "qEfv"), first = bio.get(i, "WzKY");
    if (!boardRow.contains(key) && (first > year || first < year - 3)) continue;
    auto& r = bio.get(i, "aljv") == 4 ? goalies : skaters;
    int id = int(bio.get(i, "zIBw")) - 1;
    if (!r.player.contains(id) && boardRow.contains(key)) continue;
    int pot = 36 + r.ai.get(r.league.at(key), "koEt");
    int ovr = r.player.contains(id) ? 36 + r.source.get(r.player.at(id), "FUWe") : 60;
    int base = pot >= 87 ? 610 + (pot - 87) * 45 : pot >= 83 ? 300 + (pot - 83) * 65 :
               pot >= 78 ? 100 + (pot - 78) * 35 : pot >= 73 ? 35 + (pot - 73) * 10 : 15;
    int value = base + (ovr - 60) * (pot >= 78 ? 3 : 1);
    candidates.push_back({i, std::clamp(value, 5, 999)});
  }
  std::stable_sort(candidates.begin(), candidates.end(), [](auto a, auto b) { return a.value > b.value; });
  for (auto [i, value] : candidates) {
    int key = bio.get(i, "qEfv"), pos = bio.get(i, "aljv");
    bool fresh = !boardRow.contains(key);
    if (fresh && board.size() == board.t->room) continue;
    int row = fresh ? board.add() : boardRow.at(key);
    auto& r = pos == 4 ? goalies : skaters;
    int ai = r.league.at(key);
    if (fresh) {
      int league = int(bio.get(i, "MHEA")) - 1;
      // Scout regions: WHL, OHL, QMJHL, US, Germany, Czechia, Swiss,
      // Finland, Sweden, Russia, other European leagues.
      int region = league == 11 ? 0 : league == 9 ? 1 : league == 10 ? 2 : league == 17 ? 3 :
                   league >= 4 && league <= 6 ? league : league == 3 ? 7 : league == 2 ? 8 :
                   league == 18 ? 9 : 10;
      board.set(row, "qFky", key);
      board.set(row, "MHEA", region);
      board.set(row, "xeZV", 64); // signed with a -64 bias
      board.set(row, "eOby", 50);
      board.set(row, "woBh", r.ai.get(ai, "koEt") >= 93 - 36);
    }
    board.set(row, "aljv", pos);
    board.set(row, "SzZf", pos == 0 ? 0 : pos <= 2 ? 1 : pos - 1);
    board.set(row, "QePq", r.ai.get(ai, "sFgQ") + (pos == 4 ? 10 : 0));
    board.set(row, "upHT", 256 + value); // signed with a -256 bias
  }
  REXLOG_INFO("[career-roster] draft board {} returning, {} added", used, board.size() - used);
}

enum class Stage { Clubs, Europe, Final };

void Apply(Db& r, Db& d, Stage stage) {
  const bool seed = stage != Stage::Final;
  Rows teams(r, "ttOk"), players(r, "cPbu"), bio(d, "MMxP"), states(d, "WRGI");
  Index clubs;
  for (int i = 0; i < teams.size(); ++i) clubs[teams.get(i, "qEfv")] = teams.get(i, "jjMx");
  if (clubs[768] != 18 || clubs[736] != 17) return;
  int season = 0;
  for (int i = 0; i < states.size(); ++i)
    if (!states.get(i, "IjBZ") && states.get(i, "zXpZ") == 13) season = int(states.get(i, "XfbS")) - 1900;
  if (seed) {
    // Before the game publishes state 13, it has already allocated the club players.
    // Use Legacy's opening season for initial eligibility only.
    if (bio.size() == 0 || (stage == Stage::Clubs && Rows(d, "cpwZ").size())) return;
    season = 115;
  }
  if (season <= 0 || season > 250) throw std::runtime_error("Missing first season");
  Ratings skaters(r, d, false), goalies(r, d, true);
  auto existing = bio.by("zIBw"); // roster id plus one, zero is a fictional player
  int next = UniqueKeys(d, bio, skaters, goalies);
  // Custom-player setup sometimes reserves a key but omits the bio, AI
  // and gear. Restore the actual junior at that key before Europe starts
  // allocating at the bio count. The last reservation can be above max(key).
  if (stage == Stage::Clubs) {
    Rows remap(d, "kKzq"), leagueTeams(d, "sbGR");
    auto used = bio.by("qEfv"), roster = players.by("zIBw"), clubRows = leagueTeams.by("gXCm");
    int restored = 0;
    for (int m = 0; m < remap.size(); ++m) {
      const int key = remap.get(m, "qFky"), id = int(remap.get(m, "qEfv")) - 1;
      if (used.contains(key)) {
        if (bio.get(used.at(key), "zIBw") != id + 1) throw std::runtime_error("Conflicting custom player");
        continue;
      }
      if (!roster.contains(id) || existing.contains(id + 1) || key >= bio.t->room)
        throw std::runtime_error("Invalid custom player reservation");
      const int i = roster.at(id), club = int(players.get(i, "BSXd")) - 1;
      if (!players.get(i, "NYKk") || !clubRows.contains(club) || !clubs.contains(club) ||
          clubs.at(club) < 9 || clubs.at(club) > 11)
        throw std::runtime_error("Unexpected missing custom player outside juniors");
      const int team = leagueTeams.get(clubRows.at(club), "qEfv");
      const int b = bio.copy(players, i, key);
      auto& stats = players.get(i, "aljv") == 4 ? goalies : skaters;
      stats.insert(id, key);
      bio.set(b, "zIBw", id + 1);
      bio.set(b, "BERR", 1); // custom player, independent of position
      bio.set(b, "BSXd", team + 1);
      bio.set(b, "yNbZ", team + 1);
      bio.set(b, "MHEA", clubs.at(club) + 1);
      bio.set(b, "NfFp", 4);
      bio.set(b, "ojmP", players.get(i, "tRVs"));
      if (!players.get(i, "WBbd") && !players.get(i, "Ujcc") && !players.get(i, "uWgv")) {
        const int month = players.get(i, "pLKJ"), day = players.get(i, "iwsK");
        bio.set(b, "QPrV", 1);
        bio.set(b, "WzKY", players.get(i, "dnFq") + 18 + (month > 8 || (month == 8 && day >= 15)));
        bio.set(b, "QwoG", 1);
        if (!bio.get(b, "GDhI")) bio.set(b, "GDhI", 1);
        bio.set(b, "yvUt", 1);
      }
      used[key] = existing[id + 1] = b;
      next = std::max(next, key + 1);
      ++restored;
    }
    if (restored) {
      for (auto* rows : {&bio, &skaters.ai, &skaters.kit, &goalies.ai, &goalies.kit}) rows->sortByKey();
      existing = bio.by("zIBw");
      skaters.league = skaters.ai.by("qEfv");
      goalies.league = goalies.ai.by("qEfv");
      REXLOG_INFO("[career-roster] restored {} reserved junior records", restored);
    }
    if (next != bio.size()) throw std::runtime_error("Unresolved gaps in club player keys");
  }
  int rights = 0, pool = 0, echl = 0, growth = 0, added = 0;
  for (int i = 0; i < players.size(); ++i) {
    // A player who is inactive in exhibition can still be on a GM club.
    // Sync that player's growth only. Never add an inactive player or change their contract.
    bool active = players.get(i, "NYKk") != 0;
    int id = players.get(i, "zIBw"), club = int(players.get(i, "BSXd")) - 1;
    int league = clubs.contains(club) ? clubs.at(club) : -1;
    if (league == 16 || league == 19) continue;
    int owner = players.get(i, "WBbd"); // 0 = unowned, 1..32 = NHL
    bool owned = owner > 0 && owner <= 32;
    int year = players.get(i, "dnFq"), age = season - year;
    int month = players.get(i, "pLKJ"), day = players.get(i, "iwsK");
    int eligible = year + 18 + (month > 8 || (month == 8 && day >= 15));
    bool college = league == 18;
    bool junior = (league >= 9 && league <= 11) || club == 251; // Penticton is an expansion slot
    bool draft = (college || junior) && !owner && !players.get(i, "Ujcc") && !players.get(i, "uWgv") &&
                 age >= 15 && age <= 19 && !players.get(i, "GDhI");
    bool goalie = players.get(i, "aljv") == 4;
    auto& ratings = goalie ? goalies : skaters;
    auto it = existing.find(id + 1);
    bool insert = it == existing.end();
    if (!active && insert) continue;
    // Keep all rights, including unsigned prospects the stock import misses
    // when their roster link is unavailable or a European club is not simulated.
    // CHL and unattached players have already had their native pass. Include
    // missing ones before the live player list is built. Europe runs later.
    if (seed && !insert) continue;
    if (stage == Stage::Clubs && !(college || league == 17 || junior || club == -1)) continue;
    if (insert && !draft && !owned) continue;
    int b;
    if (insert) {
      if (bio.size() >= bio.t->room - 512 || next >= bio.t->room) throw std::runtime_error("Draft reserve exhausted");
      const int newKey = next++;
      b = bio.copy(players, i, newKey);
      bio.set(b, "zIBw", id + 1);
      bio.set(b, "BERR", 0);
      bio.set(b, "NfFp", 4);
      bio.set(b, "ojmP", players.get(i, "tRVs"));
      ratings.insert(id, newKey);
      existing[id + 1] = b;
      ++added;
    } else {
      b = it->second;
    }
    int key = bio.get(b, "qEfv");
    if (ratings.player.contains(id) && ratings.league.contains(key)) {
      ratings.growth(id, key, age);
      ++growth;
    }
    if (!active) continue;
    // Do not move a signed player between clubs. A farm club over its player
    // limit can leave a signed player unattached, and unsigned farm players
    // can be assigned artificial one-year deals by the stock setup.
    if (!insert && (!owned || (bio.get(b, "WBbd") && bio.get(b, "WBbd") != owner))) continue;
    if (owned) {
      bio.set(b, "WBbd", owner);
      bio.set(b, "QPrV", 0);
      for (auto tag : {"WzKY", "Ujcc", "WfTt", "uWgv"}) bio.set(b, tag, players.get(i, tag));
      if (players.get(i, "Ujcc") && !players.get(i, "uWgv") && owner == 32)
        bio.set(b, "uWgv", owner); // roster draft team is five bits with a -1 bias
      bool contract = players.get(i, "QwoG") == 1 && players.get(i, "GDhI");
      bio.set(b, "QwoG", contract ? 1 : 2);
      for (auto tag : {"GDhI", "dhKk", "DVoL", "gHmt", "IrlK", "IzRv", "xdoJ", "yvUt"})
        bio.set(b, tag, players.get(i, tag));
    }
    if (!insert) continue;
    // Legacy uses zero-based month/day and a first eligible year since 1900.
    // A clubless prospect is status 1, not an unrestricted free agent.
    if (draft) bio.set(b, "QwoG", 2);
    bio.set(b, "QPrV", draft);
    bio.set(b, "MHEA", 0);
    bio.set(b, "yNbZ", 0);
    if (draft) {
      bio.set(b, "WzKY", eligible);
      if (college) {
        // Native US prospects use league 17 / club 153, both biased by one.
        bio.set(b, "MHEA", 18);
        bio.set(b, "yNbZ", 154);
        ++pool;
      } else {
        bio.set(b, "MHEA", club == 251 ? 12 : league + 1);
      }
    } else if (league == 17) {
      ++echl;
    } else if (college) {
      ++rights;
    }
  }
  if (!seed) DraftBoard(d, bio, skaters, goalies, season + 1);
  REXLOG_INFO("[career-roster] season {}, {} league rows, added {} (college rights {}, draft {}, ECHL {}), growth {}",
              season + 1900, bio.size(), added, rights, pool, echl, growth);
}
}  // namespace

static void Import(PPCContext&, uint8_t*, Stage);

void NewLeague(PPCContext& ctx, uint8_t* base) {
  staleRookies = 0;
  pending = true;
  if (nhl_gmc32_offline) Import(ctx, base, Stage::Clubs);
}

extern "C" void nhl_bagm32_after_europe(PPCContext& ctx, uint8_t* base) {
  if (pending && nhl_gmc32_offline) Import(ctx, base, Stage::Europe);
}

void BeforeLeagueLoad(PPCContext& ctx, uint8_t* base) {
  if (std::exchange(pending, false) && nhl_gmc32_offline) Import(ctx, base, Stage::Final);
}

static void Import(PPCContext& ctx, uint8_t* base, Stage stage) {
  try {
    auto roster = rosters::ExportRosterSave(ctx, base);
    auto original = rosters::ExportDynasty(ctx, base);
    auto edited = original;
    Db r, d;
    std::string why;
    if (!Parse(roster, r, &why) || !Parse(edited, d, &why) || !ChainOk(r) || !ChainOk(d))
      throw std::runtime_error("Invalid export " + why);
    int oldCount = Rows(d, "cpwZ").size();
    Apply(r, d, stage);
    Seal(d);
    if (edited == original) return;
    if (!rosters::ImportDynasty(ctx, base, edited)) throw std::runtime_error("Import failed");
    try {
      auto actual = rosters::ExportDynasty(ctx, base);
      Db read;
      if (!Parse(actual, read, &why) || !ChainOk(read)) throw std::runtime_error("Invalid readback");
      for (auto tag : {"MMxP", "wiLv", "kPCA", "CwnF", "lqNn", "kKzq", "cpwZ"}) {
        Rows a(d, tag), b(read, tag);
        if (a.size() != b.size() || a.t->rec_len != b.t->rec_len ||
            std::memcmp(Rec(d, *a.t, 0), Rec(read, *b.t, 0), a.size() * a.t->rec_len))
          throw std::runtime_error(std::string("Readback mismatch ") + tag);
      }
    } catch (...) {
      rosters::ImportDynasty(ctx, base, original);
      throw;
    }
    if (stage == Stage::Final) staleRookies = oldCount;
    REXLOG_INFO("[career-roster] verified league import");
  } catch (const std::exception& e) {
    REXLOG_WARN("[career-roster] keeping original league: {}", e.what());
  }
}
}  // namespace nhl::career

// The initial prospect list can be live before the first league read. A saved
// career starts with an empty cache. Request that same native reload once,
// only for the verified new offline import. The loader calls back here after
// writing the new count, so consume the request before entering the guest.
REX_EXTERN(__imp__sub_82B65C60);
extern "C" REX_FUNC(sub_82B65C60) {
  if (nhl_gmc32_offline && nhl::career::staleRookies.load()) {
    const uint32_t count = ctx.r3.u32 + 3368;
    const int stale = nhl::career::staleRookies.exchange(0);
    const int current = REX_LOAD_U16(count);
    if (stale && current == stale) {
      REX_STORE_U16(count, 0);
      __imp__sub_82B65C60(ctx, base);
      REXLOG_INFO("[career-roster] refreshed live draft board {} -> {}", stale, ctx.r3.u32);
      return;
    }
    REXLOG_INFO("[career-roster] live draft board {} (before import {})", current, stale);
  }
  __imp__sub_82B65C60(ctx, base);
}
