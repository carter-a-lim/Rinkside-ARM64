// Observer feeder (spec 6.3, r8 "Decode and merge"): the relay's TICK frames become the merged
// 0xFC records a player's copy would push into the OnlineControllerUpdateQueue (OCUQ).
//
// A stream thread holds the TCP link to the relay (NHL_OBSERVER_STREAM): it sends the hello
// "RSOBS 1 <token>\n", waits for "OK", then parses frames into a queue. It never touches guest
// memory. The game thread takes the frames in the merge hook (sub_8313EA38, which runs in the
// net pump once StartMatch has installed the OCUQ):
// - per relay slot, SlotRules (observer.h) picks the wire bytes or the drop;
// - wire bytes are decoded (sub_831454F8) and unpacked (sub_83145230) against a feeder-owned
//   previous-state record per game index, as the QueueManager handler sub_8313E540 does; a drop
//   is a zeroed record with byte3 = 2 and drop mask +0xA = 1 << game index (r8 finding 15);
// - while every QueueManager slot (QM+0x4C[i] != -1, i < QM+0x44) has a record queued, the
//   first is the base and the others fold in with sub_831456F0, in slot order, as the stock
//   merge does; byte3 = 2 and the record goes through the OCUQ push (vfn 0x14, sub_8313DA90).
// Records start zeroed, never from sub_8313A500, which marks this copy's own slot valid (the
// phantom entry, r8 finding 8).
//
// Mid-match join (contract C3): the relay sends the whole match from its first TICK, then
// live frames held back by the game's delay, and a LIVE frame (the newest tick it may send)
// once a second. Frames are decoded only as the merge needs them, so a long backlog costs
// neither a stall nor memory. While the sim is more than 2 s behind LIVE the guest clock runs
// x8 (rex::chrono::Clock, as shared/app/fast_boot.cpp on exp/launch-speed) and the render thread is
// slightly throttled; it is back at x1 within 1 s of LIVE. The OCUQ never holds more than kMaxAhead
// records (plan 6.1 fallback; its own capacity is 400, r8 finding 9).
//
// End of match (r8 finding 25, open question 9): at the end-of-match switch (facade+0xCC == 9)
// players' copies stop the merge (QM+0x40 = 1) and push their own records straight into the
// OCUQ; the relay gets no more input. The observer does the same with empty records, so its
// sim plays on to the final horn and the stock post-game.
//
// Self-check (spec 6.3): a decoded input with byte1 bit 0x80 carries sync records after its
// first d[0] bytes, up to the decoded length (sub_832107D8, called by the stock handler
// sub_8313E540 with the decoder's return value). They are compared with the records this
// copy's sim makes (sub_8320EDB0) by game time.

#ifdef __APPLE__
#include "shared/app/macos/stream.h"
#else
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/chrono/clock.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "online/client/spectating/midjoin_pro.h"
#include "online/client/spectating/observer.h"
#include "online/client/spectating/team_records.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/social/chat.h"
#include "online/client/spectating/observer_modes.h"  // G2

REX_EXTERN(__imp__sub_83367988);

namespace {

using nhl::observer::Contribution;
using nhl::observer::SlotRules;
using nhl::observer::SyncCheck;
using nhl::observer::SyncMismatch;
using nhl::observer::SyncRecord;
using nhl::observer::TickFrame;

constexpr uint32_t kOcuq = 0x83C17054;    // u32: the OCUQ
constexpr uint32_t kOcuqFrames = 0x10;    // OCUQ: queued frames (2 per record)
constexpr uint32_t kFacade = 0x83C175CC;  // u32: the 'OnlineGame' facade
constexpr uint32_t kFacadeQm = 0x10, kFacadeState = 0xCC;
constexpr uint32_t kMatchOver = 9;        // facade state at the end-of-match switch (sub_83149130)
constexpr uint32_t kQmStopped = 0x40;     // QM byte: merge stopped (0x831429BC)
constexpr uint32_t kRecord = 0xFC;        // merged record size
constexpr uint32_t kQmCount = 0x44, kQmSlots = 0x4C;
constexpr uint32_t kMaxWire = 0x200;
constexpr uint32_t kLogEvery = 300;
constexpr uint32_t kMaxAhead = 600;       // records queued in the OCUQ, at most
constexpr size_t kDepth = 32;             // decoded records kept ready per slot
constexpr uint32_t kIdleFrames = 4;       // end of match: keep this many frames queued
constexpr double kFastScale = 8.0;
// Per render frame while fast. The sim steps a bounded number of records per rendered frame (one in a
// stoppage), so the sleep must leave more than 30 frames a second even on a loaded PC: at 50 ms a
// joiner's copy replayed a stoppage at 13 records a second and fell further behind live (2026-12-20).
constexpr auto kThrottle = std::chrono::milliseconds(4);

// Stream thread -> game thread.
std::mutex g_mutex;
std::deque<TickFrame> g_frames;
std::deque<nhl::observer::LobbyFrame> g_lobby;  // C3b, in stream order
std::vector<uint8_t> g_snap;                    // the newest faceoff checkpoint (SNAP), by its X
std::map<uint32_t, std::vector<uint8_t>> g_snaps;  // the last kSnapsKept, by X (the restore's agreement)
constexpr size_t kSnapsKept = 16;
std::vector<std::pair<uint8_t, std::string>> g_owners;  // OWNER frames since the last TICK
std::atomic<uint32_t> g_live{0};

// A checkpoint's X (online/client/spectating/c1.h: "RSC1", version, X, ...).
uint32_t SnapX(const std::vector<uint8_t>& c) {
  return c.size() < 12 ? 0 : uint32_t(c[8]) | uint32_t(c[9]) << 8 | uint32_t(c[10]) << 16 | uint32_t(c[11]) << 24;
}

// Game thread only.
using Record = std::array<uint8_t, kRecord>;
struct Queued {
  Record r;
  uint32_t n = 0;  // the relay tick it came from
};
SlotRules g_rules;
std::array<std::deque<Queued>, 12> g_queue;
std::array<int32_t, 12> g_map;
std::array<int32_t, 12> g_left;  // by relay slot: the game index of the player who left it, -1 none
uint32_t g_pushed_n = 0;  // relay tick of the last record pushed
bool g_over = false;
bool g_started = false;  // a StartMatch has installed the OCUQ
std::atomic<bool> g_fast{false};

// Sim thread (own records) and game thread (players'): under g_sync_mutex.
std::mutex g_sync_mutex;
SyncCheck g_sync;
uint64_t g_mismatches = 0;
std::atomic<bool> g_apart{false};  // OutOfStep()
// Guest scratch: 12 previous-state records, then decode, unpack, merge and wire buffers.
uint32_t g_mem = 0;
constexpr uint32_t kPrev = 0, kDecode = 12 * 0x100, kOut = kDecode + 0x200, kMerge = kOut + 0x100,
                   kFoldA = kMerge + 0x100, kWire = kFoldA + 0x100, kMemSize = kWire + kMaxWire;
uint64_t g_records = 0, g_frames_done = 0;
bool g_stuck_logged = false;

bool ParseAddress(const char* text, sockaddr_in& out) {
  std::string s = text ? text : "";
  const size_t colon = s.rfind(':');
  if (colon == std::string::npos) return false;
  out = {};
  out.sin_family = AF_INET;
  out.sin_port = htons(uint16_t(std::atoi(s.c_str() + colon + 1)));
  return inet_pton(AF_INET, s.substr(0, colon).c_str(), &out.sin_addr) == 1 && out.sin_port;
}

bool ReadExact(SOCKET s, uint8_t* p, size_t n) {
  while (n) {
    const int got = recv(s, reinterpret_cast<char*>(p), int(n), 0);
    if (got <= 0) return false;
    p += got;
    n -= size_t(got);
  }
  return true;
}

// The current stream: a new one (or a stop) bumps the generation, closes the socket, and the
// old thread drops whatever it still reads.
std::atomic<uint32_t> g_gen{0};
std::mutex g_socket_mutex;
SOCKET g_socket = INVALID_SOCKET;

bool Current(uint32_t gen) { return g_gen.load() == gen; }

// Keeps `s` as the stream's socket unless a stop came first.
bool Own(uint32_t gen, SOCKET s) {
  std::lock_guard lock(g_socket_mutex);
  if (!Current(gen)) return false;
  g_socket = s;
  return true;
}

// Connects and sends the hello until the relay answers OK; then reads frames until EOF.
void StreamThread(uint32_t gen, std::string target, std::string token, bool wait) {
  if (wait) std::this_thread::sleep_for(std::chrono::seconds(5));  // started at static init: let logging start
#ifndef __APPLE__
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
  sockaddr_in relay{}, local{};
  if (!ParseAddress(target.c_str(), relay) || token.empty()) {
    REXLOG_ERROR("[observer] a stream address (ip:port) and a token are needed: no input stream");
    return;
  }
  const char* local_ip = std::getenv("NHL_ONLINE_IP");
  const bool bind_local = local_ip && inet_pton(AF_INET, local_ip, &local.sin_addr) == 1;
  local.sin_family = AF_INET;
  const std::string hello = "RSOBS 1 " + token + "\n";

  while (Current(gen)) {
#ifdef __APPLE__
    SOCKET s = StreamSocket();
#else
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
    if (!Own(gen, s)) {
      closesocket(s);
      return;
    }
#ifdef __APPLE__
    StreamTimeout(s, SO_RCVTIMEO, 5000);
#else
    const DWORD hello_timeout_ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&hello_timeout_ms), sizeof hello_timeout_ms);
#endif
    std::string answer;
    bool ok = false;
    if ((!bind_local || bind(s, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0) &&
        connect(s, reinterpret_cast<sockaddr*>(&relay), sizeof relay) == 0 &&
        send(s, hello.data(), int(hello.size()), 0) == int(hello.size())) {
      char c;
      while (answer.size() < 64 && recv(s, &c, 1, 0) == 1 && c != '\n') answer += c;
      ok = answer == "OK";
    }
    if (!ok) {
      if (Current(gen)) REXLOG_WARN("[observer] stream {}: {}", target, answer.empty() ? "no answer" : answer);
      if (Own(gen, INVALID_SOCKET)) closesocket(s);
      std::this_thread::sleep_for(std::chrono::seconds(2));
      continue;
    }
    REXLOG_INFO("[observer] stream {} open", target);
#ifdef __APPLE__
    StreamTimeout(s, SO_RCVTIMEO, 0);
#else
    const DWORD none = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&none), sizeof none);
#endif
    std::vector<uint8_t> buf;
    uint64_t frames = 0;
    {
      std::lock_guard lock(g_mutex);
      g_owners.clear();
    }
    nhl::midjoin::ClearOwners();
    for (;;) {
      uint8_t len_bytes[4];
      if (!ReadExact(s, len_bytes, 4)) break;
      const uint32_t len = uint32_t(len_bytes[0]) | uint32_t(len_bytes[1]) << 8 | uint32_t(len_bytes[2]) << 16 |
                           uint32_t(len_bytes[3]) << 24;
      if (len == 0 || len > (1u << 20)) break;
      buf.resize(len);
      if (!ReadExact(s, buf.data(), len)) break;
      uint32_t live = 0;
      nhl::observer::LobbyFrame lobby;
      TickFrame f;
      std::lock_guard lock(g_mutex);
      if (!Current(gen)) break;
      if (nhl::observer::ParseLive(buf.data(), len, live)) {
        g_live.store(live, std::memory_order_relaxed);
      } else if (nhl::observer::ParseLobby(buf.data(), len, lobby)) {
        g_lobby.push_back(std::move(lobby));
      } else if (nhl::observer::ParseTick(buf.data(), len, f)) {
        ++frames;
        f.owners = std::exchange(g_owners, {});
        g_frames.push_back(std::move(f));
      } else if (buf[0] == 4 && len >= 13) {
        // The relay sends the newest first, then each again in the log: keep the newest.
        std::vector<uint8_t> snap(buf.begin() + 1, buf.end());
        if (!g_snaps.count(SnapX(snap))) {
          g_snaps[SnapX(snap)] = snap;
          if (g_snaps.size() > kSnapsKept) g_snaps.erase(g_snaps.begin());
        }
        if (g_snap.empty() || SnapX(snap) > SnapX(g_snap)) {
          REXLOG_INFO("[observer] stream checkpoint for record {} ({} bytes)", SnapX(snap), snap.size());
          g_snap = std::move(snap);
        }
      } else if (buf[0] == 5 && len > 2) {
        g_owners.emplace_back(buf[1], std::string(buf.begin() + 2, buf.end()));
      } else if (buf[0] == 6 && len > 2 && len >= 2u + buf[1]) {
        nhl::midjoin::KeepPro(std::string(buf.begin() + 2, buf.begin() + 2 + buf[1]), {buf.begin() + 2 + buf[1], buf.end()});
      } else if (buf[0] == 7) {
        REXLOG_INFO("[observer] stream team records ({} bytes)", len - 1);
        nhl::observer::KeepTeamRecords({buf.begin() + 1, buf.end()});
      } else if (buf[0] <= 6) {
        REXLOG_WARN("[observer] malformed frame type {} ({} bytes)", buf[0], len);
      }
    }
    // A reconnect would replay the match from its start, so the stream ends here.
    REXLOG_WARN("[observer] stream closed after {} frames{}", frames, Current(gen) ? ": no more input" : " (stopped)");
    if (Own(gen, INVALID_SOCKET)) closesocket(s);
    return;
  }
}
// Calls a guest function with its own frame below the caller's stack.
PPCContext GuestCall(PPCContext& ctx, uint8_t* base) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  return c;
}

SyncRecord LoadSync(uint8_t* base, uint32_t p) {
  return {REX_LOAD_U8(p), REX_LOAD_U32(p + 4), REX_LOAD_U32(p + 8)};
}

void LogMismatches(const std::vector<SyncMismatch>& found, uint64_t compared) {
  for (const SyncMismatch& m : found) {
    // Once a copy drifts every record differs: the first few, then one in 100.
    if (++g_mismatches <= 20 || g_mismatches % 100 == 0)
      REXLOG_WARN("[observer] sync mismatch idx={} relay slot {}: mine tag {} state {:#x}, theirs tag {} state "
                  "{:#x} ({} mismatches in {} compared)",
                  m.mine.time, m.slot, m.mine.tag, m.mine.state, m.theirs.tag, m.theirs.state, g_mismatches,
                  compared);
  }
  static uint64_t next = 100;  // then every 500
  if (compared >= next) {
    next = compared + 500;
    REXLOG_INFO("[observer] self-check: {} records compared, {} differed", compared, g_mismatches);
  }
}

// The decoded input at g_mem + kDecode, `size` bytes: its sync records, if it carries any.
void CheckTail(uint8_t* base, uint8_t slot, uint32_t size) {
  const uint32_t d = g_mem + kDecode;
  const uint32_t head = REX_LOAD_U8(d);
  if (!(REX_LOAD_U8(d + 1) & 0x80) || size > 0x200 || size <= head) return;
  std::lock_guard lock(g_sync_mutex);
  for (uint32_t p = d + head; p + 12 <= d + size; p += 12) {
    const auto found = g_sync.Player(slot, LoadSync(base, p));
    LogMismatches(found, g_sync.Compared());
  }
}

// The longest slot queue before the current frame's inputs went in (ApplyFrame).
size_t g_blanks = 0;
// Live join: the pre-game record the sim is parked on (JoinAct::kPushAgain), and the game indices
// whose human left in the records dropped on the way to the starting checkpoint (PushEarlyDrops).
Record g_parked{};
uint32_t g_early_drops = 0;
uint32_t g_skipped_drops = 0;  // whose human left in a pause's records (JoinAct::kSkip): leaves in the next one
uint32_t g_gone = 0;  // of those, all so far: the merge no longer waits for them
int g_admit_logs = 0;  // midjoin: the first merges with a joined slot

void Queue(PPCContext& ctx, uint8_t* base, const Contribution& in, uint32_t n) {
  int32_t g = in.slot < 12 ? g_map[in.slot] : -1;
  // A player who joined the match in progress (midjoin.cpp): live from this tick, behind one
  // blank record for each earlier tick the other queues still hold.
  if (g < 0 && in.slot < 12 && !in.drop) {
    g = nhl::midjoin::FeedAdmit(ctx, base, in.slot, g_left[in.slot]);
    if (g >= 0 && g < 12) {
      g_map[in.slot] = g;
      g_left[in.slot] = -1;
      g_gone &= ~(1u << g);
      g_queue[g].clear();
      std::memset(REX_RAW_ADDR(g_mem + kPrev + 0x100 * uint32_t(g)), 0, 0x100);
      Queued blank{{}, 0};
      blank.r[0] = 0xFC;
      blank.r[3] = 2;
      blank.r[4] = uint8_t(g);
      // Each with its round's tick: a round's is read from its lowest slot, which a leaver's can be. At 0
      // the copy took itself for a whole match behind and ran at x8 (run ch3 2026-12-21).
      for (size_t i = 0; i < g_blanks; ++i) {
        blank.n = n - uint32_t(g_blanks - i);
        g_queue[g].push_back(blank);
      }
    }
  }
  if (g < 0 || g >= 12) {
    static bool logged = false;
    if (!logged) REXLOG_WARN("[observer] relay slot {} has no game index: its input is ignored", in.slot);
    logged = true;
    return;
  }
  Queued q{{}, n};
  Record& r = q.r;
  if (in.drop) {
    r[3] = 2;
    r[0xA] = uint8_t((1u << g) >> 8);
    r[0xB] = uint8_t(1u << g);
    REXLOG_INFO("[observer] relay slot {} (game index {}) dropped at tick {}", in.slot, g, n);
    g_map[in.slot] = -1;
    g_left[in.slot] = g;
  } else {
    if (in.bytes.size() > kMaxWire) {
      REXLOG_WARN("[observer] {}-byte input from slot {} skipped", in.bytes.size(), in.slot);
      return;
    }
    std::memcpy(REX_RAW_ADDR(g_mem + kWire), in.bytes.data(), in.bytes.size());
    std::memset(REX_RAW_ADDR(g_mem + kDecode), 0, 0x200);
    std::memset(REX_RAW_ADDR(g_mem + kOut), 0, 0x100);
    PPCContext c = GuestCall(ctx, base);
    c.r3.u64 = g_mem + kDecode;
    c.r4.u64 = g_mem + kWire;
    c.r5.u64 = in.bytes.size();
    sub_831454F8(c, base);
    // Read before the unpack; the stock handler reads it after (HYPOTHESIS: the unpack
    // does not write the decoded buffer).
    CheckTail(base, in.slot, c.r3.u32);
    c.r3.u64 = g_mem + kDecode;
    c.r4.u64 = g_mem + kPrev + 0x100 * uint32_t(g);
    c.r5.u64 = g_mem + kOut;
    sub_83145230(c, base);
    std::memcpy(r.data(), REX_RAW_ADDR(g_mem + kOut), kRecord);
    // midjoin (rig): what a joined slot sends, every 60 relay ticks: its position mask and pads.
    if (nhl::midjoin::Playing() && n % 60 == 0) {
      std::string pads;
      for (size_t i = 0x6C; i < 0x6C + 0x30; ++i) pads += fmt::format("{:02x}", r[i]);
      REXLOG_INFO("[midjoin] slot {} tick {}: mask {:02x}{:02x} flags {:02x}{:02x}{:02x}{:02x} pads {}", g, n, r[6], r[7], r[0xC + 8 * g],
                  r[0xD + 8 * g], r[0xE + 8 * g], r[0xF + 8 * g], pads);
    }
  }
  g_queue[g].push_back(q);
}

// Takes one frame from the stream; false when none may be taken now.
bool ApplyFrame(PPCContext& ctx, uint8_t* base, uint32_t qm) {
  TickFrame f;
  {
    std::lock_guard lock(g_mutex);
    if (g_frames.empty()) return false;
    // A leaver's slot with its next player: only once the sim has made the leaving, whose record it may
    // still have ahead of it (up to kMaxAhead of them while it catches up). It would close the slot again.
    for (const nhl::observer::TickEntry& e : g_frames.front().entries)
      if (e.slot < 12 && g_map[e.slot] < 0 && g_left[e.slot] >= 0 &&
          int32_t(REX_LOAD_U32(qm + kQmSlots + 4 * uint32_t(g_left[e.slot]))) != -1 &&
          !nhl::midjoin::FeedSkips(uint32_t(g_left[e.slot])))
        return false;
    f = std::move(g_frames.front());
    g_frames.pop_front();
  }
  ++g_frames_done;
  // G2: Versus/HUT take the 2-player comm's rules (observer_versus.cpp).
  const bool pair = nhl::observer::PairComm(base);
  g_blanks = 0;
  for (const auto& q : g_queue) g_blanks = std::max(g_blanks, q.size());
  for (const auto& [slot, join] : f.owners) nhl::midjoin::NoteOwner(slot, join);
  for (const nhl::observer::TickEntry& e : f.entries)
    if (e.slot < 12 && g_map[e.slot] < 0) {
      nhl::midjoin::JoinerStart(ctx, base, g_left[e.slot]);  // the joiner's copy: the relay lists its slot
      break;
    }
  for (const Contribution& c : pair ? nhl::observer::ApplyPair(f) : g_rules.Apply(f)) Queue(ctx, base, c, f.n);
  return true;
}

}  // namespace
uint32_t nhl::observer::LiveTick() { return g_live.load(std::memory_order_relaxed); }
namespace {

uint32_t QueuedRecords(uint8_t* base, uint32_t ocuq) { return REX_LOAD_U32(ocuq + kOcuqFrames) / 2; }

// C3b: hands over the stream's lobby messages up to relay tick `sim` (all of them with
// `all`), in stream order. Released when the sim has reached the message's tick, not when its
// record was pushed: the OCUQ can hold hundreds of records, and a player applies a lobby
// message as it arrives, a few records after the round's input.
void ReleaseLobby(uint32_t sim, bool all) {
  std::deque<nhl::observer::LobbyFrame> ready;
  {
    std::lock_guard lock(g_mutex);
    while (!g_lobby.empty() && (all || g_lobby.front().n <= sim)) {
      ready.push_back(std::move(g_lobby.front()));
      g_lobby.pop_front();
    }
  }
  for (auto& m : ready) {
    REXLOG_INFO("[observer] stream lobby message: tick {}, relay slot {}, {} bytes, sim at {}", m.n, m.slot,
                m.bytes.size(), sim);
    nhl::observer::InjectLobby(std::move(m.bytes));
  }
}

// NHL_TEST_SLOW_PC=<seconds> (rigs): this copy never catches up, and gives up after that long.
int SlowTest() {
  static const int n = [] { const char* v = std::getenv("NHL_TEST_SLOW_PC"); return v ? std::atoi(v) : 0; }();
  return n;
}

void SetFast(bool fast) {
  if (g_fast.exchange(fast) == fast) return;
  rex::chrono::Clock::set_guest_time_scalar(fast && !SlowTest() ? kFastScale : 1.0);
  REXLOG_INFO("[observer] guest clock x{} (relay tick {}, live {})", fast ? kFastScale : 1.0, g_pushed_n,
              g_live.load(std::memory_order_relaxed));
}

// RequestLeave in the match: one record that drops every QueueManager slot, as if every player
// had disconnected (r8 findings 13 and 15). The peek's drop handler then finds no humans, stops
// the merge and shuts the comm; FeedIdle keeps the sim ticking to the stock end.
bool g_leave_sent = false;
void PushLeave(PPCContext& ctx, uint8_t* base, uint32_t ocuq, const std::vector<uint32_t>& slots) {
  SetFast(false);
  if (g_leave_sent) return;
  uint32_t mask = 0;
  for (uint32_t i : slots) mask |= 1u << i;
  const uint32_t r = g_mem + kMerge;
  std::memset(REX_RAW_ADDR(r), 0, kRecord);
  REX_STORE_U8(r, 0xFC);
  REX_STORE_U8(r + 3, 2);
  REX_STORE_U16(r + 0xA, uint16_t(mask));
  PPCContext c = GuestCall(ctx, base);
  c.r3.u64 = ocuq;
  c.r4.u64 = r;
  sub_8313DA90(c, base);
  if (!(c.r3.u32 & 0xFF)) return;  // full: next time
  g_leave_sent = true;
  REXLOG_INFO("[observer] leaving: every player dropped locally (mask {:#x})", mask);
}

// A human who left before this copy's starting checkpoint: their drop is among the records it
// drops, but its sim must still make it (the queue marked gone, the lineup entry the CPU's), or the
// merge waits for that slot for good. Pushed on the record the sim is parked on, now. False while the
// OCUQ is full.
bool PushEarlyDrops(PPCContext& ctx, uint8_t* base, uint32_t ocuq) {
  const uint32_t r = g_mem + kMerge;
  std::memcpy(REX_RAW_ADDR(r), g_parked.data(), kRecord);
  REX_STORE_U8(r, 0xFC);
  REX_STORE_U8(r + 3, 2);
  for (uint32_t i = 0; i < 12; ++i)
    if (g_early_drops & (1u << i)) std::memset(REX_RAW_ADDR(r + 0xC + 8 * i), 0, 8);
  REX_STORE_U16(r + 0xA, uint16_t(g_early_drops));
  PPCContext c = GuestCall(ctx, base);
  c.r3.u64 = ocuq;
  c.r4.u64 = r;
  sub_8313DA90(c, base);
  if (!(c.r3.u32 & 0xFF)) return false;
  REXLOG_INFO("[observer] left before this copy's checkpoint: mask {:#x} dropped now", g_early_drops);
  g_early_drops = 0;
  return true;
}

}  // namespace

namespace nhl::observer {

void StopStream() {
  std::lock_guard lock(g_socket_mutex);
  g_gen.fetch_add(1);
  if (g_socket != INVALID_SOCKET) closesocket(g_socket);  // unblocks the thread's recv
  g_socket = INVALID_SOCKET;
}

void StartStream(const std::string& token, const std::string& relay, bool wait) {
  StopStream();
  // The start-up path runs at static init, before this file's queues are built; they are empty then.
  if (!wait) {
    std::lock_guard lock(g_mutex);
    g_frames.clear();
    g_lobby.clear();
    g_snap.clear();
    g_snaps.clear();
    g_live.store(0);
    KeepTeamRecords({});
  }
  g_started = g_over = g_leave_sent = false;  // HYPOTHESIS: called on the thread that runs the feeder (the net pump's)
  std::thread(StreamThread, g_gen.load(), relay, token, wait).detach();
}

void SetSlotMap(const std::array<int32_t, 12>& map) {
  g_map = map;
  g_left.fill(-1);
}

bool OutOfStep() { return g_apart.load(); }

void InStep() {
  std::lock_guard lock(g_sync_mutex);
  g_sync.Restart();
  g_apart = false;
}

std::vector<uint8_t> NewestSnap() {
  std::lock_guard lock(g_mutex);
  return g_snap;
}

std::vector<uint8_t> SnapFor(uint32_t x, uint32_t& newest) {
  std::lock_guard lock(g_mutex);
  newest = g_snap.empty() ? 0 : SnapX(g_snap);
  const auto it = g_snaps.find(x);
  return it == g_snaps.end() ? std::vector<uint8_t>{} : it->second;
}

void NormalSpeed() { SetFast(false); }

bool CatchingUp() { return g_fast.load(std::memory_order_relaxed); }

bool SendJoinReady() {
  std::lock_guard lock(g_socket_mutex);
  if (g_socket == INVALID_SOCKET) return false;
  const char j = 'J';
  return send(g_socket, &j, 1, 0) == 1;
}

bool SendOwnPro(std::vector<uint8_t> player, const nhl::midjoin::Controls& controls) {
  // 'P', u16 length, the player (none without a created one), his control settings (KeepPro takes them apart).
  player.insert(player.end(), controls.begin(), controls.end());
  std::string message = "P";
  message += char(uint8_t(player.size()));
  message += char(uint8_t(player.size() >> 8));
  message.append(player.begin(), player.end());
  std::lock_guard lock(g_socket_mutex);
  if (g_socket == INVALID_SOCKET) return false;
  return send(g_socket, message.data(), int(message.size()), 0) == int(message.size());
}

bool SendSeatRequest(const std::string& seat) {
  // 'S', u8 n, n bytes: ask for an open position ("H:RW"); n = 0 withdraws the request (the
  // relay passes it to Blaze, online/zamboni/ZamboniDedicated/ObserverStream.cs).
  if (seat.size() > 16) return false;
  std::string message = "S";
  message += char(seat.size());
  message += seat;
  std::lock_guard lock(g_socket_mutex);
  if (g_socket == INVALID_SOCKET) return false;
  if (send(g_socket, message.data(), int(message.size()), 0) != int(message.size())) return false;
  nhl::midjoin::SeatAsked();
  return true;
}

void ResetFeed() {
  g_rules.Reset();
  ResetPair();  // G2: Versus/HUT rules (observer_versus.cpp)
  for (auto& q : g_queue) q.clear();
  g_records = g_frames_done = 0;
  g_pushed_n = 0;
  NoteBehind(0);
  g_stuck_logged = g_over = false;
  g_early_drops = g_skipped_drops = g_gone = 0;
  g_started = true;
  JoinReset();
  {
    std::lock_guard lock(g_sync_mutex);
    g_sync.Reset();
    g_apart = false;
    g_mismatches = 0;
  }
  if (!g_mem) {
    g_mem = REX_KERNEL_MEMORY()->SystemHeapAlloc(kMemSize);
    if (!g_mem) Abort("no guest memory for the feeder");
  }
  if (g_mem) std::memset(REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(g_mem), 0, kMemSize);
  std::lock_guard lock(g_mutex);
  REXLOG_INFO("[observer] feeder reset at StartMatch, {} frames waiting, live tick {}", g_frames.size(),
              g_live.load(std::memory_order_relaxed));
}

void FeedMerge(PPCContext& ctx, uint8_t* base, uint32_t qm) {
  if (!g_mem) return;
  const uint32_t ocuq = REX_LOAD_U32(kOcuq);
  const uint32_t count = std::min<uint32_t>(REX_LOAD_U32(qm + kQmCount), 12), epoch = nhl::midjoin::FeedEpoch();
  std::vector<uint32_t> slots;
  for (uint32_t i = 0; i < count; ++i)
    if (!(g_gone & (1u << i)) && !nhl::midjoin::FeedSkips(i) && int32_t(REX_LOAD_U32(qm + kQmSlots + 4 * i)) != -1) slots.push_back(i);
  if (slots.empty() || !ocuq) return;
  if (LeaveRequested()) return PushLeave(ctx, base, ocuq, slots);
  auto shortest = [&] {
    size_t n = SIZE_MAX;
    for (uint32_t i : slots) n = std::min(n, g_queue[i].size());
    return n;
  };

  for (;;) {
    if (g_early_drops && !PushEarlyDrops(ctx, base, ocuq)) break;
    while (shortest() < kDepth && ApplyFrame(ctx, base, qm)) {
    }
    // A slot joined in those frames (midjoin.cpp FeedAdmit): its queue was padded to the others'
    // depth, so nothing may be merged without it. The next pass takes it in.
    if (nhl::midjoin::FeedEpoch() != epoch) break;
    if (shortest() == 0 || QueuedRecords(base, ocuq) >= kMaxAhead) break;

    const uint32_t merged = g_mem + kMerge, a = g_mem + kFoldA, b = g_mem + kOut;
    std::memcpy(REX_RAW_ADDR(merged), g_queue[slots[0]].front().r.data(), kRecord);
    uint32_t mask = 1u << slots[0];
    bool stuck = false;
    for (size_t k = 1; k < slots.size() && !stuck; ++k) {
      std::memcpy(REX_RAW_ADDR(a), REX_RAW_ADDR(merged), kRecord);
      std::memcpy(REX_RAW_ADDR(b), g_queue[slots[k]].front().r.data(), kRecord);
      PPCContext c = GuestCall(ctx, base);
      c.r3.u64 = a;
      c.r4.u64 = b;
      c.r5.u64 = merged;
      sub_831456F0(c, base);
      if (!c.r3.u32) {
        // Overlapping position masks: the stock merge spins on these heads forever.
        if (!g_stuck_logged) REXLOG_ERROR("[observer] records overlap (slot {}): merging stopped", slots[k]);
        g_stuck_logged = stuck = true;
      }
      mask |= 1u << slots[k];
    }
    if (stuck) break;
    REX_STORE_U8(merged + 3, 2);
    // Live join (observer_join.cpp): the pre-game one record at a time, then nothing before X.
    const JoinAct act = JoinGate(base, g_queue[slots[0]].front().n, merged, QueuedRecords(base, ocuq));
    if (act == JoinAct::kHold) break;
    if (act == JoinAct::kDrop || act == JoinAct::kSkip) {
      uint32_t& drops = act == JoinAct::kSkip ? g_skipped_drops : g_early_drops;
      for (uint32_t i : slots) {
        if (REX_LOAD_U16(merged + 0xA) & (1u << i)) {
          drops |= 1u << i;
          nhl::midjoin::FeedForget(int32_t(i));  // came and left before the checkpoint: never seated here
        }
        g_queue[i].pop_front();
      }
      g_gone |= drops;
      std::erase_if(slots, [](uint32_t i) { return (g_gone >> i) & 1; });
      if (slots.empty()) break;
      continue;
    }
    if (g_skipped_drops) REX_STORE_U16(merged + 0xA, uint16_t(REX_LOAD_U16(merged + 0xA) | g_skipped_drops));
    PPCContext c = GuestCall(ctx, base);
    c.r3.u64 = ocuq;
    c.r4.u64 = merged;
    sub_8313DA90(c, base);
    if (!(c.r3.u32 & 0xFF)) break;  // full: the same heads go next time
    g_skipped_drops = 0;
    g_pushed_n = g_queue[slots[0]].front().n;
    if (slots.size() > 2 && g_admit_logs < 40) {
      ++g_admit_logs;
      REXLOG_INFO("[midjoin] feeder record {}: relay ticks{}", nhl::probe::StreamIndex(), [&] {
        std::string s;
        for (uint32_t i : slots) s += fmt::format(" {}:{}", i, g_queue[i].front().n);
        return s;
      }());
    }
    if (act == JoinAct::kPushAgain) {
      std::memcpy(g_parked.data(), REX_RAW_ADDR(merged), kRecord);
      continue;
    }
    for (uint32_t i : slots) g_queue[i].pop_front();
    if (++g_records % kLogEvery == 0) {
      std::lock_guard lock(g_mutex);
      REXLOG_INFO("[observer] record {}: slots {:#x}, tick {}, {} frames done, {} waiting, live {}", g_records, mask,
                  g_pushed_n, g_frames_done, g_frames.size(), g_live.load(std::memory_order_relaxed));
    }
  }

  // The sim's relay tick: the last pushed one, less what the OCUQ still holds.
  const uint32_t queued = QueuedRecords(base, ocuq);
  const uint32_t sim = g_pushed_n > queued ? g_pushed_n - queued : 0;
  if (g_pushed_n) ReleaseLobby(sim, false);
  NoteBehind(g_live.load(std::memory_order_relaxed) > sim ? g_live.load(std::memory_order_relaxed) - sim : 0);
  const uint32_t live = g_live.load(std::memory_order_relaxed) + (SlowTest() ? 300 : 0);
  SetFast(!g_over && FastForward(g_fast.load(), live, sim));
  // Live: the sim within a second of the newest tick the relay may send, at x1.
  // A slow PC can hold one to two seconds behind and get no closer: live too, once it has for ten seconds. It
  // waited for good before ("Almost there...", run cx3 2026-12-22).
  using Clock = std::chrono::steady_clock;
  static Clock::time_point near_since{}, fast_since{};
  const auto now = Clock::now();
  const bool going = g_pushed_n > 0 && !g_over;
  if (!going || live > sim + kFastFrom) near_since = {};
  else if (near_since == Clock::time_point{}) near_since = now;
  const bool holds = near_since != Clock::time_point{} && now - near_since > std::chrono::seconds(10);
  nhl::midjoin::OnFeed(ctx, base, going && ((!g_fast.load() && live <= sim + 30) || holds));
  // And one that falls further behind says so and leaves, instead of a card that never goes.
  if (!going || !g_fast.load() || holds) fast_since = {};
  else if (fast_since == Clock::time_point{}) fast_since = now;
  if (fast_since != Clock::time_point{} && now - fast_since > std::chrono::seconds(SlowTest() ? SlowTest() : 240)) {
    fast_since = {};
    if (nhl::midjoin::Playing() || (FromWebsiteWatch() && !nhl::midjoin::WantsSeat())) return;
    REXLOG_WARN("[observer] still {} records behind after four minutes: leaving", live > sim ? live - sim : 0);
    nhl::chat::PostMatchNotice("This PC could not catch up", "You left the match. Close other programs and try again");
    RequestLeave();
  }
}

void FeedIdle(PPCContext& ctx, uint8_t* base) {
  const uint32_t facade = REX_LOAD_U32(kFacade);
  const uint32_t qm = facade ? REX_LOAD_U32(facade + kFacadeQm) : 0;
  const uint32_t ocuq = REX_LOAD_U32(kOcuq);
  if (!g_started || !qm || !ocuq || !g_mem) return;
  const uint32_t state = REX_LOAD_U32(facade + kFacadeState);
  if (state != kMatchOver && !REX_LOAD_U8(qm + kQmStopped)) return;
  if (!g_over) {
    g_over = true;
    std::lock_guard lock(g_mutex);
    REXLOG_INFO("[observer] match over (facade state {}, merge stopped {}) at relay tick {}, {} frames unused: "
                "empty records from here",
                state, REX_LOAD_U8(qm + kQmStopped), g_pushed_n, g_frames.size());
  }
  SetFast(false);
  ReleaseLobby(0, true);  // no more records: the rest (post-game traffic) goes now
  // As the players' sub_83142DF0 does at the switch: the merge stops for good.
  if (state == kMatchOver) REX_STORE_U8(qm + kQmStopped, 1);
  if (REX_LOAD_U32(ocuq + kOcuqFrames) >= kIdleFrames) return;
  const uint32_t r = g_mem + kMerge;
  std::memset(REX_RAW_ADDR(r), 0, kRecord);
  REX_STORE_U8(r, 0xFC);
  REX_STORE_U8(r + 3, 2);
  PPCContext c = GuestCall(ctx, base);
  c.r3.u64 = ocuq;
  c.r4.u64 = r;
  sub_8313DA90(c, base);
}

void NoteOwnSync(uint8_t* base, uint32_t record) {
  if (!On() || !record) return;
  std::lock_guard lock(g_sync_mutex);
  const auto found = g_sync.Own(LoadSync(base, record));
  LogMismatches(found, g_sync.Compared());
  // Records come every 10 ticks counted from the last restore: a copy a tick off makes them at other
  // game times, and none is ever compared (run t1 2026-12-20 passed as in step that way).
  // Ten in a row is about three seconds of play.
  if (g_sync.Apart() >= 10 && !g_apart.exchange(true)) REXLOG_WARN("[observer] out of step with the players");
  static uint32_t own = 0;
  static uint64_t compared = 0;
  if (g_sync.Compared() != compared) own = 0, compared = g_sync.Compared();
  if (++own == 60) {
    REXLOG_WARN("[observer] sync mismatch: 60 records in a row at game times no player has one for ({} compared before)",
                compared);
    g_apart = true;
  }
}

}  // namespace nhl::observer

// PlaybackUpdate (render task, once per render frame in a match): while the sim catches up, the
// render thread gives the sim a little of the CPU each frame.
extern "C" REX_FUNC(sub_83367988) {
  if (g_fast.load(std::memory_order_relaxed)) std::this_thread::sleep_for(kThrottle);
  __imp__sub_83367988(ctx, base);
}

