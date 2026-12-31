#include "online/client/profile/account.h"

#ifdef __APPLE__
#include "shared/app/macos/community.h"
#include <strings.h>
using DWORD = uint32_t;
using INTERNET_PORT = uint16_t;
constexpr INTERNET_PORT INTERNET_DEFAULT_HTTPS_PORT = 443, INTERNET_DEFAULT_HTTP_PORT = 80;
#define _stricmp strcasecmp
#else
#include <windows.h>
#include <winhttp.h>

#include "online/client/network/http_session.h"
#endif
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <functional>
#include <json.hpp>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

#include <rex/logging.h>

namespace nhl::account {
namespace {

using Json = nlohmann::json;
constexpr size_t kLimit = 256 * 1024;
constexpr DWORD kTimeoutMs = 5000;

struct Server {
  std::wstring host;
  INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
  bool secure = true;
};

#ifndef __APPLE__
struct Internet {
  HINTERNET handle;
  explicit Internet(HINTERNET h) : handle(h) {}
  ~Internet() {
    if (handle) WinHttpCloseHandle(handle);
  }
  operator HINTERNET() const { return handle; }
  explicit operator bool() const { return handle != nullptr; }
};
#endif
std::optional<Server> ParseServer(std::string url) {
  Server server;
  if (url.starts_with("https://")) {
    url.erase(0, 8);
  } else if (url.starts_with("http://")) {
    url.erase(0, 7);
    server.secure = false;
    server.port = INTERNET_DEFAULT_HTTP_PORT;
  }
  url = url.substr(0, url.find('/'));
  if (const auto colon = url.rfind(':'); colon != std::string::npos) {
    server.port = INTERNET_PORT(std::strtoul(url.c_str() + colon + 1, nullptr, 10));
    url.resize(colon);
  }
  if (url.empty() || !server.port) return {};
  server.host.assign(url.begin(), url.end());
  return server;
}

std::wstring Escaped(const std::string& name) {
  std::wstring out;
  for (unsigned char c : name) {  // usernames are [A-Za-z0-9_]; escape anything else
    if (std::isalnum(c) || c == '_') {
      out += wchar_t(c);
    } else {
      wchar_t escaped[4];
      std::swprintf(escaped, 4, L"%%%02X", c);
      out += escaped;
    }
  }
  return out;
}

struct Reply {
  DWORD status = 0;  // 0: no reply
  Json body;
};

// One authenticated request to the match server: the answer as it came.
Answer RawRequest(const Server& server, const std::string& token, const wchar_t* method, const std::wstring& path,
                  const std::string& body, DWORD timeout_ms, size_t limit) {
  Answer reply;
#ifdef __APPLE__
  reply.status = nhl::mac::CommunityRequest(method, path, body, reply.text);
  return reply;
}
#else
  const HINTERNET session = HttpSession();
  if (!session) return reply;
  Internet connection(WinHttpConnect(session, server.host.c_str(), server.port, 0));
  if (!connection) return reply;
  Internet request(WinHttpOpenRequest(connection, method, path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      server.secure ? WINHTTP_FLAG_SECURE : 0));
  if (!request) return reply;
  WinHttpSetTimeouts(request, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
  std::wstring headers = L"Content-Type: application/json\r\nAuthorization: Bearer ";
  headers.append(token.begin(), token.end());
  headers += L"\r\n";
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpSendRequest(request, headers.c_str(), DWORD(-1),
                          body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
                          DWORD(body.size()), DWORD(body.size()), 0) ||
      !WinHttpReceiveResponse(request, nullptr) ||
      !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                           WINHTTP_NO_HEADER_INDEX)) {
    return reply;
  }
  reply.status = status;
  for (;;) {
    char bytes[4096];
    DWORD read = 0;
    if (!WinHttpReadData(request, bytes, sizeof(bytes), &read) || !read) break;
    if (reply.text.size() + read > limit) break;
    reply.text.append(bytes, read);
  }
  return reply;
}
#endif

// The same, its answer read as JSON.
Reply Request(const Server& server, const std::string& token, const wchar_t* method,
              const std::wstring& path, const std::string& body = "", DWORD timeout_ms = kTimeoutMs) {
  const Answer raw = RawRequest(server, token, method, path, body, timeout_ms, kLimit);
  Reply reply{raw.status, Json::parse(raw.text, nullptr, false)};
  if (reply.body.is_discarded()) reply.body = Json();
  return reply;
}
int IntOr(const Json& j, const char* key, int fallback = 0) {
  auto it = j.find(key);
  return it != j.end() && it->is_number() ? it->get<int>() : fallback;
}
double DoubleOr(const Json& j, const char* key, double fallback = 0) {
  auto it = j.find(key);
  return it != j.end() && it->is_number() ? it->get<double>() : fallback;
}
std::string StringOr(const Json& j, const char* key, const std::string& fallback = "") {
  auto it = j.find(key);
  return it != j.end() && it->is_string() ? it->get<std::string>() : fallback;
}

Profile ParseProfile(const Json& j, const std::string& me) {
  Profile p;
  p.loaded = true;
  p.username = StringOr(j, "username", me);
  p.rating = IntOr(j, "rating", 1000);
  p.rank = StringOr(j, "rank");
  p.avatar = StringOr(j, "avatar");
  if (auto it = j.find("placement"); it != j.end() && it->is_object()) {
    p.placement_played = IntOr(*it, "played");
    p.placement_required = IntOr(*it, "required", 5);
  }
  p.games = IntOr(j, "games");
  p.wins = IntOr(j, "wins");
  p.losses = IntOr(j, "losses");
  p.draws = IntOr(j, "draws");
  p.goals_for = IntOr(j, "goals_for");
  p.goals_against = IntOr(j, "goals_against");
  if (auto it = j.find("recent"); it != j.end() && it->is_array()) {
    for (const Json& m : *it) {
      if (!m.is_object()) continue;
      const bool host = _stricmp(StringOr(m, "host").c_str(), p.username.c_str()) == 0;
      RecentGame g;
      g.opponent = StringOr(m, host ? "guest" : "host");
      g.my_score = IntOr(m, host ? "host_score" : "guest_score", -1);
      g.their_score = IntOr(m, host ? "guest_score" : "host_score", -1);
      g.ranked = StringOr(m, "mode") == "ranked_versus";
      g.confirmed = StringOr(m, "status") == "confirmed";
      const char* change = host ? "host_elo_change" : "guest_elo_change";
      const char* after = host ? "host_elo_after" : "guest_elo_after";
      g.has_elo = m.contains(change) && m[change].is_number() && m.contains(after) &&
                  m[after].is_number();
      g.elo_change = DoubleOr(m, change);
      g.elo_after = DoubleOr(m, after);
      p.recent.push_back(std::move(g));
    }
  }
  return p;
}

Friends ParseFriends(const Json& j) {
  Friends f;
  f.loaded = true;
  if (auto it = j.find("friends"); it != j.end() && it->is_array()) {
    for (const Json& e : *it) {
      if (!e.is_object()) continue;
      Friend fr;
      fr.username = StringOr(e, "username");
      auto online = e.find("online");
      fr.online = online != e.end() && online->is_boolean() && online->get<bool>();
      fr.status = StringOr(e, "status");
      if (!fr.username.empty()) f.friends.push_back(std::move(fr));
    }
  }
  for (const char* key : {"incoming", "outgoing"}) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_array()) continue;
    for (const Json& e : *it) {
      if (!e.is_string()) continue;
      (key[0] == 'i' ? f.incoming : f.outgoing).push_back(e.get<std::string>());
    }
  }
  return f;
}

class Client {
 public:
  Client() {
#ifdef __APPLE__
    const char* url = std::getenv("NHL_MATCH_SERVER");
    const char* name = std::getenv("NHL_PROFILE_NAME");
    if (url && *url && std::getenv("RINKSIDE_CHAT_SOCKET") && !std::getenv("NHL_VPAD_STDIN"))
      server_ = ParseServer(url);
#else
    const char* token = std::getenv("NHL_ACCOUNT_TOKEN");
    const char* url = std::getenv("NHL_MATCH_SERVER");
    const char* name = std::getenv("NHL_PROFILE_NAME");
    if (token && *token && url && *url) {
      server_ = ParseServer(url);
      token_ = token;
    }
#endif
    if (name) username_ = name;
    // The account name can change while the game runs (a rename on the site or by an admin):
    // ask /api/me every minute and follow it.
    if (Available()) watcher_ = std::jthread([this](std::stop_token stop) { WatchName(stop); });
  }
  ~Client() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    watcher_.request_stop();
  }

  bool Available() const { return server_.has_value(); }
  std::string Username() const {
    std::lock_guard lock(name_mutex_);
    return username_;
  }
  const Server& Endpoint() const { return *server_; }
  const std::string& Token() const { return token_; }

  void Post(std::function<void()> work) {
    if (!Available()) return;
    {
      std::lock_guard lock(mutex_);
      queue_.push_back(std::move(work));
      if (!worker_.joinable()) worker_ = std::thread([this] { Run(); });
    }
    wake_.notify_one();
  }

  Reply Call(const wchar_t* method, const std::wstring& path, const std::string& body = "") {
    Reply reply = Request(*server_, token_, method, path, body);
    std::lock_guard lock(mutex_);
    if (reply.status == 401) {
      error_ = "signed out: sign in again in the RinkSide launcher";
    } else if (reply.status == 0) {
      error_ = "can't reach the RinkSide server";
    } else if (reply.status >= 400) {
      error_ = StringOr(reply.body, "error", "the server said no (" +
                                                 std::to_string(reply.status) + ")");
    } else {
      error_.clear();
    }
    return reply;
  }

  std::mutex mutex_;
  Profile profile_;
  Friends friends_;
  LiveGames live_;
  std::string error_, action_, join_status_;
  std::string join_game_;  // the game join_status_ is about
  std::chrono::steady_clock::time_point join_status_at_{};
  bool busy_ = false;

 private:
  void Run() {
    for (;;) {
      std::function<void()> work;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] { return stop_ || !queue_.empty(); });
        if (stop_) return;
        work = std::move(queue_.front());
        queue_.pop_front();
        busy_ = true;
      }
      work();
      std::lock_guard lock(mutex_);
      busy_ = !queue_.empty();
    }
  }

  void WatchName(std::stop_token stop) {
    std::mutex m;
    std::condition_variable_any tick;
    for (;;) {
      const Reply r = Request(*server_, token_, L"GET", L"/api/me", "");
      const std::string now = r.status == 200 ? StringOr(r.body, "username") : std::string();
      if (!now.empty()) {
        std::string was;
        {
          std::lock_guard lock(name_mutex_);
          was = username_;
          username_ = now;
        }
        if (was != now) {
          // Readers that take the name from the environment (shared/profile/profile.cpp's online name) see it too.
#ifdef __APPLE__
          setenv("NHL_PROFILE_NAME", now.c_str(), 1);
#else
          _putenv_s("NHL_PROFILE_NAME", now.c_str());
#endif
          if (!was.empty()) REXLOG_INFO("[account] renamed: {} is now {}", was, now);
        }
      }
      std::unique_lock lock(m);
      tick.wait_for(lock, stop, std::chrono::seconds(60), [] { return false; });
      if (stop.stop_requested()) return;
    }
  }

  std::optional<Server> server_;
  std::string token_;
  mutable std::mutex name_mutex_;
  std::string username_;
  std::jthread watcher_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> queue_;
  std::thread worker_;
  bool stop_ = false;
};

Client& TheClient() {
  static Client client;
  return client;
}

// Every active player and their status (/api/online), into the friends snapshot.
void ParseOnline(const Json& j, Friends& f) {
  auto it = j.find("players");
  if (it == j.end() || !it->is_array()) return;
  for (const Json& e : *it) {
    if (!e.is_object()) continue;
    OnlinePlayer p{StringOr(e, "username"), StringOr(e, "status")};
    if (p.status.empty()) p.status = "Online";  // a match server without statuses
    if (!p.username.empty()) f.online.push_back(std::move(p));
  }
}

void FetchFriends(Client& c) {
  Reply r = c.Call(L"GET", L"/api/friends");
  if (r.status != 200 || !r.body.is_object()) return;
  Friends f = ParseFriends(r.body);
  if (Reply o = c.Call(L"GET", L"/api/online"); o.status == 200 && o.body.is_object()) {
    ParseOnline(o.body, f);
  }
  std::lock_guard lock(c.mutex_);
  c.friends_ = std::move(f);
}

}  // namespace

bool Available() { return TheClient().Available(); }
std::string Username() { return TheClient().Username(); }

void RefreshProfile() {
  Client& c = TheClient();
  c.Post([&c] {
    Reply r = c.Call(L"GET", L"/api/players/" + Escaped(c.Username()));
    if (r.status != 200 || !r.body.is_object()) return;
    Profile p = ParseProfile(r.body, c.Username());
    std::lock_guard lock(c.mutex_);
    c.profile_ = std::move(p);
  });
}

void RefreshFriends() {
  Client& c = TheClient();
  c.Post([&c] { FetchFriends(c); });
}

void AddFriend(const std::string& username) {
  Client& c = TheClient();
  c.Post([&c, username] {
    Reply r = c.Call(L"POST", L"/api/friends", Json{{"username", username}}.dump());
    {
      std::lock_guard lock(c.mutex_);
      if (r.status == 200) {
        c.action_ = StringOr(r.body, "status") == "requested"
                        ? "Friend request sent to " + username
                        : username + " is now your friend";
      } else {
        c.action_.clear();
      }
    }
    if (r.status == 200) FetchFriends(c);  // else keep the action's error
  });
}

void RemoveFriend(const std::string& username) {
  Client& c = TheClient();
  c.Post([&c, username] {
    Reply r = c.Call(L"DELETE", L"/api/friends/" + Escaped(username));
    {
      std::lock_guard lock(c.mutex_);
      c.action_ = r.status == 200 ? "Removed " + username : "";
    }
    if (r.status == 200) FetchFriends(c);  // else keep the action's error
  });
}

Profile GetProfile() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.profile_;
}

Friends GetFriends() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.friends_;
}

namespace {
LiveGame ParseLiveGame(const Json& g) {
  LiveGame out;
  const auto num = [](const Json& o, const char* k) { return o.contains(k) && o[k].is_number() ? o[k].get<int>() : 0; };
  out.id = StringOr(g, "id");
  out.mode = StringOr(g, "mode");
  out.playing = g.value("playing", false);
  out.minutes = num(g, "minutes");
  out.capacity = num(g, "capacity");
  if (const auto p = g.find("players"); p != g.end() && p->is_array())
    for (const Json& e : *p)
      if (e.is_object()) out.players.push_back(StringOr(e, "username"));
  if (const auto s = g.find("score"); s != g.end() && s->is_object()) {
    out.score = {StringOr(*s, "away"), StringOr(*s, "home"), StringOr(*s, "period"), StringOr(*s, "clock"),
                 num(*s, "away_score"), num(*s, "home_score")};
    out.board = StringOr(*s, "away") + " " + std::to_string(num(*s, "away_score")) + " - " +
                std::to_string(num(*s, "home_score")) + " " + StringOr(*s, "home");
    const std::string when = StringOr(*s, "period") + " " + StringOr(*s, "clock");
    if (when.size() > 1) out.board += ", " + when;
  }
  if (const auto w = g.find("watchers"); w != g.end() && w->is_array()) out.watchers = int(w->size());
  if (const auto j = g.find("join"); j != g.end() && j->is_object()) {
    out.joinable = j->value("ok", false);
    out.in_progress = j->value("in_progress", false);
    out.watchable = j->value("watch", false);
    out.why = StringOr(*j, "why");
    out.access = StringOr(*j, "access");
    if (const auto o = j->find("open"); o != j->end() && o->is_array())
      for (const Json& e : *o)
        if (e.is_string()) out.open.push_back(e.get<std::string>());
  } else {
    out.why = "this game can't be joined";
  }
  return out;
}
}  // namespace

void RefreshLiveGames() {
  Client& c = TheClient();
  c.Post([&c] {
    Reply r = c.Call(L"GET", L"/api/lobbies");
    if (r.status != 200 || !r.body.is_object()) return;
    LiveGames live{true, {}};
    if (const auto g = r.body.find("games"); g != r.body.end() && g->is_array())
      for (const Json& e : *g)
        if (e.is_object()) live.games.push_back(ParseLiveGame(e));
    std::lock_guard lock(c.mutex_);
    c.live_ = std::move(live);
  });
}

LiveGames GetLiveGames() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.live_;
}

static void AskForGame(const std::string& game_id, const std::string& seat, const std::string& password, bool watch) {
  Client& c = TheClient();
  {
    std::lock_guard lock(c.mutex_);
    c.join_status_ = watch ? "Opening the match..." : "Joining...";
    c.join_game_ = game_id;
    c.join_status_at_ = std::chrono::steady_clock::now();
  }
  c.Post([&c, game_id, seat, password, watch] {
    Json body{{"gameId", game_id}};
    if (!watch) body["seat"] = seat;
    if (!password.empty()) body["password"] = password;
    Reply r = c.Call(L"POST", watch ? L"/api/spectate" : L"/api/join", body.dump());
    const std::string status = StringOr(r.body, "status");
    REXLOG_INFO("[join] {} game {} seat '{}': {} {}", watch ? "watch" : "join", game_id, seat, r.status, r.status == 200 ? status : StringOr(r.body, "error"));
    std::lock_guard lock(c.mutex_);
    c.join_status_ = r.status == 200 ? (status == "no_client" ? (watch ? "Your game isn't online yet: you'll watch once it is." : "Your game isn't online yet: it joins once it is.")
                                                                   : watch ? "Opening the match..." : "Joining the game...")
                     : r.status == 0 ? "Can't reach the RinkSide server."
                                     : StringOr(r.body, "error", "The server said no.");
    c.join_status_at_ = std::chrono::steady_clock::now();
  });
}

void JoinLiveGame(const std::string& game_id, const std::string& seat, const std::string& password) {
  AskForGame(game_id, seat, password, false);
}

void WatchLiveGame(const std::string& game_id, const std::string& password) { AskForGame(game_id, "", password, true); }

std::string JoinStatus() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  // It is about one press: gone once its game is, or after half a minute (by then the match has
  // loaded and its own card says how the join goes).
  const auto age = std::chrono::steady_clock::now() - c.join_status_at_;
  const bool listed = std::any_of(c.live_.games.begin(), c.live_.games.end(), [&](const LiveGame& g) { return g.id == c.join_game_; });
  if (age > std::chrono::seconds(30) || (age > std::chrono::seconds(6) && !listed)) c.join_status_.clear();
  return c.join_status_;
}

std::string LastError() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.error_;
}

std::string LastAction() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.action_;
}

bool Busy() {
  Client& c = TheClient();
  std::lock_guard lock(c.mutex_);
  return c.busy_;
}

std::optional<ChatPage> FetchGlobalChat(uint64_t after, uint64_t game) {
  Client& c = TheClient();
  if (!c.Available()) return {};
  // Not c.Call: a chat poll must not replace the menu's last error.
  std::wstring path = L"/api/chat?after=" + std::to_wstring(after);
  if (game) path += L"&game=" + std::to_wstring(game);
  Reply r = Request(c.Endpoint(), c.Token(), L"GET", path);
  if (r.status != 200 || !r.body.is_object()) return {};
  ChatPage page;
  if (auto last = r.body.find("last"); last != r.body.end() && last->is_number_unsigned())
    page.last = last->get<uint64_t>();
  if (auto lines = r.body.find("messages"); lines != r.body.end() && lines->is_array()) {
    for (const Json& e : *lines) {
      if (!e.is_object()) continue;
      ChatLine line;
      if (auto id = e.find("id"); id != e.end() && id->is_number_unsigned()) line.id = id->get<uint64_t>();
      line.from = StringOr(e, "from");
      line.text = StringOr(e, "text");
      if (line.id) page.lines.push_back(std::move(line));
    }
  }
  return page;
}

std::optional<UpdateNotice> FetchUpdateNotice(const std::string& version, const std::string& platform) {
  Client& c = TheClient();
  if (!c.Available()) return {};
  Reply r = Request(c.Endpoint(), c.Token(), L"GET",
                    L"/api/release?version=" + Escaped(version) + L"&platform=" + Escaped(platform));
  if (r.status != 200 || !r.body.is_object()) return {};
  return UpdateNotice{StringOr(r.body, "title"), StringOr(r.body, "notice")};
}

std::string MatchServerUrl() {
  const char* url = std::getenv("NHL_MATCH_SERVER");
  std::string out = url ? url : "";
  while (!out.empty() && out.back() == '/') out.pop_back();
  return out;
}

std::optional<std::string> FetchDiscordAppId() {
  const std::optional<Server> server = ParseServer(MatchServerUrl());
  if (!server) return {};
  Client& c = TheClient();
  Reply r = Request(*server, c.Available() ? c.Token() : std::string(), L"GET", L"/api/discord/app");
  if (r.status != 200 || !r.body.is_object()) return {};
  std::string id = StringOr(r.body, "client_id");
  // A Discord snowflake: digits only.
  if (id.empty() || id.size() > 24 || id.find_first_not_of("0123456789") != std::string::npos) return {};
  return id;
}

std::optional<OnlinePlayers> FetchOnlinePictures() {
  Client& c = TheClient();
  if (!c.Available()) return {};
  Reply r = Request(c.Endpoint(), c.Token(), L"GET", L"/api/online");
  if (r.status != 200 || !r.body.is_object()) return {};
  OnlinePlayers out;
  if (auto it = r.body.find("players"); it != r.body.end() && it->is_array()) {
    for (const Json& e : *it) {
      if (!e.is_object()) continue;
      std::string name = StringOr(e, "username");
      const auto verified = e.find("verified");
      if (!name.empty())
        out.players.push_back({std::move(name), StringOr(e, "avatar"),
                       verified != e.end() && verified->is_boolean() && verified->get<bool>()});
    }
  }
  if (auto it = r.body.find("leaders"); it != r.body.end() && it->is_object()) {
    for (const auto& [name, tag] : it->items()) {
      if (name.empty() || !tag.is_object()) continue;
      const auto glow = tag.find("glow");
      if (glow == tag.end() || !glow->is_number_integer()) continue;
      const auto rgb = glow->get<int64_t>();
      if (rgb >= 0 && rgb <= 0xFFFFFF) out.leaders.emplace_back(name, uint32_t(rgb));
    }
  }
  return out;
}

bool UploadDesyncTrace(const std::string& data) {
  Client& c = TheClient();
  if (!c.Available()) return false;
  return Request(c.Endpoint(), c.Token(), L"POST", L"/api/desync", data, 60000).status == 200;
}

bool PostNetstats(const std::string& json) {
  Client& c = TheClient();
  if (!c.Available()) return false;
  return Request(c.Endpoint(), c.Token(), L"POST", L"/api/netstats", json).status == 200;
}

bool PostLiveScore(const std::string& json) {
  Client& c = TheClient();
  if (!c.Available()) return false;
  return Request(c.Endpoint(), c.Token(), L"POST", L"/api/live", json).status == 200;
}

std::optional<CardBackgrounds> FetchCardBackgrounds() {
  Client& c = TheClient();
  if (!c.Available()) return std::nullopt;
  Reply r = Request(c.Endpoint(), c.Token(), L"GET", L"/api/card-backgrounds", "");
  if (r.status != 200) return std::nullopt;
  const Json& j = r.body;
  if (!j.is_object() || !j.contains("backgrounds") || !j["backgrounds"].is_array()) return std::nullopt;
  CardBackgrounds out;
  out.equipped = StringOr(r.body, "equipped", "");
  out.line = j.value("line", false);
  for (const auto& b : j["backgrounds"]) {
    if (!b.is_object() || !b.contains("id") || !b["id"].is_string()) continue;
    CardBackgrounds::Entry e;
    e.id = b["id"].get<std::string>();
    if (b.contains("stat") && b["stat"].is_string()) e.stat = b["stat"].get<std::string>();
    if (b.contains("need") && b["need"].is_number_integer()) e.need = b["need"].get<int>();
    if (b.contains("progress") && b["progress"].is_number_integer()) e.progress = b["progress"].get<int>();
    e.unlocked = b.value("unlocked", false);
    out.list.push_back(std::move(e));
  }
  return out;
}

std::string EquipCardBackground(const std::string& id) {
  Client& c = TheClient();
  if (!c.Available()) return "can't reach the server";
  Reply r = Request(c.Endpoint(), c.Token(), L"POST", L"/api/card-backgrounds", Json{{"id", id}}.dump());
  if (r.status == 200) return "";
  if (r.status == 0) return "can't reach the server";
  return StringOr(r.body, "error", "the server said no (" + std::to_string(r.status) + ")");
}

std::optional<NameColors> FetchNameColors() {
  Client& c = TheClient();
  if (!c.Available()) return std::nullopt;
  Reply r = Request(c.Endpoint(), c.Token(), L"GET", L"/api/name-colors", "");
  if (r.status != 200 || !r.body.is_object()) return std::nullopt;
  const auto rows = r.body.find("colors");
  if (rows == r.body.end() || !rows->is_array()) return std::nullopt;
  const auto rgb = [](const Json& row, const char* key) -> std::optional<uint32_t> {
    const auto it = row.find(key);
    if (it == row.end() || !it->is_number_integer()) return std::nullopt;
    return uint32_t(it->get<int64_t>()) & 0xFFFFFF;
  };
  NameColors out;
  out.equipped = StringOr(r.body, "equipped", "");
  for (const auto& row : *rows) {
    if (!row.is_object()) continue;
    NameColors::Entry e;
    e.id = StringOr(row, "id", "");
    if (e.id.empty()) continue;
    e.name = StringOr(row, "name", "");
    e.how = StringOr(row, "how", "");
    e.color = rgb(row, "color").value_or(0);
    e.glow = rgb(row, "glow");
    const auto open = row.find("unlocked");
    e.unlocked = open != row.end() && open->is_boolean() && open->get<bool>();
    out.list.push_back(std::move(e));
  }
  return out;
}

std::string EquipNameColor(const std::string& id) {
  Client& c = TheClient();
  if (!c.Available()) return "can't reach the server";
  Reply r = Request(c.Endpoint(), c.Token(), L"POST", L"/api/name-colors", Json{{"id", id}}.dump());
  if (r.status == 200) return "";
  if (r.status == 0) return "can't reach the server";
  return StringOr(r.body, "error", "the server said no (" + std::to_string(r.status) + ")");
}

std::string UnlockCardSecret(const std::string& code, std::string* id) {
  Client& c = TheClient();
  if (!c.Available()) return "can't reach the server";
  Reply r = Request(c.Endpoint(), c.Token(), L"POST", L"/api/card-backgrounds/secret", Json{{"code", code}}.dump());
  if (r.status == 200) {
    if (id) *id = StringOr(r.body, "unlocked", "");
    return "";
  }
  if (r.status == 0) return "can't reach the server";
  return StringOr(r.body, "error", "the server said no (" + std::to_string(r.status) + ")");
}

Answer Ask(const std::string& path, const std::string& body) {
  Client& c = TheClient();
  if (!c.Available()) return {};
  return RawRequest(c.Endpoint(), c.Token(), body.empty() ? L"GET" : L"POST", std::wstring(path.begin(), path.end()), body,
                    3 * kTimeoutMs, 8 * 1024 * 1024);
}

bool PostActivity(const std::string& mode, bool in_match) {
  Client& c = TheClient();
  if (!c.Available()) return false;
  return Request(c.Endpoint(), c.Token(), L"POST", L"/api/activity",
                 Json{{"mode", mode}, {"in_match", in_match}}.dump()).status == 200;
}

std::string SendGlobalChat(const std::string& text, uint64_t game) {
  Client& c = TheClient();
  if (!c.Available()) return "can't reach the server";
  Json body{{"text", text}};
  if (game) body["game"] = std::to_string(game);
  Reply r = Request(c.Endpoint(), c.Token(), L"POST", L"/api/chat", body.dump());
  if (r.status == 200) return "";
  if (r.status == 0) return "can't reach the server";
  return StringOr(r.body, "error", "the server said no (" + std::to_string(r.status) + ")");
}

int WaitSpectateRequest(int wait_seconds, SpectateAsk* out) {
  Client& c = TheClient();
  if (!c.Available()) return 0;
  // The client gives up 5 s after the server would have answered.
  Reply r = Request(c.Endpoint(), c.Token(), L"GET", L"/api/spectate/pending?wait=" + std::to_wstring(wait_seconds),
                    "", DWORD(wait_seconds + 5) * 1000);
  if (r.status != 200) return int(r.status);
  const std::string game = r.body.is_object() ? StringOr(r.body, "gameId") : "";
  out->id = r.body.is_object() ? StringOr(r.body, "id") : "";
  out->mode = r.body.is_object() ? StringOr(r.body, "mode") : "";
  out->seat = r.body.is_object() ? StringOr(r.body, "seat") : "";
  if (out->id.empty() || game.empty() || game.size() > 19 || game.find_first_not_of("0123456789") != std::string::npos)
    return 0;  // not an answer this game understands: treated as a failure
  out->game_id = std::strtoull(game.c_str(), nullptr, 10);
  return 200;
}

bool AckSpectate(const std::string& id, const std::string& result) {
  Client& c = TheClient();
  if (!c.Available()) return false;
  return Request(c.Endpoint(), c.Token(), L"POST", L"/api/spectate/ack", Json{{"id", id}, {"result", result}}.dump())
             .status == 200;
}

}  // namespace nhl::account
