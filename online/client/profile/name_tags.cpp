#include "online/client/profile/name_tags.h"
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <cwchar>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <json.hpp>
#include <mutex>
#include <rex/logging.h>
#include <string>
#include <thread>
#include <unordered_map>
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
namespace nhl::name_tags {
namespace {
using Json = nlohmann::json;
constexpr size_t kLimit = 64 * 1024;

std::optional<uint32_t> ParseRgb(std::string_view text) {
  if (text.size() != 6) return {};
  uint32_t value = 0;
  for (char c : text) {
    const int digit = c >= '0' && c <= '9'   ? c - '0'
                      : c >= 'a' && c <= 'f' ? c - 'a' + 10
                      : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                             : -1;
    if (digit < 0) return {};
    value = value << 4 | uint32_t(digit);
  }
  return value;
}

std::optional<uint32_t> Rgb(const Json &tag, const char *key) {
  const auto it = tag.find(key);
  if (it == tag.end() || !it->is_number_integer()) return {};
  const auto value = it->get<int64_t>();
  if (value < 0 || value > 0xFFFFFF) return {};
  return uint32_t(value);
}

#ifndef __APPLE__
struct Internet {
  HINTERNET handle = nullptr;
  explicit Internet(HINTERNET h) : handle(h) {}
  ~Internet() {
    if (handle) WinHttpCloseHandle(handle);
  }
  operator HINTERNET() const { return handle; }
};
#endif
struct Server {
  std::wstring host;
  INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
  bool secure = true;
};

std::optional<Server> ConfiguredServer() {
  std::string url;
  if (const char *v = std::getenv("NHL_MATCH_SERVER"); v && *v)
    url = v;
  else if (const char *host = std::getenv("NHL_ONLINE_SERVER"); host && *host)
    url = std::string("https://") + host;
  else
    return {};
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

std::wstring Escaped(const std::string &name) {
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

// GET <path> on the match server -> its JSON object, or nothing. `status_out`: the HTTP
// status, left 0 when no answer came.
std::optional<Json> GetJson(const Server &server, const std::wstring &path, DWORD timeout_ms,
                            DWORD *status_out = nullptr) {
#ifdef __APPLE__
  const std::string url = std::string(server.secure ? "https://" : "http://") +
      std::string(server.host.begin(), server.host.end()) + ":" + std::to_string(server.port) +
      std::string(path.begin(), path.end());
  uint32_t status;
  auto body = nhl::mac::PublicGet(url, timeout_ms, 256 * 1024, status);
  if (status_out) *status_out = status;
  auto json = Json::parse(body, nullptr, false);
  if (!json.is_object()) return {};
  return json;
}
#else
  const HINTERNET session = HttpSession();
  if (!session) return {};
  Internet connection(WinHttpConnect(session, server.host.c_str(), server.port, 0));
  if (!connection) return {};
  Internet request(WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      server.secure ? WINHTTP_FLAG_SECURE : 0));
  if (!request) return {};
  WinHttpSetTimeouts(request, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA,
                          0, 0, 0) ||
      !WinHttpReceiveResponse(request, nullptr) ||
      !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                           WINHTTP_NO_HEADER_INDEX))
    return {};
  if (status != 200) {
    if (status_out) *status_out = status;
    return {};
  }
  std::string body;
  for (;;) {
    char bytes[4096];
    DWORD read = 0;
    if (!WinHttpReadData(request, bytes, sizeof(bytes), &read)) return {};
    if (!read) break;
    if (body.size() + read > kLimit) return {};
    body.append(bytes, read);
  }
  if (status_out) *status_out = status;
  auto json = Json::parse(body, nullptr, false);
  if (!json.is_object()) return {};
  return json;
}
#endif
bool IsPlayer(const Json &json, const std::string &name) {
  return json.contains("username") && json["username"].is_string() &&
         _stricmp(json["username"].get<std::string>().c_str(), name.c_str()) == 0;
}

// What a player's profile gives the game: their tag and their card background.
struct Profile {
  std::optional<Style> style;
  std::string card_bg;  // "" from a server that does not keep them
};

// GET /api/players/<gamertag> -> its tag (nothing for a missing or untagged player) and card
// background. `answered` is false when the server gave no answer (unreachable, timed out, 5xx).
Profile Fetch(const Server &server, const std::string &gamertag, bool *answered) {
  DWORD status = 0;
  const auto json = GetJson(server, L"/api/players/" + Escaped(gamertag), 3000, &status);
  *answered = status != 0 && status < 500;
  if (!json || !IsPlayer(*json, gamertag)) return {};
  Profile out;
  if (const auto bg = json->find("card_bg"); bg != json->end() && bg->is_string()) out.card_bg = bg->get<std::string>();
  const auto tag = json->find("tag");
  if (tag == json->end() || !tag->is_object()) return out;
  if (const auto color = Rgb(*tag, "color")) out.style = Style{*color, Rgb(*tag, "glow")};
  return out;
}
class Directory {
  using Clock = std::chrono::steady_clock;

public:
  Profile Get(std::string_view gamertag) {
    const std::string key = Key(gamertag);
    std::lock_guard lock(mutex_);
    const auto it = known_.find(key);
    const auto refresh = refresh_at_.find(key);
    // Asked again every minute (a changed role colour or card background shows without a
    // restart); the last answer stays up meanwhile. Unanswered: asked again after 30 s.
    const auto now = Clock::now();
    const bool ask = it == known_.end() || refresh == refresh_at_.end() || now >= refresh->second;
    if (!ask || !server_ || pending_.size() >= 16) return it == known_.end() ? Profile{} : it->second;
    refresh_at_[key] = now + std::chrono::seconds(60);
    const Profile last = known_.try_emplace(key).first->second;
    pending_.emplace_back(gamertag);
    if (!worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { Run(stop); });
    wake_.notify_one();
    return last;
  }

  void Forget(std::string_view gamertag) {
    std::lock_guard lock(mutex_);
    refresh_at_[Key(gamertag)] = Clock::now();
  }

private:
  static std::string Key(std::string_view gamertag) {
    std::string key(gamertag);
    for (auto &c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
    return key;
  }


private:
  void Run(std::stop_token stop) {
    for (;;) {
      std::string gamertag;
      {
        std::unique_lock lock(mutex_);
        if (!wake_.wait(lock, stop, [this] { return !pending_.empty(); })) return;
        gamertag = std::move(pending_.front());
        pending_.pop_front();
      }
      bool answered = false;
      const Profile profile = Fetch(*server_, gamertag, &answered);
      const auto &style = profile.style;
      const std::string key = Key(gamertag);
      std::lock_guard lock(mutex_);
      // Logged on a change only: every gamertag is asked again each minute.
      const auto old = known_.find(key);
      const bool changed =
          answered && (old == known_.end() || old->second.style.has_value() != style.has_value() ||
                       (style && (old->second.style->color != style->color || old->second.style->glow != style->glow)) ||
                       old->second.card_bg != profile.card_bg);
      if (changed || !answered) {
        REXLOG_INFO("[name-tags] {}: {}{}", gamertag,
                    style ? fmt::format("color {:06X} glow {}", style->color,
                                        style->glow ? fmt::format("{:06X}", *style->glow) : "none")
                          : std::string(answered ? "no tag" : "no answer, asked again later"),
                    profile.card_bg.empty() ? "" : ", card " + profile.card_bg);
      }
      if (answered) known_[key] = profile;
      else refresh_at_[key] = Clock::now() + std::chrono::seconds(30);
    }
  }

  std::optional<Server> server_ = ConfiguredServer();
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::unordered_map<std::string, Profile> known_;
  std::unordered_map<std::string, Clock::time_point> refresh_at_;  // ask again from then
  std::deque<std::string> pending_;
  std::jthread worker_;
};
}  // namespace

Directory &TheDirectory() {
  static Directory directory;
  return directory;
}

std::optional<Style> ForGamertag(std::string_view gamertag) {
  if (gamertag.empty()) return {};
  return TheDirectory().Get(gamertag).style;
}

std::string CardBackground(std::string_view gamertag) {
  if (gamertag.empty()) return {};
  return TheDirectory().Get(gamertag).card_bg;
}

void Forget(std::string_view gamertag) { TheDirectory().Forget(gamertag); }

std::optional<Style> TestStyle() {
  static const std::optional<Style> style = []() -> std::optional<Style> {
    const char *v = std::getenv("NHL_NAME_TAG_TEST");
    if (!v || !*v) return {};
    const std::string_view text(v);
    const auto color = ParseRgb(text.substr(0, text.find(',')));
    if (!color) return {};
    Style result{*color};
    if (const auto comma = text.find(','); comma != std::string_view::npos)
      result.glow = ParseRgb(text.substr(comma + 1));
    return result;
  }();
  return style;
}
}  // namespace nhl::name_tags

namespace nhl::name_tags {
std::optional<RankedResult> LastRanked(const std::string &username, int timeout_ms) {
  const auto server = ConfiguredServer();
  if (!server || username.empty()) return {};
  const auto json = GetJson(*server, L"/api/players/" + Escaped(username) + L"/last-ranked", timeout_ms);
  if (!json || !IsPlayer(*json, username)) return {};
  const auto number = [&](const Json &j, const char *key) -> std::optional<int64_t> {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return {};
    return it->get<int64_t>();
  };
  const auto text = [&](const char *key) -> std::string {
    const auto it = json->find(key);
    return it != json->end() && it->is_string() ? it->get<std::string>() : std::string();
  };
  const auto rating = number(*json, "rating"), change = number(*json, "change"), when = number(*json, "time");
  if (!rating || !change || !when) return {};
  RankedResult r;
  r.match_id = text("match_id");
  r.time = *when;
  r.rating = int(*rating);
  r.change = int(*change);
  r.rank = text("rank");
  r.rank_before = text("rank_before");
  r.next_rank = text("next_rank");
  if (const auto to_next = number(*json, "to_next")) r.to_next = int(*to_next);
  r.promoted = json->value("promoted", false);
  r.forfeit = json->value("forfeit", false);
  if (r.rank == "Unranked") {
    if (const auto player = GetJson(*server, L"/api/players/" + Escaped(username), timeout_ms);
        player && IsPlayer(*player, username)) {
      if (const auto it = player->find("placement"); it != player->end() && it->is_object()) {
        r.placement_played = int(number(*it, "played").value_or(0));
        r.placement_required = int(number(*it, "required").value_or(0));
      }
    }
  }
  return r;
}

std::optional<OtpLine> FetchOtpLine(const std::string &username, int timeout_ms, bool fresh) {
  const auto server = ConfiguredServer();
  if (!server || username.empty()) return {};
  const auto json = GetJson(*server, L"/api/players/" + Escaped(username) + L"/otp" + (fresh ? L"?fresh=1" : L""), timeout_ms);
  if (!json) return {};
  const auto number = [&](const char *key) -> std::optional<int> {
    const auto it = json->find(key);
    if (it == json->end() || !it->is_number_integer()) return {};
    const auto v = it->get<int64_t>();
    if (v < 0 || v > 999999) return {};
    return int(v);
  };
  const auto games = number("games"), wins = number("wins"), losses = number("losses"),
             otl = number("otl"), points = number("points");
  if (!games || !wins || !losses || !otl || !points) return {};
  OtpLine line{*games, *wins, *losses, *otl, *points, number("goals").value_or(-1), number("assists").value_or(-1)};
  if (const auto level = number("level"); level && *level >= 1 && *level <= 100) {
    line.level = *level;
    line.level_xp = number("level_xp").value_or(0);
    line.level_next = number("level_next").value_or(0);
    if (const auto it = json->find("xp"); it != json->end() && it->is_number_integer()) line.xp = it->get<int64_t>();
  }
  if (const auto it = json->find("last_game"); it != json->end() && it->is_number_integer()) {
    line.last_game = it->get<int64_t>();
    line.last_xp_game = number("last_xp_game").value_or(0);
    line.last_xp_win = number("last_xp_win").value_or(0);
    line.last_xp_grade = number("last_xp_grade").value_or(0);
    line.last_xp_stats = number("last_xp_stats").value_or(0);
  }
  return line;
}

std::optional<std::vector<std::string>> FetchGrantedCards(const std::string &username, int timeout_ms) {
  const auto server = ConfiguredServer();
  if (!server || username.empty()) return {};
  const auto json = GetJson(*server, L"/api/players/" + Escaped(username), timeout_ms);
  if (!json || !IsPlayer(*json, username)) return {};
  std::vector<std::string> cards;
  if (const auto it = json->find("scorer_cards"); it != json->end() && it->is_array())
    for (const auto &c : *it)
      if (c.is_string() && cards.size() < 64) cards.push_back(c.get<std::string>());
  return cards;
}

std::optional<std::string> LastRankedMessage(const std::string &username) {
  const auto r = LastRanked(username);
  // Only a recent game: the panel isn't a permanent stats display.
  if (!r || std::time(nullptr) - r->time > 7 * 24 * 3600) return {};
  std::string message;
  if (r->promoted && r->rank != "Unranked")
    message = "Promoted to " + r->rank + "! Rating " + std::to_string(r->rating);
  else
    message = "Last ranked game: " + std::string(r->change >= 0 ? "+" : "") + std::to_string(r->change) +
              " Elo, now " + std::to_string(r->rating) + (r->rank.empty() ? "" : " - " + r->rank);
  if (r->to_next && !r->next_rank.empty())
    message += ", " + std::to_string(*r->to_next) + " to " + r->next_rank;
  if (message.size() > 120) message.resize(120);
  return message;
}
}  // namespace nhl::name_tags