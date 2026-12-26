// NHL_CP_PROF=1: sampling profiler of the GPU command-processor thread, the
// thread that turns the guest's PM4 command stream into Vulkan work and is the
// bottleneck in gameplay (documentation/renderer.md 3.2, perf notes).
//
// Every 250 us the sampler suspends the registered thread, takes its context and
// walks up to kDepth frames with the x64 unwind data (RtlVirtualUnwind), then
// resumes it. Frames are keyed by function start, so a function counts once per
// sample however many of its instructions are hit. Every 10 s it logs the top
// functions by self samples (the leaf) and by inclusive samples (anywhere on the
// walked stack), with names from the PDBs ([cp-prof] lines). Use the dev build
// (RelWithDebInfo, rexruntimerd.dll + .pdb) so names resolve.
#include "shared/diagnostics/cp_prof.h"

// The stack walk below is x64-only (RtlVirtualUnwind over CONTEXT.Rip/Rsp/Rbp);
// on ARM64 (and non-Windows) the profiler is a no-op.
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <rex/logging.h>

#include "shared/diagnostics/dev_watch.h"

namespace nhl::dev {
namespace {

constexpr int kDepth = 12;
std::atomic<DWORD> g_tid{0};
alignas(16) uint8_t g_stack[64 * 1024];  // snapshot of the sampled thread's stack top

// One unwind step; false if it faulted (a garbage frame read outside the copy).
// Kept apart: __try cannot share a function with C++ objects that unwind.
bool SafeUnwind(DWORD64 image, PRUNTIME_FUNCTION f, CONTEXT* c) {
  void* handler_data = nullptr;
  DWORD64 establisher = 0;
  __try {
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c->Rip, f, c, &handler_data, &establisher, nullptr);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return true;
}

// Function start for an instruction address (unwind data), or the address itself.
uint64_t FunctionKey(uint64_t pc) {
  DWORD64 image = 0;
  if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(pc, &image, nullptr)) return image + f->BeginAddress;
  return pc;
}

void Sampler() {
  HANDLE process = GetCurrentProcess();
  {
    std::lock_guard lock(DbgHelpMutex());
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
  }
  HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_tid.load());
  if (!h) return;
  std::unordered_map<uint64_t, uint64_t> self, incl;
  uint64_t samples = 0, idle = 0;
  auto last = std::chrono::steady_clock::now();
  uint64_t frames[kDepth];
  for (;;) {
    std::this_thread::sleep_for(std::chrono::microseconds(250));
    if (SuspendThread(h) == DWORD(-1)) continue;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    size_t copied = 0;
    const bool got = GetThreadContext(h, &c);
    if (got && c.Rsp) {
      // While paused, only copy the top of the stack: no call that can take a
      // lock (RtlLookupFunctionEntry can; it deadlocked the game when the paused
      // thread held it). The stack region stays committed, so memcpy is safe.
      MEMORY_BASIC_INFORMATION mbi{};
      if (VirtualQuery(reinterpret_cast<void*>(c.Rsp), &mbi, sizeof(mbi))) {
        const uint64_t end = uint64_t(mbi.BaseAddress) + mbi.RegionSize;
        copied = size_t(std::min<uint64_t>(sizeof(g_stack), end - c.Rsp));
        std::memcpy(g_stack, reinterpret_cast<void*>(c.Rsp), copied);
      }
    }
    ResumeThread(h);
    int n = 0;
    if (got && copied >= 64) {
      // Unwind on the copy: rebase rsp (and rbp when it points into the copied
      // range) so RtlVirtualUnwind reads the snapshot, not the live stack.
      const uint64_t real = c.Rsp, copy = reinterpret_cast<uint64_t>(g_stack);
      auto in_copy = [&](uint64_t a) { return a >= copy && a + 16 <= copy + copied; };
      c.Rsp = copy;
      if (c.Rbp >= real && c.Rbp < real + copied) c.Rbp = copy + (c.Rbp - real);
      for (; n < kDepth && c.Rip; ++n) {
        frames[n] = c.Rip;
        if (!in_copy(c.Rsp)) { ++n; break; }
        DWORD64 image = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (!f) {  // leaf without unwind data (only trusted at the top frame): return address at [rsp]
          if (n > 0) { ++n; break; }
          c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
          c.Rsp += 8;
          continue;
        }
        if (!SafeUnwind(image, f, &c)) {
          ++n;
          break;
        }
        if (c.Rbp >= real && c.Rbp < real + copied) c.Rbp = copy + (c.Rbp - real);
      }
    }
    if (n > kDepth) n = kDepth;
    // Count only after resuming: the maps allocate, and the paused thread may
    // hold the heap lock.
    if (n == 0) {
      ++idle;
      continue;
    }
    ++samples;
    ++self[FunctionKey(frames[0])];
    std::unordered_set<uint64_t> seen;
    for (int i = 0; i < n; ++i) {
      const uint64_t k = FunctionKey(frames[i]);
      if (seen.insert(k).second) ++incl[k];
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(10)) continue;
    last = now;
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    static std::unordered_map<uint64_t, std::string> names;
    auto name_of = [&](uint64_t a) -> const std::string& {
      auto it = names.find(a);
      if (it != names.end()) return it->second;
      auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
      sym->SizeOfStruct = sizeof(SYMBOL_INFO);
      sym->MaxNameLen = 255;
      DWORD64 disp = 0;
      std::lock_guard lock(DbgHelpMutex());
      std::string s = SymFromAddr(process, a, &disp, sym) ? std::string(sym->Name) : "?";
      if (s == "?") {
        char hex[32];
        std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(a));
        s = hex;
      }
      return names.emplace(a, std::move(s)).first->second;
    };
    auto dump = [&](const char* what, const std::unordered_map<uint64_t, uint64_t>& m) {
      std::vector<std::pair<uint64_t, uint64_t>> v;
      for (auto& [k, cnt] : m) v.emplace_back(cnt, k);
      std::sort(v.rbegin(), v.rend());
      for (size_t i = 0; i < v.size() && i < 45; ++i)
        REXLOG_INFO("[cp-prof] {} {:6.2f}% {:8} {}", what, 100.0 * double(v[i].first) / double(samples), v[i].first,
                    name_of(v[i].second));
    };
    REXLOG_INFO("[cp-prof] {} samples (+{} unreadable), cumulative", samples, idle);
    dump("self", self);
    dump("incl", incl);
  }
}

}  // namespace

void CpProfRegister() {
  static const bool on = std::getenv("NHL_CP_PROF") != nullptr;
  if (!on) return;
  DWORD expected = 0;
  if (g_tid.load(std::memory_order_relaxed) != 0) return;
  if (g_tid.compare_exchange_strong(expected, GetCurrentThreadId())) {
    REXLOG_INFO("[cp-prof] sampling command-processor thread {}", GetCurrentThreadId());
    std::thread(Sampler).detach();
  }
}

}  // namespace nhl::dev

#else
namespace nhl::dev {
void CpProfRegister() {}
}  // namespace nhl::dev
#endif
