// Team Play sync snapshots: what makes one copy of a match drift from the others.
//
// Every copy of an Online Team Play / EASHL match simulates the game itself from the shared
// inputs; every 10 frames of play it records a sync value (sub_83210970 -> sub_83557E38 ->
// sub_835443F8: the puck's x+y+z float bits plus floor(x) + floor(z) of the 40 objects in the
// table at 0x83C1D318, plus the short at 0x83C876B4) and the relay votes on them
// (online/zamboni/ZamboniDedicated/SyncVote.cs). Players with clean connections still fall out
// of step 2-15 s into play, often two or three with the same wrong value, so some calculation
// gives different results on different PCs. To find it, each copy keeps the bytes behind that
// value at every sync record of the match: the puck's and the 40 objects' bodies (u32[object +
// 32]: 0xE0 / 0xD0 bytes, zero-padded to 256, see trajectory_body.h), keyed by game time, and
// uploads them to the match server (POST /api/desync) when the match ends or the trace is full.
// tools/analysis/desync_compare.py then lines the players of one match up and shows the first record
// and bytes where they part. (Traces from before the padding hold neighbouring heap bytes past
// each body.)
//
// Upload format (little-endian; guest bytes as in guest memory, big-endian):
//   "NHLDSY1\0", u32 version (2; 1 before 0.33.4), u32 objects (41), u32 bytes per object (256),
//   u64 unix ms of the first record, u32 records,
//   version 2: u32 identity size, the identity block (below),
//   then per record:
//   u32 game time, u32 state, u8 tag, u8 camera-gate counts (CamGateTakeCounts, 0 before
//   0.23.5), i16 short, version 2: u32 record index (nhl::probe::StreamIndex: input records
//   consumed this match), u32 body address x 41,
//   u32 encoded size, encoded bodies: the 41 x 256 bytes (each body's own bytes, then zeros)
//   XOR the previous record's
//   (zeros for the first), as runs of {u16 zero bytes, u16 literal bytes, literal bytes}.
//
// The identity block (version 2): who this copy was in which match, and who it put behind each
// object, taken at the trace's first (or, after a new match was seen, second) record. Prod game
// 7754 (2026-12-14) had copies with different players behind the same objects; its traces could
// not say so, and only one player's log came in. Now every copy's trace carries it:
//   u64 Blaze game id (0: unknown), u16 relay port, u8 slot (u8[0x83D18BF1]), u8 flags (bit 0:
//   team data read), u32 the trace record it was taken before (0: the first) and u32 the record
//   index then, u8 n + n bytes the
//   release (NHL_RINKSIDE_VERSION, empty for a dev build), u32 40 + 40 x u32 each object's
//   height scale from the player's own height getter (float bits, 0: a goalie or none;
//   nhl::c1::SkaterHeightScale), u32 team data bytes (38520) + the two teams' team data the
//   match plays with (u32[0x83C1D610] + 38520 x team: players, lines, ratings), encoded as the
//   bodies are (XOR zeros).

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include <fmt/format.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/profile/account.h"
#include "online/client/social/chat.h"
#include "online/client/spectating/c1.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/diagnostics/trajectory_body.h"
#include "online/client/spectating/observer.h"
#include "online/client/network/online.h"

REX_EXTERN(__imp__sub_835443F8);
REX_EXTERN(__imp__sub_8320EDB0);

uint8_t CamGateTakeCounts();  // online/client/netplay/sim_camera_gate.cpp

namespace {

constexpr uint32_t kPuck = 0x83C1D274;     // u32: the puck object
constexpr uint32_t kObjects = 0x83C1D318;  // u32[40]: the other objects
constexpr uint32_t kShort = 0x83C876B4;    // i16 added into the state
constexpr uint32_t kBodyOffset = 32;       // object: u32 body (position at +48/+52/+56)
constexpr int kCount = 41;
constexpr uint32_t kBodyBytes = 256;
constexpr size_t kSnapshotBytes = size_t(kCount) * kBodyBytes;
constexpr size_t kMaxTrace = 3500 * 1024;   // under the match server's 4 MB
// About 1.3 KB a record, ~3 records a second of play: 2700 is ~15 min of play, under kMaxTrace.
// 1500 (~8 min) ran out in a 6v6 game's long third period (prod 2026-11-18), leaving its end
// untraced. One upload per stretch of play keeps within the server's per-hour upload cap.
constexpr uint32_t kMaxRecords = 2700;
constexpr int64_t kIdleUploadMs = 15000;     // no record for this long = the match is over
constexpr uint32_t kMinRecords = 20;
constexpr uint32_t kTeamData = 0x83C1D610;  // u32: the match's team data, 38520 bytes a team
constexpr uint32_t kTeamBytes = 38520;
constexpr uint32_t kLocalSlot = 0x83D18BF1;
constexpr uint32_t kHeightObjects = 40;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

void Put(std::string& out, const void* data, size_t size) { out.append(static_cast<const char*>(data), size); }
template <typename T>
void Put(std::string& out, T value) {
  Put(out, &value, sizeof(value));
}

struct Snapshot {
  bool valid = false;
  uint32_t state = 0;
  int16_t short_value = 0;
  uint32_t bodies[kCount] = {};
  std::vector<uint8_t> bytes = std::vector<uint8_t>(kSnapshotBytes);
};

struct Trace {
  std::mutex mutex;
  Snapshot pending;                  // taken by sub_835443F8, kept by sub_8320EDB0
  std::vector<uint8_t> previous;     // the last kept record's bytes (for the XOR)
  std::string body;                  // records so far
  uint32_t records = 0;
  uint32_t last_time = 0;
  int64_t first_ms = 0, last_ms = 0;
  bool full = false;
  std::string identity;              // the identity block (see the top), empty until taken
  std::atomic<bool> started{false};
};

Trace g_trace;

bool GuestAddress(uint32_t va) { return va >= 0x40000000u && va < 0xFFFF0000u - kBodyBytes; }

// Encodes `cur` XOR `prev` as {u16 zeros, u16 literals, literals} runs.
void Encode(std::string& out, const std::vector<uint8_t>& cur, const std::vector<uint8_t>& prev) {
  std::string runs;
  size_t i = 0;
  const size_t n = cur.size();
  auto x = [&](size_t k) { return uint8_t(cur[k] ^ (prev.empty() ? 0 : prev[k])); };
  while (i < n) {
    uint16_t zeros = 0;
    while (i < n && zeros < 0xFFFF && x(i) == 0) ++i, ++zeros;
    size_t start = i;
    uint16_t literals = 0;
    // A literal run ends at 4+ zero bytes in a row (or the end).
    while (i < n && literals < 0xFFFF) {
      if (x(i) == 0) {
        size_t z = i;
        while (z < n && z - i < 4 && x(z) == 0) ++z;
        if (z - i >= 4 || z == n) break;
      }
      ++i, ++literals;
    }
    Put(runs, zeros);
    Put(runs, literals);
    for (size_t k = start; k < start + literals; ++k) runs.push_back(char(x(k)));
  }
  Put(out, uint32_t(runs.size()));
  out += runs;
}

std::string Header(uint32_t records, int64_t first_ms, const std::string& identity) {
  std::string h("NHLDSY1\0", 8);
  Put(h, uint32_t(2));
  Put(h, uint32_t(kCount));
  Put(h, uint32_t(kBodyBytes));
  Put(h, int64_t(first_ms));
  Put(h, records);
  Put(h, uint32_t(identity.size()));
  h += identity;
  return h;
}

uint64_t Fnv(const uint8_t* p, size_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

// The identity block (see the top). Sim thread, in the sync-state hook (it calls the height
// getters); `record` is the trace record it comes before.
std::string TakeIdentity(PPCContext& ctx, uint8_t* base, uint32_t record) {
  std::string out;
  const uint64_t game = nhl::chat::GameId();
  const uint16_t port = nhl::observer::RelayPort();
  const uint8_t slot = REX_LOAD_U8(kLocalSlot);
  const uint32_t index = nhl::probe::StreamIndex();
  const uint32_t teams = REX_LOAD_U32(kTeamData);
  const bool have_teams = GuestAddress(teams) && GuestAddress(teams + 2 * kTeamBytes);
  const char* v = std::getenv("NHL_RINKSIDE_VERSION");
  const std::string version = v ? std::string(v).substr(0, 64) : std::string();
  Put(out, game);
  Put(out, port);
  Put(out, slot);
  Put(out, uint8_t(have_teams ? 1 : 0));
  Put(out, record);
  Put(out, index);
  Put(out, uint8_t(version.size()));
  out += version;
  Put(out, kHeightObjects);
  for (uint32_t i = 0; i < kHeightObjects; ++i) {
    uint32_t bits = 0;
    if (!nhl::c1::SkaterHeightScale(ctx, base, i, bits)) bits = 0;
    Put(out, bits);
  }
  Put(out, kTeamBytes);
  uint64_t hash[2] = {};
  for (uint32_t t = 0; t < 2; ++t) {
    std::vector<uint8_t> data(kTeamBytes);
    if (have_teams) std::memcpy(data.data(), REX_RAW_ADDR(teams + t * kTeamBytes), kTeamBytes);
    hash[t] = Fnv(data.data(), data.size());
    Encode(out, data, {});
  }
  // The same facts in the log, to pair a log with its trace and with the other copies' logs.
  REXLOG_INFO("[match-identity] game id {} relay port {} slot {} record index {} (trace record {}) unix ms {} "
              "release '{}' team data {} {:016x} {:016x} (desync trace identity {} bytes)",
              game, port, slot, index, record, NowMs(), version, have_teams ? "read" : "unavailable", hash[0], hash[1],
              out.size());
  // Who each copy put on each team, by name: the copies of prod games 8541/8542 parted at the
  // opening faceoff with different humans and CPU players in their team data. Player records
  // start at +532, 624 bytes each; first name at +24, last name at +49, +88 u16 1 and +96 u16
  // 2017 on a created (human) player, shown with a '*'.
  if (have_teams) {
    for (uint32_t t = 0; t < 2; ++t) {
      std::string line;
      for (uint32_t i = 0; i < 20; ++i) {
        const uint32_t rec = teams + t * kTeamBytes + 532 + i * 624;
        auto str = [&](uint32_t at, uint32_t max) {
          std::string s;
          for (uint32_t k = 0; k < max; ++k) {
            const char c = char(REX_LOAD_U8(at + k));
            if (!c) break;
            s += (c >= 0x20 && c < 0x7F) ? c : '?';
          }
          return s;
        };
        const std::string first = str(rec + 24, 16), last = str(rec + 49, 20);
        if (first.empty() && last.empty()) continue;
        const bool created = REX_LOAD_U16(rec + 88) == 1 && REX_LOAD_U16(rec + 96) == 2017;
        line += fmt::format(" {}:{} {}{}", i, first, last, created ? "*" : "");
      }
      REXLOG_INFO("[match-roster] game id {} slot {} team {}:{}", game, slot, t, line);
    }
  }
  return out;
}

// Takes the trace so far (when there is one worth sending) and starts a new one.
std::string TakeTrace() {
  std::string out;
  if (g_trace.records >= kMinRecords) out = Header(g_trace.records, g_trace.first_ms, g_trace.identity) + g_trace.body;
  g_trace.body.clear();
  g_trace.identity.clear();
  g_trace.previous.clear();
  g_trace.records = 0;
  g_trace.full = false;
  return out;
}

void Upload(std::string data) {
  if (data.empty()) return;
  std::thread([data = std::move(data)] {
    const bool ok = nhl::account::UploadDesyncTrace(data);
    REXLOG_INFO("[desync-trace] sent {} bytes: {}", data.size(), ok ? "ok" : "failed");
  }).detach();
}

void Watch() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::string data;
    {
      std::lock_guard lock(g_trace.mutex);
      if (g_trace.records && NowMs() - g_trace.last_ms >= kIdleUploadMs) data = TakeTrace();
    }
    Upload(std::move(data));
  }
}

}  // namespace

// The sync state (only computed for a sync record): keeps the bytes behind it.
extern "C" REX_FUNC(sub_835443F8) {
  __imp__sub_835443F8(ctx, base);
  if (!nhl::online::TeamPlayGame()) return;
  std::lock_guard lock(g_trace.mutex);
  // Once a trace, here: the height getters are guest calls (sim thread).
  if (g_trace.identity.empty()) g_trace.identity = TakeIdentity(ctx, base, g_trace.records);
  Snapshot& s = g_trace.pending;
  s.valid = false;
  s.state = ctx.r3.u32;
  s.short_value = int16_t(REX_LOAD_U16(kShort));
  for (int i = 0; i < kCount; ++i) {
    const uint32_t object = i == 0 ? REX_LOAD_U32(kPuck) : REX_LOAD_U32(kObjects + 4 * uint32_t(i - 1));
    const uint32_t body = GuestAddress(object) ? REX_LOAD_U32(object + kBodyOffset) : 0;
    s.bodies[i] = body;
    uint8_t* dst = s.bytes.data() + size_t(i) * kBodyBytes;
    if (GuestAddress(body))
      nhl::trajectory::CopyBody(static_cast<const uint8_t*>(REX_RAW_ADDR(body)), dst, kBodyBytes);
    else
      std::memset(dst, 0, kBodyBytes);
  }
  s.valid = true;
}

// Every online match, not only the traced team ones: a digest of the team data it is played with, in the log at its
// second sync record. Two players' logs of one game show by it whether both consoles had the same two teams. The words
// that differ between copies of a match in step are left out (tools/analysis/desync_compare.py TEAM_PER_COPY).
static void LogMatchTeams(uint8_t* base) {
  static uint64_t last_game = 0;
  static uint32_t seen = 0;
  const uint64_t game = nhl::chat::GameId();
  if (!game) return;
  if (game != last_game) last_game = game, seen = 0;
  if (seen >= 2 || ++seen < 2) return;
  const uint32_t teams = REX_LOAD_U32(kTeamData);
  if (!GuestAddress(teams) || !GuestAddress(teams + 2 * kTeamBytes)) return;
  uint64_t hash[2] = {};
  for (uint32_t t = 0; t < 2; ++t) {
    std::vector<uint8_t> data(kTeamBytes);
    std::memcpy(data.data(), REX_RAW_ADDR(teams + t * kTeamBytes), kTeamBytes);
    for (const size_t per_copy : {72, 76, 1228, 38032, 38504, 38508}) std::memset(data.data() + per_copy, 0, 4);
    hash[t] = Fnv(data.data(), data.size());
  }
  REXLOG_INFO("[match-teams] game id {} slot {} team data {:016x} {:016x}", game, REX_LOAD_U8(kLocalSlot), hash[0],
              hash[1]);
}

// sub_8320EDB0(queue, record): a new sync record {u8 tag, u8 flag, 2 unused, u32 state, u32
// game time} (big-endian, sub_83210970's stack). Keeps the snapshot of that state with it.
extern "C" REX_FUNC(sub_8320EDB0) {
  const uint32_t record = ctx.r4.u32;
  LogMatchTeams(base);
  if (GuestAddress(record)) nhl::observer::NoteOwnSync(base, record);  // the observer's self-check
  if (GuestAddress(record) && nhl::online::TeamPlayGame()) {
    const uint8_t tag = REX_LOAD_U8(record);
    const uint32_t state = REX_LOAD_U32(record + 4);
    const uint32_t time = REX_LOAD_U32(record + 8);
    const uint8_t gate_counts = CamGateTakeCounts();  // the sim thread queues the record
    std::string upload;
    {
      std::lock_guard lock(g_trace.mutex);
      Snapshot& s = g_trace.pending;
      if (s.valid && s.state == state) {
        s.valid = false;
        const int64_t now = NowMs();
        // A new match: the game time went back, or nothing was recorded for a while.
        if (g_trace.records && (time < g_trace.last_time || now - g_trace.last_ms >= kIdleUploadMs))
          upload = TakeTrace();
        if (!g_trace.records) {
          g_trace.first_ms = now;
          // Once for the process (clear() keeps it): no regrowth copies on the sim thread.
          g_trace.body.reserve(kMaxTrace + 2 * kSnapshotBytes);
        }
        g_trace.last_ms = now;
        g_trace.last_time = time;
        if (!g_trace.full) {
          Put(g_trace.body, time);
          Put(g_trace.body, state);
          Put(g_trace.body, tag);
          Put(g_trace.body, gate_counts);
          Put(g_trace.body, s.short_value);
          Put(g_trace.body, nhl::probe::StreamIndex());
          Put(g_trace.body, s.bodies, sizeof(s.bodies));
          Encode(g_trace.body, s.bytes, g_trace.previous);
          g_trace.previous = s.bytes;
          ++g_trace.records;
          if (g_trace.records >= kMaxRecords || g_trace.body.size() >= kMaxTrace) {
            g_trace.full = true;
            REXLOG_INFO("[desync-trace] full at {} records (game time {})", g_trace.records, time);
          }
        }
      }
    }
    Upload(std::move(upload));
    if (!g_trace.started.exchange(true)) std::thread(Watch).detach();
  }
  __imp__sub_8320EDB0(ctx, base);
}
