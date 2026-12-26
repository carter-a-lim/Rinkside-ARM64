#include "offline/franchise/live_data.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <set>
#include <mutex>
#include <stdexcept>
#include <thread>

#include <json.hpp>
#include "offline/rosters/roster_upgrade.h"
#include <rex/platform.h>
#if defined(REX_PLATFORM_IOS) && REX_PLATFORM_IOS
#include "shared/app/macos/community.h"
#elif defined(__APPLE__)
#include <curl/curl.h>
#else
#include <windows.h>
#include <winhttp.h>
#endif

namespace nhl::live {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Totals, shots, penalties, minutes, powerPlays, powerPlayGoals, shortHanded,
                                   emptyNet)
namespace {
using Json = nlohmann::json;
using namespace std::string_literals;

// Franchise keys, not the NHL API's team IDs or the favorite tile's ordering.
constexpr const char* clubs[] = {"ANA", "WPG", "BOS", "BUF", "CGY", "CAR", "CHI", "COL", "CBJ", "DAL", "DET",
                                 "EDM", "FLA", "LAK", "MIN", "MTL", "NSH", "NJD", "NYI", "NYR", "OTT", "PHI",
                                 "UTA", "PIT", "STL", "SJS", "TBL", "TOR", "VAN", "WSH", "SEA", "VGK", "UTC",
                                 "BAK", "BEL", "HAM", "CLT", "COL", "GR",  "HFD", "HER", "IA",  "CLE", "LV",
                                 "MB",  "MIL", "ONT", "SPR", "PRO", "ROC", "RFD", "LAV", "CHI", "SD",  "SJ",
                                 "TUC", "CGY", "SYR", "TEX", "TOR", "ABB", "WBS", "CV",  "HSK"};
constexpr const char* names[] = {
    "anaheim_ducks",         "winnipeg_jets",       "boston_bruins",       "buffalo_sabres",
    "calgary_flames",        "carolina_hurricanes", "chicago_blackhawks",  "colorado_avalanche",
    "columbus_blue_jackets", "dallas_stars",        "detroit_red_wings",   "edmonton_oilers",
    "florida_panthers",      "los_angeles_kings",   "minnesota_wild",      "montreal_canadiens",
    "nashville_predators",   "new_jersey_devils",   "new_york_islanders",  "new_york_rangers",
    "ottawa_senators",       "philadelphia_flyers", "utah_mammoth",        "pittsburgh_penguins",
    "st_louis_blues",        "san_jose_sharks",     "tampa_bay_lightning", "toronto_maple_leafs",
    "vancouver_canucks",     "washington_capitals", "seattle_kraken",      "vegas_golden_knights"};
const std::string nhl = "api-web.nhle.com/v1/";
const std::string ahl = "lscluster.hockeytech.com/feed/?feed=";
// Public site identifier used by the AHL's embedded HockeyTech scoreboard.
const std::string site = "&client_code=ahl&key=ccb91f29d6744675";

void Require(bool valid, const char* error) {
  if (!valid) throw std::runtime_error(error);
}

std::string Get(const std::string& url) {
  constexpr size_t limit = 6 << 20;
#if defined(REX_PLATFORM_IOS) && REX_PLATFORM_IOS
  // iOS has no libcurl in the SDK; the same public HTTPS GETs go through
  // NSURLSession in community.mm.
  uint32_t status = 0;
  auto body = nhl::mac::PublicGet("https://" + url, 12000, limit, status);
  return status == 200 ? std::move(body) : std::string{};
#elif defined(__APPLE__)
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (initialized != CURLE_OK) return {};
  auto* client = curl_easy_init();
  if (!client) return {};
  std::string body;
  const auto https = "https://" + url;
  curl_easy_setopt(client, CURLOPT_URL, https.c_str());
  curl_easy_setopt(client, CURLOPT_USERAGENT, "RinkSide/1.0");
  curl_easy_setopt(client, CURLOPT_TIMEOUT_MS, 12000L);
  curl_easy_setopt(client, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(client, CURLOPT_WRITEDATA, &body);
  curl_easy_setopt(client, CURLOPT_WRITEFUNCTION, +[](char* bytes, size_t size, size_t count, void* user) -> size_t {
    auto& data = *static_cast<std::string*>(user);
    if (!size || count > (limit - data.size()) / size) return 0;
    data.append(bytes, size * count);
    return size * count;
  });
  long code = 0;
  if (curl_easy_perform(client) == CURLE_OK) curl_easy_getinfo(client, CURLINFO_RESPONSE_CODE, &code);
  curl_easy_cleanup(client);
  return code == 200 ? std::move(body) : std::string{};
#else
  struct Handle {
    HINTERNET ptr;
    ~Handle() {
      if (ptr) WinHttpCloseHandle(ptr);
    }
    operator HINTERNET() const { return ptr; }
  };
  const std::wstring wide(url.begin(), url.end());
  const auto path = wide.find(L'/');
  Handle session{WinHttpOpen(L"RinkSide/LiveStart", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0)};
  if (!session) return {};
  WinHttpSetTimeouts(session, 4000, 4000, 4000, 12000);
  Handle connection{WinHttpConnect(session, wide.substr(0, path).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)};
  if (!connection) return {};
  Handle request{WinHttpOpenRequest(connection, L"GET", wide.c_str() + path, nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
  DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, status = 0, size = sizeof(status);
  if (!request || !WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)) ||
      !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
      !WinHttpReceiveResponse(request, nullptr) ||
      !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) ||
      status != 200)
    return {};
  std::string body;
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  while (std::chrono::steady_clock::now() < end) {
    char buffer[16384];
    DWORD count;
    if (!WinHttpReadData(request, buffer, sizeof(buffer), &count) || body.size() + count > limit) break;
    if (!count) return body;
    body.append(buffer, count);
  }
  return {};
#endif
}

Json Read(const std::string& url) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt) std::this_thread::sleep_for(std::chrono::seconds(2));
    auto body = Get(url);
    if (body.empty()) continue;
    if (url.starts_with("capwages.com/")) {
      constexpr std::string_view marker = "id=\"__NEXT_DATA__\" type=\"application/json\">";
      auto at = body.find(marker);
      if (at == body.npos) continue;
      at += marker.size();
      body = body.substr(at, body.find("</script>", at) - at);
    } else if (body.front() == '(') {
      body = body.substr(1, body.rfind(')') - 1);
    }
    auto data = Json::parse(body, nullptr, false);
    if (data.is_array() || data.is_object()) return data;
  }
  throw std::runtime_error("Could not reach " + url.substr(0, url.find('/')));
}

int Number(const std::string& s) {
  int n = 0;
  const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
  Require(ec == std::errc() && p == s.data() + s.size(), "Invalid number in feed");
  return n;
}
int Num(const Json& row, const char* key) {
  const auto& v = row.at(key);
  if (v.is_number_integer()) return v.get<int>();
  return Number(v.get<std::string>());
}
int Date(std::string s) {
  Require(s.size() == 10 && s[4] == '-' && s[7] == '-', "Invalid game date");
  return Number(s.substr(0, 4) + s.substr(5, 2) + s.substr(8, 2));
}
int Club(const std::string& code, int start) {
  for (int i = start; i < start + 32; ++i)
    if (code == clubs[i]) return i;
  throw std::runtime_error("Unknown club in schedule");
}
int Position(const std::string& s) {
  return s == "G" ? 4 : s == "D" ? 3 : s == "C" ? 0 : s.starts_with("L") ? 1 : 2;
}
std::string Name(const Json& r) {
  return r.at("firstName").at("default").get<std::string>() + " " +
         r.at("lastName").at("default").get<std::string>();
}

void NhlClub(Season& out, int team, const std::string& season) {
  const std::string code = clubs[team];
  const auto schedule = Read(nhl + "club-schedule-season/" + code + "/" + season);
  for (auto& g : schedule.at("games")) {
    if (g.at("gameType") != 2 && g.at("gameType") != 1) continue;
    auto& h = g.at("homeTeam");
    auto& a = g.at("awayTeam");
    if (h.at("abbrev") != code) continue;  // each game appears in two club feeds
    bool done = g.at("gameState") == "OFF" || g.at("gameState") == "FINAL";
    std::string period = done ? g.at("gameOutcome").at("lastPeriodType").get<std::string>() : "";
    out.games.push_back({Date(g.at("gameDate")), team, Club(a.at("abbrev"), 0), done ? Num(h, "score") : 0,
                         done ? Num(a, "score") : 0, done, period != "REG", period == "SO", Num(g, "id")});
    out.games.back().preseason = g.at("gameType") == 1;
  }
  const auto roster = Read(nhl + "roster/" + code + "/" + season);
  for (auto group : {"forwards", "defensemen", "goalies"})
    for (auto& p : roster.at(group))
      out.active.push_back(
          {Name(p), team, Position(p.at("positionCode")), p.value("sweaterNumber", 0), p.at("birthDate")});
  const auto stats = Read(nhl + "club-stats/" + code + "/" + season + "/2");
  for (bool goalie : {false, true}) {
    for (auto& p : stats.at(goalie ? "goalies" : "skaters")) {
      int gp = Num(p, "gamesPlayed");
      if (!gp) continue;
      Line l{{Name(p), team, goalie ? 4 : Position(p.at("positionCode")), 0, {}}, Num(p, "playerId")};
      auto& f = l.stats;
      if (goalie) {
        f[1] = Num(p, "timeOnIce");
        f[2] = Num(p, "shotsAgainst");
        f[3] = Num(p, "goalsAgainst");
        f[5] = Num(p, "penaltyMinutes");
        f[6] = Num(p, "goals");
        f[16] = Num(p, "shutouts");
        f[7] = Num(p, "assists");
        f[12] = gp;
        f[13] = Num(p, "wins");
        f[14] = Num(p, "losses");
        f[8] = Num(p, "overtimeLosses");
      } else {
        f[1] = int(std::lround(p.value("avgTimeOnIcePerGame", 0.) * gp));
        f[4] = Num(p, "shots");
        f[5] = Num(p, "penaltyMinutes");
        f[6] = Num(p, "goals");
        f[7] = Num(p, "assists");
        f[11] = Num(p, "plusMinus");
        f[12] = Num(p, "powerPlayGoals");
        f[13] = Num(p, "shorthandedGoals");
        f[14] = gp;
        f[15] = Num(p, "gameWinningGoals");
      }
      out.lines.push_back(std::move(l));
    }
  }
}

void Farm(Season& out, int team, int id, int season) {
  const auto sid = std::to_string(season), tid = std::to_string(id);
  auto feed = [&](std::string view) {
    return Read(ahl + "modulekit&view=" + view + "&team_id=" + tid + "&client_code=ahl&fmt=json&season_id=" + sid +
                "&key=ccb91f29d6744675")
        .at("SiteKit");
  };
  const auto roster = feed("roster");
  for (auto& p : roster.at("Roster")) {
    if (!p.is_object() || Num(p, "active") != 1) continue;  // trailing staff list
    out.active.push_back(
        {p.at("name"), team, Position(p.at("position")), Num(p, "tp_jersey_number"), p.value("birthdate", "")});
  }
  const auto stats = feed("skaters");
  for (auto& p : stats.at("Skaters")) {
    if (p.at("position") == "G" || !Num(p, "games_played")) continue;
    if (!p.contains("first_name")) continue;  // breakdown rows below a traded player's total
    // The latest club publishes the season total. Previous clubs still list their own splits.
    if (Num(p, "latest_team_id") != id) continue;
    std::string name = p.at("name");
    if (name.ends_with(" (total)")) name.resize(name.size() - 8);
    Line l{{name, team, Position(p.at("position")), 0, p.value("sql_birthdate", "")}, Num(p, "player_id")};
    auto& f = l.stats;
    f[4] = Num(p, "shots");
    f[5] = Num(p, "penalty_minutes");
    f[6] = Num(p, "goals");
    f[7] = Num(p, "assists");
    f[8] = Num(p, "hits");
    f[11] = Num(p, "plus_minus");
    f[12] = Num(p, "power_play_goals");
    f[13] = Num(p, "short_handed_goals");
    f[14] = Num(p, "games_played");
    f[15] = Num(p, "game_winning_goals");
    f[19] = Num(p, "shootout_goals");
    f[20] = Num(p, "shootout_attempts");
    f[21] = Num(p, "shots_blocked_by_player");
    out.lines.push_back(std::move(l));
  }
  const auto goalies = Read(ahl + "statviewfeed&view=players&season=" + sid + "&team=" + tid +
                            "&position=goalies&league=4&sort=gaa&limit=100" + site + "&lang=en");
  for (auto& entry : goalies.at(0).at("sections").at(0).at("data")) {
    auto& p = entry.at("row");
    if (!p.contains("player_id") || !Num(p, "games_played")) continue;
    Line l{{p.at("name"), team, 4, 0, {}}, Num(p, "player_id")};
    auto& f = l.stats;
    auto time = p.at("minutes_played").get<std::string>();
    auto colon = time.find(':');
    Require(colon != time.npos, "Invalid goalie time");
    f[1] = Number(time.substr(0, colon)) * 60 + Number(time.substr(colon + 1));
    f[2] = Num(p, "shots");
    f[3] = Num(p, "goals_against");
    f[16] = Num(p, "shutouts");
    f[20] = Num(p, "shootout_attempts");
    f[17] = f[20] - Num(p, "shootout_goals_against");
    f[5] = Num(p, "penalty_minutes");
    f[6] = Num(p, "goals");
    f[7] = Num(p, "assists");
    f[8] = Num(p, "ot_losses");
    f[12] = Num(p, "games_played");
    f[13] = Num(p, "wins");
    f[14] = Num(p, "losses");
    out.lines.push_back(std::move(l));
  }
}

int Money(std::string s) {
  std::erase(s, '$');
  std::erase(s, ',');
  return Number(s);
}
void Contracts(Season& out, int team, int year) {
  const auto page = Read("capwages.com/teams/"s + names[team]);
  const auto& props = page.at("props").at("pageProps");
  Require(props.at("teamMetadata").at("tricode") == clubs[team], "Contract team changed");
  int cap = 0;
  for (auto& r : props.at("seasons"))
    if (r.at("season").get<std::string>().starts_with(std::to_string(year))) cap = Money(r.at("salaryCap"));
  Require(cap > 0, "Season salary cap unavailable");
  for (auto group : {"roster", "inactive", "non-roster"}) {
    for (auto& players : props.at("data").at(group))
      for (auto& p : players) {
        auto name = p.at("name").get<std::string>();
        auto comma = name.find(", ");
        if (comma == name.npos) continue;
        Contract deal{name.substr(comma + 2) + " " + name.substr(0, comma), team, 0, 0, 0, 0, false, false};
        deal.inactive = p.value("status", "") != "NHL" && team < 32;
        for (auto& c : p.at("contracts")) {
          const auto type = c.at("type").get<std::string>();
          bool twoWay = type.find("Two-Way") != type.npos || type == "Entry-Level Contract";
          auto& details = c.at("details");
          for (size_t i = 0; i < details.size(); ++i) {
            const auto& row = details.at(i);
            int start = Number(row.at("season").get<std::string>().substr(0, 4));
            if (start < year || start > year + 1 || (start > year && i)) continue;
            // Legacy's contract fields are $5,000 units on a $71.4m cap.
            auto share = Money(row.at("capHit"));
            auto teamName = props.at("teamMetadata").at("name").get<std::string>();
            if (row.contains("retention") && row.at("retention").contains(teamName))
              share = Money(row.at("retention").at(teamName).at("capHit"));
            int units = int(std::lround(14280. * share / cap));
            if (start == year) {
              deal.dollars = units;
              deal.years = int(details.size() - i);
              deal.twoWay = twoWay;
            } else {
              deal.extensionDollars = units;
              deal.extension = int(details.size());
              deal.extensionTwoWay = twoWay;
            }
          }
        }
        if (deal.years && deal.dollars) out.contracts.push_back(std::move(deal));
      }
  }
}
// Store only the fields used by the game, keyed by fixture and final score.
// Schedule, contracts, season stats and roster membership are always fetched.
struct Events {
  int draws = 0, wins = 0, hits = 0, giveaways = 0, takeaways = 0, blocks = 0, attempts = 0, goals = 0,
      ppAgainst = 0, shAgainst = 0, soLoss = 0;
  NLOHMANN_DEFINE_TYPE_INTRUSIVE(Events, draws, wins, hits, giveaways, takeaways, blocks, attempts, goals,
                                 ppAgainst, shAgainst, soLoss)
};
struct Box {
  Totals home, away;
  std::map<int, Events> players;
  NLOHMANN_DEFINE_TYPE_INTRUSIVE(Box, home, away, players)
};

Box NhlBox(const Game& g) {
  const auto url = nhl + "gamecenter/" + std::to_string(g.id) + "/";
  const auto plays = Read(url + "play-by-play");
  const auto rail = Read(url + "right-rail");
  Box box;
  int home = Num(plays.at("homeTeam"), "id");
  for (bool h : {true, false}) {
    auto& t = h ? box.home : box.away;
    auto& club = plays.at(h ? "homeTeam" : "awayTeam");
    Require(
        club.at("abbrev") == clubs[h ? g.home : g.away] && Num(club, "score") == (h ? g.homeScore : g.awayScore),
        "Game report changed");
    t.shots = Num(club, "sog");
    bool found = false;
    for (auto& stat : rail.at("teamGameStats")) {
      if (stat.at("category") != "powerPlay") continue;
      auto pp = stat.at(h ? "homeValue" : "awayValue").get<std::string>();
      t.powerPlayGoals = Number(pp.substr(0, pp.find('/')));
      t.powerPlays = Number(pp.substr(pp.find('/') + 1));
      found = true;
    }
    Require(found, "Incomplete game report");
  }
  int losingGoalie = 0;
  for (const auto& e : plays.at("plays")) {
    if (!e.contains("details")) continue;
    auto& d = e.at("details");
    auto& type = e.at("typeDescKey");
    bool h = d.value("eventOwnerTeamId", 0) == home;
    auto& t = h ? box.home : box.away;
    int goalie = d.value("goalieInNetId", 0);
    if (e.at("periodDescriptor").at("periodType") == "SO") {
      if (type == "goal" || type == "shot-on-goal" || type == "missed-shot") {
        int shooter = type == "goal" ? d.value("scoringPlayerId", 0) : d.value("shootingPlayerId", 0);
        ++box.players[shooter].attempts;
        ++box.players[goalie].attempts;
        if (type == "goal") {
          ++box.players[shooter].goals;
          ++box.players[goalie].goals;
        }
        if (goalie && h == (g.homeScore > g.awayScore)) losingGoalie = goalie;
      }
      continue;
    }
    if (type == "faceoff") {
      auto& winner = box.players[d.value("winningPlayerId", 0)];
      ++winner.draws;
      ++winner.wins;
      ++box.players[d.value("losingPlayerId", 0)].draws;
    } else if (type == "hit")
      ++box.players[d.value("hittingPlayerId", 0)].hits;
    else if (type == "takeaway")
      ++box.players[d.value("playerId", 0)].takeaways;
    else if (type == "giveaway")
      ++box.players[d.value("playerId", 0)].giveaways;
    else if (type == "blocked-shot")
      ++box.players[d.value("blockingPlayerId", 0)].blocks;
    else if (type == "penalty") {
      ++t.penalties;
      t.minutes += Num(d, "duration");
    } else if (type == "goal") {
      auto code = e.value("situationCode", "");
      if (code.size() != 4) continue;
      if (code[h ? 0 : 3] == '0') ++t.emptyNet;
      // Situation code is away goalie/skaters, home skaters/goalie.
      int difference = code[h ? 2 : 1] + code[h ? 3 : 0] - code[h ? 1 : 2] - code[h ? 0 : 3];
      if (difference < 0) {
        ++t.shortHanded;
        ++box.players[goalie].shAgainst;
      }
      if (difference > 0) ++box.players[goalie].ppAgainst;
    }
  }
  if (losingGoalie) ++box.players[losingGoalie].soLoss;
  box.players.erase(0);
  return box;
}

Box FarmBox(const Game& g) {
  const auto report =
      Read(ahl + "statviewfeed&view=gameSummary&game_id=" + std::to_string(g.id) + site + "&lang=en");
  Box box;
  Require(Num(report.at("details"), "id") == g.id, "Wrong AHL game");
  for (bool h : {true, false}) {
    const auto& club = report.at(h ? "homeTeam" : "visitingTeam");
    const auto& stats = club.at("stats");
    auto& t = h ? box.home : box.away;
    t.shots = Num(stats, "shots");
    t.powerPlays = Num(stats, "powerPlayOpportunities");
    t.powerPlayGoals = Num(stats, "powerPlayGoals");
    t.penalties = Num(stats, "infractionCount");
    t.minutes = Num(stats, "penaltyMinuteCount");
    if (g.shootout && (h ? g.homeScore < g.awayScore : g.awayScore < g.homeScore)) {
      const auto& shots = report.at("shootoutDetails").at(h ? "visitingTeamShots" : "homeTeamShots");
      if (!shots.empty()) box.players[Num(shots.back().at("goalie"), "id")].soLoss = 1;
    }
    for (auto& p : club.at("skaters")) {
      if (!Num(p.at("stats"), "faceoffAttempts")) continue;
      auto& f = box.players[Num(p.at("info"), "id")];
      f.draws = Num(p.at("stats"), "faceoffAttempts");
      f.wins = Num(p.at("stats"), "faceoffWins");
    }
  }
  for (const auto& period : report.at("periods"))
    for (const auto& goal : period.at("goals")) {
      auto& t = goal.at("team").at("id") == report.at("homeTeam").at("info").at("id") ? box.home : box.away;
      t.shortHanded += Num(goal.at("properties"), "isShortHanded");
      t.emptyNet += Num(goal.at("properties"), "isEmptyNet");
    }
  return box;
}

void Reports(Season& season, const Progress& progress) {
  namespace fs = std::filesystem;
  auto root = roster_upgrade::UserRoot();
  const auto path = root / "live-start-games.json";
  Json cache = Json::object();
  std::error_code ec;
  if (!root.empty() && fs::file_size(path, ec) < 24 * 1024 * 1024 && !ec) {
    std::ifstream file(path);
    auto data = Json::parse(file, nullptr, false);
    if (data.is_object()) cache = std::move(data);
  }
  std::map<std::pair<int, int>, Line*> players;
  for (auto& l : season.lines) players.try_emplace(std::pair{l.id, l.player.team / 32}, &l);
  std::mutex lock;
  int done = 0;
  std::atomic<int> next{0};
  std::atomic<bool> stop{false};
  std::exception_ptr failure;
  int total =
      std::count_if(season.games.begin(), season.games.end(), [](auto& g) { return g.final && !g.preseason; });
  auto worker = [&] {
    try {
      while (!stop) {
        int i = next++;
        if (i >= season.games.size()) return;
        auto& g = season.games[i];
        if (!g.final || g.preseason) continue;
        auto key = std::to_string(g.id) + "-" + std::to_string(g.homeScore) + "-" + std::to_string(g.awayScore);
        Box box;
        bool cached = false;
        {
          std::lock_guard guard(lock);
          if (cache.contains(key)) try {
              box = cache.at(key).get<Box>();
              cached = true;
            } catch (const Json::exception&) {
            }
        }
        if (!cached) {
          std::this_thread::sleep_for(std::chrono::milliseconds(90));
          box = g.home < 32 ? NhlBox(g) : FarmBox(g);
        }
        g.homeStats = box.home;
        g.awayStats = box.away;
        std::lock_guard guard(lock);
        if (!cached) cache[key] = box;
        for (auto& [id, e] : box.players) {
          auto it = players.find({id, g.home / 32});
          if (it == players.end()) continue;
          auto& f = it->second->stats;
          if (it->second->player.position == 4) {
            f[9] += e.ppAgainst;
            f[18] += e.shAgainst;
            f[20] += e.attempts;
            f[17] += e.attempts - e.goals;
            if (e.soLoss && f[8] > 0) {
              --f[8];
              ++f[11];
            }
          } else {
            f[2] += e.draws;
            f[3] += e.wins;
            f[8] += e.hits;
            f[9] += e.giveaways;
            f[10] += e.takeaways;
            f[19] += e.goals;
            f[20] += e.attempts;
            f[21] += e.blocks;
          }
        }
        progress(20 + 75 * ++done / total);
      }
    } catch (...) {
      std::lock_guard guard(lock);
      stop = true;
      if (!failure) failure = std::current_exception();
    }
  };
  {
    std::array<std::jthread, 4> threads;
    for (auto& t : threads) t = std::jthread(worker);
  }
  if (!root.empty()) {
    std::ofstream file(path);
    if (file) file << cache;
  }
  if (failure) std::rethrow_exception(failure);
}

}  // namespace

Season Download(int today, const Progress& progress) {
  const int year = today / 10000 - (today % 10000 < 800);
  const std::string season = std::to_string(year) + std::to_string(year + 1);
  Season out;
  out.date = today;
  int sid = 0;
  auto seasons = Read(ahl + "modulekit&view=seasons&client_code=ahl&fmt=json&key=ccb91f29d6744675");
  for (auto& s : seasons.at("SiteKit").at("Seasons"))
    if (s.at("season_name").get<std::string>().starts_with(std::to_string(year)) &&
        s.at("season_name").get<std::string>().find("Regular Season") != std::string::npos)
      sid = Num(s, "season_id");
  Require(sid > 0, "AHL season unavailable");
  auto schedule = Read(ahl + "modulekit&view=schedule&client_code=ahl&fmt=json&season_id=" + std::to_string(sid) +
                       "&key=ccb91f29d6744675");
  std::array<int, 64> ids{};
  for (auto& g : schedule.at("SiteKit").at("Schedule")) {
    int h = Club(g.at("home_team_code"), 32), a = Club(g.at("visiting_team_code"), 32);
    ids[h] = Num(g, "home_team");
    out.games.push_back({Date(g.at("date_played")), h, a, Num(g, "home_goal_count"), Num(g, "visiting_goal_count"),
                         Num(g, "final") != 0, Num(g, "overtime") != 0,
                         Num(g, "final") != 0 && Num(g, "shootout") != 0, Num(g, "game_id")});
  }
  Require(out.games.size() == 1152, "Incomplete AHL schedule");
  std::array<Season, 64> parts;
  std::atomic<int> next{0};
  std::atomic<bool> stop{false};
  std::mutex mutex;
  int finished = 0;
  std::exception_ptr failure;
  auto worker = [&] {
    try {
      while (!stop) {
        int team = next++;
        if (team >= 64) break;
        auto& part = parts[team];
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (team < 32) {
          NhlClub(part, team, season);
          Contracts(part, team, year);
          Require(part.contracts.size() >= 18, "Incomplete contract data");
        } else {
          Require(ids[team] != 0, "AHL club missing");
          Farm(part, team, ids[team], sid);
        }
        Require(part.active.size() >= 16 && part.active.size() <= 40, "Incomplete club roster");
        std::lock_guard lock(mutex);
        progress(++finished * 20 / 64);
      }
    } catch (...) {
      std::lock_guard lock(mutex);
      stop = true;
      if (!failure) failure = std::current_exception();
    }
  };
  {
    std::array<std::jthread, 4> threads;
    for (auto& t : threads) t = std::jthread(worker);
  }
  if (failure) std::rethrow_exception(failure);
  for (auto& part : parts) {
    out.games.insert(out.games.end(), part.games.begin(), part.games.end());
    out.active.insert(out.active.end(), part.active.begin(), part.active.end());
    out.lines.insert(out.lines.end(), part.lines.begin(), part.lines.end());
    out.contracts.insert(out.contracts.end(), part.contracts.begin(), part.contracts.end());
  }
  std::stable_sort(out.games.begin(), out.games.end(), [](auto& a, auto& b) { return a.date < b.date; });
  auto first = std::find_if(out.games.begin(), out.games.end(), [](auto& g) { return !g.preseason; });
  Require(first != out.games.end() && today >= first->date && today <= out.games.back().date,
          "Outside the regular season");
  std::array<int, 64> count{};
  std::set<int> games;
  for (const auto& g : out.games) {
    Require(g.id > 0 && games.insert(g.id).second, "Duplicate or invalid game ID");
    if (!g.preseason) {
      ++count[g.home];
      ++count[g.away];
      if (g.final) Require(!parts[g.home].lines.empty() && !parts[g.away].lines.empty(), "Missing club stats");
    }
    Require(g.home != g.away && (g.final ? g.date <= today && g.homeScore != g.awayScore : g.date >= today),
            "Schedule has unfinished or inconsistent games");
  }
  for (int i = 0; i < 64; ++i) Require(count[i] == (i < 32 ? 84 : 72), "Incomplete schedule");
  Reports(out, progress);
  return out;
}
}  // namespace nhl::live
