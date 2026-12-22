// Built-in CPU sampler (no admin rights or external profiler needed).
//
//   NHL_CPU_SAMPLE=<delay seconds>    start sampling this long after launch
//   NHL_CPU_SAMPLE_SECONDS=<n>        sample for n seconds (default 20)
//   NHL_CPU_SAMPLE_STACKS=<name;...>  threads (name substrings) to record call
//                                     stacks for (default "GPU Commands")
//
// A background thread wakes about every millisecond, briefly suspends each
// other thread of the process, reads its instruction pointer (and for the stack
// threads copies its raw stack) and resumes it. Nothing but plain memory copies
// runs while a thread is suspended (it may hold the heap or loader lock). When
// the window ends, addresses are resolved to functions through the PDBs
// (DbgHelp) and cpu_samples.txt is written to the working directory: per
// thread, its share of samples and the functions it was executing (leaf); for
// the stack threads also the functions on the call stack (inclusive) and, for
// time inside the GPU driver or Windows, which game / SDK function called it.
// Threads that were mostly blocked in the kernel show up as wait functions.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format off
#include <dbghelp.h>
#include <timeapi.h>
#include <tlhelp32.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "generated/default/nhllegacy_init.h"

#include <rex/logging.h>

#include "shared/diagnostics/dev_watch.h"

namespace {

constexpr int kMaxFrames = 32;

struct ThreadSamples {
  DWORD tid = 0;
  std::string name;
  uint64_t samples = 0;
  std::unordered_map<uint64_t, uint32_t> rips;  // instruction pointer -> count
  // Call stacks: frame 0 is the leaf. Stored flat, kMaxFrames per sample, 0-padded.
  std::vector<uint64_t> stacks;
  // Committed stack region (from the first sample), bounds for stack reads.
  uint64_t stack_lo = 0, stack_hi = 0;
  bool want_stacks = false;  // name matches NHL_CPU_SAMPLE_STACKS
};

// Stacks are unwound after the thread has been resumed, from a copy of its
// stack taken while it was paused (only a memcpy runs while paused: the loader
// and heap locks a paused thread may hold are never touched). DbgHelp's
// StackWalk64 does the unwinding, with every memory read going through
// ReadSampleMemory: stack addresses come from the copy, anything else from
// ReadProcessMemory, which fails cleanly on a bad address where a direct read
// (or RtlVirtualUnwind on a corrupt frame) would crash the game.
constexpr size_t kStackCopyBytes = 64 * 1024;

const uint8_t* g_copy = nullptr;
uint64_t g_copy_lo = 0, g_copy_hi = 0;  // original addresses the copy holds

BOOL CALLBACK ReadSampleMemory(HANDLE process, DWORD64 addr, PVOID buf, DWORD size,
                               LPDWORD read) {
  if (addr >= g_copy_lo && addr + size <= g_copy_hi) {
    std::memcpy(buf, g_copy + (addr - g_copy_lo), size);
    if (read) *read = size;
    return TRUE;
  }
  SIZE_T got = 0;
  const BOOL ok = ReadProcessMemory(process, reinterpret_cast<LPCVOID>(addr), buf, size, &got);
  if (read) *read = DWORD(got);
  return ok && got == size;
}

int Unwind(HANDLE thread, CONTEXT ctx, const uint8_t* copy, uint64_t orig_lo, uint64_t orig_hi,
           uint64_t* frames) {
  std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
  g_copy = copy;
  g_copy_lo = orig_lo;
  g_copy_hi = orig_hi;
  STACKFRAME64 sf{};
#if defined(_M_ARM64) || defined(__aarch64__)
  sf.AddrPC.Offset = ctx.Pc;
  sf.AddrPC.Mode = AddrModeFlat;
  sf.AddrStack.Offset = ctx.Sp;
  sf.AddrStack.Mode = AddrModeFlat;
  sf.AddrFrame.Offset = ctx.Fp;
  sf.AddrFrame.Mode = AddrModeFlat;
  const DWORD machine = IMAGE_FILE_MACHINE_ARM64;
#else
  sf.AddrPC.Offset = ctx.Rip;
  sf.AddrPC.Mode = AddrModeFlat;
  sf.AddrStack.Offset = ctx.Rsp;
  sf.AddrStack.Mode = AddrModeFlat;
  sf.AddrFrame.Offset = ctx.Rbp;
  sf.AddrFrame.Mode = AddrModeFlat;
  const DWORD machine = IMAGE_FILE_MACHINE_AMD64;
#endif
  int n = 0;
  while (n < kMaxFrames &&
         StackWalk64(machine, GetCurrentProcess(), thread, &sf, &ctx,
                     ReadSampleMemory, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) {
    if (!sf.AddrPC.Offset) break;
    frames[n++] = sf.AddrPC.Offset;
    if (sf.AddrStack.Offset < orig_lo || sf.AddrStack.Offset >= orig_hi) break;
  }
  return n;
}

std::string ThreadName(HANDLE h) {
  PWSTR desc = nullptr;
  std::string out;
  if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc) {
    int n = WideCharToMultiByte(CP_UTF8, 0, desc, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
      out.resize(size_t(n - 1));
      WideCharToMultiByte(CP_UTF8, 0, desc, -1, out.data(), n, nullptr, nullptr);
    }
    LocalFree(desc);
  }
  return out;
}

std::vector<DWORD> ListThreads(DWORD self) {
  std::vector<DWORD> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return out;
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  const DWORD pid = GetCurrentProcessId();
  if (Thread32First(snap, &te)) {
    do {
      if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) out.push_back(te.th32ThreadID);
    } while (Thread32Next(snap, &te));
  }
  CloseHandle(snap);
  return out;
}

std::string Symbolize(HANDLE process, uint64_t addr) {
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512];
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO);
  sym->MaxNameLen = 511;
  DWORD64 disp = 0;
  std::string module;
  IMAGEHLP_MODULE64 mod{};
  mod.SizeOfStruct = sizeof(mod);
  if (SymGetModuleInfo64(process, addr, &mod)) module = mod.ModuleName;
  if (SymFromAddr(process, addr, &disp, sym)) {
    return module + "!" + sym->Name;
  }
  // No PDB (the opt build): name the function by its start, a guest function from the recompiler's
  // guest -> host table. The body of a hooked function (__imp__sub_X) and host code have no entry
  // there and show as "fn+rva"; llvm-nm on an exe linked with /debug:symtab names those.
  DWORD64 image = 0;
  if (const auto* fn = RtlLookupFunctionEntry(addr, &image, nullptr);
      fn && image == DWORD64(GetModuleHandleW(nullptr))) {
    static const std::unordered_map<uint64_t, uint32_t> guest = [] {
      std::unordered_map<uint64_t, uint32_t> m;
      for (const PPCFuncMapping* f = PPCFuncMappings; f->host; ++f) m.emplace(uint64_t(f->host), uint32_t(f->guest));
      return m;
    }();
    char name[64];
    if (auto it = guest.find(image + fn->BeginAddress); it != guest.end())
      std::snprintf(name, sizeof(name), "nhllegacy!sub_%08X", it->second);
    else
      std::snprintf(name, sizeof(name), "nhllegacy!fn+0x%lx", fn->BeginAddress);
    return name;
  }
  char hex[64];
  std::snprintf(hex, sizeof(hex), "%s+0x%llx", module.empty() ? "?" : module.c_str(),
                (unsigned long long)(module.empty() ? addr : addr - mod.BaseOfImage));
  return hex;
}

void Run(double delay_s, double seconds) {
  std::this_thread::sleep_for(std::chrono::duration<double>(delay_s));
  REXLOG_INFO("[cpu-sample] sampling all threads for {:.0f} s", seconds);
  // DbgHelp for unwinding now and for symbols at the end; shared with the other
  // probes, so every use holds nhl::dev::DbgHelpMutex() and it is never cleaned up
  // (an initialization made elsewhere first just makes this one a no-op).
  HANDLE process = GetCurrentProcess();
  {
    std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
  }
  std::vector<std::string> stack_filters;
  {
    const char* v = std::getenv("NHL_CPU_SAMPLE_STACKS");
    std::string spec = v && *v ? v : "GPU Commands";
    size_t pos = 0;
    while (pos <= spec.size()) {
      size_t comma = spec.find_first_of(",;", pos);
      if (comma == std::string::npos) comma = spec.size();
      if (comma > pos) stack_filters.push_back(spec.substr(pos, comma - pos));
      pos = comma + 1;
    }
  }
  timeBeginPeriod(1);
  const DWORD self = GetCurrentThreadId();
  std::unordered_map<DWORD, ThreadSamples> threads;
  std::unordered_map<DWORD, HANDLE> handles;
  std::vector<DWORD> tids;
  uint64_t ticks = 0;
  std::vector<uint8_t> stack_copy(kStackCopyBytes);  // reused for every sample
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  auto next_list = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() < end) {
    if (std::chrono::steady_clock::now() >= next_list) {
      tids = ListThreads(self);
      for (DWORD tid : tids) {
        if (handles.count(tid)) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                              FALSE, tid);
        if (!h) continue;
        handles[tid] = h;
        ThreadSamples& t = threads[tid];
        t.tid = tid;
        t.name = ThreadName(h);
        t.rips.reserve(4096);
        for (const std::string& f : stack_filters) {
          if (t.name.find(f) != std::string::npos) t.want_stacks = true;
        }
      }
      next_list = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    }
    for (DWORD tid : tids) {
      auto it = handles.find(tid);
      if (it == handles.end()) continue;
      ThreadSamples& t = threads[tid];
      CONTEXT ctx{};
      ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
      uint64_t frames[kMaxFrames] = {};
      int nframes = 0;
      size_t copied = 0;
      if (SuspendThread(it->second) == DWORD(-1)) continue;
      const BOOL ok = GetThreadContext(it->second, &ctx);
      // Paused: only plain memory copies here, no locks or allocation.
#if defined(_M_ARM64) || defined(__aarch64__)
      if (ok && t.want_stacks && t.stack_hi && ctx.Sp >= t.stack_lo && ctx.Sp < t.stack_hi) {
        copied = size_t(std::min<uint64_t>(kStackCopyBytes, t.stack_hi - ctx.Sp));
        std::memcpy(stack_copy.data(), reinterpret_cast<const void*>(ctx.Sp), copied);
      }
      ResumeThread(it->second);
      if (!ok) continue;
      if (!t.stack_hi) {
        // First sample of this thread: find its committed stack region. Done
        // after resuming; the next sample uses it.
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(ctx.Sp), &mbi, sizeof(mbi))) {
          t.stack_lo = uint64_t(mbi.BaseAddress);
          t.stack_hi = uint64_t(mbi.BaseAddress) + mbi.RegionSize;
        }
      }
      if (copied) {
        nframes = Unwind(it->second, ctx, stack_copy.data(), ctx.Sp, ctx.Sp + copied, frames);
      }
      ++t.samples;
      ++t.rips[ctx.Pc];
#else
      if (ok && t.want_stacks && t.stack_hi && ctx.Rsp >= t.stack_lo && ctx.Rsp < t.stack_hi) {
        copied = size_t(std::min<uint64_t>(kStackCopyBytes, t.stack_hi - ctx.Rsp));
        std::memcpy(stack_copy.data(), reinterpret_cast<const void*>(ctx.Rsp), copied);
      }
      ResumeThread(it->second);
      if (!ok) continue;
      if (!t.stack_hi) {
        // First sample of this thread: find its committed stack region. Done
        // after resuming; the next sample uses it.
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(ctx.Rsp), &mbi, sizeof(mbi))) {
          t.stack_lo = uint64_t(mbi.BaseAddress);
          t.stack_hi = uint64_t(mbi.BaseAddress) + mbi.RegionSize;
        }
      }
      if (copied) {
        nframes = Unwind(it->second, ctx, stack_copy.data(), ctx.Rsp, ctx.Rsp + copied, frames);
      }
      ++t.samples;
      ++t.rips[ctx.Rip];
#endif
      if (nframes) t.stacks.insert(t.stacks.end(), frames, frames + kMaxFrames);
    }
    ++ticks;
    Sleep(1);
  }
  timeEndPeriod(1);
  for (auto& [tid, h] : handles) CloseHandle(h);
  REXLOG_INFO("[cpu-sample] {} ticks taken; resolving symbols", ticks);

  // Symbol resolution from here to the end.
  std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
  // Modules loaded since sampling started (DbgHelp was initialized then).
  SymRefreshModuleList(process);

  std::vector<ThreadSamples*> order;
  for (auto& [tid, t] : threads) {
    if (t.samples) order.push_back(&t);
  }
  // Busiest first: threads ranked by samples not in a wait function.
  std::unordered_map<uint64_t, std::string> names;
  auto name_of = [&](uint64_t rip) -> const std::string& {
    auto it = names.find(rip);
    if (it == names.end()) it = names.emplace(rip, Symbolize(process, rip)).first;
    return it->second;
  };
  auto is_wait = [](const std::string& n) {
    return n.find("ntdll!Nt") != std::string::npos || n.find("ntdll!Zw") != std::string::npos ||
           n.find("win32u!") != std::string::npos;
  };
  std::unordered_map<const ThreadSamples*, uint64_t> busy;
  for (ThreadSamples* t : order) {
    uint64_t b = 0;
    for (auto& [rip, n] : t->rips) {
      if (!is_wait(name_of(rip))) b += n;
    }
    busy[t] = b;
  }
  std::sort(order.begin(), order.end(),
            [&](const ThreadSamples* a, const ThreadSamples* b) { return busy[a] > busy[b]; });

  FILE* f = std::fopen("cpu_samples.txt", "w");
  if (!f) {
    REXLOG_ERROR("[cpu-sample] cannot write cpu_samples.txt");
    return;
  }
  std::fprintf(f, "# %llu ticks over %.0f s (~%.0f Hz). Per thread: share of ticks spent running\n"
               "# (not in a kernel wait), then the leaf functions it was executing.\n\n",
               (unsigned long long)ticks, seconds, ticks / seconds);
  for (ThreadSamples* t : order) {
    if (busy[t] * 100 < ticks) continue;  // under 1% busy: skip
    std::fprintf(f, "== thread %lu \"%s\": busy %.1f%% of ticks\n", t->tid, t->name.c_str(),
                 100.0 * double(busy[t]) / double(ticks));
    std::unordered_map<std::string, uint64_t> by_func;
    for (auto& [rip, n] : t->rips) by_func[name_of(rip)] += n;
    std::vector<std::pair<uint64_t, std::string>> funcs;
    for (auto& [name, n] : by_func) funcs.emplace_back(n, name);
    std::sort(funcs.rbegin(), funcs.rend());
    for (size_t i = 0; i < funcs.size() && i < 40; ++i) {
      std::fprintf(f, "  %6.2f%%  %s\n", 100.0 * double(funcs[i].first) / double(t->samples),
                   funcs[i].second.c_str());
    }
    // Inclusive (on the stack at all), and for driver / Windows leaves the first
    // frame in our own modules (the game or SDK function that made the call).
    const size_t nstacks = t->stacks.size() / kMaxFrames;
    if (nstacks) {
      auto ours = [](const std::string& fn) {
        return fn.rfind("nhllegacy!", 0) == 0 || fn.rfind("rexruntime", 0) == 0;
      };
      std::unordered_map<std::string, uint64_t> inclusive, external_callers;
      for (size_t i = 0; i < nstacks; ++i) {
        const uint64_t* st = &t->stacks[i * kMaxFrames];
        std::vector<const std::string*> seen;
        for (int k = 0; k < kMaxFrames && st[k]; ++k) {
          const std::string& fn = name_of(st[k]);
          if (std::find_if(seen.begin(), seen.end(),
                           [&](const std::string* p) { return *p == fn; }) == seen.end()) {
            seen.push_back(&fn);
            ++inclusive[fn];
          }
        }
        const std::string& leaf = name_of(st[0]);
        if (!ours(leaf) && !is_wait(leaf)) {
          for (int k = 1; k < kMaxFrames && st[k]; ++k) {
            const std::string& fn = name_of(st[k]);
            if (ours(fn)) {
              ++external_callers[fn];
              break;
            }
          }
        }
      }
      auto dump = [&](const char* title, std::unordered_map<std::string, uint64_t>& m,
                      size_t max) {
        std::vector<std::pair<uint64_t, std::string>> v;
        for (auto& [name, n] : m) v.emplace_back(n, name);
        std::sort(v.rbegin(), v.rend());
        std::fprintf(f, "  -- %s\n", title);
        for (size_t i = 0; i < v.size() && i < max; ++i) {
          std::fprintf(f, "  %6.2f%%  %s\n", 100.0 * double(v[i].first) / double(nstacks),
                       v[i].second.c_str());
        }
      };
      dump("inclusive (on the call stack)", inclusive, 45);
      dump("time in driver / Windows code, by the game or SDK function that called it",
           external_callers, 25);
    }
    std::fprintf(f, "\n");
  }
  std::fclose(f);
  REXLOG_INFO("[cpu-sample] wrote cpu_samples.txt");
}

const bool g_started = [] {
  const char* v = std::getenv("NHL_CPU_SAMPLE");
  if (!v || !*v) return false;
  const double delay = std::atof(v);
  const char* s = std::getenv("NHL_CPU_SAMPLE_SECONDS");
  const double seconds = (s && *s) ? std::max(1.0, std::atof(s)) : 20.0;
  std::thread([delay, seconds] { Run(delay, seconds); }).detach();
  return true;
}();

}  // namespace
