// Dev aid for the "robotic gameplay audio" investigation (branch fix/robotic-audio).
//
// The game's mixer frame (sub_830A93D8) hands work to the mixer thread pool through
// sub_830A7EE8(state, arg): it pops nodes {job, next} from the list at state+616 and
// runs each job through its vtable (+12 = job count/split, +0 = run(job, arg)).
// The per-voice kernel (where each voice's gain / pan / pitch is applied) is one of
// those +0 targets. NHL_AUDIO_JOBS=1 logs, every 5 s, each distinct job vtable seen
// with its +0 / +12 targets and how often it was dispatched.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif
#include <tuple>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/performance/frame_pacing.h"

REX_EXTERN(__imp__sub_830A7EE8);

namespace {

struct JobStats {
  uint32_t run = 0, count = 0;
  uint64_t seen = 0;
  std::set<uint32_t> objects;                     // distinct job objects
  std::map<uint64_t, uint64_t> children;          // (field<<32 | target) -> times seen
};

// Child objects each node type calls through (field offset, vtable slot); from the
// run functions sub_830CA748 / sub_830CA988 / sub_830CC8B8.
constexpr struct { uint32_t field, slot; } kChildren[] = {
    {8, 40}, {128, 20}, {256, 40}, {256, 44}, {268, 28}};

std::mutex g_mutex;
std::map<uint32_t, JobStats> g_jobs;  // keyed by job vtable
std::chrono::steady_clock::time_point g_last_dump;

// Candidate kernels (Codex static scan): call counts, last caller and object.
struct CallStats {
  uint64_t calls = 0;
  uint32_t lr = 0, r3 = 0;
};
std::map<uint32_t, CallStats> g_calls;
bool Enabled() {
  static const bool on = std::getenv("NHL_AUDIO_JOBS") != nullptr;
  return on;
}

void RecordJobs(uint32_t state, uint8_t* base) {
  std::lock_guard lock(g_mutex);
  // The list is shared by both mixer threads; walk it defensively (bounded).
  uint32_t node = REX_LOAD_U32(state + 616);
  for (int i = 0; node && i < 256; ++i) {
    const uint32_t job = REX_LOAD_U32(node + 0);
    if (job) {
      const uint32_t vtable = REX_LOAD_U32(job + 0);
      auto& s = g_jobs[vtable];
      if (!s.seen) {
        s.run = REX_LOAD_U32(vtable + 0);
        s.count = REX_LOAD_U32(vtable + 12);
      }
      ++s.seen;
      if (s.objects.size() < 4096) s.objects.insert(job);
      for (const auto& c : kChildren) {
        const uint32_t child = REX_LOAD_U32(job + c.field);
        if (child < 0x40000000 || child >= 0xC0000000) continue;  // not a heap pointer
        const uint32_t vt = REX_LOAD_U32(child + 0);
        if (vt < 0x82000000 || vt >= 0x84000000) continue;
        const uint32_t fn = REX_LOAD_U32(vt + c.slot);
        ++s.children[(uint64_t(c.field) << 40) | (uint64_t(c.slot) << 32) | fn];
      }
      // Function pointers sub_8309A360 calls out of the processor object (node+8).
      const uint32_t proc = REX_LOAD_U32(job + 8);
      if (proc >= 0x40000000 && proc < 0xC0000000)
        for (uint32_t off : {172u, 228u, 232u})
          ++s.children[(uint64_t(1000 + off) << 40) | REX_LOAD_U32(proc + off)];
    }
    node = REX_LOAD_U32(node + 4);
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_last_dump < std::chrono::seconds(5)) return;
  g_last_dump = now;
  for (const auto& [vtable, s] : g_jobs)
    REXLOG_INFO("[audio-jobs] vtable {:08X} run {:08X} count {:08X} seen {}", vtable, s.run,
                s.count, s.seen);
  for (const auto& [vtable, s] : g_jobs) {
    REXLOG_INFO("[audio-jobs]   {:08X}: {} distinct objects", vtable, s.objects.size());
    for (const auto& [key, n] : s.children)
      REXLOG_INFO("[audio-jobs]   {:08X}: +{} slot +{} -> {:08X} x{}", vtable, key >> 40,
                  (key >> 32) & 0xFF, uint32_t(key), n);
  }
  for (const auto& [fn, s] : g_calls)
    REXLOG_INFO("[audio-calls] {:08X} calls {} lr {:08X} r3 {:08X}", fn, s.calls, s.lr, s.r3);
}


void RecordCall(uint32_t fn, const PPCContext& ctx) {
  std::lock_guard lock(g_mutex);
  auto& s = g_calls[fn];
  ++s.calls;
  s.lr = uint32_t(ctx.lr);
  s.r3 = ctx.r3.u32;
}

}  // namespace

void ProfRegister();
extern "C" REX_FUNC(sub_830A7EE8) {
  ProfRegister();
  if (Enabled()) RecordJobs(ctx.r3.u32, base);
  __imp__sub_830A7EE8(ctx, base);
}

#define NHL_AUDIO_PROBE_CALL(addr)                         \
  REX_EXTERN(__imp__sub_##addr);                           \
  extern "C" REX_FUNC(sub_##addr) {                        \
    if (Enabled()) RecordCall(0x##addr, ctx);              \
    __imp__sub_##addr(ctx, base);                          \
  }
NHL_AUDIO_PROBE_CALL(830B0D70)
NHL_AUDIO_PROBE_CALL(830AE7D0)
NHL_AUDIO_PROBE_CALL(830B88E0)


// NHL_MIX_DUMP=<file.wav>: record the game's 5.1 mix exactly as submitted to the
// SDK (sub_830ABBF8 copies the mixer's interleaved frame into a planar 6 x 256
// float buffer, post-processes it with sub_830AB9B0(state, buffer), then submits
// it). 48 kHz, 6-channel float WAV, all of the run. Used to measure the
// frame-rate envelope modulation without listening.
REX_EXTERN(__imp__sub_830AB9B0);
namespace {
FILE* g_mix_file = nullptr;
uint64_t g_mix_frames = 0;
void WriteWavHeader(FILE* f, uint64_t frames) {
  const uint32_t data = uint32_t(frames * 6 * 4);
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fseek(f, 0, SEEK_SET);
  std::fwrite("RIFF", 1, 4, f); u32(36 + data); std::fwrite("WAVEfmt ", 1, 8, f);
  u32(16); u16(3); u16(6); u32(48000); u32(48000 * 24); u16(24); u16(32);
  std::fwrite("data", 1, 4, f); u32(data);
  std::fseek(f, 0, SEEK_END);
}
// NHL_MIX_STAMPS=<file> (with NHL_MIX_DUMP): binary {u32 kind, u32 index, i64 ns}
// records on one steady clock: kind 0 = mix block <index> written to the WAV
// (256 samples), kind 1 = the game's D3D Swap (sub_827F0F38, one per rendered
// frame). Maps every frame boundary onto the WAV's sample clock so the audio
// envelope can be folded by frame phase.
FILE* g_stamp_file = nullptr;
std::mutex g_stamp_mutex;
void MixStamp(uint32_t kind, uint32_t index) {
  static const char* path = std::getenv("NHL_MIX_STAMPS");
  if (!path) return;
  if (kind != 0 && !g_mix_file) return;  // frames only once the WAV is running
  struct { uint32_t kind, index; int64_t ns; } rec{kind, index,
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count()};
  std::lock_guard lock(g_stamp_mutex);
  if (!g_stamp_file) {
    g_stamp_file = std::fopen(path, "wb");
    if (!g_stamp_file) { path = nullptr; return; }
  }
  std::fwrite(&rec, sizeof(rec), 1, g_stamp_file);
  if (kind == 0 && index % 188 == 0) std::fflush(g_stamp_file);
}
void DumpMix(uint32_t buffer, uint8_t* base) {
  static const char* path = std::getenv("NHL_MIX_DUMP");
  if (!path) return;
  if (!g_mix_file) {
    g_mix_file = std::fopen(path, "wb");
    if (!g_mix_file) { path = nullptr; return; }
    WriteWavHeader(g_mix_file, 0);
    REXLOG_INFO("[audio-mixdump] start");  // aligns the WAV with [nhl-vk-fps] lines
  }
  // The WAV sizes are 32-bit: end the dump before the next block would wrap them.
  if ((g_mix_frames + 256) * 6 * 4 > 0xFFFFFFFFull - 36) {
    WriteWavHeader(g_mix_file, g_mix_frames);
    std::fclose(g_mix_file);
    g_mix_file = nullptr;
    path = nullptr;
    REXLOG_INFO("[audio-mixdump] stopped at the 4 GiB WAV limit");
    return;
  }
  float out[256 * 6];
  for (int s = 0; s < 256; ++s)
    for (int c = 0; c < 6; ++c) {
      const uint32_t v = REX_LOAD_U32(buffer + (c * 256 + s) * 4);
      std::memcpy(&out[s * 6 + c], &v, 4);
    }
  std::fwrite(out, sizeof(out), 1, g_mix_file);
  MixStamp(0, uint32_t(g_mix_frames / 256));
  g_mix_frames += 256;
  if ((g_mix_frames / 256) % 188 == 0) {  // ~1 s: keep the header valid if killed
    WriteWavHeader(g_mix_file, g_mix_frames);
    std::fflush(g_mix_file);
  }
}
}  // namespace

REX_EXTERN(__imp__sub_827F0F38);
extern "C" REX_FUNC(sub_827F0F38) {
  MixStamp(1, 0);
  nhl::frame_pacing::BeforeSwap();
  __imp__sub_827F0F38(ctx, base);
}

// NHL_FP_PROBE=1: the host FP control register (MXCSR: rounding mode bits 13-14,
// flush-to-zero bit 15, denormals-are-zero bit 6) on the audio threads, which
// mirrors the guest FPSCR rounding / non-IEEE mode. Logs every change per thread
// (and the PPCContext's cached copy), to catch a mode that gets stuck at an event.
namespace {
void FpProbe(const char* where, const PPCContext& ctx) {
  static const bool on = std::getenv("NHL_FP_PROBE") != nullptr;
  if (!on) return;
  thread_local uint32_t last = 0xFFFFFFFF;
  thread_local uint64_t calls = 0;
#if defined(__x86_64__) || defined(_M_X64)
  const uint32_t mx = _mm_getcsr() & 0xFFC0;  // control bits only (no sticky flags)
#elif defined(__aarch64__) || defined(_M_ARM64)
  // AArch64 has no MXCSR: map the FPCR (RMode bits 22-23, FZ bit 24) onto the
  // MXCSR layout the log prints (rounding bits 13-14: 0 nearest, 1 down, 2 up,
  // 3 toward-zero; FTZ bit 15; DAZ bit 6 - FZ flushes inputs and outputs).
  const uint64_t fpcr = __builtin_arm_rsr64("fpcr");
  static const uint32_t kRModeToMxcsr[4] = {0, 2, 1, 3};
  const uint32_t rmode = static_cast<uint32_t>((fpcr >> 22) & 3);
  const uint32_t fz = static_cast<uint32_t>((fpcr >> 24) & 1);
  const uint32_t mx = (kRModeToMxcsr[rmode] << 13) | (fz << 15) | (fz << 6);
#else
  const uint32_t mx = 0;
#endif
  ++calls;
  if (mx == last) return;
  static const auto t0 = std::chrono::steady_clock::now();
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  static const char* kRound[] = {"nearest", "down", "up", "toward-zero"};
  REXLOG_INFO("[fp-probe] {} thread {} at {:.2f} s after {} calls: mxcsr {:04X} -> {:04X} "
              "(round {}, FTZ {}, DAZ {}; ctx csr {:04X})",
              where, std::hash<std::thread::id>{}(std::this_thread::get_id()) % 100000, t, calls, last == 0xFFFFFFFF ? 0 : last, mx,
              kRound[(mx >> 13) & 3], (mx >> 15) & 1, (mx >> 6) & 1, ctx.fpscr.csr & 0xFFC0);
  last = mx;
}
}  // namespace

extern "C" REX_FUNC(sub_830AB9B0) {
  FpProbe("mixer 830AB9B0", ctx);
  const uint32_t buffer = ctx.r4.u32;
  __imp__sub_830AB9B0(ctx, base);
  DumpMix(buffer, base);
}

// NHL_AUDIO_PROF=1: sampling profiler of the game's mixer threads (every thread that
// runs the mixer frame sub_830A93D8 or the job dispatch sub_830A7EE8). Every 10 s it
// logs the hottest host functions (the recompiled guest functions are named
// sub_XXXXXXXX in nhllegacy.pdb), to find where voices are actually mixed.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#pragma comment(lib, "dbghelp.lib")
#include <algorithm>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "shared/diagnostics/dev_watch.h"

REX_EXTERN(__imp__sub_830A93D8);
namespace {
std::mutex g_prof_mutex;
std::set<DWORD> g_prof_tids;

bool ProfEnabled() {
  static const bool on = std::getenv("NHL_AUDIO_PROF") != nullptr;
  return on;
}

void ProfThread() {
  HANDLE process = GetCurrentProcess();
  {
    std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
  }
  // NHL_AUDIO_PROF=all samples every thread, keeping only audio-engine code.
  static const bool all = std::string(std::getenv("NHL_AUDIO_PROF")) == "all";
  std::unordered_map<DWORD, std::unordered_map<uint64_t, uint64_t>> hits;
  auto last_enum = std::chrono::steady_clock::now() - std::chrono::seconds(10);
  std::set<DWORD> all_tids;
  std::unordered_map<DWORD, HANDLE> handles;
  uint64_t samples = 0;
  auto last = std::chrono::steady_clock::now();
  for (;;) {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    std::vector<DWORD> tids;
    if (all) {
      if (std::chrono::steady_clock::now() - last_enum > std::chrono::seconds(2)) {
        last_enum = std::chrono::steady_clock::now();
        all_tids.clear();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te{sizeof(te)};
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
          if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId())
            all_tids.insert(te.th32ThreadID);
        CloseHandle(snap);
      }
      tids.assign(all_tids.begin(), all_tids.end());
    } else {
      std::lock_guard lock(g_prof_mutex);
      tids.assign(g_prof_tids.begin(), g_prof_tids.end());
    }
    for (DWORD tid : tids) {
      HANDLE& h = handles[tid];
      if (!h) h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, tid);
      if (!h || SuspendThread(h) == DWORD(-1)) continue;
      CONTEXT c{};
      c.ContextFlags = CONTEXT_CONTROL;
      const bool got = GetThreadContext(h, &c);
      ResumeThread(h);
      // Count only after resuming: the map insert allocates, and the paused
      // thread may hold the heap lock.
      if (got) {
#if defined(_M_ARM64) || defined(__aarch64__)
        ++hits[tid][c.Pc];
#else
        ++hits[tid][c.Rip];
#endif
        ++samples;
      }
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(10)) continue;
    last = now;
    std::unordered_map<std::string, uint64_t> by_fn;
    std::map<DWORD, uint64_t> audio_by_tid;
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    static std::unordered_map<uint64_t, std::string> names;
    for (const auto& [tid, per] : hits)
      for (const auto& [rip, n] : per) {
        auto it = names.find(rip);
        if (it == names.end()) {
          auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
          sym->SizeOfStruct = sizeof(SYMBOL_INFO);
          sym->MaxNameLen = 255;
          DWORD64 disp = 0;
          std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
          it = names.emplace(rip, SymFromAddr(process, rip, &disp, sym) ? std::string(sym->Name) : "?").first;
        }
        const std::string& name = it->second;
        if (all) {
          // Guest code only (recompiled functions are named sub_XXXXXXXX).
          if (name.find("sub_8") == std::string::npos) continue;
          audio_by_tid[tid] += n;
          by_fn[name + " t" + std::to_string(tid)] += n;
          continue;
        }
        by_fn[name] += n;
      }
    for (const auto& [tid, n] : audio_by_tid)
      REXLOG_INFO("[audio-prof] thread {} audio samples {}", tid, n);
    std::vector<std::pair<uint64_t, std::string>> top;
    for (auto& [name, n] : by_fn) top.emplace_back(n, name);
    std::sort(top.rbegin(), top.rend());
    REXLOG_INFO("[audio-prof] {} samples on {} threads", samples, tids.size());
    for (size_t i = 0; i < top.size() && i < 80; ++i)
      REXLOG_INFO("[audio-prof] {:8} {}", top[i].first, top[i].second);
  }
}

}  // namespace

void ProfRegister() {
  if (!ProfEnabled()) return;
  thread_local bool registered = false;
  if (registered) return;
  registered = true;
  std::lock_guard lock(g_prof_mutex);
  static bool started = false;
  if (!started) {
    started = true;
    std::thread(ProfThread).detach();
  }
  g_prof_tids.insert(GetCurrentThreadId());
}

extern "C" REX_FUNC(sub_830A93D8) {
  ProfRegister();
  __imp__sub_830A93D8(ctx, base);
}
#endif

// NHL_AUDIO_GAIN=1: statistics of the voice engine's mix-accumulate kernel
// sub_825CB958(dst r3, src r4, -, count r6, gain f1): dst[i] += src[i] * gain, one
// constant gain per call (no per-sample ramp). Per (caller, dst) it counts calls,
// gain changes and the mean relative step, logged every 5 s.
REX_EXTERN(__imp__sub_825CB958);
namespace {
struct GainStats {
  uint64_t calls = 0, changes = 0, samples = 0;
  double rel_step = 0;
  float last = 0;
  uint32_t count = 0, src = 0;
};
std::mutex g_gain_mutex;
std::map<uint64_t, GainStats> g_gain;
std::chrono::steady_clock::time_point g_gain_dump;
void RecordGain(const PPCContext& ctx) {
  static const bool on = std::getenv("NHL_AUDIO_GAIN") != nullptr;
  if (!on) return;
  std::lock_guard lock(g_gain_mutex);
  const float gain = float(ctx.f1.f64);
  auto& s = g_gain[(uint64_t(uint32_t(ctx.lr)) << 32) | ctx.r3.u32];
  if (s.calls && gain != s.last) {
    ++s.changes;
    const float ref = std::max(std::abs(gain), std::abs(s.last));
    if (ref > 1e-6f) s.rel_step += std::abs(gain - s.last) / ref;
  }
  ++s.calls;
  s.last = gain;
  s.count = ctx.r6.u32;
  s.src = ctx.r4.u32;
  const auto now = std::chrono::steady_clock::now();
  if (now - g_gain_dump < std::chrono::seconds(5)) return;
  g_gain_dump = now;
  for (const auto& [key, g] : g_gain)
    if (g.calls > 100)
      REXLOG_INFO("[audio-gain] lr {:08X} dst {:08X} src {:08X} n {} calls {} changes {} mean_rel_step {:.4f} last {:.4f}",
                  uint32_t(key >> 32), uint32_t(key), g.src, g.count, g.calls, g.changes,
                  g.changes ? g.rel_step / g.changes : 0.0, g.last);
}
}  // namespace

namespace {
bool GuestPtrEdge(uint32_t p) { return p >= 0x40000000 && p < 0xC0000000; }
}  // namespace
namespace {
void VoiceDump(const char* kind, uint32_t key, uint32_t key2, uint32_t dst, uint32_t count,
               uint8_t* base);
void LogGainCall(const PPCContext& ctx, uint32_t fn);
}  // namespace

// NHL_AUDIO_ZIPPER=1: gain continuity of the bus sends. sub_825CB958 (constant gain
// f1) and sub_825CBAB0 (ramp f1 -> f1+f2 over the first 64 samples). Per (caller,
// src buffer r4, dst bus buffer r3) it compares each block's starting gain with the
// previous block's ending gain; a mismatch is a step at the block edge (zipper).
// Logged every 5 s per caller (lr).
namespace {
struct ZipKey { uint32_t lr, voice, dst; bool operator<(const ZipKey& o) const {
  return std::tie(lr, voice, dst) < std::tie(o.lr, o.voice, o.dst); } };
struct ZipStats { uint64_t calls = 0, ramps = 0, joins = 0, steps = 0, big = 0; double rel = 0; };
std::mutex g_zip_mutex;
std::map<ZipKey, float> g_zip_end;
std::map<uint32_t, ZipStats> g_zip;
std::chrono::steady_clock::time_point g_zip_dump;
void RecordZip(const PPCContext& ctx, bool ramp) {
  static const bool on = std::getenv("NHL_AUDIO_ZIPPER") != nullptr;
  if (!on) return;
  const float start = float(ctx.f1.f64);
  const float end = ramp ? float(ctx.f1.f64 + ctx.f2.f64) : start;
  std::lock_guard lock(g_zip_mutex);
  auto& s = g_zip[uint32_t(ctx.lr)];
  {  // one raw sample of 48 consecutive calls per caller, 180 s in
    static std::map<uint32_t, int> raw;
    static const auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(180) && raw[uint32_t(ctx.lr)] < 48) {
      ++raw[uint32_t(ctx.lr)];
      REXLOG_INFO("[audio-zipraw] lr {:08X} r3 {:08X} r4 {:08X} r26 {:08X} r27 {:08X} r28 {:08X} r29 {:08X} r30 {:08X} r31 {:08X} f1 {:.5f} f30 {:.5f}",
                  uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r26.u32, ctx.r27.u32, ctx.r28.u32,
                  ctx.r29.u32, ctx.r30.u32, ctx.r31.u32, ctx.f1.f64, ctx.f30.f64);
    }
  }
  ++s.calls;
  if (ramp) ++s.ramps;
  // Per-voice keys from the call sites: 825DC914 loads the gain from r30 + (r26 + r31) * 4
  // (one slot per voice and channel); 825E5EB0 sends voice object r27 into
  // bus buffer r3. Elsewhere (src, dst).
  const uint32_t lr = uint32_t(ctx.lr);
  ZipKey key{lr, ctx.r4.u32, ctx.r3.u32};
  if (lr == 0x825DC914) key = {lr, ctx.r30.u32 + (ctx.r26.u32 + ctx.r31.u32) * 4, 0};
  else if (lr == 0x825E5EB0) key = {lr, ctx.r27.u32, ctx.r3.u32 ^ (ctx.r4.u32 * 2654435761u)};
  auto [it, fresh] = g_zip_end.try_emplace(key, end);
  if (!fresh) {
    ++s.joins;
    const float prev = it->second;
    const float ref = std::max(std::abs(prev), std::abs(start));
    if (ref > 1e-4f) {
      const float r = std::abs(start - prev) / ref;
      if (r > 0.01f) { ++s.steps; s.rel += r; }
      if (r > 0.01f) {  // a sample of steps: voice, dst, src, previous end -> new start
        static int shown = 0;
        static const auto ts = std::chrono::steady_clock::now();
        if (std::chrono::steady_clock::now() - ts > std::chrono::seconds(185) && shown < 60) {
          ++shown;
          REXLOG_INFO("[audio-zipstep] lr {:08X} voice {:08X} dst {:08X} src {:08X} {:.4f} -> {:.4f} (r31 {:X})",
                      lr, ctx.r27.u32, ctx.r3.u32, ctx.r4.u32, prev, start, ctx.r31.u32);
        }
      }
      if (r > 0.1f) ++s.big;
    }
    it->second = end;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_zip_dump < std::chrono::seconds(5)) return;
  g_zip_dump = now;
  for (auto& [lr, z] : g_zip)
    REXLOG_INFO("[audio-zip] lr {:08X} calls {} ramps {} joins {} steps>1% {} (>10% {}) mean_step {:.3f}",
                lr, z.calls, z.ramps, z.joins, z.steps, z.big, z.steps ? z.rel / z.steps : 0.0);
  g_zip.clear();
  if (g_zip_end.size() > 200000) g_zip_end.clear();
}
}  // namespace

extern "C" REX_FUNC(sub_825CB958) {
  RecordGain(ctx);
  if (uint32_t(ctx.lr) == 0x825DC914 && ctx.r31.u32 == 0) LogGainCall(ctx, 0x825CB958);
  RecordZip(ctx, false);
  // NHL_VOICE_DUMP also gets each submix bus channel as the matrix mixer (825DC914)
  // reads it: src r4 (256), keyed by matrix r30 + input channel r27, once per block.
  if (uint32_t(ctx.lr) == 0x825DC914 && ctx.r31.u32 == 0)
    VoiceDump("bus", ctx.r30.u32 & 0xFFFFFF, ctx.r27.u32, ctx.r4.u32, 256, base);
  __imp__sub_825CB958(ctx, base);
}
REX_EXTERN(__imp__sub_825CBAB0);
extern "C" REX_FUNC(sub_825CBAB0) {
  RecordZip(ctx, true);
  __imp__sub_825CBAB0(ctx, base);
}

// NHL_AUDIO_ARGS=1: call rate + the first calls' arguments of voice-engine functions.
namespace {
struct ArgStats {
  uint64_t calls = 0;
  std::set<uint32_t> objs;
};
std::mutex g_args_mutex;
std::map<uint32_t, ArgStats> g_args;
std::chrono::steady_clock::time_point g_args_dump;
void RecordArgs(uint32_t fn, const PPCContext& ctx) {
  static const bool on = std::getenv("NHL_AUDIO_ARGS") != nullptr;
  if (!on) return;
  std::lock_guard lock(g_args_mutex);
  auto& s = g_args[fn];
  if (s.calls < 6)
    REXLOG_INFO("[audio-args] {:08X} lr {:08X} r3 {:08X} r4 {:08X} r5 {:08X} r6 {:08X} r7 {:08X} r8 {:08X} f1 {} f2 {} f3 {}",
                fn, uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,
                ctx.r8.u32, ctx.f1.f64, ctx.f2.f64, ctx.f3.f64);
  ++s.calls;
  if (s.objs.size() < 512) s.objs.insert(ctx.r3.u32);
  const auto now = std::chrono::steady_clock::now();
  if (now - g_args_dump < std::chrono::seconds(10)) return;
  g_args_dump = now;
  for (const auto& [f, a] : g_args)
    REXLOG_INFO("[audio-args] {:08X} calls {} distinct r3 {}", f, a.calls, a.objs.size());
}
}  // namespace
#define NHL_AUDIO_ARGS_HOOK(addr)              \
  REX_EXTERN(__imp__sub_##addr);               \
  extern "C" REX_FUNC(sub_##addr) {            \
    RecordArgs(0x##addr, ctx);                 \
    __imp__sub_##addr(ctx, base);              \
  }


NHL_AUDIO_ARGS_HOOK(825C5CC0)
NHL_AUDIO_ARGS_HOOK(825C6818)





NHL_AUDIO_ARGS_HOOK(825D52A8)



// NHL_VOICE_DUMP=<dir>: per-voice audio after each voice-engine stage, as 48 kHz
// mono float WAVs, for NHL_VOICE_DUMP_SECS (30) seconds starting
// NHL_VOICE_DUMP_DELAY (165) seconds after the first voice block:
//   rs_<r25>.wav / rs2_<r25>.wav  after the resampler sub_825CAE60 (linear) or
//                 sub_825C3920, as picked by sub_825CDE08 (dst r5, count r3; keyed
//                 by the caller's voice state r25)
//   flt_<r3>.wav  after the filter sub_825CA788 (dst r5, count r7; keyed by state r3)
//   vol_<voice>_<ch>.wav after the gain stage sub_825C3300 (dst r3, 256 samples;
//                 keyed by the caller's voice id r30 / channel r31)
namespace {
struct VoiceFile { FILE* f = nullptr; uint64_t samples = 0, writes = 0; };
std::mutex g_vd_mutex;
const auto g_vd_t0 = std::chrono::steady_clock::now();  // process start
std::map<std::string, VoiceFile> g_vd;
void VoiceHeader(VoiceFile& v) {
  auto u32 = [&](uint32_t x) { std::fwrite(&x, 4, 1, v.f); };
  auto u16 = [&](uint16_t x) { std::fwrite(&x, 2, 1, v.f); };
  const uint32_t data = uint32_t(v.samples * 4);
  std::fseek(v.f, 0, SEEK_SET);
  std::fwrite("RIFF", 1, 4, v.f); u32(36 + data); std::fwrite("WAVEfmt ", 1, 8, v.f);
  u32(16); u16(3); u16(1); u32(48000); u32(48000 * 4); u16(4); u16(32);
  std::fwrite("data", 1, 4, v.f); u32(data);
  std::fseek(v.f, 0, SEEK_END);
}
void VoiceDump(const char* kind, uint32_t key, uint32_t key2, uint32_t dst, uint32_t count,
               uint8_t* base) {
  static const char* dir = std::getenv("NHL_VOICE_DUMP");
  if (!dir || count == 0 || count > 4096) return;
  static const char* only = std::getenv("NHL_VOICE_DUMP_ONLY");  // e.g. "bus"
  if (only && !std::strstr(only, kind)) return;  // comma list, e.g. "fxin,fxout,bus"
  static const auto t0 = g_vd_t0;
  static const double delay = std::getenv("NHL_VOICE_DUMP_DELAY") ? atof(std::getenv("NHL_VOICE_DUMP_DELAY")) : 165;
  static const double secs = std::getenv("NHL_VOICE_DUMP_SECS") ? atof(std::getenv("NHL_VOICE_DUMP_SECS")) : 30;
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::lock_guard lock(g_vd_mutex);
  if (t < delay) return;
  if (t > delay + secs) {
    static bool closed = false;  // under g_vd_mutex
    if (closed) return;
    closed = true;
    for (auto& [k, v] : g_vd) if (v.f) { VoiceHeader(v); std::fclose(v.f); v.f = nullptr; }
    return;
  }
  char name[96];
  if (key2 == 0xFFFFFFFF) std::snprintf(name, sizeof name, "%s_%08X", kind, key);
  else std::snprintf(name, sizeof name, "%s_%03u_%u", kind, key, key2);
  auto& v = g_vd[name];
  if (!v.f) {
    if (v.writes) return;  // closed after an error
    std::string path = std::string(dir) + "/" + name + ".wav";
    v.f = std::fopen(path.c_str(), "wb");
    if (!v.f) {
      v.writes = 1;
      static bool warned = false;  // under g_vd_mutex
      if (!warned) {
        warned = true;
        REXLOG_WARN("[voice-dump] cannot open {} (CRT stream limit?): this and later "
                    "failing voices are not recorded", path);
      }
      return;
    }
    VoiceHeader(v);
    REXLOG_INFO("[voice-dump] open {} at {:.2f} s (mix block {})", name, t, g_mix_frames / 256);
  }
  std::vector<float> s(count);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t w = REX_LOAD_U32(dst + i * 4);
    std::memcpy(&s[i], &w, 4);
  }
  std::fwrite(s.data(), 4, count, v.f);
  v.samples += count;
  if (++v.writes % 64 == 0) { VoiceHeader(v); std::fflush(v.f); }
}
}  // namespace

// NHL_AUDIO_GAINLOG=<file>: raw log of every call to the voice gain stage
// sub_825C3300(dst r3, src r4, ..., gain f1, delta f2): dst = src * gain, ramping
// f1 -> f1+f2 over the first 64 samples of the 256-sample block. Starts
// NHL_AUDIO_GAINLOG_DELAY seconds (default 150) after the first call, lasts 20 s.
// Record: u32 lr, r3..r8, r25..r31, host ms; f32 f1, f2 (all little endian).
REX_EXTERN(__imp__sub_825C3300);
namespace {
void LogGainCall(const PPCContext& ctx, uint32_t fn = 0x825C3300) {
  static const char* path = std::getenv("NHL_AUDIO_GAINLOG");
  if (!path) return;
  static std::mutex m;
  static FILE* file = nullptr;
  static std::chrono::steady_clock::time_point first;
  static bool done = false;
  std::lock_guard lock(m);
  if (done) return;
  const auto now = std::chrono::steady_clock::now();
  if (first.time_since_epoch().count() == 0) first = now;
  static const int delay = std::getenv("NHL_AUDIO_GAINLOG_DELAY") ? std::atoi(std::getenv("NHL_AUDIO_GAINLOG_DELAY")) : 150;
  const auto t = std::chrono::duration_cast<std::chrono::milliseconds>(now - first).count();
  if (t < delay * 1000) return;
  if (t > (delay + 20) * 1000) {
    if (file) std::fclose(file);
    done = true;
    REXLOG_INFO("[audio-gainlog] done");
    return;
  }
  if (!file) file = std::fopen(path, "wb");
  if (!file) { done = true; return; }
  uint32_t rec[16] = {uint32_t(ctx.lr), ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32,
                      ctx.r8.u32, ctx.r25.u32, ctx.r26.u32, ctx.r27.u32, ctx.r28.u32, ctx.r29.u32,
                      ctx.r30.u32, ctx.r31.u32, uint32_t(t), fn};
  float g[3] = {float(ctx.f1.f64), float(ctx.f2.f64), float(ctx.f3.f64)};
  std::fwrite(rec, 4, 16, file);
  std::fwrite(g, 4, 3, file);
}
}  // namespace

extern "C" REX_FUNC(sub_825C3300) {
  LogGainCall(ctx);
  const uint32_t dst = ctx.r3.u32, voice = ctx.r30.u32, ch = ctx.r31.u32;
  __imp__sub_825C3300(ctx, base);
  VoiceDump("vol", voice, ch, dst, 256, base);
}
#define NHL_AUDIO_RAWLOG_HOOK(addr)            \
  REX_EXTERN(__imp__sub_##addr);               \
  extern "C" REX_FUNC(sub_##addr) {            \
    LogGainCall(ctx, 0x##addr);                \
    __imp__sub_##addr(ctx, base);              \
  }
REX_EXTERN(__imp__sub_825CAE60);
REX_EXTERN(__imp__sub_825C3920);
// NHL_AUDIO_CUBIC=1: experiment - run the game's 4-tap (cubic) resampler sub_825C3920
// wherever sub_825CDE08 picked the linear one (same arguments, same call site).
extern "C" REX_FUNC(sub_825CAE60) {  // linear resampler (r8 = 16.16 step)
  static const bool cubic = [] {
    const char* e = std::getenv("NHL_AUDIO_CUBIC");
    const bool on = e && *e == '1';
    if (on) REXLOG_INFO("[audio] NHL_AUDIO_CUBIC: linear resampler -> cubic sub_825C3920");
    return on;
  }();
  LogGainCall(ctx, 0x825CAE60);
  const uint32_t dst = ctx.r5.u32, count = ctx.r3.u32, key = ctx.r25.u32;  // caller voice state
  if (cubic) __imp__sub_825C3920(ctx, base);
  else __imp__sub_825CAE60(ctx, base);
  VoiceDump("rs", key, 0xFFFFFFFF, dst, count, base);
}
extern "C" REX_FUNC(sub_825C3920) {  // the other resampler sub_825CDE08 can pick
  const uint32_t dst = ctx.r5.u32, count = ctx.r3.u32, key = ctx.r25.u32;
  __imp__sub_825C3920(ctx, base);
  VoiceDump("rs2", key, 0xFFFFFFFF, dst, count, base);
}
REX_EXTERN(__imp__sub_825CA788);
// NHL_AUDIO_SEGFIX=1: experiment. The voice chain (sub_825CB220) fills a 256-sample block
// in several segments when its source delivers less (the resampler driver sub_825DFFA8
// then outputs < 256 and stores the count at engine+30880). The filter stages
// sub_825DF410 / sub_825DAD00 still run the biquad sub_825CA788 on 256 samples, so its
// state after a short segment comes from stale samples. Run it on the segment instead.
extern "C" REX_FUNC(sub_825CA788) {  // per-voice biquad (state r3, coefficients r6, count r7)
  static const bool segfix = [] {
    const char* e = std::getenv("NHL_AUDIO_SEGFIX");
    const bool on = e && *e == '1';
    if (on) REXLOG_INFO("[audio] NHL_AUDIO_SEGFIX: filter stages run on the segment length");
    return on;
  }();
  if (segfix && (uint32_t(ctx.lr) == 0x825DF5EC || uint32_t(ctx.lr) == 0x825DAE18) &&
      ctx.r7.u32 == 256) {
    const uint32_t n = REX_LOAD_U32(ctx.r27.u32 + 30880);  // r27 = engine in both stages
    if (n > 0 && n < 256) ctx.r7.u64 = n;
  }
  FpProbe("voice filter 825CA788", ctx);
  LogGainCall(ctx, 0x825CA788);
  const uint32_t dst = ctx.r5.u32, count = ctx.r7.u32, key = ctx.r3.u32;
  __imp__sub_825CA788(ctx, base);
  VoiceDump("flt", key, 0xFFFFFFFF, dst, count, base);
}
REX_EXTERN(__imp__sub_825D1AB0);
extern "C" REX_FUNC(sub_825D1AB0) {  // effect slot on buffer r7 (256 floats, channel 0)
  LogGainCall(ctx, 0x825D1AB0);
  const uint32_t key = ctx.r3.u32 & 0xFFFFFF, buf = ctx.r7.u32;
  VoiceDump("slotin", key, 0, buf, 256, base);
  __imp__sub_825D1AB0(ctx, base);
  VoiceDump("slotout", key, 0, buf, 256, base);
}

// NHL_AUDIO_SRCCHECK=1: verify the per-voice resampler wrapper sub_825CDE08 (args: r3 new
// input, r4 dst, r5 work buffer, r6 history store, r7 channel, r8 channels, r9 new input
// count, r10 output count; stack: +84 history stride, +92 -> history count (u8), +103 work
// offset (u8), +108 16.16 step, +116 -> fraction (u32), +127 linear flag). Per voice
// (fraction pointer) it checks, on the last channel, that the stored history count equals
// history + new - consumed with consumed = (frac0 + n_out * step) >> 16, that the stored
// fraction equals the low 16 bits, and (channel 0, linear) that dst matches a reference
// linear interpolation of work + offset. Logged every 5 s.
REX_EXTERN(__imp__sub_825CDE08);
namespace {
struct SrcCheck { uint64_t calls = 0, hist_bad = 0, frac_bad = 0, kern_checked = 0, kern_bad = 0, short_input = 0;
                  int64_t hist_err_sum = 0; double kern_err_max = 0; };
std::mutex g_src_mutex;
SrcCheck g_src;
std::chrono::steady_clock::time_point g_src_dump;
}  // namespace
extern "C" REX_FUNC(sub_825CDE08) {
  static const bool on = std::getenv("NHL_AUDIO_SRCCHECK") != nullptr;
  if (!on) { __imp__sub_825CDE08(ctx, base); return; }
  const uint32_t sp = ctx.r1.u32;
  const uint32_t dst = ctx.r4.u32, work = ctx.r5.u32, ch = ctx.r7.u32, nch = ctx.r8.u32;
  const uint32_t n_new = ctx.r9.u32, n_out = ctx.r10.u32;
  const uint32_t hist_p = REX_LOAD_U32(sp + 92), frac_p = REX_LOAD_U32(sp + 116);
  const uint32_t off = REX_LOAD_U8(sp + 103), step = REX_LOAD_U32(sp + 108);
  const uint32_t linear = REX_LOAD_U8(sp + 127);
  const uint32_t h = REX_LOAD_U8(hist_p), frac0 = REX_LOAD_U32(frac_p);
  __imp__sub_825CDE08(ctx, base);
  const uint64_t span = uint64_t(frac0 & 0xFFFF) + uint64_t(n_out) * step;
  const uint32_t consumed = uint32_t(span >> 16), frac_end = uint32_t(span & 0xFFFF);
  std::lock_guard lock(g_src_mutex);
  auto& s = g_src;
  ++s.calls;
  const uint32_t total = h + n_new;
  if (uint64_t(((frac0 & 0xFFFF) + uint64_t(n_out - 1) * step) >> 16) + 1 + off >= total) ++s.short_input;
  if (ch + 1 == nch) {
    const int32_t want = int32_t(total) - int32_t(consumed), got = int32_t(REX_LOAD_U8(hist_p));
    if (want != got) { ++s.hist_bad; s.hist_err_sum += got - want; }
    if (REX_LOAD_U32(frac_p) != frac_end) ++s.frac_bad;
  }
  if (ch == 0 && linear && n_out <= 1024) {
    ++s.kern_checked;
    double err = 0;
    for (uint32_t i = 0; i < n_out; ++i) {
      const uint64_t p = uint64_t(frac0 & 0xFFFF) + uint64_t(i) * step;
      const uint32_t idx = uint32_t(p >> 16) + off;
      const float fr = float(p & 0xFFFF) * (1.0f / 65536.0f);
      auto ld = [&](uint32_t a) { const uint32_t w = REX_LOAD_U32(a); float v; std::memcpy(&v, &w, 4); return v; };
      const float a = ld(work + idx * 4), b = ld(work + (idx + 1) * 4);
      const float ref = a + (b - a) * fr, out = ld(dst + i * 4);
      err = std::max(err, double(std::abs(out - ref)));
    }
    s.kern_err_max = std::max(s.kern_err_max, err);
    if (err > 1e-4) ++s.kern_bad;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_src_dump < std::chrono::seconds(5)) return;
  g_src_dump = now;
  REXLOG_INFO("[audio-src] calls {} short_input {} | history mismatches {} (mean err {:+.2f}) fraction mismatches {} | "
              "kernel checked {} bad {} max_err {:.2e}",
              s.calls, s.short_input, s.hist_bad, s.hist_bad ? double(s.hist_err_sum) / s.hist_bad : 0.0,
              s.frac_bad, s.kern_checked, s.kern_bad, s.kern_err_max);
  s = {};
}


// NHL_AUDIO_SRCCHECK=1 also checks the live per-voice resampler driver sub_825DFFA8(state
// r3, engine r4): state +68 step (16.16), +72 fraction, +76 history offset (u16), +78 max
// outputs (u16), +80 history count (u8), +81 taps (u8); engine +30880 new input count.
// Logs the distribution of output counts per block (downstream stages assume 256) and
// whether history count / fraction advance consistently.

// NHL_STAGE_PROBE=1: block-edge continuity of each voice-chain stage's input
// (engine+30860 before the call) and output (engine+30860 after: stages swap the
// in/out descriptors). Per stage instance (r3), channel 0, full 256-sample blocks
// only: the 2nd difference at block samples 0 and 1 vs the block's mean (1.0 =
// continuous; a stale first sample makes s1 >> 1). Logged every 10 s per stage.
namespace {
void ResolutionLog();
struct EdgeTail { float a = 0, b = 0; bool have = false; };
struct EdgeSums { double s0 = 0, s1 = 0; uint64_t n = 0, big1 = 0; };
std::mutex g_stage_mutex;
std::map<uint64_t, EdgeTail> g_stage_tail;          // (fn, obj, io) -> last 2 samples
std::map<uint64_t, EdgeSums> g_stage_sums;          // (fn << 1 | io) -> sums
std::chrono::steady_clock::time_point g_stage_dump;
float LoadF(uint32_t a, uint8_t* base) { const uint32_t w = REX_LOAD_U32(a); float v; std::memcpy(&v, &w, 4); return v; }
void StageEdge(uint32_t fn, uint32_t obj, int io, uint32_t eng, uint8_t* base) {
  if (!GuestPtrEdge(eng)) return;
  const uint32_t desc = REX_LOAD_U32(eng + 30860);
  if (!GuestPtrEdge(desc)) return;
  const uint32_t p = REX_LOAD_U32(desc + 4);
  if (!GuestPtrEdge(p)) return;
  float x[256];
  double inner = 0, mag = 0;
  for (int i = 0; i < 256; ++i) x[i] = LoadF(p + i * 4, base);
  for (int i = 2; i < 256; ++i) { const double d = x[i] - 2.0 * x[i - 1] + x[i - 2]; inner += d * d; mag += std::abs(x[i]); }
  inner /= 254; mag /= 254;
  std::lock_guard lock(g_stage_mutex);
  auto& t = g_stage_tail[(uint64_t(fn) << 33) | (uint64_t(obj) << 1) | io];
  if (t.have && mag > 1e-4 && inner > 0) {
    const double d0 = x[0] - 2.0 * t.b + t.a, d1 = x[1] - 2.0 * x[0] + t.b;
    auto& s = g_stage_sums[(uint64_t(fn) << 1) | io];
    s.s0 += std::min(d0 * d0 / inner, 100.0);
    s.s1 += std::min(d1 * d1 / inner, 100.0);
    if (d1 * d1 > 16 * inner) ++s.big1;
    ++s.n;
  }
  t.a = x[254]; t.b = x[255]; t.have = true;
  const auto now = std::chrono::steady_clock::now();
  if (now - g_stage_dump > std::chrono::seconds(10)) {
    g_stage_dump = now;
    ResolutionLog();
    for (const auto& [k, s] : g_stage_sums)
      REXLOG_INFO("[audio-stage] {:08X} {}: blocks {} mean s0 {:.2f} s1 {:.2f} big-s1 {:.2f}%",
                  uint32_t(k >> 1), (k & 1) ? "out" : "in ", s.n, s.s0 / std::max<uint64_t>(1, s.n),
                  s.s1 / std::max<uint64_t>(1, s.n), 100.0 * s.big1 / std::max<uint64_t>(1, s.n));
    g_stage_sums.clear();
  }
}
// Only full blocks: a short segment (resampler split) is not a block edge.
bool StageProbeOn() {
  static const bool on = std::getenv("NHL_STAGE_PROBE") != nullptr;
  return on;
}
void StageProbe(uint32_t fn, const PPCContext& ctx, int io, uint8_t* base) {
  if (!StageProbeOn()) return;
  const uint32_t eng = ctx.r4.u32;
  if (!GuestPtrEdge(eng) || REX_LOAD_U32(eng + 30880) != 256) return;
  StageEdge(fn, ctx.r3.u32, io, eng, base);
}
}  // namespace

// NHL_STAGE_PROBE=1 also: output resolution of a stage (engine+30860 after the call,
// channel 0, engine+30880 samples). For each sample the value * 32768 is checked for
// being an integer and how many low bits of that integer are zero; a converter that
// loses bits shows a high trailing-zero floor. Logged with the edge stats.
namespace {
struct ResStats { uint64_t samples = 0, non_integer = 0; uint64_t tz_hist[17] = {}; double peak = 0; };
std::map<uint32_t, ResStats> g_res;
void StageResolution(uint32_t fn, uint32_t eng, uint8_t* base) {
  if (!GuestPtrEdge(eng)) return;
  const uint32_t desc = REX_LOAD_U32(eng + 30860), count = REX_LOAD_U32(eng + 30880);
  if (!GuestPtrEdge(desc) || count == 0 || count > 4096) return;
  const uint32_t p = REX_LOAD_U32(desc + 4);
  if (!GuestPtrEdge(p)) return;
  std::lock_guard lock(g_stage_mutex);
  auto& s = g_res[fn];
  for (uint32_t i = 0; i < count; ++i) {
    const double v = double(LoadF(p + i * 4, base));
    if (v == 0) continue;
    s.peak = std::max(s.peak, std::abs(v));
    const double q = v * 32768.0;
    const double r = std::nearbyint(q);
    ++s.samples;
    if (std::abs(q - r) > 1e-3) { ++s.non_integer; continue; }
    int64_t iv = int64_t(r);
    int tz = 0;
    while (tz < 16 && iv != 0 && (iv & 1) == 0) { iv >>= 1; ++tz; }
    ++s.tz_hist[tz];
  }
}
void ResolutionLog() {
  for (auto& [fn, s] : g_res) {
    std::string h;
    for (int i = 0; i <= 8; ++i) h += fmt::format(" {}:{:.1f}%", i, 100.0 * s.tz_hist[i] / std::max<uint64_t>(1, s.samples));
    REXLOG_INFO("[audio-res] {:08X}: samples {} non-int16 {:.1f}% peak {:.3f} | trailing-zero bits{}",
                fn, s.samples, 100.0 * s.non_integer / std::max<uint64_t>(1, s.samples), s.peak, h);
  }
  g_res.clear();
}
}  // namespace
#define NHL_STAGE_HOOK(addr)                                       \
  REX_EXTERN(__imp__sub_##addr);                                   \
  extern "C" REX_FUNC(sub_##addr) {                                \
    StageProbe(0x##addr, ctx, 0, base);                            \
    const uint32_t r3 = ctx.r3.u32, r4 = ctx.r4.u32;              \
    __imp__sub_##addr(ctx, base);                                  \
    if (!StageProbeOn()) return;                                   \
    PPCContext probe = ctx;                                        \
    probe.r3.u64 = r3; probe.r4.u64 = r4;                          \
    StageProbe(0x##addr, probe, 1, base);                          \
    StageResolution(0x##addr, r4, base);                           \
  }
NHL_STAGE_HOOK(825E8268)
NHL_STAGE_HOOK(825DC148)
// NHL_COPY_CHECK=1: sub_825DF710 (channel routing / copy stage, engine r4): compare its
// output (engine+30860 after the call, the stages swap) with its input (engine+30860
// before), channel 0, engine+30880 samples, and look for a shift (repeat / drop).
REX_EXTERN(__imp__sub_825DF710);
namespace {
uint64_t g_copy_calls = 0, g_copy_equal = 0, g_copy_shift[9] = {}, g_copy_other = 0;
int g_copy_shown = 0;
std::chrono::steady_clock::time_point g_copy_dump;
}  // namespace
extern "C" REX_FUNC(sub_825DF710) {
  static const bool check = std::getenv("NHL_COPY_CHECK") != nullptr;
  const uint32_t r3 = ctx.r3.u32, eng = ctx.r4.u32;
  StageProbe(0x825DF710, ctx, 0, base);
  std::vector<float> in;
  uint32_t n_in = 0, in_stride = 0, in_p = 0;
  if (check && GuestPtrEdge(eng)) {
    const uint32_t d = REX_LOAD_U32(eng + 30860);
    n_in = REX_LOAD_U32(eng + 30880);
    if (GuestPtrEdge(d) && n_in && n_in <= 4096) {
      const uint32_t p = REX_LOAD_U32(d + 4);
      in_stride = REX_LOAD_U16(d + 14);
      in_p = p;
      in.resize(n_in);
      for (uint32_t i = 0; i < n_in; ++i) in[i] = LoadF(p + i * 4, base);
    }
  }
  __imp__sub_825DF710(ctx, base);
  if (StageProbeOn()) {
    PPCContext probe = ctx;
    probe.r3.u64 = r3; probe.r4.u64 = eng;
    StageProbe(0x825DF710, probe, 1, base);
    StageResolution(0x825DF710, eng, base);
  }
  if (in.empty()) return;
  const uint32_t d = REX_LOAD_U32(eng + 30860), n_out = REX_LOAD_U32(eng + 30880);
  if (!GuestPtrEdge(d) || n_out <= 8 || n_in <= 8 || n_out > 4096) return;
  const uint32_t p = REX_LOAD_U32(d + 4);
  std::vector<float> out(n_out);
  for (uint32_t i = 0; i < n_out; ++i) out[i] = LoadF(p + i * 4, base);
  std::lock_guard lock(g_stage_mutex);
  ++g_copy_calls;
  auto matches = [&](int shift) {  // out[i] == in[i + shift]
    uint32_t cmp = 0;
    for (uint32_t i = 0; i < n_out; ++i) {
      const int64_t j = int64_t(i) + shift;
      if (j < 0 || j >= int64_t(n_in)) continue;
      if (std::abs(out[i] - in[size_t(j)]) > 1e-6f) return false;
      ++cmp;
    }
    return cmp > 8;
  };
  if (n_in == n_out && matches(0)) { ++g_copy_equal; }
  else {
    int found = 99;
    for (int s = -4; s <= 4 && found == 99; ++s) if (s != 0 && matches(s)) found = s;
    if (found != 99) ++g_copy_shift[found + 4]; else ++g_copy_other;
    if (g_copy_shown < 12) {
      ++g_copy_shown;
      {
        // second channel of input / output (stride floats on)
        const uint32_t so = REX_LOAD_U16(d + 14);
        auto at = [&](uint32_t q, uint32_t i) { return LoadF(q + i * 4, base); };
        REXLOG_INFO("[audio-copy]   in ch1 mid {:.4f} {:.4f} {:.4f}", at(in_p + in_stride * 4, n_in / 2),
                    at(in_p + in_stride * 4, n_in / 2 + 1), at(in_p + in_stride * 4, n_in / 2 + 2));
        REXLOG_INFO("[audio-copy]   out ch1 (stride {}) mid {:.4f} {:.4f} {:.4f}; channels byte46(stage)={} ",
                    so, at(p + so * 4, n_out / 2), at(p + so * 4, n_out / 2 + 1), at(p + so * 4, n_out / 2 + 2), REX_LOAD_U8(r3 + 46));
      }
      REXLOG_INFO("[audio-copy] stage {:08X}: n_in {} n_out {} stride {} shift {} | in {:.4f} {:.4f} {:.4f} out {:.4f} {:.4f} {:.4f}",
                  r3, n_in, n_out, in_stride, found == 99 ? std::string("none") : std::to_string(found),
                  in[n_in / 2], in[n_in / 2 + 1], in[n_in / 2 + 2], out[n_out / 2], out[n_out / 2 + 1], out[n_out / 2 + 2]);
    }
  }
  const auto t = std::chrono::steady_clock::now();
  if (t - g_copy_dump > std::chrono::seconds(10)) {
    g_copy_dump = t;
    REXLOG_INFO("[audio-copy] calls {} identical {} shifted -4..4: {} {} {} {} _ {} {} {} {} other {}", g_copy_calls,
                g_copy_equal, g_copy_shift[0], g_copy_shift[1], g_copy_shift[2], g_copy_shift[3],
                g_copy_shift[5], g_copy_shift[6], g_copy_shift[7], g_copy_shift[8], g_copy_other);
    g_copy_calls = g_copy_equal = g_copy_other = 0;
    for (auto& v : g_copy_shift) v = 0;
  }
}
REX_EXTERN(__imp__sub_825DFFA8);
namespace {
struct DrvCheck { uint64_t calls = 0, ran = 0, out256 = 0, out_lo = 0, out_hi = 0, out_zero = 0,
                  hist_bad = 0, frac_bad = 0; uint64_t resumed = 0, short_runs = 0; std::map<uint32_t, int> last_short; uint32_t min_out = 0xFFFFFFFF, max_out = 0; int64_t hist_err = 0; };
DrvCheck g_drv;
std::chrono::steady_clock::time_point g_drv_dump;
}  // namespace
// Mono voices: recompute the linear resampler's output from the work buffer it read
// (history + new input at engine+64) and compare with what the recompiled code wrote.
namespace {
struct KernStats { uint64_t blocks = 0, bad = 0; double max_err = 0; int shown = 0; };
KernStats g_kern;
std::chrono::steady_clock::time_point g_kern_dump;
void KernelCheck(uint32_t work, uint32_t out, uint32_t chans, uint32_t frac0, uint32_t step,
                 uint32_t count, uint8_t* base) {
  if (chans != 1 || !GuestPtrEdge(work) || !GuestPtrEdge(out) || count == 0 || count > 256) return;
  auto ld = [&](uint32_t a) { const uint32_t w = REX_LOAD_U32(a); float v; std::memcpy(&v, &w, 4); return v; };
  double err = 0;
  int worst = -1;
  for (uint32_t i = 0; i < count; ++i) {
    const uint64_t p = uint64_t(frac0) + uint64_t(i) * step;
    const uint32_t idx = uint32_t(p >> 16);
    const float fr = float(p & 0xFFFF) * (1.0f / 65536.0f);
    const float a = ld(work + idx * 4), b = ld(work + (idx + 1) * 4);
    const double e = std::abs(double(ld(out + i * 4)) - double(a + (b - a) * fr));
    if (e > err) { err = e; worst = int(i); }
  }
  std::lock_guard lock(g_src_mutex);
  ++g_kern.blocks;
  g_kern.max_err = std::max(g_kern.max_err, err);
  if (err > 1e-4) {
    ++g_kern.bad;
    if (g_kern.shown < 12) {
      ++g_kern.shown;
      const uint64_t p = uint64_t(frac0) + uint64_t(worst) * step;
      REXLOG_INFO("[audio-kern] bad block: count {} step {:08X} frac0 {:04X} worst i {} err {:.5f} "
                  "out {:.5f} (idx {} fr {:.4f} w {:.5f} {:.5f})",
                  count, step, frac0, worst, err, ld(out + worst * 4), uint32_t(p >> 16),
                  (p & 0xFFFF) / 65536.0, ld(work + uint32_t(p >> 16) * 4),
                  ld(work + (uint32_t(p >> 16) + 1) * 4));
    }
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_kern_dump > std::chrono::seconds(5)) {
    g_kern_dump = now;
    REXLOG_INFO("[audio-kern] mono blocks {} bad {} max_err {:.2e}", g_kern.blocks, g_kern.bad,
                g_kern.max_err);
    g_kern = {};
    g_kern.shown = 12;  // details only for the first interval
  }
}
}  // namespace
// NHL_HISTORY_CHECK=1: the resampler driver keeps h (state+80) carried-over input
// samples per channel in the voice state at state + u16(state+76), 6 floats per
// channel. Snapshot them after each call; at the next call of the same voice,
// check nobody changed them in between.
namespace {
struct HistSnap { uint32_t h = 0, ch = 0; float v[2][6] = {}; };
std::mutex g_hist_mutex;
std::map<uint32_t, HistSnap> g_hist;
uint64_t g_hist_calls = 0, g_hist_bad = 0, g_hist_bad_voices = 0;
std::set<uint32_t> g_hist_bad_set;
std::chrono::steady_clock::time_point g_hist_dump;
void HistRead(uint32_t st, HistSnap& s, uint8_t* base) {
  const uint32_t store = st + REX_LOAD_U16(st + 76);
  s.h = REX_LOAD_U8(st + 80);
  s.ch = std::min<uint32_t>(REX_LOAD_U8(st + 46), 2);
  for (uint32_t c = 0; c < s.ch; ++c)
    for (uint32_t k = 0; k < std::min<uint32_t>(s.h, 6); ++k) {
      const uint32_t w = REX_LOAD_U32(store + (c * 6 + k) * 4);
      std::memcpy(&s.v[c][k], &w, 4);
    }
}
void HistBefore(uint32_t st, uint8_t* base) {
  static const bool on = std::getenv("NHL_HISTORY_CHECK") != nullptr;
  if (!on || !GuestPtrEdge(st)) return;
  HistSnap now;
  HistRead(st, now, base);
  std::lock_guard lock(g_hist_mutex);
  ++g_hist_calls;
  auto it = g_hist.find(st);
  if (it != g_hist.end() && it->second.h == now.h && it->second.ch == now.ch) {
    bool same = true;
    for (uint32_t c = 0; c < now.ch; ++c)
      for (uint32_t k = 0; k < std::min<uint32_t>(now.h, 6); ++k)
        if (std::memcmp(&now.v[c][k], &it->second.v[c][k], 4) != 0) same = false;
    if (!same) {
      ++g_hist_bad;
      if (g_hist_bad_set.insert(st).second && g_hist_bad_set.size() <= 10)
        REXLOG_INFO("[audio-hist] voice {:08X}: history changed between blocks (h {}, ch {}): "
                    "saved {:.5f} {:.5f} now {:.5f} {:.5f}",
                    st, now.h, now.ch, it->second.v[0][0], it->second.v[0][1], now.v[0][0], now.v[0][1]);
    }
  }
  const auto t = std::chrono::steady_clock::now();
  if (t - g_hist_dump > std::chrono::seconds(10)) {
    g_hist_dump = t;
    REXLOG_INFO("[audio-hist] calls {} history overwritten {} (voices {})", g_hist_calls, g_hist_bad,
                g_hist_bad_set.size());
    g_hist_calls = g_hist_bad = 0;
  }
}
void HistAfter(uint32_t st, uint8_t* base) {
  static const bool on = std::getenv("NHL_HISTORY_CHECK") != nullptr;
  if (!on || !GuestPtrEdge(st)) return;
  HistSnap s;
  HistRead(st, s, base);
  std::lock_guard lock(g_hist_mutex);
  g_hist[st] = s;
}
}  // namespace
// NHL_PITCH_PROBE=1: per voice, how often the resampler step (16.16 pitch ratio at
// state+68) changes from one call to the next, and by how much.
namespace {
struct PitchStats { uint32_t last = 0; uint64_t calls = 0, changes = 0; double rel = 0, max_rel = 0; };
std::mutex g_pitch_mutex;
std::map<uint32_t, PitchStats> g_pitch;
std::chrono::steady_clock::time_point g_pitch_dump;
void PitchProbe(uint32_t st, uint8_t* base) {
  static const bool on = std::getenv("NHL_PITCH_PROBE") != nullptr;
  if (!on || !GuestPtrEdge(st)) return;
  const uint32_t step = REX_LOAD_U32(st + 68);
  std::lock_guard lock(g_pitch_mutex);
  auto& p = g_pitch[st];
  if (p.calls && step != p.last && p.last) {
    ++p.changes;
    const double r = std::abs(double(step) - double(p.last)) / double(p.last);
    p.rel += r;
    p.max_rel = std::max(p.max_rel, r);
  }
  ++p.calls;
  p.last = step;
  const auto t = std::chrono::steady_clock::now();
  if (t - g_pitch_dump > std::chrono::seconds(10)) {
    g_pitch_dump = t;
    uint64_t voices = 0, changing = 0, calls = 0, changes = 0;
    std::vector<std::pair<double, uint32_t>> top;
    for (auto& [v, s] : g_pitch) {
      ++voices; calls += s.calls; changes += s.changes;
      if (s.calls > 100 && s.changes * 4 > s.calls) { ++changing; top.push_back({double(s.changes) / s.calls, v}); }
    }
    REXLOG_INFO("[audio-pitch] voices {} calls {} step changes {} ({:.1f}%) | voices changing pitch on >25% of blocks: {}",
                voices, calls, changes, 100.0 * changes / std::max<uint64_t>(1, calls), changing);
    std::sort(top.rbegin(), top.rend());
    for (size_t i = 0; i < top.size() && i < 6; ++i) {
      auto& s = g_pitch[top[i].second];
      REXLOG_INFO("[audio-pitch]   voice {:08X}: changes on {:.0f}% of {} blocks, mean step change {:.4f}% (max {:.3f}%), step now {:08X}",
                  top[i].second, 100 * top[i].first, s.calls, 100 * s.rel / std::max<uint64_t>(1, s.changes), 100 * s.max_rel, s.last);
    }
    g_pitch.clear();
  }
}
}  // namespace
extern "C" REX_FUNC(sub_825DFFA8) {
  static const bool on = std::getenv("NHL_AUDIO_SRCCHECK") != nullptr;
  if (!on) {
    const uint32_t r3s = ctx.r3.u32, r4s = ctx.r4.u32;
    HistBefore(r3s, base);
    PitchProbe(r3s, base);
    StageProbe(0x825DFFA8, ctx, 0, base);
    __imp__sub_825DFFA8(ctx, base);
    if (StageProbeOn()) {
      PPCContext probe = ctx;
      probe.r3.u64 = r3s; probe.r4.u64 = r4s;
      StageProbe(0x825DFFA8, probe, 1, base);
    }
    HistAfter(r3s, base);
    {  // NHL_VOICE_DUMP kind "voice": each voice after its resampler (channel 0)
      const uint32_t d = REX_LOAD_U32(r4s + 30860), cnt = REX_LOAD_U32(r4s + 30880);
      if (GuestPtrEdge(d) && cnt && cnt <= 256)
        VoiceDump("voice", r3s & 0xFFFFFF, 0xFFFFFFFF, REX_LOAD_U32(d + 4), cnt, base);
    }
    return;
  }
  { static int n = 0; if (n < 3) { ++n; REXLOG_INFO("[audio-srclr] 825DFFA8 lr {:08X}", uint32_t(ctx.lr)); } }
  const uint32_t st = ctx.r3.u32, eng = ctx.r4.u32;
  const uint32_t step = REX_LOAD_U32(st + 68), frac0 = REX_LOAD_U32(st + 72);
  const uint32_t maxout = REX_LOAD_U16(st + 78), h = REX_LOAD_U8(st + 80), taps = REX_LOAD_U8(st + 81);
  const uint32_t n_new = REX_LOAD_U32(eng + 30880);
  const uint32_t rate_tag_before = REX_LOAD_U32(st + 64);
  const uint32_t in_desc = REX_LOAD_U32(eng + 30860), out_desc = REX_LOAD_U32(eng + 30864);
  const uint32_t in_ptr = in_desc ? REX_LOAD_U32(in_desc + 4) : 0, out_ptr = out_desc ? REX_LOAD_U32(out_desc + 4) : 0;
  const uint32_t work = REX_LOAD_U32(eng + 64), chans = REX_LOAD_U8(st + 46);
  __imp__sub_825DFFA8(ctx, base);
  KernelCheck(work, out_ptr, chans, frac0, step, REX_LOAD_U32(eng + 30880), base);
  std::lock_guard lock(g_src_mutex);
  auto& s = g_drv;
  ++s.calls;
  if (REX_LOAD_U32(st + 64) != rate_tag_before && rate_tag_before != 0) {}  // early-out path
  const int64_t avail = int64_t(h) + n_new - taps + 1;
  uint32_t out = 0;
  if (avail > 0) out = step == 0 ? 8192u : uint32_t(((uint64_t(avail) << 16) - frac0 - 1) / step);
  if (out > maxout) out = maxout;
  if (REX_LOAD_U8(st + 80) != h || REX_LOAD_U32(st + 72) != frac0 || out) {
    ++s.ran;
    s.min_out = std::min(s.min_out, out);
    s.max_out = std::max(s.max_out, out);
    if (out == 256) ++s.out256; else if (out == 0) ++s.out_zero; else if (out < 256) ++s.out_lo; else ++s.out_hi;
    // A short block followed by a full one on the same voice = mid-stream starvation
    // (not the end of a sound).
    int& ls = s.last_short[st];
    if (out < 256) {
      static int shown = 0;
      if (shown < 40) {
        ++shown;
        REXLOG_INFO("[audio-srcshort] voice {:08X} out {} n_new {} hist {} taps {} step {:08X} frac {:04X} max {} in {:08X} out_ptr {:08X} work {:08X}",
                    st, out, n_new, h, taps, step, frac0, maxout, in_ptr, out_ptr, REX_LOAD_U32(eng + 64));
      }
    }
    if (out < 256) { if (!ls) ++s.short_runs; ls = 1; }
    else { if (ls) ++s.resumed; ls = 0; }
    const uint64_t span = uint64_t(frac0) + uint64_t(out) * step;
    const int32_t want = int32_t(h + n_new) - int32_t(span >> 16);
    const int32_t got = int32_t(REX_LOAD_U8(st + 80));
    if (want != got) { ++s.hist_bad; s.hist_err += got - want; }
    if (REX_LOAD_U32(st + 72) != uint32_t(span & 0xFFFF)) ++s.frac_bad;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_drv_dump < std::chrono::seconds(5)) return;
  g_drv_dump = now;
  REXLOG_INFO("[audio-srcdrv] calls {} ran {} | out==256 {} <256 {} >256 {} zero {} (min {} max {}) | "
              "history mismatches {} (mean {:+.2f}) fraction mismatches {} | short runs {} resumed-after-short {}",
              s.calls, s.ran, s.out256, s.out_lo, s.out_hi, s.out_zero, s.min_out, s.max_out,
              s.hist_bad, s.hist_bad ? double(s.hist_err) / s.hist_bad : 0.0, s.frac_bad, s.short_runs, s.resumed);
  auto keep = std::move(s.last_short);
  s = {};
  s.last_short = std::move(keep);
}

// Bus effect slot sub_825C1238(effect r3, engine r4, ...): reads the engine's input
// buffer descriptor at r4+30860 and output at r4+30864 ({+4 ptr, +14 channel stride
// in floats}). NHL_VOICE_DUMP gets channels 0-2 before (fxin) and after (fxout).
REX_EXTERN(__imp__sub_825C1238);
extern "C" REX_FUNC(sub_825C1238) {
  LogGainCall(ctx, 0x825C1238);
  const uint32_t fx = ctx.r3.u32, eng = ctx.r4.u32;
  auto chan = [&](uint32_t desc_off, uint32_t ch) -> uint32_t {
    const uint32_t d = REX_LOAD_U32(eng + desc_off);
    if (d < 0x40000000 || d >= 0xC0000000) return 0;
    const uint32_t p = REX_LOAD_U32(d + 4);
    const uint32_t stride = REX_LOAD_U16(d + 14);
    if (p < 0x40000000 || p >= 0xC0000000) return 0;
    return p + ch * stride * 4;
  };
  for (uint32_t c = 0; c < 3; ++c)
    if (uint32_t p = chan(30860, c)) VoiceDump("fxin", fx & 0xFFFFFF, c, p, 256, base);
  __imp__sub_825C1238(ctx, base);
  for (uint32_t c = 0; c < 3; ++c)
    if (uint32_t p = chan(30860, c)) VoiceDump("fxout", fx & 0xFFFFFF, c, p, 256, base);  // stages swap in/out
  for (uint32_t c = 0; c < 3; ++c)
    if (uint32_t p = chan(30864, c)) VoiceDump("fxoutb", fx & 0xFFFFFF, c, p, 256, base);
}
NHL_AUDIO_RAWLOG_HOOK(825C95B0)
NHL_AUDIO_RAWLOG_HOOK(825D1898)

// XMA output reader: log pre-call args (fn id 0x825B7470) and the return value
// (separate record, fn id 0x825B7471, return value in r3 slot).
REX_EXTERN(__imp__sub_825B7470);
// NHL_CONVERT_CHECK=1: sub_825B7470(dst r3, -, ring r5, byte pos r6, channels r7,
// count r8 from pos, count r9 from the ring start) converts big-endian int16 PCM to
// float (x / 32768) with unaligned vector loads/stores (lvlx/lvrx, stvlx/stvrx). For
// mono calls, compare every output float with its source sample and report
// mismatches by source / destination alignment.
namespace {
struct ConvStats { uint64_t calls = 0, bad_calls = 0, samples = 0, bad = 0; uint64_t bad_by_align[16][4] = {}; uint64_t by_align[16][4] = {}; int shown = 0; };
std::mutex g_conv_mutex;
ConvStats g_conv;
std::chrono::steady_clock::time_point g_conv_dump;
}  // namespace
extern "C" REX_FUNC(sub_825B7470) {
  LogGainCall(ctx, 0x825B7470);
  static const bool check = std::getenv("NHL_CONVERT_CHECK") != nullptr;
  const uint32_t dst = ctx.r3.u32, ring = ctx.r5.u32, pos = ctx.r6.u32 & ~1u, chans = ctx.r7.u32;
  const uint32_t n1 = ctx.r8.u32, n2 = ctx.r9.u32;
  __imp__sub_825B7470(ctx, base);
  LogGainCall(ctx, 0x825B7471);
if (check) 
  {  // NHL_CONVERT_CHECK: is each read contiguous with the previous read of the same ring?
    static std::map<uint64_t, uint32_t> next_pos;  // (ring, chans) -> expected next byte pos
    static uint64_t reads = 0, contiguous = 0, gaps = 0, rewinds = 0, fresh = 0;
    static int shown = 0;
    static std::chrono::steady_clock::time_point dump;
    const uint32_t frame_bytes = 2 * std::max<uint32_t>(1, chans);
    const uint32_t end_pos = n2 ? n2 * frame_bytes : pos + n1 * frame_bytes;
    std::lock_guard lock2(g_conv_mutex);
    const uint64_t key = (uint64_t(ring) << 8) | chans;
    auto it = next_pos.find(key);
    ++reads;
    if (it == next_pos.end()) ++fresh;
    else if (it->second == pos || (pos == 0 && it->second % 2048 == 0)) ++contiguous;  // incl. ring wrap
    else {
      const int32_t delta = int32_t(pos) - int32_t(it->second);
      if (delta > 0) ++gaps; else ++rewinds;
      if (shown < 20) {
        ++shown;
        REXLOG_INFO("[audio-cont] ring {:08X} ch {}: read at {} but previous read ended at {} ({:+d} bytes = {:+d} frames); n1 {} n2 {}",
                    ring, chans, pos, it->second, delta, delta / int32_t(frame_bytes), n1, n2);
      }
    }
    next_pos[key] = end_pos;
    const auto now = std::chrono::steady_clock::now();
    if (now - dump > std::chrono::seconds(10)) {
      dump = now;
      REXLOG_INFO("[audio-cont] reads {} contiguous {} gaps {} rewinds {} new-stream {}", reads, contiguous, gaps, rewinds, fresh);
      reads = contiguous = gaps = rewinds = fresh = 0;
    }
  }
  if (!check || chans != 1 || n1 + n2 == 0 || n1 + n2 > 4096 || !GuestPtrEdge(dst)) return;
  auto src_at = [&](uint32_t i) -> float {
    const uint32_t a = i < n1 ? ring + pos + i * 2 : ring + (i - n1) * 2;
    return float(int16_t(REX_LOAD_U16(a))) / 32768.0f;
  };
  uint64_t bad = 0;
  int first_bad = -1;
  for (uint32_t i = 0; i < n1 + n2; ++i) {
    const uint32_t w = REX_LOAD_U32(dst + i * 4);
    float v;
    std::memcpy(&v, &w, 4);
    if (std::abs(v - src_at(i)) > 1e-6f) { if (first_bad < 0) first_bad = int(i); ++bad; }
  }
  std::lock_guard lock(g_conv_mutex);
  auto& s = g_conv;
  const uint32_t sa = (ring + pos) & 15, da = dst & 15;
  ++s.calls;
  s.samples += n1 + n2;
  ++s.by_align[sa][da / 4];
  if (bad) {
    ++s.bad_calls;
    s.bad += bad;
    ++s.bad_by_align[sa][da / 4];
    if (s.shown < 10) {
      ++s.shown;
      const uint32_t w = REX_LOAD_U32(dst + first_bad * 4);
      float v;
      std::memcpy(&v, &w, 4);
      REXLOG_INFO("[audio-conv] bad call: n1 {} n2 {} src align {} dst align {}: {} of {} samples wrong, "
                  "first at {} (got {:.5f}, want {:.5f})",
                  n1, n2, sa, da, bad, n1 + n2, first_bad, v, src_at(first_bad));
    }
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - g_conv_dump > std::chrono::seconds(10)) {
    g_conv_dump = now;
    std::string al;
    for (int a = 0; a < 16; a += 2)
      for (int d = 0; d < 4; ++d)
        if (s.by_align[a][d])
          al += fmt::format(" s{}d{}:{}/{}", a, d * 4, s.bad_by_align[a][d], s.by_align[a][d]);
    REXLOG_INFO("[audio-conv] mono calls {} bad {} | samples {} wrong {} | bad/total by src,dst align:{}",
                s.calls, s.bad_calls, s.samples, s.bad, al);
    const int shown = s.shown;
    s = {};
    s.shown = shown;
  }
}
REX_EXTERN(__imp__sub_825DFF00);
extern "C" REX_FUNC(sub_825DFF00) {  // resampler input-needed query (r6 = wanted outputs)
  static const bool on = std::getenv("NHL_AUDIO_SRCCHECK") != nullptr;
  if (on) { static int n = 0; if (n < 3) { ++n; REXLOG_INFO("[audio-srclr] 825DFF00 lr {:08X}", uint32_t(ctx.lr)); } }
  __imp__sub_825DFF00(ctx, base);
}

// NHL_CHAIN_PROBE=1: the voice-chain orchestrator sub_825CB220(engine r3, stages r4,
// chain r5) runs stages[0..chain+70] (8-byte entries: stage object at +0; process
// function at vtable +8). Logs each distinct stage-function sequence once, with how
// often it ran, every 10 s.
REX_EXTERN(__imp__sub_825CB220);
namespace {
std::mutex g_chain_mutex;
std::map<std::vector<uint32_t>, uint64_t> g_chains;
std::chrono::steady_clock::time_point g_chain_dump;
bool GuestPtr(uint32_t p) { return p >= 0x40000000 && p < 0xC0000000; }
}  // namespace
extern "C" REX_FUNC(sub_825CB220) {
  static const bool on = std::getenv("NHL_CHAIN_PROBE") != nullptr;
  if (on) {
    const uint32_t stages = ctx.r4.u32, chain = ctx.r5.u32;
    std::vector<uint32_t> seq;
    if (GuestPtr(stages) && GuestPtr(chain)) {
      const uint32_t n = REX_LOAD_U8(chain + 70);
      for (uint32_t i = 0; i <= n && i < 16; ++i) {
        const uint32_t table = REX_LOAD_U32(stages + i * 8);  // stage function table
        seq.push_back(table >= 0x82000000 && table < 0x84000000 ? REX_LOAD_U32(table + 8) : table);
      }
    }
    std::lock_guard lock(g_chain_mutex);
    ++g_chains[seq];
    const auto now = std::chrono::steady_clock::now();
    if (now - g_chain_dump > std::chrono::seconds(10)) {
      g_chain_dump = now;
      for (const auto& [s, count] : g_chains) {
        std::string line;
        for (uint32_t fn : s) line += fmt::format(" {:08X}", fn);
        REXLOG_INFO("[audio-chain] x{}:{}", count, line);
      }
      g_chains.clear();
    }
  }
  __imp__sub_825CB220(ctx, base);
}
