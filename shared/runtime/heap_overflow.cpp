// Memory for an allocation the game's own pool has no room for.
//
// Every allocation ends in sub_827136F8 (category, size, name, flags, align) or sub_827135E8 (category, size, name): each
// allocator of the category in turn. When none has room they call sub_82713A70, which on a console reports and stops. Here
// that report walked the guest call stack past its end (sub_825FADB8, read of 70490000) and the game crashed. Prod
// 2026-12-18..22: 25 crash reports, all while a match loaded, nearly all for a whole art file (sub_836960C8, 4096-aligned) right
// after the arena's; 23 of them on 0.33.14 and later, whose menus leave more art in the same pool.
//
// So a request that would stop the game is borrowed from another pool, or taken from the few MB no pool has (the game
// hands out nearly all of its 512 MB when it starts). Requests that may fail (flags bit 1, the
// category's bit 16) still answer 0, as before: they never reach the report.
//
// NHL_TEST_FULL_POOL=<bytes> (rigs): every request of that size or more in RENDER is served this way.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/logging.h>
#ifdef __APPLE__
#include "shared/runtime/guest_memory.h"
#else
#include <rex/system/xmemory.h>
#endif

#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/heap_overflow.h"
#include "offline/threes/lineup.h"
#include "online/client/match/match_rules.h"

REX_EXTERN(__imp__sub_827135E8);
REX_EXTERN(__imp__sub_82713890);

namespace {

constexpr uint32_t kFramework = 0x83D945EC;  // u32: the MemoryFramework
constexpr uint32_t kCategories = 0x111C4;    // its 128 categories, 0x200 bytes each
constexpr uint32_t kAllocators = 0xC, kAllocator = 0x10;  // a category: how many, u32 each
constexpr uint32_t kPage = 0x10000;

std::mutex g_mutex;
std::unordered_map<uint32_t, uint32_t> g_blocks;  // address -> the category it was borrowed from, 0 outside the pools
std::atomic<uint32_t> g_count{0};
thread_local bool t_no_room = false;  // sub_82713A70 was reached in this thread's request

uint32_t TestSize() {
  static const uint32_t n = [] {
    const char* v = std::getenv("NHL_TEST_FULL_POOL");
    return v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u;
  }();
  return n;
}

// Another pool's allocator serves it (r3 the allocator, r4 its parameters in a category that uses it, r5 size, r6 flags,
// r7 align, r8 offset: the walk's own call). 0: none has room. The game's free asks every allocator whose a block is.
uint32_t Borrow(PPCContext& outer, uint8_t* base, uint32_t category, uint32_t size, uint32_t align, uint32_t* from) {
  const uint32_t framework = REX_LOAD_U32(kFramework);
  if (!framework) return 0;
  uint32_t tried[32];
  size_t n = 0;
  auto seen = [&](uint32_t a) { return std::find(tried, tried + n, a) != tried + n; };
  for (uint32_t i = 0; i < std::min(REX_LOAD_U32(category + kAllocators), 8u) && n < 32; ++i)
    tried[n++] = REX_LOAD_U32(category + kAllocator + 4 * i);
  // The largest first would need their statistics: in the framework's order, which is stable on every copy.
  for (uint32_t c = 0; c < 128; ++c) {
    const uint32_t other = framework + kCategories + 0x200 * c;
    const uint32_t count = REX_LOAD_U32(other + kAllocators);
    if (count > 8) continue;
    for (uint32_t i = 0; i < count && n < 32; ++i) {
      const uint32_t allocator = REX_LOAD_U32(other + kAllocator + 4 * i);
      if (allocator < 0xA0000000u || seen(allocator)) continue;  // the GPU reads physical memory only
      tried[n++] = allocator;
      const uint32_t vtable = REX_LOAD_U32(allocator), fn = vtable >= 0x82000000u && vtable < 0x82400000u ? REX_LOAD_U32(vtable + 0x14) : 0;
      if (fn - uint32_t(REX_CODE_BASE) >= uint32_t(REX_CODE_SIZE) || (fn & 3)) continue;
      PPCContext c2 = outer;
      c2.r1.u64 = (outer.r1.u32 - 192u) & ~15u;
      c2.r3.u64 = allocator;
      c2.r4.u64 = other + 0x38 + 40 * i;
      c2.r5.u64 = size;
      c2.r6.u64 = 0;
      c2.r7.u64 = align;
      c2.r8.u64 = 0;
      {
        PPCContext& ctx = c2;
        REX_CALL_INDIRECT_FUNC(fn);
      }
      if (c2.r3.u32) {
        *from = other;
        return c2.r3.u32;
      }
    }
  }
  return 0;
}

// GPU resources need physical pages. CPU-only scratch space can use guest virtual pages.
uint32_t Outside(uint32_t size, uint32_t align, bool physical) {
  const uint32_t bytes = (size + kPage - 1) & ~(kPage - 1);
#ifdef __APPLE__
  auto at = REX_GUEST_MEMORY()->Allocate(bytes, std::max(align, kPage),
      rex::kernel::GuestProtect::kReadWrite, physical ? rex::kernel::GuestHeap::kPhysical : rex::kernel::GuestHeap::kTitle);
  return at ? *at : 0;
#else
  auto* heap = REX_KERNEL_MEMORY()->LookupHeapByType(physical, kPage);
  uint32_t at = 0;
  if (!heap || !heap->Alloc(bytes, std::max(align, kPage), rex::memory::kMemoryAllocationReserve | rex::memory::kMemoryAllocationCommit,
                            rex::memory::kMemoryProtectRead | rex::memory::kMemoryProtectWrite, true, &at))
    return 0;
  return at;
#endif
}

std::string Name(uint8_t* base, uint32_t category) {
  std::string name;
  for (uint32_t i = 0; i < 24; ++i) {
    const char c = char(REX_LOAD_U8(category + 0x1E0 + i));
    if (c < 0x20 || c > 0x7E) break;
    name += c;
  }
  return name;
}

size_t TrackBlock(uint32_t at, uint32_t from) {
  std::lock_guard lock(g_mutex);
  g_blocks[at] = from;
  g_count.store(uint32_t(g_blocks.size()), std::memory_order_release);
  return g_blocks.size();
}

uint32_t Serve(PPCContext& ctx, uint8_t* base, uint32_t category, uint32_t size, uint32_t align) {
  if (!size || size > (64u << 20)) return 0;
  uint32_t from = 0, at = Borrow(ctx, base, category, size, align ? align : 16, &from);
  if (!at) at = Outside(size, align, true);
  const size_t blocks = at ? TrackBlock(at, from) : 0;
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 40) {
    const std::string name = Name(base, category);
    if (at) REXLOG_WARN("[heap] no room in {} for {} bytes: {} at {:08X} ({} such blocks)", name, size,
                        from ? "borrowed from " + Name(base, from) : "outside the pools", at, blocks);
    else REXLOG_ERROR("[heap] no room for {} bytes in {}, nor in any other pool", size, name);
  }
  return at;
}

}  // namespace

HeapBlock HeapOverflowForget(uint32_t address) {
  if (!g_count.load(std::memory_order_acquire)) return HeapBlock::kPool;
  std::lock_guard lock(g_mutex);
  const auto it = g_blocks.find(address);
  if (it == g_blocks.end()) return HeapBlock::kPool;
  const uint32_t from = it->second;
  g_blocks.erase(it);
  g_count.store(uint32_t(g_blocks.size()), std::memory_order_release);
  if (from) return HeapBlock::kBorrowed;
#ifdef __APPLE__
  (void)REX_GUEST_MEMORY()->Free(address);
#else
  REX_KERNEL_MEMORY()->LookupHeap(address)->Release(address);
#endif
  return HeapBlock::kFreed;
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

extern "C" REX_FUNC(sub_82713A70) {
  const uint32_t s = ctx.r3.u32;
  if (s >= 0x40000000u && !(s & 3)) {
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 64)
      REXLOG_WARN("[oom] allocation failed: {} bytes '{}' category '{}' (lr {:08X})", REX_LOAD_U32(s + 8),
                  GuestString(base, REX_LOAD_U32(s + 4), 96), GuestString(base, REX_LOAD_U32(s), 32), uint32_t(ctx.lr));
  }
  t_no_room = true;
}

extern "C" REX_FUNC(sub_827136F8) {
  const uint32_t category = ctx.r3.u32, size = ctx.r4.u32, align = ctx.r7.u32;
  t_no_room = false;
  // Re-entering Threes leaves the 7 MiB ION arena fragmented. Keep the
  // segmented loader's staging buffer and large Apt VM allocations out of
  // both that arena and the physical pool needed for the next rink. Never
  // redirect the actual package data (82821B10), which can contain GPU art.
  const bool readBuffer = ctx.lr == 0x82821D7C && size == kPage;
  const bool movieHeap = ctx.lr == 0x825AEDF0 && size >= kPage && size <= (4u << 20);
  if ((readBuffer || movieHeap) && (nhl::threes::Selecting() || nhl::online::ArcadeThrees()) &&
      Name(base, category) == "ION") {
    if (const uint32_t at = Outside(size, align, false)) {
      TrackBlock(at, 0);
      ctx.r3.u64 = at;
      return;
    }
  }
  if (TestSize() && size >= TestSize() && Name(base, category) == "RENDER") {
    if (const uint32_t at = Serve(ctx, base, category, size, align)) {
      ctx.r3.u64 = at;
      return;
    }
  }
  AllocationWalkBody(ctx, base);
  if (!ctx.r3.u32 && t_no_room) ctx.r3.u64 = Serve(ctx, base, category, size, align);
}

extern "C" REX_FUNC(sub_827135E8) {
  const uint32_t category = ctx.r3.u32, size = ctx.r4.u32;
  t_no_room = false;
  __imp__sub_827135E8(ctx, base);
  if (!ctx.r3.u32 && t_no_room) ctx.r3.u64 = Serve(ctx, base, category, size, 0);
}

// The category's own free (r4): it asks its own allocators only, so a borrowed block goes to the other free
// (sub_82714390, heap_guard.cpp), which asks them all.
extern "C" REX_FUNC(sub_82713890) {
  switch (HeapOverflowForget(ctx.r4.u32)) {
    case HeapBlock::kFreed: return;
    case HeapBlock::kBorrowed:
      ctx.r3.u64 = ctx.r4.u64;
      return sub_82714390(ctx, base);
    case HeapBlock::kPool: return __imp__sub_82713890(ctx, base);
  }
}
