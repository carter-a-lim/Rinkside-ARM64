// Faceoff checkpoint capture (documentation/online/spectating-live-join.md sections 1 and 4).
//
// At every faceoff restore a player's copy takes the checkpoint it is about to load (C1,
// online/client/spectating/c1.h), X being its record index (probe.cpp's) at FACEOFF enter. Players' C1s for
// the same X held the same archive (run c1-a, kickoff), so one copy's C1 is the match's.
// - In a relay game (Blaze's RSREL): it goes to the relay's observer port over TCP, on its own
//   thread, for the relay's spectators (ObserverStream.cs SNAP).
// - NHL_C1_DIR=<dir>: also written to <dir>\c1_<X>_s<slot>.bin.
// A spectator never captures.
//
// Faceoff agreement (NHL_C1_AGREE=0 turns it off): in a relay game the copy sends its checkpoint
// before the restore and waits (at most kAgreeWaitMs) for the relay's answer, the first
// checkpoint for the same faceoff ordinal. Local X counters and input-header sequences
// can differ after presentations; they remain replay metadata, not agreement keys.
// The copy loads that archive instead of its own when they
// differ. Why (prod 2026-11-11, 0.24.1): in 6 of ~27 Team Play games two copies loaded a
// different archive at the opening faceoff (the relay's CheckpointCompare: "archive" differed on
// exactly the copies that later went out of step, never in a clean game), so those copies played
// their own game. The stored milestone can be patched in place during the stoppage at per-copy
// timing (documentation/archive/netcode-research/f1-f2-d10-faceoff.md claim 10; the likely one is the CPU coach,
// gated on AD+0xA8, which advances with each copy's script timing). In a clean game every copy's archive is
// identical, so loading the first one changes nothing there; where they differ, every copy now
// restores the same state. An older relay answers "OK": the copy keeps its own.
//
// Capture point: the restore sub_83426430(mgr) calls sub_8341C8C8(mgr, archive) at 0x834264A8,
// after its archive swap, so r4 there is exactly the archive about to be read. An archive is
// +4 the buffer and +8 the cursor, which a take or a read leaves at the end: used = +8 - +4.

#ifdef __APPLE__
#include "shared/app/macos/stream.h"
#include <cerrno>
#include <sys/ioctl.h>
#include <sys/select.h>
#include "shared/app/macos/guest_pages.h"
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "online/client/spectating/c1.h"
#include "shared/gameplay/arcade_threes.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <array>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include <fmt/format.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/midjoin_pro.h"
#include "online/client/spectating/observer.h"
#include "online/client/match/match_rules.h"
#include "online/client/network/online.h"
#include "online/client/diagnostics/probe.h"
#include "shared/diagnostics/test_events.h"

REX_EXTERN(__imp__sub_8331E8A8);
REX_EXTERN(__imp__sub_8341C8C8);
REX_EXTERN(__imp__sub_833DEAE0);

namespace {

constexpr uint32_t kRestoreCallReturn = 0x834264AC;  // sub_83426430's call of sub_8341C8C8
constexpr uint32_t kArchiveCapacity = 0x55F0;
constexpr uint32_t kSitcom = 0x83C1D220;             // SitcomData: +0x00..+0x47 (+0x48 is a pointer)
constexpr uint32_t kTeamSides = 0x83C1D26C;          // two team pointers: +0x148 the line-path byte
constexpr uint32_t kFightMachine = 0x83C716D4;       // u32 -> 16 bytes
constexpr uint32_t kSyncCounterBase = 0x83C19FD8;    // u32 -> +0x3C0C, +0x3C0D
constexpr uint32_t kLocalSlot = 0x83D18BF1;          // u8
constexpr uint32_t kInputSystem = 0x83D18BE8;        // u32: NHLInputSystem
constexpr uint32_t kOcuq = 0x83C17054;               // u32: the OCUQ
constexpr uint32_t kAD = 0x83C87508;                 // game state; faceoff phase at +0x48
constexpr uint32_t kObjects = 0x83C1D318;            // u32[40]: player objects
constexpr uint32_t kPuck = 0x83C1D274;               // u32: puck object
constexpr uint32_t kTeamStrategy = 0x83C1D26C;       // u32[2]: TeamStrategy pointers
constexpr uint32_t kTrajectoryOffset = 32;           // object -> body; trajectory at body+0x30
constexpr uint32_t kTrajectoryBytes = 64;            // position/velocity/acceleration vectors

constexpr int kAgreeWaitMs = 1500;
// The relay's answer counts only from the same faceoff: same ordinal and X within this many
// records (60 s). The ordinal (SitcomData+0x44) starts over every period; copies take one
// faceoff within a few dozen records of each other. Keyed by the ordinal alone (0.31.5,
// 0.31.6), the first faceoff after each intermission loaded the 1st period's opening
// checkpoint on every copy: period, score and clock back to the start (prod 2026-11-27).
constexpr uint32_t kAgreeMaxApart = 1800;

// Faceoff agreement, on unless NHL_C1_AGREE=0.
const bool g_agree = [] {
  const char* v = std::getenv("NHL_C1_AGREE");
  return !(v && v[0] == '0');
}();

const std::string g_dir = [] {
  const char* v = std::getenv("NHL_C1_DIR");
  return std::string(v ? v : "");
}();

// Sim thread. The last skip check's inputs, and X's (copied at FACEOFF enter, X's A tick).
struct Entry {
  uint32_t counter = 0;
  std::array<uint8_t, 96> staged{};
};
Entry g_last, g_at_x;
uint32_t g_x = 0, g_seq_x = 0;
std::array<uint32_t, 8> g_trail_x{};
uint32_t g_spec_x = 0;  // a spectator's copy (a mid-match joiner's too): X at FACEOFF enter

// A spectator's copy loads the stream's checkpoint for X at the restore, as players load the
// agreement's (on unless NHL_C1_AGREE=0): the relay streams exactly the checkpoint the agreement
// hands the players (ObserverStream.TakeSnap). A mid-match joiner's copy plays from the stream
// too, so this keeps it on the players' archive at every faceoff after its join.
constexpr int kSpectatorWaitMs = 1500;

// A player's copy, a joiner's once he plays: his checkpoints count like anyone's, or a match whose
// starting players have all left would have none, and nobody could join it any more. A joiner's copy
// sends its own and still loads the agreed one from the stream (SpectatorAgree).
bool Capturing() {
  return (!g_dir.empty() || nhl::observer::RelayPort()) &&
         (!nhl::observer::On() || (nhl::midjoin::Playing() && nhl::observer::JoinSettled()));
}
bool g_joiner_sends = false;  // this faceoff's X was taken on a joiner's copy

// One checkpoint to the relay's observer port, at the address this copy's game reaches the relay
// on (XNetServerToInAddr: the Blaze server's), from the address it plays from (the relay takes
// checkpoints from players' addresses only). Its own thread; 5 s limits; never retried.
// `hello`: "RSC1 1" (a checkpoint) or "RSLU 1" (the lineup, online/client/spectating/midjoin.h LineupText).
void SendToRelay(uint16_t port, std::string hello, std::vector<uint8_t> body, std::string what);
// "RSJR 2": this copy has room for `join`'s slot, and waits for the player he brings, which the relay
// has once his game plays live. Its own thread, until it holds it or the join is off.
void AwaitPro(uint16_t port, std::string join);

}  // namespace

void nhl::c1::SendLineup(uint8_t* base, const char* why) {
  const uint16_t port = nhl::observer::RelayPort();
  if (!port) return;
  const std::string lineup = nhl::midjoin::LineupText(base);
  std::thread(SendToRelay, port, std::string("RSLU 1"), std::vector<uint8_t>(lineup.begin(), lineup.end()),
              fmt::format("lineup {} ({})", why, lineup.empty() ? "no humans" : lineup))
      .detach();
}

void nhl::c1::SendTeams(std::vector<uint8_t> packed) {
  std::thread(SendToRelay, nhl::observer::RelayPort(), std::string("RSTD 1"), std::move(packed), std::string("team records")).detach();
}

void nhl::c1::SendJoinKnown(const std::string& join) {
  const uint16_t port = nhl::observer::RelayPort();
  if (!port) return;
  std::thread(AwaitPro, port, join).detach();
}

namespace {

void SendToRelay(uint16_t port, std::string hello, std::vector<uint8_t> body, std::string what) {
#ifdef __APPLE__
  SOCKET s = StreamSocket();
  if (s == INVALID_SOCKET) return;
  StreamTimeout(s, SO_SNDTIMEO, 5000);
  StreamTimeout(s, SO_RCVTIMEO, 5000);
#else
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  const DWORD timeout_ms = 5000;
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
#endif
  sockaddr_in relay{}, local{};
  relay.sin_family = local.sin_family = AF_INET;
  relay.sin_port = htons(port);
  relay.sin_addr.s_addr = nhl::online::ServerAddr();
  const char* local_ip = std::getenv("NHL_ONLINE_IP");
  const bool bind_local = local_ip && inet_pton(AF_INET, local_ip, &local.sin_addr) == 1;
  std::string head = hello + "\n";
  for (int i = 0; i < 4; ++i) head += char(uint8_t(body.size() >> (8 * i)));
  auto send_all = [&](const char* p, size_t n) {
    for (int k; n; p += k, n -= size_t(k))
      if ((k = send(s, p, int(n), 0)) <= 0) return false;
    return true;
  };
  std::string answer;
  if ((!bind_local || bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0) &&
      connect(s, reinterpret_cast<sockaddr*>(&relay), sizeof relay) == 0 && send_all(head.data(), head.size()) &&
      send_all(reinterpret_cast<const char*>(body.data()), body.size())) {
    char c;
    while (answer.size() < 64 && recv(s, &c, 1, 0) == 1 && c != '\n') answer += c;
  }
  closesocket(s);
#ifndef __APPLE__
  WSACleanup();
#endif
  if (answer == "OK")
    REXLOG_INFO("[c1] {} sent to the relay ({} bytes)", what, body.size());
  else
    REXLOG_WARN("[c1] {} not taken by the relay (port {}): {}", what, port, answer.empty() ? "no answer" : answer);
}

// Connect from this player's address. CloseRelay releases the Winsock reference.
// Faceoff sockets stay nonblocking through the reply. The join worker
// still uses a blocking socket with its own, longer receive timeout.
SOCKET ConnectRelay(uint16_t port, bool nonblocking = false) {
#ifdef __APPLE__
  SOCKET s = StreamSocket();
  if (s == INVALID_SOCKET) return INVALID_SOCKET;
  StreamTimeout(s, SO_SNDTIMEO, kAgreeWaitMs);
  StreamTimeout(s, SO_RCVTIMEO, kAgreeWaitMs);
#else
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return INVALID_SOCKET;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return WSACleanup(), INVALID_SOCKET;
  const DWORD timeout_ms = kAgreeWaitMs;
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
#endif
#ifdef __APPLE__
  const int nodelay = 1;
#else
  const BOOL nodelay = TRUE;
#endif
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof nodelay);
  sockaddr_in relay{}, local{};
  relay.sin_family = local.sin_family = AF_INET;
  relay.sin_port = htons(port);
  relay.sin_addr.s_addr = nhl::online::ServerAddr();
  const char* local_ip = std::getenv("NHL_ONLINE_IP");
  const bool bind_local = local_ip && inet_pton(AF_INET, local_ip, &local.sin_addr) == 1;
  bool ok = !bind_local || bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0;
  if (ok && nonblocking) {
#ifdef __APPLE__
    int on = 1;
    ok = s < FD_SETSIZE && ioctl(s, FIONBIO, &on) == 0;
#else
    u_long on = 1;
    ok = ioctlsocket(s, FIONBIO, &on) == 0;
#endif
  }
  if (ok && connect(s, reinterpret_cast<sockaddr*>(&relay), sizeof relay) != 0) {
#ifdef __APPLE__
    ok = nonblocking && errno == EINPROGRESS;
#else
    ok = nonblocking && WSAGetLastError() == WSAEWOULDBLOCK;
#endif
  }
  if (!ok) {
    closesocket(s);
#ifndef __APPLE__
    WSACleanup();
#endif
    return INVALID_SOCKET;
  }
  return s;
}

void CloseRelay(SOCKET s) {
  if (s == INVALID_SOCKET) return;
  closesocket(s);
#ifndef __APPLE__
  WSACleanup();
#endif
}

void AwaitPro(uint16_t port, std::string join) {
  static std::atomic<uint32_t> asks{0};
  const uint32_t mine = ++asks;
  while (mine == asks && nhl::midjoin::Announced(join)) {
    const SOCKET s = ConnectRelay(port);
    // The relay answers once the joiner is live, or gives up after 45 s (stream.rs PRO_WAIT).
#ifdef __APPLE__
    if (s != INVALID_SOCKET) StreamTimeout(s, SO_RCVTIMEO, 50000);
#else
    const DWORD timeout_ms = 50000;
    if (s != INVALID_SOCKET) setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof timeout_ms);
#endif
    std::string message = "RSJR 2\n";
    for (int i = 0; i < 4; ++i) message += char(uint8_t(join.size() >> (8 * i)));
    message += join;
    std::string answer;
    char c;
    if (s != INVALID_SOCKET && send(s, message.data(), int(message.size()), 0) == int(message.size()))
      while (answer.size() < 64 && recv(s, &c, 1, 0) == 1 && c != '\n') answer += c;
    unsigned size = 0;
    if (std::sscanf(answer.c_str(), "PRO %u", &size) == 1 && size <= 1024) {
      std::vector<uint8_t> player(size);
      size_t have = 0;
      for (int n; have < size && (n = recv(s, reinterpret_cast<char*>(player.data()) + have, int(size - have), 0)) > 0;) have += size_t(n);
      if (have == size) {
        nhl::midjoin::KeepPro(join, std::move(player));
        const bool sent = send(s, "K", 1, 0) == 1;
        // The relay closes its end once it has counted this copy.
        const bool counted = sent && recv(s, &c, 1, 0) == 0;
        CloseRelay(s);
        REXLOG_INFO("[c1] ready for the join {}: holds the player he brings ({} bytes){}", join, size, counted ? "" : ", not confirmed");
        if (counted) return;
        std::this_thread::sleep_for(std::chrono::seconds(5));
        continue;
      }
    }
    CloseRelay(s);
    if (!answer.empty()) REXLOG_WARN("[c1] not taken as ready for the join {}: {}", join, answer);
    std::this_thread::sleep_for(std::chrono::seconds(5));  // the relay takes 20 hellos a minute
  }
}

// Start the handshake at FACEOFF enter. The simulation thread owns this
// socket and checks completion only when the archive is ready at restore.
SOCKET g_pre = INVALID_SOCKET;
uint16_t g_pre_port = 0;

void StartPreConnect(uint16_t port) {
  CloseRelay(g_pre);
  g_pre = ConnectRelay(port, true);
  g_pre_port = port;
}

using Clock = std::chrono::steady_clock;

// Socket timeouts alone do not bound connect(), and a trickling reply
// would restart a receive timeout for every byte. Share one deadline.
bool RelayReady(SOCKET s, bool writing, Clock::time_point deadline) {
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
  if (us <= 0) return false;
  timeval wait{long(us / 1000000), int(us % 1000000)};
  fd_set ready, errors;
  FD_ZERO(&ready);
  FD_ZERO(&errors);
  FD_SET(s, &ready);
  FD_SET(s, &errors);
#ifdef __APPLE__
  const int count = s + 1;
#else
  const int count = 0;  // ignored by Winsock
#endif
  return select(count, writing ? nullptr : &ready, writing ? &ready : nullptr, &errors, &wait) > 0 &&
         !FD_ISSET(s, &errors) && FD_ISSET(s, &ready);
}

// The agreement exchange: "RSC1 2\n", u32 length, the checkpoint; the relay answers
// "C1 <length>\n" and the faceoff's agreed checkpoint, "SAME" when that is what this copy loads
// already (take tick, archive, scales), or "OK" when it predates this.
// Synchronous, on the sim thread, kAgreeWaitMs at most. Empty when there is no answer to use.
std::vector<uint8_t> AgreeWithRelay(uint16_t port, const std::vector<uint8_t>& body, uint32_t x) {
  std::vector<uint8_t> answer;
  std::string head = "RSC1 2\n";
  for (int i = 0; i < 4; ++i) head += char(uint8_t(body.size() >> (8 * i)));
  std::string line;
  const auto start = Clock::now();
  const auto deadline = start + std::chrono::milliseconds(kAgreeWaitMs);
  const auto retryAt = start + std::chrono::milliseconds(kAgreeWaitMs / 2);
  auto exchange = [&](SOCKET s, Clock::time_point connectBy) {
    if (s == INVALID_SOCKET) return false;
    // A failed connect can also make a POSIX socket writable.
    int error = 0;
#ifdef __APPLE__
    socklen_t size = sizeof(error);
#else
    int size = sizeof(error);
#endif
    const bool connected = RelayReady(s, true, connectBy) &&
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0 && error == 0;
    auto send_all = [&](const char* p, size_t n) {
      while (n) {
        if (!RelayReady(s, true, deadline)) return false;
        const int k = int(send(s, p, int(n), 0));
        if (k <= 0) return false;
        p += k;
        n -= size_t(k);
      }
      return true;
    };
    if (connected && send_all(head.data(), head.size()) &&
        send_all(reinterpret_cast<const char*>(body.data()), body.size())) {
      char c;
      bool complete = false;
      while (line.size() < 64 && RelayReady(s, false, deadline) && recv(s, &c, 1, 0) == 1) {
        if (c == '\n') {
          complete = true;
          break;
        }
        line += c;
      }
      if (!complete) line.clear();
      if (line.rfind("C1 ", 0) == 0) {
        const long n = std::strtol(line.c_str() + 3, nullptr, 10);
        if (n > 0 && n <= 64 * 1024) {
          answer.resize(size_t(n));
          size_t got = 0;
          while (got < answer.size() && RelayReady(s, false, deadline)) {
            const int k = int(recv(s, reinterpret_cast<char*>(answer.data() + got), int(answer.size() - got), 0));
            if (k <= 0) break;
            got += size_t(k);
          }
          if (got != answer.size()) {
            answer.clear();
            line.clear();
          }
        }
      }
    }
    CloseRelay(s);
    return connected;
  };
  SOCKET pre = std::exchange(g_pre, INVALID_SOCKET);
  if (g_pre_port != port) CloseRelay(std::exchange(pre, INVALID_SOCKET));
  const char* how = "pre-opened";
  const bool connected = exchange(pre, retryAt);
  // Retry a missing, stalled or stale preconnection once, using only the
  // time remaining in the original budget. Never apply a partial reply.
  if (line.empty() && Clock::now() < (connected ? retryAt : deadline)) {
    how = connected ? "reopened" : "new";
    exchange(ConnectRelay(port, true), deadline);
  }
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
  if (line == "SAME")
    REXLOG_INFO("[c1] checkpoint X {}: relay answered in {} ms ({} connection): same as ours", x, ms, how);
  else if (answer.empty())
    REXLOG_WARN("[c1] checkpoint X {}: no agreement from the relay (port {}, {} ms): {}", x, port, ms,
                ms >= kAgreeWaitMs ? "deadline expired, keeping local checkpoint" : line.empty() ? "no answer" : line);
  else
    REXLOG_INFO("[c1] checkpoint X {}: relay answered in {} ms ({} connection)", x, ms, how);
  return answer;
}

uint64_t Fnv(const uint8_t* p, size_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

// A valid address range is not enough: an allocated guest page can still be unmapped in the
// host view. Match the guarded diagnostic reads used by shared/diagnostics/guest_read.h before using REX_LOAD.
// VirtualQuery walks the whole region, milliseconds each and more as the match touches more memory:
// asked for every read, this log held the sim thread 0.2 s at the first faceoff and 3 s by the third
// period, with the camera stuck on the last cut-in while the other copies played (run s11). So the
// regions found readable are kept for the 50 ms one faceoff's reads take.
thread_local std::array<std::pair<uintptr_t, uintptr_t>, 16> t_readable{};
thread_local size_t t_readable_count = 0;
thread_local std::chrono::steady_clock::time_point t_readable_at{};

bool GuestReadable(uint8_t* base, uint32_t address, size_t size) {
  if (!address || address < 0x40000000u || uint64_t(address) + size > 0xFFFF0000ull) return false;
  const auto* host = base + address + REX_PHYS_HOST_OFFSET(address);
  const uintptr_t from = reinterpret_cast<uintptr_t>(host), to = from + size;
  const auto now = std::chrono::steady_clock::now();
  if (now - t_readable_at > std::chrono::milliseconds(50)) t_readable_count = 0;
  for (size_t i = 0; i < t_readable_count; ++i)
    if (from >= t_readable[i].first && to <= t_readable[i].second) return true;
#ifdef __APPLE__
  uintptr_t start, end;
  if (!nhl::mac::ReadableRegion(from, start, end)) return false;
#else
  MEMORY_BASIC_INFORMATION mbi{};
  if (!VirtualQuery(host, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
      (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
  const uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress), end = start + mbi.RegionSize;
#endif
  if (!t_readable_count) t_readable_at = now;
  if (t_readable_count < t_readable.size()) t_readable[t_readable_count++] = {start, end};
  return to <= end;
}

bool ReadU32(uint8_t* base, uint32_t address, uint32_t& value) {
  if (!GuestReadable(base, address, 4)) return false;
  value = REX_LOAD_U32(address);
  return true;
}

uint32_t ObjectIndex(uint8_t* base, uint32_t object) {
  for (uint32_t i = 0; i < 40; ++i) {
    uint32_t candidate = 0;
    if (ReadU32(base, kObjects + 4 * i, candidate) && candidate == object) return i;
  }
  return UINT32_MAX;
}

void LogFaceoffState(uint8_t* base, uint32_t stream_index) {
  // FNV-1a over each valid puck/object trajectory in table order. Guest bytes stay big-endian.
  std::array<uint8_t, 41 * kTrajectoryBytes> trajectories{};
  size_t trajectory_size = 0;
  uint32_t skipped = 0;
  for (uint32_t i = 0; i < 41; ++i) {
    uint32_t object = 0;
    const uint32_t slot = i == 0 ? kPuck : kObjects + 4 * (i - 1);
    uint32_t body = 0;
    if (!ReadU32(base, slot, object) || !GuestReadable(base, object, 4) ||
        !ReadU32(base, object + kTrajectoryOffset, body) ||
        !GuestReadable(base, body + 0x30, kTrajectoryBytes)) {
      ++skipped;
      continue;
    }
    std::memcpy(trajectories.data() + trajectory_size, REX_RAW_ADDR(body + 0x30), kTrajectoryBytes);
    trajectory_size += kTrajectoryBytes;
  }
  REXLOG_INFO("[faceoff-state] kind=hash R={} fnv1a={:016x} trajectories={} skipped={}", stream_index,
              Fnv(trajectories.data(), trajectory_size), trajectory_size / kTrajectoryBytes, skipped);

  for (uint32_t team = 0; team < 2; ++team) {
    uint32_t ts = 0;
    if (!ReadU32(base, kTeamStrategy + team * 4, ts) || !GuestReadable(base, ts + 0x1A8, 28)) {
      REXLOG_INFO("[faceoff-state] kind=team R={} team={} unavailable", stream_index, team);
      continue;
    }
    std::string line = fmt::format("[faceoff-state] kind=team R={} team={} entries=", stream_index, team);
    for (uint32_t position = 0; position < 7; ++position) {
      uint32_t player = 0;
      if (!ReadU32(base, ts + 0x1A8 + position * 4, player) || !GuestReadable(base, player, 0x200)) {
        line += fmt::format("{}:invalid;", position);
        continue;
      }
      uint32_t body = 0, slot_index = 0, slot_pointer = 0;
      ReadU32(base, player + kTrajectoryOffset, body);
      const uint32_t object_index = ObjectIndex(base, player);
      const bool pos_ok = GuestReadable(base, body + 0x30, 28);
      const uint32_t xbits = pos_ok ? REX_LOAD_U32(body + 0x30) : 0;
      const uint32_t zbits = pos_ok ? REX_LOAD_U32(body + 0x38) : 0;
      float x = 0, z = 0;
      std::memcpy(&x, &xbits, sizeof(x));
      std::memcpy(&z, &zbits, sizeof(z));
      ReadU32(base, player + 0x1F8, slot_index);
      ReadU32(base, player + 0x1FC, slot_pointer);
      // Docs establish these as slot index/cached slot pointer, but not the current human owner;
      // retain both raw words so copies can be compared without claiming a controller mapping.
      line += object_index == UINT32_MAX
                  ? fmt::format("{}:addr={:08X},x={:.3f}/{:08X},z={:.3f}/{:08X},slot={:08X}/{:08X};",
                                position, player, x, xbits, z, zbits, slot_index, slot_pointer)
                  : fmt::format("{}:obj={},x={:.3f}/{:08X},z={:.3f}/{:08X},slot={:08X}/{:08X};",
                                position, object_index, x, xbits, z, zbits, slot_index, slot_pointer);
    }
    REXLOG_INFO("{}", line);
  }
}

template <size_t N>
void Copy(std::array<uint8_t, N>& out, uint8_t* base, uint32_t addr) {
  if (addr) std::memcpy(out.data(), REX_RAW_ADDR(addr), N);
}

void Put32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
}

template <size_t N>
void PutBytes(std::vector<uint8_t>& out, const std::array<uint8_t, N>& a) {
  out.insert(out.end(), a.begin(), a.end());
}

struct Reader {
  const std::vector<uint8_t>& d;
  size_t at = 0;
  bool ok = true;
  uint32_t U32() {
    if (at + 4 > d.size()) return ok = false, 0;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t(d[at + i]) << (8 * i);
    at += 4;
    return v;
  }
  template <size_t N>
  void Bytes(std::array<uint8_t, N>& out) {
    if (at + N > d.size()) return void(ok = false);
    std::memcpy(out.data(), d.data() + at, N);
    at += N;
  }
};

constexpr char kScalesTag[4] = {'H', 'G', 'T', '1'};
constexpr char kHumansTag[4] = {'L', 'U', 'P', '1'};
constexpr char kTrailTag[4] = {'T', 'R', 'L', '1'};
constexpr char kRatingsTag[4] = {'A', 'T', 'R', '1'};
constexpr char kProsTag[4] = {'P', 'R', 'O', '1'};
constexpr char kLeftTag[4] = {'L', 'F', 'T', '1'};
constexpr char kPenaltiesTag[4] = {'P', 'E', 'N', '1'};
constexpr char kGaussTag[4] = {'G', 'A', 'U', '1'};
constexpr uint32_t kGauss = 0x83C87110;  // u8: one is kept; +4 float: it
constexpr char kStoppageTag[4] = {'S', 'T', 'P', '1'};
constexpr char kTeamsTag[4] = {'T', 'M', 'S', '1'};
constexpr char kThreesTag[4] = {'P', 'C', 'K', '1'};
constexpr char kRestartTag[4] = {'R', 'S', 'T', '1'};
constexpr char kLinesTag[4] = {'L', 'N', 'S', '1'};
constexpr char kControlsTag[4] = {'C', 'T', 'L', '1'};
constexpr char kChemistryTag[4] = {'C', 'H', 'M', '1'};
constexpr uint32_t kChemistryAt = 0x54C;  // in a player object: what sub_83502318 adds to each of his 29 ratings
// The injured skaters' handling at a stoppage (sub_833D9578: +0 its state, 3 = done; +4, +8 its timers), asked before
// play goes on: done on the players' copies, a newcomer's would start it. And where the last stoppage was (x, y, z).
constexpr std::array<uint32_t, 6> kStoppage{0x83C7292C, 0x83C72930, 0x83C72934, 0x83C1FC70, 0x83C1FC74, 0x83C1FC78};
constexpr char kRngTag[4] = {'R', 'N', 'G', '1'};

// A player object's ratings: 29 words at +0x4D8 and 3 at +0x79C, all that sub_83325438 loads.
constexpr size_t kRatingWords = std::tuple_size_v<decltype(nhl::c1::Checkpoint::ratings)::value_type::second_type>;
uint32_t RatingAt(uint32_t player, size_t word) {
  return word < 29 ? player + 0x4D8 + 4 * uint32_t(word) : player + 0x79C + 4 * uint32_t(word - 29);
}

uint32_t PenaltyAt(uint32_t player, size_t word) { return player + (word < 15 ? 0x170 + 4 * uint32_t(word) : 0x5C8); }

// The first checkpoint's ratings win over this copy's own, and its penalty records.
void AgreeRatings(uint8_t* base, const nhl::c1::Checkpoint& first) {
  std::string differ;
  for (const auto& [object, values] : first.ratings) {
    uint32_t player = 0;
    if (object >= 40 || !ReadU32(base, kObjects + 4 * object, player) || !GuestReadable(base, player, 0x7A8)) continue;
    int words = 0;
    for (size_t i = 0; i < kRatingWords; ++i) {
      if (REX_LOAD_U32(RatingAt(player, i)) == values[i]) continue;
      REX_STORE_U32(RatingAt(player, i), values[i]);
      ++words;
    }
    if (words) differ += fmt::format(" {}:{}", object, words);
  }
  std::string chemistry;
  for (const auto& [object, values] : first.chemistry) {
    uint32_t player = 0;
    if (object >= 40 || !ReadU32(base, kObjects + 4 * object, player) || !GuestReadable(base, player, 0x7A8)) continue;
    bool same = true;
    for (size_t i = 0; i < values.size(); ++i) {
      const uint32_t at = player + kChemistryAt + 4 * uint32_t(i), value = uint32_t(int32_t(values[i]));
      same = same && REX_LOAD_U32(at) == value;
      REX_STORE_U32(at, value);
    }
    if (!same) chemistry += fmt::format(" {}", object);
  }
  if (!chemistry.empty()) REXLOG_INFO("[c1] checkpoint X {}: line chemistry taken for skater(s){}", first.x, chemistry);
  if (first.has_gauss) {
    REX_STORE_U8(kGauss, uint8_t(first.gauss[0]));
    REX_STORE_U32(kGauss + 4, first.gauss[1]);
  }
  if (first.has_stoppage)
    for (size_t i = 0; i < kStoppage.size(); ++i) REX_STORE_U32(kStoppage[i], first.stoppage[i]);
  std::string penalties;
  for (const auto& [object, words] : first.penalties) {
    uint32_t player = 0;
    if (object >= 40 || !ReadU32(base, kObjects + 4 * object, player) || !GuestReadable(base, player, 0x7A8)) continue;
    bool same = true;
    for (size_t w = 0; w < words.size(); ++w) {
      same = same && REX_LOAD_U32(PenaltyAt(player, w)) == words[w];
      REX_STORE_U32(PenaltyAt(player, w), words[w]);
    }
    if (!same) penalties += fmt::format(" {}", object);
  }
  if (!penalties.empty())
    REXLOG_INFO("[c1] checkpoint X {}: penalty records taken for skater(s){}", first.x, penalties);
  if (!differ.empty())
    REXLOG_WARN("[c1] checkpoint X {}: our skater ratings differed from the first copy's, using its (skater:words){}",
                first.x, differ);
}

// Rig only (NHL_TEST_FACEOFF_HEIGHT=<object>:<scale>[@<profile name>]): this copy (the one signed in
// as that NHL_PROFILE_NAME, or every copy) takes that object's height as giving that scale, as the
// copies of prod games 6245 and 6247 disagreed on one human's height.
struct HeightSkew {
  uint32_t object = 40;
  float scale = 0;
};
const HeightSkew g_height_skew = [] {
  HeightSkew h;
  const char* v = std::getenv("NHL_TEST_FACEOFF_HEIGHT");
  if (!v) return h;
  const std::string s = v;
  const size_t at = s.find('@'), colon = s.find(':');
  const char* me = std::getenv("NHL_PROFILE_NAME");
  if (colon == std::string::npos || (at != std::string::npos && (!me || s.substr(at + 1) != me))) return h;
  h.object = uint32_t(std::strtoul(s.c_str(), nullptr, 10));
  h.scale = float(std::atof(s.substr(colon + 1, at - colon - 1).c_str()));
  return h;
}();

// A skater's (not a goalie's) faceoff-placement scale from his height (his vtable +92, then
// sub_8330BB80: inches clamped 67-81 / 73), as float bits; false for anything else.
bool HeightScale(PPCContext& ctx, uint8_t* base, uint32_t player, uint32_t object, uint32_t& bits) {
  if (!GuestReadable(base, player, 0xB4) || REX_LOAD_U32(player + 40) == 1) return false;
  const uint32_t scale = REX_LOAD_U32(player + 0xB0);
  const uint32_t vtable = REX_LOAD_U32(player);
  if (!GuestReadable(base, scale + 0x1C, 4) || !GuestReadable(base, vtable + 92, 4)) return false;
  PPCContext c = ctx;
  c.r1.u64 = uint32_t(ctx.r1.u32 - 128);
  c.r3.u64 = player;
  {
    PPCContext& ctx = c;  // REX_CALL_INDIRECT_FUNC calls with `ctx`
    REX_CALL_INDIRECT_FUNC(REX_LOAD_U32(vtable + 92));  // the height
  }
  sub_8330BB80(c, base);
  float want = float(c.f1.f64);
  if (object == g_height_skew.object && g_height_skew.scale > 0) want = g_height_skew.scale;
  std::memcpy(&bits, &want, 4);
  return true;
}

// The scales the relay's first checkpoint carried for the faceoff being restored, by object index
// (0: none). Set at each restore, read by the placement (CanonicalScales). Sim thread.
std::array<uint32_t, 40> g_agreed_scales{};

const bool g_set_scales = [] { const char* v = std::getenv("NHL_FACEOFF_SCALE"); return !(v && *v == '0'); }();

// This skater's scale, and his model's, from the agreement or his height. What changed, or "".
std::string SetScale(PPCContext& ctx, uint8_t* base, uint32_t player, uint32_t object) {
  uint32_t bits = 0;
  if (!HeightScale(ctx, base, player, object, bits)) return {};  // goalies: own path
  // Copies could disagree on a human's height (prod games 6245 and 6247, 2026-12-05: the
  // team-0 RD placed one height step apart on 2 of 10 copies, out of step from the first
  // record), so the faceoff agreement's scales win over this copy's own.
  if (object < 40 && g_agreed_scales[object]) bits = g_agreed_scales[object];
  const uint32_t scale = REX_LOAD_U32(player + 0xB0);
  const uint32_t had = REX_LOAD_U32(scale + 0x1C);
  if (had == bits) return {};
  REX_STORE_U32(scale + 0x1C, bits);
  float was = 0, want = 0;
  std::memcpy(&was, &had, 4);
  std::memcpy(&want, &bits, 4);
  PPCContext c = ctx;
  c.r1.u64 = uint32_t(ctx.r1.u32 - 128);
  c.r3.u64 = REX_LOAD_U32(player + 80);
  c.f1.f64 = double(want);  // the scale argument, as sub_8330BB80 left it for the game's writers
  sub_8332DCD0(c, base);  // the model's scale, as the game's writers do after the store
  return fmt::format(" {}:{:.4f}->{:.4f}", object, was, want);
}

// At a faceoff's restore, on every copy: all skaters' scales. The placement sets those on the ice a tick
// later (CanonicalScales), too late for a copy that joined: the first tick after the restore starts each
// skater's awareness of the others (+0x690, 12 bytes each, which a contact's strength goes by) from
// where their heads are, so his next contact went another way there (run ss3 2026-12-21).
void ScalesAtRestore(PPCContext& ctx, uint8_t* base) {
  if (!g_set_scales) return;
  std::string changed;
  for (uint32_t i = 0; i < 40; ++i) {
    uint32_t player = 0;
    if (ReadU32(base, kObjects + 4 * i, player)) changed += SetScale(ctx, base, player, i);
  }
  if (!changed.empty()) REXLOG_INFO("[faceoff-state] kind=scale-restore X={}{}", nhl::probe::StreamIndex(), changed);
}

}  // namespace

namespace nhl::c1 {

bool SkaterHeightScale(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t& bits) {
  uint32_t player = 0;
  return object < 40 && ReadU32(base, kObjects + 4 * object, player) && HeightScale(ctx, base, player, object, bits);
}

// "RSC1", version 2, then the fields in Checkpoint's order (u32 little-endian; the archive and
// the controllers with a count in front).
std::vector<uint8_t> Serialize(const Checkpoint& c) {
  std::vector<uint8_t> out = {'R', 'S', 'C', '1'};
  Put32(out, 2);
  for (uint32_t v : {c.x, c.r, c.take_tick, c.ordinal, c.seq_x, c.skip_counter}) Put32(out, v);
  PutBytes(out, c.staged);
  Put32(out, uint32_t(c.archive.size()));
  out.insert(out.end(), c.archive.begin(), c.archive.end());
  PutBytes(out, c.sitcom);
  PutBytes(out, c.line);
  PutBytes(out, c.fight);
  PutBytes(out, c.sync_counter);
  Put32(out, uint32_t(c.controllers.size()));
  for (const Controller& k : c.controllers) {
    Put32(out, k.code);
    PutBytes(out, k.bytes);
  }
  out.insert(out.end(), kScalesTag, kScalesTag + 4);
  Put32(out, uint32_t(c.scales.size()));
  for (const auto& [object, bits] : c.scales) {
    Put32(out, object);
    Put32(out, bits);
  }
  out.insert(out.end(), kHumansTag, kHumansTag + 4);
  Put32(out, uint32_t(c.humans.size()));
  for (const HumanEntry& h : c.humans) {
    out.insert(out.end(), {h.team, h.entry, h.slot, h.roster});
    Put32(out, uint32_t(h.name.size()));
    out.insert(out.end(), h.name.begin(), h.name.end());
  }
  out.insert(out.end(), kTrailTag, kTrailTag + 4);
  for (const uint32_t h : c.trail) Put32(out, h);
  out.insert(out.end(), kRatingsTag, kRatingsTag + 4);
  Put32(out, uint32_t(c.ratings.size()));
  for (const auto& [object, values] : c.ratings) {
    Put32(out, object);
    for (const uint16_t v : values) out.insert(out.end(), {uint8_t(v), uint8_t(v >> 8)});
  }
  out.insert(out.end(), kRngTag, kRngTag + 4);
  Put32(out, c.rng.ticks);
  for (const uint32_t word : c.rng.words) Put32(out, word);
  out.insert(out.end(), kProsTag, kProsTag + 4);
  Put32(out, uint32_t(c.pros.size()));
  for (const auto& p : c.pros) {
    out.insert(out.end(), {p.team, p.roster});
    out.insert(out.end(), p.player.begin(), p.player.end());
  }
  out.insert(out.end(), kLeftTag, kLeftTag + 4);
  Put32(out, uint32_t(c.left.size()));
  for (const auto& s : c.left) out.insert(out.end(), {s.team, s.roster, s.goalie, s.kept});
  out.insert(out.end(), kPenaltiesTag, kPenaltiesTag + 4);
  Put32(out, uint32_t(c.penalties.size()));
  for (const auto& [object, words] : c.penalties) {
    Put32(out, object);
    for (const uint32_t w : words) Put32(out, w);
  }
  if (c.has_gauss) {
    out.insert(out.end(), kGaussTag, kGaussTag + 4);
    for (const uint32_t w : c.gauss) Put32(out, w);
  }
  if (c.has_stoppage) {
    out.insert(out.end(), kStoppageTag, kStoppageTag + 4);
    for (const uint32_t w : c.stoppage) Put32(out, w);
  }
  if (c.teams.set) {
    out.insert(out.end(), kTeamsTag, kTeamsTag + 4);
    for (const uint32_t id : {c.teams.team[0], c.teams.team[1], c.teams.uniform[0], c.teams.uniform[1]}) Put32(out, id);
  }
  // One for each of the humans above, in their order; the first byte 0 where none is known.
  out.insert(out.end(), kControlsTag, kControlsTag + 4);
  for (const HumanEntry& h : c.humans) {
    const auto controls = h.controls.value_or(nhl::midjoin::Controls{});
    out.push_back(h.controls ? 1 : 0);
    out.insert(out.end(), controls.begin(), controls.end());
  }
  if (!c.chemistry.empty()) {
    out.insert(out.end(), kChemistryTag, kChemistryTag + 4);
    Put32(out, uint32_t(c.chemistry.size()));
    for (const auto& [object, values] : c.chemistry) {
      Put32(out, object);
      for (const int8_t v : values) out.push_back(uint8_t(v));
    }
  }
  if (!c.lines.empty()) {
    out.insert(out.end(), kLinesTag, kLinesTag + 4);
    Put32(out, uint32_t(c.lines.size()));
    out.insert(out.end(), c.lines.begin(), c.lines.end());
  }
  if (c.threes) {
    out.insert(out.end(), kThreesTag, kThreesTag + 4);
    Put32(out, c.threes->seed);
    Put32(out, c.threes->goals);
    Put32(out, c.threes->home);
    Put32(out, c.threes->away);
    if (c.restart) {
      out.insert(out.end(), kRestartTag, kRestartTag + 4);
      Put32(out, c.restart->lastDrawPeriod);
      Put32(out, uint32_t(c.restart->lastTeam + 1));
      Put32(out, uint32_t(c.restart->goalRestart + 1));
    }
  }
  return out;
}

std::optional<Checkpoint> Parse(const std::vector<uint8_t>& bytes) {
  if (bytes.size() < 8 || std::memcmp(bytes.data(), "RSC1", 4) != 0) return std::nullopt;
  Reader r{bytes, 4};
  if (r.U32() != 2) return std::nullopt;
  Checkpoint c;
  c.x = r.U32(), c.r = r.U32(), c.take_tick = r.U32(), c.ordinal = r.U32(), c.seq_x = r.U32();
  c.skip_counter = r.U32();
  r.Bytes(c.staged);
  const uint32_t used = r.U32();
  if (!r.ok || used > kArchiveCapacity || r.at + used > bytes.size()) return std::nullopt;
  c.archive.assign(bytes.begin() + r.at, bytes.begin() + r.at + used);
  r.at += used;
  r.Bytes(c.sitcom);
  r.Bytes(c.line);
  r.Bytes(c.fight);
  r.Bytes(c.sync_counter);
  const uint32_t n = r.U32();
  for (uint32_t i = 0; r.ok && i < n && i < 64; ++i) {
    Controller k;
    k.code = r.U32();
    r.Bytes(k.bytes);
    c.controllers.push_back(k);
  }
  if (!r.ok) return std::nullopt;
  if (r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kScalesTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 40; ++i) {
      const uint32_t object = r.U32(), bits = r.U32();
      if (r.ok && object < 40) c.scales.emplace_back(object, bits);
    }
    if (!r.ok) c.scales.clear();
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kHumansTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 12; ++i) {
      std::array<uint8_t, 4> head{};
      r.Bytes(head);
      const uint32_t size = r.U32();
      if (!r.ok || size > 16 || r.at + size > bytes.size()) {
        r.ok = false;
        break;
      }
      c.humans.push_back({head[0], head[1], head[2], head[3], std::string(bytes.begin() + r.at, bytes.begin() + r.at + size)});
      r.at += size;
    }
    if (!r.ok) c.humans.clear();
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kTrailTag, 4) == 0) {
    r.at += 4;
    for (uint32_t& h : c.trail) h = r.U32();
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kRatingsTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 40; ++i) {
      const uint32_t object = r.U32();
      std::array<uint8_t, 2 * kRatingWords> raw{};
      r.Bytes(raw);
      std::array<uint16_t, kRatingWords> values{};
      for (size_t w = 0; w < kRatingWords; ++w) values[w] = uint16_t(raw[2 * w] | raw[2 * w + 1] << 8);
      c.ratings.emplace_back(object, values);
    }
    if (!r.ok) c.ratings.clear();
  }
  if (r.ok && r.at + 32 <= bytes.size() && std::memcmp(bytes.data() + r.at, kRngTag, 4) == 0) {
    r.at += 4;
    c.rng.ticks = r.U32();
    for (uint32_t& word : c.rng.words) word = r.U32();
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kProsTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 12; ++i) {
      if (r.at + 2 + nhl::midjoin::kProSize > bytes.size()) break;
      const auto at = bytes.begin() + r.at;
      c.pros.push_back({at[0], at[1], {at + 2, at + 2 + nhl::midjoin::kProSize}});
      r.at += 2 + nhl::midjoin::kProSize;
    }
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kLeftTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 40; ++i) {
      std::array<uint8_t, 4> s{};
      r.Bytes(s);
      if (r.ok && s[0] < 2 && s[1] < 20) c.left.push_back({s[0], s[1], s[2], s[3]});
    }
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kPenaltiesTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 40; ++i) {
      const uint32_t object = r.U32();
      std::array<uint32_t, 16> words{};
      for (uint32_t& w : words) w = r.U32();
      if (r.ok) c.penalties.emplace_back(object, words);
    }
  }
  if (r.ok && r.at + 12 <= bytes.size() && std::memcmp(bytes.data() + r.at, kGaussTag, 4) == 0) {
    r.at += 4;
    for (uint32_t& w : c.gauss) w = r.U32();
    c.has_gauss = r.ok;
  }
  if (r.ok && r.at + 28 <= bytes.size() && std::memcmp(bytes.data() + r.at, kStoppageTag, 4) == 0) {
    r.at += 4;
    for (uint32_t& w : c.stoppage) w = r.U32();
    c.has_stoppage = r.ok;
  }
  if (r.ok && r.at + 20 <= bytes.size() && std::memcmp(bytes.data() + r.at, kTeamsTag, 4) == 0) {
    r.at += 4;
    for (uint32_t* id : {&c.teams.team[0], &c.teams.team[1], &c.teams.uniform[0], &c.teams.uniform[1]}) *id = r.U32();
    c.teams.set = r.ok;
  }
  if (r.ok && r.at + 4 + 7 * c.humans.size() <= bytes.size() && std::memcmp(bytes.data() + r.at, kControlsTag, 4) == 0) {
    r.at += 4;
    for (HumanEntry& h : c.humans) {
      std::array<uint8_t, 1> known{};
      nhl::midjoin::Controls controls{};
      r.Bytes(known);
      r.Bytes(controls);
      if (known[0]) h.controls = controls;
    }
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kChemistryTag, 4) == 0) {
    r.at += 4;
    const uint32_t count = r.U32();
    for (uint32_t i = 0; r.ok && i < count && i < 40; ++i) {
      const uint32_t object = r.U32();
      std::array<uint8_t, 29> raw{};
      r.Bytes(raw);
      std::array<int8_t, 29> values{};
      for (size_t w = 0; w < raw.size(); ++w) values[w] = int8_t(raw[w]);
      if (r.ok) c.chemistry.emplace_back(object, values);
    }
  }
  if (r.ok && r.at + 8 <= bytes.size() && std::memcmp(bytes.data() + r.at, kLinesTag, 4) == 0) {
    r.at += 4;
    const uint32_t size = r.U32();
    if (size == nhl::midjoin::kTeamLinesSize && r.at + size <= bytes.size()) {
      c.lines.assign(bytes.begin() + r.at, bytes.begin() + r.at + size);
      r.at += size;
    }
  }
  if (r.ok && r.at + 20 <= bytes.size() && std::memcmp(bytes.data() + r.at, kThreesTag, 4) == 0) {
    r.at += 4;
    c.threes = nhl::arcade::ScoreCheckpoint{r.U32(), r.U32(), r.U32(), r.U32()};
    if (r.at + 16 <= bytes.size() && std::memcmp(bytes.data() + r.at, kRestartTag, 4) == 0) {
      r.at += 4;
      const uint32_t period = r.U32(), last = r.U32(), goal = r.U32();
      if (last <= 2 && goal <= 2)
        c.restart = nhl::arcade::RestartCheckpoint{period, int(last) - 1, int(goal) - 1};
    }
  }
  return c;
}

void TakeRatings(PPCContext& ctx, uint8_t* base, const Checkpoint& c) {
  g_agreed_scales = {};
  for (const auto& [object, bits] : c.scales)
    if (object < 40) g_agreed_scales[object] = bits;
  AgreeRatings(base, c);
  nhl::midjoin::TakeTeamLines(base, c.lines, c.x);
  ScalesAtRestore(ctx, base);
}

void AgreeRng(uint8_t* base, const Checkpoint& first, bool joining) {
  const uint32_t own = nhl::det::SimRngNow(base).ticks;
  nhl::det::SimRngTake(base, first.rng);
  if (first.threes && nhl::online::ArcadeThrees()) {
    nhl::arcade::RestoreScore(*first.threes);
    if (first.restart) nhl::arcade::RestoreRestart(first.take_tick, *first.restart);
  }
  if (joining)
    REXLOG_INFO("[join] random numbers go on from the players' tick {} (ours was {})", first.rng.ticks, own);
  else if (first.rng.ticks && own != first.rng.ticks)
    REXLOG_WARN("[c1] checkpoint X {}: our random tick count {} differed from the first copy's {}, using its", first.x,
                own, first.rng.ticks);
}

void OnSkipCheck(PPCContext& ctx, uint8_t* base) {
  const uint32_t object = ctx.r3.u32;
  if (nhl::observer::JoinApplyXEntry(base, object) || !Capturing()) return;
  g_last.counter = REX_LOAD_U32(object + 0x1C);
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  if (input) Copy(g_last.staged, base, input + 0x14);
}

// NHL_PROBE_SKIP_TRACE=1 (rig only): one line per sim frame from the first STORYTELLER / PRE_FACEOFF / SYNCHING
// of the process for kSkipTraceFrames frames, covering SYNCHING, the faceoff restore and
// kickoff. Per frame: the skip check's result and counter (sub_828A0360: counts while every
// valid staged slot shows 0x200, skips counts 5 and 6), the stream index, game time AD+0xA8,
// SITCOM state, the next queued record's sequence byte and the staged valid / 0x200 / 0x10
// masks. Copies of one match are lined up by game time and sequence byte to find the first
// frame whose skip decision or masks differ. Read-only; bounded; off by default.
void AfterSkipCheck(PPCContext& ctx, uint32_t object, uint8_t* base) {
  static const bool on = [] {
    const char* v = std::getenv("NHL_PROBE_SKIP_TRACE");
    return v && *v && *v != '0';
  }();
  constexpr uint32_t kSkipTraceFrames = 12000;
  static uint32_t frames = 0;
  static bool started = false;
  if (!on || frames >= kSkipTraceFrames || nhl::observer::On()) return;
  const uint32_t state = REX_LOAD_U32(kSitcom);
  if (!started) {
    if (state != 10 && state != 1 && state != 2) return;  // from the first STORYTELLER / PRE_FACEOFF
    started = true;
  }
  ++frames;
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  uint32_t valid = 0, m200 = 0, m10 = 0;
  for (uint32_t i = 0; input && i < 12; ++i) {
    const uint32_t entry = input + 0x14 + 8 * i;
    if (!REX_LOAD_U8(entry + 4)) continue;
    valid |= 1u << i;
    const uint32_t flags = REX_LOAD_U32(entry);
    if (flags & 0x200) m200 |= 1u << i;
    if (flags & 0x10) m10 |= 1u << i;
  }
  int seq = -1;
  const uint32_t ocuq = REX_LOAD_U32(kOcuq);
  const uint32_t inner = ocuq ? REX_LOAD_U32(ocuq + 0xC) : 0;
  if (inner) {
    const uint32_t read = REX_LOAD_U32(REX_LOAD_U32(inner + 8));
    if (read != REX_LOAD_U32(inner + 0x18)) seq = REX_LOAD_U8(REX_LOAD_U32(inner + 4) + read * 0xFC + 2);
  }
  // used: byte 2 of the record the last OCUQ pop read (the one this frame consumes when the
  // pop precedes the check); keying copies on it, not on `seq` (next unread, arrival-dependent).
  const auto pop = nhl::probe::LastPopped();
  // Each stream index's record once, whole (rig only), to see which bytes differ by copy.
  // Only when the contents change (idle stretches repeat one record), and not in live play.
  static uint32_t rec_idx = ~0u;
  static uint64_t rec_hash = 0;
  if (nhl::probe::StreamIndex() != rec_idx && pop.hash != rec_hash && state != 4) {
    rec_idx = nhl::probe::StreamIndex();
    rec_hash = pop.hash;
    std::string hex;
    hex.reserve(0xFC * 2);
    for (uint32_t i = 0; i < 0xFC; ++i) hex += fmt::format("{:02x}", pop.bytes[i]);
    REXLOG_INFO("[skip-rec] idx={} {}", rec_idx, hex);
  }
  REXLOG_INFO("[skip-trace] f={} idx={} gt={} sitcom={} skip={} counter={} seq={} valid={:03X} m200={:03X} "
              "m10={:03X} used={} pops={} sub={} h={:016x}",
              frames, nhl::probe::StreamIndex(), REX_LOAD_U32(kAD + 0xA8), state, ctx.r3.u32 & 0xFF,
              REX_LOAD_U32(object + 0x1C), seq, valid, m200, m10, pop.seq, pop.pops,
              REX_LOAD_U32(0x83BFE998) ? int(REX_LOAD_U32(REX_LOAD_U32(0x83BFE998) + 0x2C)) : -1, pop.hash);
}

}  // namespace nhl::c1

// FACEOFF enter (on X's A tick): X's record index, sequence byte and first-frame inputs.
extern "C" REX_FUNC(sub_8331E8A8) {
  {
    static uint32_t logged_gd = 0;  // each match's first faceoff: the lineups it plays with
    const uint32_t gd = REX_LOAD_U32(0x83BFE99C);
    if (gd && gd != logged_gd) nhl::online::LogLineup(base, "first faceoff");
    logged_gd = gd;
    nhl::online::NotePosition(base);  // for the website's and launcher's game lists
  }
  nhl::midjoin::OnFaceoff(ctx, base);
  if (nhl::observer::On()) g_spec_x = nhl::probe::StreamIndex();
  g_joiner_sends = nhl::observer::On() && Capturing();
  if (Capturing()) {
    g_x = nhl::probe::StreamIndex();
    g_at_x = g_last;
    g_seq_x = 0;
    g_trail_x = {};
    const uint32_t ocuq = REX_LOAD_U32(kOcuq);
    const uint32_t inner = ocuq ? REX_LOAD_U32(ocuq + 0xC) : 0;
    if (inner) {
      const uint32_t read = REX_LOAD_U32(REX_LOAD_U32(inner + 8));
      if (read != REX_LOAD_U32(inner + 0x18)) {
        g_seq_x = REX_LOAD_U8(REX_LOAD_U32(inner + 4) + read * 0xFC + 2);
        // X is the queue's head. The last pop was X's own only when it left frames in the record;
        // otherwise it was the record before (runs w4h, q1 and h3 2026-12-21: the joiner started a
        // record off and his copy parted from the players').
        const auto pop = nhl::probe::LastPopped();
        g_trail_x = pop.trail;
        if (pop.left == 1) {
          std::copy(g_trail_x.begin() + 1, g_trail_x.end(), g_trail_x.begin());
          g_trail_x.back() = nhl::probe::RecordHash(REX_RAW_ADDR(REX_LOAD_U32(inner + 4) + read * 0xFC));
        }
        // The rig compares this with the joiner's own trail (tools/e2e/otp_match.ps1).
#ifdef __APPLE__
        REXLOG_INFO("{}", fmt::format("[c1] X {}, records up to it: {:08x}", g_x, fmt::join(g_trail_x, " ")));
#else
        REXLOG_INFO("[c1] X {}, records up to it: {:08x}", g_x, fmt::join(g_trail_x, " "));
#endif
      }
    }
    if (const uint16_t port = nhl::observer::RelayPort(); port && g_agree && !nhl::observer::On()) StartPreConnect(port);
  }
  __imp__sub_8331E8A8(ctx, base);
  if (!nhl::observer::On()) nhl::test_events::AtFaceoff(base);
}

namespace {

// This copy's checkpoint at the restore (mgr the milestone manager, archive the one about to be read).
nhl::c1::Checkpoint Take(PPCContext& ctx, uint8_t* base, uint32_t mgr, uint32_t archive) {
  const uint32_t buffer = REX_LOAD_U32(archive + 4);
  const uint32_t used = std::min(REX_LOAD_U32(archive + 8) - buffer, kArchiveCapacity);
  nhl::c1::Checkpoint c;
  c.x = g_x;
  c.r = nhl::probe::StreamIndex();
  c.take_tick = REX_LOAD_U32(mgr + 0xC);
  c.ordinal = REX_LOAD_U32(kSitcom + 0x44);
  c.seq_x = g_seq_x;
  c.trail = g_trail_x;
  c.skip_counter = g_at_x.counter;
  c.staged = g_at_x.staged;
  c.archive.assign(REX_RAW_ADDR(buffer), REX_RAW_ADDR(buffer) + used);
  Copy(c.sitcom, base, kSitcom);
  for (uint32_t t = 0; t < 2; ++t)
    if (const uint32_t team = REX_LOAD_U32(kTeamSides + 4 * t)) c.line[t] = REX_LOAD_U8(team + 0x148);
  Copy(c.fight, base, REX_LOAD_U32(kFightMachine));
  if (const uint32_t counter = REX_LOAD_U32(kSyncCounterBase)) Copy(c.sync_counter, base, counter + 0x3C0C);
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  for (uint32_t node = input ? REX_LOAD_U32(input) : 0, n = 0; node && n < 64; node = REX_LOAD_U32(node + 4), ++n) {
    nhl::c1::Controller k;
    k.code = REX_LOAD_U32(node + 0x54);
    Copy(k.bytes, base, node + 0x10);
    // This copy's own controller is the list's code 0, and holds its pad as read beside the pad as sent.
    // Everyone else has it by its slot, without those: sent as theirs, or a newcomer never got the stick
    // and heading of the player whose copy sent the checkpoint, and turned his skater differently from
    // then on (run ss3 2026-12-21).
    const bool own = k.code == 0 && REX_LOAD_U8(kLocalSlot) < 12;
    if (own) {
      k.code = (uint32_t(REX_LOAD_U8(kLocalSlot)) + 1) << 8;
      std::fill_n(k.bytes.begin() + 0x14, 16, uint8_t(0));
      std::fill_n(k.bytes.begin() + 0x34, 16, uint8_t(0));
      for (uint32_t i = 0; i < 4; ++i) k.bytes[0x44 + i] = uint8_t(k.code >> (24 - 8 * i));
    }
    if ((k.code & 0xFF) || k.code < 0x100 || k.code > 0xC00) continue;
    // One for each slot. A slot given again still has its last player's on the copy of the one who plays in it now,
    // beside their own: with both in the checkpoint a newcomer could play on with the one nobody holds, and parted
    // in live play (run fc3 2026-12-22). Of two others the game uses the first.
    const auto had = std::find_if(c.controllers.begin(), c.controllers.end(), [&](const auto& o) { return o.code == k.code; });
    if (had == c.controllers.end()) c.controllers.push_back(k);
    else if (own) *had = k;
  }
  std::string heights;
  for (uint32_t i = 0; i < 40; ++i) {
    uint32_t player = 0, bits = 0;
    if (!ReadU32(base, kObjects + 4 * i, player) || !HeightScale(ctx, base, player, i, bits)) continue;
    c.scales.emplace_back(i, bits);
    float scale = 0;
    std::memcpy(&scale, &bits, 4);
    heights += fmt::format(" {}:{:.4f}", i, scale);
  }
  REXLOG_INFO("[faceoff-state] kind=height X={} scales from height:{}", c.x, heights);
  c.humans = nhl::midjoin::HumanEntries(base);
  for (uint32_t i = 0; i < 40; ++i) {
    uint32_t player = 0;
    if (!ReadU32(base, kObjects + 4 * i, player) || !GuestReadable(base, player, 0x7A8)) continue;
    std::array<uint16_t, kRatingWords> values{};
    bool fits = true;
    for (size_t w = 0; w < kRatingWords; ++w) {
      const uint32_t v = REX_LOAD_U32(RatingAt(player, w));
      fits = fits && v <= 0xFFFF;
      values[w] = uint16_t(v);
    }
    if (fits) c.ratings.emplace_back(i, values);
    std::array<uint32_t, 16> penalty{};
    for (size_t w = 0; w < penalty.size(); ++w) penalty[w] = REX_LOAD_U32(PenaltyAt(player, w));
    c.penalties.emplace_back(i, penalty);
    std::array<int8_t, 29> chemistry{};
    for (size_t w = 0; w < chemistry.size(); ++w)
      chemistry[w] = int8_t(REX_LOAD_U32(player + kChemistryAt + 4 * uint32_t(w)));
    c.chemistry.emplace_back(i, chemistry);
  }
  // Ultimate Team only: no other match has any.
  if (nhl::online::OnlineGameMode() != 6) c.chemistry.clear();
  c.rng = nhl::det::SimRngNow(base);
  if (nhl::online::ArcadeThrees()) {
    c.threes = nhl::arcade::SaveScore();
    c.restart = nhl::arcade::SaveRestart(c.take_tick);
  }
  c.has_gauss = true;
  // A used one is of no matter, and differs.
  c.gauss = {REX_LOAD_U8(kGauss), REX_LOAD_U8(kGauss) ? REX_LOAD_U32(kGauss + 4) : 0};
  c.has_stoppage = true;
  for (size_t i = 0; i < kStoppage.size(); ++i) c.stoppage[i] = REX_LOAD_U32(kStoppage[i]);
  c.pros = nhl::midjoin::SeatedPros();
  c.left = nhl::midjoin::LeftSkaters();
  c.teams = nhl::midjoin::TeamsOfMatch();
  if (nhl::online::TeamPlayGame()) c.lines = nhl::midjoin::ReadTeamLines(base);
  return c;
}

// The lineup, for the server's open positions (mid-match join, online/client/spectating/midjoin.h).
void SendLineupAt(uint8_t* base, uint16_t port, uint32_t x) {
  const std::string lineup = nhl::midjoin::LineupText(base);
  std::thread(SendToRelay, port, std::string("RSLU 1"), std::vector<uint8_t>(lineup.begin(), lineup.end()),
              fmt::format("lineup at X {} ({})", x, lineup.empty() ? "no humans" : lineup))
      .detach();
}

// What of a joiner's own checkpoint is not the agreed one's: it would be a newcomer's, were it chosen.
std::string Differences(const nhl::c1::Checkpoint& a, const nhl::c1::Checkpoint& b) {
  std::string out;
  auto part = [&](const char* name, bool same) { if (!same) out += fmt::format(" {}", name); };
  part("x", a.x == b.x);
  part("r", a.r == b.r);
  part("take-tick", a.take_tick == b.take_tick);
  part("ordinal", a.ordinal == b.ordinal);
  part("seq", a.seq_x == b.seq_x);
  part("skip-counter", a.skip_counter == b.skip_counter);
  part("staged", a.staged == b.staged);
  part("archive", a.archive == b.archive);
  part("sitcom", a.sitcom == b.sitcom);
  part("line", a.line == b.line);
  part("fight", a.fight == b.fight);
  part("sync-counter", a.sync_counter == b.sync_counter);
  part("controllers", std::is_permutation(a.controllers.begin(), a.controllers.end(), b.controllers.begin(), b.controllers.end(),
                                          [](const auto& p, const auto& q) { return p.code == q.code && p.bytes == q.bytes; }));
  for (const auto& p : a.controllers) {  // which stick, and its first differing bytes (from +0x10)
    const auto q = std::find_if(b.controllers.begin(), b.controllers.end(), [&](const auto& k) { return k.code == p.code; });
    if (q == b.controllers.end()) {
      out += fmt::format(" [{:x} only here]", p.code);
    } else if (q->bytes != p.bytes) {
      out += fmt::format(" [{:x}:", p.code);
      for (size_t i = 0, n = 0; i < p.bytes.size() && n < 12; ++i)
        if (p.bytes[i] != q->bytes[i]) out += fmt::format(" +{:x} {:02x}/{:02x}", i + 0x10, p.bytes[i], q->bytes[i]), ++n;
      out += "]";
    }
  }
  for (const auto& q : b.controllers)
    if (std::none_of(a.controllers.begin(), a.controllers.end(), [&](const auto& k) { return k.code == q.code; }))
      out += fmt::format(" [{:x} only there]", q.code);
  part("scales", a.scales == b.scales);
  part("humans", a.humans.size() == b.humans.size());
  part("trail", a.trail == b.trail);
  part("ratings", a.ratings == b.ratings);
  part("pros", a.pros == b.pros);
  part("left", a.left == b.left);
  part("penalties", a.penalties == b.penalties);
  part("lines", a.lines == b.lines);
  part("gauss", a.gauss == b.gauss);
  part("stoppage", a.stoppage == b.stoppage);
  part("threes", a.threes == b.threes);
  part("restart", a.restart == b.restart);
  part("rng", a.rng.ticks == b.rng.ticks && a.rng.words == b.rng.words);
  return out;
}

// The restore of a spectator's copy (r4 the archive about to be read): the stream's checkpoint for
// this X replaces it where it differs. Waits up to kSpectatorWaitMs for one that is due (the
// stream's newest is an earlier faceoff); none comes for a faceoff the copy replays while it
// catches up past the stream's last few, and none from players before the agreement.
void SpectatorAgree(PPCContext& ctx, uint8_t* base, uint32_t mgr, uint32_t archive) {
  std::optional<nhl::c1::Checkpoint> own;
  // Used once: a restore not preceded by its own FACEOFF enter (a spectator's forced live-join
  // restore, observer_join.cpp, which loads its checkpoint itself) must not take an older X's.
  const uint32_t x = std::exchange(g_spec_x, 0u);
  // Before its live join is done a spectator's own faceoffs are its catch-up's (record indices
  // not yet the players'), and the join's restore loads its checkpoint itself.
  if (!g_agree || !x || !nhl::observer::JoinSettled()) return;
  if (const uint16_t port = nhl::observer::RelayPort(); port && std::exchange(g_joiner_sends, false)) {
    own = Take(ctx, base, mgr, archive);
    std::thread(SendToRelay, port, std::string("RSC1 1"), nhl::c1::Serialize(*own), fmt::format("checkpoint X {}", x)).detach();
    SendLineupAt(base, port, x);
  }
  const uint32_t buffer = REX_LOAD_U32(archive + 4);
  uint32_t used = REX_LOAD_U32(archive + 8) - buffer;
  if (used > kArchiveCapacity) used = kArchiveCapacity;
  uint32_t newest = 0;
  std::vector<uint8_t> snap = nhl::observer::SnapFor(x, newest);
  const auto start = std::chrono::steady_clock::now();
  while (snap.empty() && newest < x && std::chrono::steady_clock::now() - start < std::chrono::milliseconds(kSpectatorWaitMs)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    snap = nhl::observer::SnapFor(x, newest);
  }
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
  if (snap.empty()) {
    REXLOG_INFO("[c1] spectator: no stream checkpoint for X {} (newest {}, waited {} ms): kept ours", x, newest, ms);
    return;
  }
  const auto first = nhl::c1::Parse(snap);
  if (!first || first->x != x || first->archive.empty() || first->archive.size() > kArchiveCapacity) {
    REXLOG_WARN("[c1] spectator: stream checkpoint for X {} unusable: kept ours", x);
    return;
  }
  if (own) {
    const std::string differ = Differences(*own, *first);
    REXLOG_INFO("[c1] joiner's checkpoint X {}: {}{}", x, differ.empty() ? "the agreed one's" : "differs in", differ);
  }
  // The players' height scales for this faceoff win over the copy's own, as on a player's copy
  // (CanonicalScales): a joined copy built its roster's pros itself and can disagree.
  nhl::midjoin::AgreePros(ctx, base, first->pros, first->left);
  nhl::c1::TakeRatings(ctx, base, *first);
  nhl::c1::AgreeRng(base, *first, false);
  // A joiner seated while this copy caught up (its entry replayed with this copy's own join
  // announced) has no lineup entry here: it gets it now, with the players' controller for it.
  for (const uint8_t slot : nhl::midjoin::RepeatHandOvers(ctx, base, first->humans)) {
    const uint32_t input = REX_LOAD_U32(kInputSystem);
    for (uint32_t node = input ? REX_LOAD_U32(input) : 0, n = 0; node && n < 64; node = REX_LOAD_U32(node + 4), ++n)
      for (const auto& k : first->controllers)
        if (k.code == REX_LOAD_U32(node + 0x54) && k.code == (uint32_t(slot) + 1) << 8)
          std::memcpy(REX_RAW_ADDR(node + 0x10), k.bytes.data(), k.bytes.size());
  }
  // The sync counter restarts with the players' (it is not in the archive): a joiner's ran on by 100
  // from its second faceoff (run t1), so its sync records' tags differed from everyone's.
  if (const uint32_t counter = REX_LOAD_U32(kSyncCounterBase))
    std::memcpy(REX_RAW_ADDR(counter + 0x3C0C), first->sync_counter.data(), 2);
  nhl::observer::InStep();
  const uint32_t take_tick = REX_LOAD_U32(mgr + 0xC);
  if (first->archive.size() == used && first->take_tick == take_tick &&
      std::memcmp(REX_RAW_ADDR(buffer), first->archive.data(), used) == 0) {
    REXLOG_INFO("[c1] spectator: X {} archive matches the players' ({} ms)", x, ms);
    return;
  }
  size_t differ = 0;
  for (size_t i = 0; i < std::min<size_t>(first->archive.size(), used); ++i)
    differ += first->archive[i] != REX_LOAD_U8(buffer + uint32_t(i));
  std::memcpy(REX_RAW_ADDR(buffer), first->archive.data(), first->archive.size());
  REX_STORE_U32(archive + 8, buffer + uint32_t(first->archive.size()));
  REX_STORE_U32(mgr + 0xC, first->take_tick);
  REXLOG_WARN("[c1] spectator: X {} archive differed from the players' ({} of {} bytes, {} vs {} long, take tick {} vs "
              "{}): loaded theirs{}",
              x, differ, first->archive.size(), used, first->archive.size(), take_tick, first->take_tick,
              nhl::midjoin::Playing() ? " (joined copy)" : "");
}

}  // namespace

// The restore's load (r3 mgr, r4 archive): capture first.
extern "C" REX_FUNC(sub_8341C8C8) {
  if (uint32_t(ctx.lr) == kRestoreCallReturn && nhl::observer::On()) {
    SpectatorAgree(ctx, base, ctx.r3.u32, ctx.r4.u32);
    return __imp__sub_8341C8C8(ctx, base);
  }
  if (!Capturing() || uint32_t(ctx.lr) != kRestoreCallReturn) return __imp__sub_8341C8C8(ctx, base);
  const uint32_t mgr = ctx.r3.u32, archive = ctx.r4.u32;
  const uint32_t buffer = REX_LOAD_U32(archive + 4);
  uint32_t used = REX_LOAD_U32(archive + 8) - buffer;
  if (used > kArchiveCapacity) used = kArchiveCapacity;

  // Rig only (NHL_C1_TEST_SKEW=<offset>[:<mask>], hex, mask 1 by default): at the first faceoff
  // this copy XORs that archive byte and sends 400 ms late, so its archive differs from the first
  // copy's, as two copies' did in prod. 2026-11-12, two copies, +13A3:01 (the gameplay LCG,
  // AD+0xAC; prod game 3009's split differed there): agreement off, the copies parted at the
  // restore (1962 of ~2000 digests differ); on, the skewed copy loaded the first's, 0 differ.
  static long skew_mask = 1;
  static const long skew_at = [] {
    const char* v = std::getenv("NHL_C1_TEST_SKEW");
    if (!v) return -1L;
    char* end = nullptr;
    const long at = std::strtol(v, &end, 16);
    if (end && *end == ':') skew_mask = std::strtol(end + 1, nullptr, 16);
    return at;
  }();
  static bool skewed = false;
  if (skew_at >= 0 && !skewed && uint32_t(skew_at) < used) {
    skewed = true;
    REX_STORE_U8(buffer + uint32_t(skew_at), uint8_t(REX_LOAD_U8(buffer + uint32_t(skew_at)) ^ uint8_t(skew_mask)));
    REXLOG_WARN("[c1] test skew: archive byte +{:X} flipped at X {}", skew_at, g_x);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
  }

  // Rig only (NHL_C1_TEST_RATING=<object>@<profile name>): that copy changes one rating of that
  // skater at its first faceoff and sends 400 ms late, so its ratings differ from the first copy's.
  static bool rating_skewed = false;
  if (const char* v = std::getenv("NHL_C1_TEST_RATING"); v && !rating_skewed) {
    rating_skewed = true;
    const char* at = std::strchr(v, '@');
    const char* me = std::getenv("NHL_PROFILE_NAME");
    uint32_t player = 0;
    if (at && me && std::strcmp(at + 1, me) == 0 && ReadU32(base, kObjects + 4 * uint32_t(std::atoi(v) % 40), player)) {
      REX_STORE_U32(RatingAt(player, 0), REX_LOAD_U32(RatingAt(player, 0)) ^ 0x1F);
      REXLOG_WARN("[c1] test skew: skater {}'s first rating changed", std::atoi(v));
      std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
  }

  nhl::c1::Checkpoint c = Take(ctx, base, mgr, archive);
  g_agreed_scales = {};

  const uint32_t slot = REX_LOAD_U8(kLocalSlot);
  REXLOG_INFO("[c1] captured: X {} (seq {}) R {} slot {} ordinal {} take tick {} skip counter {} archive {} bytes "
              "hash {:016x}, {} controllers",
              c.x, c.seq_x, c.r, slot, c.ordinal, c.take_tick, c.skip_counter, used, Fnv(c.archive.data(), used),
              c.controllers.size());
  std::vector<uint8_t> out = nhl::c1::Serialize(c);
  const uint16_t relay_port = nhl::observer::RelayPort();
  const char* loaded_source = "own";
  if (relay_port) {
    if (!g_agree) {
      std::thread(SendToRelay, relay_port, std::string("RSC1 1"), out, fmt::format("checkpoint X {}", c.x)).detach();
    } else if (auto first = nhl::c1::Parse(AgreeWithRelay(relay_port, out, c.x))) {
      // Load the first copy's archive where it differs from ours (see the top of this file).
      const bool same = first->archive == c.archive && first->take_tick == c.take_tick;
      // The ordinal starts over every period: an answer from another period (its X a period
      // away) would put every copy back to that faceoff, period, score and clock included.
      const uint32_t apart = first->x > c.x ? first->x - c.x : c.x - first->x;
      // Nor another faceoff's with the same ordinal inside that window: overtime faceoffs and
      // shootout attempts come seconds apart, and a relay keyed on the ordinal alone answered a
      // shootout attempt with an overtime faceoff's checkpoint, so the match went back to it
      // (issue #368). Copies of one faceoff share its milestone's take tick; two faceoffs never do.
      const bool same_faceoff =
          first->ordinal == c.ordinal && apart <= kAgreeMaxApart && first->take_tick == c.take_tick;
      if (!same_faceoff || first->archive.empty() || first->archive.size() > kArchiveCapacity) {
        REXLOG_WARN("[c1] checkpoint X {}: relay sent X {} (ordinal {}, take tick {} vs ours {}, {} archive bytes): "
                    "kept ours",
                    c.x, first->x, first->ordinal, first->take_tick, c.take_tick, first->archive.size());
      } else if (!same) {
        size_t differ = 0;
        for (size_t i = 0; i < std::min(first->archive.size(), c.archive.size()); ++i)
          differ += first->archive[i] != c.archive[i];
        std::memcpy(REX_RAW_ADDR(buffer), first->archive.data(), first->archive.size());
        REX_STORE_U32(archive + 8, buffer + uint32_t(first->archive.size()));
        REX_STORE_U32(mgr + 0xC, first->take_tick);
        loaded_source = "first";
        REXLOG_WARN("[c1] checkpoint X {}: our archive differed from the first copy's ({} of {} bytes, {} vs {} "
                    "long, take tick {} vs {}): loading the first copy's (hash {:016x})",
                    c.x, differ, first->archive.size(), used, first->archive.size(), c.take_tick, first->take_tick,
                    Fnv(first->archive.data(), first->archive.size()));
      }
      if (same_faceoff) {
        nhl::midjoin::AgreePros(ctx, base, first->pros, first->left);
        AgreeRatings(base, *first);
        nhl::c1::AgreeRng(base, *first, false);
        std::string differ;
        for (const auto& [object, bits] : first->scales) {
          g_agreed_scales[object] = bits;
          const auto own = std::find_if(c.scales.begin(), c.scales.end(), [&](const auto& s) { return s.first == object; });
          if (own != c.scales.end() && own->second != bits) {
            float a = 0, b = 0;
            std::memcpy(&a, &own->second, 4);
            std::memcpy(&b, &bits, 4);
            differ += fmt::format(" {}:{:.4f}->{:.4f}", object, a, b);
          }
        }
        if (!differ.empty())
          REXLOG_WARN("[c1] checkpoint X {}: our height scales differed from the first copy's, using its:{}", c.x,
                      differ);
      }
      if (first->ordinal == c.ordinal && (first->x != c.x || first->seq_x != c.seq_x))
        REXLOG_INFO("[c1] faceoff {}: local X {} seq {}, agreed source X {} seq {}",
                    c.ordinal, c.x, c.seq_x, first->x, first->seq_x);
    }
    uint32_t loaded_end = 0, loaded_tick = 0;
    const bool archive_ok = GuestReadable(base, archive + 8, 4) && ReadU32(base, archive + 8, loaded_end) &&
                            loaded_end >= buffer && loaded_end - buffer <= kArchiveCapacity &&
                            GuestReadable(base, buffer, loaded_end - buffer);
    const bool tick_ok = ReadU32(base, mgr + 0xC, loaded_tick);
    if (archive_ok && tick_ok) {
      const uint32_t loaded_used = loaded_end - buffer;
      REXLOG_INFO("[faceoff-state] kind=archive X={} R={} hash={:016x} take_tick={} source={}", c.x, c.r,
                  Fnv(static_cast<const uint8_t*>(REX_RAW_ADDR(buffer)), loaded_used), loaded_tick, loaded_source);
    } else {
      REXLOG_INFO("[faceoff-state] kind=archive X={} R={} hash=unavailable take_tick={} source={} valid=0", c.x,
                  c.r, loaded_tick, loaded_source);
    }
    SendLineupAt(base, relay_port, c.x);
  }
  if (!g_dir.empty()) {
    const std::string path = g_dir + "\\c1_" + std::to_string(c.x) + "_s" + std::to_string(slot) + ".bin";
    std::thread([path, out = std::move(out)] {
      // Written then renamed, so a reader never sees half a file.
      const std::string tmp = path + ".tmp";
      if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
      }
    }).detach();
  }
  if (relay_port) ScalesAtRestore(ctx, base);
  __imp__sub_8341C8C8(ctx, base);
}

// Faceoff phase 1 places the seven current on-ice skaters per team. Read the phase before
// calling through, then take the diagnostic snapshot only after the game's placement returns.
//
// The placement (sub_833CFFF8 -> sub_833CFBE0) pushes a skater out from the dot by his height scale,
// float[u32[player + 0xB0] + 0x1C] (sub_8330BB80: height in inches 67-81 / 73), which the C1 archive
// does not hold. Presentation events (sub_83482830, sub_8351A7D0) and the faceoff's own draw
// (sub_833DF850) rewrite that word, so copies that skipped the opening's STORYTELLER at different
// records placed the same skaters differently from byte-identical archives (prod game 5119,
// 2026-11-27: three wingers at x1.0411 / x1.0273 = 76/73, 75/73 on one copy, on the spot on the
// other; the relay saw the split at the next checkpoint). Online (players and spectators), every
// on-ice skater's scale is set from his height (what the game's own writers set) before the
// placement, on every copy.
// NHL_FACEOFF_SCALE=0 leaves them alone.
namespace {
// Rig only (NHL_TEST_FACEOFF_SCALE=<scale>[@<profile name>]): at the first phase 1 this copy (the one
// signed in as that NHL_PROFILE_NAME, or every copy) sets team 0's first on-ice skater's scale to that
// value, as a skipped presentation left prod's copies apart.
void TestSkewScale(uint8_t* base) {
  static const float skew = [] {
    const char* v = std::getenv("NHL_TEST_FACEOFF_SCALE");
    if (!v) return 0.f;
    const std::string s = v;
    const size_t at = s.find('@');
    const char* me = std::getenv("NHL_PROFILE_NAME");
    if (at != std::string::npos && (!me || s.substr(at + 1) != me)) return 0.f;
    return float(std::atof(s.substr(0, at).c_str()));
  }();
  static bool done = false;
  if (skew <= 0 || done) return;
  uint32_t ts = 0;
  if (!ReadU32(base, kTeamStrategy, ts) || !GuestReadable(base, ts + 0x1A8, 28)) return;
  for (uint32_t position = 0; position < 7; ++position) {
    const uint32_t player = REX_LOAD_U32(ts + 0x1A8 + position * 4);
    if (!GuestReadable(base, player, 0xB4) || REX_LOAD_U32(player + 40) == 1) continue;
    const uint32_t scale = REX_LOAD_U32(player + 0xB0);
    if (!GuestReadable(base, scale + 0x1C, 4)) continue;
    uint32_t bits = 0;
    std::memcpy(&bits, &skew, 4);
    REX_STORE_U32(scale + 0x1C, bits);
    done = true;
    REXLOG_WARN("[faceoff-state] test: object {} scale set to {:.4f}", ObjectIndex(base, player), skew);
    return;
  }
}

void CanonicalScales(PPCContext& ctx, uint8_t* base, uint32_t stream_index) {
  TestSkewScale(base);
  if (!g_set_scales) return;
  std::string changed;
  for (uint32_t team = 0; team < 2; ++team) {
    uint32_t ts = 0;
    if (!ReadU32(base, kTeamStrategy + team * 4, ts) || !GuestReadable(base, ts + 0x1A8, 28)) continue;
    for (uint32_t position = 0; position < 7; ++position) {
      const uint32_t player = REX_LOAD_U32(ts + 0x1A8 + position * 4);
      changed += SetScale(ctx, base, player, ObjectIndex(base, player));
    }
  }
  if (!changed.empty()) REXLOG_INFO("[faceoff-state] kind=scale R={} set from height:{}", stream_index, changed);
}
}  // namespace

extern "C" REX_FUNC(sub_833DEAE0) {
  uint32_t phase = 0;
  const bool relay_player = nhl::observer::RelayPort() != 0 && !nhl::observer::On();
  const bool phase1 = relay_player && ReadU32(base, kAD + 0x48, phase) && phase == 1;
  const uint32_t stream_index = nhl::probe::StreamIndex();
  static bool logged = false;
  static uint32_t last_stream_index = 0;
  const bool log_after = phase1 && (!logged || stream_index != last_stream_index);
  // Spectators replay the same input stream, so they set the same scales (the placement logs
  // after the call stay player-only).
  const bool lockstep = nhl::observer::RelayPort() != 0 || nhl::observer::On();
  uint32_t any_phase = 0;
  if (lockstep && ReadU32(base, kAD + 0x48, any_phase) && any_phase == 1) CanonicalScales(ctx, base, stream_index);
  if (!nhl::arcade::Restart(ctx, base)) __imp__sub_833DEAE0(ctx, base);
  if (log_after) {
    logged = true;
    last_stream_index = stream_index;
    LogFaceoffState(base, stream_index);
  }
}
