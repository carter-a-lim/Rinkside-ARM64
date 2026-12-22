// Player crash reports.
//
// A fault no handler takes (the runtime's own traps on guest/graphics memory are handled
// first, by vectored handlers) used to end the game without a word in its log: online that
// is "the lobby crashed as soon as the game started" with nothing to go on. Now the
// unhandled-exception filter (and abort(), which std::terminate and pure virtual calls end
// in) writes logs/crash_<UTC time>.txt next to the exe:
//
//   - the exception, where it happened (exe offset and the guest function it is in) and,
//     for an access violation, the address read or written (and its guest address);
//   - the thread (id and name) and the host registers;
//   - the host call stack, each frame named after the guest function it is in
//     ("sub_8351C178+0x1A4"), from the generated PPCFuncMappings table, so a release
//     build without debug info still says which game code crashed.
//
// The launcher uploads new crash files to /api/reports (with the end of that session's
// log) and marks them sent. The process still dies as before: the filter only writes.
//
// It runs in a crashed process: no heap, no logging library (its lock may be held), only a
// static buffer, snprintf and WriteFile. The header is written before the stack walk, so a
// second fault while unwinding a smashed stack still leaves the cause on disk. Only once the
// report is closed is the log flushed (it is written to disk on warnings and once a second),
// on another thread and for at most half a second, so a held lock or a fault there costs
// the log's last lines, never the report.

#include "shared/diagnostics/crash_report.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/system/thread_state.h>

namespace nhl::crash {
namespace {

struct Func {
  uintptr_t host;
  uint32_t guest;
};

uint8_t* g_guest_base = nullptr;
std::vector<Func> g_funcs;  // sorted by host address; built at Install, read-only after
wchar_t g_dir[MAX_PATH];    // <exe dir>\logs
char g_version[64] = "?";
bool g_online = false;
uintptr_t g_exe = 0;
std::atomic<bool> g_busy{false};  // one report per process
LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;

char g_buf[48 * 1024];
size_t g_len = 0;

void Add(const char* fmt, ...) {
  if (g_len >= sizeof(g_buf) - 1) return;
  va_list args;
  va_start(args, fmt);
  const int n = std::vsnprintf(g_buf + g_len, sizeof(g_buf) - g_len, fmt, args);
  va_end(args);
  if (n > 0) g_len = std::min(sizeof(g_buf) - 1, g_len + size_t(n));
}

HANDLE g_file = INVALID_HANDLE_VALUE;

void Flush() {
  if (g_file == INVALID_HANDLE_VALUE || !g_len) return;
  DWORD wrote = 0;
  WriteFile(g_file, g_buf, DWORD(g_len), &wrote, nullptr);
  FlushFileBuffers(g_file);
  g_len = 0;
}

// The guest function whose generated code holds `pc`, or nullptr.
const Func* GuestFuncAt(uintptr_t pc) {
  if (g_funcs.empty() || pc < g_funcs.front().host) return nullptr;
  auto it = std::upper_bound(g_funcs.begin(), g_funcs.end(), pc,
                             [](uintptr_t v, const Func& f) { return v < f.host; });
  return &*(it - 1);
}

// "exe+0x1234 sub_82450000+0x40" / "vulkan-1.dll+0x5678" into `out` (snprintf only, no heap).
void FormatWhereImpl(uintptr_t pc, char* out, size_t size) {
  HMODULE mod = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(pc), &mod) ||
      !mod) {
    std::snprintf(out, size, "%016llX (no module)", (unsigned long long)pc);
    return;
  }
  if (uintptr_t(mod) == g_exe) {
    // The host function holding pc (.pdata) is a guest function when it starts exactly at
    // one's generated entry; otherwise it is runtime/hook code (or a split-off part), and the
    // nearest guest function is only a guess ("?").
    DWORD64 image = 0;
    const PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(pc, &image, nullptr);
    const Func* f = GuestFuncAt(pc);
    if (f && rf && image + rf->BeginAddress == f->host)
      std::snprintf(out, size, "exe+0x%llX sub_%08X+0x%llX", (unsigned long long)(pc - g_exe), f->guest,
                    (unsigned long long)(pc - f->host));
    else if (f)
      std::snprintf(out, size, "exe+0x%llX (near sub_%08X+0x%llX?)", (unsigned long long)(pc - g_exe), f->guest,
                    (unsigned long long)(pc - f->host));
    else
      std::snprintf(out, size, "exe+0x%llX", (unsigned long long)(pc - g_exe));
    return;
  }
  wchar_t path[MAX_PATH];
  const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
  const wchar_t* name = path;
  for (DWORD i = 0; i < n; ++i)
    if (path[i] == L'\\' || path[i] == L'/') name = path + i + 1;
  std::snprintf(out, size, "%ls+0x%llX", n ? name : L"?", (unsigned long long)(pc - uintptr_t(mod)));
}

// "nhllegacy.exe+0x1234 sub_82450000+0x40" / "vulkan-1.dll+0x5678".
void AddWhere(uintptr_t pc) {
  char where[160];
  FormatWhereImpl(pc, where, sizeof where);
  Add("%s", where);
}

const char* CodeName(DWORD code) {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case 0xE06D7363: return "C++ exception";
    case 0xC0000409: return "stack buffer overrun / fast fail";
    case 0xC0000374: return "heap corruption";
    default: return "exception";
  }
}

// The thread the report is written on is the runtime's Vulkan submission thread: it aborts
// (rex::FatalError) only when the graphics device is lost (GraphicsSystem::OnHostGpuLossFromAnyThread),
// a GPU driver reset (crash reports 2026-11-19..20: AMD RX 5700 XT / RX 9060 XT, Intel UHD). The command
// processor's thread ("GPU Commands (F8000018)") aborts the same way when its submission fence reports
// VK_ERROR_DEVICE_LOST (VulkanCommandProcessor::CheckSubmissionFenceAndDeviceLoss; 2026-12-04 triage: 8 reports,
// NVIDIA GTX 1080 to RTX 5070 Ti, logs ending in "VulkanPresenter: Failed to submit command buffers").
bool OnGpuSubmissionThread() {
  PWSTR name = nullptr;
  bool gpu = false;
  if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &name)) && name) {
    gpu = std::wcscmp(name, L"GPU Submission") == 0 || std::wcsncmp(name, L"GPU Commands", 12) == 0;
    LocalFree(name);
  }
  return gpu;
}

bool OpenReport() {
  SYSTEMTIME t;
  GetSystemTime(&t);
  wchar_t path[MAX_PATH + 64];
  CreateDirectoryW(g_dir, nullptr);
  std::swprintf(path, MAX_PATH + 64, L"%ls\\crash_%04u%02u%02u-%02u%02u%02u.txt", g_dir, t.wYear, t.wMonth, t.wDay,
                t.wHour, t.wMinute, t.wSecond);
  g_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (g_file == INVALID_HANDLE_VALUE) return false;
  Add("RinkSide crash report\nversion: %s\nonline: %s\ntime (UTC): %04u-%02u-%02u %02u:%02u:%02u.%03u\n", g_version,
      g_online ? "yes" : "no", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  Add("thread: %lu\n", GetCurrentThreadId());
  return true;
}

// GetThreadDescription allocates on the process heap: called only once the cause is on disk,
// since a fault in a corrupt heap would fault again here.
void AddThreadName() {
  PWSTR name = nullptr;
  if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &name)) && name) {
    if (*name) Add("thread name: \"%ls\"\n", name);
    LocalFree(name);
  }
}

void AddRegisters(const CONTEXT& c) {
#if defined(_M_ARM64) || defined(__aarch64__)
  Add("registers (ARM64):\n");
  for (int i = 0; i < 29; i += 2)
    Add("  x%-2d %016llX x%-2d %016llX\n", i, (unsigned long long)c.X[i], i + 1, (unsigned long long)c.X[i + 1]);
  Add("  fp  %016llX lr  %016llX sp  %016llX pc  %016llX\n  cpsr %08lX\n  guest base %016llX\n",
      (unsigned long long)c.Fp, (unsigned long long)c.Lr, (unsigned long long)c.Sp, (unsigned long long)c.Pc,
      (unsigned long)c.Cpsr, (unsigned long long)uintptr_t(g_guest_base));
#else
  Add("registers:\n  rax %016llX rbx %016llX rcx %016llX rdx %016llX\n  rsi %016llX rdi %016llX rbp %016llX rsp %016llX\n"
      "  r8  %016llX r9  %016llX r10 %016llX r11 %016llX\n  r12 %016llX r13 %016llX r14 %016llX r15 %016llX\n"
      "  guest base %016llX\n",
      c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rbp, c.Rsp, c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15,
      (unsigned long long)uintptr_t(g_guest_base));
#endif
}

// The host call stack from `start` (RtlVirtualUnwind: .pdata only, no debug info needed).
void AddStack(CONTEXT c) {
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  Add("stack:\n");
#if defined(_M_ARM64) || defined(__aarch64__)
  for (int i = 0; i < 64 && c.Pc; ++i) {
    Add("  #%02d ", i);
    AddWhere(uintptr_t(c.Pc));
    Add("\n");
    if (c.Sp < low || c.Sp >= high) break;
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Pc, &image, nullptr);
    if (!fn) {  // leaf: the return address is in LR
      c.Pc = c.Lr;
      continue;
    }
    void* handler_data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Pc, fn, &c, &handler_data, &frame, nullptr);
  }
#else
  for (int i = 0; i < 64 && c.Rip; ++i) {
    Add("  #%02d ", i);
    AddWhere(uintptr_t(c.Rip));
    Add("\n");
    if (c.Rsp < low || c.Rsp >= high) break;
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
    if (!fn) {  // leaf: the return address is at rsp
      c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
      c.Rsp += 8;
      continue;
    }
    void* handler_data = nullptr;
    DWORD64 frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler_data, &frame, nullptr);
  }
#endif
}

void FlushLog() {
  if (HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD { rex::FlushLogging(); return 0; }, nullptr, 0,
                              nullptr)) {
    WaitForSingleObject(t, 500);
    CloseHandle(t);
  }
}

LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* info) {
  if (!g_busy.exchange(true) && OpenReport()) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    Add("exception: 0x%08lX %s at %016llX ", r->ExceptionCode, CodeName(r->ExceptionCode),
        (unsigned long long)uintptr_t(r->ExceptionAddress));
    Flush();  // the code and address are on disk before any call that could fault again
    AddWhere(uintptr_t(r->ExceptionAddress));
    Add("\n");
    if ((r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        r->NumberParameters >= 2) {
      const ULONG_PTR op = r->ExceptionInformation[0], at = r->ExceptionInformation[1];
      Add("  %s of %016llX", op == 0 ? "read" : op == 1 ? "write" : op == 8 ? "execute" : "access",
          (unsigned long long)at);
      if (g_guest_base && at >= uintptr_t(g_guest_base) && at - uintptr_t(g_guest_base) <= 0xFFFFFFFFull)
        Add(" (guest %08llX)", (unsigned long long)(at - uintptr_t(g_guest_base)));
      Add("\n");
    }
    AddRegisters(*info->ContextRecord);
    Flush();  // the cause is on disk even if the walk below faults
    AddThreadName();
    AddStack(*info->ContextRecord);
    Flush();
    CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    FlushLog();
  }
  return g_previous ? g_previous(info) : EXCEPTION_CONTINUE_SEARCH;
}

void OnAbort(int) {
  const bool report = !g_busy.exchange(true) && OpenReport();
  if (report) {
    Add("exception: abort() (an assert, std::terminate or a pure virtual call)\n");
    Flush();  // before OnGpuSubmissionThread, which uses the heap
  }
  const bool gpu_lost = OnGpuSubmissionThread();
  if (report) {
    if (gpu_lost) Add("cause: graphics device lost (the GPU driver stopped responding or reset)\n");
    AddThreadName();
    // A guest thread's PPC state: for "Call to invalid or unregistered function" last_indirect_target
    // is the address called and the registers the caller's (lr is only the last one the generated
    // code stored, not the bctrl's: map the stack's exe offset to its guest site instead).
    if (auto* ts = rex::runtime::ThreadState::Get(); ts && ts->context()) {
      const PPCContext* g = ts->context();
      Add("guest: lr %08X last_indirect_target %08X ctr %08X\n  r1 %08X r3 %08X r4 %08X r5 %08X r6 %08X\n"
          "  r27 %08X r28 %08X r29 %08X r30 %08X r31 %08X\n",
          uint32_t(g->lr), g->last_indirect_target, g->ctr.u32, g->r1.u32, g->r3.u32, g->r4.u32, g->r5.u32,
          g->r6.u32, g->r27.u32, g->r28.u32, g->r29.u32, g->r30.u32, g->r31.u32);
    }
    CONTEXT c{};
    RtlCaptureContext(&c);
    Flush();
    AddStack(c);
    Flush();
    CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
    FlushLog();
  }
  // The game would otherwise just vanish. Tell the player what happened and what helps.
  if (gpu_lost && !std::getenv("NHL_CRASH_NO_DIALOG"))
    MessageBoxW(nullptr,
                L"Your graphics card stopped responding (the graphics device was lost), so RinkSide has to "
                L"close.\n\nThis is usually the GPU driver resetting. Update your graphics driver. If it keeps "
                L"happening, lower \"Render resolution\" or turn off supersampling in the RinkSide launcher's "
                L"settings, and close other programs that use the GPU (overlays, recorders).",
                L"RinkSide - graphics device lost", MB_OK | MB_ICONERROR | MB_SYSTEMMODAL | MB_SETFOREGROUND);
}

}  // namespace

void FormatWhere(uintptr_t pc, char* out, size_t size) { FormatWhereImpl(pc, out, size); }
const wchar_t* ReportDir() { return g_dir; }
const char* Version() { return g_version; }
bool Online() { return g_online; }

void Install(uint8_t* guest_base) {
  static bool done = false;
  if (done) return;
  done = true;
  if (const char* v = std::getenv("NHL_CRASH_REPORT"); v && *v == '0') return;
  g_guest_base = guest_base;
  g_exe = uintptr_t(GetModuleHandleW(nullptr));
  if (const char* v = std::getenv("NHL_RINKSIDE_VERSION"); v && *v) std::snprintf(g_version, sizeof g_version, "%s", v);
  g_online = std::getenv("NHL_ONLINE") != nullptr;

  wchar_t exe[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  while (n && exe[n - 1] != L'\\' && exe[n - 1] != L'/') --n;
  exe[n] = 0;
  std::swprintf(g_dir, MAX_PATH, L"%lslogs", exe);

  for (const PPCFuncMapping* m = PPCFuncMappings; m->host; ++m)
    g_funcs.push_back({reinterpret_cast<uintptr_t>(m->host), uint32_t(m->guest)});
  std::sort(g_funcs.begin(), g_funcs.end(), [](const Func& a, const Func& b) { return a.host < b.host; });

  g_previous = SetUnhandledExceptionFilter(OnUnhandled);
  std::signal(SIGABRT, OnAbort);

  // Test: NHL_CRASH_TEST=<seconds> runs a game function with no guest memory after that long:
  // a fault inside generated code, the way a game bug crashes (rig check of the report).
  if (const char* v = std::getenv("NHL_CRASH_TEST"); v && std::atoi(v) > 0) {
    const int seconds = std::atoi(v);
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      static PPCContext ctx{};
      ctx.r1.u64 = 0x70000000;  // a stack pointer into unmapped (null-based) memory
      PPCFuncMappings[0].host(ctx, reinterpret_cast<uint8_t*>(0x10));
    }).detach();
  }
  // Test: NHL_CRASH_TEST_GPU=<seconds> aborts on a thread named like the runtime's submission
  // thread after that long, the way a lost graphics device ends the game (report + dialog check).
  if (const char* v = std::getenv("NHL_CRASH_TEST_GPU"); v && std::atoi(v) > 0) {
    const int seconds = std::atoi(v);
    std::thread([seconds] {
      SetThreadDescription(GetCurrentThread(), L"GPU Submission");
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      std::abort();
    }).detach();
  }
}

}  // namespace nhl::crash
