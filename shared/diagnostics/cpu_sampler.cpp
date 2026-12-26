// Built-in CPU sampler (no admin rights or external profiler needed).
//
//   NHL_CPU_SAMPLE=<delay seconds>    start sampling this long after launch
//   NHL_CPU_SAMPLE_SECONDS=<n>        sample for n seconds (default 20)
//   NHL_CPU_SAMPLE_STACKS=<name;...>  threads (name substrings) to record call
//                                     stacks for (default "GPU Commands");
//                                     @unnamed matches threads with no name
//   NHL_CPU_SAMPLE_HOSTSTACKS=<...>   threads to unwind and scan for host
//                                     (game/SDK/driver) return addresses
//                                     (default "GPU Commands;GPU Submission;@unnamed;Main")
//   NHL_CPU_SAMPLE_TRIGGER=<fps>      instead of the delay, start sampling when
//                                     the reported fps stays below this for
//                                     NHL_CPU_SAMPLE_TRIGGER_COUNT consecutive
//                                     seconds (default 2), or when
//                                     NHL_CPU_SAMPLE_SLOW_FRAMES consecutive
//                                     frames in gameplay are >=
//                                     NHL_CPU_SAMPLE_SLOW_MS ms (default 3, 50);
//                                     stop early once fps recovers above 1.5x the
//                                     trigger for NHL_CPU_SAMPLE_RECOVER_COUNT
//                                     reports (default 2)
//   NHL_CPU_SAMPLE_UNWIND=0           skip DbgHelp stack unwinding (the host
//                                     stack scan still runs); faster ticks when
//                                     threads sit in deep driver stacks
//   NHL_CPU_SAMPLE_ALL=1              list every thread with samples, not only
//                                     those >= 1% busy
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
#include <rex/ppc/context.h>

#include "shared/diagnostics/cpu_sampler.h"
#include "shared/diagnostics/dev_watch.h"
#include "shared/performance/frame_pacing.h"

namespace {

constexpr int kMaxFrames = 32;

std::atomic<double> g_last_fps{-1.0};
std::atomic<uint64_t> g_fps_seq{0};
std::atomic<int> g_slow_streak{0};
std::atomic<int> g_slow_frames{3};
std::atomic<double> g_slow_ms{50.0};
std::atomic<int> g_trigger_streak{0};
std::atomic<bool> g_trigger_now{false};
std::atomic<bool> g_armed{false};

struct GuestFunc {
  uintptr_t host;
  uint32_t guest;
};

const std::vector<GuestFunc>& GuestFuncs() {
  static const std::vector<GuestFunc> funcs = [] {
    std::vector<GuestFunc> v;
    for (const PPCFuncMapping* m = PPCFuncMappings; m->host; ++m) {
      v.push_back({reinterpret_cast<uintptr_t>(m->host), static_cast<uint32_t>(m->guest)});
    }
    std::sort(v.begin(), v.end(), [](const GuestFunc& a, const GuestFunc& b) { return a.host < b.host; });
    return v;
  }();
  return funcs;
}

// The generated guest function whose host code holds `addr`, or nullptr. The
// host function entry from .pdata must start exactly at the mapping's host
// pointer; runtime/hook code between generated functions is not a guest function.
const GuestFunc* GuestFuncAt(uint64_t addr) {
  const std::vector<GuestFunc>& funcs = GuestFuncs();
  if (funcs.empty() || addr < funcs.front().host) return nullptr;
  auto it = std::upper_bound(funcs.begin(), funcs.end(), addr,
                             [](uint64_t v, const GuestFunc& f) { return v < f.host; });
  if (it == funcs.begin()) return nullptr;
  --it;
  DWORD64 image = 0;
  const PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(addr, &image, nullptr);
  if (!rf || image + rf->BeginAddress != it->host) return nullptr;
  return &*it;
}

// "sub_825FADB8+0x250" for a host address inside a recompiled guest function
// (the generated PPCFuncMappings table names it without a PDB), or empty.
std::string GuestSymbol(uint64_t addr) {
  const GuestFunc* f = GuestFuncAt(addr);
  if (!f) return {};
  char name[64];
  std::snprintf(name, sizeof(name), "sub_%08X+0x%llX", f->guest, (unsigned long long)(addr - f->host));
  return name;
}

// Executable sections of every loaded module, for the host stack scan (the
// unwinder stops at kernel wait frames, so the caller of a driver wait is only
// visible by scanning the raw stack for return addresses into executable code).
struct ExecRange {
  uint64_t lo, hi;
  bool ours;  // nhllegacy.exe or rexruntime.dll
};

std::vector<ExecRange> g_exec_ranges;

void RefreshExecRanges() {
  std::vector<ExecRange> v;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snap != INVALID_HANDLE_VALUE) {
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
      do {
        const uint64_t base = reinterpret_cast<uint64_t>(me.modBaseAddr);
        const uint64_t size = me.modBaseSize;
        if (!base || size < 0x1000) continue;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) continue;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) continue;
        const bool ours = _wcsicmp(me.szModule, L"nhllegacy.exe") == 0 ||
                          _wcsicmp(me.szModule, L"rexruntime.dll") == 0;
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
          if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
          const uint64_t lo = base + sec[i].VirtualAddress;
          const uint64_t len = std::max<uint64_t>(sec[i].Misc.VirtualSize, sec[i].SizeOfRawData);
          if (len) v.push_back({lo, lo + len, ours});
        }
      } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
  }
  std::sort(v.begin(), v.end(), [](const ExecRange& a, const ExecRange& b) { return a.lo < b.lo; });
  g_exec_ranges = std::move(v);
}

const ExecRange* FindExecRange(uint64_t addr) {
  size_t lo = 0, hi = g_exec_ranges.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (g_exec_ranges[mid].lo <= addr) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  if (lo == 0) return nullptr;
  const ExecRange& r = g_exec_ranges[lo - 1];
  return addr < r.hi ? &r : nullptr;
}

struct ThreadSamples {
  DWORD tid = 0;
  std::string name;
  uint64_t samples = 0;
  std::unordered_map<uint64_t, uint32_t> rips;  // instruction pointer -> count
  // Host return addresses into generated guest functions found by scanning the
  // copied stack (the unwind stops at kernelbase wait frames, so the guest
  // caller of a wait is only visible this way).
  std::unordered_map<uint64_t, uint32_t> scan_rips;
  // Host return addresses into any executable module (game, SDK, driver,
  // Windows) found by the same scan, and the nearest game/SDK one.
  std::unordered_map<uint64_t, uint32_t> scan_host;
  std::unordered_map<uint64_t, uint32_t> scan_caller;
  // Call stacks: frame 0 is the leaf. Stored flat, kMaxFrames per sample, 0-padded.
  std::vector<uint64_t> stacks;
  // Committed stack region (from the first sample), bounds for stack reads.
  uint64_t stack_lo = 0, stack_hi = 0;
  bool want_stacks = false;    // name matches NHL_CPU_SAMPLE_STACKS/HOSTSTACKS
  bool want_hostscan = false;  // name matches NHL_CPU_SAMPLE_HOSTSTACKS
  bool want_unwind = false;    // unwind with DbgHelp (host threads)
};

void ScanStack(ThreadSamples& t, const uint8_t* copy, size_t copied, bool host_scan) {
  uint64_t seen[64];
  int nseen = 0;
  uint64_t seen_host[64];
  int nseen_host = 0;
  bool caller_found = false;
  for (size_t off = 0; off + 8 <= copied; off += 8) {
    uint64_t w;
    std::memcpy(&w, copy + off, 8);
    if (w < 0x10000) continue;
    const ExecRange* r = FindExecRange(w);
    if (!r) continue;
    if (r->ours && GuestFuncAt(w)) {
      bool dup = false;
      for (int i = 0; i < nseen; ++i) {
        if (seen[i] == w) {
          dup = true;
          break;
        }
      }
      if (dup) continue;
      if (nseen < 64) seen[nseen++] = w;
      ++t.scan_rips[w];
      continue;
    }
    if (!host_scan) continue;
    if (r->ours && !caller_found) {
      caller_found = true;
      ++t.scan_caller[w];
    }
    bool dup = false;
    for (int i = 0; i < nseen_host; ++i) {
      if (seen_host[i] == w) {
        dup = true;
        break;
      }
    }
    if (dup) continue;
    if (nseen_host < 64) seen_host[nseen_host++] = w;
    ++t.scan_host[w];
  }
}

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
  // Module from the loader (DbgHelp's module list can miss modules for
  // addresses without symbols, which made non-exe frames look like the exe).
  HMODULE mod = nullptr;
  std::string module;
  uint64_t module_base = 0;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(addr), &mod) &&
      mod) {
    module_base = reinterpret_cast<uint64_t>(mod);
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    const wchar_t* name = path;
    for (DWORD i = 0; i < n; ++i)
      if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
    int len = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (len > 1) {
      module.resize(size_t(len - 1));
      WideCharToMultiByte(CP_UTF8, 0, name, -1, module.data(), len, nullptr, nullptr);
      const size_t dot = module.rfind('.');
      if (dot != std::string::npos) module.resize(dot);
    }
  }
  // The Qualcomm UMDs export only the Vulkan/D3D ICD entry points, so DbgHelp
  // resolves every internal address to the nearest export (misleading). Report
  // the module-relative offset for them instead.
  if (module.rfind("qcvk", 0) == 0 || module.rfind("qcdx", 0) == 0) {
    char hex[64];
    std::snprintf(hex, sizeof(hex), "%s+0x%llx", module.c_str(),
                  (unsigned long long)(addr - module_base));
    return hex;
  }
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 512];
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO);
  sym->MaxNameLen = 511;
  DWORD64 disp = 0;
  if (SymFromAddr(process, addr, &disp, sym)) {
    return module + "!" + sym->Name;
  }
  // No PDB in the opt build: name the recompiled guest function from the
  // generated PPCFuncMappings table (the same table the crash report uses).
  if (mod && mod == GetModuleHandleW(nullptr)) {
    std::string guest = GuestSymbol(addr);
    if (!guest.empty()) return guest;
  }
  char hex[64];
  std::snprintf(hex, sizeof(hex), "%s+0x%llx", module.empty() ? "?" : module.c_str(),
                (unsigned long long)(module.empty() ? addr : addr - module_base));
  return hex;
}

std::vector<std::string> ParseFilters(const char* v, const char* def) {
  std::vector<std::string> out;
  std::string spec = v && *v ? v : def;
  size_t pos = 0;
  while (pos <= spec.size()) {
    size_t comma = spec.find_first_of(",;", pos);
    if (comma == std::string::npos) comma = spec.size();
    if (comma > pos) out.push_back(spec.substr(pos, comma - pos));
    pos = comma + 1;
  }
  return out;
}

bool MatchesFilter(const std::string& name, const std::vector<std::string>& filters) {
  for (const std::string& f : filters) {
    if (f == "@unnamed") {
      if (name.empty()) return true;
    } else if (name.find(f) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void Run(double delay_s, double seconds, double trigger_fps) {
  const char* tc = std::getenv("NHL_CPU_SAMPLE_TRIGGER_COUNT");
  const int trigger_count = (tc && *tc) ? std::max(1, std::atoi(tc)) : 2;
  const char* rc = std::getenv("NHL_CPU_SAMPLE_RECOVER_COUNT");
  const int recover_count = (rc && *rc) ? std::max(1, std::atoi(rc)) : 2;
  const char* wv = std::getenv("NHL_CPU_SAMPLE_WINDOWS");
  const int max_windows = (wv && *wv) ? std::max(1, std::atoi(wv)) : 1;
  const char* allv = std::getenv("NHL_CPU_SAMPLE_ALL");
  const bool all_threads = allv && *allv && *allv != '0';
  const char* uwv = std::getenv("NHL_CPU_SAMPLE_UNWIND");
  const bool unwind_enabled = !(uwv && *uwv && std::atoi(uwv) == 0);
  const char* sfv = std::getenv("NHL_CPU_SAMPLE_SLOW_FRAMES");
  const int slow_frames = (sfv && *sfv) ? std::max(1, std::atoi(sfv)) : 3;
  const char* smv = std::getenv("NHL_CPU_SAMPLE_SLOW_MS");
  const double slow_ms = (smv && *smv) ? std::max(1.0, std::atof(smv)) : 50.0;
  g_slow_frames.store(slow_frames);
  g_slow_ms.store(slow_ms);
  // DbgHelp for unwinding and for symbols; shared with the other probes, so
  // every use holds nhl::dev::DbgHelpMutex() and it is never cleaned up (an
  // initialization made elsewhere first just makes this one a no-op).
  HANDLE process = GetCurrentProcess();
  {
    std::lock_guard dbghelp(nhl::dev::DbgHelpMutex());
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(process, nullptr, TRUE);
  }
  const std::vector<std::string> stack_filters =
      ParseFilters(std::getenv("NHL_CPU_SAMPLE_STACKS"), "GPU Commands");
  const std::vector<std::string> host_filters = ParseFilters(
      std::getenv("NHL_CPU_SAMPLE_HOSTSTACKS"), "GPU Commands;GPU Submission;@unnamed;Main");
  RefreshExecRanges();
  timeBeginPeriod(1);
  const DWORD self = GetCurrentThreadId();
  std::unordered_map<DWORD, HANDLE> handles;
  std::vector<uint8_t> stack_copy(kStackCopyBytes);  // reused for every sample
  for (int window = 1; window <= max_windows; ++window) {
    if (trigger_fps > 0.0) {
      g_trigger_now.store(false);
      g_slow_streak.store(0);
      g_trigger_streak.store(0);
      REXLOG_INFO(
          "[cpu-sample] window {}/{}: waiting for fps < {:.0f} for {} consecutive seconds or {} "
          "slow frames (>= {:.0f} ms) in gameplay",
          window, max_windows, trigger_fps, trigger_count, slow_frames, slow_ms);
      uint64_t seen_seq = g_fps_seq.load();
      int below = 0;
      while (below < trigger_count && !g_trigger_now.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (g_trigger_now.load()) break;
        const uint64_t seq = g_fps_seq.load();
        if (seq == seen_seq) continue;
        seen_seq = seq;
        below = (nhl::frame_pacing::InGameplay() && g_last_fps.load() < trigger_fps) ? below + 1 : 0;
      }
      REXLOG_INFO(
          "[cpu-sample] window {} trigger fired at fps={:.1f} slow_frames={}; sampling all threads "
          "for {:.0f} s",
          window, g_last_fps.load(), g_trigger_streak.load(), seconds);
    } else if (window == 1) {
      std::this_thread::sleep_for(std::chrono::duration<double>(delay_s));
      REXLOG_INFO("[cpu-sample] sampling all threads for {:.0f} s", seconds);
    } else {
      break;
    }
    std::unordered_map<DWORD, ThreadSamples> threads;
    std::vector<DWORD> tids;
    uint64_t ticks = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto end = start + std::chrono::duration<double>(seconds);
    auto next_list = std::chrono::steady_clock::now();
    uint64_t stop_seq = g_fps_seq.load();
    int recovered = 0;
    while (std::chrono::steady_clock::now() < end) {
      if (trigger_fps > 0.0) {
        const uint64_t seq = g_fps_seq.load();
        if (seq != stop_seq) {
          stop_seq = seq;
          recovered = (g_last_fps.load() > trigger_fps * 1.5) ? recovered + 1 : 0;
          if (recovered >= recover_count &&
              std::chrono::steady_clock::now() - start > std::chrono::seconds(1)) {
            REXLOG_INFO("[cpu-sample] window {}: fps recovered to {:.1f}; ending the window early",
                        window, g_last_fps.load());
            break;
          }
        }
      }
      if (std::chrono::steady_clock::now() >= next_list) {
        tids = ListThreads(self);
        RefreshExecRanges();
        for (DWORD tid : tids) {
          if (handles.count(tid)) continue;
          HANDLE h =
              OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                         FALSE, tid);
          if (!h) continue;
          handles[tid] = h;
        }
        for (DWORD tid : tids) {
          ThreadSamples& t = threads[tid];
          if (t.tid == tid) continue;
          t.tid = tid;
          t.name = ThreadName(handles[tid]);
          t.rips.reserve(4096);
          t.want_hostscan = MatchesFilter(t.name, host_filters);
          t.want_unwind = t.want_hostscan && unwind_enabled;
          t.want_stacks = t.want_hostscan || MatchesFilter(t.name, stack_filters);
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
#if defined(_M_ARM64) || defined(__aarch64__)
        const uint64_t pc = ctx.Pc;
        const uint64_t sp = ctx.Sp;
#else
        const uint64_t pc = ctx.Rip;
        const uint64_t sp = ctx.Rsp;
#endif
        // Paused: only plain memory copies here, no locks or allocation.
        if (ok && t.want_stacks && t.stack_hi && sp >= t.stack_lo && sp < t.stack_hi) {
          copied = size_t(std::min<uint64_t>(kStackCopyBytes, t.stack_hi - sp));
          std::memcpy(stack_copy.data(), reinterpret_cast<const void*>(sp), copied);
        }
        ResumeThread(it->second);
        if (!ok) continue;
        if (t.want_stacks && (!t.stack_hi || sp < t.stack_lo || sp >= t.stack_hi)) {
          // First sample, or the stack moved past the region found earlier (a
          // thread that went deeper into a driver call): re-query the committed
          // stack region. Done after resuming; the next sample uses it.
          MEMORY_BASIC_INFORMATION mbi{};
          if (VirtualQuery(reinterpret_cast<void*>(sp), &mbi, sizeof(mbi))) {
            t.stack_lo = uint64_t(mbi.BaseAddress);
            t.stack_hi = uint64_t(mbi.BaseAddress) + mbi.RegionSize;
          }
        }
        if (copied && t.want_unwind) {
          nframes = Unwind(it->second, ctx, stack_copy.data(), sp, sp + copied, frames);
        }
        ++t.samples;
        ++t.rips[pc];
        if (copied) ScanStack(t, stack_copy.data(), copied, t.want_hostscan);
        if (nframes) t.stacks.insert(t.stacks.end(), frames, frames + kMaxFrames);
      }
      ++ticks;
      Sleep(1);
    }
    const double actual_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    REXLOG_INFO("[cpu-sample] window {}: {} ticks over {:.1f} s (~{:.0f} Hz); resolving symbols",
                window, ticks, actual_s, actual_s > 0 ? ticks / actual_s : 0.0);

    // Symbol resolution from here to the end of the window.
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

    char fname[64];
    if (window == 1) {
      std::snprintf(fname, sizeof(fname), "cpu_samples.txt");
    } else {
      std::snprintf(fname, sizeof(fname), "cpu_samples_%d.txt", window);
    }
    FILE* f = std::fopen(fname, "w");
    if (!f) {
      REXLOG_ERROR("[cpu-sample] cannot write {}", fname);
      continue;
    }
    std::fprintf(f,
                 "# window %d: %llu ticks over %.1f s (~%.0f Hz). Per thread: share of ticks spent\n"
                 "# running (not in a kernel wait), then the leaf functions it was executing.\n\n",
                 window, (unsigned long long)ticks, actual_s,
                 actual_s > 0 ? ticks / actual_s : 0.0);
    for (ThreadSamples* t : order) {
      // Under 1% busy: skip, unless its call stacks were requested (a stalled
      // thread is waiting, so it is the one whose stacks matter most).
      if (!all_threads && busy[t] * 100 < ticks && !t->want_stacks) continue;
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
      // Inclusive (on the stack at all), and for driver / Windows leaves the
      // first frame in our own modules (the game or SDK function that made the
      // call).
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
          if (!ours(leaf)) {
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
        dump("time in driver / Windows code (including waits), by the game or SDK function that "
             "called it",
             external_callers, 25);
      }
      if (!t->scan_rips.empty()) {
        std::unordered_map<std::string, uint64_t> by_func;
        for (auto& [rip, n] : t->scan_rips) by_func[name_of(rip)] += n;
        std::vector<std::pair<uint64_t, std::string>> funcs;
        for (auto& [name, n] : by_func) funcs.emplace_back(n, name);
        std::sort(funcs.rbegin(), funcs.rend());
        std::fprintf(f, "  -- host return addresses on the stack (scan, %% of samples)\n");
        for (size_t i = 0; i < funcs.size() && i < 30; ++i) {
          std::fprintf(f, "  %6.2f%%  %s\n", 100.0 * double(funcs[i].first) / double(t->samples),
                       funcs[i].second.c_str());
        }
      }
      if (!t->scan_host.empty()) {
        std::unordered_map<std::string, uint64_t> by_func;
        for (auto& [rip, n] : t->scan_host) by_func[name_of(rip)] += n;
        std::vector<std::pair<uint64_t, std::string>> funcs;
        for (auto& [name, n] : by_func) funcs.emplace_back(n, name);
        std::sort(funcs.rbegin(), funcs.rend());
        std::fprintf(f, "  -- host return addresses on the stack (scan, %% of samples)\n");
        for (size_t i = 0; i < funcs.size() && i < 30; ++i) {
          std::fprintf(f, "  %6.2f%%  %s\n", 100.0 * double(funcs[i].first) / double(t->samples),
                       funcs[i].second.c_str());
        }
      }
      if (!t->scan_caller.empty()) {
        std::unordered_map<std::string, uint64_t> by_func;
        for (auto& [rip, n] : t->scan_caller) by_func[name_of(rip)] += n;
        std::vector<std::pair<uint64_t, std::string>> funcs;
        for (auto& [name, n] : by_func) funcs.emplace_back(n, name);
        std::sort(funcs.rbegin(), funcs.rend());
        std::fprintf(f, "  -- nearest game/SDK return address on the stack (scan, %% of samples)\n");
        for (size_t i = 0; i < funcs.size() && i < 12; ++i) {
          std::fprintf(f, "  %6.2f%%  %s\n", 100.0 * double(funcs[i].first) / double(t->samples),
                       funcs[i].second.c_str());
        }
      }
      std::fprintf(f, "\n");
    }
    std::fclose(f);
    REXLOG_INFO("[cpu-sample] wrote {}", fname);
    if (trigger_fps <= 0.0) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  }
  timeEndPeriod(1);
  for (auto& [tid, h] : handles) CloseHandle(h);
}

const bool g_started = [] {
  const char* v = std::getenv("NHL_CPU_SAMPLE");
  if (!v || !*v) return false;
  const double delay = std::atof(v);
  const char* s = std::getenv("NHL_CPU_SAMPLE_SECONDS");
  const double seconds = (s && *s) ? std::max(1.0, std::atof(s)) : 20.0;
  const char* t = std::getenv("NHL_CPU_SAMPLE_TRIGGER");
  const double trigger = (t && *t) ? std::atof(t) : 0.0;
  if (trigger > 0.0) g_armed.store(true);
  std::thread([delay, seconds, trigger] { Run(delay, seconds, trigger); }).detach();
  return true;
}();

}  // namespace

namespace nhl::dev {

void CpuSamplerNoteFps(double fps) {
  g_last_fps.store(fps);
  g_fps_seq.fetch_add(1);
}

void CpuSamplerNoteFrame(double ms) {
  if (!g_armed.load(std::memory_order_relaxed)) return;
  if (!nhl::frame_pacing::InGameplay()) {
    g_slow_streak.store(0, std::memory_order_relaxed);
    return;
  }
  if (ms >= g_slow_ms.load(std::memory_order_relaxed)) {
    const int streak = g_slow_streak.fetch_add(1, std::memory_order_relaxed) + 1;
    if (streak >= g_slow_frames.load(std::memory_order_relaxed)) {
      g_trigger_streak.store(streak, std::memory_order_relaxed);
      g_trigger_now.store(true, std::memory_order_relaxed);
    }
  } else {
    g_slow_streak.store(0, std::memory_order_relaxed);
  }
}

}  // namespace nhl::dev
