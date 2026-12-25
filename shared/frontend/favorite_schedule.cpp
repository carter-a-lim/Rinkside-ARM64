#include "shared/frontend/favorite_schedule.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <json.hpp>
#include <mutex>
#include <optional>
#include <rex/logging.h>
#include <string>
#include <thread>
#ifdef __APPLE__
#include "shared/app/macos/community.h"
#include <unistd.h>
static auto GetCurrentProcessId() { return getpid(); }
#else
#include <windows.h>
#include <winhttp.h>
#endif

namespace nhl::schedule {
namespace {
using Json = nlohmann::json;
constexpr size_t kLimit = 2 * 1024 * 1024;
std::atomic<int> extra_favorite{-1};
std::atomic<int> pending_favorite{-2};
int64_t Now() { return std::time(nullptr); }
int Club(std::string_view name) {
  for (size_t i = 0; i < kClubs.size(); ++i)
    if (kClubs[i] == name)
      return int(i);
  return -1;
}
int64_t ParseTime(const std::string &s) {
  if (s.size() != 20)
    return 0;
  for (size_t i = 0; i < s.size(); ++i) {
    if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16 || i == 19)
      continue;
    if (s[i] < '0' || s[i] > '9')
      return 0;
  }
  int y, m, d, h, min, sec;
  if (s.size() != 20 || s[19] != 'Z' ||
      std::sscanf(s.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &m, &d, &h, &min,
                  &sec) != 6 ||
      y < 2000 || y > 2200 || m < 1 || m > 12 || d < 1 || d > 31 || h > 23 ||
      min > 59 || sec > 59)
    return 0;
  std::tm t{};
  t.tm_year = y - 1900;
  t.tm_mon = m - 1;
  t.tm_mday = d;
  t.tm_hour = h;
  t.tm_min = min;
  t.tm_sec = sec;
#ifdef __APPLE__
  const auto result = timegm(&t);
#else
  const auto result = _mkgmtime64(&t);
#endif
  // Reject normalization of malformed dates, e.g. February 31.
  if (t.tm_year != y - 1900 || t.tm_mon != m - 1 || t.tm_mday != d)
    return 0;
  return result;
}
std::optional<Game> Select(const Json &json, int favorite, int64_t now) {
  if (!json.contains("games") || !json["games"].is_array())
    return {};
  std::optional<Game> best;
  for (const auto &entry : json["games"]) {
    try {
      const auto state = entry.at("gameState").get<std::string>();
      if (state != "FUT" && state != "PRE")
        continue;
      if (entry.value("gameScheduleState", "") != "OK")
        continue;
      Game game;
      game.favorite = favorite;
      game.start = ParseTime(entry.at("startTimeUTC").get<std::string>());
      if (game.start <= now || (best && best->start <= game.start))
        continue;
      game.home = Club(entry.at("homeTeam").at("abbrev").get<std::string>());
      game.away = Club(entry.at("awayTeam").at("abbrev").get<std::string>());
      if (game.home != favorite && game.away != favorite)
        continue;
      // Never skip the actual next game to show a later, representable
      // opponent.
      best = game;
    } catch (
        const Json::exception &) { /* Ignore malformed individual entries. */
    }
  }
  if (best) {
    std::tm local{};
#ifdef __APPLE__
    const time_t start = best->start;
    if (!localtime_r(&start, &local))
#else
    const __time64_t start = best->start;
    if (_localtime64_s(&local, &start) != 0)
#endif
      return {};
    // ASCII, bounded; the native setter copies this into its owned guest
    // string.
    std::strftime(best->date.data(), best->date.size(), "%d/%m %H:%M", &local);
  }
  return best;
}
#ifdef __APPLE__
std::optional<Json> Fetch(const std::wstring &path) {
  uint32_t status;
  auto body = nhl::mac::PublicGet("https://api-web.nhle.com" + std::string(path.begin(), path.end()),
                                 3000, kLimit, status);
  auto json = Json::parse(body, nullptr, false);
  if (!json.is_object()) return {};
  return json;
}
#else
struct Internet {
  HINTERNET handle = nullptr;
  explicit Internet(HINTERNET h) : handle(h) {}
  ~Internet() {
    if (handle)
      WinHttpCloseHandle(handle);
  }
  operator HINTERNET() const { return handle; }
};
std::optional<Json> Fetch(const std::wstring &path, unsigned redirects = 0) {
  if (const char *offline = std::getenv("NHL_SCHEDULE_OFFLINE");
      offline && *offline == '1')
    return {};
  Internet session(
      WinHttpOpen(L"Rinkside-Schedule/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session)
    return {};
  WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000);
  Internet connection(WinHttpConnect(session, L"api-web.nhle.com",
                                     INTERNET_DEFAULT_HTTPS_PORT, 0));
  if (!connection)
    return {};
  Internet request(WinHttpOpenRequest(
      connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
  if (!request)
    return {};
  // Do not follow redirects to arbitrary hosts or downgrade HTTPS.
  DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy,
                   sizeof(policy));
  if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(request, nullptr)) {
    REXLOG_WARN("[favorite-schedule] HTTP transport error {}", GetLastError());
    return {};
  }
  DWORD status = 0, size = sizeof(status);
  if (!WinHttpQueryHeaders(
          request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
          WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
          WINHTTP_NO_HEADER_INDEX))
    return {};
  if ((status == 301 || status == 302 || status == 307 || status == 308) &&
      redirects < 2) {
    wchar_t location[2048]{};
    DWORD bytes = sizeof(location);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                             WINHTTP_HEADER_NAME_BY_INDEX, location, &bytes,
                             WINHTTP_NO_HEADER_INDEX))
      return {};
    const std::wstring url(location);
    constexpr std::wstring_view host = L"https://api-web.nhle.com";
    if (url.starts_with(host) && url.size() > host.size() &&
        url[host.size()] == L'/')
      return Fetch(url.substr(host.size()), redirects + 1);
    return {};
  }
  if (status != 200) {
    REXLOG_WARN("[favorite-schedule] HTTP status {} error {}", status,
                GetLastError());
    return {};
  }
  std::string body;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(15);
  for (;;) {
    char bytes[8192];
    DWORD read = 0;
    if (std::chrono::steady_clock::now() > deadline ||
        !WinHttpReadData(request, bytes, sizeof(bytes), &read))
      return {};
    if (!read)
      break;
    if (body.size() + read > kLimit)
      return {};
    body.append(bytes, read);
  }
  auto json = Json::parse(body, nullptr, false);
  if (json.is_discarded() || !json.is_object())
    return {};
  return json;
}
#endif
struct Service {
  std::filesystem::path root;
  std::atomic<int> requested{-1};
#ifdef __APPLE__
  // libc++ on macOS 15 provides the shared_ptr atomic free functions.
  std::array<std::shared_ptr<const Game>, kClubs.size()> current;
#else
  std::array<std::atomic<std::shared_ptr<const Game>>, kClubs.size()> current;
#endif
  std::mutex mutex;
  std::condition_variable_any wake;
  std::jthread worker;
  explicit Service(std::filesystem::path path)
      : root(std::move(path)),
        worker([this](std::stop_token stop) { Run(stop); }) {}
  ~Service() {
    worker.request_stop();
    wake.notify_all();
  }
  void Publish(const std::optional<Game> &game) {
    if (!game)
      return;
#ifdef __APPLE__
    std::atomic_store(&current[game->favorite], std::make_shared<const Game>(*game));
#else
    current[game->favorite].store(std::make_shared<const Game>(*game));
#endif
    REXLOG_INFO(
        "[favorite-schedule] ready favorite={} home={} away={} date='{}'",
        game->favorite, game->home, game->away, game->date.data());
  }
  void Run(std::stop_token stop) {
    std::array<int64_t, kClubs.size()> attempted{};
    // Load the additional frontend preference on this worker, not the guest.
    {
      std::ifstream file(root / "favorite-choice.txt");
      int value = -1;
      if (file >> value; file && (value == 30 || value == 31) &&
                         pending_favorite.load() == -2) {
        int expected = -1;
        extra_favorite.compare_exchange_strong(expected, value);
      }
    }
    // Warm all existing disk caches before the first menu query. No HTTP here.
    for (int team = 0; team < int(kClubs.size()); ++team) {
      try {
        std::error_code error;
        const auto cache = root / (std::string(kClubs[team]) + ".json");
        if (std::filesystem::file_size(cache, error) > kLimit || error)
          continue;
        std::ifstream file(cache);
        auto json = Json::parse(file, nullptr, false);
        if (!json.is_discarded())
          Publish(Select(json, team, Now()));
      } catch (
          const std::exception &) { /* A bad cache must not stop the worker. */
      }
    }
    int selected = -1;
    int warmup =
        30; // These new choices should be ready before the picker opens.
    while (!stop.stop_requested()) {
      {
        std::unique_lock lock(mutex);
        wake.wait_for(lock, stop, std::chrono::seconds(1), [&] {
          return requested.load() != selected || pending_favorite.load() != -2;
        });
      }
      if (stop.stop_requested())
        break;
      if (const int preference = pending_favorite.exchange(-2);
          preference != -2) {
        std::error_code error;
        std::filesystem::create_directories(root, error);
        const auto temporary =
            root / ("favorite-choice." + std::to_string(GetCurrentProcessId()) +
                    ".tmp");
        std::ofstream file(temporary, std::ios::trunc);
        file << preference << '\n';
        file.close();
        if (file)
#ifdef __APPLE__
          std::rename(temporary.c_str(), (root / "favorite-choice.txt").c_str());
#else
          MoveFileExW(temporary.c_str(), (root / "favorite-choice.txt").c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#endif
        std::filesystem::remove(temporary, error);
      }
      selected = requested.load();
      if (warmup < 32 && (selected < 0 || Now() - attempted[selected] < 900))
        selected = warmup++;
      if (selected < 0 || selected >= int(kClubs.size()))
        continue;
      const auto now = Now();
      if (now - attempted[selected] < 900)
        continue;
      attempted[selected] = now;
      const std::string club(kClubs[selected]);
      const auto cache = root / (club + ".json");
      try {
        std::error_code error;
        if (std::filesystem::file_size(cache, error) <= kLimit && !error) {
          std::ifstream file(cache);
          auto json = Json::parse(file, nullptr, false);
          if (!json.is_discarded())
            Publish(Select(json, selected, now));
        }
        const std::wstring prefix = L"/v1/club-schedule-season/" +
                                    std::wstring(club.begin(), club.end()) +
                                    L"/";
        auto json = Fetch(prefix + L"now");
        auto game = json ? Select(*json, selected, now) : std::nullopt;
        if (json && !game) {
          const int season = json->value("currentSeason", 0);
          const int year = season / 10000;
          if (year >= 2000 && year < 2200 && season % 10000 == year + 1) {
            auto next =
                Fetch(prefix + std::to_wstring((year + 1) * 10000 + year + 2));
            if (next) {
              json = std::move(next);
              game = Select(*json, selected, now);
            }
          }
        }
        if (game) {
          Publish(game);
          std::filesystem::create_directories(root, error);
          // Atomic replacement: another process never observes half a JSON
          // file.
          const auto temp =
              root /
              (club + "." + std::to_string(GetCurrentProcessId()) + ".tmp");
          {
            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            file << json->dump();
            file.close();
            if (file)
#ifdef __APPLE__
              std::rename(temp.c_str(), cache.c_str());
#else
              MoveFileExW(temp.c_str(), cache.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#endif
          }
          std::filesystem::remove(temp, error);
        } else
          REXLOG_INFO("[favorite-schedule] {} unavailable; retaining cache or "
                      "native fallback",
                      club);
      } catch (const std::exception &e) {
        REXLOG_WARN("[favorite-schedule] {}: {}", club, e.what());
      }
    }
  }
};
std::unique_ptr<Service> service;
} // namespace
void Initialize(const std::filesystem::path &user_root) {
  if (!service)
    service = std::make_unique<Service>(user_root / "nhl-schedule");
}
void Request(int favorite) {
  if (!service || favorite < 0 || favorite >= int(kClubs.size()))
    return;
  if (service->requested.exchange(favorite) != favorite)
    service->wake.notify_all();
}
int SelectedClub() { return service ? service->requested.load() : -1; }
std::shared_ptr<const Game> Selected() {
  return service ? Current(service->requested.load()) : nullptr;
}
std::shared_ptr<const Game> Current(int favorite) {
  if (!service || favorite < 0 || favorite >= int(kClubs.size()))
    return {};
#ifdef __APPLE__
  auto game = std::atomic_load(&service->current[favorite]);
#else
  auto game = service->current[favorite].load();
#endif
  return game && game->favorite == favorite && game->start > Now() ? game
                                                                   : nullptr;
}
int ExtraFavorite() { return extra_favorite.load(); }
void SetExtraFavorite(int schedule_index) {
  if (schedule_index != 30 && schedule_index != 31)
    schedule_index = -1;
  extra_favorite.store(schedule_index);
  pending_favorite.store(schedule_index);
  if (service)
    service->wake.notify_all();
}
} // namespace nhl::schedule
