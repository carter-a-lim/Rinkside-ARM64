#include "offline/franchise/live_data.h"
#include "shared/rosters/tdb.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <stdexcept>

namespace nhl::live {
namespace {
using namespace tdb;
void Check(bool ok, const std::string& why) {
  if (!ok) throw std::runtime_error(why);
}

// All writes go to a private export of the just-created dynasty. Tags and biases
// are the four-character field names and rangelow in db/nhlng-meta.xml.
struct Rows : View {
  Rows(Db& db, const char* table) : View{&db, db.find(table)} {
    Check(t && t->rec_len && !Be16(db.bytes->data() + t->start + 24), std::string("Unexpected table ") + table);
  }
  int size() const { return t->rows; }
  void put(int row, const char* tag, int value) {
    Check(row >= 0 && row < size() && value >= 0 && fits(tag, value), t->tag + "." + tag + " out of range");
    set(row, tag, value);
  }
  int append() {
    Check(size() < t->room, t->tag + " full");
    int i = t->rows++;
    std::memset(Rec(*db, *t, i), 0, t->rec_len);
    return i;
  }
  std::string text(int row, const char* tag) {
    const auto& field = f(tag);
    Check(field.is_string(), "Expected player name");
    auto* s = reinterpret_cast<const char*>(Rec(*db, *t, row) + field.offset / 8);
    return std::string(s, strnlen(s, field.bits / 8));
  }
};

int GameDay(int date) {
  using namespace std::chrono;
  const year_month_day day{year{date / 10000 - 11}, month{unsigned(date / 100 % 100)},
                           std::chrono::day{unsigned(date % 100)}};
  Check(day.ok(), "Invalid backdated day");
  return int((sys_days(day) - sys_days(year{1900} / 1 / 1)).count());
}

void Calendar(Db& db, const Season& season, Report& report) {
  Rows states(db, "WRGI"), schedule(db, "yvnq"), scores(db, "kPYO"), standings(db, "wFSR");
  std::map<int, int> state;
  for (int i = 0; i < states.size(); ++i)
    if (!states.get(i, "IjBZ")) state[states.get(i, "zXpZ")] = i;
  int year = states.get(state.at(13), "XfbS");
  Check(year == (season.date / 10000 - 11 - (season.date % 10000 < 800)) &&
            states.get(state.at(20), "XfbS") == 32 && states.get(state.at(1), "XfbS") == 6 && scores.size() == 0 &&
            standings.size() == 0 && season.games.size() >= 2496 && season.games.size() <= schedule.t->room,
        "Expected an untouched first season on this year's online roster");
  report.day = GameDay(season.date);
  // Staff timers are relative to taking the job. An assignment left at the
  // original September start would expire before the first day in charge.
  int offset = report.day - states.get(state.at(0), "XfbS");
  Rows staff(db, "RZbd");
  for (int i = 0; i < staff.size(); ++i)
    for (auto tag : {"eyTE", "iffx"}) staff.put(i, tag, int(staff.get(i, tag)) + offset);
  states.put(state.at(0), "XfbS", report.day);
  states.put(state.at(1), "XfbS", 0);  // current round
  states.put(state.at(2), "XfbS", 2);  // regular season
  states.put(state.at(95), "XfbS", 0);  // dismiss the preseason announcement
  // Leave state 96 set so the first advance initializes the GM Tracker
  // and CPU management even in a midseason career.

  // The trade-deadline task is normally rescheduled by the end of preseason.
  Rows tasks(db, "HUMb");
  for (int i = 0; i < tasks.size(); ++i)
    if (!tasks.get(i, "IjBZ") && tasks.get(i, "zXpZ") == 14) {
      int deadline = 0;
      for (int j = 0; j < tasks.size(); ++j)
        if (!tasks.get(j, "IjBZ") && tasks.get(j, "zXpZ") == 16) deadline = tasks.get(j, "ZhHv");
      Check(deadline > 0, "Missing deadline");
      tasks.put(i, "ZhHv", deadline + 1);
      tasks.put(i, "XUPZ", deadline + 1);
    }

  constexpr const char* outcomes[] = {"TQqF", "LtDj", "wguM", "Qlzu", "WVow", "mctK"};
  constexpr const char* home[] = {"cHxo", "qGQo", "pars", "InsL", "WCPX", "EXVN"};
  constexpr const char* away[] = {"mAxt", "seMQ", "vCjw", "whQy", "Yqzb", "AhdI"};
  constexpr const char* last[] = {"AoyH", "GkFI", "YhMZ", "mRHC", "tUDM", "fQAD", "BptS", "vZuJ", "CENV", "sAOK"};
  for (int team = 0; team < 64; ++team) {
    int r = standings.append();
    standings.put(r, "QJix", team);
    standings.put(r, "jjMx", team / 32);
    standings.put(r, "XWot", team * 150 + team / 32);
  }
  // The generated preseason has a different length. Leaving old games
  // unplayed would leave a second set of fixtures in the history.
  schedule.t->rows = 0;
  for (const auto& g : season.games) {
    int i = schedule.append();
    schedule.put(i, "qEfv", i);
    schedule.put(i, "XpWK", g.preseason ? 6 : 0);
    GameDay(g.date);
    schedule.put(i, "qkhY", g.home);
    schedule.put(i, "rOMv", g.away);
    schedule.put(i, "jjMx", g.home / 32);
    schedule.put(i, "pLKJ", g.date / 100 % 100 - 1);
    schedule.put(i, "iwsK", g.date % 100 - 1);
    if (!g.final) continue;
    ++report.finals;
    int r = scores.append();
    scores.put(r, "qEfv", schedule.get(i, "qEfv"));
    scores.put(r, "OTmz", g.homeScore);
    scores.put(r, "PFHk", g.awayScore);
    scores.put(r, "UcZh", g.overtime);
    scores.put(r, "EgBC", g.shootout);
    for (bool host : {true, false}) {
      int team = host ? g.home : g.away, gf = host ? g.homeScore : g.awayScore,
          ga = host ? g.awayScore : g.homeScore;
      bool won = gf > ga;
      int result = (g.shootout ? 4 : g.overtime ? 2 : 0) + !won;
      auto add = [&](const char* tag, int v) { standings.put(team, tag, standings.get(team, tag) + v); };
      const auto& us = host ? g.homeStats : g.awayStats;
      const auto& them = host ? g.awayStats : g.homeStats;
      scores.put(r, host ? "PSBL" : "OYQM", us.shots);
      scores.put(r, host ? "WlYZ" : "Xjty", us.penalties);
      scores.put(r, host ? "xCZV" : "wQEC", us.minutes);
      scores.put(r, host ? "eDkX" : "fpBw", us.powerPlays);
      scores.put(r, host ? "MkAi" : "Nmlp", us.powerPlayGoals);
      scores.put(r, host ? "tvTj" : "sdik", us.shortHanded);
      scores.put(r, host ? "GdiE" : "HrPf", us.emptyNet);
      if (g.preseason) continue;
      add("tsPK", them.shots);
      add("vEVO", us.powerPlays);
      add("zDsq", them.powerPlays);
      add("oayU", us.powerPlayGoals);
      add("vruu", them.powerPlayGoals);
      add("OLWU", us.shortHanded);
      add("NySu", them.shortHanded);
      add(outcomes[result], 1);
      add((host ? home : away)[result], 1);
      // Legacy adds the deciding shootout goal only to the final score.
      add("pwHO", gf - (g.shootout && won));
      add("ipTo", ga - (g.shootout && !won));
      for (int k = 9; k > 0; --k) standings.put(team, last[k], standings.get(team, last[k - 1]));
      constexpr int record[] = {1, 3, 5, 4, 7, 6};
      standings.put(team, last[0], record[result]);
      auto streak = [&](const char* current, const char* longest, bool up) {
        auto value = up ? standings.get(team, current) + 1 : 0;
        standings.put(team, current, value);
        standings.put(team, longest, std::max(value, standings.get(team, longest)));
      };
      streak("UAqw", "kVnH", won);
      streak("SzsY", "byHp", won);
      streak("drKz", "UyZG", !won);
      streak("baCz", "Hvzo", !won);
    }
  }
}

std::string Fold(std::string_view name) {
  // Both feeds and the DB use UTF-8, but disagree on accents and punctuation.
  std::string out;
  for (size_t i = 0; i < name.size(); ++i) {
    unsigned char c = name[i];
    if (c >= 'A' && c <= 'Z')
      out += char(c + 32);
    else if (c >= 'a' && c <= 'z')
      out += char(c);
    else if (c >= 192 && i + 1 < name.size()) {
      auto letter = name.substr(i++, 2);
      for (auto group : {"aáäåàâã", "cçčć", "dďđ", "eéèëěê", "iíïî", "lľł", "nñňń", "oóöøô", "rř", "sšś", "tť",
                         "uüúùů", "yý", "zžź"}) {
        if (std::string_view(group).find(letter) != name.npos) {
          out += *group;
          break;
        }
      }
    }
  }
  return out;
}
int Role(int position) { return position < 3 ? 0 : position; }

struct Person {
  std::string name;
  int row, team, rights, position, style, jersey, month, day;
  bool signedPlayer;
  int assigned = -1;
  const Contract* contract = nullptr;
  std::string surname;
};
struct Roster {
  Rows bio, slots;
  std::vector<Person> people;
  std::map<std::string, std::vector<int>> names;
  std::map<std::pair<std::string, int>, int> assigned;
  std::array<int, 64> parent{}, farm{};
  std::array<std::vector<int>, 64> teams;
  Report& report;

  Roster(Db& db, Report& report) : bio(db, "MMxP"), slots(db, "rgQY"), report(report) {
    Rows clubs(db, "sbGR");
    parent.fill(-1);
    for (int i = 0; i < clubs.size(); ++i) {
      int t = clubs.get(i, "qEfv");
      if (t >= 32) continue;
      int a = int(clubs.get(i, "TxsC")) - 1;
      Check(a >= 32 && a < 64 && parent[a] == -1, "Invalid affiliate");
      parent[t] = parent[a] = t;
      farm[t] = farm[a] = a;
    }
    Check(std::find(parent.begin(), parent.end(), -1) == parent.end(), "Missing affiliate");
    std::map<int, int> styles;
    for (auto tag : {"wiLv", "kPCA"}) {
      Rows ai(db, tag);
      for (int i = 0; i < ai.size(); ++i) styles[ai.get(i, "qEfv")] = ai.get(i, "sFgQ");
    }
    for (int i = 0; i < bio.size(); ++i) {
      Check(int(bio.get(i, "qEfv")) == i, "Unexpected player index");
      auto id = Fold(bio.text(i, "PedH") + " " + bio.text(i, "RMbQ"));
      int team = int(bio.get(i, "BSXd")) - 1;
      people.push_back({id, i, team, int(bio.get(i, "WBbd")) - 1, int(bio.get(i, "aljv")), styles.at(i),
                        int(bio.get(i, "tRVs")), int(bio.get(i, "pLKJ")) + 1, int(bio.get(i, "iwsK")) + 1,
                        bio.get(i, "QwoG") == 1});
      people.back().surname = Fold(bio.text(i, "RMbQ"));
      if (team < 64 && !id.empty()) names[id].push_back(i);
    }
  }

  int Find(const Player& p) const {
    const auto it = names.find(Fold(p.name));
    // The roster often uses a full first name where the league uses a
    // nickname. Accept this only for an unambiguous birthday and surname.
    if (it == names.end()) {
      if (p.birth.size() != 10 || p.birth[4] != '-' || p.birth[7] != '-') return -1;
      const auto surname = Fold(p.name.substr(p.name.find_last_of(' ') + 1));
      int match = -1;
      for (auto& b : people) {
        if (b.team >= 64 || b.surname != surname || (p.position == 4) != (b.position == 4) ||
            b.month != (p.birth[5] - '0') * 10 + p.birth[6] - '0' ||
            b.day != (p.birth[8] - '0') * 10 + p.birth[9] - '0')
          continue;
        if (match >= 0) return -1;
        match = b.row;
      }
      return match;
    }
    int best = -1, score = -1;
    for (int id : it->second) {
      auto& b = people[id];
      if (p.position >= 0 && (b.position == 4) != (p.position == 4)) continue;
      int s = (b.team == p.team) * 4 + (b.rights == parent[p.team]) * 2 + (p.position == b.position);
      if (p.birth.size() == 10 && p.birth[4] == '-' && p.birth[7] == '-' &&
          b.month == (p.birth[5] - '0') * 10 + p.birth[6] - '0' &&
          b.day == (p.birth[8] - '0') * 10 + p.birth[9] - '0')
        s += 12;
      if (s > score) {
        best = id;
        score = s;
      } else if (s == score)
        best = -1;
    }
    return best;
  }

  void Assign(int id, int team) {
    auto& p = people.at(id);
    Check(p.assigned < 0 && teams[team].size() < 40, "Club roster full");
    p.assigned = team;
    teams[team].push_back(id);
  }

  void Build(const Season& season) {
    // Reserve exact matches across all 64 clubs before using spare contracts.
    std::vector<const Player*> missing;
    for (auto& p : season.active) {
      int id = Find(p);
      if (id < 0) {
        missing.push_back(&p);
        continue;
      }
      auto& b = people[id];
      if (b.assigned >= 0) continue;  // NHL takes precedence over a farm listing
      Assign(id, p.team);
      if (p.number > 0 && p.number <= 99) b.jersey = p.number;
      assigned[{Fold(p.name), p.team}] = id;
    }
    for (auto& c : season.contracts) {
      auto live = assigned.find({Fold(c.name), c.rights});
      int id = live == assigned.end() ? Find({c.name, c.rights, -1, 0, {}}) : live->second;
      if (id >= 0) people[id].contract = &c;
    }
    auto fill = [&](int team, int pos) {
      int best = -1, score = -1;
      for (auto& p : people) {
        if (p.assigned >= 0 || p.team >= 64 || Role(p.position) != Role(pos) || !p.signedPlayer ||
            (p.contract && p.contract->rights != parent[team]))
          continue;
        int s = (p.team == team) * 8 + (p.rights == parent[team]) * 4 + (p.position == pos) * 2 + (p.team >= 0);
        if (s > score) {
          best = p.row;
          score = s;
        }
      }
      if (best >= 0) {
        Assign(best, team);
        ++report.substitutes;
      }
      return best;
    };
    for (auto* p : missing) {
      int id = fill(p->team, p->position);
      if (id >= 0) assigned[{Fold(p->name), p->team}] = id;
    }

    // Preserve the game's dressed line units. Each assignment replaces one
    // player, never the line flags or a goalie with a skater.
    std::array<std::vector<int>, 64> lines;
    std::array<std::array<int, 5>, 64> need{};
    for (int i = 0; i < slots.size(); ++i) {
      int team = slots.get(i, "BSXd");
      Check(team < 64, "Unexpected roster club");
      if (slots.get(i, "jZSh") == 1) {
        lines[team].push_back(i);
        ++need[team][Role(people.at(slots.get(i, "TWSX")).position)];
      }
    }
    for (int team = 0; team < 64; ++team) {
      Check(lines[team].size() == 20 && need[team][4] == 2, "Invalid starting lines");
      for (int id : teams[team]) --need[team][Role(people[id].position)];
      for (int pos : {4, 3, 0})
        while (need[team][pos]-- > 0) Check(fill(team, pos) >= 0, "No contracted replacement available");
    }
    // Keep extra signed players in the organization, including loans and
    // injured players that were in the shipped roster and absent from the feed.
    for (auto& p : people)
      if (p.assigned < 0 && p.team < 64 && (p.team >= 0 || p.contract)) {
        int club = p.contract ? farm[p.contract->rights] : farm[p.team];
        if (teams[club].size() < 40)
          Assign(p.row, club);
        else if (p.team >= 0)
          bio.put(p.row, "BSXd", 0);
      }
    std::array<int, 32> contracts{};
    for (auto& p : people) {
      if (p.assigned >= 0 && (p.contract || p.assigned < 32 || p.signedPlayer)) ++contracts[parent[p.assigned]];
      if (p.assigned < 0 && p.signedPlayer && p.rights >= 0 && p.rights < 32) ++contracts[p.rights];
    }
    std::vector<std::vector<uint8_t>> units;
    for (int team = 0; team < 64; ++team) {
      const size_t first = units.size();
      auto spare = teams[team];
      std::vector<int> order;
      std::set<int> numbers;
      for (int row : lines[team]) {
        int old = slots.get(row, "TWSX"), pos = people.at(old).position;
        auto rank = [&](int id) {
          auto& b = people[id];
          if (Role(b.position) != Role(pos)) return -1;
          int healthy = !b.contract || !b.contract->inactive;
          return healthy * 16 + (old == id) * 8 + (pos == b.position) * 4 + (b.team == team) * 2 +
                 (b.contract != nullptr);
        };
        auto pick = std::max_element(spare.begin(), spare.end(), [&](int a, int b) { return rank(a) < rank(b); });
        Check(pick != spare.end() && rank(*pick) >= 0, "Invalid line assignment");
        order.push_back(*pick);
        spare.erase(pick);
        auto* rec = Rec(*slots.db, *slots.t, row);
        units.emplace_back(rec, rec + slots.t->rec_len);
      }
      // The NHL roster endpoint includes injured reserve. Keep healthy
      // scratches first. Legacy has no corresponding real-world injury record.
      if (team < 32)
        std::stable_partition(spare.begin(), spare.end(), [&](int id) {
          auto* c = people[id].contract;
          return !c || !c->inactive;
        });
      // Without an injury record these players count against the 23-man
      // active limit. Keep the excess under contract on the affiliate.
      int payroll = 0;
      auto cost = [&](int id) {
        return people[id].contract ? people[id].contract->dollars : int(bio.get(id, "dhKk"));
      };
      for (int id : teams[team]) payroll += cost(id);
      if (team < 32)
        while (!spare.empty() && (spare.size() > 3 || payroll > 14280)) {
          int id = spare.back();
          spare.pop_back();
          payroll -= cost(id);
          std::erase(teams[team], id);
          people[id].assigned = -1;
          Assign(id, farm[team]);
        }
      order.insert(order.end(), spare.begin(), spare.end());
      for (size_t i = 0; i < order.size(); ++i) {
        if (i >= 20) units.emplace_back(slots.t->rec_len, 0);
        auto& b = people[order[i]];
        auto& unit = units[first + i];
        auto field = [&](const char* tag, int value) {
          Check(slots.fits(tag, value), "Invalid roster field");
          SetInt(unit.data(), slots.f(tag), value);
        };
        while (b.jersey < 1 || b.jersey > 99 || numbers.contains(b.jersey)) b.jersey = b.jersey % 99 + 1;
        numbers.insert(b.jersey);
        field("XWot", team * 40 + int(i));
        field("BSXd", team);
        field("TWSX", b.row);
        field("sFgQ", b.style);
        field("tRVs", b.jersey);
        bio.put(b.row, "BSXd", team + 1);
        bio.put(b.row, "tRVs", b.jersey);
        if (team >= 32 && !b.contract && b.signedPlayer && contracts[parent[team]] > 50) {
          // Farm-only deal, not one of the NHL club's 50 contracts.
          --contracts[parent[team]];
          bio.put(b.row, "WBbd", 0);
          bio.put(b.row, "QwoG", 0);
        } else if (team < 32 || b.signedPlayer || b.contract) {
          bio.put(b.row, "WBbd", parent[team] + 1);
          bio.put(b.row, "QwoG", 1);
          if (!bio.get(b.row, "GDhI")) bio.put(b.row, "GDhI", 1);
          if (!bio.get(b.row, "dhKk")) bio.put(b.row, "dhKk", 115);
        }
        if (auto c = b.contract; c && c->rights == parent[team]) {
          bio.put(b.row, "GDhI", c->years);
          bio.put(b.row, "dhKk", c->dollars);
          bio.put(b.row, "DVoL", c->twoWay);
          bio.put(b.row, "gHmt", c->years > 1);
          bio.put(b.row, "IrlK", c->extension);
          bio.put(b.row, "IzRv", c->extensionDollars);
          bio.put(b.row, "xdoJ", c->extensionTwoWay);
          ++report.contracts;
        }
      }
    }
    Check(units.size() <= slots.t->room, "Too many players");
    slots.t->rows = uint16_t(units.size());
    for (int i = 0; i < slots.size(); ++i)
      std::memcpy(Rec(*slots.db, *slots.t, i), units[i].data(), slots.t->rec_len);
    report.players = slots.size();
    Rows gm(*slots.db, "xLuM");
    for (int i = 0; i < gm.size(); ++i) {
      int team = gm.get(i, "qEfv");
      int salary = 0;
      for (int id : teams.at(team)) salary += bio.get(id, "dhKk") * 5000;
      gm.put(i, "GnPf", salary);
    }
  }

  void Stats(Db& db, const Season& season) {
    Rows stats(db, "CtBM");
    Check(!stats.size(), "This season already has player stats");
    constexpr const char* fields[] = {"",     "bNXG", "dQeX", "TgdE", "QdpK", "ShiF", "kIbU", "uYgH",
                                      "ntDT", "txIM", "gMrg", "OIwz", "Qhpe", "GRih", "Fguj", "Hctw",
                                      "ZZAd", "jJDi", "awga", "gsjp", "PPGr", "FfFY"};
    using Key = std::pair<int, int>;
    std::map<Key, Line> totals;
    std::vector<const Line*> missing;
    for (auto& l : season.lines) {
      auto& p = l.player;
      auto match = assigned.find({Fold(p.name), p.team});
      int id = match != assigned.end() ? match->second : Find(p);
      if (id < 0) {
        missing.push_back(&l);
        continue;
      }
      auto [it, inserted] = totals.emplace(Key{id, p.team / 32}, l);
      if (!inserted) {
        for (int i = 1; i <= 21; ++i) it->second.stats[i] += l.stats[i];
        if (people[id].assigned == p.team) it->second.player = p;
      }
    }
    for (auto* l : missing) {
      int team = l->player.team;
      // A call-up may have no line left to borrow on the NHL roster. Try the affiliate too.
      auto substitute = [&](int club) {
        for (int id : teams[club]) {
          if (Role(people[id].position) == Role(l->player.position) && bio.get(id, "QwoG") == 1 &&
              totals.emplace(Key{id, team / 32}, *l).second)
            return true;
        }
        return false;
      };
      if (!substitute(team)) substitute(team < 32 ? farm[team] : parent[team]);
    }
    for (auto& [key, l] : totals) {
      auto [id, league] = key;
      bool goalie = people[id].position == 4;
      int row = stats.append();
      stats.put(row, "XWot", id * 150 + league);
      stats.put(row, "qEfv", id);
      stats.put(row, "jjMx", league);
      stats.put(row, "zXpZ", goalie);
      int team = people[id].assigned;
      if (team < 0 || team / 32 != league) team = l.player.team;
      stats.put(row, "BSXd", team + 1);
      if (!goalie) l.stats[18] = l.stats[6] + l.stats[7];
      for (int i = 1; i <= 21; ++i) stats.put(row, fields[i], l.stats[i] + (i == 11 ? 512 : 0));
      int games = l.stats[goalie ? 12 : 14];
      bio.put(id, league ? "thJq" : "FVmG", games);
      bio.put(id, league ? "VGDK" : "qdkw", games);
      bio.put(id, league ? "znVc" : "EDTM", l.stats[1] / 60);
    }
    report.lines = stats.size();
  }
};
}  // namespace

// Export order and unused record space can change when the database is imported.
// Compare every active record of each modified table, addressed by its tag.
void Verify(std::vector<uint8_t>& expected, std::vector<uint8_t> actual) {
  tdb::Db a, b;
  Check(tdb::Parse(expected, a, nullptr) && tdb::Parse(actual, b, nullptr) && tdb::ChainOk(b),
        "League readback failed");
  for (auto tag : {"WRGI", "yvnq", "kPYO", "wFSR", "MMxP", "rgQY", "CtBM", "HUMb", "xLuM", "RZbd"}) {
    Rows from(a, tag), to(b, tag);
    Check(from.size() == to.size() && from.t->rec_len == to.t->rec_len,
          std::string("League readback size ") + tag + " " + std::to_string(from.size()) + " / " +
              std::to_string(to.size()));
    for (int i = 0; i < from.size(); ++i)
      Check(!std::memcmp(tdb::Rec(a, *from.t, i), tdb::Rec(b, *to.t, i), from.t->rec_len),
            std::string("League readback mismatch ") + tag + " row " + std::to_string(i));
  }
}

Report Apply(const Season& season, std::vector<uint8_t>& dynasty) {
  tdb::Db db;
  std::string why;
  Check(tdb::Parse(dynasty, db, &why) && tdb::ChainOk(db), "Invalid league export: " + why);
  Report report;
  Calendar(db, season, report);
  Roster roster(db, report);
  roster.Build(season);
  roster.Stats(db, season);
  tdb::Seal(db);
  return report;
}
}  // namespace nhl::live
