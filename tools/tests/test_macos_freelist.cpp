// Failure modes: two consumers own a node, the next link points outside the
// pool, a cycle or a lost node at drain, a stuck worker, or a bad exchange.
// Run with a deadline. Use the actual game routines with a private list.
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#include "generated/default/nhllegacy_init.h"

int main() {
  alignas(64) uint8_t storage[8192]{};
  auto* base = storage;
  constexpr u32 kNodes = 12, kStride = 64, kHead = 512, kLink = 20, kPool = 1024;
  std::atomic<bool> busy[kNodes + 1]{}, fail{}, start{};
  // Reserve index zero as the null link. With twice as many nodes as
  // workers, an empty list during the run also means a node was lost.
  auto push = [&](PPCContext& c, u32 node) {
    c.r3.u64 = kHead;
    c.r4.u64 = node;
    c.r5.u64 = kLink;
    sub_827009A8(c, base);
  };
  PPCContext c{};
  for (u32 index = 1; index <= kNodes; index++) push(c, index * kStride + kPool);

  std::vector<std::thread> threads;
  for (int i = 0; i < 6; i++) {
    threads.emplace_back([&] {
      PPCContext ctx{};
      while (!start.load()) std::this_thread::yield();
      for (int n = 0; n < 150000 && !fail.load(); ++n) {
        ctx.r3.u64 = kHead;
        ctx.r4.u64 = kLink;
        sub_827009C8(ctx, base);
        u32 node = ctx.r3.u32, index = (node - kPool) / kStride;
        if (node % kStride || !index || index > kNodes || busy[index].exchange(true)) {
          fail = true;
          break;
        }
        if (REX_LOAD_U32(node + kLink)) fail = true;
        busy[index] = false;
        push(ctx, node);
      }
    });
  }
  start = true;
  for (auto& t : threads) t.join();

  // Detach the list and require each original node exactly once.
  c.r3.u64 = kHead;
  sub_82700A10(c, base);
  u32 node = c.r3.u32;
  u32 count = 0;
  while (node && count < kNodes) {
    u32 index = (node - kPool) / kStride;
    if (node % kStride || !index || index > kNodes || busy[index].exchange(true)) {
      fail = true;
      break;
    }
    ++count;
    node = REX_LOAD_U32(node + kLink);
  }
  bool ok = !fail && !node && count == kNodes && !REX_LOAD_U32(kHead);
  printf("%s: nodes recovered %u/%u, invalid or duplicate ownership %d\n", ok ? "PASS" : "FAIL", count,
         kNodes, int(fail.load()));
  return !ok;
}
