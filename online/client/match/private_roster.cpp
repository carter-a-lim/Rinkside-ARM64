// Private matches use the invite's normal 60-byte XSESSION_INFO followed by a
// RosterFile manifest. The tunnel carries only reservation control messages.
// Only a confirmed reservation may pull file chunks, over the direct socket.
#include "online/client/network/transport_internal.h"
#include "online/client/network/direct_path.h"
#include "online/client/network/roster_transfer.h"
#include "online/client/match/private_roster.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <utility>
#include <fmt/format.h>
#include <rex/logging.h>
#ifdef __APPLE__
#include <rex/string/text.h>
#else
#include <rex/string/utf8.h>
#endif

namespace nhl::online::custom {
namespace {
using namespace transfer;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Path = std::filesystem::path;
constexpr uint32_t kMagic = 0x31525352; // RSR1
constexpr size_t kSession = 60;
constexpr uint8_t kAccept = 1, kReserved = 2, kCancel = 3, kSaving = 4;

struct OfferState {
  uint64_t friend_id = 0;
  uint32_t ip = 0;
  Time until{}, last_reply{}, last_save{};
  bool confirmed = false;
};
struct Lobby {
  uint64_t game = 0;
  bool host = false, waiting = false, choose = false;
  std::string version, requested;
  Name label{};
  Path selected;
  Bytes file;
  Digest digest{};
  std::map<uint64_t, OfferState> offers;
  std::deque<std::string> commands;
};
struct SettingsMenu {
  int mode = 0, index = 0;
  std::vector<Path> paths;
  std::vector<std::string> names;
} menu;
enum class Save { Skip, Opening, List, Returning };
struct Guest {
  Save save = Save::Skip;
  std::string label;
  uint64_t game = 0, tag = 0;
  uint32_t ip = 0, size = 0;
  Digest digest{};
  std::string version;
  Bytes info, file;
  Time until{}, next{};
  bool reserved = false, joining = false, checked = false;
  std::optional<Download> download;
};

std::mutex mutex;
Lobby lobby;
Guest guest;
std::atomic<bool> blocked{false}, work{false}, private_team{false};
std::string notice;
Time notice_until{};
bool restore = false, pick = false;
uint64_t installed = 0;
std::string installed_version;

void Notice(const std::string& s) {
  notice = s;
  notice_until = Clock::now() + 6s;
  REXLOG_INFO("[private-roster] {}", s);
}

void SendSignal(uint32_t ip, uint64_t tag, uint8_t type) {
  Bytes b;
  Put(b, ip); Put(b, kPort); Put(b, kPort); Put(b, tag); Put(b, type);
  detail::TunnelSend(4, b.data(), b.size());
}

void Abort(const char* reason) {
  if (guest.tag) SendSignal(guest.ip, guest.tag, kCancel);
  guest = {};
  restore = installed && installed != lobby.game;
  Notice(reason);
}

std::string DisplayName(const Name& name) {
  std::u16string text;
  for (char16_t c : name) {
    if (!c) break;
    if (c >= 32 && !(c >= 0xD800 && c <= 0xDFFF)) text.push_back(c);
  }
  if (text.empty()) return "Custom roster";
#ifdef __APPLE__
  return rex::string::ToUTF8(text);
#else
  return rex::string::to_utf8(text);
#endif
}

Name Label(const Path& path) {
  const auto slot = path.filename();
  const auto header = path.parent_path().parent_path().parent_path() / "Headers" / "00000001" /
                      Path(slot).concat(".header");
  std::ifstream f(header, std::ios::binary);
  std::array<unsigned char, 264> bytes{};
  if (f.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
    std::u16string name;
    for (size_t i = 8; i < bytes.size() && (bytes[i] || bytes[i + 1]); i += 2)
      name.push_back(char16_t(bytes[i] << 8 | bytes[i + 1]));
    if (name.starts_with(u"ROSTER1")) name.erase(0, 7);
    if (!name.empty()) {
      Name result{};
      name.copy(result.data(), result.size());
      return result;
    }
  }
  Name result{};
  const auto filename = slot.u16string();
  filename.copy(result.data(), result.size(), filename.starts_with(u"ROSTER ") ? 7 : 0);
  return result;
}

void Select(PPCContext& ctx, uint8_t* base) {
  pick = false;
  if (!lobby.choose || lobby.waiting || !lobby.requested.empty()) return;
  lobby.offers.clear();
  lobby.file.clear();
  if (!lobby.selected.empty()) {
    auto b = Read(lobby.selected);
    auto d = Hash(b);
    auto version = d ? Apply(ctx, base, b) : "";
    if (!version.empty()) {
      installed = lobby.game;
      installed_version = version;
      lobby.file = std::move(b);
      lobby.label = Label(lobby.selected);
      lobby.digest = *d;
      lobby.requested = version;
      lobby.commands.push_back("set " + version);
      return;
    }
    lobby.selected.clear();
    Notice("Incompatible roster save. Using live roster.");
  }
  Live(ctx, base);
  installed = 0;
  lobby.requested = "-";
  lobby.commands.push_back("off");
}
}  // namespace

void Session(uint64_t game, int mode, const Attribute& attr) {
  std::lock_guard lock(mutex);
  if (lobby.game != game) {
    lobby = {};
    lobby.game = game;
    pick = false;
    if (game && (mode == 1 || mode == 3)) {
      if (mode == menu.mode && menu.index && !guest.tag) lobby.selected = menu.paths[menu.index - 1];
      lobby.commands.push_back("board");
    }
    menu = {};
    if (guest.tag && game && (game != guest.game || !guest.joining)) Abort("Roster invitation expired.");
    if (installed && installed != game) restore = true;
    work = true;
  }
  if (!game || (mode != 1 && mode != 3)) {
    blocked = private_team = false;
    return;
  }
  const auto role = attr("RSHost");
  lobby.host = role == "choose" || role == "locked";
  lobby.choose = role == "choose";
  if (lobby.choose && !lobby.selected.empty() && lobby.file.empty() && lobby.requested.empty()) pick = work = true;
  lobby.version = attr("RSRoster");
  lobby.waiting = int(std::atoi(attr("RSLoad").c_str())) > 0;
  if (!lobby.requested.empty() && (lobby.version == lobby.requested ||
      (lobby.requested == "-" && lobby.version.empty()))) lobby.requested.clear();
  if (!lobby.choose && !lobby.requested.empty()) {
    lobby.requested.clear();
    lobby.file.clear();
    restore = true;
    work = true;
    Notice("Roster selection closed. Recreate the session to choose a roster.");
  }
  const auto now = Clock::now();
  bool pending = false;
  for (auto it = lobby.offers.begin(); it != lobby.offers.end();) {
    auto& [tag, o] = *it;
    if (now >= o.until) {
      it = lobby.offers.erase(it);
      continue;
    }
    if (o.ip && !o.confirmed) {
      o.confirmed = attr(fmt::format("RH{:x}", o.friend_id).c_str()) == std::to_string(tag);
      if (o.confirmed) { o.until = now + 80s; SendSignal(o.ip, tag, kReserved); }
      else pending = true;
    }
    ++it;
  }
  private_team = mode == 3 && (!lobby.version.empty() || !lobby.requested.empty());
  const bool wait = lobby.waiting || pending || pick || !lobby.requested.empty();
  if (blocked.exchange(wait) != wait && lobby.host)
    REXLOG_INFO("[private-roster] lobby start {}", wait ? "blocked" : "released");
}

std::string Command() {
  std::lock_guard lock(mutex);
  if (lobby.commands.empty()) return {};
  auto cmd = std::move(lobby.commands.front());
  lobby.commands.pop_front();
  return cmd;
}

bool BlockStart() { return blocked.load() && LeftStickInvites(); }
bool BlockPublic() { return private_team.load() && LeftStickInvites(); }

std::string Status() {
  std::lock_guard lock(mutex);
  if (guest.tag) {
    if (guest.save == Save::List) return "Save a copy if you like. Back out of this list to join.";
    if (guest.save == Save::Opening) return "Opening Save Rosters...";
    if (guest.save == Save::Returning) return "Joining the lobby...";
    if (guest.joining) return "Loading custom roster...";
    if (guest.download) return fmt::format("Downloading roster from host   {}%",
        100 * guest.download->count / guest.download->received.size());
    return "Waiting for the host's roster...";
  }
  if (Clock::now() < notice_until) return notice;
  if (!lobby.requested.empty()) return "Updating lobby roster...";
  if (blocked) return "Waiting for roster sync before starting...";
  return {};
}

void Settings(int mode, bool reset) {
  std::lock_guard lock(mutex);
  if (reset || menu.mode != mode) menu = {};
  if (!mode || lobby.game || menu.mode) return;
  menu.mode = mode;
  menu.paths = roster_upgrade::RosterSaves();
  std::sort(menu.paths.rbegin(), menu.paths.rend());
  for (const auto& path : menu.paths) menu.names.push_back(DisplayName(Label(path)));
  REXLOG_INFO("[private-roster] creation settings mode {}, {} saves", mode, menu.paths.size());
}

int OptionCount(int mode) {
  std::lock_guard lock(mutex);
  return menu.mode == mode ? int(menu.paths.size()) + 1 : 0;
}

std::string Option(int index) {
  std::lock_guard lock(mutex);
  if (index <= 0 || size_t(index) > menu.names.size()) return menu.names.empty() ? "Off (no saves)" : "Off";
  return menu.names[index - 1];
}

int Selection() {
  std::lock_guard lock(mutex);
  return menu.index;
}

void SelectOption(int index) {
  std::lock_guard lock(mutex);
  if (index < 0 || size_t(index) > menu.paths.size()) return;
  menu.index = index;
  REXLOG_INFO("[private-roster] creation setting selected slot {}", index);
}

bool Offer(uint64_t friend_id, Bytes& info) {
  std::lock_guard lock(mutex);
  if (pick || !lobby.requested.empty() || (!lobby.selected.empty() && lobby.file.empty())) return false;
  if (lobby.version.empty()) return true;
  if (!lobby.host || lobby.file.empty() || info.size() != kSession || installed != lobby.game ||
      lobby.version != installed_version || lobby.offers.size() >= 32) return false;
  std::random_device rd;
  uint64_t tag = 0x5252000000000000ull | (uint64_t(rd() & 65535) << 32) | rd();
  lobby.offers[tag] = {friend_id, 0, Clock::now() + 3min};
  Put(info, kMagic); Put(info, tag); Put(info, LocalAddr()); Put(info, uint32_t(lobby.file.size()));
  Put(info, lobby.game); Put(info, lobby.digest);
  info.insert(info.end(), lobby.version.begin(), lobby.version.end());
  return true;
}

bool IsCustom(const Bytes& info) { return Get<uint32_t>(info, kSession) == kMagic; }

void Accept(const Bytes& info) {
  std::lock_guard lock(mutex);
  if (lobby.game || guest.tag || info.size() <= 120 || info.size() > 183) {
    Notice("Return to the main menu to join a custom roster game.");
    return;
  }
  Guest g;
  g.tag = Get<uint64_t>(info, 64);
  g.ip = Get<uint32_t>(info, 72);
  g.size = Get<uint32_t>(info, 76);
  g.game = Get<uint64_t>(info, 80);
  g.digest = Get<Digest>(info, 88);
  g.version.assign(info.begin() + 120, info.end());
  if (g.tag >> 48 != 0x5252 || !g.game || !g.ip || g.size < 48 || g.size > kLimit) return;
  g.info.assign(info.begin(), info.begin() + kSession);
  g.until = Clock::now() + 12s;
  guest = std::move(g);
  work = true;
}

void Signal(uint32_t ip, std::span<const uint8_t> b) {
  std::lock_guard lock(mutex);
  const auto tag = Get<uint64_t>(b, 0);
  const auto now = Clock::now();
  if (b.size() != 9 || !ip || !tag) return;
  if (b[8] == kReserved && guest.tag == tag && guest.ip == ip && !guest.reserved) {
    guest.reserved = true;
    guest.until = now + 75s;
    return;
  }
  auto it = lobby.offers.find(tag);
  if (it == lobby.offers.end() || it->second.until <= now) return;
  auto& o = it->second;
  if (o.ip && ip != o.ip) return;
  if (b[8] == kAccept && !pick) {
    if (!o.ip) {
      if (!LeftStickInvites()) return;
      o.ip = ip;
      o.until = now + 12s;
      lobby.commands.push_back(fmt::format("hold {} {}", o.friend_id, tag));
      blocked = true;
      REXLOG_INFO("[private-roster] lobby start blocked on invite acceptance");
    } else if (o.confirmed) SendSignal(ip, tag, kReserved);
  } else if (b[8] == kSaving && o.confirmed && now - o.last_save >= 5s) {
    o.last_save = now;
    o.until = now + 80s;
    lobby.commands.push_back(fmt::format("saving {} {}", o.friend_id, tag));
  } else if (b[8] == kCancel && o.ip) {
    lobby.commands.push_back(fmt::format("cancel {} {}", o.friend_id, tag));
    lobby.offers.erase(it);
  }
}

void Direct(uint32_t ip, std::span<const uint8_t> b) {
  std::lock_guard lock(mutex);
  const auto tag = Get<uint64_t>(b, 0);
  if (guest.download && ip == guest.ip) {
    if (guest.download->receive(b) && (guest.download->complete() || guest.download->first % 32 == 0))
      guest.next = {};
    return;
  }
  auto it = lobby.offers.find(tag);
  if (it == lobby.offers.end()) return;
  auto& o = it->second;
  const auto now = Clock::now();
  if (!o.confirmed || ip != o.ip || now >= o.until || now - o.last_reply < 5ms) return;
  o.last_reply = now;
  Reply(lobby.file, tag, b, [&](const Bytes& chunk) {
    direct::SendRoster(ip, chunk.data(), chunk.size());
  }, lobby.label);
}

bool Keep(const char* required) {
  std::lock_guard lock(mutex);
  if (!installed || restore) return false;
  if (required && *required && installed_version != required) return false;
  return installed == lobby.game;
}

void Checked(const char* required, bool matched) {
  std::lock_guard lock(mutex);
  if (guest.joining && installed == guest.game && guest.version == required) guest.checked = matched;
}

bool Saving() {
  std::lock_guard lock(mutex);
  return guest.save == Save::Opening || guest.save == Save::List || guest.save == Save::Returning;
}

bool OpenSaveList() {
  if (!work.load()) return false;
  std::lock_guard lock(mutex);
  if (guest.save != Save::Opening || lobby.game) return false;
  guest.save = Save::List;
  guest.next = {};
  REXLOG_INFO("[private-roster] opening native roster save list");
  return true;
}

std::string SuggestedName() {
  std::lock_guard lock(mutex);
  return guest.save == Save::List ? guest.label : "";
}

// Native saves re-export the database, which changes its bytes. While the
// downloaded roster is on the save screen, give the normal slot writer its
// original verified compressed section. The game owns the header and CRCs.
void CopySaveSection(uint8_t* output, uint32_t size) {
  std::lock_guard lock(mutex);
  if (guest.save != Save::List || guest.file.size() != size_t(size) + 0x2c) return;
  std::memcpy(output, guest.file.data() + 0x2c, size);
  REXLOG_INFO("[private-roster] saved original RosterFile section ({} bytes)", size);
}

void SaveListClosed() {
  std::lock_guard lock(mutex);
  if (guest.save != Save::List) return;
  guest.save = Save::Returning;
  guest.next = Clock::now() + 1s;
  REXLOG_INFO("[private-roster] leaving roster save list");
}

void Tick(PPCContext& ctx, uint8_t* base) {
  if (!work.load()) return;
  std::unique_lock lock(mutex);
  const auto now = Clock::now();
  if (restore) {
    if (installed) Live(ctx, base);
    installed = 0;
    restore = false;
  }
  // Wait for team selection so the ordinary live check at creation
  // finishes before the host switches to the requested save.
  if (pick && !LeftStickInvites()) return;
  if (pick) Select(ctx, base);
  if (!guest.tag) { work = false; return; }
  if (guest.save == Save::List) {
    if (now >= guest.next && now < guest.until) {
      SendSignal(guest.ip, guest.tag, kSaving);
      guest.next = now + 10s;
      guest.until = now + 75s;
    }
    return;
  }
  if (guest.save == Save::Opening && now >= guest.next) {
    Notice("Save menu unavailable. Joining without saving.");
    guest.save = Save::Returning;
  }
  if (guest.save == Save::Opening) return;
  if (guest.save == Save::Returning) {
    if (now < guest.next) return;
    Live(ctx, base);
    guest.save = Save::Skip;
  }
  if (now >= guest.until) {
    Abort("Roster sync timed out. Check your direct connection and retry.");
    return;
  }
  if (guest.joining) {
    if (lobby.game != guest.game || lobby.version != guest.version) return;
    if (!installed) {
      // The stock invite first checks the live roster, then joins Blaze, then
      // compares the lobby version. Install only between the last two steps.
      if (Apply(ctx, base, guest.file) != guest.version) {
        Live(ctx, base);
        Abort("Cannot load this roster. Leave the lobby and check game content.");
        return;
      }
      installed = guest.game;
      installed_version = guest.version;
    }
    if (guest.checked && LeftStickInvites()) {
      lobby.commands.push_back("ready " + guest.version);
      guest = {};
      Notice("Custom roster loaded.");
    }
    return;
  }
  if (now < guest.next) return;
  if (!guest.reserved) {
    SendSignal(guest.ip, guest.tag, kAccept);
    guest.next = now + 400ms;
    return;
  }
  if (!guest.download && guest.file.empty()) {
    auto local = LocalCopy(roster_upgrade::RosterSaves(), guest.digest);
    if (local.empty()) {
      guest.download.emplace(guest.tag, guest.size);
    } else {
      guest.file = std::move(local);
      REXLOG_INFO("[private-roster] matching local RosterFile, no download");
    }
  }
  if (guest.download && !guest.download->complete()) {
    auto request = guest.download->request();
    direct::SendRoster(guest.ip, request.data(), request.size());
    guest.next = now + 150ms;
    return;
  }
  if (guest.download) {
    guest.label = DisplayName(guest.download->name);
    guest.file = std::move(guest.download->file);
    guest.download.reset();
    if (!Valid(guest.file, guest.digest)) {
      Abort("Roster verification failed. Request a new invite.");
      return;
    }
    REXLOG_INFO("[private-roster] verified {} bytes direct from host", guest.file.size());
    // The stock save list serializes the current in-memory roster. Validate
    // it first, then restore the live base before the normal invite checks.
    if (Apply(ctx, base, guest.file) != guest.version) {
      Live(ctx, base);
      Abort("Cannot load this roster. Check game content.");
      return;
    }
    guest.save = Save::Opening;
    guest.next = Clock::now() + 4s;
    return;
  }
  guest.joining = true;
  guest.until = now + 45s;
  const auto tag = guest.tag;
  auto info = guest.info;
  lock.unlock();
  JoinedInvite(tag, info);
}
}  // namespace nhl::online::custom
