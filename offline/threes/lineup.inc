// Offline Play Now only. Apt owns the picker. Match readers see only a
// confirmed lineup and never write into the user's saved roster.
#include "shared/gameplay/threes_score.h"
#include "offline/threes/lineup.h"
#include "shared/input/ps_buttons.h"
#include "shared/input/pad_activity.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <atomic>
#include <mutex>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace nhl::threes {
namespace {
struct Player {
  int id, asset, rating, number, position;
  std::string name, photo, display;
};
struct Team {
  std::string logo, colour, abbreviation;
  std::vector<Player> roster;
  std::array<int, 6> picks{}; // C, W, D, G, reserve, reserve
};
std::array<Team, 2> teams;
std::array<std::array<int, 6>, 2> confirmed{};
std::mutex lineupMutex;
enum class Phase { Off, Selecting, Confirmed };
std::atomic<Phase> phase{Phase::Off};
thread_local std::optional<std::string> reply;
// Snapshot Side Select while it still exists. The intermission movie
// has no side selector, and a controller number is not a team number.
std::array<int, 4> sides{};
std::array<std::array<uint32_t, 4>, 4> consumed{};
struct Focus {
  int card, marked = -1;
  bool advance = false, ready = false;
};
std::array<Focus, 2> focus{};
std::atomic<int> difficulty{1};
std::atomic<int> target{7};
std::atomic<bool> moneyPuck{true}, winByTwo{false};
enum Rule { Criteria, Length, Limit, Margin, Money, Skill, Advance, RuleCount };
int settingsPad = -1, setting = 0, goalLimit = 7;
constexpr std::array levels{"ROOKIE", "PRO", "ALL-STAR", "SUPERSTAR"};
int editor = 0;
int rosterPad = -1;
int cursor = 0;
bool Human(int team) {
  return std::find(sides.begin(), sides.end(), team) != sides.end();
}
void ResetInput() {
  for (unsigned pad = 0; pad < sides.size(); ++pad)
    for (unsigned b = 0; b < 4; ++b)
      consumed[pad][b] = nhl::pad_activity::FacePresses(pad, b);
  focus = {Focus{0}, Focus{6}};
  rosterPad = settingsPad = -1;
}
std::array<bool, 12> dirty{};
bool intermission = false;

const Player* Find(const Team& t, int id) {
  for (const auto& p : t.roster)
    if (p.id == id) return &p;
  return nullptr;
}

// The dressed lineup is the pool that actually travels into the simulation.
// A skater can play any of the three roles, but a goalie can only fill G.
constexpr std::array roles{"CENTER", "WINGER", "DEFENSE", "GOALIE", "BENCH 1", "BENCH 2"};
constexpr std::array positions{"C", "LW", "RW", "D", "G"};
std::vector<Player> candidates;
int row = -1;

int Occupied(int id) {
  const auto& p = teams[cursor / 6].picks;
  const auto it = std::find(p.begin(), p.end(), id);
  return it == p.end() ? -1 : int(it - p.begin());
}

void OpenRoster() {
  candidates.clear();
  for (const auto& p : teams[cursor / 6].roster)
    if ((p.position == 4) == (cursor % 6 == 3)) candidates.push_back(p);
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const Player& a, const Player& b) { return a.rating > b.rating; });
  row = -1;
  for (int i = 0; i < int(candidates.size()); ++i)
    if (Occupied(candidates[i].id) < 0) {
      row = i;
      break;
    }
}

void RosterInput(std::string_view event) {
  if (event == "cancel") {
    row = -1;
    return;
  }
  if (event == "choose") {
    const int id = candidates[row].id;
    if (Occupied(id) < 0) {
      teams[cursor / 6].picks[cursor % 6] = id;
      dirty[cursor] = true;
      row = -1;
    }
    return;
  }
  const int n = int(candidates.size());
  if (event == "left" || event == "right") {
    if (n <= 9) return;
    const int other = row < 9 ? 9 : 0;
    for (int i = 0; i < 9; ++i) {
      const int dest = other + (row + i) % 9;
      if (dest < n && Occupied(candidates[dest].id) < 0) {
        row = dest;
        return;
      }
    }
  } else if (event == "up" || event == "down") {
    const int dir = event == "up" ? -1 : 1;
    for (int i = 1; i < n; ++i) {
      const int dest = (row + dir * i + n) % n;
      if (Occupied(candidates[dest].id) < 0) {
        row = dest;
        return;
      }
    }
  }
}

std::string RosterText(int index, char key) {
  if (key == 'B') return cursor % 6 == 3 ? "artAssets/rsgoalies.swf" : "artAssets/rstable.swf";
  if (key == 'G') return cursor % 6 == 3 ? "yes" : "no";
  if (key == 'H') return teams[cursor / 6].abbreviation + "    /    SELECT " + roles[cursor % 6];
  if (key == 'X') return row < 9 ? "65" : "654";
  if (key == 'Y') return std::to_string(141 + (row % 9) * 45);
  if (index >= int(candidates.size())) return "";
  const auto& p = candidates[index];
  const int held = Occupied(p.id);
  if (key == 'C') return held < 0 ? "0xffffff" : "0x8197ae";
  if (key == 'N') return p.name;
  if (key == 'U') return "#" + std::to_string(p.number);
  if (key == 'P') return positions[p.position];
  if (key == 'O') return std::to_string(p.rating);
  if (key == 'S') return held < 0 ? "" : roles[held];
  return "";
}

std::string Card(int idx, char key) {
  const auto& t = teams[idx / 6];
  if (key == 'd') return std::exchange(dirty[idx], false) ? "yes" : "no";
  if (key == 'c') return t.colour;
  if (key == 'z') return idx % 6 >= 4 ? "77" : "100";
  if (key == 'i') {
    auto colour = std::string_view(t.colour);
    if (colour.starts_with("0x")) colour.remove_prefix(2);
    unsigned rgb = 0;
    std::from_chars(colour.data(), colour.data() + colour.size(), rgb, 16);
    const unsigned light = 299 * (rgb >> 16 & 255) + 587 * (rgb >> 8 & 255) + 114 * (rgb & 255);
    return light > 145000 ? "0x0b111c" : "0xffffff";
  }
  if (key == 't') return t.logo;
  if (key == 'a') return t.logo.empty() ? t.abbreviation : "";
  const auto& f = focus[idx / 6];
  if (key == 'h') {
    if (Human(idx / 6) && !f.ready && !f.advance && idx == f.card) return "artAssets/rsfocus.swf";
    return idx == f.marked ? "artAssets/rsmarked.swf" : "artAssets/rscard.swf";
  }
  const auto* p = Find(t, t.picks[idx % 6]);
  if (!p) return "-";
  if (key == 'n') return p->display;
  if (key == 'w' || key == 'x') {
    // Fit the full name to the same card width without reducing its height.
    int width = 0;
    for (unsigned char c : p->display) {
      if ((c & 0xc0) == 0x80) continue;
      width += c == ' ' || c == 'I' ? 5 : c == 'M' || c == 'W' ? 15 : 11;
    }
    const int scale = std::min(90, 14000 / std::max(1, width));
    return std::to_string(key == 'w' ? scale : 78 - width * scale / 200);
  }
  if (key == 'q' || key == 'r') {
    const int rating = std::clamp(p->rating, 0, 99);
    return fmt::format("artAssets/rs3num{}.swf", key == 'q' ? rating / 10 : rating % 10);
  }
  if (key == 'u') return fmt::format("#{}", p->number);
  if (key == 's') return positions[p->position];
  // Keep each photo URL with its player, even when two cards swap in one frame.
  const unsigned slot = (idx / 6) * kPortraitsPerSide + unsigned(p - t.roster.data());
  return fmt::format("artAssets/rshead{}.swf", slot);
}
} // namespace

std::string PortraitSource(unsigned slot) {
  std::lock_guard lock(lineupMutex);
  const unsigned side = slot / kPortraitsPerSide, index = slot % kPortraitsPerSide;
  if (side >= teams.size() || index >= teams[side].roster.size()) return {};
  return teams[side].roster[index].photo;
}

int Target() { return target.load(); }
bool MoneyPuck() { return moneyPuck.load(); }
bool WinByTwo() { return Target() && winByTwo.load(); }
int Difficulty() { return difficulty.load(); }

// The animation bank opens before team select. Only the collision geometry
// needs this early signal. Gameplay still requires a confirmed lineup.
bool Selecting() { return phase.load() == Phase::Selecting && !nhl::online::InOnlineGame(); }
bool Active() { return phase.load() == Phase::Confirmed && !nhl::online::InOnlineGame(); }

bool TakeText(std::string& text) {
  if (!reply) return false;
  text = std::move(*reply);
  reply.reset();
  return true;
}

void Menu(std::string_view event) {
  if (!event.starts_with("RS3:")) return;
  event.remove_prefix(4);
  if (event.starts_with("hud ")) {
    reply = nhl::arcade::HudText(event.substr(4));
    return;
  }
  if (event == "advance") {
    reply = focus[editor].advance ? "yes" : "no";
    return;
  }
  if (event == "level") {
    reply = fmt::format("{}    /    {}", levels[Difficulty()],
                        Target() ? fmt::format("FIRST TO {}", Target()) : "3 PERIODS + OT");
    return;
  }
  if (event == "settings") {
    reply = settingsPad < 0 ? "no" : "yes";
    return;
  }
  if (event == "ruleIndex") {
    reply = std::to_string(setting);
    return;
  }
  if (event == "goals") {
    reply = Target() ? "yes" : "no";
    return;
  }
  if (event == "condition" || event == "limit" || event == "skillLevel" || event == "money" || event == "margin") {
    if (event == "condition") reply = Target() ? "Goal Limit" : "3 Periods + OT";
    if (event == "limit") reply = Target() ? std::to_string(Target()) : "-";
    if (event == "margin") reply = !Target() ? "-" : WinByTwo() ? "Yes" : "No";
    if (event == "money") reply = MoneyPuck() ? "Yes" : "No";
    if (event == "skillLevel") reply = levels[Difficulty()];
    return;
  }
  if (event == "home" || event == "away") {
    const int side = event == "away";
    reply = !Human(side) || focus[side].ready ? "yes" : "no";
    return;
  }
  if (event == "optionsButton") {
    reply = nhl::ps_buttons::ActiveIcons() == nhl::ps_buttons::Icons::PlayStation ? "yes" : "no";
    return;
  }
  if (event.starts_with("button ") && event.size() == 8) {
    using nhl::ps_buttons::Icons;
    const auto set = nhl::ps_buttons::ActiveIcons();
    char key = event.back();
    if (set == Icons::Switch) {
      const auto index = std::string_view("abxy").find(key);
      if (index != std::string_view::npos) key = "bayx"[index];
    }
    reply = fmt::format("artAssets/rs{}{}.swf", set == Icons::PlayStation ? "ps" : "xb", key);
    return;
  }
  if (event == "active") {
    reply = Active() ? "yes" : "no";
    return;
  }
  if (event == "break" || event == "new") {
    row = -1;
    candidates.clear();
    ResetInput();
    dirty.fill(true);
  }
  if (event == "break" && Active()) {
    std::lock_guard lock(lineupMutex);
    intermission = true;
    editor = Human(0) ? 0 : 1;
    for (int s : {0, 1})
      teams[s].picks = confirmed[s];
    return;
  }
  if (event == "reset" || event == "select") {
    phase = event == "select" ? Phase::Selecting : Phase::Off;
    return;
  }
  if (event == "new") {
    phase = Phase::Selecting;
    sides.fill(2);
    editor = 0;
    intermission = false;
    std::lock_guard lock(lineupMutex);
    teams = {};
    return;
  }
  if (event == "list") {
    reply = row >= 0 ? "yes" : "no";
    return;
  }
  if (event == "commit") {
    std::lock_guard lock(lineupMutex);
    for (int s : {0, 1}) {
      confirmed[s] = teams[s].picks;
      const auto& p = confirmed[s];
      REXLOG_INFO("[threes] team {} C {} W {} D {} G {} bench {} {}", s, p[0], p[1], p[2], p[3], p[4], p[5]);
    }
    phase = Phase::Confirmed;
    return;
  }
  if (event.starts_with("input ")) {
    reply = "ignore";
    event.remove_prefix(6);
    if (event.size() < 3 || event[0] < '0' || event[0] > '3' || event[1] != ' ') return;
    const int pad = event[0] - '0';
    event.remove_prefix(2);
    const int side = sides[pad];
    // Ignore repeats even across a screen change (jersey -> cards -> roster).
    const std::array<std::string_view, 4> actions{"choose", "cancel", "swap", "settings"};
    const auto it = std::find(actions.begin(), actions.end(), event);
    if (it != actions.end()) {
      const unsigned button = unsigned(it - actions.begin());
      const auto serial = nhl::pad_activity::FacePresses(pad, button);
      if (std::exchange(consumed[pad][button], serial) == serial) return;
    }
    if (row >= 0) {
      if (pad != rosterPad || event == "start") return;
      RosterInput(event);
      if (row < 0) rosterPad = -1;
      reply = "render";
      return;
    }
    const bool spectator = !Human(0) && !Human(1);
    if (side == 2 && !spectator) return;
    // The lineup owner or a CPU-vs-CPU spectator can set the match rules.
    // Freeze both lineups until this pad closes the settings.
    if (settingsPad >= 0) {
      if (pad != settingsPad) return;
      reply = "render";
      if (event == "cancel" || event == "settings" || event == "start" ||
          (event == "choose" && setting == Advance)) {
        settingsPad = -1;
      } else if (event == "up" || event == "down") {
        do {
          setting = (setting + RuleCount + (event == "up" ? -1 : 1)) % RuleCount;
        } while (setting == Length || (!Target() && (setting == Limit || setting == Margin)));
      } else if (event == "left" || event == "right" || event == "choose") {
        const int step = event == "left" ? -1 : 1;
        switch (setting) {
          case Criteria: target = Target() ? 0 : goalLimit; break;
          case Limit:
            goalLimit = 1 + (goalLimit - 1 + step + 20) % 20;
            target = goalLimit;
            break;
          case Margin: winByTwo = !WinByTwo(); break;
          case Money: moneyPuck = !MoneyPuck(); break;
          case Skill: difficulty = (Difficulty() + step + 4) % 4; break;
        }
      }
      return;
    }
    if (event == "settings") {
      if (!intermission && !focus[0].ready && !focus[1].ready) {
        settingsPad = pad;
        setting = 0;
        reply = "render";
      }
      return;
    }
    if (spectator) {
      if (event == "start") reply = "commit";
      if (event == "cancel") reply = "back";
      return;
    }
    editor = side;
    auto& f = focus[side];
    reply = "render";
    if (event == "cancel") {
      if (f.ready) { f.ready = false; dirty[f.card] = true; return; }
      if (f.marked >= 0) { dirty[f.marked] = true; f.marked = -1; return; }
      if (intermission && Human(1 - side)) {
        std::lock_guard lock(lineupMutex);
        teams[side].picks = confirmed[side];
        dirty.fill(true);
        event = "start";
      } else {
        reply = "back";
        return;
      }
    }
    if (f.ready) return;
    cursor = f.card;
    if (event == "start" || (event == "choose" && f.advance)) {
      f.ready = true;
      f.advance = false;
      f.marked = -1;
      dirty.fill(true);
      if (!Human(1 - side) || focus[1 - side].ready) reply = "commit";
      return;
    }
    if (event == "swap" || (intermission && event == "choose")) {
      if (f.advance || cursor % 6 == 3) return;
      dirty[cursor] = true;
      if (f.marked < 0) f.marked = cursor;
      else {
        dirty[f.marked] = true;
        auto& picks = teams[side].picks;
        std::swap(picks[cursor % 6], picks[f.marked % 6]);
        f.marked = -1;
      }
      return;
    }
    if (event == "choose") {
      dirty[cursor] = true;
      if (f.marked >= 0) dirty[f.marked] = true;
      f.marked = -1;
      OpenRoster();
      if (row >= 0) rosterPad = pad;
      return;
    }
    // Bench is outside the two active columns on both sides.
    constexpr int grid[2][6] = {{0, 1, 4, 2, 3, 5}, {10, 6, 7, 11, 8, 9}};
    const auto& cells = grid[side];
    int cell = int(std::find(cells, cells + 6, cursor) - cells);
    if (f.advance) {
      f.advance = false;
      if (event == "down") cell %= 3;
    } else if (event == "down" && cell >= 3) {
      f.advance = true;
      if (f.marked >= 0) dirty[f.marked] = true;
      f.marked = -1;
    } else if (event == "up" || event == "down")
      cell = (cell + 3) % 6;
    else
      cell = cell / 3 * 3 + (cell % 3 + (event == "left" ? 2 : 1)) % 3;
    dirty[cursor] = dirty[cells[cell]] = true;
    f.card = cells[cell];
    return;
  }
  std::istringstream input{std::string(event)};
  std::string op;
  int side;
  if (!(input >> op >> side)) return;
  if (op == "side" && unsigned(side) < sides.size()) {
    int team;
    if (input >> team && unsigned(team) < 2) sides[side] = team;
    return;
  }
  if (op == "skill" && unsigned(side) < 4) {
    difficulty = side;
    return;
  }
  if (op.size() == 1 && side >= 0 && side < 18 && op[0] >= 'A' && op[0] <= 'Z') {
    reply = RosterText(side, op[0]);
    return;
  }
  if (op.size() == 1 && side >= 0 && side < 12) {
    reply = Card(side, op.front());
    return;
  }
  if (side < 0 || side > 1) return;
  auto& t = teams[side];
  if (op == "team") {
    int logo;
    if (!(input >> logo >> t.colour >> t.abbreviation)) return;
    if (HasCardArt(fmt::format("teamlogos/t{}", logo))) t.logo = fmt::format("artAssets/teamLogos/t{}.swf", logo);
  }
  if (op == "player") {
    Player p{};
    if (!(input >> p.id >> p.asset >> p.rating >> p.number >> p.position) || unsigned(p.position) > 4) return;
    std::getline(input >> std::ws, p.name);
    if (const auto sep = p.name.find('|'); sep != std::string::npos) {
      const auto first = p.name.substr(sep + 1);
      p.name.resize(sep);
      if (!first.empty() && first != "undefined" && first != "null") p.display = first + " ";
    }
    p.display += p.name;
    // The last portrait directory also holds IDs beyond 12000 in newer packs.
    const int lo = std::clamp((p.asset - 1) / 4000 * 4000, 0, 8000);
    const auto file = fmt::format("p{}_{}/p{}", lo ? lo + 1 : 0, lo + 4000, p.asset);
    p.photo = HasCardArt("playerheads/" + file) ? "artassets/playerheads/" + file + ".big"
                                                : "artassets/playerheads/silhouettes/p60003.big";
    std::lock_guard lock(lineupMutex);
    t.roster.push_back(std::move(p));
  }
  if (op == "pick")
    for (int& id : t.picks)
      input >> id;
}

// Match rosters use a different order from the front end. Identify by
// player ID in each 624-byte record, including both goalies at 18 and 19.
int Index(uint8_t* base, uint32_t record, int id) {
  for (int i = 0; i < 20; ++i)
    if (REX_LOAD_U16(record + 624 * i + 618) == id) return i;
  return -1;
}

void PrepareTeam(uint8_t* base, unsigned team, uint32_t record) {
  if (!Active() || team > 1 || !record) return;
  std::lock_guard lock(lineupMutex);
  for (const unsigned start : {38036u, 38268u}) {
    const auto& p = confirmed[team];
    for (unsigned s = 0; s < 4; ++s) {
      const int index = Index(base, record, p[s]);
      const int pos = std::array{1, 0, 12, 50}[s];
      if (index < 0 || (index >= 18) != (s == 3)) continue;
      const int old = REX_LOAD_U8(record + start + pos);
      for (int j = 0; j < (s == 3 ? 2 : 18); ++j) {
        const auto addr = record + start + (s == 3 ? 50 : 0) + j;
        if (REX_LOAD_U8(addr) == index) REX_STORE_U8(addr, old);
      }
      REX_STORE_U8(record + start + pos, index);
    }
  }
  REXLOG_INFO("[threes] match roster {} starters {} {} {} {}", team, unsigned(REX_LOAD_U8(record + 38037)),
              unsigned(REX_LOAD_U8(record + 38036)), unsigned(REX_LOAD_U8(record + 38048)),
              unsigned(REX_LOAD_U8(record + 38086)));
}

int Skater(uint8_t* base, int team, int slot) {
  const uint32_t record = REX_LOAD_U32(0x83C1D610);
  if (!record || (slot != 4 && slot != 3 && slot != 1)) return -1;
  std::lock_guard lock(lineupMutex);
  return Index(base, record + team * 38520, confirmed[team][slot == 4 ? 0 : slot == 3 ? 1 : 2]);
}
} // namespace nhl::threes
