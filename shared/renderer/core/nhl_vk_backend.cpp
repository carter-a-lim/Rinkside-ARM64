#include "shared/renderer/core/nhl_vk_backend.h"
#include "shared/renderer/core/nhl_present_pacing.h"
#include "shared/performance/pacing_priority.h"
#include "shared/renderer/core/frame_log.h"
#include "shared/renderer/core/nhl_direct_backend.h"
#include "shared/diagnostics/menu_probe.h"
#include "shared/input/menu_kbm.h"
#include "shared/frontend/branding.h"
#include "shared/performance/frame_pacing.h"
#include <rex/graphics/pipeline/shader/interpreter.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include "shared/diagnostics/cp_prof.h"
#include "shared/diagnostics/cpu_sampler.h"
#include "shared/diagnostics/visual_integrity_diag.h"
#include "shared/performance/perf_mode.h"
#include "shared/renderer/direct/reference.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#include <cstring>

#include <rex/graphics/register_file.h>
#include <rex/system/xmemory.h>
#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <array>
#include <rex/graphics/pipeline/texture/util.h>
#include "shared/gameplay/skater_state.h"
#include "shared/gameplay/threes_score.h"
#include "shared/renderer/core/puck_shadow.h"
#include "shared/renderer/core/officials.h"
#include "shared/renderer/core/officials_vk.inl"

// Win32 keyboard poll for the F9 hotkey capture (declared directly to keep
// <windows.h> out of this TU, mirroring the D3D12 path).
extern "C" __declspec(dllimport) short __stdcall GetAsyncKeyState(int v_key);

namespace {
// Slow-frame attribution (NHL_SLOW_FRAME_MS, e.g. 100): on a frame this long,
// dump the guest GPU wait poll delta and the state of every thread of ours, so
// a thread blocked inside the driver can be told from one the OS descheduled
// (the RIP sampler counts a preempted thread as busy and cannot). One
// SystemProcessInformation snapshot per reported frame, a hard cap on reports.
constexpr int kMaxSlowReports = 400;
constexpr int kMaxThreadLines = 14;

const char* WaitReasonName(unsigned reason) {
  static const char* const kNames[] = {
      "Executive", "FreePage", "PageIn", "PoolAllocation", "DelayExecution", "Suspended",
      "UserRequest", "EventPair", "Queue", "LpcReceive", "LpcReply", "VirtualMemory",
      "PageOut", "Rendezvous", "KeyedEvent", "Terminated", "ProcessInSwap", "CpuRateControl",
      "CalloutStack", "Kernel", "Resource", "PushLock", "Mutex", "QuantumEnd", "DispatchInt",
      "Preempted", "YieldExecution", "FastMutex", "GuardedMutex", "Rundown",
      "AlertByThreadId", "DeferredPreempt", "PhysicalFault", "IoRing", "MdlCache", "Rcu",
  };
  constexpr unsigned kCount = sizeof(kNames) / sizeof(kNames[0]);
  return reason < kCount ? kNames[reason] : "?";
}

const char* ThreadStateName(unsigned state) {
  switch (state) {
    case 1: return "Ready";
    case 2: return "Running";
    case 3: return "Standby";
    case 5: return "Waiting";
    case 6: return "Transition";
    case 7: return "Deferred";
    default: return "Other";
  }
}

struct ThreadTimes {
  uint64_t kernel = 0, user = 0, ctx = 0;
};
std::mutex g_slow_mutex;
std::unordered_map<uint32_t, ThreadTimes> g_thread_prev;
uint32_t g_slow_reports = 0;
double g_last_guest_wait_ms = -1.0;  // the poll delta of the previous frame

double SlowFrameThreshold() {
  static const double value = [] {
    const char* e = std::getenv("NHL_SLOW_FRAME_MS");
    return (e && *e) ? std::atof(e) : 0.0;
  }();
  return value;
}

// The frame that just ended was this long: when it is a slow one, log its
// attribution. Bounded: nothing is logged until the threshold env is set, and
// at most kMaxSlowReports lines per process.
void ReportSlowFrame(double frame_ms, uint64_t draws, uint64_t frames_total, bool swapped) {
  nhl::frame_pacing::GuestWaitStats guest = nhl::frame_pacing::TakeGuestWaitStats();
  const double previous_guest_ms = g_last_guest_wait_ms;
  g_last_guest_wait_ms = guest.total_ms;
  const double threshold = SlowFrameThreshold();
  if (threshold <= 0.0 || frame_ms < threshold) return;
  std::lock_guard<std::mutex> lock(g_slow_mutex);
  if (g_slow_reports >= kMaxSlowReports) return;
  ++g_slow_reports;
  REXLOG_INFO(
      "[nhl-slowframe] n={} frame_ms={:.1f} draws={} frames_total={} swap={} thread_cpu_ms={:.2f} "
      "guestpoll_calls={} guestpoll_ms={:.2f} guestpoll_max_ms={:.2f} prev_guestpoll_ms={:.2f}",
      g_slow_reports, frame_ms, draws, frames_total, swapped ? 1 : 0, nhl::graphics::ThreadCpuMs(),
      (unsigned long long)guest.calls, guest.total_ms, guest.max_ms, previous_guest_ms);

  // One process snapshot: per-thread state, wait reason and CPU time deltas.
  using NtQuerySystemInformationFn = long (*)(unsigned, void*, unsigned long, unsigned long*);
  static const NtQuerySystemInformationFn query = reinterpret_cast<NtQuerySystemInformationFn>(
      reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"),
                                              "NtQuerySystemInformation")));
  if (!query) return;
  static std::vector<uint8_t> buffer(256 * 1024);
  unsigned long needed = 0;
  long status = 0;
  for (int attempt = 0; attempt < 4; ++attempt) {
    needed = 0;
    status = query(5 /* SystemProcessInformation */, buffer.data(),
                   static_cast<unsigned long>(buffer.size()), &needed);
    if (status != long(0xC0000004) /* STATUS_INFO_LENGTH_MISMATCH */) break;
    buffer.resize(std::max<size_t>(needed + 64 * 1024, buffer.size() * 2));
  }
  if (status != 0) return;
  const DWORD self = ::GetCurrentProcessId();
  uint32_t shown = 0;
  size_t offset = 0;
  for (;;) {
    const auto* proc = reinterpret_cast<const uint8_t*>(buffer.data() + offset);
    // SYSTEM_PROCESS_INFORMATION / SYSTEM_THREAD_INFORMATION offsets on a 64-bit
    // process: NumberOfThreads 0x04, UniqueProcessId 0x50, Threads[] 0x100.
    const auto read32 = [&](size_t at) { return *reinterpret_cast<const uint32_t*>(proc + at); };
    const auto read64 = [&](size_t at) { return *reinterpret_cast<const uint64_t*>(proc + at); };
    const uint32_t next = read32(0x00);
    if (read64(0x50) == uint64_t(self)) {
      const uint32_t threads = read32(0x04);
      for (uint32_t i = 0; i < threads && shown < kMaxThreadLines; ++i) {
        const uint8_t* t = proc + 0x100 + size_t(i) * 0x50;
        const auto t32 = [&](size_t at) { return *reinterpret_cast<const uint32_t*>(t + at); };
        const auto t64 = [&](size_t at) { return *reinterpret_cast<const uint64_t*>(t + at); };
        const uint32_t tid = t32(0x30);  // ClientId.UniqueThread, low half
        const uint64_t kernel = t64(0x00), user = t64(0x08);
        const uint64_t ctx = t32(0x40);
        const unsigned state = t32(0x44), reason = t32(0x48);
        ThreadTimes& prev = g_thread_prev[tid];
        const double k_ms = double(kernel - prev.kernel) / 10000.0;
        const double u_ms = double(user - prev.user) / 10000.0;
        const uint64_t ctx_delta = ctx - prev.ctx;
        prev.kernel = kernel;
        prev.user = user;
        prev.ctx = ctx;
        const bool hot = (k_ms + u_ms) >= 0.2 || state == 2 || state == 1 || state == 3;
        if (!hot) continue;
        ++shown;
        REXLOG_INFO("[nhl-thread] tid={} state={} wait={} k_ms={:.2f} u_ms={:.2f} ctx={}", tid,
                    ThreadStateName(state), WaitReasonName(reason), k_ms, u_ms,
                    (unsigned long long)ctx_delta);
      }
      break;
    }
    if (!next) break;
    offset += next;
  }
}

// Menu probe (shared/diagnostics/menu_probe.h): hashes of the frame's draws, command processor thread
// only. Consts covers every float shader constant, verts the first 512 bytes of each vertex
// buffer bound (Apt writes transformed vertices), layout what is drawn (index counts and
// bound textures). Changed counts the draws whose consts or verts differ from the same draw
// of the previous frame. Equal hashes on two swaps mean the same image again.
uint64_t g_probe_consts = 0, g_probe_verts = 0, g_probe_layout = 0;
std::vector<uint64_t> g_probe_draws, g_probe_prev_draws;
void ProbeMix(uint64_t& h, uint64_t v) { h = (h ^ v) * 0x100000001B3ull; }
void ProbeHashDraw(const rex::graphics::RegisterFile& regs, rex::memory::Memory* memory,
                   uint32_t index_count) {
  namespace xe = rex::graphics::xenos;
  constexpr uint32_t kFloatConsts = 0x4000, kFloatConstDwords = 512 * 4;
  ProbeMix(g_probe_layout, index_count);
  const auto* c = reinterpret_cast<const uint64_t*>(&regs[kFloatConsts]);
  uint64_t sum = 0;
  for (uint32_t i = 0; i < kFloatConstDwords / 2; ++i) sum = (sum ^ c[i]) * 0x100000001B3ull + i;
  ProbeMix(g_probe_consts, sum);
  uint64_t draw = sum ^ index_count;
  for (uint32_t i = 0; i < 96; ++i) {
    const auto vf = regs.GetVertexFetch(i);
    if (vf.type != xe::FetchConstantType::kVertex || !vf.size) continue;
    const uint32_t bytes = std::min<uint32_t>(vf.size * 4, 512);
    const auto* v = static_cast<const uint8_t*>(memory->TranslatePhysical(vf.address << 2));
    uint64_t vs = 0;
    for (uint32_t k = 0; k + 8 <= bytes; k += 8) {
      uint64_t w;
      std::memcpy(&w, v + k, 8);
      vs = (vs ^ w) * 0x100000001B3ull;
    }
    ProbeMix(g_probe_verts, vs);
    ProbeMix(draw, vs);
  }
  g_probe_draws.push_back(draw);
  for (uint32_t i = 0; i < xe::kTextureFetchConstantCount; ++i) {
    const auto tf = regs.GetTextureFetch(i);
    if (tf.type == xe::FetchConstantType::kTexture) ProbeMix(g_probe_layout, tf.base_address);
  }
}
// Draws that differ from the previous frame's draw at the same position.
uint32_t ProbeChangedDraws() {
  uint32_t n = 0;
  for (size_t i = 0; i < g_probe_draws.size(); ++i)
    n += i >= g_probe_prev_draws.size() || g_probe_draws[i] != g_probe_prev_draws[i];
  g_probe_prev_draws.swap(g_probe_draws);
  g_probe_draws.clear();
  return n;
}
}  // namespace

namespace nhl::graphics {

namespace {
std::mutex g_perf_mutex;
NhlVkPerfSnapshot g_perf;
std::atomic<uint64_t> g_swap_count{0};
}  // namespace

uint64_t CountSwap() { return g_swap_count.fetch_add(1, std::memory_order_relaxed) + 1; }
uint64_t VkSwapCount() { return g_swap_count.load(std::memory_order_relaxed); }

// --- Present back-pressure (shared/renderer/core/nhl_present_pacing.h) -------------
namespace {
std::mutex g_present_mutex;
std::condition_variable g_present_cv;
std::atomic<uint64_t> g_presented_swap{0};
std::atomic<int64_t> g_last_present_ns{0};  // steady_clock, 0 = never

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::atomic<int> g_ahead_override{-1};  // -1 = env/default, >=1 = live diag override

uint32_t PresentAhead() {
  const int o = g_ahead_override.load(std::memory_order_relaxed);
  if (o >= 1) return uint32_t(o);
  static const uint32_t ahead = [] {
    // There is no "off": without back-pressure the game renders thousands of
    // frames a second in menus and the screen gets ~8 of them. ARM64: 2
    // (ARMN-218 within-match A/B: ahead=2 beat ahead=1 on median, p10 and
    // slow seconds). x64: 1, as with 2 only every other frame was shown
    // (287 fps drawn, 144 shown on an RTX 4090). NHL_PRESENT_AHEAD overrides.
#if defined(_M_ARM64) || defined(__aarch64__)
    constexpr uint32_t kDefault = 2;
#else
    constexpr uint32_t kDefault = 1;
#endif
    const char* v = std::getenv("NHL_PRESENT_AHEAD");
    const uint32_t n =
        std::max(1u, (v && *v) ? uint32_t(std::strtoul(v, nullptr, 10)) : kDefault);
    REXLOG_INFO("[nhl-present] back-pressure: at most {} unshown frames", n);
    return n;
  }();
  return ahead;
}

// NHL_PERF_TRACE=1: once a second, how long the game waits for the presenter
// and how often it hits the 50 ms timeout. Off by default.
struct PresenterWaitTrace {
  bool init = false;
  bool enabled = false;
  uint64_t waits = 0;
  uint64_t presenting_waits = 0;
  uint64_t timeouts = 0;
  double total_ms = 0.0;
  double max_ms = 0.0;
  int64_t window_start_ns = 0;
  void Init() {
    if (init) return;
    init = true;
    const char* v = std::getenv("NHL_PERF_TRACE");
    enabled = v && *v && *v != '0';
    window_start_ns = SteadyNowNs();
  }
  void Add(double ms, bool presenting, int64_t now_ns) {
    if (!enabled) return;
    ++waits;
    if (presenting) ++presenting_waits;
    if (ms >= 49.0) ++timeouts;
    total_ms += ms;
    if (ms > max_ms) max_ms = ms;
    if (now_ns - window_start_ns >= 1'000'000'000LL) {
      REXLOG_INFO("[nhl-wait] n={} presenting={} avg_ms={:.2f} max_ms={:.1f} timeouts={}", waits,
                  presenting_waits, total_ms / double(waits), max_ms, timeouts);
      waits = presenting_waits = timeouts = 0;
      total_ms = max_ms = 0.0;
      window_start_ns = now_ns;
    }
  }
};
PresenterWaitTrace& presenter_wait_trace() {
  static PresenterWaitTrace t;
  return t;
}
}  // namespace

void NotePresentedSwap(uint64_t swap) {
  rex_note_present_thread();
  g_last_present_ns.store(SteadyNowNs(), std::memory_order_relaxed);
  if (swap > g_presented_swap.load(std::memory_order_relaxed)) {
    {
      std::lock_guard<std::mutex> lock(g_present_mutex);
      g_presented_swap.store(swap, std::memory_order_relaxed);
    }
    g_present_cv.notify_all();
  }
}

// NHL_FRAME_THREAD_PRIORITY=<Win32 thread priority value>: raise the thread that
// swaps (the guest GPU Commands thread) above the Above-Normal-priority guest
// workers that starve it when the scheduler packs the process onto one core
// (ARMN-241: the frame thread got 0.5 % of the CPU in every 100-180 ms stall).
// 0 disables. Runs once per thread; the choice is logged once.
void RaiseFrameThreadPriority() {
  static const int level = [] {
    const char* e = std::getenv("NHL_FRAME_THREAD_PRIORITY");
    return (e && *e) ? int(std::strtol(e, nullptr, 10)) : 0;
  }();
  if (level == 0) return;
  thread_local bool done = false;
  if (done) return;
  done = true;
  const BOOL ok = ::SetThreadPriority(::GetCurrentThread(), level);
  REXLOG_INFO("[nhl-present] frame thread priority -> {} ({})", level, ok ? "ok" : "failed");
}

void WaitForPresenter(uint64_t swap, uint32_t max_ahead) {
  RaiseFrameThreadPriority();
  PresenterWaitTrace& trace = presenter_wait_trace();
  trace.Init();
  const uint32_t ahead = std::min(PresentAhead(), max_ahead);
  // Not presenting (not yet, minimized, hidden, or presents stalled): wait for
  // a present for at most one 60 Hz frame instead of letting the game run
  // free. Running free floods the GPU, which stalls presents further.
  const int64_t last = g_last_present_ns.load(std::memory_order_relaxed);
  const bool presenting = last && SteadyNowNs() - last <= 250'000'000;
  const int64_t wait_start_ns = trace.enabled ? SteadyNowNs() : 0;
  std::unique_lock<std::mutex> lock(g_present_mutex);
  g_present_cv.wait_for(lock, std::chrono::milliseconds(presenting ? 50 : 16), [&] {
    // Shown frames jump to the newest swap, so "ahead" counts swaps that were
    // never shown: 1 waits until this swap is on screen. Every extra frame the
    // game renders between two presents is thrown away, and on a weak GPU it
    // takes GPU time from the frames that are shown.
    return swap < g_presented_swap.load(std::memory_order_relaxed) + ahead;
  });
  if (trace.enabled) {
    const int64_t wait_end_ns = SteadyNowNs();
    trace.Add(double(wait_end_ns - wait_start_ns) / 1e6, presenting, wait_end_ns);
  }
}

void PublishVkPerf(const NhlVkPerfSnapshot& snapshot) {
  std::lock_guard<std::mutex> lock(g_perf_mutex);
  g_perf = snapshot;
}

NhlVkPerfSnapshot ReadVkPerf() {
  std::lock_guard<std::mutex> lock(g_perf_mutex);
  return g_perf;
}

std::string NhlVkGraphicsSystem::name() const {
  return "nhl-vulkan (rexglue ROV + fps tap)";
}

std::unique_ptr<rex::graphics::CommandProcessor>
NhlVkGraphicsSystem::CreateCommandProcessor() {
  if (auto direct = CreateDirectCommandProcessor(this, kernel_state())) return direct;
  // Mirror the D3D12 subclass: `this` is the VulkanGraphicsSystem the base CP ctor
  // expects; kernel_state() is the public GraphicsSystem accessor populated before
  // the command processor is created.
  return std::make_unique<NhlVkCommandProcessor>(this, kernel_state());
}

// Dev: NHL_VK_DIAG_FILE=<path> re-reads draw experiments from that file about once a second,
// so one running match can try several (tokens: addr=<hex> dims=<w>x<h> blend alphatest dxt3
// noatoc log; perf=<bits> crowd=<0..2> set performance mode live, shared/performance/perf_mode.h). Lets a test bisect which draw paints something without a reboot per guess.
namespace {
uint32_t g_diag_dims_w = 0, g_diag_dims_h = 0;
std::string g_diag_last;

// Glide down from a high corner toward the near boards, looking at
// center ice. Preserve the game's depth coefficients and handedness.
void BuildArenaView(float (&m)[64], float elapsed, float depth, float bias) {
  std::fill_n(m, 64, 0.f);
  const float u = std::min(elapsed / 8.64f, 1.f);
  const float a = -.94f + 2.38f * u;
  const float x = std::sin(a), z = std::cos(a);
  const float h = .52f - .24f*u, d = std::sqrt(1-h*h), dist = 28-13*u;
  m[0] = z;  m[1] = h*x; m[2] = d*x;
             m[5] = d;   m[6] = -h;
  m[8] = -x; m[9] = h*z; m[10] = d*z;
  m[14] = dist; m[15] = 1;
  m[16] = -.85f; m[21] = 1.51f; m[26] = depth; m[27] = 1; m[30] = bias;
  for (int i=0; i<3; ++i) {
    for (int j=0; j<3; ++j) m[32+i*4+j] = m[j*4+i];
    m[44+i] = -dist*m[4*i+2];
  }
  m[47] = 1;
  for (int i=0; i<4; ++i)
    for (int j=0; j<4; ++j)
      for (int k=0; k<4; ++k) m[48+i*4+j] += m[i*4+k]*m[16+k*4+j];
}

// Test aid: writes the exact state of every draw for tools that check another renderer against this one.
void WriteDrawReference(const rex::graphics::RegisterFile& regs, uint32_t primitive, uint32_t index_count,
                        bool indexed, const rex::graphics::Shader* vertex, const rex::graphics::Shader* pixel) {
  using namespace nhl::direct;
  static FILE* const file = [] {
    const char* path = std::getenv("NHL_DRAW_REFERENCE");
    return path ? std::fopen(path, "wb") : nullptr;
  }();
  if (!file) return;
  static ReferenceDraw r;
  r.magic = kReferenceMagic;
  r.primitive = primitive;
  r.index_count = index_count;
  r.indexed = indexed;
  const rex::graphics::Shader* const shaders[] = {vertex, pixel};
  for (int i = 0; i < 2; ++i) {
    r.shader_words[i] = shaders[i] ? uint32_t(shaders[i]->ucode_dword_count()) : 0;
    r.shader_check[i] = shaders[i] ? ReferenceCheck(shaders[i]->ucode_dwords(), r.shader_words[i]) : 0;
  }
  std::memcpy(r.context, &regs.values[kReferenceContextFirst], sizeof(r.context));
  std::memcpy(r.constants, &regs.values[kReferenceConstantFirst], sizeof(r.constants));
  std::fwrite(&r, sizeof(r), 1, file);
  std::fflush(file);
}

// Test aid: runs the draw's shaders on the CPU and writes the results, for tools that check another shader converter.
// Textures read as 0. Each shader is run the first, fifth and 25th time it is used.
void WriteShaderReference(const rex::graphics::RegisterFile& regs, const rex::memory::Memory& memory,
                          const rex::graphics::Shader* vertex, const rex::graphics::Shader* pixel) {
  using namespace nhl::direct;
  static FILE* const file = [] {
    const char* path = std::getenv("NHL_SHADER_REFERENCE");
    return path ? std::fopen(path, "wb") : nullptr;
  }();
  if (!file) return;
  static uint32_t next_draw = 0;
  static std::unordered_map<const void*, uint32_t> uses;
  const uint32_t draw = next_draw++;
  for (const rex::graphics::Shader* shader : {vertex, pixel}) {
    if (!shader) continue;
    const uint32_t use = ++uses[shader];
    if (use != 1 && use != 5 && use != 25) continue;
    static ReferenceShader r;
    struct Sink : rex::graphics::ShaderInterpreter::ExportSink {
      float (*out)[4];
      void Export(rex::graphics::ucode::ExportRegister target, const float* value, uint32_t mask) override {
        const uint32_t index = uint32_t(target);
        const uint32_t slot = index < 16 ? index : index == 61 || index == 62 ? 16 : index == 63 ? 17 : 99;
        for (uint32_t i = 0; slot != 99 && i < 4; ++i)
          if (mask >> i & 1) out[slot][i] = value[i];
      }
    } sink;
    r.magic = kReferenceMagic;
    r.draw = draw;
    r.stage = shader == pixel;
    r.check = ReferenceCheck(shader->ucode_dwords(), uint32_t(shader->ucode_dword_count()));
    std::memset(r.outputs, 0, sizeof(r.outputs));
    rex::graphics::ShaderInterpreter interpreter(regs, memory);
    interpreter.SetExportSink(&sink);
    interpreter.SetShader(shader->type(), shader->ucode_dwords());
    for (uint32_t run = 0; run < kReferenceRuns; ++run) {
      float registers[64][4];
      ReferenceInputs(r.stage, draw, run, registers);
      std::memcpy(interpreter.temp_registers(), registers, sizeof(registers));
      sink.out = r.outputs[run];
      interpreter.Execute();
    }
    std::fwrite(&r, sizeof(r), 1, file);
    std::fflush(file);
  }
}

// Test aid: hashes every level of every texture constant the first time it appears, block by block with the SDK's
// layout functions, for tools that check another texture unpacker.
void WriteTextureReference(const rex::graphics::RegisterFile& regs, const uint8_t* memory) {
  using namespace nhl::direct;
  namespace xe = rex::graphics::xenos;
  namespace tex = rex::graphics::texture_util;
  static FILE* const file = [] {
    const char* path = std::getenv("NHL_TEXTURE_REFERENCE");
    return path ? std::fopen(path, "wb") : nullptr;
  }();
  if (!file) return;
  static uint32_t next_draw = 0;
  static std::set<std::array<uint32_t, 6>> seen;
  constexpr uint64_t kMemory = 512ull << 20;
  const uint32_t draw = next_draw++;
  for (uint32_t slot = 0; slot < 32; ++slot) {
    std::array<uint32_t, 6> words;
    std::memcpy(words.data(), &regs.values[0x4800 + slot * 6], sizeof(words));
    if ((words[0] & 1) || !(words[0] | words[1]) || !seen.insert(words).second) continue;
    xe::xe_gpu_texture_fetch_t fetch;
    std::memcpy(&fetch, words.data(), sizeof(fetch));
    uint32_t width, height, depth, base_page, mip_page, first, last;
    tex::GetSubresourcesFromFetchConstant(fetch, &width, &height, &depth, &base_page, &mip_page, &first, &last);
    if (!base_page && !mip_page) continue;
    ++width, ++height, ++depth;
    const auto* info = rex::graphics::FormatInfo::Get(fetch.format);
    const uint32_t bytes = info->bytes_per_block();
    if (!bytes || (bytes & (bytes - 1))) continue;
    const uint32_t shift = rex::log2_floor(bytes);
    const bool is_3d = fetch.dimension == xe::DataDimension::k3D;
    const auto layout = tex::GetGuestTextureLayout(fetch.dimension, fetch.pitch, width, height, depth, fetch.tiled,
                                                   fetch.format, fetch.packed_mips, base_page != 0, last);
    for (uint32_t level = first; level <= last; ++level) {
      const uint32_t stored = std::min(level, layout.packed_level);
      const auto& place = level ? layout.mips[stored] : layout.base;
      uint32_t px = 0, py = 0, pz = 0;
      if (fetch.packed_mips) tex::GetPackedMipOffset(width, height, is_3d ? depth : 1, fetch.format, level, px, py, pz);
      if (!is_3d) pz = 0;
      const uint32_t blocks_x = (std::max(width >> level, 1u) + info->block_width - 1) / info->block_width;
      const uint32_t blocks_y = (std::max(height >> level, 1u) + info->block_height - 1) / info->block_height;
      const uint32_t blocks_z = is_3d ? std::max(depth >> level, 1u) : 1;
      for (uint32_t layer = 0; layer < layout.array_size; ++layer) {
        const uint64_t start = uint64_t(level ? mip_page : base_page) * 4096 +
                               (level ? layout.mip_offsets_bytes[stored] : 0) +
                               uint64_t(place.array_slice_stride_bytes) * layer;
        ReferenceTexture r{kReferenceMagic, draw, slot, {}, level, layer, blocks_x * blocks_y * blocks_z * bytes, kReferenceHashStart};
        std::memcpy(r.fetch, words.data(), sizeof(r.fetch));
        for (uint32_t z = 0; z < blocks_z && r.bytes; ++z)
          for (uint32_t y = 0; y < blocks_y && r.bytes; ++y)
            for (uint32_t x = 0; x < blocks_x; ++x) {
              const uint32_t row = place.row_pitch_bytes / bytes;
              const uint64_t at =
                  start + (!fetch.tiled ? uint64_t((pz + z) * place.z_slice_stride_block_rows + py + y) * place.row_pitch_bytes +
                                              (px + x) * bytes
                           : is_3d ? uint64_t(tex::GetTiledOffset3D(px + x, py + y, pz + z, row, place.z_slice_stride_block_rows, shift))
                                   : uint64_t(tex::GetTiledOffset2D(px + x, py + y, row, shift)));
              if (at + std::max(bytes, 4u) > kMemory) {
                r.bytes = 0;
                break;
              }
              uint32_t block[4];
              std::memcpy(block, memory + (at & ~3ull), std::max(bytes, 4u));
              for (uint32_t i = 0; i < std::max(bytes, 4u) / 4; ++i) block[i] = xe::GpuSwap(block[i], fetch.endianness);
              r.hash = ReferenceHash(r.hash, reinterpret_cast<const uint8_t*>(block) + (at & 3), bytes);
            }
        std::fwrite(&r, sizeof(r), 1, file);
      }
    }
    std::fflush(file);
  }
}

std::atomic<int> g_sp_override{-1};  // -1 = env/default, 0/1 = live diag override

bool SinglePassEnabled() {
  const int o = g_sp_override.load(std::memory_order_relaxed);
  if (o >= 0) return o != 0;
  static const bool v = [] {
    const char* e = std::getenv("NHL_SINGLE_PASS");
    if (!e || !*e) return true;
    return !(e[0] == '0' || e[0] == 'f' || e[0] == 'F' || e[0] == 'n' || e[0] == 'N');
  }();
  return v;
}

bool PassTraceEnabled() {
  static const bool v = [] {
    const char* e = std::getenv("NHL_VK_PASS_TRACE");
    return e && *e && *e != '0';
  }();
  return v;
}

}  // namespace

// Single-pass scene rendering (default on; NHL_SINGLE_PASS=0 disables), ported
// from puckhead73/nhl-legacy-recomp PR #20.
//
// A 1280x720 2xMSAA color+depth surface doesn't fit the 360's 10 MB EDRAM, so
// the game renders the in-game scene TWICE, as two 640-wide halves: pass A
// (window offset 0) and pass B (window offset -640) submit the exact same
// draws - same shaders, textures, vertex buffers and constants - each followed
// by a depth + color resolve into the left / right half of the same 1280x720
// textures. That doubles the scene's CPU (command processor) and GPU cost.
//
// A host GPU has no such limit, but the emulated EDRAM does, so the full-width
// surface only fits WITHOUT MSAA: color at tile 0 and depth at tile 720, pitch
// 1280, 1x - the same layout the game's own composite pass uses. So:
//   - pass A draws: surface -> pitch 1280 / 1x / depth base 720, scissor 1280;
//   - the game's 4x-aliased clears of the half surface (pitch 320, 4x, depth
//     base 736, unclipped) -> pitch 640 / 4x / depth base 720 with a 640x360
//     scissor (= 1280x720 samples: exactly the new color and depth extents);
//   - pass A's resolves: same surface override, 1x sample, scissor 1280 so one
//     resolve fills the whole destination;
//   - pass B draws and resolves: skipped.
// Cost: the scene loses its 2x (vertical) MSAA; use supersampling instead.
bool NhlVkCommandProcessor::IssueDraw(
    rex::graphics::xenos::PrimitiveType primitive_type, uint32_t index_count,
    rex::graphics::CommandProcessor::IndexBufferInfo* index_buffer_info,
    bool major_mode_explicit) {
  const bool single_pass = SinglePassEnabled();
  const bool pass_trace = PassTraceEnabled();
  if ((!single_pass && !pass_trace) || !register_file_) {
    return IssueDrawImpl(primitive_type, index_count, index_buffer_info, major_mode_explicit);
  }
  constexpr uint32_t kSurfaceInfo = 0x2000, kDepthInfo = 0x2002, kWindowOffset = 0x2080,
                     kScissorBr = 0x2082, kModeControl = 0x2208, kCopyCtl = 0x2318,
                     kCopyDestBaseReg = 0x2319;
  auto& rf = *register_file_;
  const uint32_t si = rf[kSurfaceInfo], di = rf[kDepthInfo];
  const uint32_t pitch = si & 0x3FFFu, msaa = (si >> 16) & 3u, dbase = di & 0xFFFu;
  const bool scene = pitch == 640 && msaa == 1 && dbase == 736;
  const bool clear4x = pitch == 320 && msaa == 2 && dbase == 736;
  if (pass_trace && (pitch == 640 || pitch == 320 || dbase == 736)) {
    // Log the first distinct half-surface configurations seen, to prove the
    // register pattern matches before enabling single-pass.
    struct TraceKey {
      uint32_t si, di, woff, sc, mode;
      bool operator==(const TraceKey&) const = default;
    };
    static TraceKey seen[16];
    static int seen_n = 0;
    const TraceKey key{si, di, rf[kWindowOffset], rf[kScissorBr], rf[kModeControl]};
    bool known = false;
    for (int i = 0; i < seen_n; ++i) known = known || seen[i] == key;
    if (!known && seen_n < 16) {
      seen[seen_n++] = key;
      REXLOG_INFO(
          "[nhl-sp-trace] si=0x{:08X} pitch={} msaa={} dbase={} woff=0x{:08X} sc=0x{:08X} "
          "mode={} copy={} scene={} clear4x={}",
          si, pitch, msaa, dbase, key.woff, key.sc, key.mode & 7u, (key.mode & 7u) == 6,
          scene, clear4x);
    }
  }
  if (!single_pass || (!scene && !clear4x)) {
    return IssueDrawImpl(primitive_type, index_count, index_buffer_info, major_mode_explicit);
  }
  const bool is_copy = (rf[kModeControl] & 7u) == 6;
  const bool pass_b = scene && rf[kWindowOffset] != 0;
  if (scene) {
    if (pass_b) ++sp_scene_b_;
    else ++sp_scene_a_;
  } else {
    ++sp_clear4x_;
  }
  if (pass_b && !is_copy) {
    ++draws_this_frame_;
    ++single_pass_skipped_;
    ++single_pass_skipped_window_;
    nhl::visual_integrity_diag::OnDraw(rf, memory_, active_vertex_shader(), active_pixel_shader(),
                                       index_count, uint32_t(primitive_type), true);
    return true;  // pass B draws: already rendered by pass A
  }
  const uint32_t saved_si = si, saved_di = di, saved_sc = rf[kScissorBr], saved_cc = rf[kCopyCtl];
  const uint32_t saved_wo = rf[kWindowOffset], saved_db = rf[kCopyDestBaseReg];
  if (pass_b) {
    // Pass B's resolves: their rectangle is the right half in screen space,
    // shifted onto EDRAM x 0..640 by the -640 window offset, and their dest
    // base is pre-offset to the right half of the texture. With the full-width
    // surface the right half lives at EDRAM x 640..1280, so drop the window
    // offset - the resolve then adds the x=640 dest offset itself, so take the
    // game's pre-applied offset back out of the dest base.
    rf[kWindowOffset] = 0;
    rf[kCopyDestBaseReg] = saved_db - uint32_t(rex::graphics::texture_util::GetTiledOffset2D(
                                          640, 0, 1280, 2));
  }
  if (scene) {
    rf[kSurfaceInfo] = (si & ~0x33FFFu) | 1280u;  // pitch 1280, 1x
    if ((saved_sc & 0x7FFFu) == 640) rf[kScissorBr] = (saved_sc & ~0x7FFFu) | 1280u;
    if ((rf[kModeControl] & 7u) == 6) rf[kCopyCtl] = saved_cc & ~(7u << 4);  // 1x: sample 0
  } else {
    rf[kSurfaceInfo] = (si & ~0x3FFFu) | 640u;  // pitch 640, still 4x
    rf[kScissorBr] = (360u << 16) | 640u;
  }
  rf[kDepthInfo] = (di & ~0xFFFu) | 720u;
  const bool rv =
      IssueDrawImpl(primitive_type, index_count, index_buffer_info, major_mode_explicit);
  rf[kSurfaceInfo] = saved_si;
  rf[kDepthInfo] = saved_di;
  rf[kScissorBr] = saved_sc;
  rf[kCopyCtl] = saved_cc;
  rf[kWindowOffset] = saved_wo;
  rf[kCopyDestBaseReg] = saved_db;
  return rv;
}

bool NhlVkCommandProcessor::IssueDrawImpl(
    rex::graphics::xenos::PrimitiveType primitive_type, uint32_t index_count,
    rex::graphics::CommandProcessor::IndexBufferInfo* index_buffer_info,
    bool major_mode_explicit) {
  ++draws_this_frame_;
  nhl::dev::CpProfRegister();
  namespace reg = rex::graphics::reg;
  namespace xe = rex::graphics::xenos;
  if (nhl::menu_probe::g_on && register_file_ && memory_)
    ProbeHashDraw(*register_file_, memory_, index_count);
  if (register_file_)
    WriteDrawReference(*register_file_, uint32_t(primitive_type), index_count, index_buffer_info != nullptr,
                       active_vertex_shader(), active_pixel_shader());
  if (register_file_ && memory_)
    WriteShaderReference(*register_file_, *memory_, active_vertex_shader(), active_pixel_shader());
  if (register_file_ && memory_)
    WriteTextureReference(*register_file_, memory_->TranslatePhysical<const uint8_t*>(0));
  // A draw with no indices draws nothing (shared/performance/perf_mode.cpp hides crowd draws
  // this way); skip the shader and pipeline work. Copies keep their path.
  if (index_count == 0 && register_file_ &&
      register_file_->Get<reg::RB_MODECONTROL>().edram_mode != xe::EdramMode::kCopy) {
    return true;
  }
  if (!register_file_) {
    return rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(
        primitive_type, index_count, index_buffer_info, major_mode_explicit);
  }
  nhl::visual_integrity_diag::OnDraw(*register_file_, memory_, active_vertex_shader(),
                                     active_pixel_shader(), index_count,
                                     uint32_t(primitive_type), false);
  if (nhl::menu_kbm::ArenaRequested() && active_pixel_shader() && index_count > 1 &&
      register_file_->Get<reg::RB_MODECONTROL>().edram_mode != xe::EdramMode::kCopy) {
    // The matchup movie covers an already rendered arena. Only replace its
    // video plane when the expected camera and post-process ran this frame.
    const auto shader = active_pixel_shader()->ucode_data_hash();
    if (arena_lit_ && index_count == 6 && shader == 0x0F6682BC5BFBAEA4ULL) {
      arena_frame_ = true;
      return true;
    }
    // The stock team ribbons and flash are composited after the movie.
    if (arena_lit_ && ((index_count == 40 && shader == 0x68F9A76142F4BFFAULL) ||
                         ((index_count == 6 || index_count == 12) && shader == 0x4C7B899B3A92FFA1ULL)))
      return true;
    auto draw = [&] {
      return rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(
          primitive_type, index_count, index_buffer_info, major_mode_explicit);
    };
    if (arena_camera_ && index_count == 3 && shader == 0x69BBDC698F7A0F0BULL) {
      // This shader fades to black with c6.w and fogs the distant camera
      // with c1.z. Keep the game's lighting, bloom and depth buffers intact.
      constexpr unsigned fade = 0x4400 + 6*4 + 3, fog = 0x4400 + 1*4 + 2;
      const auto old_fade = (*register_file_)[fade], old_fog = (*register_file_)[fog];
      WriteRegister(fade, 0);
      WriteRegister(fog, 0);
      const bool ok = draw();
      WriteRegister(fade, old_fade);
      WriteRegister(fog, old_fog);
      arena_lit_ = ok;
      return ok;
    }
    constexpr unsigned vs = 0x4000;
    auto v = [&](unsigned j) { return std::bit_cast<float>((*register_file_)[vs+j]); };
    // c0..15 are view, projection, inverse view and view-projection.
    // Only redirect the steep parked camera, leaving reflections and HUD alone.
    if (v(15)==1 && v(27)==1 && v(31)==0 && v(16)<0 && v(21)>0 && v(6)<-.9f) {
      if (!arena_camera_) {
        const auto now = std::chrono::steady_clock::now();
        if (!arena_started_.time_since_epoch().count()) arena_started_ = now;
        BuildArenaView(arena_view_, std::chrono::duration<float>(now-arena_started_).count(), v(26), v(30));
        arena_camera_ = true;
      }
      uint32_t old[64];
      for (unsigned j=0; j<64; ++j) {
        old[j] = (*register_file_)[vs+j];
        WriteRegister(vs+j, std::bit_cast<uint32_t>(arena_view_[j]));
      }
      const bool ok = draw();
      for (unsigned j=0; j<64; ++j) WriteRegister(vs+j, old[j]);
      return ok;
    }
  }
  if (index_count == 6 && active_vertex_shader() &&
      active_vertex_shader()->ucode_data_hash() == nhl::puck_shadow::kVertex) {
    if (const int puck = nhl::arcade::ShadowPuck(); puck != 1)
      return nhl::puck_shadow::Tint(puck, *register_file_,
          [&](uint32_t i, uint32_t v) { WriteRegister(i, v); },
          [&] { return rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(
              primitive_type, index_count, index_buffer_info, major_mode_explicit); });
  }
  if (show_crew_ && index_buffer_info && index_count >= 6 && active_vertex_shader() && active_pixel_shader() &&
      (officials_ || nhl::frame_pacing::InGameplay() ||
       (index_count > 1000 && register_file_->GetTextureFetch(16).size_2d.height == 159))) {
    if (!officials_) {
      officials_ = std::make_shared<Officials>();
      officials_->memory = memory_;
    }
    if (officials_->handle(*this, primitive_type, index_count, index_buffer_info, major_mode_explicit))
      return true;
  }
  // Resolve experiment env once.
  if (!exp_resolved_) {
    exp_skip_dxt3_ = std::getenv("NHL_VK_SKIP_DXT3") != nullptr;
    exp_skip_alphatest_ = std::getenv("NHL_VK_SKIP_ALPHATEST") != nullptr;
    exp_skip_blend_ = std::getenv("NHL_VK_SKIP_BLEND") != nullptr;
    exp_skip_netlike_ = std::getenv("NHL_VK_NET_SKIP") != nullptr;
    exp_noblend_ = std::getenv("NHL_VK_NET_NOBLEND") != nullptr;
    if (const char* a = std::getenv("NHL_VK_SKIP_ADDR"))
      exp_skip_addr_ = uint32_t(std::strtoul(a, nullptr, 16));
    if (const char* a = std::getenv("NHL_VK_NET_ADDR"))
      exp_net_addr_ = uint32_t(std::strtoul(a, nullptr, 16));
    if (const char* r = std::getenv("NHL_VK_NET_REF")) { exp_ref_on_ = true; exp_ref_ = float(std::atof(r)); }
    if (const char* r = std::getenv("NHL_VK_NET_FORCE_AT")) { exp_force_at_on_ = true; exp_force_at_ref_ = float(std::atof(r)); }
    atoc_fix_on_ = std::getenv("NHL_VK_NO_ATOC_FIX") == nullptr;
    if (const char* r = std::getenv("NHL_VK_ATOC_REF")) atoc_ref_ = float(std::atof(r));
    // The diagnostic/inventory machinery (texture loop, skips, net-target
    // overrides) is only needed when something is asking for it; keep the
    // shipping path lean. The a2c fix below does NOT need it.
    diag_active_ = std::getenv("NHL_VK_DRAWLOG") || exp_skip_dxt3_ || exp_skip_alphatest_ ||
                   exp_skip_blend_ || exp_skip_netlike_ || exp_noblend_ || exp_ref_on_ ||
                   exp_force_at_on_ || exp_skip_addr_ != 0 || std::getenv("NHL_VK_DIAG_FILE");
    exp_resolved_ = true;
  }

  const auto cc = register_file_->Get<reg::RB_COLORCONTROL>();
  if (cc.alpha_test_enable) ++alpha_test_draws_;
  if (cc.alpha_to_mask_enable) ++alpha_to_mask_draws_;
  const auto bc = register_file_->Get<reg::RB_BLENDCONTROL>();
  const bool blend_on =
      uint32_t(bc.color_srcblend) != 1u || uint32_t(bc.color_destblend) != 0u;
  if (blend_on) ++blend_draws_;

  // Diagnostics: per-window texture inventory + category skips, to identify which
  // draw is which (used to find that the net is an alpha-to-mask DXT3). Gated off
  // in the shipping path. The net = a DXT3 drawn with alpha-to-coverage, or
  // whatever binds the net addr (NHL_VK_NET_ADDR).
  bool net_target = false;
  if (diag_active_) {
    bool binds_dxt3 = false, binds_skip_addr = false, binds_net_addr = false;
    for (uint32_t i = 0; i < xe::kTextureFetchConstantCount; ++i) {
      const auto tf = register_file_->GetTextureFetch(i);
      if (tf.type != xe::FetchConstantType::kTexture) continue;
      const uint32_t base = tf.base_address << 12;
      if (tf.format == xe::TextureFormat::k_DXT2_3) binds_dxt3 = true;
      if (exp_skip_addr_ && base == exp_skip_addr_) binds_skip_addr = true;
      if (g_diag_dims_w && uint32_t(tf.size_2d.width) + 1u == g_diag_dims_w &&
          uint32_t(tf.size_2d.height) + 1u == g_diag_dims_h)
        binds_skip_addr = true;
      if (base == exp_net_addr_) binds_net_addr = true;
      // Dedup into the per-window inventory by base address; keep largest area seen.
      const uint32_t w = uint32_t(tf.size_2d.width) + 1u;
      const uint32_t h = uint32_t(tf.size_2d.height) + 1u;
      const uint32_t area = w * h;
      uint32_t slot = kInvMax;
      for (uint32_t j = 0; j < inv_count_; ++j) {
        if (inv_[j].base == base) { slot = j; break; }
      }
      if (slot == kInvMax && inv_count_ < kInvMax) slot = inv_count_++;
      if (slot != kInvMax) {
        TexDrawState& s = inv_[slot];
        s.draws++;
        if (!s.seen || area >= s.area) {  // record the dominant (largest) use
          s.seen = true; s.base = base; s.w = w; s.h = h; s.area = area;
          s.fmt = uint32_t(tf.format);
          s.alpha_test = cc.alpha_test_enable; s.alpha_to_mask = cc.alpha_to_mask_enable;
          s.blend = blend_on;
          s.blendctl0 = (*register_file_)[reg::RB_BLENDCONTROL::register_index];
          s.colorctl = (*register_file_)[reg::RB_COLORCONTROL::register_index];
          s.alpha_func = uint32_t(cc.alpha_func);
          s.alpha_ref = std::bit_cast<float>((*register_file_)[0x210E]);
          s.colormask = (*register_file_)[0x2104] & 0xFu;
        }
      }
    }
    net_target = (binds_dxt3 && cc.alpha_to_mask_enable) || binds_net_addr;
    const bool skip = (exp_skip_dxt3_ && binds_dxt3) ||
                      (exp_skip_alphatest_ && cc.alpha_test_enable) ||
                      (exp_skip_blend_ && blend_on) ||
                      (binds_skip_addr) ||
                      (exp_skip_netlike_ && net_target);
    if (skip) { ++skipped_draws_; return true; }
  }

  // THE FIX: emulate alpha-to-coverage with alpha-test for any draw whose only
  // alpha path is alpha-to-mask (FSI doesn't cull on a2c -> the rink net renders
  // opaque). Diagnostic experiment overrides on the net target compose on top.
  const bool atoc_fix = atoc_fix_on_ && cc.alpha_to_mask_enable && !cc.alpha_test_enable;
  const bool exp_override = net_target && (exp_ref_on_ || exp_noblend_ || exp_force_at_on_);
  if (atoc_fix || exp_override) {
    const uint32_t kAlphaRef = 0x210E;
    const uint32_t blend_idx = reg::RB_BLENDCONTROL::register_index;
    const uint32_t color_idx = reg::RB_COLORCONTROL::register_index;
    const uint32_t saved_ref = (*register_file_)[kAlphaRef];
    const uint32_t saved_blend = (*register_file_)[blend_idx];
    const uint32_t saved_color = (*register_file_)[color_idx];
    if (atoc_fix) {
      // alpha_func=Greater(4), alpha_test_enable=1, alpha_to_mask=0 in low 5 bits.
      (*register_file_)[color_idx] = (saved_color & ~0x1Fu) | 0x0Cu;
      (*register_file_)[kAlphaRef] = std::bit_cast<uint32_t>(atoc_ref_);
    }
    // Diagnostic experiment overrides (take precedence on the net target).
    if (exp_ref_on_) (*register_file_)[kAlphaRef] = std::bit_cast<uint32_t>(exp_ref_);
    if (exp_noblend_) (*register_file_)[blend_idx] = 0x00010001u;
    if (exp_force_at_on_) {
      (*register_file_)[color_idx] = (saved_color & ~0x1Fu) | 0x0Cu;
      (*register_file_)[kAlphaRef] = std::bit_cast<uint32_t>(exp_force_at_ref_);
    }
    const bool rv = rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(
        primitive_type, index_count, index_buffer_info, major_mode_explicit);
    (*register_file_)[kAlphaRef] = saved_ref;
    (*register_file_)[blend_idx] = saved_blend;
    (*register_file_)[color_idx] = saved_color;
    return rv;
  }
  // Forward unchanged â€” rendering is identical to the stock Vulkan backend.
  return rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(
      primitive_type, index_count, index_buffer_info, major_mode_explicit);
}

namespace {
// NHL_CAPTURE_TRIGGER=<file>: unattended captures without a key press. When the file appears it
// holds "<folder> <frames>"; that many frames are traced into the folder, then the file is
// removed. All guest RAM is marked dirty first, so the trace holds everything the frames read.
// Returns true while a trace should be open; `dir` is set on the frame that opens it.
struct TriggerCapture {
  const char* file = std::getenv("NHL_CAPTURE_TRIGGER");
  uint32_t frames_left = 0;
  uint32_t poll = 0;
};
}  // namespace

void NhlVkCommandProcessor::PollHotkeyCapture() {
  static TriggerCapture trigger;
  if (trigger.file) {
    if (trigger.frames_left) {
      if (--trigger.frames_left == 0) {
        EndTracing();
        std::error_code ec;
        std::filesystem::remove(trigger.file, ec);
        REXLOG_INFO("[nhl-cap] trigger capture END (frame {})", frame_log_.frames());
      }
    } else if (++trigger.poll % 16 == 0) {
      std::ifstream in(trigger.file);
      std::string dir;
      uint32_t frames = 0;
      if (in >> dir >> frames && frames) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        BeginTracing(dir);
        constexpr uint32_t kPhysicalEnd = 0x20000000u, kChunk = 0x01000000u;
        for (uint32_t base = 0; base < kPhysicalEnd; base += kChunk) {
          TracePlaybackWroteMemory(base, kChunk);
        }
        trigger.frames_left = frames;
        REXLOG_INFO("[nhl-cap] trigger capture BEGIN -> {} ({} frames, frame {})", dir, frames,
                    frame_log_.frames());
      }
    }
  }
  if (!hotkey_checked_) {
    hotkey_checked_ = true;
    hotkey_enabled_ = std::getenv("NHL_HOTKEY_CAPTURE") != nullptr;
    if (hotkey_enabled_) {
      // Continue numbering after any existing gpu_trace/scene_NN so we never
      // overwrite the canonical captures (scene_00..scene_03).
      std::error_code ec;
      const std::filesystem::path root = "gpu_trace";
      if (std::filesystem::exists(root, ec)) {
        for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
          if (!e.is_directory()) continue;
          const std::string n = e.path().filename().string();
          if (n.rfind("scene_", 0) != 0) continue;
          char* end = nullptr;
          const unsigned long idx = std::strtoul(n.c_str() + 6, &end, 10);
          if (end && *end == '\0' && idx + 1 > hotkey_capture_index_) {
            hotkey_capture_index_ = uint32_t(idx + 1);
          }
        }
      }
      REXLOG_INFO(
          "[nhl-cap] F9 hotkey streaming capture enabled (press F9 in a GAMEPLAY "
          "scene to start, F9 again to stop -> gpu_trace/scene_{:02}/); replay with "
          "NHL_REPLAY_XTR / NHL_REPLAY_BENCH.",
          hotkey_capture_index_);
    }
  }
  if (!hotkey_enabled_) return;

  constexpr int kVkF9 = 0x78;
  const bool down = (GetAsyncKeyState(kVkF9) & 0x8000) != 0;
  const bool rising = down && !hotkey_prev_down_;
  hotkey_prev_down_ = down;
  if (!rising) return;

  if (!hotkey_capturing_) {
    char dir[32];
    std::snprintf(dir, sizeof(dir), "scene_%02u", hotkey_capture_index_);
    const std::filesystem::path path = std::filesystem::path("gpu_trace") / dir;
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    BeginTracing(path);  // streaming starts on the next primary-buffer execute
    hotkey_capturing_ = true;
    REXLOG_INFO("[nhl-cap] F9 capture BEGIN -> {}/ (frame {})", path.string(),
                frame_log_.frames());
  } else {
    EndTracing();
    hotkey_capturing_ = false;
    REXLOG_INFO("[nhl-cap] F9 capture END (frame {}) -> gpu_trace/scene_{:02}/",
                frame_log_.frames(), hotkey_capture_index_);
    ++hotkey_capture_index_;
  }
}

void NhlVkCommandProcessor::IssueSwap(uint32_t frontbuffer_ptr,
                                      uint32_t frontbuffer_width,
                                      uint32_t frontbuffer_height) {
  // Counted before the frame is handed to the presenter: the UI thread marks a paint
  // as this swap by the count, and a count behind the image would leave
  // WaitForPresenter waiting for a frame already on screen.
  const uint64_t swap = CountSwap();
  nhl::menu_kbm::PresentArena(arena_frame_);
  arena_frame_ = arena_camera_ = arena_lit_ = false;
  if (!nhl::menu_kbm::ArenaRequested()) arena_started_ = {};
  // Present the frame via the SDK's own Vulkan presenter, then sample timing.
  // FXAA treats fine menu type as jagged edges. Restore the normal filter
  // as soon as a match starts loading, including 30 Hz cinematics.
  static const bool sharp_menus = nhl::branding::NativeMenuThemeEnabled();
  if (sharp_menus) {
    const bool menu = !nhl::frame_pacing::InGameplay() &&
                      nhl::menu_kbm::MatchLoading() == nhl::menu_kbm::MatchPhase::None;
    if (menu && GetDesiredSwapPostEffect() == SwapPostEffect::kFxaa) {
      SetDesiredSwapPostEffect(SwapPostEffect::kNone);
      menu_fxaa_suspended_ = true;
    } else if (!menu && menu_fxaa_suspended_) {
      if (GetDesiredSwapPostEffect() == SwapPostEffect::kNone)
        SetDesiredSwapPostEffect(SwapPostEffect::kFxaa);
      menu_fxaa_suspended_ = false;
    }
  }
  rex::graphics::vulkan::VulkanCommandProcessor::IssueSwap(
      frontbuffer_ptr, frontbuffer_width, frontbuffer_height);

  // F9 streaming capture toggle (gameplay-trace benchmark source).
  PollHotkeyCapture();
  if (auto trace_path = nhl::visual_integrity_diag::TakeTraceRequest(); !trace_path.empty()) {
    if (!hotkey_capturing_ && !visual_trace_pending_) {
      std::error_code ec;
      std::filesystem::create_directories(trace_path, ec);
      // Single-frame trace: the SDK opens it after this swap's kSwap event and
      // closes it after the next frame's kSwap event, so the .xtr holds one full
      // frame (streaming Begin/EndTracing closed before the kSwap event and
      // replayed as 0 frames).
      RequestFrameTrace(trace_path);
      visual_trace_pending_ = true;
      visual_trace_frame_ = frame_log_.frames();
      REXLOG_INFO("[visual-diag] trace requested (next full frame) -> {}", trace_path);
    }
  } else if (visual_trace_pending_ && frame_log_.frames() >= visual_trace_frame_ + 2) {
    visual_trace_pending_ = false;
    REXLOG_INFO("[visual-diag] trace END");
  }
  nhl::visual_integrity_diag::OnSwap(frame_log_.frames(), draws_this_frame_);

  const auto now = std::chrono::steady_clock::now();
  last_frame_draws_ = draws_this_frame_;
  last_alpha_test_ = alpha_test_draws_;
  last_alpha_to_mask_ = alpha_to_mask_draws_;
  last_blend_ = blend_draws_;
  last_skipped_ = skipped_draws_;
  alpha_test_draws_ = 0;
  alpha_to_mask_draws_ = 0;
  blend_draws_ = 0;
  skipped_draws_ = 0;
  draws_this_frame_ = 0;
  // Latch the local choice between frames so the native and replacement
  // draws never disagree. Discard stale match bindings and replay samples
  // on disable, keeping the GPU scratch allocation alive for pending draws.
  const bool crew = nhl::perf::ShowFourOfficials();
  if (show_crew_ && !crew && officials_) officials_->clear();
  show_crew_ = crew;
  if (nhl::menu_probe::g_on) {
    const uint32_t changed = ProbeChangedDraws();
    nhl::menu_probe::Log("swap {} {} {} {:016x} {:016x} {:016x}", swap, last_frame_draws_, changed,
                         g_probe_consts, g_probe_verts, g_probe_layout);
    g_probe_consts = g_probe_verts = g_probe_layout = 0;
  }
  // Hold the game to within a couple of frames of the screen (see
  // nhl_present_pacing.h) before it starts building the next frame.
  WaitForPresenter(swap);

  const bool second_over = frame_log_.Add(now, last_frame_draws_);
  ReportSlowFrame(frame_log_.last_ms(), last_frame_draws_, frame_log_.frames(), swap);
  if (second_over) {
    if (SinglePassEnabled() || PassTraceEnabled()) {
      REXLOG_INFO("[nhl-sp] scene_a={} scene_b={} clear4x={} skipped={} total_skipped={}",
                  sp_scene_a_, sp_scene_b_, sp_clear4x_, single_pass_skipped_window_,
                  single_pass_skipped_);
    }
    sp_scene_a_ = sp_scene_b_ = sp_clear4x_ = 0;
    single_pass_skipped_window_ = 0;
    bool diag_log = false;
    if (const char *diag = std::getenv("NHL_VK_DIAG_FILE")) {
      std::ifstream df(diag);
      std::string text((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
      // Whole tokens, split on spaces, commas and line breaks.
      std::vector<std::string> tokens;
      for (size_t i = 0; i < text.size();) {
        const size_t end = text.find_first_of(" ,\t\r\n", i);
        if (end != i) tokens.push_back(text.substr(i, end == std::string::npos ? std::string::npos : end - i));
        if (end == std::string::npos) break;
        i = end + 1;
      }
      auto has = [&](const char *t) { return std::find(tokens.begin(), tokens.end(), t) != tokens.end(); };
      diag_log = has("log");
      if (text != g_diag_last) {
        g_diag_last = text;
        exp_skip_addr_ = 0; g_diag_dims_w = g_diag_dims_h = 0;
        for (const auto &t : tokens) {
          if (t.rfind("addr=", 0) == 0) exp_skip_addr_ = uint32_t(std::strtoul(t.c_str() + 5, nullptr, 16));
          if (t.rfind("dims=", 0) == 0) std::sscanf(t.c_str() + 5, "%ux%u", &g_diag_dims_w, &g_diag_dims_h);
          // Performance mode, changed live as the F1 menu does (rigs check which items apply live).
          if (t.rfind("perf=", 0) == 0) nhl::perf::SetHidden(uint32_t(std::strtoul(t.c_str() + 5, nullptr, 0)));
          if (t.rfind("crowd=", 0) == 0) nhl::perf::SetCrowdMode(std::atoi(t.c_str() + 6));
          if (t.rfind("sp=", 0) == 0) g_sp_override.store(std::atoi(t.c_str() + 3), std::memory_order_relaxed);
          if (t.rfind("ahead=", 0) == 0) g_ahead_override.store(std::max(1, std::atoi(t.c_str() + 6)), std::memory_order_relaxed);
        }
        exp_skip_blend_ = has("blend");
        exp_skip_alphatest_ = has("alphatest");
        exp_skip_dxt3_ = has("dxt3");
        atoc_fix_on_ = !has("noatoc");
        REXLOG_INFO("[nhl-vk-diag] now: {}", text);
      }
    }
    if (diag_log || std::getenv("NHL_VK_DRAWLOG")) {
      REXLOG_INFO(
          "[nhl-vk-draw] last_frame: draws={} alpha_test={} alpha_to_mask={} blend={} skipped={}",
          last_frame_draws_, last_alpha_test_, last_alpha_to_mask_, last_blend_, last_skipped_);
      // Texture inventory, largest area first. The visible net should be findable
      // here by its dimensions; then NHL_VK_SKIP_ADDR=<base> confirms it.
      uint32_t order[kInvMax];
      for (uint32_t i = 0; i < inv_count_; ++i) order[i] = i;
      for (uint32_t a = 0; a < inv_count_; ++a)
        for (uint32_t b = a + 1; b < inv_count_; ++b)
          if (inv_[order[b]].area > inv_[order[a]].area) std::swap(order[a], order[b]);
      const uint32_t show = inv_count_ < 24u ? inv_count_ : 24u;
      for (uint32_t k = 0; k < show; ++k) {
        const TexDrawState& s = inv_[order[k]];
        REXLOG_INFO(
            "[nhl-vk-draw]   tex base=0x{:08X} dims={}x{} fmt={} draws={} | at={} a2m={} "
            "blend={} | BLENDCTL0=0x{:08X} COLORCTL=0x{:08X} func={} ref={:.3f} cmask=0x{:X}",
            s.base, s.w, s.h, s.fmt, s.draws, s.alpha_test, s.alpha_to_mask, s.blend,
            s.blendctl0, s.colorctl, s.alpha_func, s.alpha_ref, s.colormask);
      }
    }
    for (uint32_t i = 0; i < inv_count_; ++i) inv_[i] = TexDrawState{};
    inv_count_ = 0;
  }
}

}  // namespace nhl::graphics
