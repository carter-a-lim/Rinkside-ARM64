#include "offline/rosters/roster_upgrade.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "shared/rosters/tdb.h"

namespace nhl::roster_upgrade {
using namespace nhl::tdb;
namespace {
// Copies one table's rows from `from` onto `to`'s layout, field by field (a field that grew keeps
// its value; the rows past the copied ones are cleared). False when the rows do not fit.
bool CopyRows(Db& from, const Table& ft, Db& to, Table& tt, std::string* why) {
  if (ft.rows > tt.room) {
    if (why) *why = tt.tag + ": " + std::to_string(ft.rows) + " rows, the game has room for " + std::to_string(tt.room);
    return false;
  }
  for (uint32_t i = 0; i < ft.rows; ++i) {
    const uint8_t* src = Rec(from, ft, i);
    uint8_t* dst = Rec(to, tt, i);
    std::memset(dst, 0, tt.rec_len);
    for (const auto& tag : tt.order) {
      auto it = ft.fields.find(tag);
      if (it == ft.fields.end()) continue;
      const Field& sf = it->second;
      const Field& df = tt.fields.at(tag);
      if (sf.is_string() != df.is_string()) continue;
      if (df.is_string()) {
        const uint32_t n = std::min(sf.bits, df.bits) / 8;
        std::memcpy(dst + df.offset / 8, src + sf.offset / 8, n);
        if (n && df.bits < sf.bits) dst[df.offset / 8 + n - 1] = 0;  // still ends in a zero
      } else {
        const uint32_t v = GetInt(src, sf);
        SetInt(dst, df, df.bits >= 32 || v < (1u << df.bits) ? v : (1u << df.bits) - 1);
      }
    }
  }
  for (uint32_t i = ft.rows; i < tt.rows; ++i) std::memset(Rec(to, tt, i), 0, tt.rec_len);
  tt.rows = ft.rows;
  return true;
}

// --- bagm32_roster.py's fit_players (Seattle's and Vegas's players, their farm clubs) -----------
constexpr uint32_t kSeattle = 30, kVegas = 31;
constexpr std::array<std::pair<uint32_t, uint32_t>, 2> kFarm = {{{kSeattle, 234}, {kVegas, 235}}};
constexpr uint32_t kKeepAtLeast = 22;  // an AHL club gives none of its players below this
constexpr uint32_t kMaxPerTeam = 40;   // roster entry ids are team * 40 + place (layout.MAX_PER_TEAM)
constexpr std::array<std::pair<char, int>, 3> kFarmWant = {{{'G', 2}, {'D', 7}, {'F', 11}}};

struct Roster {
  View T, P, U, C, Q, S, G;
  std::map<uint32_t, uint32_t> p_by_id;      // player id -> bio row
  std::map<uint32_t, uint32_t> link_to_pid;  // link id -> player id
  std::map<uint32_t, uint32_t> ovr;          // player id -> overall

  void reindex() {
    p_by_id.clear();
    link_to_pid.clear();
    for (uint32_t i = 0; i < P.t->rows; ++i) p_by_id[P.get(i, "zIBw")] = i;
    for (uint32_t i = 0; i < C.t->rows; ++i) link_to_pid[C.get(i, "qEfv")] = C.get(i, "qFky");
  }
  std::optional<uint32_t> prow_of_link(uint32_t link) const {
    auto l = link_to_pid.find(link);
    if (l == link_to_pid.end()) return std::nullopt;
    auto p = p_by_id.find(l->second);
    if (p == p_by_id.end()) return std::nullopt;
    return p->second;
  }
  // [(entry, bio row)] of a team, in entry order (team_roster)
  std::vector<std::pair<uint32_t, std::optional<uint32_t>>> team(uint32_t slot) const {
    std::vector<std::pair<uint32_t, std::optional<uint32_t>>> out;
    for (uint32_t i = 0; i < U.t->rows; ++i)
      if (U.get(i, "BSXd") == slot) out.emplace_back(i, prow_of_link(U.get(i, "TWSX")));
    return out;
  }
  uint32_t q(uint32_t prow) const {
    auto it = ovr.find(P.get(prow, "zIBw"));
    return it == ovr.end() ? 0 : it->second;
  }
  char kind(uint32_t prow) const {
    const uint32_t pos = P.get(prow, "aljv");
    return pos == 4 ? 'G' : pos == 3 ? 'D' : 'F';
  }
  void sign(uint32_t prow, uint32_t nhl, bool two_way, uint32_t dollars) const {
    P.set(prow, "WBbd", nhl + 1);
    P.set(prow, "QwoG", 1);  // stored as status + 1: 0 under contract
    if (!P.get(prow, "GDhI")) P.set(prow, "GDhI", 1);
    if (!P.get(prow, "dhKk")) P.set(prow, "dhKk", dollars);
    if (two_way) P.set(prow, "DVoL", 1);
  }
};

struct Candidate {
  bool fa;
  uint32_t ref;  // a free agent's link id, or a club's roster entry
  uint32_t prow;
};

bool FitPlayers(Roster& R, std::string* why) {
  auto fail = [&](std::string s) { if (why) *why = std::move(s); return false; };
  const View& P = R.P;
  const View& U = R.U;
  if (!P.fits("WBbd", kVegas + 1)) return fail("the team rights field holds no Vegas");
  for (auto [nhl, farm] : kFarm)
    for (auto& [e, prow] : R.team(nhl))
      if (prow) R.sign(*prow, nhl, false, 0);
  std::vector<uint32_t> farm_dollars;
  for (uint32_t s = 32; s < 62; ++s)
    for (auto& [e, prow] : R.team(s))
      if (prow && P.get(*prow, "DVoL") && P.get(*prow, "dhKk")) farm_dollars.push_back(P.get(*prow, "dhKk"));
  std::sort(farm_dollars.begin(), farm_dollars.end());
  const uint32_t dollars = farm_dollars.empty() ? 1 : farm_dollars[farm_dollars.size() / 4];
  for (const View* ai : {&R.S, &R.G})
    for (uint32_t i = 0; i < ai->t->rows; ++i) R.ovr[ai->get(i, "zIBw")] = ai->get(i, "FUWe");

  // The farm clubs' players: free agents and the AHL clubs' spare players (beyond 22, those
  // without NHL rights first, then the weakest), the clubs' before the free agents, the best
  // first. A free agent takes a new roster entry (bagm32_roster.py grows the table for them);
  // the game's room for entries is fixed, and a roster saved before the 32-team roster often
  // fills it, so then only the clubs' players (whose entries move) can go, and the clubs give
  // down to 21, then 20 players (a full line-up still) for what is missing.
  std::set<uint32_t> used_fa;
  std::map<uint32_t, std::map<char, int>> need;
  std::map<uint32_t, uint32_t> dealt;
  for (auto [nhl, farm] : kFarm) {
    const auto had = R.team(farm);
    for (auto [k, n] : kFarmWant) need[farm][k] = had.empty() ? n : 0;  // filled already
    // A roster that made the farm club itself (community rosters did): its players who hold no
    // NHL rights go under the parent's, on two-way deals, as the ones dealt below.
    for (auto& [e, prow] : had)
      if (prow && P.get(*prow, "WBbd") == 0) R.sign(*prow, nhl, true, dollars);
  }
  for (const uint32_t keep : {kKeepAtLeast, kKeepAtLeast - 1, kKeepAtLeast - 2}) {
    std::map<char, std::vector<Candidate>> pool = {{'G', {}}, {'D', {}}, {'F', {}}};
    for (uint32_t i = 0; i < R.Q.t->rows; ++i) {
      const uint32_t link = R.Q.get(i, "TWSX");
      if (used_fa.count(link)) continue;
      if (auto prow = R.prow_of_link(link)) pool[R.kind(*prow)].push_back({true, link, *prow});
    }
    for (uint32_t slot = 32; slot < 62; ++slot) {
      std::vector<std::pair<uint32_t, uint32_t>> ents;
      for (auto& [e, prow] : R.team(slot))
        if (prow) ents.emplace_back(e, *prow);
      if (ents.size() <= keep) continue;
      const size_t spare = ents.size() - keep;
      std::stable_sort(ents.begin(), ents.end(), [&](auto& a, auto& b) {
        const bool ra = P.get(a.second, "WBbd") != 0, rb = P.get(b.second, "WBbd") != 0;
        return ra != rb ? ra < rb : R.q(a.second) < R.q(b.second);
      });
      for (size_t k = 0; k < spare; ++k) pool[R.kind(ents[k].second)].push_back({false, ents[k].first, ents[k].second});
    }
    for (auto& [k, list] : pool)
      std::stable_sort(list.begin(), list.end(), [&](const Candidate& a, const Candidate& b) {
        return a.fa != b.fa ? a.fa < b.fa : R.q(a.prow) > R.q(b.prow);
      });
    for (auto [nhl, farm] : kFarm) {
      for (auto [k, n] : kFarmWant) {
        while (need[farm][k] > 0) {
          if (U.t->rows >= U.t->room) std::erase_if(pool[k], [](const Candidate& x) { return x.fa; });
          if (pool[k].empty()) break;
          const Candidate x = pool[k].front();
          pool[k].erase(pool[k].begin());
          uint32_t e;
          if (x.fa) {
            e = U.t->rows++;
            std::memset(Rec(*U.db, *U.t, e), 0, U.t->rec_len);
            U.set(e, "TWSX", x.ref);
            U.set(e, "tRVs", P.get(x.prow, "tRVs"));
            U.set(e, "sFgQ", 0);
            used_fa.insert(x.ref);
          } else {
            e = x.ref;
            for (const auto& fld : U.t->order)
              if (fld != "TWSX" && fld != "tRVs" && fld != "sFgQ" && !U.t->fields.at(fld).is_string())
                U.set(e, fld.c_str(), 0);
          }
          U.set(e, "BSXd", farm);
          P.set(x.prow, "BSXd", farm + 1);
          R.sign(x.prow, nhl, true, dollars);
          --need[farm][k];
          ++dealt[farm];
        }
      }
    }
    bool done = true;
    for (auto& [farm, kinds] : need)
      for (auto& [k, n] : kinds) done = done && n == 0;
    if (done) break;
  }
  std::string summary;
  for (auto [nhl, farm] : kFarm)
    summary += (summary.empty() ? "" : ", ") + std::string(farm == 234 ? "Coachella Valley " : "Henderson ") +
               std::to_string(dealt[farm]) + " players";
  if (why) *why = summary;
  if (!used_fa.empty()) {
    const View& Q = R.Q;
    std::vector<uint8_t> keep;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < Q.t->rows; ++i) {
      if (used_fa.count(Q.get(i, "TWSX"))) continue;
      const uint8_t* r = Rec(*Q.db, *Q.t, i);
      keep.insert(keep.end(), r, r + Q.t->rec_len);
      ++kept;
    }
    uint8_t* r0 = Rec(*Q.db, *Q.t, 0);
    std::memset(r0, 0, size_t(Q.t->room) * Q.t->rec_len);
    std::memcpy(r0, keep.data(), keep.size());
    Q.t->rows = uint16_t(kept);
  }

  // lines(): the farm clubs' line places, as the NHL's Anaheim (team 0) has them, by rank
  R.reindex();
  const std::set<std::string> not_flags = {"BSXd", "TWSX", "XWot", "tRVs", "sFgQ", "jZSh", "lcCm"};
  std::vector<std::string> flags;
  for (const auto& f : U.t->order)
    if (!not_flags.count(f) && !U.t->fields.at(f).is_string()) flags.push_back(f);
  auto cls = [&](uint32_t e) -> std::pair<char, uint32_t> {
    auto prow = R.prow_of_link(U.get(e, "TWSX"));
    const uint32_t pos = prow ? P.get(*prow, "aljv") : 0;
    const char c = pos == 4 ? 'G' : pos == 3 ? 'D' : pos == 0 ? 'C' : 'W';
    return {c, prow ? R.q(*prow) : 0};
  };
  struct Set { size_t n; std::vector<std::string> held; uint32_t letter; };
  std::map<char, std::vector<Set>> sets;
  for (auto& [e, prow] : R.team(0)) {
    std::vector<std::string> held;
    for (const auto& k : flags)
      if (U.get(e, k.c_str())) held.push_back(k);
    if (!held.empty()) sets[cls(e).first].push_back({held.size(), held, U.get(e, "lcCm")});
  }
  for (auto& [c, list] : sets)
    std::stable_sort(list.begin(), list.end(), [](const Set& a, const Set& b) { return a.n > b.n; });
  const std::map<char, std::string_view> stand_in = {{'G', "G"}, {'D', "DWC"}, {'C', "CWD"}, {'W', "WCD"}};
  for (auto [nhl, farm] : kFarm) {
    std::map<char, std::vector<uint32_t>> pools;
    for (char c : std::string_view("GDCW")) {
      for (auto& [e, prow] : R.team(farm))
        if (cls(e).first == c) pools[c].push_back(e);
      std::stable_sort(pools[c].begin(), pools[c].end(), [&](uint32_t a, uint32_t b) { return cls(a).second > cls(b).second; });
    }
    for (char c : std::string_view("GDCW")) {
      for (const Set& s : sets[c]) {
        std::vector<uint32_t>* from = nullptr;
        for (char k : stand_in.at(c))
          if (!pools[k].empty()) { from = &pools[k]; break; }
        if (!from) continue;
        const uint32_t e = from->front();
        from->erase(from->begin());
        for (const auto& k : s.held) U.set(e, k.c_str(), 1);
        U.set(e, "jZSh", 1);
        U.set(e, "lcCm", s.letter);
      }
    }
    // renumber
    uint32_t k = 0;
    for (uint32_t i = 0; i < U.t->rows; ++i) {
      if (U.get(i, "BSXd") != farm) continue;
      if (k >= kMaxPerTeam) return fail("a farm club has more than 40 players");
      U.set(i, "XWot", farm * kMaxPerTeam + k++);
    }
  }
  return true;
}

constexpr const char* kBio = "cPbu";     // exhibitionplayerbiotable
constexpr const char* kRights = "WBbd";  // its proteam (team rights) field
// Made by the 32-team roster as a whole (tools/content/bagm32_roster.py fit_calendars, fit_farm_league):
// favoriteteamschedule, nhlschedule, nhlfutureschedule, ahlschedule.
const std::set<std::string> kFromGame = {"Iwiq", "ihmS", "byED", "AJKN"};
constexpr const char* kTeams = "ttOk";   // exhibitionteams

uint32_t Crc32(const uint8_t* data, size_t n) {  // zlib's crc32
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xFF];
  return crc ^ 0xFFFFFFFFu;
}

uint32_t Crc32Bzip2(const uint8_t* data, size_t n) { return CrcMpeg2(data, n) ^ 0xFFFFFFFFu; }

// The roster save wrapper (tools/content/roster_xbox.py): "RosterFile" magic, 0x10 CRC-32 of [0x1C, end),
// 0x1C compressed flag, 0x24 section size, 0x28 CRC-32/BZIP2 of the section, the section at 0x2C.
constexpr size_t kHeader = 0x2C;
constexpr char kMagic[] = "RosterFile";

std::filesystem::path g_user_root;

}  // namespace

MenuPortraits ClubPortraits(std::vector<uint8_t> database) {
  MenuPortraits portraits;
  Db db;
  if (!Parse(database, db, nullptr)) return portraits;
  View bio{&db, db.find(kBio)};
  if (!bio.t) return portraits;
  for (const char* key : {"BSXd", "rnOl", "LcvS", "aljv"}) {
    auto f = bio.t->fields.find(key);
    if (f == bio.t->fields.end() || f->second.is_string()) return portraits;
  }
  const unsigned clubs = bio.t->fields.count(kRights) && bio.f(kRights).bits >= 6 ? 32 : 30;
  // The bio team has rangelow -1. Use skaters first, then goalies.
  for (int goalie : {0, 1}) {
    for (uint32_t i = 0; i < bio.t->rows; ++i) {
      const uint32_t team = bio.get(i, "BSXd") - 1;
      if (team >= clubs || !bio.get(i, "LcvS") || (bio.get(i, "aljv") == 4) != bool(goalie)) continue;
      const auto id = bio.get(i, "rnOl");
      if (id && id < 60000) portraits[team].push_back(id);
    }
  }
  return portraits;
}

std::vector<std::vector<uint32_t>> RowsWhere(std::vector<uint8_t> database, const char* table, const char* key,
                                            uint32_t value) {
  std::vector<std::vector<uint32_t>> rows;
  Db db;
  if (!Parse(database, db, nullptr)) return rows;
  Table* t = db.find(table);
  if (!t) return rows;
  const auto k = t->fields.find(key);
  if (k == t->fields.end() || k->second.is_string()) return rows;
  for (uint32_t i = 0; i < t->rows; ++i) {
    const uint8_t* rec = Rec(db, *t, i);
    if (GetInt(rec, k->second) != value) continue;
    auto& row = rows.emplace_back();
    for (const auto& tag : t->order)
      if (const Field& f = t->fields.at(tag); !f.is_string()) row.push_back(GetInt(rec, f));
  }
  return rows;
}

void Initialize(const std::filesystem::path& user_root) { g_user_root = user_root; }
const std::filesystem::path& UserRoot() { return g_user_root; }

std::vector<std::filesystem::path> RosterSaves() {
  std::vector<std::filesystem::path> out;
  std::error_code ec;
  if (g_user_root.empty() || !std::filesystem::is_directory(g_user_root, ec)) return out;
  for (const auto& profile : std::filesystem::directory_iterator(g_user_root, ec)) {
    const auto saves = profile.path() / "454109EC" / "00000001";
    // Wide names: string() throws on a character the ANSI code page lacks (in a hook at boot).
    if (profile.path().filename().wstring().size() != 16 || !std::filesystem::is_directory(saves, ec)) continue;
    for (const auto& folder : std::filesystem::directory_iterator(saves, ec)) {
      const std::wstring name = folder.path().filename().wstring();
      const auto file = folder.path() / name;
      if (name.rfind(L"ROSTER ", 0) == 0 && std::filesystem::is_regular_file(file, ec)) out.push_back(file);
    }
  }
  return out;
}

std::optional<SaveParts> ReadSave(const std::vector<uint8_t>& f) {
  if (f.size() < kHeader + 4 || std::memcmp(f.data(), kMagic, sizeof(kMagic) - 1) != 0) return std::nullopt;
  const uint32_t section = Be32(&f[0x24]);
  if (!Be32(&f[0x1C]) || section < 4 || f.size() != kHeader + section) return std::nullopt;
  if (Crc32(&f[0x1C], f.size() - 0x1C) != Be32(&f[0x10])) return std::nullopt;
  if (Crc32Bzip2(&f[kHeader], section) != Be32(&f[0x28])) return std::nullopt;
  const uint32_t zlen = uint32_t(f[kHeader]) | uint32_t(f[kHeader + 1]) << 8 | uint32_t(f[kHeader + 2]) << 16 |
                        uint32_t(f[kHeader + 3]) << 24;
  if (zlen == 0 || zlen > section - 4) return std::nullopt;
  SaveParts p;
  p.section_size = section;
  p.zlib.assign(f.begin() + kHeader + 4, f.begin() + kHeader + 4 + zlen);
  return p;
}

std::optional<std::vector<uint8_t>> Rewrap(const std::vector<uint8_t>& old_file, const std::vector<uint8_t>& zlib,
                                           uint32_t section_size) {
  if (old_file.size() < kHeader || zlib.size() + 4 > section_size) return std::nullopt;
  std::vector<uint8_t> out(kHeader + size_t(section_size), 0);
  std::memcpy(out.data(), old_file.data(), kHeader);
  const uint32_t zlen = uint32_t(zlib.size());
  out[kHeader] = uint8_t(zlen);
  out[kHeader + 1] = uint8_t(zlen >> 8);
  out[kHeader + 2] = uint8_t(zlen >> 16);
  out[kHeader + 3] = uint8_t(zlen >> 24);
  std::memcpy(&out[kHeader + 4], zlib.data(), zlib.size());
  PutBe32(&out[0x24], section_size);
  PutBe32(&out[0x28], Crc32Bzip2(&out[kHeader], section_size));
  PutBe32(&out[0x10], Crc32(&out[0x1C], out.size() - 0x1C));
  return out;
}

bool IsOlderLayout(const std::vector<uint8_t>& db, const std::vector<uint8_t>& current) {
  std::vector<uint8_t> a = db, b = current;
  Db x, y;
  if (!Parse(a, x, nullptr) || !Parse(b, y, nullptr)) return false;
  Table* ox = x.find(kBio);
  Table* oy = y.find(kBio);
  if (!ox || !oy || !ox->fields.count(kRights) || !oy->fields.count(kRights)) return false;
  return ox->fields[kRights].bits < oy->fields[kRights].bits;
}

std::optional<std::vector<uint8_t>> UpgradeRoster(const std::vector<uint8_t>& old_db,
                                                  const std::vector<uint8_t>& current, std::string* why) {
  std::vector<uint8_t> old = old_db, game = current, out = current;
  Db o, g, d;
  std::string err;
  if (!Parse(old, o, &err)) { if (why) *why = "the old roster: " + err; return std::nullopt; }
  if (!ChainOk(o)) { if (why) *why = "the old roster's checksums do not hold"; return std::nullopt; }
  if (!Parse(game, g, &err) || !Parse(out, d, &err)) { if (why) *why = "the game's roster: " + err; return std::nullopt; }
  for (auto& t : d.tables) {
    if (kFromGame.count(t.tag)) continue;
    Table* ot = o.find(t.tag);
    if (!ot) continue;
    if (!CopyRows(o, *ot, d, t, why)) return std::nullopt;
  }
  // fit_divisions / fit_farm_league's team rows: the clubs' 2026-27 divisions (Utah, Seattle,
  // Vegas, the AHL), no named farm club for Seattle and Vegas, Coachella Valley and Henderson.
  Table* gt = g.find(kTeams);
  Table* dt = d.find(kTeams);
  if (!gt || !dt) { if (why) *why = "no team table"; return std::nullopt; }
  View GT{&g, gt}, DT{&d, dt};
  for (uint32_t slot = 0; slot < 62 && slot < dt->rows && slot < gt->rows; ++slot)
    for (const char* f : {"uTwO", "KMGC"}) DT.set(slot, f, GT.get(slot, f));
  for (auto [nhl, farm] : kFarm) {
    if (farm >= dt->rows || farm >= gt->rows) { if (why) *why = "no farm club rows"; return std::nullopt; }
    DT.set(nhl, "TxsC", GT.get(nhl, "TxsC"));
    std::memcpy(Rec(d, *dt, farm), Rec(g, *gt, farm), dt->rec_len);
  }
  for (const char* tag : {kBio, "ulGe", "caBZ", "QEoV", "yvSd", "yuHm"})
    if (!d.find(tag)) { if (why) *why = std::string("no table ") + tag; return std::nullopt; }
  Roster R{DT, View{&d, d.find(kBio)}, View{&d, d.find("ulGe")}, View{&d, d.find("caBZ")},
           View{&d, d.find("QEoV")}, View{&d, d.find("yvSd")}, View{&d, d.find("yuHm")}};
  R.reindex();
  if (!FitPlayers(R, why)) return std::nullopt;
  Seal(d);
  return out;
}

bool IsOtherRoom(const std::vector<uint8_t>& db, const std::vector<uint8_t>& current, std::string* why, bool* compatible) {
  if (compatible) *compatible = false;
  auto no = [&](std::string reason) {
    if (why) *why = std::move(reason);
    return false;
  };
  std::vector<uint8_t> a = db, b = current;
  Db x, y;
  std::string err;
  if (!Parse(a, x, &err)) return no("the saved roster: " + err);
  if (!Parse(b, y, &err)) return no("the game's roster: " + err);
  if (x.tables.size() != y.tables.size())
    return no(std::to_string(x.tables.size()) + " tables, the game has " + std::to_string(y.tables.size()));
  // By tag, not by position: the game's export lists the tables in another order than a save
  // written on earlier content (0.33.11's saves: caBZ first; 0.33.13's export: OEtS first).
  // RefitRoster finds each table by tag too.
  bool room = false;
  for (const Table& g : y.tables) {
    const Table* found = x.find(g.tag);
    if (!found) return no("no table " + g.tag);
    const Table& s = *found;
    if (s.rec_len != g.rec_len)
      return no(s.tag + ": records of " + std::to_string(s.rec_len) + " bytes, the game's " +
                std::to_string(g.rec_len));
    if (s.order != g.order) return no(s.tag + ": other fields or field order");
    for (const auto& tag : s.order) {
      const Field &f = s.fields.at(tag), &h = g.fields.at(tag);
      if (f.type != h.type || f.offset != h.offset || f.bits != h.bits)
        return no(s.tag + "." + tag + ": type/offset/bits " + std::to_string(f.type) + "/" +
                  std::to_string(f.offset) + "/" + std::to_string(f.bits) + ", the game's " +
                  std::to_string(h.type) + "/" + std::to_string(h.offset) + "/" + std::to_string(h.bits));
    }
    room |= s.room != g.room;
  }
  if (compatible) *compatible = !room;
  return room ? true : no("same tables and room as the game's");
}

std::optional<std::vector<uint8_t>> RefitRoster(const std::vector<uint8_t>& old_db,
                                                const std::vector<uint8_t>& current, std::string* why) {
  // Called only after IsOtherRoom, so every table's layout is the game's. stockteamjerseys and
  // stockteamequipmenttable are the shipped jerseys and their gear colours: the saved copies list the
  // jerseys of the content the roster was saved with (versions that have since moved included).
  static const std::set<std::string> kContent = {"wgjx", "vbHh"};
  std::vector<uint8_t> old = old_db, out = current;
  Db o, d;
  std::string err;
  if (!Parse(old, o, &err)) { if (why) *why = "the saved roster: " + err; return std::nullopt; }
  if (!ChainOk(o)) { if (why) *why = "the saved roster's checksums do not hold"; return std::nullopt; }
  if (!Parse(out, d, &err)) { if (why) *why = "the game's roster: " + err; return std::nullopt; }
  for (auto& t : d.tables) {
    if (kContent.count(t.tag)) continue;
    Table* ot = o.find(t.tag);
    if (!ot) { if (why) *why = "no table " + t.tag; return std::nullopt; }
    if (ot->rows > t.room) {
      if (why) *why = t.tag + ": " + std::to_string(ot->rows) + " rows, the game has room for " + std::to_string(t.room);
      return std::nullopt;
    }
    // Same layout: the records byte for byte (a deleted row holds the next free row's number in its
    // first bytes), and the deleted-row chain (count at 0x18, first free row at 0x1A) with them.
    std::memset(Rec(d, t, 0), 0, size_t(t.room) * t.rec_len);
    std::memcpy(Rec(d, t, 0), Rec(o, *ot, 0), size_t(ot->rows) * t.rec_len);
    std::memcpy(&out[t.start + 0x18], &old[ot->start + 0x18], 4);
    t.rows = ot->rows;
  }
  Seal(d);
  if (why) *why = "jerseys and gear colours from the game";
  return out;
}

}  // namespace nhl::roster_upgrade
