// Freeze reports.
//
// A player whose game froze mid-match (2026-12-13: the picture stops, the relay drops them 10 s
// later, the window has to be killed) leaves no crash file and a log that only says when it
// stopped. This watchdog says where: a thread watches the guest swap count
// (nhl::graphics::VkSwapCount, one per game frame) and, once frames have been coming, a stretch
// of NHL_HANG_SECONDS (default 10) without a new one writes logs/crash_<UTC>_hang.txt, which the
// launcher uploads like a crash report, and a summary to the log:
//
//   - each thread's id, name and CPU time used over the last second (0 ms = blocked, waiting;
//     about 1000 ms = spinning);
//   - its call stack, each frame named after the guest function it is in (crash_report's
//     FormatWhere), so the frozen game code shows even under Wine on a Mac.
//
// A thread is paused only to read its registers and copy the top of its stack (plain memcpy:
// a paused thread may hold the heap, loader or log lock). It is unwound from that copy after it
// runs again (RtlVirtualUnwind, inside __try: a junk frame ends the walk, never the game). One
// report per freeze, at most 3 a session; the log notes when frames come back.

#include "shared/diagnostics/hang_watchdog.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format off
#include <tlhelp32.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>

#include "shared/renderer/core/nhl_vk_backend.h"
#include "shared/diagnostics/crash_report.h"

namespace nhl::hang {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMaxFrames = 32;
constexpr size_t kStackCopyBytes = 128 * 1024;

struct ThreadDump {
  DWORD tid = 0;
  std::string name;
  uint64_t cpu_ms = 0;        // user + kernel, total
  int64_t cpu_last_ms = -1;   // over the last second (-1 unknown)
  int frames = 0;
  uint64_t pc[kMaxFrames] = {};
};

uint64_t CpuMs(HANDLE h) {
  FILETIME created, exited, kernel, user;
  if (!GetThreadTimes(h, &created, &exited, &kernel, &user)) return 0;
  const auto ticks = [](const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
  return (ticks(kernel) + ticks(user)) / 10000;
}

std::string ThreadName(HANDLE h) {
  PWSTR desc = nullptr;
  std::string out;
  if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, desc, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
      out.resize(size_t(n - 1));
      WideCharToMultiByte(CP_UTF8, 0, desc, -1, out.data(), n, nullptr, nullptr);
    }
    LocalFree(desc);
  }
  return out;
}

// The thread's stack bounds from its TEB (NT_TIB StackBase / StackLimit).
bool StackBounds(HANDLE h, uint64_t& low, uint64_t& high) {
  struct BasicInfo {
    LONG exit_status;
    PVOID teb;
    PVOID client_id[2];
    ULONG_PTR affinity;
    LONG priority, base_priority;
  };
  using Query = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
  static const auto query =
      reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
  BasicInfo info{};
  if (!query || query(h, 0 /* ThreadBasicInformation */, &info, sizeof info, nullptr) != 0 || !info.teb) return false;
  const NT_TIB* tib = static_cast<const NT_TIB*>(info.teb);
  high = uint64_t(tib->StackBase);
  low = uint64_t(tib->StackLimit);
  return high > low;
}

// A pointer into the original stack [orig_lo, orig_hi), moved to the same place in the copy.
inline void ToCopy(DWORD64& r, uint64_t orig_lo, uint64_t orig_hi, uint64_t copy_lo) {
  if (r >= orig_lo && r < orig_hi) r = r - orig_lo + copy_lo;
}

// Unwinds `c` over `copy`, which holds the original stack [orig_lo, orig_lo + size): stack
// pointers are moved into the copy before each step, so every stack read comes from it. No C++
// objects with destructors here (__try).
int Unwind(CONTEXT c, const uint8_t* copy, uint64_t orig_lo, size_t size, uint64_t* out) {
  const uint64_t copy_lo = uint64_t(copy), orig_hi = orig_lo + size;
  int n = 0;
  __try {
#if defined(_M_ARM64) || defined(__aarch64__)
    ToCopy(c.Sp, orig_lo, orig_hi, copy_lo);
    ToCopy(c.Fp, orig_lo, orig_hi, copy_lo);
    while (n < kMaxFrames && c.Pc) {
      out[n++] = c.Pc;
      if (c.Sp < copy_lo || c.Sp + 8 > copy_lo + size) break;
      DWORD64 image = 0;
      const PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Pc, &image, nullptr);
      if (!fn) {  // leaf: the return address is in LR
        c.Pc = c.Lr;
        continue;
      }
      void* handler_data = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Pc, fn, &c, &handler_data, &frame, nullptr);
      ToCopy(c.Fp, orig_lo, orig_hi, copy_lo);  // a frame pointer restored from the copy points into the original stack
    }
#else
    ToCopy(c.Rsp, orig_lo, orig_hi, copy_lo);
    ToCopy(c.Rbp, orig_lo, orig_hi, copy_lo);
    while (n < kMaxFrames && c.Rip) {
      out[n++] = c.Rip;
      if (c.Rsp < copy_lo || c.Rsp + 8 > copy_lo + size) break;
      DWORD64 image = 0;
      const PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
      if (!fn) {  // leaf: the return address is at rsp
        c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
        c.Rsp += 8;
        continue;
      }
      void* handler_data = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler_data, &frame, nullptr);
      ToCopy(c.Rbp, orig_lo, orig_hi, copy_lo);  // a frame pointer restored from the copy points into the original stack
    }
#endif
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  return n;
}

std::vector<ThreadDump> DumpThreads() {
  const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
  std::vector<std::pair<DWORD, HANDLE>> threads;
  if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); snap != INVALID_HANDLE_VALUE) {
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
      if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
      if (HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                te.th32ThreadID))
        threads.emplace_back(te.th32ThreadID, h);
    }
    CloseHandle(snap);
  }
  std::vector<ThreadDump> out(threads.size());
  for (size_t i = 0; i < threads.size(); ++i) {
    out[i].tid = threads[i].first;
    out[i].cpu_ms = CpuMs(threads[i].second);
  }
  Sleep(1000);  // CPU used over a second: spinning or waiting
  std::vector<uint8_t> copy(kStackCopyBytes);
  for (size_t i = 0; i < threads.size(); ++i) {
    const HANDLE h = threads[i].second;
    ThreadDump& d = out[i];
    const uint64_t cpu = CpuMs(h);
    d.cpu_last_ms = int64_t(cpu - d.cpu_ms);
    d.cpu_ms = cpu;
    d.name = ThreadName(h);
    uint64_t low = 0, high = 0;
    const bool bounds = StackBounds(h, low, high);
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    size_t copied = 0;
    if (SuspendThread(h) == DWORD(-1)) continue;
    const BOOL ok = GetThreadContext(h, &c);
    // Paused: only a plain copy here, no locks or allocation.
#if defined(_M_ARM64) || defined(__aarch64__)
    if (ok && bounds && c.Sp >= low && c.Sp < high) {
      copied = size_t(std::min<uint64_t>(kStackCopyBytes, high - c.Sp));
      std::memcpy(copy.data(), reinterpret_cast<const void*>(c.Sp), copied);
    }
    ResumeThread(h);
    if (!ok) continue;
    if (copied)
      d.frames = Unwind(c, copy.data(), c.Sp, copied, d.pc);
    else {
      d.pc[0] = c.Pc;
      d.frames = 1;
    }
#else
    if (ok && bounds && c.Rsp >= low && c.Rsp < high) {
      copied = size_t(std::min<uint64_t>(kStackCopyBytes, high - c.Rsp));
      std::memcpy(copy.data(), reinterpret_cast<const void*>(c.Rsp), copied);
    }
    ResumeThread(h);
    if (!ok) continue;
    if (copied)
      d.frames = Unwind(c, copy.data(), c.Rsp, copied, d.pc);
    else {
      d.pc[0] = c.Rip;
      d.frames = 1;
    }
#endif
  }
  for (auto& [tid, h] : threads) CloseHandle(h);
  return out;
}

void Report(double stalled_s, uint64_t swaps, int number) {
  const std::vector<ThreadDump> threads = DumpThreads();
  SYSTEMTIME t;
  GetSystemTime(&t);
  std::string text;
  char line[512];
  std::snprintf(line, sizeof line,
                "RinkSide freeze report\nversion: %s\nonline: %s\ntime (UTC): %04u-%02u-%02u %02u:%02u:%02u\n"
                "no new game frame for %.1f s (guest swaps stuck at %llu), report %d this session\nthreads: %zu\n",
                nhl::crash::Version(), nhl::crash::Online() ? "yes" : "no", t.wYear, t.wMonth, t.wDay, t.wHour,
                t.wMinute, t.wSecond, stalled_s, (unsigned long long)swaps, number, threads.size());
  text += line;
  REXLOG_WARN("[hang] no new game frame for {:.1f} s (swaps stuck at {}): thread stacks follow", stalled_s, swaps);
  for (const ThreadDump& d : threads) {
    std::snprintf(line, sizeof line, "\nthread %lu \"%s\": cpu %lld ms in the last second (%llu ms in all)\n",
                  d.tid, d.name.c_str(), (long long)d.cpu_last_ms, (unsigned long long)d.cpu_ms);
    text += line;
    std::string summary;  // the log line: the leaf, then the first game functions (not the OS wait frames)
    int guest = 0;
    for (int i = 0; i < d.frames; ++i) {
      char where[160];
      nhl::crash::FormatWhere(uintptr_t(d.pc[i]), where, sizeof where);
      std::snprintf(line, sizeof line, "  #%02d %s\n", i, where);
      text += line;
      if (i == 0)
        summary = where;
      else if (guest < 5 && std::strstr(where, "sub_")) {
        summary += " < " + std::string(where);
        ++guest;
      }
    }
    REXLOG_WARN("[hang] t{} \"{}\" cpu {} ms/s: {}", d.tid, d.name, d.cpu_last_ms, summary);
  }
  const wchar_t* dir = nhl::crash::ReportDir();
  if (!dir || !*dir) return;  // crash reports are off (NHL_CRASH_REPORT=0)
  wchar_t path[MAX_PATH + 64];
  CreateDirectoryW(dir, nullptr);
  // crash_ so the launcher uploads it; _hang tells it apart.
  std::swprintf(path, MAX_PATH + 64, L"%ls\\crash_%04u%02u%02u-%02u%02u%02u_hang.txt", dir, t.wYear, t.wMonth,
                t.wDay, t.wHour, t.wMinute, t.wSecond);
  if (FILE* f = _wfopen(path, L"wb")) {
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    REXLOG_WARN("[hang] wrote {}", std::filesystem::path(path).filename().string());
  }
}

void Run() {
  int limit_s = 10;
  if (const char* v = std::getenv("NHL_HANG_SECONDS"); v && std::atoi(v) >= 3) limit_s = std::atoi(v);
  uint64_t last = nhl::graphics::VkSwapCount();
  auto changed = Clock::now();
  bool armed = false, reported = false;
  int reports = 0;
  for (;;) {
    Sleep(250);
    const uint64_t swaps = nhl::graphics::VkSwapCount();
    const auto now = Clock::now();
    if (swaps != last) {
      if (reported)
        REXLOG_WARN("[hang] game frames again after {:.1f} s",
                    std::chrono::duration<double>(now - changed).count());
      last = swaps;
      changed = now;
      armed = true;  // frames have been coming: a stop from here on is a freeze
      reported = false;
      continue;
    }
    if (!armed || reported || reports >= 3) continue;
    const double stalled = std::chrono::duration<double>(now - changed).count();
    if (stalled < limit_s) continue;
    reported = true;
    Report(stalled, swaps, ++reports);
  }
}

}  // namespace

void Start() {
  static bool started = false;
  if (started) return;
  started = true;
  if (const char* v = std::getenv("NHL_HANG_WATCHDOG"); v && *v == '0') return;
  std::thread([] {
    SetThreadDescription(GetCurrentThread(), L"Hang watchdog");
    Run();
  }).detach();
}

void TestStall() {
  static const int after_s = [] {
    const char* v = std::getenv("NHL_HANG_TEST");
    return v ? std::atoi(v) : 0;
  }();
  if (after_s <= 0) return;
  static const auto first = Clock::now();
  static std::atomic<bool> done{false};
  if (Clock::now() - first < std::chrono::seconds(after_s) || done.exchange(true)) return;
  REXLOG_WARN("[test] hang test: the render thread sleeps 20 s");
  Sleep(20000);
}

}  // namespace nhl::hang
