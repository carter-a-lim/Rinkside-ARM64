// Phase 0B probe build (NHL_PROBE=1; see probe.h). Off, every hook below is one load and a
// branch around the call it wraps.
//
// L1b, press-to-effect: each scripted button press (shared/diagnostics/dev_pad.cpp) is timed at four stages,
// each the first event after the one before:
//   sampled    the guest's XamInputGetState poll returns it (its input thread, ~120 Hz);
//   consumed   sub_8360E7D8 applies a record whose pad gains a button (sub_8360E5B0: the new
//              pad against the controller's current one, +0x14); full pads apply only
//              before A ticks;
//   recorded   the next ReplayModule update (sub_83371880, a B tick) records the frame;
//   presented  the next VdSwap.
// Each stage is logged as ms since the press, and the match summary gives mean, p50, p95 and
// a 95% confidence interval of the mean. The press time is exact and the poll phase is random,
// so the mean is unbiased. A LagSim step is the difference of two run means, so its error is
// sd*sqrt(2/n): +-5 ms at 95% needs n = 2*(1.96*sd/5)^2 presses per run, about 30 at sd 10 ms
// and 44 at 12 ms. "presented" is the first swap after the record, so absolute press-to-present
// is a lower bound; the offset cancels between two runs. Only the scripted pad may press
// during a run (any pad's rising button counts as consumed).
//
// R3, sim CPU: wall time of Module::Update (sub_83438728) by module vtable. A tick c = AiModule0
// + AiModule1 + PhysicsModule; B tick = PresentationModule + ReplayModule. Per sim pass
// (sub_828ADFD8): its time and frames (calls of the per-frame check sub_828A0360). Rolling
// mean/p95/p99 every 300 A ticks.
//
// D2: a fine digest after every A tick (probe_digest.cpp), keyed by the stream index: the
// records the online queue has removed since Ready, when StartMatch installs it
// (sub_8360E098). Offline the index stays 0 and the frame counter tells ticks apart.
//
// A match ends 15 s after its last A tick (or at the next Ready): the summary is logged and
// POSTed to /api/netstats.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/netplay/team_rate.h"
#include "online/client/profile/account.h"
#include "online/client/diagnostics/probe.h"
#include "online/client/netplay/netplay.h"
#ifdef __APPLE__
#include "shared/app/macos/netplay.h"
#endif
#include "online/client/netplay/sim_pass.h"
#include "online/client/spectating/midjoin.h"

REX_EXTERN(__imp__sub_8360E5B0);
REX_EXTERN(__imp__sub_82583288);
REX_EXTERN(__imp__sub_82E292F0);
REX_EXTERN(__imp__sub_83371880);
REX_EXTERN(__imp__sub_83438728);
REX_EXTERN(__imp__sub_828ADFD8);
REX_EXTERN(__imp__sub_8313A8B8);
REX_EXTERN(__imp__sub_8360E098);

namespace nhl::probe {
extern const bool g_on = [] {
  const char* v = std::getenv("NHL_PROBE");
  return v && *v == '1';
}();
}  // namespace nhl::probe

namespace {

using nhl::probe::g_on;

// Module vtables (each slot 2 is Module::Update, sub_83438728).
constexpr uint32_t kAiModule0 = 0x8221E198, kAiModule1 = 0x8221E1BC, kPhysicsModule = 0x821ED028;
constexpr uint32_t kPresentationModule = 0x820D73B4, kReplayModule = 0x821ED49C;
constexpr uint32_t kInputSystem = 0x83D18BE8;  // u32: NHLInputSystem (+0x84 sub-frame index within the batch)
constexpr uint32_t kCurrentGame = 0x83BFE998;  // u32: the current game (+0x2C sub-state, 1 = play)
constexpr int64_t kPressTimeoutNs = 2'000'000'000, kMatchIdleNs = 15'000'000'000;
constexpr size_t kMaxSamples = 200'000;
constexpr uint32_t kRollEvery = 300;

int64_t Now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

struct Series {
  std::vector<float> window, match;
  void AddMatch(float v) {
    if (match.size() < kMaxSamples) match.push_back(v);
  }
  void Add(float v) {
    window.push_back(v);
    AddMatch(v);
  }
};

struct Stats {
  size_t n = 0;
  double mean = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, ci95 = 0;
};

Stats Summarize(std::vector<float> v) {
  Stats s;
  s.n = v.size();
  if (!s.n) return s;
  std::sort(v.begin(), v.end());
  double sum = 0, sq = 0;
  for (float x : v) sum += x, sq += double(x) * x;
  s.mean = sum / s.n;
  auto rank = [&](double p) { return v[std::min(s.n, size_t(std::ceil(p * s.n))) - 1]; };  // nearest rank
  s.p50 = rank(0.50), s.p95 = rank(0.95), s.p99 = rank(0.99), s.max = v.back();
  if (s.n > 1) s.ci95 = 1.96 * std::sqrt(std::max(0.0, (sq - sum * s.mean) / (s.n - 1)) / s.n);
  return s;
}

std::string Line(const char* name, const Stats& s) {
  return fmt::format("{} n={} mean={:.3f} p95={:.3f} p99={:.3f} max={:.3f}", name, s.n, s.mean, s.p95, s.p99, s.max);
}

// L1b: stage 0 idle, 1 waiting for the poll, 2 for the record, 3 for the replay frame, 4 for
// the swap. t[0] is the press.
std::atomic<int> g_stage{0};
std::atomic<uint16_t> g_bit{0};
std::atomic<int64_t> g_t[4];

std::mutex g_mutex;  // guards the series and counters up to g_watching
Series g_stage_ms[4], g_a_ms, g_b_ms, g_pass_ms, g_pass_frames, g_frame_ms;
uint32_t g_presses = 0, g_dropped = 0, g_idle_passes = 0, g_a_ticks = 0;
int64_t g_first_tick = 0, g_last_tick = 0, g_last_present = 0;
std::atomic<bool> g_watching{false};
std::atomic<bool> g_in_play{false};  // the last A tick was in play (sub-state 1)

// Sim thread only.
float g_a = 0, g_b = 0;
uint32_t g_frames = 0;
std::atomic<uint32_t> g_index{0};

// Callers saw g_stage == from; the time goes in first so the next stage's thread reads it.
void Advance(int from, int64_t now) {
  g_t[from].store(now);
  g_stage.compare_exchange_strong(from, from + 1);
}

void FinishMatch();

void Watch() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(2));
    bool idle;
    {
      std::lock_guard lock(g_mutex);
      idle = g_a_ticks && Now() - g_last_tick >= kMatchIdleNs;
    }
    if (idle) FinishMatch();
  }
}

void AddJson(std::string& out, const std::string& prefix, const Stats& s, bool ci = false) {
  if (!s.n) return;
  out += fmt::format(",\"{0}_mean\":{1:.3f},\"{0}_p50\":{2:.3f},\"{0}_p95\":{3:.3f},\"{0}_p99\":{4:.3f},\"{0}_max\":{5:.3f}",
                     prefix, s.mean, s.p50, s.p95, s.p99, s.max);
  if (ci) out += fmt::format(",\"{}_ci95\":{:.3f}", prefix, s.ci95);
}

// Logs the match's summary and uploads it. The match server keeps only the keys it knows
// (telemetry.py NETSTAT_FIELDS), which include every key below.
void FinishMatch() {
  static const char* kStage[4] = {"l1b_sampled_ms", "l1b_consumed_ms", "l1b_recorded_ms", "l1b_presented_ms"};
  std::string json;
  {
    std::lock_guard lock(g_mutex);
    if (!g_a_ticks) return;
    const Stats a = Summarize(g_a_ms.match), b = Summarize(g_b_ms.match), pass = Summarize(g_pass_ms.match),
                frames = Summarize(g_pass_frames.match), frame = Summarize(g_frame_ms.match);
    const auto digest = nhl::probe::TakeDigestSummary();
    const double seconds = (g_last_tick - g_first_tick) / 1e9;
    REXLOG_INFO("[probe] match: {:.0f} s, {} A ticks, {} presses ({} dropped), digest {} ticks to index {}, chain {:016x}",
                seconds, g_a_ticks, g_presses, g_dropped, digest.ticks, digest.last_index, digest.chain);
    REXLOG_INFO("[probe] match: {}; {}; {}; {}; idle passes {}", Line("A ms", a), Line("B ms", b), Line("pass ms", pass),
                Line("frames/pass", frames), g_idle_passes);
    json = fmt::format("{{\"interval_s\":{:.1f},\"ticks\":{}", seconds, g_a_ticks);
    if (frame.n)
      json += fmt::format(",\"frame_ms_p50\":{:.3f},\"frame_ms_p99\":{:.3f},\"frame_ms_max\":{:.3f}", frame.p50, frame.p99,
                          frame.max);
    for (int i = 0; i < 4; ++i) {
      const Stats s = Summarize(g_stage_ms[i].match);
      if (s.n)
        REXLOG_INFO("[probe] match: {} n={} mean={:.2f} p50={:.2f} p95={:.2f} ci95=+-{:.2f}", kStage[i], s.n, s.mean, s.p50,
                    s.p95, s.ci95);
      AddJson(json, kStage[i], s, true);
    }
    json += fmt::format(",\"l1b_presses\":{},\"l1b_dropped\":{}", g_presses, g_dropped);
    AddJson(json, "r3_a_ms", a);
    AddJson(json, "r3_b_ms", b);
    AddJson(json, "r3_pass_ms", pass);
    AddJson(json, "r3_frames_per_pass", frames);
    // The chain to 48 bits: a JSON number holds that exactly.
    json += fmt::format(",\"r3_idle_passes\":{},\"digest_ticks\":{},\"digest_last_index\":{},\"digest_chain48\":{}}}",
                        g_idle_passes, digest.ticks, digest.last_index, digest.chain & 0xFFFFFFFFFFFFull);
    for (Series* s : {&g_stage_ms[0], &g_stage_ms[1], &g_stage_ms[2], &g_stage_ms[3], &g_a_ms, &g_b_ms, &g_pass_ms,
                      &g_pass_frames, &g_frame_ms})
      *s = {};
    g_presses = g_dropped = g_idle_passes = g_a_ticks = 0;
  }
  REXLOG_INFO("[probe] netstats {}", json);
  std::thread([json = std::move(json)] {
    const bool ok = nhl::account::PostNetstats(json);
    REXLOG_INFO("[probe] netstats upload ({} bytes): {}", json.size(), ok ? "ok" : "failed");
  }).detach();
}

void EndATick(uint8_t* base) {
  const float a = g_a;
  g_a = 0;
  const int64_t now = Now();
  {
    std::lock_guard lock(g_mutex);
    if (!g_a_ticks) g_first_tick = now;
    g_last_tick = now;
    ++g_a_ticks;
    g_a_ms.Add(a);
    if (g_a_ticks % kRollEvery == 0) {
      REXLOG_INFO("[probe] last {} A ticks: {}; {}; {}; {}; index {}", kRollEvery, Line("A ms", Summarize(g_a_ms.window)),
                  Line("B ms", Summarize(g_b_ms.window)), Line("pass ms", Summarize(g_pass_ms.window)),
                  Line("frames/pass", Summarize(g_pass_frames.window)), g_index.load());
      g_a_ms.window.clear(), g_b_ms.window.clear(), g_pass_ms.window.clear(), g_pass_frames.window.clear();
    }
  }
  const uint32_t game = REX_LOAD_U32(kCurrentGame);
  g_in_play.store(game && REX_LOAD_U32(game + 0x2C) == 1);
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  const bool live = ReadPlayState(base).live();
  static bool was_live = false;
  if (live && !was_live)
    REXLOG_INFO("[probe] live play started at index {} game time {}", g_index.load(), REX_LOAD_U32(0x83C875B0));
  was_live = live;
  nhl::probe::Digest(base, g_index.load(), input ? REX_LOAD_U32(input + 0x84) : 0, a, live);
  if (!g_watching.exchange(true)) std::thread(Watch).detach();
}

}  // namespace

namespace nhl::probe {

uint32_t StreamIndex() { return g_index.load(); }
void SetStreamIndex(uint32_t index) { g_index.store(index); }

// Only presses in play are timed: menus, intros and stoppages have no replay frame to wait for.
void OnPress(uint16_t xinput_bit) {
  if (!g_on || !g_in_play.load()) return;
  const int64_t now = Now();
  {
    std::lock_guard lock(g_mutex);
    ++g_presses;
    if (g_stage.load()) ++g_dropped;  // the previous press never reached the screen
  }
  g_bit.store(xinput_bit);
  g_t[0].store(now);
  g_stage.store(1);
}

void OnPadSampled(uint16_t buttons) {
  if (g_on && g_stage.load() == 1 && (buttons & g_bit.load())) Advance(1, Now());
}

void OnPresent() {
  if (!g_on) return;
  const int64_t now = Now();
  int stage = g_stage.load();
  std::lock_guard lock(g_mutex);
  if (g_a_ticks && g_last_present && now - g_last_present < 1'000'000'000)
    g_frame_ms.AddMatch(float((now - g_last_present) / 1e6));
  g_last_present = now;
  if (!stage) return;
  const int64_t t0 = g_t[0].load();
  if (now - t0 > kPressTimeoutNs) {
    if (g_stage.compare_exchange_strong(stage, 0)) ++g_dropped;
    return;
  }
  if (stage != 4 || !g_stage.compare_exchange_strong(stage, 0)) return;
  const int64_t t[4] = {g_t[1].load(), g_t[2].load(), g_t[3].load(), now};
  for (int i = 0; i < 4; ++i) g_stage_ms[i].AddMatch(float((t[i] - t0) / 1e6));
  REXLOG_INFO("[probe] press: sampled {:.1f} consumed {:.1f} recorded {:.1f} presented {:.1f} ms", (t[0] - t0) / 1e6,
              (t[1] - t0) / 1e6, (t[2] - t0) / 1e6, (t[3] - t0) / 1e6);
}

}  // namespace nhl::probe

// sub_8360E5B0(controller, pad): applies one 12-byte pad of the record (u16 buttons first;
// bits 0-11 are buttons) over the controller's current pad at +0x14.
extern "C" REX_FUNC(sub_8360E5B0) {
  if (nhl::netplay::Active() && ctx.lr == 0x8360E928)
    nhl::netplay::ApplySimulationPad(ctx.r31.u32, base + ctx.r4.u32);
  if (g_on && g_stage.load() == 2) {
    const uint16_t now_pad = REX_LOAD_U16(ctx.r4.u32), old_pad = REX_LOAD_U16(ctx.r3.u32 + 0x14);
    if (now_pad & ~old_pad & 0x0FFF) Advance(2, Now());
  }
  __imp__sub_8360E5B0(ctx, base);
}

// ReplayModule update: records the frame the renderer will draw.
extern "C" REX_FUNC(sub_83371880) {
  __imp__sub_83371880(ctx, base);
  if (g_on && g_stage.load() == 3) Advance(3, Now());
}

// Module::Update(module): pre-update, message drain, update, post-update.
extern "C" REX_FUNC(sub_83438728) {
  if (REX_LOAD_U32(ctx.r3.u32) == kAiModule0) nhl::det::SimRngBeforeATick();
  const uint32_t vtable = REX_LOAD_U32(ctx.r3.u32);
  if (vtable == kAiModule0 && (g_on || nhl::netplay::Active()))
    nhl::dev::BenchSeedBeforeATick(base);
  if (vtable == kAiModule0 && nhl::netplay::Active()) {
    __imp__sub_83438728(ctx, base);
    nhl::netplay::BeginSimulationTick(base, ReadPlayState(base).live());
#ifdef __APPLE__
    static const bool digest = std::getenv("NHL_NETPLAY_DIGEST") != nullptr;
    if (digest) nhl::probe::Digest(base, nhl::dev::BenchATicks(), nhl::netplay::swaps.load(), 0, ReadPlayState(base).live());
#endif
    return;
  }
  if (!g_on) return __imp__sub_83438728(ctx, base);
  const int64_t start = Now();
  __imp__sub_83438728(ctx, base);
  const float ms = float((Now() - start) / 1e6);
  switch (vtable) {
    case kAiModule0:
    case kAiModule1:
      g_a += ms;
      break;
    case kPhysicsModule:  // the last module of an A tick
      g_a += ms;
      EndATick(base);
      break;
    case kPresentationModule:
      g_b += ms;
      break;
    case kReplayModule: {  // the last module of a B tick
      std::lock_guard lock(g_mutex);
      g_b_ms.Add(g_b + ms);
      g_b = 0;
      break;
    }
  }
}

// One sim pass: pre-pass work, the due frames back to back, post-pass work. The hook on
// sub_828ADFD8 is online/client/netplay/sim_sync_jobs.cpp's, which calls this inside its pass marker.
void nhl::probe::SimPass(PPCContext& ctx, uint8_t* base) {
  if (!g_on) return __imp__sub_828ADFD8(ctx, base);
  g_frames = 0;
  const int64_t start = Now();
  __imp__sub_828ADFD8(ctx, base);
  const float ms = float((Now() - start) / 1e6);
  std::lock_guard lock(g_mutex);
  if (!g_a_ticks) return;  // menus and loading are not part of a match
  if (!g_frames) {
    ++g_idle_passes;
    return;
  }
  g_pass_ms.Add(ms);
  g_pass_frames.Add(float(g_frames));
}

// The per-frame skip check sub_828A0360: called once for every frame of a pass. Its hook is
// online/client/netplay/det_clock.cpp's, which calls this.
void nhl::probe::OnSimFrame() {
  if (g_on) ++g_frames;
}

// OCUQ pop(queue): byte 3 of the head record counts its frames left; at 1 this pop removes it.
// The inner CUpdateQueue's head is records(+4)[read index (*(+8))[0]], empty when that equals
// the write index (+0x18) (sub_8360B3C0). Counted with the probe off too: faceoff checkpoints
// (c1_capture.cpp) are keyed by it.
namespace {
std::mutex g_pop_mutex;
nhl::probe::LastPop g_last_pop;
}  // namespace

uint32_t nhl::probe::RecordHash(const uint8_t* record) {
  uint32_t h = 2166136261u;
  const auto add = [&](const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
  };
  add(record + 2, 1);
  add(record + 6, 2);
  const uint32_t positions = uint32_t(record[6]) << 8 | record[7];
  for (uint32_t i = 0; i < 12; ++i) {
    const uint8_t* flags = record + 0xC + 8 * i;
    const uint8_t valid = flags[4] != 0;
    add(&valid, 1);
    if (valid) add(flags, 4);
    if (positions >> i & 1) add(record + 0x6C + 12 * i, 12);
  }
  return h;
}

nhl::probe::LastPop nhl::probe::LastPopped() {
  std::lock_guard lock(g_pop_mutex);
  return g_last_pop;
}

extern "C" REX_FUNC(sub_8313A8B8) {
  static const bool trace = [] {
    const char* v = std::getenv("NHL_PROBE_INPUT_TRACE");
    return v && *v && *v != '0';
  }();
  const uint32_t inner = REX_LOAD_U32(ctx.r3.u32 + 0xC);
  const uint32_t read = inner ? REX_LOAD_U32(REX_LOAD_U32(inner + 8)) : 0;
  const bool present = inner && read != REX_LOAD_U32(inner + 0x18);
  const uint32_t head = present ? REX_LOAD_U32(inner + 4) + read * 0xFC : 0;
  const bool removes = present && REX_LOAD_U8(head + 3) == 1;
  if (present) {
    // seq/left always (cheap); the record's hash and bytes only for the rig's input trace.
    uint64_t h = 0;
    if (trace) {
      h = 1469598103934665603ull;
      for (uint32_t i = 0; i < 0xFC; ++i) {
        if (i == 3) continue;
        h = (h ^ REX_LOAD_U8(head + i)) * 1099511628211ull;
      }
    }
    std::lock_guard lock(g_pop_mutex);
    if (trace)
      for (uint32_t i = 0; i < 0xFC; ++i) g_last_pop.bytes[i] = REX_LOAD_U8(head + i);
    static bool fresh = true;  // the record's first pop
    if (fresh) {
      std::copy(g_last_pop.trail.begin() + 1, g_last_pop.trail.end(), g_last_pop.trail.begin());
      g_last_pop.trail.back() = nhl::probe::RecordHash(REX_RAW_ADDR(head));
    }
    fresh = removes;
    g_last_pop.seq = REX_LOAD_U8(head + 2);
    g_last_pop.left = REX_LOAD_U8(head + 3);
    g_last_pop.hash = h;
    ++g_last_pop.pops;
  }
  __imp__sub_8313A8B8(ctx, base);
  if (removes) g_index.fetch_add(1);
}

// Rig only (NHL_PROBE_INPUT_TRACE): the QueueManager input handler sub_8313E540(qm, message,
// slot). It queues a type 3/4 input only when qm+4 != 1, its length is > 1, the slot's queue
// (qm+8+4*slot) has room and qm+0x3C < 5; type 6 is the drop path (sub_8313B1C8). Counts per
// slot what came in and which gate it met, logged every 300 messages and at each change of
// qm+0x3C, to tell whether a copy that falls behind loses inputs the others keep.
//
// Slot guard (0.32.1: one 10-human Club Rules match, 7 reports, every copy 2-4 s after StartMatch): the slot
// comes from the multi-comm's member -> game index table (comm+0xC60, built by sub_83213C88), which leaves -1
// for a connection with no game player. The handler drops such a sender only for input types other than 5 and
// 11 and only when the word it reads for the slot (qm + 4 * (slot + 19)) is -1; with slot -1 that word is
// qm+72, not a mapping, so a type 3/4 input went on and called the queue at qm+4 (0): "Call to invalid or
// unregistered function at guest address 0x00000000", guest lr 8313E6D4 (and once an AV at 83210800 on the
// same path). A slot outside 0..11 is now dropped before the handler, which is what the game does for an
// unmapped sender (types 5 and 11 do nothing here for any slot). NHL_QM_SLOT_GUARD=0 turns it off;
// NHL_TEST_QM_BAD_SLOT=<n> (rig): the n-th type 3/4 input also comes through with slot -1 and is dropped (the
// real one is handled, so the copies stay in step); with the guard off the real one gets slot -1 and crashes.
extern "C" REX_FUNC(sub_8313E540) {
  static const bool trace = [] {
    const char* v = std::getenv("NHL_PROBE_INPUT_TRACE");
    return v && *v && *v != '0';
  }();
  static const bool slot_guard = [] {
    const char* v = std::getenv("NHL_QM_SLOT_GUARD");
    return !(v && *v == '0');
  }();
  static const int bad_slot_test = [] {
    const char* v = std::getenv("NHL_TEST_QM_BAD_SLOT");
    return v ? std::atoi(v) : 0;
  }();
  auto drop = [&](int32_t slot) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 8)
      REXLOG_WARN("[qm-slot] message type {} from a connection with no game player (slot {}); dropped",
                  REX_LOAD_U32(ctx.r4.u32), slot);
  };
  if (bad_slot_test > 0) {
    const uint32_t type = REX_LOAD_U32(ctx.r4.u32);
    static std::atomic<int> inputs{0};
    if ((type == 3 || type == 4) && inputs.fetch_add(1) + 1 == bad_slot_test) {
      REXLOG_WARN("[qm-slot] test: input type {} from slot {} also sent with slot -1", type, ctx.r5.s32);
      if (slot_guard) {
        drop(-1);  // the copy with slot -1 is dropped; the real message goes on below, so play is unchanged
      } else {
        ctx.r5.u64 = 0xFFFFFFFFu;  // guard off: the real message gets slot -1, the reports' crash
      }
    }
  }
  if (slot_guard && ctx.r5.u32 >= 12) {
    drop(ctx.r5.s32);
    return;
  }
  if (!trace) return nhl::midjoin::QmInput(ctx, base);
  const uint32_t qm = ctx.r3.u32, msg = ctx.r4.u32, slot = ctx.r5.u32;
  const uint32_t type = REX_LOAD_U32(msg), len = REX_LOAD_U32(msg + 4);
  const uint32_t hold = REX_LOAD_U32(qm + 4), lag = REX_LOAD_U32(qm + 0x3C);
  struct Count { uint32_t in = 0, held = 0, short_len = 0, lagged = 0, drop_msgs = 0, other = 0; };
  static Count counts[12];
  static uint32_t total = 0, last_lag = 0;
  if (slot < 12) {
    Count& c = counts[slot];
    if (type == 3 || type == 4) {
      ++c.in;
      if (hold == 1) ++c.held;
      else if (len <= 1) ++c.short_len;
      else if (lag >= 5) ++c.lagged;
    } else if (type == 6) {
      ++c.drop_msgs;
    } else {
      ++c.other;
    }
  }
  if (lag != last_lag) {
    REXLOG_INFO("[probe-qm] qm+0x3C {} -> {} at index {} (message type {} slot {})", last_lag, lag, g_index.load(),
                type, slot);
    last_lag = lag;
  }
  // A post that passes every gate but leaves the slot's queue unchanged: no room (dropped).
  const uint32_t q = slot < 12 ? REX_LOAD_U32(qm + 8 + 4 * slot) : 0;
  const bool candidate = q && (type == 3 || type == 4) && hold != 1 && len > 1 && lag < 5;
  uint8_t before[0x40] = {};
  if (candidate)
    for (uint32_t i = 0; i < 0x40; ++i) before[i] = REX_LOAD_U8(q + i);
  nhl::midjoin::QmInput(ctx, base);
  {
    // Once a match, and at the first not-queued post: the slot queue object, to identify it.
    static uint32_t dumped = 0;
    if (q && dumped < 3 && (dumped == 0 || dumped == 1)) {
      const uint32_t vt = REX_LOAD_U32(q);
      std::string hex;
      for (uint32_t i = 0; i < 0x40; i += 4) hex += fmt::format(" {:08x}", REX_LOAD_U32(q + i));
      REXLOG_INFO("[probe-qm] slot {} queue {:08x} vtable {:08x} vfn14 {:08x} vfn18 {:08x} bytes{}", slot, q, vt,
                  vt ? REX_LOAD_U32(vt + 0x14) : 0, vt ? REX_LOAD_U32(vt + 0x18) : 0, hex);
      dumped = 2;
    }
  }
  if (candidate) {
    bool changed = false;
    for (uint32_t i = 0; i < 0x40 && !changed; ++i) changed = before[i] != REX_LOAD_U8(q + i);
    static uint32_t no_room[12] = {}, logged = 0;
    if (!changed) {
      ++no_room[slot];
      if (logged == 0) {
        std::string hex;
        for (uint32_t i = 0; i < 0x40; i += 4) hex += fmt::format(" {:08x}", REX_LOAD_U32(q + i));
        REXLOG_WARN("[probe-qm] full slot queue {:08x} bytes{}", q, hex);
      }
      if (logged++ < 200)
        REXLOG_WARN("[probe-qm] slot {} input not queued (queue unchanged) at index {}, {} so far", slot,
                    g_index.load(), no_room[slot]);
    }
  }
  if (++total % 300 == 0) {
    std::string line;
    for (uint32_t i = 0; i < 12; ++i)
      if (counts[i].in || counts[i].drop_msgs || counts[i].other)
        line += fmt::format(" s{}: in {} held {} short {} lagged {} drop-msgs {} other {};", i, counts[i].in,
                            counts[i].held, counts[i].short_len, counts[i].lagged, counts[i].drop_msgs, counts[i].other);
    REXLOG_INFO("[probe-qm] index {} messages {}:{}", g_index.load(), total, line);
  }
}

// Rig only (NHL_PROBE_PKT_TRACE): one relay CombinedInputs packet as the comm's parser reads
// it, sub_82583288(dist, kinds[] by dist index, buffers[], lengths[]); > 0 when it read one.
// Per packet: the dist index's kind (1 Empty, 2 Guaranteed, 3 Supersedable, 4 Disconnected; the
// local index's is derived from the consumed count), length and an FNV-1a of its bytes, so the
// copies' packet streams can be lined up and the entries that become repeats counted.
extern "C" REX_FUNC(sub_82583288) {
  static const bool trace = [] {
    const char* v = std::getenv("NHL_PROBE_PKT_TRACE");
    return v && *v && *v != '0';
  }();
  const uint32_t dist = ctx.r3.u32;
  const nhl::team_rate::Round round = nhl::team_rate::BeforeRound(base, dist);
  if (!trace) {
    __imp__sub_82583288(ctx, base);
    if (int32_t(ctx.r3.u32) > 0) nhl::team_rate::AfterRound(base, dist, round);
    return;
  }
  const uint32_t kinds = ctx.r4.u32, bufs = ctx.r5.u32, lens = ctx.r6.u32;
  __imp__sub_82583288(ctx, base);
  if (int32_t(ctx.r3.u32) <= 0) return;
  nhl::team_rate::AfterRound(base, dist, round);
  static uint32_t packets = 0;
  ++packets;
  const uint32_t count = std::min<uint32_t>(REX_LOAD_U32(dist + 0x5DC), 12);
  std::string line;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t len = REX_LOAD_U32(lens + 4 * i), buf = REX_LOAD_U32(bufs + 4 * i);
    uint32_t h = 2166136261u;
    for (uint32_t j = 0; buf && j < len && j < 0x130; ++j) h = (h ^ REX_LOAD_U8(buf + j)) * 16777619u;
    line += fmt::format(" {}:k{} l{} {:08x}", i, REX_LOAD_U8(kinds + i), len, len ? h : 0);
  }
  REXLOG_INFO("[probe-pkt] n={} idx={} local={}{}", packets, g_index.load(), REX_LOAD_U32(dist + 0x5D8), line);
}

// Rig only (NHL_PROBE_INPUT_TRACE): the milestone serializer's BeginSection sub_82E292F0(ser,
// name, this), the first 160 calls of the process: the section name with the serializer's words
// +4/+8 (buffer and write position on a take), to map archive offsets (the relay's
// CheckpointCompare byte list) to sections.
extern "C" REX_FUNC(sub_82E292F0) {
  static const bool trace = [] {
    const char* v = std::getenv("NHL_PROBE_INPUT_TRACE");
    return v && *v && *v != '0';
  }();
  static uint32_t calls = 0;
  if (trace && calls < 160) {
    ++calls;
    const uint32_t ser = ctx.r3.u32, name = ctx.r4.u32;
    std::string n;
    for (uint32_t i = 0; name && i < 40; ++i) {
      const char c = char(REX_LOAD_U8(name + i));
      if (!c) break;
      n += c;
    }
    REXLOG_INFO("[probe-sec] {} ser {:08x} +4 {:08x} +8 {:08x} +0x28 {:08x} this {:08x} index {}", n, ser,
                REX_LOAD_U32(ser + 4), REX_LOAD_U32(ser + 8), REX_LOAD_U32(ser + 0x28), ctx.r5.u32, g_index.load());
  }
  __imp__sub_82E292F0(ctx, base);
}

// sub_8360E098(input system, queue): installs the input queue; StartMatch installs the OCUQ
// (Ready). A match still open ends here.
extern "C" REX_FUNC(sub_8360E098) {
  if (g_on) FinishMatch();
  g_index.store(0);
  nhl::det::ScriptClockMatchStart();
  __imp__sub_8360E098(ctx, base);
}
