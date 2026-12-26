// Lock-free ABA-immune atomics in the game allocator (NHL_FREELIST_LOCK=global = old path).
//
// The game wraps every lwarx/stwcx. in mfmsr; mtmsrd r13; ...; mtmsrd (the 360's
// interlocked idiom: interrupts off on this hardware thread, so it is not preempted
// while it holds a reservation). The Windows codegen turns mtmsrd r13 into the SDK's one global
// recursive mutex, and stwcx. into a compare-and-swap on the value it loaded
// (rexglue-sdk src/codegen/builders/helpers.h emitAtomicStoreConditional). On the
// console mtmsrd excludes nothing on the other five hardware threads, so guest code can
// only rely on each lwarx/stwcx. pair being atomic. A value CAS is that, except for ABA:
// the value going A -> B -> A between the load and the CAS, which a real reservation
// would catch. That only matters when the stored value depends on memory read inside
// the section.
//
// A scan of all 802 lwarx/ldarx sections in the generated code (all of them under
// mtmsrd r13) found exactly one that loads memory inside the section: the free-list pop
// sub_827009C8 (it reads head->next). Every other section stores a value computed from
// registers and the loaded value, so a lone value CAS is exact for it; the free-list
// push sub_827009A8 also stores node->next, but into the node it owns.
//
// The pop stays under the global lock. While it holds it, no other locked section can
// remove a node, the lock-free counters below never touch a list head, and the
// lock-free pushes can only put new nodes on top: a node on the list cannot be pushed
// again unless the game frees it twice. So the head never
// returns to the value the pop loaded, a changed head fails the pop's CAS and it
// retries, as before. The hooks below are the generated functions with the
// REX_ENTER/LEAVE_GLOBAL_LOCK lines removed; registers, MSR and memory effects are the
// same, so only thread timing changes:
//   sub_827009A8  free-list push (head, node, next offset)
//   sub_82700908  refcount +1/-1 at obj+4; at zero, tail-calls sub_826FE778
//   sub_82700C20  pop wrapper: pop (still locked) or refill, then count +1 at pool+288
//   sub_826FDB20  count +1 at [r4+4]+32, then fills a handle
//   sub_826FE700  push onto a 64-bit tagged list head (tag:hi, node:lo)
// Left locked: the pop, the exchange-to-0 sub_82700A10 (it removes nodes), and the
// other sections of this allocator (sub_827005B8, sub_826FE778, sub_826FDBC8), which
// would need their whole bodies copied.

#include <atomic>
#include <cstdlib>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#ifdef __APPLE__
#include <mutex>
#define compare Compare
#endif

namespace {

#ifdef __APPLE__
// The Metal SDK's REX_ENTER_GLOBAL_LOCK only updates the guest MSR. A
// second worker can pop A and B and return A while the first still has
// A->next == B cached. Its CAS would then reissue the in-use B. Serialize
// the three operations on each head, including the load of the next link.
// These are leaf functions. Never hold a lock over a refill or a job.
std::mutex& ListLock(uint32_t head) {
  static std::mutex locks[64];
  return locks[((head >> 2) ^ (head >> 8)) % 64];
}
#endif

bool GlobalLock() {
  static const bool on = [] {
    const char* e = std::getenv("NHL_FREELIST_LOCK");
    const bool v = e && std::strcmp(e, "global") == 0;
#ifdef __APPLE__
    REXLOG_INFO("[freelist] list operations locked by head, {} counters", v ? "original" : "lock-free");
#else
    REXLOG_INFO("[freelist] {}", v ? "push/counters under the global lock (NHL_FREELIST_LOCK=global)"
                                   : "push/counters lock-free, pop under the global lock");
#endif
    return v;
  }();
  return on;
}

}  // namespace

#ifdef __APPLE__
REX_HOOK_RAW(sub_827009C8) {
  std::lock_guard lock(ListLock(ctx.r3.u32));
  __imp__sub_827009C8(ctx, base);
}

REX_HOOK_RAW(sub_82700A10) {
  std::lock_guard lock(ListLock(ctx.r3.u32));
  __imp__sub_82700A10(ctx, base);
}
#endif

REX_HOOK_RAW(sub_827009A8) {
#ifdef __APPLE__
  std::lock_guard lock(ListLock(ctx.r3.u32));
  return __imp__sub_827009A8(ctx, base);
#else
  if (GlobalLock()) return __imp__sub_827009A8(ctx, base);
  uint32_t ea{};
loc_827009A8:
  // mfmsr r10
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r10.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // lwarx r8,0,r3
  ea = ctx.r3.u32;
  ctx.reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
  ctx.r8.u64 = __builtin_bswap32(ctx.reserved.u32);
  // stwx r8,r5,r4
  REX_STORE_U32(ctx.r5.u32 + ctx.r4.u32, ctx.r8.u32);
  // stwcx. r4,0,r3
  ea = ctx.r3.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s32, __builtin_bswap32(ctx.r4.s32));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r10,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r10.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x827009a8
  if (!ctx.cr0.eq) goto loc_827009A8;
  // blr
  return;
#endif
}

REX_HOOK_RAW(sub_82700908) {
  if (GlobalLock()) return __imp__sub_82700908(ctx, base);
  uint32_t ea{};
  // clrlwi. r11,r4,24
  ctx.r11.u64 = ctx.r4.u32 & 0xFF;
  ctx.cr0.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);
  // addi r11,r3,4
  ctx.r11.s64 = ctx.r3.s64 + 4;
  // beq 0x82700934
  if (ctx.cr0.eq) goto loc_82700934;
loc_82700914:
  // mfmsr r9
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r9.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // lwarx r10,0,r11
  ea = ctx.r11.u32;
  ctx.reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
  ctx.r10.u64 = __builtin_bswap32(ctx.reserved.u32);
  // addi r10,r10,1
  ctx.r10.s64 = ctx.r10.s64 + 1;
  // stwcx. r10,0,r11
  ea = ctx.r11.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s32, __builtin_bswap32(ctx.r10.s32));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r9,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r9.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x82700914
  if (!ctx.cr0.eq) goto loc_82700914;
  // blr
  return;
loc_82700934:
  // mfmsr r9
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r9.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // lwarx r10,0,r11
  ea = ctx.r11.u32;
  ctx.reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
  ctx.r10.u64 = __builtin_bswap32(ctx.reserved.u32);
  // addi r10,r10,-1
  ctx.r10.s64 = ctx.r10.s64 + -1;
  // stwcx. r10,0,r11
  ea = ctx.r11.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s32, __builtin_bswap32(ctx.r10.s32));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r9,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r9.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x82700934
  if (!ctx.cr0.eq) goto loc_82700934;
  // mr r11,r10
  ctx.r11.u64 = ctx.r10.u64;
  // cmplwi cr6,r10,0
  ctx.cr6.compare<uint32_t>(ctx.r10.u32, 0, ctx.xer);
  // bnelr cr6
  if (!ctx.cr6.eq) return;
  // mr r4,r3
  ctx.r4.u64 = ctx.r3.u64;
  // addi r3,r3,8
  ctx.r3.s64 = ctx.r3.s64 + 8;
  // b 0x826fe778
  sub_826FE778(ctx, base);
  return;
}

REX_HOOK_RAW(sub_82700C20) {
  if (GlobalLock()) return __imp__sub_82700C20(ctx, base);
  uint32_t ea{};
  // mflr r12
  ctx.r12.u64 = ctx.lr;
  // stw r12,-8(r1)
  REX_STORE_U32(ctx.r1.u32 + -8, ctx.r12.u32);
  // std r30,-24(r1)
  REX_STORE_U64(ctx.r1.u32 + -24, ctx.r30.u64);
  // std r31,-16(r1)
  REX_STORE_U64(ctx.r1.u32 + -16, ctx.r31.u64);
  // stwu r1,-112(r1)
  ea = -112 + ctx.r1.u32;
  REX_STORE_U32(ea, ctx.r1.u32);
  ctx.r1.u32 = ea;
  // mr r31,r3
  ctx.r31.u64 = ctx.r3.u64;
  // mr r30,r4
  ctx.r30.u64 = ctx.r4.u64;
loc_82700C3C:
  // mr r3,r31
  ctx.r3.u64 = ctx.r31.u64;
  // lwz r4,280(r31)
  ctx.r4.u64 = REX_LOAD_U32(ctx.r31.u32 + 280);
  // bl 0x827009c8
  ctx.lr = 0x82700C48;
  sub_827009C8(ctx, base);
  // cmplwi r3,0
  ctx.cr0.compare<uint32_t>(ctx.r3.u32, 0, ctx.xer);
  // bne 0x82700c88
  if (!ctx.cr0.eq) goto loc_82700C88;
  // clrlwi. r11,r30,24
  ctx.r11.u64 = ctx.r30.u32 & 0xFF;
  ctx.cr0.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);
  // bne 0x82700c64
  if (!ctx.cr0.eq) goto loc_82700C64;
  // lwz r11,292(r31)
  ctx.r11.u64 = REX_LOAD_U32(ctx.r31.u32 + 292);
  // cmplwi cr6,r11,0
  ctx.cr6.compare<uint32_t>(ctx.r11.u32, 0, ctx.xer);
  // bne cr6,0x82700c74
  if (!ctx.cr6.eq) goto loc_82700C74;
loc_82700C64:
  // mr r3,r31
  ctx.r3.u64 = ctx.r31.u64;
  // lwz r4,276(r31)
  ctx.r4.u64 = REX_LOAD_U32(ctx.r31.u32 + 276);
  // bl 0x82700ae0
  ctx.lr = 0x82700C70;
  sub_82700AE0(ctx, base);
  // b 0x82700c3c
  goto loc_82700C3C;
loc_82700C74:
  // lwz r3,296(r31)
  ctx.r3.u64 = REX_LOAD_U32(ctx.r31.u32 + 296);
  // mtctr r11
  ctx.ctr.u64 = ctx.r11.u64;
  // bctrl
  ctx.lr = 0x82700C80;
  REX_CALL_INDIRECT_FUNC(ctx.ctr.u32);
  // li r30,1
  ctx.r30.s64 = 1;
  // b 0x82700c3c
  goto loc_82700C3C;
loc_82700C88:
  // li r11,1
  ctx.r11.s64 = 1;
  // addi r7,r31,288
  ctx.r7.s64 = ctx.r31.s64 + 288;
loc_82700C90:
  // mfmsr r8
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r8.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // lwarx r10,0,r7
  ea = ctx.r7.u32;
  ctx.reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
  ctx.r10.u64 = __builtin_bswap32(ctx.reserved.u32);
  // add r9,r11,r10
  ctx.r9.u64 = ctx.r11.u64 + ctx.r10.u64;
  // stwcx. r9,0,r7
  ea = ctx.r7.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s32, __builtin_bswap32(ctx.r9.s32));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r8,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r8.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x82700c90
  if (!ctx.cr0.eq) goto loc_82700C90;
  // addi r1,r1,112
  ctx.r1.s64 = ctx.r1.s64 + 112;
  // lwz r12,-8(r1)
  ctx.r12.u64 = REX_LOAD_U32(ctx.r1.u32 + -8);
  // mtlr r12
  ctx.lr = ctx.r12.u64;
  // ld r30,-24(r1)
  ctx.r30.u64 = REX_LOAD_U64(ctx.r1.u32 + -24);
  // ld r31,-16(r1)
  ctx.r31.u64 = REX_LOAD_U64(ctx.r1.u32 + -16);
  // blr
  return;
}

REX_HOOK_RAW(sub_826FDB20) {
  if (GlobalLock()) return __imp__sub_826FDB20(ctx, base);
  uint32_t ea{};
  // lwz r11,4(r4)
  ctx.r11.u64 = REX_LOAD_U32(ctx.r4.u32 + 4);
  // addi r11,r11,32
  ctx.r11.s64 = ctx.r11.s64 + 32;
loc_826FDB28:
  // mfmsr r9
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r9.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // lwarx r10,0,r11
  ea = ctx.r11.u32;
  ctx.reserved.u32 = *(uint32_t*)REX_RAW_ADDR(ea);
  ctx.r10.u64 = __builtin_bswap32(ctx.reserved.u32);
  // addi r10,r10,1
  ctx.r10.s64 = ctx.r10.s64 + 1;
  // stwcx. r10,0,r11
  ea = ctx.r11.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint32_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s32, __builtin_bswap32(ctx.r10.s32));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r9,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r9.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x826fdb28
  if (!ctx.cr0.eq) goto loc_826FDB28;
  // lis r9,-32768
  ctx.r9.s64 = -2147483648;
  // lwz r10,4(r4)
  ctx.r10.u64 = REX_LOAD_U32(ctx.r4.u32 + 4);
  // li r11,0
  ctx.r11.s64 = 0;
  // ori r9,r9,1
  ctx.r9.u64 = ctx.r9.u64 | 1;
  // stw r11,4(r3)
  REX_STORE_U32(ctx.r3.u32 + 4, ctx.r11.u32);
  // stw r9,0(r3)
  REX_STORE_U32(ctx.r3.u32 + 0, ctx.r9.u32);
  // std r11,16(r3)
  REX_STORE_U64(ctx.r3.u32 + 16, ctx.r11.u64);
  // stw r10,8(r3)
  REX_STORE_U32(ctx.r3.u32 + 8, ctx.r10.u32);
  // blr
  return;
}

REX_HOOK_RAW(sub_826FE700) {
  if (GlobalLock()) return __imp__sub_826FE700(ctx, base);
  uint32_t ea{};
  // clrldi r10,r4,32
  ctx.r10.u64 = ctx.r4.u64 & 0xFFFFFFFF;
loc_826FE704:
  // ld r9,0(r3)
  ctx.r9.u64 = REX_LOAD_U64(ctx.r3.u32 + 0);
  // ld r11,0(r4)
  ctx.r11.u64 = REX_LOAD_U64(ctx.r4.u32 + 0);
  // rotlwi r8,r9,0
  ctx.r8.u64 = __builtin_rotateleft32(ctx.r9.u32, 0);
  // rldicl r11,r11,32,32
  ctx.r11.u64 = __builtin_rotateleft64(ctx.r11.u64, 32) & 0xFFFFFFFF;
  // rldimi r8,r11,32,0
  ctx.r8.u64 = (__builtin_rotateleft64(ctx.r11.u64, 32) & 0xFFFFFFFF00000000) | (ctx.r8.u64 & 0xFFFFFFFF);
  // std r8,0(r4)
  REX_STORE_U64(ctx.r4.u32 + 0, ctx.r8.u64);
  // lwsync
  // rldicr r11,r9,0,31
  ctx.r11.u64 = __builtin_rotateleft64(ctx.r9.u64, 0) & 0xFFFFFFFF00000000;
  // or r11,r11,r10
  ctx.r11.u64 = ctx.r11.u64 | ctx.r10.u64;
loc_826FE728:
  // mfmsr r7
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.r7.u64 = REX_CHECK_GLOBAL_LOCK();
  // mtmsrd r13,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r13.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // ldarx r8,0,r3
  ea = ctx.r3.u32;
  ctx.reserved.u64 = *(uint64_t*)REX_RAW_ADDR(ea);
  ctx.r8.u64 = __builtin_bswap64(ctx.reserved.u64);
  // cmpd cr6,r8,r9
  ctx.cr6.compare<int64_t>(ctx.r8.s64, ctx.r9.s64, ctx.xer);
  // bne cr6,0x826fe74c
  if (!ctx.cr6.eq) goto loc_826FE74C;
  // stdcx. r11,0,r3
  ea = ctx.r3.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint64_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s64, __builtin_bswap64(ctx.r11.s64));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r7,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r7.u32 & 0x8020) | (ctx.msr & ~0x8020);
  // bne 0x826fe728
  if (!ctx.cr0.eq) goto loc_826FE728;
  // b 0x826fe754
  goto loc_826FE754;
loc_826FE74C:
  // stdcx. r8,0,r3
  ea = ctx.r3.u32;
  ctx.cr0.lt = 0;
  ctx.cr0.gt = 0;
  ctx.cr0.eq = __sync_bool_compare_and_swap(reinterpret_cast<uint64_t*>(REX_RAW_ADDR(ea)), ctx.reserved.s64, __builtin_bswap64(ctx.r8.s64));
  ctx.cr0.so = ctx.xer.so;
  // mtmsrd r7,1
  std::atomic_thread_fence(std::memory_order_seq_cst);
  ctx.msr = (ctx.r7.u32 & 0x8020) | (ctx.msr & ~0x8020);
loc_826FE754:
  // mr r11,r8
  ctx.r11.u64 = ctx.r8.u64;
  // cmpld cr6,r8,r9
  ctx.cr6.compare<uint64_t>(ctx.r8.u64, ctx.r9.u64, ctx.xer);
  // li r11,1
  ctx.r11.s64 = 1;
  // beq cr6,0x826fe768
  if (ctx.cr6.eq) goto loc_826FE768;
  // li r11,0
  ctx.r11.s64 = 0;
loc_826FE768:
  // clrlwi. r11,r11,24
  ctx.r11.u64 = ctx.r11.u32 & 0xFF;
  ctx.cr0.compare<int32_t>(ctx.r11.s32, 0, ctx.xer);
  // beq 0x826fe704
  if (ctx.cr0.eq) goto loc_826FE704;
  // blr
  return;
}
