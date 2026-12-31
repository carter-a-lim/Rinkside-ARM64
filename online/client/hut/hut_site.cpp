#include "online/client/hut/hut_site.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <json.hpp>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

#include <rex/logging.h>

#include "online/client/hut/hut_squad_reload.h"
#include "online/client/profile/account.h"

namespace nhl::hut_site {

const char* const kKindNames[kKinds] = {"Players", "Coaches", "Jerseys", "Logos", "Training", "Healing", "Arenas", "Other"};

namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// --- Reading JSON -------------------------------------------------------------------------------

int Int(const Json& j, int fallback = 0) { return j.is_number() ? int(j.get<double>()) : j.is_boolean() ? int(j.get<bool>()) : fallback; }
int Int(const Json& j, const char* key, int fallback = 0) {
  const auto it = j.find(key);
  return it != j.end() ? Int(*it, fallback) : fallback;
}
std::string Text(const Json& j) { return j.is_string() ? j.get<std::string>() : std::string(); }
std::string Text(const Json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() ? Text(*it) : std::string();
}
// The member, or an empty array: loops need no more checks.
const Json& List(const Json& j, const char* key) {
  static const Json none = Json::array();
  const auto it = j.is_object() ? j.find(key) : j.end();
  return j.is_object() && it != j.end() && it->is_array() ? *it : none;
}
const Json& At(const Json& row, size_t i) {
  static const Json none;
  return row.is_array() && i < row.size() ? row[i] : none;
}
template <size_t N>
void Fill(std::array<int, N>& out, const Json& list) {
  for (size_t i = 0; i < N; ++i) out[i] = Int(At(list, i));
}
Json Parse(const std::string& text) {
  Json j = Json::parse(text, nullptr, false);
  return j.is_discarded() ? Json() : j;
}

// --- The card site's list: the names behind the numbers ------------------------------------------

struct CardSet {
  Json all;
  std::unordered_map<int, const Json*> cards;
};

Kind KindOf(int t) {
  return t <= 5 ? Kind::kPlayers : t == 7 ? Kind::kCoaches : t == 11 ? Kind::kJerseys : t == 13 ? Kind::kLogos
       : t >= 51 && t <= 81 ? Kind::kTraining : t >= 211 && t <= 214 ? Kind::kHealing : t == 12 ? Kind::kArenas : Kind::kOther;
}

void SetTeam(Card& c, const CardSet* set, int team) {
  c.team = team;
  if (!set || team < 0) return;
  const auto teams = set->all.find("teams");
  if (teams == set->all.end()) return;
  const auto t = teams->find(std::to_string(team));
  if (t == teams->end()) return;
  c.team_name = Text(*t, "n");
  c.team_short = Text(*t, "a");
  if (const auto leagues = set->all.find("leagues"); leagues != set->all.end() && leagues->is_object())
    c.league = Text(*leagues, std::to_string(Int(*t, "l")).c_str());
  if (const std::string hex = Text(At(List(*t, "c"), 0)); hex.size() == 7) c.team_color = uint32_t(std::strtoul(hex.c_str() + 1, nullptr, 16));
  if (Int(*t, "p")) c.team_picture = "/hut-picture/teams/" + std::to_string(team) + ".png";
}

// [db, sub type, rating, rare, team, player's name, mark, id], as hut-cards.js reads it.
Card ReadCard(const CardSet* set, const Json& row) {
  Card c;
  c.db = Int(At(row, 0)), c.sub_type = Int(At(row, 1)), c.rating = Int(At(row, 2)), c.rare = Int(At(row, 3)) != 0;
  c.mark = Int(At(row, 6)), c.id = Int(At(row, 7));
  c.kind = KindOf(c.sub_type);
  c.tier = c.rating >= 80 || (!c.rating && c.rare) ? 3 : c.rating >= 70 ? 2 : 1;
  c.name = Text(At(row, 5));
  const Json* known = nullptr;
  if (set)
    if (const auto it = set->cards.find(c.db); it != set->cards.end()) known = it->second;
  const auto word = [&](size_t i) { return Text(At(*known, i)); };
  const auto number = [&](size_t i) { return Int(At(*known, i)); };
  switch (c.kind) {
    case Kind::kPlayers:
      SetTeam(c, set, Int(At(row, 4), -1));
      c.set = (c.db >> 28) == 2 ? 2 : 0;
      c.last = c.name;
      if (known) {
        c.name = word(1) + " " + word(2), c.last = word(2), c.set = number(13);
        if (number(15)) c.picture = "/hut-picture/players/" + std::to_string(c.db % 16777216) + ".png";
        for (size_t i = 7; i < 12; ++i) c.worth += number(i);
      }
      c.worth += c.rating * 1e4 + c.set * 2e3 + c.rare * 1e3;
      break;
    case Kind::kCoaches:
      if (known) c.name = word(1) + " " + word(2);
      break;
    case Kind::kJerseys:
      if (known) SetTeam(c, set, number(1)), c.name = c.team_name, c.about = word(2);
      break;
    case Kind::kLogos:
      if (known) SetTeam(c, set, number(1)), c.name = c.team_name, c.about = c.league;
      break;
    case Kind::kTraining:
      if (known) {
        SetTeam(c, set, Int(At(*known, 4), -1));
        c.name = word(2), c.about = number(3) ? word(1) + " training, +" + std::to_string(number(3)) : word(1), c.worth = number(3);
      }
      break;
    case Kind::kHealing:
      if (known) c.name = word(1), c.worth = number(2), c.about = "Injury " + std::to_string(number(2)) + (number(2) == 1 ? " game shorter" : " games shorter");
      break;
    case Kind::kArenas:
      if (known) c.name = word(1);
      break;
    default: break;
  }
  if (c.kind != Kind::kPlayers) c.worth += c.rare * 1e3;
  if (c.name.empty() || c.name == " ") {
    c.name = kKindNames[int(c.kind)];
    if (c.name.ends_with('s')) c.name.pop_back();
  }
  c.text = Fold(c.name + " " + c.about + " " + c.team_name);
  return c;
}

// --- What the answers say ------------------------------------------------------------------------

Club ReadClub(const Json& j) {
  Club c;
  c.team = Text(j, "team"), c.player = Text(j, "player"), c.abbr = Text(j, "abbr"), c.logo = Int(j, "logo", -1);
  c.w = Int(j, "w"), c.l = Int(j, "l"), c.otl = Int(j, "otl");
  c.cups = Int(j, "cups"), c.lineup = Int(j, "lineup"), c.cards = Int(j, "cards");
  return c;
}

Me ReadMe(const Json& j) {
  Me m;
  m.loaded = true;
  m.club = Int(j, "club") != 0;
  m.team = Text(j, "team"), m.abbr = Text(j, "abbr"), m.logo = Int(j, "logo", -1), m.coins = Int(j, "coins");
  m.new_items = Int(j, "new_items"), m.new_items_max = Int(j, "new_items_max"), m.bid_step = std::max(1, Int(j, "bid_step", 1));
  for (const Json& id : List(j, "listed")) m.listed.push_back(Int(id));
  for (const Json& b : List(j, "bids")) m.bids.push_back({Int(b, "id"), Int(b, "bid"), Int(b, "leading") != 0});
  return m;
}

Lineup ReadLineup(const CardSet* set, const Json& j) {
  Lineup l;
  l.loaded = true;
  l.version = Text(j, "v"), l.live = Text(j, "live"), l.coach = Int(j, "coach"), l.salary = Int(j, "salary");
  l.chemistry = Int(j, "chemistry"), l.offence = Int(j, "offence"), l.defence = Int(j, "defence"), l.goalies = Int(j, "goalies"), l.star = Int(j, "star");
  Fill(l.places, List(j, "places"));
  Fill(l.line_chemistry, List(j, "line_chemistry"));
  Fill(l.boosts, List(j, "boosts"));
  const Json& lines = List(j, "lines");
  for (size_t i = 0; i < l.lines.size(); ++i) {
    const int place = Int(At(lines, i), -1);
    l.lines[i] = place >= 0 && place < int(l.places.size()) ? place : -1;
  }
  for (size_t i = 0; i < l.links.size(); ++i) Fill(l.links[i], At(List(j, "links"), i));
  for (const Json& c : List(j, "cards")) {
    LineupCard x;
    const auto field = [&](const char* key) { return c.contains(key) ? c[key] : Json(); };
    x.card = ReadCard(set, Json::array({field("db"), field("sub"), field("rating"), field("rare"), field("team"), field("name"), 0, field("id")}));
    x.uses = Int(c, "uses"), x.hurt = Int(c, "hurt"), x.salary = Int(c, "salary"), x.type = Int(c, "type");
    Fill(x.attrs, List(c, "attrs"));
    Fill(x.training, List(c, "training"));
    l.cards[x.card.id] = std::move(x);
  }
  return l;
}

Team ReadTeam(const CardSet* set, const Json& j, const std::string& asked) {
  Team t;
  t.asked = asked, t.player = Text(j, "player"), t.name = Text(j, "team");
  for (const Json& c : List(j, "cards")) t.cards.push_back(ReadCard(set, c));
  if (const auto squad = j.find("squad"); squad != j.end() && squad->is_object()) {
    const auto add = [&](std::vector<int>& to, const char* key) {
      for (const Json& i : List(*squad, key))
        if (Int(i, -1) >= 0 && Int(i) < int(t.cards.size())) to.push_back(Int(i));
    };
    add(t.lineup, "players");
    add(t.scratches, "scratches");
    if (const int coach = Int(*squad, "coach", -1); coach >= 0 && coach < int(t.cards.size())) t.coach = coach;
  }
  return t;
}

// --- The thread ----------------------------------------------------------------------------------

struct Job {
  int ticket = 0;
  std::function<Result()> work;
};

std::mutex g_mutex;  // all below
std::condition_variable g_wake;
std::shared_ptr<const Site> g_site = std::make_shared<Site>();
std::deque<Job> g_jobs;
int g_next_ticket = 1, g_busy = 0;
std::map<int, Result> g_results;
View g_view = View::kTeams;
std::string g_team;
Clock::time_point g_looked{};
bool g_fresh = false;  // the view changed, or something was done: ask now

// The thread's own.
std::shared_ptr<const CardSet> t_set;
Clock::time_point t_set_next{};
std::map<std::string, std::string> t_said;  // path -> its last answer: the same again changes nothing

void Publish(const std::function<void(Site&)>& change) {
  std::lock_guard lock(g_mutex);
  auto next = std::make_shared<Site>(*g_site);
  change(*next);
  g_site = std::move(next);
}

std::string Escaped(const std::string& s) {
  std::string out;
  for (const unsigned char c : s) {
    if (std::isalnum(c) || c == '_' || c == '-') {
      out += char(c);
    } else {
      char hex[4];
      std::snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

void LoadSet() {
  if (t_set || Clock::now() < t_set_next) return;
  t_set_next = Clock::now() + 60s;
  auto set = std::make_shared<CardSet>();
  set->all = Parse(account::Ask("/hut-picture/cards.json").text);
  for (const char* key : {"players", "jerseys", "logos", "training", "coaches", "healing", "arenas"})
    for (const Json& c : List(set->all, key)) set->cards.emplace(Int(At(c, 0)), &c);
  if (set->cards.empty()) {
    REXLOG_WARN("[hut] the list of cards didn't come: names from the server only");
    return;
  }
  REXLOG_INFO("[hut] {} cards known", set->cards.size());
  t_set = std::move(set);
  t_said.clear();
}

// Asks for `path`; `read` runs for a new answer. The status, 0 without one.
uint32_t Refresh(const std::string& path, const std::string& body, const std::function<void(const Json&)>& read) {
  const account::Answer a = account::Ask(path, body);
  if (a.status != 200) return a.status;
  std::string& said = t_said[path];
  if (said == a.text) return a.status;
  const Json j = Parse(a.text);
  if (!j.is_object()) return 0;
  said = a.text;
  read(j);
  return a.status;
}

uint32_t RefreshLineup() {
  return Refresh("/api/hut/lineup", "{}", [](const Json& j) {
    const Lineup l = ReadLineup(t_set.get(), j);
    Publish([&](Site& s) { s.lineup = l; });
  });
}

void RefreshAll(View view, const std::string& team) {
  LoadSet();
  const CardSet* set = t_set.get();
  uint32_t worst = 200;
  const auto note = [&](uint32_t status) { if (status != 200) worst = status; };
  note(Refresh("/api/hut/me", "{}", [](const Json& j) { Publish([&](Site& s) { s.me = ReadMe(j); }); }));
  if (view != View::kPacks)
    note(Refresh("/api/hut/clubs", "", [](const Json& j) {
      std::vector<Club> clubs;
      for (const Json& c : List(j, "clubs")) clubs.push_back(ReadClub(c));
      Publish([&](Site& s) { s.clubs = std::move(clubs), s.clubs_loaded = true; });
    }));
  if (view == View::kAuctions)
    note(Refresh("/api/hut/auctions", "", [&](const Json& j) {
      std::vector<Auction> list;
      for (const Json& a : List(j, "auctions")) {
        Auction x;
        x.id = Int(a, "id"), x.start = Int(a, "start"), x.bid = Int(a, "bid"), x.buy = Int(a, "buy"), x.bids = Int(a, "bids");
        x.ends = a.contains("ends") && a["ends"].is_number() ? a["ends"].get<int64_t>() : 0;
        x.seller = Text(a, "seller");
        if (a.contains("card")) x.card = ReadCard(set, a["card"]);
        list.push_back(std::move(x));
      }
      const int total = Int(j, "total");
      Publish([&](Site& s) { s.auctions = std::move(list), s.auctions_total = total, s.auctions_loaded = true; });
    }));
  if (view == View::kPacks)
    note(Refresh("/api/hut/packs", "", [](const Json& j) {
      std::vector<Pack> packs;
      for (const Json& p : List(j, "packs")) packs.push_back({Int(p, "id"), Int(p, "cost"), Int(p, "art"), Int(p, "cards"), Text(p, "name"), Text(p, "about")});
      Publish([&](Site& s) { s.packs = std::move(packs), s.packs_loaded = true; });
    }));
  if (view == View::kTeam && !team.empty()) {
    const std::string path = "/api/hut/club/" + Escaped(team);
    if (Get()->team.asked != team) t_said.erase(path);  // another one was shown since
    const uint32_t status = Refresh(path, "", [&](const Json& j) {
      const Team t = ReadTeam(set, j, team);
      Publish([&](Site& s) { s.team = t; });
    });
    if (status == 404) {
      Publish([&](Site& s) { s.team = {}, s.team.asked = team, s.team.missing = true; });
    } else {
      note(status);
    }
    if (Get()->me.club) note(RefreshLineup());
  }
  const std::string trouble = worst == 200 ? "" : worst == 401 ? "Sign in again in the RinkSide launcher." : worst == 503 ? "Hockey Ultimate Team isn't available right now." : "Can't reach the server. Trying again in a moment.";
  if (Get()->trouble != trouble) Publish([&](Site& s) { s.trouble = trouble; });
}

std::chrono::milliseconds Every(View v) { return v == View::kAuctions ? 5000ms : v == View::kTeam ? 8000ms : v == View::kTeams ? 20000ms : 30000ms; }

void Worker() {
  auto next = Clock::now();
  for (;;) {
    Job job;
    View view;
    std::string team;
    {
      std::unique_lock lock(g_mutex);
      const auto looked = [] { return Clock::now() - g_looked < 1s; };
      while (g_jobs.empty() && !(looked() && (g_fresh || Clock::now() >= next))) g_wake.wait_for(lock, 250ms);
      if (!g_jobs.empty()) job = std::move(g_jobs.front()), g_jobs.pop_front();
      view = g_view, team = g_team;
      g_fresh = false;
    }
    if (job.work) {
      Result r = job.work();
      RefreshAll(view, team);
      std::lock_guard lock(g_mutex);
      g_results[job.ticket] = std::move(r);
      g_busy = 0;
    } else {
      RefreshAll(view, team);
    }
    next = Clock::now() + Every(view);
  }
}

void Start() {
  static std::once_flag once;
  std::call_once(once, [] { std::thread(Worker).detach(); });
}

int Queue(std::function<Result()> work) {
  Start();
  std::lock_guard lock(g_mutex);
  if (g_busy) return 0;
  g_busy = g_next_ticket++;
  g_jobs.push_back({g_busy, std::move(work)});
  g_wake.notify_one();
  return g_busy;
}

struct Said {
  account::Answer raw;
  Json body;
  bool ok() const { return raw.status == 200; }
  // Whether the server decided: not when it was never reached, broke, or told us to slow down.
  bool answered() const { return raw.status != 0 && raw.status < 500 && raw.status != 429; }
};
Said Tell(const char* what, const Json& body) {
  Said s{account::Ask(std::string("/api/hut/") + what, body.dump()), {}};
  s.body = Parse(s.raw.text);
  return s;
}
Result Outcome(const Said& s, const char* lost = "No answer from the server. Your coins and cards show whether it went through.") {
  Result r;
  r.ok = s.ok();
  if (r.ok) return r;
  r.error = Text(s.body, "error");
  if (!s.answered() && s.raw.status != 429) r.error = lost;
  if (r.error.empty()) r.error = s.raw.status == 429 ? "That was a lot at once. Wait a few seconds." : "That didn't work. Try again.";
  return r;
}

Result DoDress(const std::string& op, int a, int b) {
  const std::string before = Get()->lineup.version;
  Json body{{"op", op}, {"v", before}};
  if (op == "swap") body["a"] = a, body["b"] = b;
  if (op == "put" || op == "reserve") body["slot"] = a, body["card"] = b;
  if (op == "remove" || op == "coach") body["card"] = b;
  const Said s = Tell("dress", body);
  if (s.ok()) {
    const Lineup l = ReadLineup(t_set.get(), s.body);
    Publish([&](Site& site) { site.lineup = l; });
    t_said["/api/hut/lineup"] = s.raw.text;
    hut_squad::Reload();
    return {true};
  }
  // Refused, or the answer was lost: what the server has now is what counts.
  t_said.erase("/api/hut/lineup");
  RefreshLineup();
  Result r = Outcome(s, "No answer from the server. Your lineup is as shown.");
  if (!s.answered() && Get()->lineup.version != before) {
    hut_squad::Reload();
    return {true};
  }
  return r;
}

Result DoOpen(int pack, int cost) {
  // One id for this press, sent until the server answers: however often it arrives, it opens one pack.
  std::random_device random;
  std::string order;
  for (int i = 0; i < 4; ++i) {
    char part[9];
    std::snprintf(part, sizeof(part), "%08x", unsigned(random()));
    order += part;
  }
  Said s;
  for (int n = 0; n < 5; ++n) {
    if (n) std::this_thread::sleep_for(1200ms);
    s = Tell("open", {{"pack", pack}, {"cost", cost}, {"order", order}});
    if (s.answered()) break;
  }
  Result r = Outcome(s, "No answer from the server. Your coins and New Items show whether the pack was opened.");
  if (!r.ok) return r;
  const Json& held = List(s.body, "held");
  size_t i = 0;
  for (const Json& c : List(s.body, "cards")) r.pulled.push_back({ReadCard(t_set.get(), c), Int(At(held, i++)) != 0});
  std::sort(r.pulled.begin(), r.pulled.end(), [](const Pulled& a, const Pulled& b) { return Better(b.card, a.card); });
  return r;
}

Result DoSell(int card, int start, int price, int hours) {
  const Json body{{"card", card}, {"start", start}, {"price", price}, {"hours", hours}};
  Said s = Tell("sell", body);
  // The same listing again makes no second one: it says whether the first got through.
  if (s.raw.status == 0 || s.raw.status >= 500) {
    std::this_thread::sleep_for(1s);
    s = Tell("sell", body);
  }
  return Outcome(s, "No answer from the server. Try again: it won't be listed twice.");
}

Result DoQuote(int card) {
  const Said s = Tell("quote", {{"card", card}});
  Result r = Outcome(s);
  if (!r.ok) return r;
  Quote& q = r.quote;
  const Json& j = s.body;
  q.why = Text(j, "why"), q.quick_why = Text(j, "quick_why"), q.step = std::max(1, Int(j, "step", 1)), q.min = Int(j, "min"), q.min_buy = Int(j, "min_buy");
  q.max = Int(j, "max"), q.average = Int(j, "average"), q.last = Int(j, "last"), q.up = Int(j, "up"), q.cheapest = Int(j, "cheapest"), q.quick = Int(j, "quick");
  for (const Json& h : List(j, "hours")) q.hours.push_back(Int(h));
  return r;
}
}  // namespace

int Lineup::PlaceOf(int card) const {
  const auto it = std::find(places.begin(), places.end(), card);
  return card && it != places.end() ? int(it - places.begin()) : -1;
}

void Look(View view, const std::string& team) {
  Start();
  std::lock_guard lock(g_mutex);
  if (view != g_view || team != g_team || Clock::now() - g_looked > 1s) {
    g_view = view, g_team = team, g_fresh = true;
    g_wake.notify_one();
  }
  g_looked = Clock::now();
}

std::shared_ptr<const Site> Get() {
  std::lock_guard lock(g_mutex);
  return g_site;
}

int Dress(const std::string& op, int a, int b) { return Queue([=] { return DoDress(op, a, b); }); }
int OpenPack(int pack, int cost) { return Queue([=] { return DoOpen(pack, cost); }); }
int Sell(int card, int start, int price, int hours) { return Queue([=] { return DoSell(card, start, price, hours); }); }
int AskQuote(int card) { return Queue([=] { return DoQuote(card); }); }
int Bid(int auction, int credits, bool buy) {
  return Queue([=] {
    const Said s = Tell("bid", {{"trade", auction}, {"credits", credits}, {"buy", buy}});
    Result r = Outcome(s);
    if (r.ok) r.bought = Int(s.body, "bought") != 0, r.coins = Int(s.body, "credits");
    return r;
  });
}
int Keep(int card) {
  return Queue([=] {
    const Said s = Tell("keep", card ? Json{{"card", card}} : Json::object());
    Result r = Outcome(s);
    if (r.ok) r.moved = Int(s.body, "moved");
    return r;
  });
}
int QuickSell(int card, int price) {
  return Queue([=] {
    const Said s = Tell("quick", {{"card", card}, {"price", price}});
    Result r = Outcome(s);
    if (r.ok) r.coins = Int(s.body, "coins");
    return r;
  });
}
int Rename(const std::string& name, const std::string& abbr) {
  return Queue([=] { return Outcome(Tell("rename", {{"name", name}, {"abbr", abbr}})); });
}

bool Busy() {
  std::lock_guard lock(g_mutex);
  return g_busy != 0;
}

bool Take(int ticket, Result* out) {
  std::lock_guard lock(g_mutex);
  const auto it = g_results.find(ticket);
  if (it == g_results.end()) return false;
  *out = std::move(it->second);
  g_results.erase(it);
  return true;
}

std::string Fold(const std::string& s) {
  // U+00C0 to U+017F without their accents.
  static const char* const kPlain =
      "aaaaaaaceeeeiiiidnooooo ouuuuypsaaaaaaaceeeeiiiidnooooo ouuuuypy"
      "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c >= 0xC3 && c <= 0xC5 && i + 1 < s.size()) {
      out += kPlain[((c & 0x1F) << 6 | (static_cast<unsigned char>(s[++i]) & 0x3F)) - 0xC0];
    } else {
      out += c < 0x80 ? char(std::tolower(c)) : char(c);
    }
  }
  return out;
}

bool Better(const Card& a, const Card& b) {
  if (a.kind != b.kind) return a.kind < b.kind;
  if (a.worth != b.worth) return a.worth > b.worth;
  if (a.name != b.name) return a.name < b.name;
  return a.db != b.db ? a.db < b.db : a.id < b.id;
}

}  // namespace nhl::hut_site
