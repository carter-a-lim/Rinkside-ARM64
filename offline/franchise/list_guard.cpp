#if defined(__APPLE__)
#include <rex/memory/virtual_memory.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <atomic>
#include <cstdlib>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/guard_helpers.h"

// A successful region query can race a free, even on a cache miss.
static bool ReadListWord(uint8_t* base, uint32_t guest, uint32_t& word) {
#if defined(_WIN32)
  __try {
#endif
    word = REX_LOAD_U32(guest);
    return true;
#if defined(_WIN32)
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                               : EXCEPTION_CONTINUE_SEARCH) {
    return false;
  }
#endif
}

// --- A list's last element (offline 32-team league menus, 0.30.0: koi) ---
// sub_827992A8(list), a list container's vtable +56: the first node at list +4, each node's next at
// node +4; answers the last node's +12, or 0 when the list is empty. A container iterator calls it
// (sub_8279ECD8's bctrl 0x8279F0B4) and already handles 0 (its status 21). One report read a node's
// next of 01000000, unmapped memory, so the list had been overwritten or freed: an access violation
// reading guest 01000004. A link into unmapped memory now ends the walk with 0 and logs the list and
// the link (to find who corrupts it). Cache a few readable regions for a short burst of walks.
// NHL_LIST_GUARD=0 turns it off; NHL_TEST_BAD_LIST_LINK=<n> (rig): the n-th walk from that iterator
// (return 0x8279F0B8) of a list with a node sees a link of 01000000.
REX_EXTERN(__imp__sub_827992A8);
extern "C" REX_FUNC(sub_827992A8) {
  static const bool guard = !nhl::guards::Env("NHL_LIST_GUARD", '0');
  static const int test = [] { const char* v = std::getenv("NHL_TEST_BAD_LIST_LINK"); return v ? std::atoi(v) : 0; }();
  if (!guard) {
    __imp__sub_827992A8(ctx, base);
    return;
  }
  // The list header and nodes can alternate between different regions. Keeping
  // only the last one makes almost every link a system call on large rosters.
  // Keep ranges only (never nodes or results) and periodically recheck them.
  struct Region { uintptr_t lo, hi; };
  struct Regions {
    Region entries[8]{};
    unsigned cursor = 0;
    uint8_t walks = 0;
  };
  static thread_local Regions recent;
  if (++recent.walks == 0) recent = {};
  auto readable = [&](uint32_t guest) {
    const uintptr_t host = uintptr_t(base + guest + REX_PHYS_HOST_OFFSET(guest));
    for (const auto& range : recent.entries)
      if (host >= range.lo && host + 4 <= range.hi) return true;
    uintptr_t lo, hi;
#if defined(__APPLE__)
    // On Darwin the SDK reports the bytes remaining from the queried address.
    size_t remaining = 0;
    rex::memory::PageAccess access{};
    if (!rex::memory::QueryProtect(reinterpret_cast<void*>(host), remaining, access) ||
        access == rex::memory::PageAccess::kNoAccess)
      return false;
    lo = host;
    hi = host + remaining;
#else
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(host), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;
    lo = uintptr_t(mbi.BaseAddress);
    hi = lo + mbi.RegionSize;
#endif
    if (host + 4 > hi) return false;
    recent.entries[recent.cursor++ % 8] = {lo, hi};
    return true;
  };
  const uint32_t list = ctx.r3.u32;
  {
    static std::atomic<bool> first{false};
    if (!first.load(std::memory_order_relaxed) && !first.exchange(true))
      REXLOG_INFO("[null-guard] list last-element guard first walked a list (from {:08X})", uint32_t(ctx.lr));
  }
  if (!readable(list + 4)) {
    __imp__sub_827992A8(ctx, base);  // not a list we can vouch for: as before
    return;
  }
  uint32_t node;
  if (!ReadListWord(base, list + 4, node)) {
    recent = {};
    ctx.r3.u64 = 0;
    return;
  }
  bool injected = false;
  if (uint32_t(ctx.lr) == 0x8279F0B8) {
    static std::atomic<bool> seen{false};
    if (!seen.load(std::memory_order_relaxed) && !seen.exchange(true))
      REXLOG_INFO("[null-guard] list last-element first asked by the container iterator (list {:08X})", list);
  }
  if (node && test > 0 && uint32_t(ctx.lr) == 0x8279F0B8) {  // the reports' caller, which handles 0
    static std::atomic<int> walks{0};
    injected = walks.fetch_add(1) + 1 == test;
  }
  int steps = 0;
  while (node) {
    uint32_t next = 0;
    const bool ok = !injected && (node & 3) == 0 && readable(node + 4) &&
                    ReadListWord(base, node + 4, next);
    const bool bad_next = injected || (ok && next && ((next & 3) || !readable(next + 4)));
    if (!ok || bad_next) {
      recent = {};
      uint32_t vtable = 0;
      if (readable(list)) ReadListWord(base, list, vtable);
      static std::atomic<int> logged{0};
      if (logged.fetch_add(1) < 8)
        REXLOG_WARN("[null-guard] list {:08X} (vtable {:08X}, from {:08X}): node {} {:08X} links to {:08X}, unmapped{}; "
                    "answered no last element",
                    list, vtable, uint32_t(ctx.lr), steps, node, injected ? 0x01000000u : next,
                    injected ? " (test)" : "");
      ctx.r3.u64 = 0;
      return;
    }
    if (!next) break;
    node = next;
    ++steps;
  }
  ctx.r10.u64 = node;
  ctx.r11.u64 = 0;
  ctx.r3.u64 = node ? node + 12 : 0;
}
