// Performance mode (see perf_mode.h).
//
// How a draw is hidden: the game's D3D draw calls are DrawIndexedVertices
// sub_827EED20 (r7 = index count) and DrawVertices sub_827EE908 (r6 = vertex
// count). A hidden draw is still passed to the original with a count of 0, so
// the device's dirty-state flush and command-buffer bookkeeping run unchanged
// and only the GPU work disappears (the Vulkan backend returns at once for a
// zero-count draw). Nothing upstream is touched: culling, anim jobs, replay
// Load/Save and RNG draws all still run, which keeps online copies with
// different settings in lockstep.
//
// Which draws are hidden:
// * Crowd, by call site of sub_827EED20 (renderables built by sub_83694AE0):
//     0x836901F4 fans (sub_8368FDE0), 0x83691648 props (sub_83691160),
//     0x83692318 special fans (sub_83691F58), 0x836754E8 seats (sub_836752D8).
// * Render-script passes, by skipping the command: dispatchbin sub_8362F268,
//   method BE32(r5+12)&255: 2 ice_reflect, 3/4 glass_reflect1/2,
//   14 screen_space_shadow. The script's clears and resolves of the
//   reflection textures and its waitforcharacterdata are other commands and
//   still run, so the textures stay valid (just empty).
// * Everything else, by scope: a hook on the render function that draws the
//   item raises a per-thread "suppress" depth around the original call, and
//   the draw hooks zero every draw made while it is raised.
//     dispatchshadowbin sub_83632AA0, EnvironmentShadows render sub_836368E8.
//     coach render sub_836B4BD0 when the object's vtable is 0x822DECC4.
//     crowd flash mesh sub_83675100 (the flash update sub_83673E50 and its
//       RNG draws are a different call chain and still run).
//     skate spray mesh sub_83643D58, Lynx particle render sub_83678F10.
// * Post FX: gEnablePostFX's value byte 0x83D2085D (record 0x83D20840 + 29)
//   is read by sub_836827B0 each time the post processor updates. The hook
//   writes 0 just for that call and puts the stock byte back, so guest memory
//   outside the call is the same on every copy. With it off the game still
//   tone maps and runs its FXAA pass to the frame buffer.
#include "shared/performance/perf_mode.h"
#include "online/client/match/match_rules.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#ifdef __APPLE__
#include <rex/kernel/heap.h>
#include <rex/kernel/thread_state.h>
#else
#include <rex/system/kernel_state.h>
#endif

#include "generated/default/nhllegacy_init.h"
#include "shared/renderer/core/nhl_settings.h"

#ifdef __APPLE__
REX_EXTERN(__imp__sub_827EED20);
REX_EXTERN(__imp__sub_827EE908);
REX_EXTERN(__imp__sub_82E2BCC8);
REX_EXTERN(__imp__sub_8362F268);
REX_EXTERN(__imp__sub_83632AA0);
REX_EXTERN(__imp__sub_836368E8);
REX_EXTERN(__imp__sub_836B4BD0);
REX_EXTERN(__imp__sub_83675100);
REX_EXTERN(__imp__sub_83643D58);
REX_EXTERN(__imp__sub_83678F10);
REX_EXTERN(__imp__sub_836827B0);
#endif

namespace nhl::perf {
namespace {

std::atomic<int> g_crowd{-1};      // -1 until read from the settings file
std::atomic<int64_t> g_hidden{-1};  // -1 until read

uint32_t ParseHideNames(const char* s) {
  // NHL_PERF_HIDE accepts a numeric mask or a comma-separated list of names.
  if (!s || !*s) return 0;
  if (*s >= '0' && *s <= '9') return uint32_t(std::strtoul(s, nullptr, 0)) & kHideAll;
  static const struct { const char* name; uint32_t bit; } kNames[] = {
      {"postfx", kHidePostFx},   {"ice", kHideIceReflection}, {"glass", kHideGlassReflection},
      {"shadows", kHideShadows}, {"coaches", kHideCoaches},   {"flashes", kHideCrowdFlashes},
      {"particles", kHideParticles}, {"officials", kHideExtraOfficials}, {"all", kHideAll}};
  uint32_t bits = 0;
  std::string v(s);
  for (auto& n : kNames)
    if (v.find(n.name) != std::string::npos) bits |= n.bit;
  return bits;
}

}  // namespace

int GetCrowdMode() {
  int m = g_crowd.load(std::memory_order_relaxed);
  if (m < 0) {
    // NHL_CROWD=0|1|2 overrides the saved choice (benchmarks and rigs).
    const char* env = std::getenv("NHL_CROWD");
    m = env ? std::atoi(env) : nhl::LoadCrowdMode(kCrowdFull);
    if (m < kCrowdFull || m > kCrowdOff) m = kCrowdFull;
    g_crowd.store(m, std::memory_order_relaxed);
  }
  return m;
}

void SetCrowdMode(int mode) {
  if (mode < kCrowdFull || mode > kCrowdOff) mode = kCrowdFull;
  g_crowd.store(mode, std::memory_order_relaxed);
  REXLOG_INFO("[perf-mode] crowd={} (changed)", mode);
}

bool ShowFourOfficials() {
  return !nhl::online::ArcadeThrees() && !(GetHidden() & kHideExtraOfficials);
}

uint32_t GetHidden() {
  int64_t h = g_hidden.load(std::memory_order_relaxed);
  if (h < 0) {
    const char* env = std::getenv("NHL_PERF_HIDE");
    if (env) {
      h = ParseHideNames(env);
    } else {
      h = nhl::LoadPerfHide(0) & kHideAll & ~kHideExtraOfficials;
      if (!nhl::LoadFourOfficials()) h |= kHideExtraOfficials;
    }
    // Keep the original launch override for capture rigs. F1 can still change it live.
    if (const char* crew = std::getenv("NHL_FOUR_OFFICIALS"))
      h = *crew == '0' ? (h | kHideExtraOfficials) : (h & ~kHideExtraOfficials);
    g_hidden.store(h, std::memory_order_relaxed);
    // Once per launch, so a player's sent log shows their performance settings.
    REXLOG_INFO("[perf-mode] perf_hide=0x{:X} crowd={}{}", uint32_t(h), GetCrowdMode(),
                env ? " (NHL_PERF_HIDE)" : "");
  }
  return uint32_t(h);
}

void SetHidden(uint32_t bits) {
  g_hidden.store(bits & kHideAll, std::memory_order_relaxed);
  REXLOG_INFO("[perf-mode] perf_hide=0x{:X} (changed)", bits & kHideAll);
}

}  // namespace nhl::perf

namespace {

using nhl::perf::GetHidden;

// Draws made inside a suppressed scope are zeroed. Per thread: the scopes and
// the draws they make run on the guest render thread.
thread_local int t_suppress = 0;

// Per-category count of zeroed draws, logged with NHL_DRAW_SITES so a rig can
// check that each scope really catches its draws.
enum Cat { kCatCrowd, kCatIce, kCatGlass, kCatShadow, kCatCoach, kCatFlash, kCatParticle, kCatCount };
const char* const kCatNames[kCatCount] = {"crowd", "ice", "glass", "shadow", "coach", "flash", "particle"};
std::atomic<uint64_t> g_zeroed[kCatCount];
thread_local int t_cat = -1;

struct Scope {
  int prev_cat;
  explicit Scope(int cat) : prev_cat(t_cat) { ++t_suppress; t_cat = cat; }
  ~Scope() { --t_suppress; t_cat = prev_cat; }
};

// Dev probe for finding cosmetic draw sites (not used by the shipping options):
//   NHL_DRAW_SITES=1      log draw counts per call site (LR) and the caller's
//                         own return address, and the zeroed-draw counters
//   NHL_HIDE_LR=a,b,...   zero the draws from these LRs (hex), to see on screen
//                         what a site draws
struct SiteStat {
  uint64_t draws = 0, count = 0;
};
std::mutex g_sites_mu;
std::unordered_map<uint64_t, SiteStat> g_sites;
uint64_t g_site_draws = 0;
const bool g_sites_on = std::getenv("NHL_DRAW_SITES") != nullptr;

std::unordered_set<uint32_t> ParseHideList() {
  std::unordered_set<uint32_t> out;
  if (const char* s = std::getenv("NHL_HIDE_LR")) {
    std::string v(s);
    size_t i = 0;
    while (i < v.size()) {
      size_t j = v.find(',', i);
      if (j == std::string::npos) j = v.size();
      if (j > i) out.insert(uint32_t(std::strtoul(v.substr(i, j - i).c_str(), nullptr, 16)));
      i = j + 1;
    }
  }
  return out;
}
const std::unordered_set<uint32_t> g_hide_lrs = ParseHideList();

// The draw caller's own return address: its frame's back chain is at 0(r1),
// and the caller's saved LR sits at -8 from that (hooking-guide 1.4).
uint32_t ParentLr(PPCContext& ctx, uint8_t* base) {
  const uint32_t sp = ctx.r1.u32;
  if (sp < 0x40000000u || sp >= 0x80000000u) return 0;
  const uint32_t back = REX_LOAD_U32(sp);
  if (back < 0x40000000u || back >= 0x80000000u) return 0;
  return REX_LOAD_U32(back - 8);
}

void RecordSite(uint32_t lr, uint32_t parent, uint32_t count) {
  std::lock_guard<std::mutex> lock(g_sites_mu);
  SiteStat& s = g_sites[(uint64_t(lr) << 32) | parent];
  ++s.draws;
  s.count += count;
  if (++g_site_draws % 3000000 != 0) return;
  std::vector<std::pair<uint64_t, SiteStat>> v(g_sites.begin(), g_sites.end());
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.count > b.second.count; });
  REXLOG_INFO("[draw-sites] {} draws, {} sites (by count), hidden=0x{:X} crowd={}", g_site_draws, v.size(),
              GetHidden(), nhl::perf::GetCrowdMode());
  for (size_t i = 0; i < v.size() && i < 40; ++i) {
    REXLOG_INFO("[draw-sites] lr={:08X} parent={:08X} draws={} count={}", uint32_t(v[i].first >> 32),
                uint32_t(v[i].first), v[i].second.draws, v[i].second.count);
  }
  for (int c = 0; c < kCatCount; ++c)
    REXLOG_INFO("[draw-sites] zeroed {}={}", kCatNames[c], g_zeroed[c].load(std::memory_order_relaxed));
}

int CrowdCategory(uint32_t lr, int mode) {
  switch (lr) {
    case 0x836901F4:  // fans
    case 0x83691648:  // props
    case 0x83692318:  // special fans
      return kCatCrowd;
    case 0x836754E8:  // seats
      return mode == nhl::perf::kCrowdOff ? kCatCrowd : -1;
    default:
      return -1;
  }
}

// Shared by both draw entries: true when this draw should get a zero count.
bool ShouldHide(PPCContext& ctx, uint8_t* base, uint32_t count) {
  const uint32_t lr = uint32_t(ctx.lr);
  if (g_sites_on) RecordSite(lr, ParentLr(ctx, base), count);
  if (count == 0) return false;
  int cat = -1;
  if (t_suppress > 0) {
    cat = t_cat;
  } else if (const int mode = nhl::perf::GetCrowdMode(); mode != nhl::perf::kCrowdFull) {
    cat = CrowdCategory(lr, mode);
  }
  if (cat < 0 && !g_hide_lrs.empty() && g_hide_lrs.count(lr)) cat = kCatCrowd;
  if (cat < 0) return false;
  g_zeroed[cat].fetch_add(1, std::memory_order_relaxed);
  return true;
}

constexpr uint32_t kPostFxValue = 0x83D2085D;  // gEnablePostFX record 0x83D20840 + 29

}  // namespace

// DrawIndexedVertices(device r3, prim r4, base vertex r5, start index r6, index count r7)
REX_HOOK_RAW(sub_827EED20) {
  if (ShouldHide(ctx, base, ctx.r7.u32)) ctx.r7.u64 = 0;
  __imp__sub_827EED20(ctx, base);
}

// DrawVertices(device r3, prim r4, start vertex r5, vertex count r6)
REX_HOOK_RAW(sub_827EE908) {
  if (ShouldHide(ctx, base, ctx.r6.u32)) ctx.r6.u64 = 0;
  __imp__sub_827EE908(ctx, base);
}

// Deferred EacGfx draws. Passes like the reflections record their draws into
// a command list that a job plays back later, maybe on another thread, so the
// zero-count trick has to be applied at record time. The indexed-draw writer
// sub_82E2BCC8(recorder r3, mesh r4) appends an 8-byte entry whose payload
// pointer is mesh+28; playback (sub_82E30CE8 opcode 22 -> sub_82E2D8F8) reads
// only payload +4 primitive, +8 start index, +12 index count and +16 index
// bias (BE16), then calls sub_827EED20 with them. Inside a hidden scope the
// entry gets a shared payload with count 0 instead, so it draws nothing
// whenever and wherever it is played, cached lists included, and the mesh
// itself (which other passes also draw) is left alone.
namespace {
uint32_t ZeroPayload(uint8_t* base) {
  static const uint32_t addr = [base]() -> uint32_t {
#ifdef __APPLE__
    auto* thread = rex::kernel::ThreadState::Get();
    if (!thread) return 0;
    const uint32_t a = thread->GetAddressSpace()->SystemHeapAlloc(32);
    if (!a) return 0;
    uint8_t* p = base + a;
#else
    (void)base;
    const uint32_t a = REX_KERNEL_MEMORY()->SystemHeapAlloc(32);
    if (!a) return 0;
    uint8_t* p = REX_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(a);
#endif
    std::memset(p, 0, 32);
    p[7] = 4;  // primitive BE32 at +4: triangle list; start, count and bias stay 0
    return a;
  }();
  return addr;
}
}  // namespace

REX_HOOK_RAW(sub_82E2BCC8) {
  if (t_suppress > 0 && t_cat >= 0) {
    if (const uint32_t payload = ZeroPayload(base)) {
      g_zeroed[t_cat].fetch_add(1, std::memory_order_relaxed);
      ctx.r4.u64 = payload - 28;  // the writer stores r4 + 28
    }
  }
  __imp__sub_82E2BCC8(ctx, base);
}

// Script command dispatchbin: r5 = compiled command, BE32(r5+12)&255 = method.
REX_HOOK_RAW(sub_8362F268) {
  const uint32_t hidden = GetHidden();
  int cat = -1;
  if (hidden & (nhl::perf::kHideIceReflection | nhl::perf::kHideGlassReflection | nhl::perf::kHideShadows)) {
    const uint32_t method = REX_LOAD_U32(ctx.r5.u32 + 12) & 0xFF;
    if (method == 2 && (hidden & nhl::perf::kHideIceReflection)) cat = kCatIce;
    else if ((method == 3 || method == 4) && (hidden & nhl::perf::kHideGlassReflection)) cat = kCatGlass;
    else if (method == 14 && (hidden & nhl::perf::kHideShadows)) cat = kCatShadow;
  }
  if (cat < 0) {
    __imp__sub_8362F268(ctx, base);
    return;
  }
  // Skipped outright, not run inside a Scope: with a Scope, players vanished
  // at random (0.32.2 with Ice reflections off; Ice on fixed it live), so
  // main-pass character draws were recorded while the ice dispatch was on the
  // thread's stack, most likely queued work the render thread picks up there.
  // The dispatch only renders; the original always answers 1.
  g_zeroed[cat].fetch_add(1, std::memory_order_relaxed);  // counts skipped dispatches
  ctx.r3.u64 = 1;
}

// dispatchshadowbin executor.
REX_HOOK_RAW(sub_83632AA0) {
  if (!(GetHidden() & nhl::perf::kHideShadows)) {
    __imp__sub_83632AA0(ctx, base);
    return;
  }
  Scope s(kCatShadow);
  __imp__sub_83632AA0(ctx, base);
}

// EnvironmentShadows render.
REX_HOOK_RAW(sub_836368E8) {
  if (!(GetHidden() & nhl::perf::kHideShadows)) {
    __imp__sub_836368E8(ctx, base);
    return;
  }
  Scope s(kCatShadow);
  __imp__sub_836368E8(ctx, base);
}

// Character render callback; coaches have vtable 0x822DECC4.
REX_HOOK_RAW(sub_836B4BD0) {
  if (!(GetHidden() & nhl::perf::kHideCoaches) || ctx.r3.u32 == 0 ||
      REX_LOAD_U32(ctx.r3.u32) != 0x822DECC4u) {
    __imp__sub_836B4BD0(ctx, base);
    return;
  }
  Scope s(kCatCoach);
  __imp__sub_836B4BD0(ctx, base);
}

// Crowd camera-flash mesh submission.
REX_HOOK_RAW(sub_83675100) {
  if (!(GetHidden() & nhl::perf::kHideCrowdFlashes)) {
    __imp__sub_83675100(ctx, base);
    return;
  }
  Scope s(kCatFlash);
  __imp__sub_83675100(ctx, base);
}

// Skate spray mesh submission.
REX_HOOK_RAW(sub_83643D58) {
  if (!(GetHidden() & nhl::perf::kHideParticles)) {
    __imp__sub_83643D58(ctx, base);
    return;
  }
  Scope s(kCatParticle);
  __imp__sub_83643D58(ctx, base);
}

// Lynx particle render.
REX_HOOK_RAW(sub_83678F10) {
  if (!(GetHidden() & nhl::perf::kHideParticles)) {
    __imp__sub_83678F10(ctx, base);
    return;
  }
  Scope s(kCatParticle);
  __imp__sub_83678F10(ctx, base);
}

// Post processor update: reads gEnablePostFX into processor+64.
REX_HOOK_RAW(sub_836827B0) {
  if (!(GetHidden() & nhl::perf::kHidePostFx)) {
    __imp__sub_836827B0(ctx, base);
    return;
  }
  const uint8_t stock = REX_LOAD_U8(kPostFxValue);
  REX_STORE_U8(kPostFxValue, 0);
  __imp__sub_836827B0(ctx, base);
  REX_STORE_U8(kPostFxValue, stock);
}
