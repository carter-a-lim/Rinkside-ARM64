#include "online/client/network/live_imports.h"
#include "online/client/match/private_roster.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <random>
#include <unordered_map>
#ifdef __APPLE__
#include <xam/enumerator_object.h>
#include <rex/kernel/object/notification_broadcaster.h>
#include "shared/app/macos/network_workers.h"
#else
#include <rex/system/xenumerator.h>
#endif
#include "shared/performance/frame_pacing.h"
#include "online/client/match/attention.h"
#include "online/client/match/session_state.h"

using nhl::online::detail::Cfg;

using nhl::guest::LoadBE32;
using nhl::guest::LoadBE64;
using nhl::guest::StoreBE16;
using nhl::guest::StoreBE32;
using nhl::guest::StoreBE64;

namespace nhl::online::detail {
// The last screen opened is an online game-setup one (OnAssetOpen): the left
// stick's invite list is for those screens only (LeftStickInvites).
std::atomic<bool> g_in_inviteable_game_setup{false};

// Case-insensitive, either slash.
bool PathContains(std::string_view path, std::string_view needle) {
  if (needle.size() > path.size()) return false;
  for (size_t i = 0; i <= path.size() - needle.size(); ++i) {
    size_t j = 0;
    for (; j < needle.size(); ++j) {
      char a = path[i + j], b = needle[j];
      if (a == '/') a = '\\';
      if (b == '/') b = '\\';
      if (a >= 'A' && a <= 'Z') a = char(a + ('a' - 'A'));
      if (b >= 'A' && b <= 'Z') b = char(b + ('a' - 'A'));
      if (a != b) break;
    }
    if (j == needle.size()) return true;
  }
  return false;
}

// --- Friends and invites -------------------------------------------------------
// Live's friends list and game invites, served by the match server through the
// game tunnel (online/matchserver, Tunnel: kinds 5-9), which knows the account
// behind each XUID and who is in the game right now.
//
// XFriendsCreateEnumerator is XMsgInProcessCall(XLIVEBASE 0xFC, 0x58020, work
// buffer, args); the SDK fails it, so the game said "your friends list is
// empty". The args block (the game's XOnline marshaller, sub_830D7330) holds
// 16-byte entries {u32 kind, pad, u64 value} whose values are the addresses of
// user index, starting index, count, then pcbBuffer and phEnum themselves.
// Items are XONLINE_FRIEND, 0xC4 bytes (the game sizes its buffer 100 * 196).
constexpr uint32_t kXLiveBase = 0xFC;
constexpr uint32_t kFriendsEnumerate = 0x58020;
constexpr size_t kFriendSize = 0xC4;
constexpr uint32_t kTitleId = 0x454109EC;
constexpr uint32_t kFriendOnline = 0x1, kFriendPlaying = 0x2, kFriendJoinable = 0x10;
constexpr uint32_t kNotifyInviteAccepted = 0x02000002;  // XN_LIVE_INVITE_ACCEPTED
constexpr size_t kSessionInfoSize = 60;                 // XSESSION_INFO

struct Friend {
  uint64_t xuid = 0;
  std::string name;  // also the gamertag
  bool online = false;
};

struct Invite {
  uint32_t id = 0;
  uint64_t from = 0;
  std::string name;
  std::vector<uint8_t> info;  // the inviter's XSESSION_INFO
  std::string what;           // "a Team Play lobby" (the server: the inviter's mode), or ""
  // A GM Connected invite (tunnel kind 15, the inviter's Invite Friends message): nothing to
  // join from here; the league is joined from GM Connected > Search Leagues.
  bool league = false;
};

std::mutex g_live_mutex;
std::condition_variable g_live_cv;
std::vector<Friend> g_friends;            // the last list the server sent
uint32_t g_friends_nonce = 0;             // ... in answer to this request
std::deque<Invite> g_invites;             // received, waiting for an answer
std::optional<Invite> g_accepted;         // for XInviteGetAcceptedInfo
std::unordered_map<uint64_t, uint32_t> g_last_invite_id;  // sender -> the id of its last invite
std::unordered_map<uint32_t, uint8_t> g_invite_acks;
std::unordered_map<uint32_t, std::vector<uint8_t>> g_sessions;  // guest session -> XSESSION_INFO
uint32_t g_presence_session = 0;

// Friend games (nhl::online::InFriendGame).
constexpr auto kFriendInviteWindow = std::chrono::minutes(3);
std::atomic<bool> g_in_game{false}, g_friend_game{false};
std::atomic<bool> g_flash_on_setup{false};
std::optional<std::chrono::steady_clock::time_point> g_friend_invite_at;  // under g_live_mutex

// An invite was sent or accepted: the game this console is in is with a friend,
// or else the next one it joins.
void MarkFriendGame() {
  std::lock_guard lock(g_live_mutex);
  if (g_in_game.load()) {
    if (!g_friend_game.exchange(true)) REXLOG_INFO("[online] playing a friend");
  } else {
    g_friend_invite_at = std::chrono::steady_clock::now();
  }
}

// Same derivation as profile.cpp's signed-in XUID (and the server's xuid_for).
uint64_t XuidForName(std::string name) {
  name.resize(std::min<size_t>(name.size(), 15));
  uint32_t h = 2166136261u;
  for (char ch : name) h = (h ^ uint8_t(std::tolower(uint8_t(ch)))) * 16777619u;
  return 0x0009000000000000ull | h;
}

// A game or league invite arrived (under g_live_mutex). The sender repeats one until the server
// acks it: each shows once. Only a sender's newest invite waits for an answer, and at most
// kMaxInvites in all: new ids from one sender can't stack prompts that hold the menus' pad.
constexpr size_t kMaxInvites = 8;
void QueueInvite(Invite inv) {
  const auto [last, first] = g_last_invite_id.try_emplace(inv.from, inv.id);
  if (!first && last->second == inv.id) return;
  last->second = inv.id;
  REXLOG_INFO("[online] {} invited you{}{}", inv.name, inv.what.empty() ? "" : " to ", inv.what);
  const auto same = std::find_if(g_invites.begin(), g_invites.end(),
                                 [&](const Invite& o) { return o.from == inv.from && o.league == inv.league; });
  if (same != g_invites.end())
    *same = std::move(inv);
  else if (g_invites.size() < kMaxInvites)
    g_invites.push_back(std::move(inv));
}

// Tunnel kinds 6, 8, 9 and 15 (TunnelReceive hands them here).
void OnTunnelLive(const char* p, int n) {
  const uint8_t kind = uint8_t(p[4]);
  std::lock_guard lock(g_live_mutex);
  if (kind == 6 && n >= 13) {
    std::vector<Friend> list;
    const int count = uint8_t(p[12]);
    for (int i = 0; i < count && 13 + (i + 1) * 25 <= n; ++i) {
      const char* e = p + 13 + i * 25;
      Friend f;
      std::memcpy(&f.xuid, e, 8);
      f.online = (e[8] & 1) != 0;
      f.name.assign(e + 9, strnlen(e + 9, 16));
      list.push_back(std::move(f));
    }
    g_friends = std::move(list);
    std::memcpy(&g_friends_nonce, p + 8, 4);
  } else if (kind == 8 && n >= 37) {
    Invite inv;
    std::memcpy(&inv.id, p + 8, 4);
    std::memcpy(&inv.from, p + 12, 8);
    inv.name.assign(p + 20, strnlen(p + 20, 16));
    const int len = std::min(uint8_t(p[36]), uint8_t(n - 37));
    inv.info.assign(p + 37, p + 37 + len);
    // Then what it's to (servers before that send nothing more).
    if (const int at = 37 + len; at < n) {
      const int what = std::min(uint8_t(p[at]), uint8_t(n - at - 1));
      for (int i = 0; i < what; ++i) {
        const char ch = p[at + 1 + i];
        if (ch >= 32 && ch < 127) inv.what += ch;
      }
    }
    if (custom::IsCustom(inv.info)) inv.what = "a custom roster game (direct download)";
    QueueInvite(std::move(inv));
  } else if (kind == 9 && n >= 13) {
    uint32_t id;
    std::memcpy(&id, p + 8, 4);
    // Acks of invites and messages this game sent; their senders wait 3.5 s at most.
    if (g_invite_acks.size() >= 256) g_invite_acks.clear();
    g_invite_acks[id] = uint8_t(p[12]);
  } else if (kind == 15 && n >= 38) {
    // A message from a friend or league mate: GM Connected's Invite Friends.
    Invite inv;
    inv.league = true;
    std::memcpy(&inv.id, p + 8, 4);
    std::memcpy(&inv.from, p + 12, 8);
    inv.name.assign(p + 20, strnlen(p + 20, 16));
    uint16_t len;
    std::memcpy(&len, p + 36, 2);
    len = uint16_t(std::min<int>(len, n - 38));
    std::string league;
    if (const int at = 38 + len; at < n) {
      const int m = std::min(uint8_t(p[at]), uint8_t(n - at - 1));
      league.assign(p + at + 1, p + at + 1 + m);
    }
    inv.what = league.empty() ? "their GM Connected league" : "their GM Connected league " + league;
    QueueInvite(std::move(inv));
  }
  g_live_cv.notify_all();
}

// Dev/test override: NHL_ONLINE_FRIENDS=Name1,Name2 (all shown online).
std::vector<Friend> FriendList() {
  StartTunnelReceiver();  // invites arrive through it, whichever list is shown
  if (const char* env = std::getenv("NHL_ONLINE_FRIENDS"); env && *env) {
    std::vector<Friend> out;
    std::string list = env;
    for (size_t at = 0; at < list.size();) {
      size_t comma = list.find(',', at);
      if (comma == std::string::npos) comma = list.size();
      if (comma > at) out.push_back({XuidForName(list.substr(at, comma - at)), list.substr(at, comma - at), true});
      at = comma + 1;
    }
    return out;
  }
  if (!Tunneled()) return {};
  const uint32_t nonce = std::random_device{}() | 1;
  TunnelSend(5, &nonce, 4);
  std::unique_lock lock(g_live_mutex);
  if (!g_live_cv.wait_for(lock, std::chrono::milliseconds(1500), [&] { return g_friends_nonce == nonce; }))
    REXLOG_WARN("[online] the server did not send the friends list; showing the last one");
  return g_friends;
}

void WriteFriend(uint8_t* item, const Friend& f) {
  std::memset(item, 0, kFriendSize);
  StoreBE64(item + 0x00, f.xuid);
  std::memcpy(item + 0x08, f.name.data(), std::min<size_t>(f.name.size(), 15));
  StoreBE32(item + 0x18, f.online ? kFriendOnline | kFriendPlaying | kFriendJoinable : 0);
  StoreBE32(item + 0x24, f.online ? kTitleId : 0);
  static const char presence[] = "Playing RinkSide";
  if (f.online) {
    StoreBE32(item + 0x40, uint32_t(sizeof(presence)));
    for (size_t i = 0; i < sizeof(presence); ++i) StoreBE16(item + 0x44 + i * 2, uint8_t(presence[i]));
  }
}

uint32_t ArgAddress(uint8_t* base, uint32_t args, int index) {
  return uint32_t(LoadBE64(base + args + index * 16 + 8));
}

NHL_SERVICE_HOOK(__imp__XMsgInProcessCall) {
  NHL_SDK(XMsgInProcessCall);
  const uint32_t a[6] = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32};
  if (!Cfg().enabled || a[0] != kXLiveBase || a[1] != kFriendsEnumerate || !a[3]) {
    CallSdk();
    if (Cfg().trace >= (a[0] == kXLiveBase ? 1 : 2)) TraceCall("XMsgInProcessCall", a, ctx.r3.u32);
    return;
  }
  const uint32_t args = a[3];
  const uint32_t user = LoadBE32(base + ArgAddress(base, args, 0));
  const uint32_t start = LoadBE32(base + ArgAddress(base, args, 1));
  const uint32_t count = LoadBE32(base + ArgAddress(base, args, 2));
  const uint32_t size_out = ArgAddress(base, args, 3), handle_out = ArgAddress(base, args, 4);
  // This is the guest's thread: once a list has come, show it and ask for a fresh one for next
  // time instead of waiting for the server (FriendList); only the first call waits.
  std::vector<Friend> friends;
  bool cached = false;
  {
    std::lock_guard lock(g_live_mutex);
    if (g_friends_nonce) {
      friends = g_friends;
      cached = true;
    }
  }
  if (cached) {
    const uint32_t nonce = std::random_device{}() | 1;
    TunnelSend(5, &nonce, 4);
  } else {
    friends = FriendList();
  }
#ifdef __APPLE__
  const auto batch = std::clamp(count, 1u, 100u);
  rex::xam::StaticItemList list(batch, kFriendSize);
  for (size_t i = start; i < friends.size() && i - start < std::min(count, batch); ++i)
    WriteFriend(list.Append(), friends[i]);
  const size_t items = list.GetItemCount();
  rex::xam::EnumeratorObject enumerator(batch, kFriendSize,
      [list = std::move(list)](uint32_t, uint8_t* data, uint32_t* written) mutable {
        return list.Write(data, written);
      });
  uint32_t handle = 0;
  const auto status = rex::xam::CreateEnumerator(&handle, {user, kXLiveBase, kFriendsEnumerate, 0, 0},
                                                  std::move(enumerator));
  if (status) {
    ctx.r3.u64 = status;
    return;
  }
  if (size_out) StoreBE32(base + size_out, uint32_t(std::min(count, batch) * kFriendSize));
  if (handle_out) StoreBE32(base + handle_out, handle);
#else
  using namespace rex::system;
  auto e = make_object<XStaticUntypedEnumerator>(REX_KERNEL_STATE(), count ? count : 1, kFriendSize);
  const rex::X_STATUS st = e->Initialize(user, kXLiveBase, kFriendsEnumerate, 0, 0, 0, nullptr);
  if (XFAILED(st)) {
    ctx.r3.u64 = st;
    return;
  }
  for (size_t i = start; i < friends.size() && i - start < count; ++i) WriteFriend(e->AppendItem(), friends[i]);
  if (size_out) StoreBE32(base + size_out, uint32_t(count * kFriendSize));
  if (handle_out) StoreBE32(base + handle_out, e->handle());
  const size_t items = e->item_count();
#endif
  if (Cfg().trace)
    REXLOG_INFO("[online] XFriendsCreateEnumerator(user {}, start {}, count {}) -> {} friends", user, start,
                count, items);
  ctx.r3.u64 = 0;
}

// XSessionCreate / XSessionDelete (XGI 0xFB, 0xB0010 / 0xB0011): the SDK
// creates nothing, so a hosted session has no XSESSION_INFO. A host's gets one
// here (a new online-peer XNKID, this console's XNADDR, a key), which is what
// an invite to it carries.
constexpr uint32_t kSessionCreate = 0xB0010, kSessionDelete = 0xB0011;
constexpr uint32_t kSessionHost = 0x1, kSessionPresence = 0x2;

void OnSessionRequest(uint8_t* base, uint32_t msg, uint32_t buffer) {
  if ((msg != kSessionCreate && msg != kSessionDelete) || !buffer) return;
  const uint32_t session = LoadBE32(base + buffer);
  std::lock_guard lock(g_live_mutex);
  if (msg == kSessionDelete) {
    g_sessions.erase(session);
    if (g_presence_session == session) g_presence_session = 0;
    return;
  }
  const uint32_t flags = LoadBE32(base + buffer + 4), info = LoadBE32(base + buffer + 20);
  const uint32_t nonce = LoadBE32(base + buffer + 24);
  if (flags & kSessionHost) ResetPeer(false);  // hosting: the joiner is learned as it speaks
  if (!info) return;
  uint8_t* x = base + info;
  static const uint8_t zero[8] = {};
  if ((flags & kSessionHost) && std::memcmp(x, zero, 8) == 0) {
    std::random_device rd;
    for (int i = 0; i < 8; ++i) x[i] = uint8_t(rd());
    x[0] = uint8_t((x[0] & 0x1F) | 0x80);  // XNET_XNKID_ONLINE_PEER
    FillXnAddr(x + 8);
    for (int i = 44; i < 60; ++i) x[i] = uint8_t(rd());
    if (nonce) StoreBE64(base + nonce, (uint64_t(rd()) << 32) | rd());
  }
  g_sessions[session].assign(x, x + kSessionInfoSize);
  if ((flags & kSessionPresence) || !g_presence_session) g_presence_session = session;
  if (Cfg().trace)
    REXLOG_INFO("[online] XSessionCreate(flags {:X}) session {:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}{:02X}",
                flags, x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7]);
}

// The invite picker (XamShowFriendsUI below): its list and each friend's invite
// (nhl::online::InviteFriend::invite), under g_live_mutex.
std::atomic<bool> g_picker_open{false};
bool g_picker_loaded = false;
std::vector<Friend> g_picker_friends;
struct PickerInvite {
  int state = 0;
  uint32_t id = 0;  // the invite it shows (an older one's answer is not this one's)
};
std::unordered_map<uint64_t, PickerInvite> g_picker_invites;

// The picker's invite to a friend has an answer.
void SetPickerInvite(uint64_t to, uint32_t id, int state) {
  if (auto it = g_picker_invites.find(to); it != g_picker_invites.end() && it->second.id == id)
    it->second.state = state;
}

// Sends a friend an invite to this console's presence session through the server.
template <typename Task>
void InviteWorker(Task task) {
#ifdef __APPLE__
  StartWorker(std::move(task));
#else
  std::thread(std::move(task)).detach();
#endif
}

void SendInvite(uint64_t to, uint32_t id = std::random_device{}()) {
  std::vector<uint8_t> info(kSessionInfoSize, 0);
  {
    std::lock_guard lock(g_live_mutex);
    if (auto it = g_sessions.find(g_presence_session); it != g_sessions.end()) info = it->second;
  }
  if (!custom::Offer(to, info)) {
    std::lock_guard lock(g_live_mutex);
    SetPickerInvite(to, id, 4);
    return;
  }
  std::vector<char> body(13 + info.size());
  std::memcpy(body.data(), &id, 4);
  std::memcpy(body.data() + 4, &to, 8);
  body[12] = char(info.size());
  std::memcpy(body.data() + 13, info.data(), info.size());
  // Datagrams can be lost: repeat until the server answers.
  InviteWorker([id, to, body = std::move(body)] {
    for (int attempt = 0; attempt < 5; ++attempt) {
      TunnelSend(7, body.data(), body.size());
      std::unique_lock lock(g_live_mutex);
      if (g_live_cv.wait_for(lock, std::chrono::milliseconds(700), [&] { return g_invite_acks.count(id) != 0; })) {
        static const char* const kStatus[] = {"delivered", "not in the game", "not a friend"};
        const uint8_t status = g_invite_acks[id];
        REXLOG_INFO("[online] invite to {:016X}: {}", to, status < 3 ? kStatus[status] : "refused");
        SetPickerInvite(to, id, status == 0 ? 2 : 3);
        return;
      }
    }
    REXLOG_WARN("[online] invite to {:016X}: no answer from the server", to);
    std::lock_guard lock(g_live_mutex);
    SetPickerInvite(to, id, 4);
  });
}

// Sends a friend a message through the server (tunnel kind 14), as the Guide's message
// composer would: GM Connected's Invite Friends ("join my league ...").
void SendMessageTo(uint64_t to, std::string text, uint32_t id = std::random_device{}()) {
  if (text.size() > 1000) text.resize(1000);
  std::vector<char> body(14 + text.size());
  std::memcpy(body.data(), &id, 4);
  std::memcpy(body.data() + 4, &to, 8);
  const uint16_t len = uint16_t(text.size());
  std::memcpy(body.data() + 12, &len, 2);
  std::memcpy(body.data() + 14, text.data(), text.size());
  InviteWorker([id, to, body = std::move(body)] {
    for (int attempt = 0; attempt < 5; ++attempt) {
      TunnelSend(14, body.data(), body.size());
      std::unique_lock lock(g_live_mutex);
      if (g_live_cv.wait_for(lock, std::chrono::milliseconds(700), [&] { return g_invite_acks.count(id) != 0; })) {
        static const char* const kStatus[] = {"delivered", "kept (not in the game now)", "not a friend"};
        const uint8_t status = g_invite_acks[id];
        REXLOG_INFO("[online] message to {:016X}: {}", to, status < 3 ? kStatus[status] : "refused");
        return;
      }
    }
    REXLOG_WARN("[online] message to {:016X}: no answer from the server", to);
  });
}

// DWORD XamShowMessageComposeUI(user, const XUID* recipients, count, LPCWSTR text): the
// Guide's message composer (an SDK stub). GM Connected's Invite Friends sends the chosen
// friend "join my league" with it; the server delivers it (the friend's game shows it as a
// GM Connected invite) and lets the friend into the league.
NHL_SERVICE_HOOK(__imp__XamShowMessageComposeUI) {
  NHL_SDK(XamShowMessageComposeUI);
  const uint32_t count = ctx.r5.u32, xuids = ctx.r4.u32, wtext = ctx.r6.u32;
  if (Cfg().trace)
    REXLOG_INFO("[online] XamShowMessageComposeUI(user {}, recipients {:08X} x{}, text {:08X}, r7 {:08X}, r8 {:08X})",
                ctx.r3.u32, xuids, count, wtext, ctx.r7.u32, ctx.r8.u32);
  if (!Cfg().enabled || !Tunneled() || !xuids || !count || count > 100) {
    CallSdk();
    return;
  }
  StartTunnelReceiver();
  std::string text;
  for (uint32_t i = 0; wtext && i < 1000; ++i) {
    const uint16_t c = uint16_t(base[wtext + i * 2] << 8 | base[wtext + i * 2 + 1]);
    if (!c) break;
    if (c < 0x80) {
      text += char(c);
    } else if (c < 0x800) {
      text += char(0xC0 | (c >> 6));
      text += char(0x80 | (c & 0x3F));
    } else {
      text += char(0xE0 | (c >> 12));
      text += char(0x80 | ((c >> 6) & 0x3F));
      text += char(0x80 | (c & 0x3F));
    }
  }
  for (uint32_t i = 0; i < count; ++i) SendMessageTo(LoadBE64(base + xuids + i * 8), text);
  REXLOG_INFO("[online] message to {} player(s): {}", count, text);
  ctx.r3.u64 = 0;
}

// XInviteSend(user, count, const XUID* invitees, const WCHAR* text, XOVERLAPPED*):
// the game's wrapper marshals it for Live; the server delivers it instead (the
// game shows the invited player's answer through the session, not this call).
REX_EXTERN(__imp__sub_830D75F0);
extern "C" REX_FUNC(sub_830D75F0) {
  if (!Cfg().enabled || !Tunneled()) return __imp__sub_830D75F0(ctx, base);
  StartTunnelReceiver();
  const uint32_t count = ctx.r4.u32, xuids = ctx.r5.u32, overlapped = ctx.r7.u32;
  for (uint32_t i = 0; i < count && xuids; ++i) SendInvite(LoadBE64(base + xuids + i * 8));
  if (count) MarkFriendGame();
  if (Cfg().trace) REXLOG_INFO("[online] XInviteSend({} players)", count);
  if (overlapped) {
#ifdef __APPLE__
    CompleteRequest(overlapped, 0, 0, 0);
#else
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped, 0);
#endif
    ctx.r3.u64 = 997;  // ERROR_IO_PENDING, as the wrapper returns
  } else {
    ctx.r3.u64 = 0;
  }
}

// XInviteGetAcceptedInfo(user, XINVITE_INFO*): xuidInvitee @0, xuidInviter @8,
// dwTitleID @16, XSESSION_INFO hostInfo @20, fFromGameInvite @80.
REX_EXTERN(__imp__sub_830D74C0);
extern "C" REX_FUNC(sub_830D74C0) {
  std::optional<Invite> accepted;
  {
    std::lock_guard lock(g_live_mutex);
    accepted = g_accepted;
  }
  if (!Cfg().enabled || !accepted || !ctx.r4.u32) return __imp__sub_830D74C0(ctx, base);
  uint8_t* x = base + ctx.r4.u32;
  std::memset(x, 0, 84);
  StoreBE64(x + 0, XuidForName(nhl::online::ProfileIdName()));
  StoreBE64(x + 8, accepted->from);
  StoreBE32(x + 16, kTitleId);
  std::memcpy(x + 20, accepted->info.data(), std::min(accepted->info.size(), kSessionInfoSize));
  StoreBE32(x + 80, 1);
  if (Cfg().trace) REXLOG_INFO("[online] XInviteGetAcceptedInfo -> invite from {}", accepted->name);
  ctx.r3.u64 = 0;
}

// DWORD XamShowFriendsUI(user): Online Team Play's "Invite Friends" opens the
// Guide's friends list to invite from; the SDK has no Guide, so the overlay shows
// the friends instead (nhl::online::InvitePickerOpen) and invites the chosen ones
// to the presence session, as XInviteSend does. The game also calls it by itself
// about a second after any lobby is made; only a call within a second of the right
// stick reaching the game (NoteInviteButton) opens the list, any other does
// nothing, as before.
constexpr int64_t kInviteButtonWindowMs = 1000;
std::atomic<int64_t> g_invite_button_at{INT64_MIN / 2};  // steady_clock ms

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

void OpenInvitePicker() {
  StartTunnelReceiver();
  if (!g_picker_open.exchange(true)) {
    {
      std::lock_guard lock(g_live_mutex);
      g_picker_loaded = false;
      g_picker_invites.clear();
    }
    REXLOG_INFO("[online] invite friends");
    // FriendList waits for the server's answer: not on the guest's thread.
    InviteWorker([] {
      std::vector<Friend> list = FriendList();
      std::stable_partition(list.begin(), list.end(), [](const Friend& f) { return f.online; });
      std::lock_guard lock(g_live_mutex);
      g_picker_friends = std::move(list);
      g_picker_loaded = true;
    });
  }
}

NHL_SERVICE_HOOK(__imp__XamShowFriendsUI) {
  NHL_SDK(XamShowFriendsUI);
  CallSdk();  // a stub: nothing shows
  if (!Cfg().enabled || !Tunneled()) return;
  if (NowMs() - g_invite_button_at.load(std::memory_order_relaxed) <= kInviteButtonWindowMs) OpenInvitePicker();
  ctx.r3.u64 = 0;
}


bool MatchActive() { return g_in_game.load(); }
}  // namespace nhl::online::detail

namespace nhl::online {
using namespace detail;


bool PendingInvite(std::string* from, std::string* what, bool* league) {
  std::lock_guard lock(g_live_mutex);
  if (g_invites.empty()) return false;
  if (from) *from = g_invites.front().name;
  if (what) *what = g_invites.front().what;
  if (league) *league = g_invites.front().league;
  return true;
}

static void NotifyInviteAccepted() {
#ifdef __APPLE__
  REX_RUNTIME()->GetNotificationBroadcaster().BroadcastNotification(kNotifyInviteAccepted, 0);
#else
  REX_KERNEL_STATE()->BroadcastNotification(kNotifyInviteAccepted, 0);
#endif
}

void AnswerInvite(bool accept) {
  std::optional<Invite> chosen;
  {
    std::lock_guard lock(g_live_mutex);
    if (g_invites.empty()) return;
    chosen = std::move(g_invites.front());
    g_invites.pop_front();
    if (accept && !chosen->league && !custom::IsCustom(chosen->info)) g_accepted = chosen;
  }
  REXLOG_INFO("[online] invite from {} {}", chosen->name, accept ? "accepted" : "declined");
  if (accept && !chosen->league) {  // a league invite has no game to join
    if (custom::IsCustom(chosen->info)) return custom::Accept(chosen->info);
    MarkFriendGame();
    NotifyInviteAccepted();
  }
}

void custom::JoinedInvite(uint64_t tag, const Bytes& info) {
  Invite invite;
  invite.from = tag;  // like a Watch invite, resolved by Blaze for just this reservation
  invite.info = info;
  invite.name = "custom roster host";
  {
    std::lock_guard lock(g_live_mutex);
    g_accepted = std::move(invite);
  }
  MarkFriendGame();
  NotifyInviteAccepted();
}

void AcceptGameInvite(uint32_t game_id) {
  // The stock accepted-invite join names the inviter, not the game (JoinGame with no game id and
  // mUser = xuidInviter, run watch-2), so the inviter is a tag Blaze reads as the game id
  // (online/blazeserver GameManager.cs FindByInviter). The session info stays as the old way had
  // it: both XNKID halves carry the id, big-endian.
  constexpr uint64_t kGameIdInviterTag = 0x52535750ull << 32;  // "RSWP": no real XUID starts so
  Invite invite;
  invite.name = "spectate";
  invite.from = kGameIdInviterTag | game_id;
  invite.info.assign(kSessionInfoSize, 0);
  for (int half = 0; half < 2; ++half)
    for (int i = 0; i < 4; ++i) invite.info[half * 4 + i] = uint8_t(game_id >> (24 - 8 * i));
  {
    std::lock_guard lock(g_live_mutex);
    g_accepted = invite;
  }
  REXLOG_INFO("[online] joining game {:08X} from outside the game (accepted invite)", game_id);
  NotifyInviteAccepted();
}

bool InvitePickerOpen() { return g_picker_open.load(std::memory_order_relaxed); }

void NoteInviteButton() { g_invite_button_at.store(NowMs(), std::memory_order_relaxed); }

bool InvitePickerFriends(std::vector<InviteFriend>* out) {
  std::lock_guard lock(g_live_mutex);
  out->clear();
  if (!g_picker_loaded) return false;
  for (const Friend& f : g_picker_friends) {
    const auto it = g_picker_invites.find(f.xuid);
    out->push_back({f.xuid, f.name, f.online, it != g_picker_invites.end() ? it->second.state : 0});
  }
  return true;
}

void InviteToGame(uint64_t xuid) {
  const uint32_t id = std::random_device{}();
  {
    std::lock_guard lock(g_live_mutex);
    PickerInvite& invite = g_picker_invites[xuid];
    if (invite.state == 1) return;  // already on its way
    invite = {1, id};
  }
  SendInvite(xuid, id);
  MarkFriendGame();
}

void CloseInvitePicker() { g_picker_open.store(false); }

bool LeftStickInvites() {
  // Only on an online game-setup screen: not the menus, a loading screen or a match.
  return Cfg().enabled && Tunneled() && g_in_inviteable_game_setup.load(std::memory_order_relaxed) &&
         !nhl::frame_pacing::InGameplay();
}

bool HasInviteSession() {
  std::lock_guard lock(g_live_mutex);
  return g_presence_session != 0 && g_sessions.count(g_presence_session) != 0;
}

void OpenInvites() { OpenInvitePicker(); }

bool InFriendGame() { return Cfg().enabled && g_friend_game.load(); }

bool InOnlineGame() { return g_in_game.load(std::memory_order_relaxed); }

void SetInGame(bool in_game) {
  std::lock_guard lock(g_live_mutex);
  if (g_in_game.exchange(in_game) == in_game) return;
  g_flash_on_setup.store(in_game, std::memory_order_relaxed);
  if (!in_game) {
    if (g_friend_game.exchange(false)) REXLOG_INFO("[online] left the friend game");
    ResetPeer(true);
    return;
  }
  const auto invited = std::exchange(g_friend_invite_at, std::nullopt);
  if (invited && std::chrono::steady_clock::now() - *invited < kFriendInviteWindow) {
    g_friend_game = true;
    REXLOG_INFO("[online] playing a friend");
  }
}

// From the asset loader's thread, for every loose asset opened. Each screen and
// background opens as it shows (loading too); a popup shows over the screen.
void OnAssetOpen(std::string_view path) {
  if (PathContains(path, "\\screens\\online\\gamesetup\\") && g_in_game.load() &&
      g_flash_on_setup.exchange(false))
    nhl::attention::Request("online match found");
  if (PathContains(path, "loadingscreenhub.big") && g_in_game.load())
    nhl::attention::Request("online game loading");
  if (PathContains(path, "\\screens\\online\\gamesetup\\")) {
    g_in_inviteable_game_setup.store(true, std::memory_order_relaxed);
  } else if ((PathContains(path, "\\screens\\") && !PathContains(path, "popup")) ||
             (PathContains(path, "\\background\\") && PathContains(path, ".big"))) {
    g_in_inviteable_game_setup.store(false, std::memory_order_relaxed);
  }
  // The main menu is showing.
  if (PathContains(path, "nhlmainmenubackground.big")) {
    detail::MainMenuOpened();
    GmcIceOpen(false);
  }
}

}  // namespace nhl::online
