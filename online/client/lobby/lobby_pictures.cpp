// Players' pictures beside their gamertags on the menus (online/client/lobby/lobby_pictures.h).

#include "online/client/lobby/lobby_pictures.h"

#include "generated/default/nhllegacy_init.h"
#include "online/client/profile/account.h"
#include "shared/performance/frame_pacing.h"
#include "online/client/match/live_score.h"
#include "online/client/match/scorer_banner.h"
#include "online/client/social/voice.h"

#define WIN32_LEAN_AND_MEAN
#ifdef __APPLE__
#include "shared/app/macos/community.h"
#else
#include <windows.h>
#include <wincodec.h>
#include <winhttp.h>
#include <wrl/client.h>

#include "online/client/network/http_session.h"
#endif

#include <algorithm>
#include <iterator>
#include <cctype>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <rex/logging.h>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>

REX_EXTERN(__imp__sub_825AF500);
REX_EXTERN(__imp__sub_825AF628);
REX_EXTERN(__imp__sub_825AC9D0);

namespace nhl::lobby_pictures {
namespace {
using Clock = std::chrono::steady_clock;
#ifndef __APPLE__
using Microsoft::WRL::ComPtr;
#endif

constexpr auto kPollEvery = std::chrono::seconds(10);
constexpr auto kShownFor = std::chrono::milliseconds(120);  // a label not drawn for this long is gone
constexpr size_t kMaxLayouts = 4096, kMaxPictures = 128;
constexpr auto kSeenFor = std::chrono::minutes(30);  // a name from the Blaze server counts this long
constexpr float kSizeOfFont = 0.8f;   // picture diameter per font size (inside a list row's bar)
constexpr float kGapOfSize = 0.3f;    // space between picture and name, per diameter
constexpr float kMiddleOfFont = 0.57f;  // the letters' middle below the line's top, per font size
constexpr float kBadgeOfSize = 0.8f;    // the verified badge's diameter per picture diameter

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_LOBBY_PICTURES");
    return !(v && std::strcmp(v, "0") == 0);
  }();
  return on;
}

// What the menus' text field layouts say (sub_825AF500's field description).
struct LayoutInfo {
  std::string text, menu_text;
  float left = 0, top = 0, right = 0, bottom = 0, font = 0;
  uint32_t field_flags = 0;  // +20
  uint32_t field = 0;        // for the dev log
};

// A player label seen being drawn.
struct Seen {
  Label label;
  Clock::time_point at;
  uint64_t frame = 0, seq = 0;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // picture and name together
};

// A label drawn (any text), for what covers a name: its frame, order and text area.
struct Drawn {
  uint64_t frame = 0, seq = 0;
  std::string name;     // the player it shows, if any
  uint32_t layout = 0;  // its layout (for the dev log's text)
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

std::mutex g_mutex;
std::unordered_map<uint32_t, LayoutInfo> g_layouts;                      // layout object -> its field
std::unordered_map<std::string, std::string> g_players;                  // username -> picture url ("" none)
std::unordered_set<std::string> g_verified;                              // usernames with the verified badge
std::unordered_map<std::string, uint32_t> g_leaders;                     // leaders' names -> colour (LeaderColor)
struct Cached {
  std::shared_ptr<const Picture> picture;
  Clock::time_point used;  // last asked for or drawn: the least recently used goes when full
};
std::unordered_map<std::string, Cached> g_pictures;                      // url -> decoded
std::unordered_map<std::string, int> g_failed;                           // url -> failed downloads
std::unordered_map<std::string, Seen> g_seen;                            // name + place -> last draw
// A player card's square seen being drawn (Cards()).
struct SeenCard {
  Card card;
  Clock::time_point at;
  uint64_t frame = 0, seq = 0;
  float gx = 0, gy = 0;  // its gamertag field's origin, for finding its other fields
  bool stats = false;    // Player Stats' card, not the lobby's
  uint32_t layout = 0;   // the gamertag's layout (moved for its picture after SawCard)
};
// A card's other text fields seen being drawn (kCardFields): which one, where, when.
struct SeenField {
  int spec = 0;
  float x = 0, y = 0, sx = 1, sy = 1;
  std::string text;
  uint64_t frame = 0;
};
std::vector<SeenField> g_card_fields;  // the newest few, under g_mutex
// The card from its gamertag field's origin, in the field's units (measured in the Team Play
// lobby: field at 309.2,120.5, card 192..631 x 112..185, the picture square its left 104).
constexpr float kCardRect[4] = {-117.0f, -8.5f, 322.0f, 64.5f};
constexpr float kCardPictureRight = -13.0f;  // the picture square: kCardRect's left 104
// Player Stats' summary card (EASHL > Around the League; the front end's leaderboardCreatedCard): its header, from the
// pro's name, which the Blaze server fills with the gamertag, and the line below it, the
// player's record and level (stats.rs player_row). Measured: field at 197.4,209.3, header 185..485 x 179..300.
constexpr float kStatsCardRect[4] = {-12.4f, -30.0f, 287.6f, 90.5f};
constexpr float kStatsCardFocus = 190.0f;  // the background's centrepiece: right of the text
// The card's other text fields: their origin from the gamertag field's, their box's right and
// bottom edges (boxes start at -2,-2), their alignment, what they are and their font.
struct FieldSpec {
  float dx, dy, right, bottom;
  int align;
  CardText::Role role;
  float font = 20;
};
constexpr FieldSpec kCardFields[] = {
    {-1.0f, 31.0f, 59.0f, 25.7f, 0, CardText::kLabel},    // PTS
    {53.0f, 31.0f, 57.0f, 26.0f, 0, CardText::kValue},    // points
    {115.0f, 31.0f, 121.9f, 25.7f, 1, CardText::kValue},  // W-L-OTL
    {270.3f, -1.4f, 42.0f, 26.0f, 2, CardText::kLabel},   // GP
    {264.3f, 26.6f, 55.0f, 28.4f, 2, CardText::kValue},   // games
    {0.0f, 19.0f, 273.5f, 37.5f, 0, CardText::kValue, 30},  // Player Stats: W-L-OTL and LVL
};
// The lobby room's game rows ("Player1's Lobby   5v5  2/12", lobby_menu_assets.inc), by the name, and where.
struct LobbyRow {
  float x = 0, y = 0;
  Clock::time_point at;
};
std::unordered_map<std::string, LobbyRow> g_lobby_rows;  // under g_mutex
uint32_t g_last_card_layout = 0;  // the gamertag field SawCard last took (under g_mutex)
std::string g_last_card_key;
std::unordered_map<std::string, SeenCard> g_cards;                       // square's place -> last draw
std::atomic<bool> g_have_players{false};
std::condition_variable g_wake;    // PictureFor asked for one
std::vector<std::string> g_asked;  // under g_mutex
// Names received from the Blaze server, and when last; the online names to look for.
std::mutex g_net_mutex;
std::unordered_map<std::string, Clock::time_point> g_heard;
std::vector<std::string> g_listen;  // under g_net_mutex
std::string g_carry;                // the end of the last receive (a name split across two)
bool g_test = false;                // NHL_LOBBY_PICTURES_TEST: no Blaze server needed
std::atomic<bool> g_capture_menu{false};
std::vector<MenuField> g_collecting, g_complete;
Clock::time_point g_completed_at;

std::atomic<uint64_t> g_frame{0};
uint64_t g_seq = 0;
std::array<Drawn, 2048> g_drawn;  // the latest draws, a ring
size_t g_drawn_next = 0;

float Float(uint8_t* base, uint32_t at) {
  const uint32_t bits = REX_LOAD_U32(at);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

// Names use printable ASCII. The menu also needs localized text and notices.
std::string FieldText(uint8_t* base, uint32_t field, bool utf8 = false, int limit = 64) {
  const uint32_t p = REX_LOAD_U32(field + 68);
  std::string out;
  if (p < 0x40000000u) return out;
  for (int i = 0; i < limit; ++i) {
    const char c = char(REX_LOAD_U8(p + i));
    if (!c) return out;
    if (utf8 && (c == '\n' || c == '\r')) {
      out += ' ';
      continue;
    }
    if (static_cast<unsigned char>(c) < 0x20 || (!utf8 && (c < 0 || c > 0x7E))) return {};
    out += c;
  }
  return {};  // longer than any name
}

// Whether this game received the name from the Blaze server lately.
bool Heard(const std::string& name) {
  if (g_test) return true;
  std::lock_guard lock(g_net_mutex);
  const auto it = g_heard.find(name);
  return it != g_heard.end() && Clock::now() - it->second < kSeenFor;
}

// The entry of `names` a label shows: exactly the name, or "name [...]" (team select's rating).
template <typename Map>
typename Map::const_iterator NameIn(const Map& names, const std::string& text) {
  auto it = names.find(text);
  if (it == names.end())
    if (const size_t cut = text.find(" ["); cut != std::string::npos && cut >= 3) it = names.find(text.substr(0, cut));
  return it != names.end() && Heard(it->first) ? it : names.end();
}

// The player a label shows.
const std::string* PlayerOf(const std::string& text) {
  const auto it = NameIn(g_players, text);
  return it != g_players.end() ? &it->first : nullptr;
}

// A lobby room row that shows its game, or showed it a moment ago: no picture. The game writes the row
// again with the plain name at each list update, so one would come and go and move the text.
bool IsLobbyRow(const std::string& text, float x, float y) {  // under g_mutex
  constexpr const char* kLobby = "'s Lobby   ";
  const auto now = Clock::now();
  if (const size_t cut = text.find(kLobby); cut != std::string::npos) {
    if (g_lobby_rows.size() >= 256) g_lobby_rows.clear();
    g_lobby_rows[text.substr(0, cut)] = {x, y, now};
    return true;
  }
  const auto row = g_lobby_rows.find(text);
  if (row == g_lobby_rows.end() || now - row->second.at > std::chrono::seconds(2) ||
      std::fabs(row->second.x - x) > 2 || std::fabs(row->second.y - y) > 2)
    return false;
  static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
  if (log) REXLOG_INFO("[lobby-pictures] the lobby row of {} lost its label", text);
  return true;
}

// In a match (playing, its voice/Match session, or the scoreboard up): no verified
// badge then, on the pause menus either; it's for the menus.
bool InMatch() {
  return nhl::frame_pacing::InGameplay() || nhl::voice::GetStatus().in_match ||
         nhl::live_score::Shown().has_value();
}

// --- pictures --------------------------------------------------------------------------

// GET https://cdn.discordapp.com/<path>: the bytes (at most 2 MB), or empty.
std::vector<uint8_t> Download(const std::string& url) {
  constexpr const char* kHost = "https://cdn.discordapp.com/";
  std::vector<uint8_t> out;
  if (url.rfind(kHost, 0) != 0) return out;
  std::string path = url.substr(std::strlen(kHost) - 1);
  if (const size_t q = path.find('?'); q != std::string::npos) path.resize(q);
  path += "?size=64";
#ifdef __APPLE__
  uint32_t status;
  auto bytes = nhl::mac::PublicGet("https://cdn.discordapp.com" + path, 5000, 2 * 1024 * 1024, status);
  return {bytes.begin(), bytes.end()};
}
std::vector<uint8_t> Decode(const std::vector<uint8_t>& file) {
  return nhl::mac::DecodeImage(file, kPicturePixels);
}
#else
  const std::wstring wpath(path.begin(), path.end());
  const HINTERNET session = HttpSession();
  if (!session) return out;
  HINTERNET connection = WinHttpConnect(session, L"cdn.discordapp.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                 : nullptr;
  if (request) WinHttpSetTimeouts(request, 5000, 5000, 5000, 5000);
  DWORD status = 0, size = sizeof(status);
  if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
      WinHttpReceiveResponse(request, nullptr) &&
      WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                          &status, &size, WINHTTP_NO_HEADER_INDEX) &&
      status == 200) {
    for (;;) {
      uint8_t bytes[8192];
      DWORD read = 0;
      if (!WinHttpReadData(request, bytes, sizeof(bytes), &read) || !read) break;
      if (out.size() + read > 2 * 1024 * 1024) {
        out.clear();
        break;
      }
      out.insert(out.end(), bytes, bytes + read);
    }
  }
  if (request) WinHttpCloseHandle(request);
  if (connection) WinHttpCloseHandle(connection);
  return out;
}

// An image file to kPicturePixels square straight RGBA (Windows Imaging); empty if it won't decode.
std::vector<uint8_t> Decode(const std::vector<uint8_t>& file) {
  std::vector<uint8_t> rgba;
  ComPtr<IWICImagingFactory> wic;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICBitmapScaler> scaler;
  ComPtr<IWICFormatConverter> rgba_converter;
  if (file.empty() ||
      FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
      FAILED(wic->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), DWORD(file.size()))) ||
      FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateBitmapScaler(&scaler)) ||
      FAILED(scaler->Initialize(frame.Get(), kPicturePixels, kPicturePixels, WICBitmapInterpolationModeHighQualityCubic)) ||
      FAILED(wic->CreateFormatConverter(&rgba_converter)) ||
      FAILED(rgba_converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr,
                                        0.0, WICBitmapPaletteTypeCustom)))
    return rgba;
  rgba.resize(size_t(kPicturePixels) * kPicturePixels * 4);
  if (FAILED(rgba_converter->CopyPixels(nullptr, kPicturePixels * 4, UINT(rgba.size()), rgba.data()))) rgba.clear();
  return rgba;
}
#endif
// Who is a player, from NHL_LOBBY_PICTURES_TEST ("[*][#rrggbb ]label[=url],...", * = verified).
account::OnlinePlayers TestPlayers() {
  account::OnlinePlayers out;
  const char* v = std::getenv("NHL_LOBBY_PICTURES_TEST");
  if (!v) return out;
  std::string list = v;
  for (size_t at = 0; at < list.size();) {
    size_t comma = list.find(',', at);
    if (comma == std::string::npos) comma = list.size();
    std::string item = list.substr(at, comma - at);
    at = comma + 1;
    const bool verified = !item.empty() && item[0] == '*';
    if (verified) item.erase(0, 1);
    std::optional<uint32_t> leader;
    if (item.size() > 8 && item[0] == '#' && item[7] == ' ') {
      leader = uint32_t(std::strtoul(item.substr(1, 6).c_str(), nullptr, 16));
      item.erase(0, 8);
    }
    const size_t eq = item.find('=');
    if (item.empty()) continue;
    if (leader) out.leaders.emplace_back(item.substr(0, eq), *leader);
    out.players.push_back({item.substr(0, eq), eq == std::string::npos ? "" : item.substr(eq + 1), verified});
  }
  return out;
}

// Whether a picture should be downloaded: not cached, not given up on (three failures).
bool Wanted(const std::string& url) {  // under g_mutex
  if (url.empty() || g_pictures.count(url)) return false;
  const auto it = g_failed.find(url);
  return it == g_failed.end() || it->second < 3;
}

// Queues a picture for the worker unless cached, given up on or already queued.
void Ask(const std::string& url) {  // under g_mutex
  if (Wanted(url) && std::find(g_asked.begin(), g_asked.end(), url) == g_asked.end()) {
    g_asked.push_back(url);
    g_wake.notify_one();
  }
}

// Downloads and decodes a picture into the cache, making room by dropping the least
// recently used one; a picture that won't load counts a failure.
void Fetch(const std::string& url) {
  auto picture = std::make_shared<Picture>();
  picture->url = url;
  picture->rgba = Decode(Download(url));
  std::lock_guard lock(g_mutex);
  if (picture->rgba.empty()) {
    ++g_failed[url];
    return;
  }
  if (g_pictures.size() >= kMaxPictures)
    g_pictures.erase(std::min_element(g_pictures.begin(), g_pictures.end(), [](const auto& a, const auto& b) {
      return a.second.used < b.second.used;
    }));
  g_pictures[url] = {std::move(picture), Clock::now()};
}

// The worker: who is online (and their picture addresses), their pictures, and
// pictures asked for by address (PictureFor, a drawn label).
void Worker() {
#ifndef __APPLE__
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
  const auto test = TestPlayers();
  g_test = !test.players.empty();
  auto wanted = [](const std::string& url) {
    std::lock_guard lock(g_mutex);
    return Wanted(url);
  };
  // Online players' pictures are fetched ahead only while the cache has room; past
  // that, only what is drawn (asked) is fetched, so a full cache never churns.
  auto room = [] {
    std::lock_guard lock(g_mutex);
    return g_pictures.size() < kMaxPictures;
  };
  auto next_poll = Clock::now();
  for (;;) {
    if (Clock::now() >= next_poll) {
      next_poll = Clock::now() + kPollEvery;
      std::optional<account::OnlinePlayers> online;
      if (g_test) online = test;
      else if (account::Available()) online = account::FetchOnlinePictures();
      if (online) {
        std::unordered_map<std::string, std::string> next;
        std::unordered_set<std::string> verified;
        for (const auto& p : online->players) {
          next.emplace(p.name, p.avatar);
          if (p.verified) verified.insert(p.name);
        }
        std::vector<std::string> urls;
        for (const auto& [name, url] : next) urls.push_back(url);
        {
          std::lock_guard net(g_net_mutex);
          g_listen.clear();
          for (const auto& [name, url] : next) g_listen.push_back(name);
          for (const auto& [name, color] : online->leaders)
            if (!next.count(name)) g_listen.push_back(name);
        }
        {
          // Published before the downloads, so names and initials show while they run.
          std::lock_guard lock(g_mutex);
          g_players = std::move(next);
          g_verified = std::move(verified);
          g_leaders = {online->leaders.begin(), online->leaders.end()};
          g_have_players = !g_players.empty() || !g_leaders.empty();
        }
        for (const std::string& url : urls)
          if (wanted(url)) {
            if (!room()) break;
            Fetch(url);
          }
      }
    }
    std::vector<std::string> asked;
    {
      std::unique_lock lock(g_mutex);
      g_wake.wait_until(lock, next_poll, [] { return !g_asked.empty(); });
      asked.swap(g_asked);
    }
    for (const std::string& url : asked)
      if (wanted(url)) Fetch(url);
  }
#ifndef __APPLE__
  if (SUCCEEDED(com)) CoUninitialize();
#endif
}

void StartWorker() {
  static std::once_flag once;
  std::call_once(once, [] {
    REXLOG_INFO("[lobby-pictures] on");
    std::thread(Worker).detach();
  });
}

}  // namespace

void SawNetworkData(const uint8_t* data, size_t size) {
  if (!Enabled() || !data || !size) return;
  std::lock_guard lock(g_net_mutex);
  if (g_listen.empty()) return;
  std::string bytes = g_carry;
  bytes.append(reinterpret_cast<const char*>(data), size);
  const auto now = Clock::now();
  for (const std::string& name : g_listen) {
    const std::string wanted = name + std::string(1, '\0');
    for (size_t at = bytes.find(wanted); at != std::string::npos; at = bytes.find(wanted, at + 1)) {
      // A whole string, not the end of a longer name.
      const unsigned char before = at ? static_cast<unsigned char>(bytes[at - 1]) : 0;
      if (std::isalnum(before) || before == '_') continue;
      g_heard[name] = now;
      break;
    }
  }
  constexpr size_t kKeep = 20;  // longer than any name and its zero
  g_carry = bytes.size() > kKeep ? bytes.substr(bytes.size() - kKeep) : bytes;
}

std::shared_ptr<const Picture> PictureFor(const std::string& url) {
  if (url.empty()) return nullptr;
  StartWorker();
  std::lock_guard lock(g_mutex);
  if (auto it = g_pictures.find(url); it != g_pictures.end()) {
    it->second.used = Clock::now();
    return it->second.picture;
  }
  Ask(url);
  return nullptr;
}

std::shared_ptr<const Picture> PictureForName(const std::string& name) {
  if (name.empty() || !Enabled()) return nullptr;
  StartWorker();
  std::string url;
  {
    std::lock_guard lock(g_mutex);
    if (auto it = g_players.find(name); it != g_players.end()) url = it->second;
  }
  return PictureFor(url);
}

std::optional<uint32_t> LeaderColor(const std::string& name) {
  std::lock_guard lock(g_mutex);
  const auto it = g_leaders.find(name);
  return it != g_leaders.end() ? std::optional(it->second) : std::nullopt;
}

std::vector<Card> Cards() {
  std::vector<Card> out;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  for (auto it = g_cards.begin(); it != g_cards.end();) {
    if (now - it->second.at > kShownFor) {
      it = g_cards.erase(it);
      continue;
    }
    const SeenCard& seen = it->second;
    // Covered: a label drawn after the card's in the same frame over 30% of the square (a popup's
    // text; the card itself draws nothing there). Less is not enough: the closed "Sort by" list's
    // items are drawn, masked, over up to a fifth of the own card's square.
    const float area = std::max(1.0f, (seen.card.x1 - seen.card.x0) * (seen.card.y1 - seen.card.y0));
    bool covered = false;
    for (size_t k = 1; k <= g_drawn.size() && !covered; ++k) {
      const Drawn& d = g_drawn[(g_drawn_next + g_drawn.size() - k) % g_drawn.size()];
      if (d.seq <= seen.seq) break;
      if (d.frame != seen.frame) continue;
      const float w = std::min(d.x1, seen.card.x1) - std::max(d.x0, seen.card.x0);
      const float h = std::min(d.y1, seen.card.y1) - std::max(d.y0, seen.card.y0);
      // Player Stats' dropdown list opens over its header: any text but the card's own (left of 40) covers it.
      covered = w > 0 && h > 0 && (seen.stats ? d.x0 > seen.card.x0 + 40 && d.x1 < seen.card.x1 : w * h > 0.3f * area);
      static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
      static std::unordered_set<std::string> logged;  // under g_mutex
      if (covered && log) {
        const auto layout = g_layouts.find(d.layout);
        const std::string text = layout != g_layouts.end() ? layout->second.text : "?";
        if (logged.insert(seen.card.gamertag + "|" + text).second)
          REXLOG_INFO("[card-bg] card {} covered by '{}' at {:.1f},{:.1f}-{:.1f},{:.1f}", seen.card.gamertag, text, d.x0,
                      d.y0, d.x1, d.y1);
      }
    }
    if (covered) {
      ++it;
      continue;
    }
    Card card = seen.card;
    // Its other fields: the newest drawn at their place (within a couple of frames of the card).
    for (int k = 0; k < int(std::size(kCardFields)); ++k) {
      const FieldSpec& f = kCardFields[k];
      for (auto fi = g_card_fields.rbegin(); fi != g_card_fields.rend(); ++fi) {
        if (fi->spec != k || fi->frame + 2 < seen.frame || fi->frame > seen.frame + 2) continue;
        if (std::fabs(fi->x - (seen.gx + f.dx * fi->sx)) > 2 || std::fabs(fi->y - (seen.gy + f.dy * fi->sy)) > 2) continue;
        CardText t;
        t.text = fi->text;
        t.x0 = fi->x;
        t.x1 = fi->x + (f.right - 2) * fi->sx;
        t.y = fi->y;
        t.size = std::min(f.font, 22.0f) * fi->sy;  // the lobby's size: a line, not a headline
        t.align = f.align;
        t.role = f.role;
        card.texts.push_back(std::move(t));
        break;
      }
    }
    out.push_back(std::move(card));
    ++it;
  }
  return out;
}

std::vector<Label> Current() {
  std::vector<Label> out;
  const auto now = Clock::now();
  std::lock_guard lock(g_mutex);
  for (auto it = g_seen.begin(); it != g_seen.end();) {
    if (now - it->second.at > kShownFor) {
      it = g_seen.erase(it);
      continue;
    }
    // Covered: a later label of the same frame (a panel's own text) over an eighth of it.
    const Seen& seen = it->second;
    const float area = std::max(1.0f, (seen.x1 - seen.x0) * (seen.y1 - seen.y0));
    float most = 0;
    int same_frame = 0;
    // Newest first: the ring is in draw order, so the draws after this label end at its seq.
    for (size_t k = 1; k <= g_drawn.size(); ++k) {
      const Drawn& d = g_drawn[(g_drawn_next + g_drawn.size() - k) % g_drawn.size()];
      if (d.seq <= seen.seq) break;
      if (d.frame != seen.frame || d.name == seen.label.name) continue;
      ++same_frame;
      const float w = std::min(d.x1, seen.x1) - std::max(d.x0, seen.x0);
      const float h = std::min(d.y1, seen.y1) - std::max(d.y0, seen.y0);
      if (w > 0 && h > 0) most = std::max(most, w * h / area);
    }
    const bool covered = most > 0.125f;
    static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
    static auto next_log = Clock::now();
    if (log && now >= next_log) {
      next_log = now + std::chrono::seconds(2);
      REXLOG_INFO("[lobby-pictures] {} at {},{}: frame {} later-in-frame {} most {:.2f} covered {}", seen.label.name,
                  seen.x0, seen.y0, seen.frame, same_frame, most, covered);
    }
    if (covered) {
      ++it;
      continue;
    }
    // A label and its drop shadow, a pixel apart: one picture.
    const Label& l = seen.label;
    const bool twin = std::any_of(out.begin(), out.end(), [&](const Label& o) {
      return o.name == l.name && std::fabs(o.x - l.x) < 3 && std::fabs(o.y - l.y) < 3;
    });
    if (!twin) out.push_back(l);
    ++it;
  }
  return out;
}

void CaptureMenu(bool enabled) {
  if (g_capture_menu.exchange(enabled) == enabled) return;
  std::lock_guard lock(g_mutex);
  g_collecting.clear();
  g_complete.clear();
}

std::vector<MenuField> MenuFrame() {
  std::lock_guard lock(g_mutex);
  if (Clock::now() - g_completed_at > kShownFor) return {};
  return g_complete;
}

}  // namespace nhl::lobby_pictures

using namespace nhl::lobby_pictures;

// A text field's layout: r3 = the field's description (+68 text, +4..+16 box
// left/top/right/bottom, +56 font size); returns the layout object.
extern "C" REX_FUNC(sub_825AF500) {
  const uint32_t field = ctx.r3.u32;
  __imp__sub_825AF500(ctx, base);
  // The EASHL scorer banner reads the goal overlay's text (online/client/match/scorer_banner.h).
  if (field) nhl::scorer_banner::OnTextLaid(FieldText(base, field), Float(base, field + 56));
  {  // NHL_HUD_TEXT_LOG=1: every new text a field is laid out with, once (finding UI text)
    static const bool log_text = std::getenv("NHL_HUD_TEXT_LOG") != nullptr;
    static std::mutex log_mutex;
    static std::unordered_set<std::string> logged;
    if (log_text && field) {
      std::string t;
      if (const uint32_t p = REX_LOAD_U32(field + 68); p >= 0x40000000u)
        for (int i = 0; i < 200; ++i) {
          const char c = char(REX_LOAD_U8(p + i));
          if (!c) break;
          t += (c < 0x20 || c > 0x7E) ? '?' : c;
        }
      std::lock_guard lock(log_mutex);
      if (!t.empty() && logged.size() < 20000 && logged.insert(t).second)
        REXLOG_INFO("[hud-text] '{}' box {:.1f},{:.1f}-{:.1f},{:.1f} font {:.1f}", t, Float(base, field + 4),
                    Float(base, field + 8), Float(base, field + 12), Float(base, field + 16), Float(base, field + 56));
    }
  }
  // The layouts are kept for the lobby cards too, pictures on or not.
  if (!Enabled() && !g_capture_menu && !nhl::live_score::Wanted()) return;
  if (Enabled()) StartWorker();
  const uint32_t layout = ctx.r3.u32;
  if (!layout) return;
  LayoutInfo info;
  info.text = FieldText(base, field);
  // Menu labels include UTF-8 trademarks. Keep the ASCII-only match for player names.
  if (info.text.empty()) {
    const float width = Float(base, field + 12);
    info.menu_text = FieldText(base, field, true, width >= 600 ? 2048 : 96);
    if (width < 600) {
      // The overlay typeface lacks the trademark glyph used by team names.
      for (const char* mark : {"\xE2\x84\xA2", "\xC2\xAE"}) {
        size_t pos = 0;
        while ((pos = info.menu_text.find(mark, pos)) != std::string::npos)
          info.menu_text.erase(pos, std::strlen(mark));
      }
    }
  }
  info.left = Float(base, field + 4);
  info.top = Float(base, field + 8);
  info.right = Float(base, field + 12);
  info.bottom = Float(base, field + 16);
  info.field_flags = REX_LOAD_U32(field + 20);
  info.font = Float(base, field + 56);
  std::lock_guard lock(g_mutex);
  if (g_layouts.size() >= kMaxLayouts) g_layouts.clear();
  g_layouts[layout] = std::move(info);
}

// The menus drawing a frame: draws are grouped by frame to tell what covers a name.
extern "C" REX_FUNC(sub_825AC9D0) {
  if (g_capture_menu.load(std::memory_order_relaxed)) {
    std::lock_guard lock(g_mutex);
    g_collecting.swap(g_complete);
    g_collecting.clear();
    g_completed_at = Clock::now();
  }
  g_frame.fetch_add(1, std::memory_order_relaxed);
  __imp__sub_825AC9D0(ctx, base);
}

// Drawing a layout: r3 = layout, r4 = draw state (a 4x4 screen transform first:
// x scale at +0, y scale at +20, translation at +48/+52; then the colour
// transform's multipliers in percent, alpha at +68). A player's label is drawn
// moved to make room for their picture: right of a left-aligned picture, left of
// a right-aligned one.
namespace {

bool CardsEnabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_CARD_BACKGROUNDS");
    return !(v && v[0] == '0');
  }();
  return on;
}

// Collect menu text even when player pictures are disabled.
void SawMenuLayout(uint32_t layout_addr, uint32_t state, uint8_t* base) {
  std::lock_guard lock(g_mutex);
  const auto layout = g_layouts.find(layout_addr);
  if (layout == g_layouts.end()) return;
  const LayoutInfo& i = layout->second;
  const float sx = Float(base, state + 0), sy = Float(base, state + 20);
  const float tx = Float(base, state + 48), ty = Float(base, state + 52);
  const float alpha = std::clamp(Float(base, state + 68) / 100.0f, 0.0f, 1.0f);
  if (!(sx > 0.05f && sy > 0.05f && std::isfinite(tx) && std::isfinite(ty) && alpha > 0.05f)) return;
  const uint64_t frame = g_frame.load(std::memory_order_relaxed);
  if (g_capture_menu.load(std::memory_order_relaxed) && !nhl::frame_pacing::InGameplay() &&
      g_collecting.size() < 256 &&
      tx >= 0 && tx < 1280 && ty >= 0 && ty < 720 && sx <= 2) {
    MenuField field;
    field.text = i.text.empty() ? i.menu_text : i.text;
    field.x = tx;
    field.y = ty;
    field.scale = sx;
    field.alpha = alpha;
    field.bx = tx + i.left * sx;
    field.by = ty + (i.top + 2) * sy;
    field.bw = (i.right - i.left) * sx;
    field.bh = i.font * sy;
    g_collecting.push_back(std::move(field));
  }
  if (!CardsEnabled() || (std::fabs(i.font - 20) > 0.5f && std::fabs(i.font - 30) > 0.5f)) return;
  // One of a card's other fields: kept, for Cards() to find by its offset from the gamertag.
  for (int k = 0; k < int(std::size(kCardFields)); ++k) {
    const FieldSpec& f = kCardFields[k];
    if (std::fabs(i.font - f.font) > 0.5f || std::fabs(i.right - f.right) > 0.75f || std::fabs(i.bottom - f.bottom) > 0.75f || int(i.field_flags & 3) != f.align)
      continue;
    if (g_card_fields.size() >= 64) g_card_fields.erase(g_card_fields.begin());
    g_card_fields.push_back({k, tx, ty, sx, sy, i.text, frame});
    return;
  }
  const auto box = [&](float right, float bottom) {
    return std::fabs(i.right - right) <= 0.75f && std::fabs(i.bottom - bottom) <= 0.75f;
  };
  const bool stats = box(273.5f, 30.5f);
  if ((!stats && !box(237.9f, 25.7f)) || std::fabs(i.font - 20) > 0.5f || (i.field_flags & 3) != 0 || i.text.empty() ||
      i.text.size() > 32)
    return;
  const float* rect = stats ? kStatsCardRect : kCardRect;
  Card card;
  card.gamertag = i.text;
  card.x0 = tx + rect[0] * sx;
  card.y0 = ty + rect[1] * sy;
  card.x1 = tx + rect[2] * sx;
  card.y1 = ty + rect[3] * sy;
  card.picture_x0 = stats ? tx + kStatsCardFocus * sx : card.x0;
  card.picture_x1 = stats ? card.x1 : tx + kCardPictureRight * sx;
  card.alpha = alpha;
  CardText name;
  name.text = i.text;
  name.x0 = tx;
  name.x1 = tx + (i.right - 2) * sx;
  name.y = ty;
  name.size = i.font * sy;
  name.role = CardText::kName;
  card.texts.push_back(std::move(name));
  if (card.x1 < 0 || card.x0 > 1280 || card.y1 < 0 || card.y0 > 720) return;
  static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
  static std::unordered_set<std::string> logged;  // under g_mutex
  const std::string key = std::to_string(int(card.x0)) + "," + std::to_string(int(card.y0));
  if (log && logged.insert(card.gamertag + "@" + key).second)
    REXLOG_INFO("[card-bg] card {} square {:.1f},{:.1f}-{:.1f},{:.1f} alpha {:.2f}", card.gamertag, card.x0, card.y0,
                card.x1, card.y1, alpha);
  SeenCard& seen = g_cards[key];
  seen.card = std::move(card);
  seen.at = Clock::now();
  seen.frame = frame;
  seen.seq = ++g_seq;
  seen.gx = tx;
  seen.gy = ty;
  seen.stats = stats;
  seen.layout = layout_addr;
  g_last_card_layout = layout_addr;
  g_last_card_key = key;
}

void StoreFloat(uint8_t* base, uint32_t at, float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, 4);
  REX_STORE_U32(at, bits);
}

// A leader's name: the layout drawn in their colour over two rings of faint copies of it (the halo;
// as name_tag_hooks.cpp does on the ice). The draw state's colour transform is alpha, red, green
// and blue multipliers in percent from +68, so white text takes the colour and black text (a
// highlighted row's) stays black in its halo. The state is as it was afterwards.
constexpr uint32_t kColorAt = 68;
void DrawLeader(PPCContext& ctx, uint8_t* base, uint32_t rgb, float font) {
  struct Ring {
    float radius, alpha;  // per font size; of the text's own
  };
  constexpr Ring kRings[] = {{0.13f, 0.07f}, {0.06f, 0.16f}};
  constexpr float kDiagonal = 0.7071f;
  constexpr float kTaps[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                 {kDiagonal, kDiagonal}, {-kDiagonal, kDiagonal}, {kDiagonal, -kDiagonal}, {-kDiagonal, -kDiagonal}};
  const uint32_t state = ctx.r4.u32;
  uint32_t saved[4];
  for (int i = 0; i < 4; ++i) saved[i] = REX_LOAD_U32(state + kColorAt + 4 * i);
  const uint32_t saved_x = REX_LOAD_U32(state + 48), saved_y = REX_LOAD_U32(state + 52);
  const float alpha = Float(base, state + kColorAt), x = Float(base, state + 48), y = Float(base, state + 52);
  const float sx = Float(base, state + 0), sy = Float(base, state + 20);
  for (int i = 0; i < 3; ++i)
    StoreFloat(base, state + kColorAt + 4 + 4 * i,
               Float(base, state + kColorAt + 4 + 4 * i) * float((rgb >> (16 - 8 * i)) & 0xFF) / 255.0f);
  const PPCContext call = ctx;
  for (const Ring& ring : kRings) {
    StoreFloat(base, state + kColorAt, alpha * ring.alpha);
    for (const auto& tap : kTaps) {
      StoreFloat(base, state + 48, x + tap[0] * ring.radius * font * sx);
      StoreFloat(base, state + 52, y + tap[1] * ring.radius * font * sy);
      PPCContext copy = call;
      __imp__sub_825AF628(copy, base);
    }
  }
  REX_STORE_U32(state + kColorAt, saved[0]);
  REX_STORE_U32(state + 48, saved_x);
  REX_STORE_U32(state + 52, saved_y);
  __imp__sub_825AF628(ctx, base);
  for (int i = 1; i < 4; ++i) REX_STORE_U32(state + kColorAt + 4 * i, saved[i]);
}
}  // namespace

extern "C" REX_FUNC(sub_825AF628) {
  if (ctx.r3.u32 && ctx.r4.u32 && (CardsEnabled() || g_capture_menu))
    SawMenuLayout(ctx.r3.u32, ctx.r4.u32, base);
  if (!Enabled() || !g_have_players.load(std::memory_order_relaxed) || !ctx.r3.u32 || !ctx.r4.u32) {
    __imp__sub_825AF628(ctx, base);
    return;
  }
  const uint32_t state = ctx.r4.u32;
  float shift = 0;
  std::optional<uint32_t> leader;  // a leader's name: its colour
  float font = 0;
  {
    std::lock_guard lock(g_mutex);
    const auto layout = g_layouts.find(ctx.r3.u32);
    if (layout == g_layouts.end()) {
      __imp__sub_825AF628(ctx, base);
      return;
    }
    const LayoutInfo& info = layout->second;
    const float sx = Float(base, state + 0), sy = Float(base, state + 20);
    const float tx = Float(base, state + 48), ty = Float(base, state + 52);
    const float alpha = std::clamp(Float(base, state + 68) / 100.0f, 0.0f, 1.0f);
    const bool sane = info.font > 1 && info.font < 200 && sx > 0.05f && sy > 0.05f && std::isfinite(tx) &&
                      std::isfinite(ty) && std::isfinite(alpha);
    const std::string* name = sane && !IsLobbyRow(info.text, tx, ty) ? PlayerOf(info.text) : nullptr;
    if (sane && alpha > 0.05f) {
      if (const auto it = NameIn(g_leaders, info.text); it != g_leaders.end()) {
        leader = it->second;
        font = info.font;
        static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
        static std::unordered_set<std::string> logged;  // under g_mutex
        if (log && logged.insert(it->first).second) {
          std::string state_floats;
          for (uint32_t i = 64; i < 104; i += 4) state_floats += fmt::format(" {:.2f}", Float(base, state + i));
          REXLOG_INFO("[lobby-pictures] leader: {} in {:06X}, state from +64:{}", it->first, it->second, state_floats);
        }
      }
    }
    // Where the text itself is (the box can be much wider): its width is estimated
    // from the font, as the layout doesn't keep it.
    const int align = int(info.field_flags & 3);  // 0 left, 1 right, 2 centre
    const float box_l = tx + info.left * sx, box_r = tx + info.right * sx;
    const float est = std::min(box_r - box_l, float(info.text.size()) * info.font * 0.55f * sx);
    float text_l = align == 1 ? box_r - est : align == 2 ? (box_l + box_r - est) / 2 : box_l;
    // The letters: from the line's top (the box's top plus its 2-unit gutter) down
    // about a font size; their middle is where a picture centres.
    const float y0 = ty + (info.top + 2) * sy, y1 = y0 + info.font * sy;
    Drawn drawn;
    drawn.frame = g_frame.load(std::memory_order_relaxed);
    drawn.seq = ++g_seq;
    drawn.name = name ? *name : std::string();
    drawn.layout = ctx.r3.u32;
    if (name && alpha > 0.05f && box_r > 0 && box_l < 1280 && y1 > 0 && y0 < 720) {
      Label label;
      label.name = *name;
      label.alpha = alpha;
      label.size = info.font * kSizeOfFont * sy;
      // A verified player's badge sits between the picture and the name (exact there,
      // where the end of the name is only estimated): [picture] [badge] name, or
      // name [badge] [picture] when right-aligned.
      label.verified = g_verified.count(*name) && !InMatch();
      if (label.verified) {
        label.badge_size = label.size * kBadgeOfSize;
        static const bool log = std::getenv("NHL_LOBBY_PICTURES_LOG") != nullptr;
        static std::unordered_set<std::string> logged;  // under g_mutex
        if (log && logged.insert(*name).second)
          REXLOG_INFO("[lobby-pictures] verified badge: {} (align {})", *name, align);
      }
      const float picture_step = label.size * (1 + kGapOfSize);
      const float badge_step = label.verified ? label.badge_size * (1 + kGapOfSize) : 0.0f;
      shift = picture_step + badge_step;
      if (align == 1) {  // picture after the name, which moves left
        shift = -shift;
        label.x = box_r - label.size;
        label.badge_x = box_r - picture_step - label.badge_size;
      } else if (align == 2) {  // the name moves right by half, picture before it
        shift /= 2;
        label.x = text_l - std::fabs(shift);
        label.badge_x = label.x + picture_step;
      } else {
        label.x = text_l;
        label.badge_x = label.x + picture_step;
      }
      text_l += shift;
      label.y = y0 + info.font * kMiddleOfFont * sy;
      const std::string& url = g_players[*name];
      if (auto pic = g_pictures.find(url); !url.empty() && pic != g_pictures.end()) {
        pic->second.used = Clock::now();
        label.picture = pic->second.picture;
      } else {
        Ask(url);
      }
      const std::string key = *name + "@" + std::to_string(int(label.x)) + "," + std::to_string(int(label.y));
      Seen& seen = g_seen[key];
      seen.label = std::move(label);
      seen.at = Clock::now();
      seen.frame = drawn.frame;
      seen.seq = drawn.seq;
      seen.x0 = std::min(seen.label.x, text_l);
      seen.x1 = std::max(seen.label.x + seen.label.size, text_l + est);
      seen.y0 = y0;
      seen.y1 = y1;
    }
    // Every visible label, for telling which names something drawn later covers.
    if (alpha > 0.05f && sane) {
      drawn.x0 = text_l;
      drawn.x1 = text_l + est;
      drawn.y0 = y0;
      drawn.y1 = y1;
      g_drawn[g_drawn_next] = std::move(drawn);
      g_drawn_next = (g_drawn_next + 1) % g_drawn.size();
    }
  }
  const auto draw = [&] {
    if (leader) DrawLeader(ctx, base, *leader, font);
    else __imp__sub_825AF628(ctx, base);
  };
  if (shift == 0) {
    draw();
    return;
  }
  {  // A card's gamertag moved for its picture: the card's copy of it moves too.
    std::lock_guard lock(g_mutex);
    if (ctx.r3.u32 == g_last_card_layout) {
      if (auto c = g_cards.find(g_last_card_key); c != g_cards.end() && c->second.layout == ctx.r3.u32 &&
                                                   !c->second.card.texts.empty()) {
        CardText& name = c->second.card.texts.front();
        if (name.x0 == c->second.gx) {  // once per draw
          name.x0 += shift;
          name.x1 += shift;
        }
      }
    }
  }
  const uint32_t at = state + 48, original = REX_LOAD_U32(at);
  float moved;
  std::memcpy(&moved, &original, 4);
  moved += shift;
  uint32_t bits;
  std::memcpy(&bits, &moved, 4);
  REX_STORE_U32(at, bits);
  draw();
  REX_STORE_U32(at, original);
}
