// Guard on the engine's free (sub_82714390, reached from 0x828A3478 and every delete).
//
// The free asks each MemoryFramework allocator in turn whether it owns the pointer (vfn +32
// of the 19 allocator objects at G+0x211C8, G = *0x83D945EC, count G+0x23C9C) and hands it
// to the owner's vfn +28. free(NULL) is owned by nobody, so it asks every allocator and
// returns. An allocator object lives at the start of its own arena; when something writes
// over that header the walk calls through a garbage vtable. Prod 2026-11-08 game 2520 (4
// copies) and 2026-11-09 game 2707 (all 8 copies, ~4 min into the first period): every copy
// died at once with "Call to invalid or unregistered function at guest address 0x00000000"
// in this walk, called for free(NULL) from the netcode's message copy (sub_831459B0 ->
// sub_83148680 -> sub_83142DF0). A real pointer stops at its owner, earlier in the list.
//
// - free(NULL) returns at once, as the original does after the walk;
// - every other free first checks the allocator table (a slot whose vtable passed before and is
//   unchanged is not re-read); the first corrupt entry it finds is logged
//   once with the bytes at and before the object, so a report shows what wrote over it;
// - with a corrupt entry in the table, a non-null pointer is freed by our own walk that
//   skips the corrupt allocators (same owns/free calls as the original); a pointer nobody
//   healthy owns is leaked instead of crashing. Prod 2026-11-10 (D95, single copy): the same
//   null call in this walk from sub_8272BAD0, a non-null free, so the NULL return alone
//   does not cover it.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>
#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/guest_memory.h"
#include "shared/runtime/heap_overflow.h"

namespace {

constexpr uint32_t kFramework = 0x83D945EC;  // u32: the MemoryFramework G
constexpr uint32_t kShutdown = 0x23CA0;      // u8: walk skipped when set
constexpr uint32_t kCount = 0x23C9C;         // i32: allocators
constexpr uint32_t kList = 0x211C8;          // u32[count]: allocator objects

bool VtableOk(uint32_t vt) { return vt >= 0x82000000u && vt < 0x82400000u && (vt & 3) == 0; }
bool CodeOk(uint32_t fn) { return fn - uint32_t(REX_CODE_BASE) < uint32_t(REX_CODE_SIZE) && (fn & 3) == 0; }

// An allocator the walk can call: object, vtable in .rdata, owns (+32) and free (+28) in code.
bool AllocatorVtableOk(uint8_t* base, uint32_t vt) {
  return VtableOk(vt) && CodeOk(REX_LOAD_U32(vt + 32)) && CodeOk(REX_LOAD_U32(vt + 28));
}
bool AllocatorOk(uint8_t* base, uint32_t obj) { return obj && AllocatorVtableOk(base, REX_LOAD_U32(obj)); }

// Each table slot's vtable that last passed: .rdata does not change, so a free whose slot still
// holds that vtable skips the slot reads (this runs on every free, on every thread).
std::atomic<uint32_t> g_vtable_ok[64];

// r3 of a guest call fn(r3..r5) made on a copy of ctx with its own 192-byte frame (the
// original's free passes r4 = its frame + 96 as scratch).
uint32_t GuestCall(PPCContext& outer, uint8_t* base, uint32_t fn, uint32_t r3, uint32_t r4, uint32_t r5,
                   bool frame_r4) {
  PPCContext c = outer;
  c.r1.u64 = (outer.r1.u32 - 192u) & ~15u;
  c.r3.u64 = r3;
  c.r4.u64 = frame_r4 ? c.r1.u32 + 96u : r4;
  c.r5.u64 = r5;
  {
    PPCContext& ctx = c;  // REX_CALL_INDIRECT_FUNC calls with `ctx`
    REX_CALL_INDIRECT_FUNC(fn);
  }
  return c.r3.u32;
}

std::atomic<bool> g_leak_reported{false};

std::atomic<bool> g_reported{false};

void Report(uint8_t* base, int index, uint32_t obj, uint32_t vt) {
  if (g_reported.exchange(true)) return;
  std::string bytes;
  // Not before the object's own page: the object is the start of its arena and the page before
  // may not be committed (only the word at obj is known readable).
  const uint32_t from = std::max(obj >= 0x40 ? obj - 0x40 : 0u, obj & ~0xFFFu);
  for (uint32_t a = from; a < obj + 0x40; a += 4) {
    if (a == obj) bytes += "| ";
    bytes += fmt::format("{:08X} ", REX_LOAD_U32(a));
  }
  REXLOG_ERROR("[heap] allocator {} at {:08X} has a corrupt vtable {:08X}; bytes {:08X}..: {}", index, obj, vt, from,
               bytes);
}

}  // namespace

// shared/gameplay/camera_director_lock.cpp: logs when the live camera context is freed, and returns the camera
// director's lock (held across this free) after waiting out a refresh that uses it.
std::unique_lock<std::recursive_timed_mutex> CameraContextFreed(uint8_t* base, uint32_t ptr, uint32_t lr);

extern "C" REX_FUNC(sub_82714390) {
  const uint32_t ptr = ctx.r3.u32;
  if (ptr == 0 || HeapOverflowForget(ptr) == HeapBlock::kFreed) return;
  const auto camera_lock = CameraContextFreed(base, ptr, uint32_t(ctx.lr));
  bool corrupt = false;
  const uint32_t g = REX_LOAD_U32(kFramework);
  int32_t count = 0;
  if (g && !REX_LOAD_U8(g + kShutdown)) {
    count = int32_t(REX_LOAD_U32(g + kCount));
    if (count > 64) count = 64;
    for (int32_t i = 0; i < count; ++i) {
      const uint32_t obj = REX_LOAD_U32(g + kList + 4 * uint32_t(i));
      const uint32_t vt = obj ? REX_LOAD_U32(obj) : 0;
      if (vt && vt == g_vtable_ok[i].load(std::memory_order_relaxed)) continue;
      if (!obj || !AllocatorVtableOk(base, vt)) {
        Report(base, i, obj, vt);
        corrupt = true;
        break;
      }
      g_vtable_ok[i].store(vt, std::memory_order_relaxed);
    }
  }
  if (!corrupt) {
    __imp__sub_82714390(ctx, base);
    return;
  }
  // The original would call through the corrupt entry unless an earlier allocator owns ptr.
  for (int32_t i = 0; i < count; ++i) {
    const uint32_t obj = REX_LOAD_U32(g + kList + 4 * uint32_t(i));
    if (!AllocatorOk(base, obj)) continue;
    const uint32_t vt = REX_LOAD_U32(obj);
    if (GuestCall(ctx, base, REX_LOAD_U32(vt + 32), obj, ptr, 0, false) & 0xFF) {
      GuestCall(ctx, base, REX_LOAD_U32(vt + 28), obj, 0, ptr, true);
      return;
    }
  }
  if (!g_leak_reported.exchange(true))
    REXLOG_ERROR("[heap] free({:08X}): no healthy allocator owns it; leaked (lr {:08X})", ptr, uint32_t(ctx.lr));
}

// --- ARMN-224: GlobalPP sizing and OOM log ---
// The compiled memory config text (image 0x820DA1A0, 5403 bytes) creates the
// fixed pools; GlobalPP is created in code by sub_82E58418 as all remaining
// physical memory minus 3 MB, rounded down to 1 MB:
//   sub_827158F8() -> available bytes (MmQueryStatistics)
//   lis r11,-48; add r11,r3,r11; rldicr r25,r11,0,43  => (available - 3 MB) & ~0xFFFFF
// That 3 MB is the physical heap's only free memory after the pools are made
// (490.66 MB heap, 487.66 MB pools) and nothing allocates from it after init
// (the physalloc probe saw 20 calls, all at init). At match load the asset
// stream fills GlobalPP and RENDER allocations fail (ARMN-219 p60/p66/p75,
// ARMN-224 v10/v17/v18); the failed RENDER total is 1.7-6.6 MB. The 222 MB
// VideoNL pool is not free (live 214-222 MB at match load) and is not in the
// RENDER chain. Fix: give GlobalPP the 3 MB reserve by adding it to the
// available bytes at the one call site that sizes GlobalPP (ctx.lr 0x82E58598).
// NHL_GLOBALPP_EXTRA_MB overrides the amount (0 restores the original 202 MB).
namespace {
constexpr uint32_t kVideoNlVtable = 0x82015A38u;
constexpr uint32_t kPPMallocVtable = 0x820E0E98u;
constexpr uint32_t kCategoryBase = 0x111C4u;  // fw + kCategoryBase + 0x200 * handle
constexpr uint32_t kRenderHandle = 0x15u;
constexpr uint32_t kGlobalPpSizeCallLr = 0x82E58598u;

uint32_t GlobalPpExtraBytes() {
  static const uint32_t extra = [] {
    const char* v = std::getenv("NHL_GLOBALPP_EXTRA_MB");
    if (!v || !*v) return 3u << 20;
    long mb = std::strtol(v, nullptr, 10);
    if (mb < 0) mb = 0;
    if (mb > 3) mb = 3;
    return uint32_t(mb) << 20;
  }();
  return extra;
}

bool MemProbeOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_MEM_PROBE");
    return v && *v && *v != '0';
  }();
  return on;
}

// Live VideoNL bytes, tracked from the allocator's alloc/free calls (probe only).
std::atomic<int64_t> g_video_cur{0};
std::atomic<int64_t> g_video_peak{0};
std::atomic<int32_t> g_video_fail{0};

void VideoAdd(int64_t n) {
  const int64_t cur = g_video_cur.fetch_add(n, std::memory_order_relaxed) + n;
  int64_t peak = g_video_peak.load(std::memory_order_relaxed);
  while (cur > peak && !g_video_peak.compare_exchange_weak(peak, cur, std::memory_order_relaxed)) {
  }
}

// Live bytes per PPMallocMutex pool (probe only), keyed by allocator object.
struct PoolTrack {
  std::atomic<uint32_t> obj{0};
  std::atomic<int64_t> cur{0};
  std::atomic<int64_t> peak{0};
};
PoolTrack g_pools[64];

PoolTrack* PoolSlot(uint32_t obj) {
  if (!obj) return nullptr;
  for (auto& p : g_pools) {
    uint32_t o = p.obj.load(std::memory_order_relaxed);
    if (o == obj) return &p;
    if (o == 0) {
      uint32_t expected = 0;
      if (p.obj.compare_exchange_strong(expected, obj, std::memory_order_relaxed) || expected == obj) return &p;
    }
  }
  return nullptr;
}

void PoolAdd(uint32_t obj, int64_t n) {
  PoolTrack* p = PoolSlot(obj);
  if (!p) return;
  const int64_t cur = p->cur.fetch_add(n, std::memory_order_relaxed) + n;
  int64_t peak = p->peak.load(std::memory_order_relaxed);
  while (cur > peak && !p->peak.compare_exchange_weak(peak, cur, std::memory_order_relaxed)) {
  }
}

std::string GuestString(uint8_t* base, uint32_t addr, size_t max_len) {
  std::string s;
  if (addr < 0x40000000u) return s;
  for (size_t i = 0; i < max_len; ++i) {
    const uint8_t c = REX_LOAD_U8(addr + uint32_t(i));
    if (!c) break;
    s.push_back(char(c));
  }
  return s;
}

struct HeapStats {
  uint32_t top_free = 0;
  uint32_t bin_free = 0;
  uint32_t max_free = 0;
  uint32_t big_free = 0;
  uint32_t arena_total = 0;
  uint32_t arena_count = 0;
  uint32_t top = 0;
  uint32_t end = 0;
};

// PPMallocMutex inner heap: 128 free-list bins at +68 (16 bytes each, next at +8),
// top chunk at +2124, top end at +2168, arena list head at +2160 (sentinel +2132,
// next at +28, size at +4).
HeapStats ReadHeapStats(uint8_t* base, uint32_t inner, uint32_t lo, uint32_t hi) {
  HeapStats s;
  if (!inner || inner < 0x40000000u || (inner & 3)) return s;
  s.top = REX_LOAD_U32(inner + 2124);
  s.end = REX_LOAD_U32(inner + 2168);
  s.top_free = s.end > s.top ? s.end - s.top : 0;
  for (uint32_t i = 0; i < 128; ++i) {
    const uint32_t head = inner + 68 + 16 * i;
    uint32_t node = REX_LOAD_U32(head + 8);
    for (int n = 0; n < 200000 && node != head; ++n) {
      if (node < lo || node >= hi || (node & 3)) break;
      if (node != s.top) {
        const uint32_t sz = REX_LOAD_U32(node + 4) & 0x3FFFFFF8u;
        if (sz > 0 && sz < (hi - lo)) {
          s.bin_free += sz;
          if (sz > s.max_free) s.max_free = sz;
          if (sz >= 0x100000u) s.big_free += sz;
        }
      }
      node = REX_LOAD_U32(node + 8);
    }
  }
  const uint32_t sentinel = inner + 2132;
  uint32_t arena = REX_LOAD_U32(inner + 2160);
  for (int n = 0; n < 4096 && arena != sentinel; ++n) {
    if (arena < lo || arena >= hi || (arena & 3)) break;
    s.arena_total += REX_LOAD_U32(arena + 4);
    s.arena_count++;
    arena = REX_LOAD_U32(arena + 28);
  }
  return s;
}

// ARMN-224: the RENDER category's chain is GlobalSBA -> GlobalPP -> GlobalOverflow.
// RenderAux (5.625 MB), RWFontPP (2.5 MB), IonPP (7 MB) and ReplayBuf (22 MB) hold
// free memory at match load (2.4 MB, 1 MB, 0.3 MB and the whole 22 MB: the replay
// buffer is not allocated until after the tick) that RENDER cannot reach. Append
// them to the RENDER category's allocator list after GlobalOverflow so a RENDER
// allocation that overflows GlobalPP falls back to their free memory. The RENDER
// buffers are freed when the render thread uploads them, before the replay buffer
// allocation and the match's RENDER_AUX/RWFONT use. NHL_RENDER_FALLBACK=0 disables.
bool RenderFallbackOn() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_RENDER_FALLBACK");
    return !(v && *v == '0');
  }();
  return on;
}

void AddRenderFallbackAllocators(uint8_t* base) {
  if (!RenderFallbackOn()) return;
  const uint32_t g = REX_LOAD_U32(kFramework);
  if (!g) return;
  const uint32_t cat = g + kCategoryBase + 0x200u * kRenderHandle;
  int32_t count = int32_t(REX_LOAD_U32(cat + 12));
  if (count <= 0 || count > 8) return;
  // Pool sizes (end - base) of the PPMallocMutex pools with free memory at match load.
  constexpr uint32_t kSizes[4] = {0x5A0000u, 0x280000u, 0x700000u, 0x1600000u};  // RenderAux, RWFontPP, IonPP, ReplayBuf
  uint32_t found[4] = {0, 0, 0, 0};
  const int32_t n = std::min<int32_t>(int32_t(REX_LOAD_U32(g + kCount)), 64);
  for (int32_t i = 0; i < n; ++i) {
    const uint32_t obj = REX_LOAD_U32(g + kList + 4 * uint32_t(i));
    if (!obj || (obj & 3)) continue;
    if (REX_LOAD_U32(obj) != kPPMallocVtable) continue;
    const uint32_t b = REX_LOAD_U32(obj + 52);
    const uint32_t e = REX_LOAD_U32(obj + 44);
    if (e <= b) continue;
    for (int k = 0; k < 4; ++k)
      if (e - b == kSizes[k]) found[k] = obj;
  }
  for (int k = 0; k < 4; ++k) {
    const uint32_t obj = found[k];
    if (!obj) continue;
    bool present = false;
    for (int32_t i = 0; i < count; ++i)
      if (REX_LOAD_U32(cat + 16 + 4 * uint32_t(i)) == obj) present = true;
    if (present) continue;
    if (count >= 8) break;
    const uint32_t src = cat + 56 + 40 * 1;  // GlobalPP entry's settings
    const uint32_t dst = cat + 56 + 40 * uint32_t(count);
    for (uint32_t w = 0; w < 10; ++w) REX_STORE_U32(dst + 4 * w, REX_LOAD_U32(src + 4 * w));
    REX_STORE_U32(cat + 16 + 4 * uint32_t(count), obj);
    count++;
    REX_STORE_U32(cat + 12, uint32_t(count));
    REXLOG_INFO("[memcfg] RENDER fallback allocator {:08X} appended ({} MB)", obj, kSizes[k] >> 20);
  }
}

void LogMemoryLayout(uint8_t* base) {
  const uint32_t g = REX_LOAD_U32(kFramework);
  if (!g) return;
  const int32_t count = std::min<int32_t>(int32_t(REX_LOAD_U32(g + kCount)), 64);
  uint32_t video = 0, globalpp = 0;
  for (int32_t i = 0; i < count; ++i) {
    const uint32_t obj = REX_LOAD_U32(g + kList + 4 * uint32_t(i));
    if (!obj || (obj & 3)) continue;
    const uint32_t vt = REX_LOAD_U32(obj);
    if (vt == kVideoNlVtable) {
      video = obj;
    } else if (vt == kPPMallocVtable) {
      const uint32_t b = REX_LOAD_U32(obj + 52);
      const uint32_t e = REX_LOAD_U32(obj + 44);
      if (e > b && (!globalpp || e - b > REX_LOAD_U32(globalpp + 44) - REX_LOAD_U32(globalpp + 52)))
        globalpp = obj;
    }
  }
  const uint32_t cat = g + kCategoryBase + 0x200u * kRenderHandle;
  const int32_t cat_count = int32_t(REX_LOAD_U32(cat + 12));
  std::string line = fmt::format("[memcfg] RENDER allocators {}:", cat_count);
  for (int32_t i = 0; i < cat_count && i < 8; ++i) {
    const uint32_t a = REX_LOAD_U32(cat + 16 + 4 * uint32_t(i));
    line += fmt::format(" {:08X}(vt {:08X})", a, a ? REX_LOAD_U32(a) : 0);
  }
  REXLOG_INFO("{}", line);
  if (globalpp) {
    const uint32_t inner = REX_LOAD_U32(globalpp + 56);
    const uint32_t b = REX_LOAD_U32(globalpp + 52);
    const uint32_t e = REX_LOAD_U32(globalpp + 44);
    const HeapStats hs = ReadHeapStats(base, inner, b, e);
    REXLOG_INFO("[memcfg] GlobalPP {:08X}..{:08X} ({} MB), top {:08X}..{:08X} free {} KB, bins free {} KB (max {} KB, >=1M {} KB), arenas {} ({} MB)",
                b, e, (e - b) >> 20, hs.top, hs.end, hs.top_free >> 10, hs.bin_free >> 10, hs.max_free >> 10,
                hs.big_free >> 10, hs.arena_count, hs.arena_total >> 20);
  }
  if (video) {
    const uint32_t b = REX_LOAD_U32(video + 40);
    const uint32_t e = REX_LOAD_U32(video + 44);
    REXLOG_INFO("[memcfg] VideoNL {:08X}..{:08X} ({} MB)", b, e, (e - b) >> 20);
  }
  AddRenderFallbackAllocators(base);
}

void ProbeTick(uint8_t* base) {
  static std::atomic<int64_t> last_ms{0};
  const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  int64_t last = last_ms.load(std::memory_order_relaxed);
  if (now_ms - last < 2000) return;
  if (!last_ms.compare_exchange_strong(last, now_ms)) return;
  const uint32_t g = REX_LOAD_U32(kFramework);
  if (!g) return;
  const int32_t count = std::min<int32_t>(int32_t(REX_LOAD_U32(g + kCount)), 64);
  uint32_t video = 0, globalpp = 0;
  for (int32_t i = 0; i < count; ++i) {
    const uint32_t obj = REX_LOAD_U32(g + kList + 4 * uint32_t(i));
    if (!obj || (obj & 3)) continue;
    const uint32_t vt = REX_LOAD_U32(obj);
    if (vt == kVideoNlVtable) {
      video = obj;
    } else if (vt == kPPMallocVtable) {
      const uint32_t b = REX_LOAD_U32(obj + 52);
      const uint32_t e = REX_LOAD_U32(obj + 44);
      if (e > b && (!globalpp || e - b > REX_LOAD_U32(globalpp + 44) - REX_LOAD_U32(globalpp + 52)))
        globalpp = obj;
    }
  }
  HeapStats hs;
  if (globalpp) {
    const uint32_t inner = REX_LOAD_U32(globalpp + 56);
    hs = ReadHeapStats(base, inner, REX_LOAD_U32(globalpp + 52), REX_LOAD_U32(globalpp + 44));
  }
  const int64_t cur = g_video_cur.load(std::memory_order_relaxed);
  const int64_t peak = g_video_peak.load(std::memory_order_relaxed);
  const int32_t fail = g_video_fail.load(std::memory_order_relaxed);
  REXLOG_INFO("[mem-probe] GlobalPP top free {} KB bins free {} KB (max {} KB, >=1M {} KB) arenas {} ({} MB) top {:08X}..{:08X}; VideoNL live {} MB peak {} MB fail {}",
              hs.top_free >> 10, hs.bin_free >> 10, hs.max_free >> 10, hs.big_free >> 10, hs.arena_count,
              hs.arena_total >> 20, hs.top, hs.end, cur >> 20, peak >> 20, fail);
  for (const auto& p : g_pools) {
    const uint32_t obj = p.obj.load(std::memory_order_relaxed);
    if (!obj) continue;
    const uint32_t b = REX_LOAD_U32(obj + 52);
    const uint32_t e = REX_LOAD_U32(obj + 44);
    if (e <= b || e - b < 0x100000u) continue;
    const uint32_t inner = REX_LOAD_U32(obj + 56);
    const HeapStats ps = ReadHeapStats(base, inner, b, e);
    const int64_t pc = p.cur.load(std::memory_order_relaxed);
    const int64_t pp = p.peak.load(std::memory_order_relaxed);
    REXLOG_INFO("[mem-probe] pool {:08X} {} MB free {} KB (top {} bins {} max {}) arenas {} ({} MB) live {} KB peak {} KB",
                obj, (e - b) >> 20, (ps.top_free + ps.bin_free) >> 10, ps.top_free >> 10, ps.bin_free >> 10,
                ps.max_free >> 10, ps.arena_count, ps.arena_total >> 20, pc >> 10, pp >> 10);
  }
}
}  // namespace

REX_EXTERN(__imp__sub_827158F8);
extern "C" REX_FUNC(sub_827158F8) {
  const uint32_t lr = ctx.lr;
  __imp__sub_827158F8(ctx, base);
  if (lr == kGlobalPpSizeCallLr) {
    const uint32_t extra = GlobalPpExtraBytes();
    if (extra) {
      ctx.r3.u64 = uint32_t(ctx.r3.u32 + extra);
      REXLOG_INFO("[memcfg] GlobalPP sizing: available {} MB + {} MB reserve -> {} MB",
                  (ctx.r3.u32 - extra) >> 20, extra >> 20, (ctx.r3.u32 - 0x300000u) >> 20);
    }
  }
}

REX_EXTERN(__imp__sub_82E58418);
extern "C" REX_FUNC(sub_82E58418) {
  __imp__sub_82E58418(ctx, base);
  LogMemoryLayout(base);
}

REX_EXTERN(__imp__sub_82E53E80);
extern "C" REX_FUNC(sub_82E53E80) {
  if (MemProbeOn()) ProbeTick(base);
  __imp__sub_82E53E80(ctx, base);
}

// VideoNL (Phys4kPPNLMutexed) alloc wrapper (vtable +20) and free (vtable +28):
// probe-only live-byte tracking. The free returns the block size in r3.
REX_EXTERN(__imp__sub_828A63B8);
extern "C" REX_FUNC(sub_828A63B8) {
  const bool probe = MemProbeOn();
  const uint32_t obj = ctx.r3.u32;
  const uint32_t size = ctx.r5.u32;
  const uint32_t flags = ctx.r6.u32;
  const uint32_t align = ctx.r7.u32;
  __imp__sub_828A63B8(ctx, base);
  if (!probe) return;
  const uint32_t ptr = ctx.r3.u32;
  if (ptr) {
    const uint32_t sz = ((size + 0xFFFu) & ~0xFFFu) + 0x1000u;
    VideoAdd(int64_t(sz));
  } else if (size && (flags & 0x10u) && align < 0x10000u && size < 0x800000u) {
    const int32_t n = g_video_fail.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8)
      REXLOG_WARN("[mem-probe] VideoNL alloc failed: {} bytes flags {:X} align {:X} (lr {:08X})", size, flags,
                  align, uint32_t(ctx.lr));
  }
}

REX_EXTERN(__imp__sub_828A41A0);
extern "C" REX_FUNC(sub_828A41A0) {
  const bool probe = MemProbeOn();
  const uint32_t obj = ctx.r3.u32;
  const uint32_t ptr = ctx.r5.u32;
  __imp__sub_828A41A0(ctx, base);
  if (!probe || !obj || !ptr) return;
  const uint32_t sz = ctx.r3.u32;
  if (sz && sz < 0x10000000u) VideoAdd(-int64_t(sz));
}

// PPMallocMutex pools (vtable +20 alloc, +28 free): probe-only live-byte tracking.
// The block size is the header word at ptr-4 (masked), the same on alloc and free.
REX_EXTERN(__imp__sub_82E55130);
extern "C" REX_FUNC(sub_82E55130) {
  const bool probe = MemProbeOn();
  const uint32_t obj = ctx.r3.u32;
  __imp__sub_82E55130(ctx, base);
  if (!probe || !obj) return;
  const uint32_t ptr = ctx.r3.u32;
  if (!ptr) return;
  const uint32_t sz = REX_LOAD_U32(ptr - 4) & 0x3FFFFFF8u;
  if (sz && sz < 0x20000000u) PoolAdd(obj, int64_t(sz));
}

REX_EXTERN(__imp__sub_82E55230);
extern "C" REX_FUNC(sub_82E55230) {
  const bool probe = MemProbeOn();
  const uint32_t obj = ctx.r3.u32;
  const uint32_t ptr = ctx.r5.u32;
  uint32_t sz = 0;
  if (probe && obj && ptr) {
    const uint32_t b = REX_LOAD_U32(obj + 52);
    const uint32_t e = REX_LOAD_U32(obj + 44);
    if (ptr >= b && ptr < e) sz = REX_LOAD_U32(ptr - 4) & 0x3FFFFFF8u;
  }
  __imp__sub_82E55230(ctx, base);
  if (probe && obj && sz && sz < 0x20000000u) PoolAdd(obj, -int64_t(sz));
}
