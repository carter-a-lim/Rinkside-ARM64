// Dev tool: hardware write watchpoints on guest memory, to find which
// recompiled function writes a value (e.g. the skaters-on-ice counts).
//
//   NHL_WATCH=<guest hex address>[:<bytes 1|2|4|8>][,<address>...]   (up to 4)
//
// An address *<pointer>+<offset> (hex) watches the guest pointer's target plus
// the offset, armed once the pointer is set and re-armed when it changes (heap
// objects).
//
// Every thread gets the addresses in its debug registers (DR0-DR3, break on
// write); every write that changes the value is logged with the call chain that
// made it (host frames, i.e. the sub_XXXXXXXX guest functions, from
// nhllegacy.pdb). Off unless NHL_WATCH is set.
//
//   NHL_WATCH_TEXT=<text>[|<text>...]
//
// Finds the text in guest memory (as bytes, and as UTF-16 big-endian), logs
// where, and watches reads of the first character of the first copies found
// (the watch slots NHL_WATCH leaves free): each different call chain that reads
// it is logged once. Which code reads a menu label while the menu is up.
// NHL_WATCH_TEXT_AFTER=<s> starts looking that long after launch (default 5),
// past copies made earlier (string tables); UTF-16 copies are watched first, and
// the console's mirrors of a watched copy (the same memory at another address) are
// skipped. NHL_WATCH_TEXT_AT=<offset> (decimal, may be negative) watches the byte that far
// from the text instead, and only copies followed by a 0 byte (a database record's padded
// field): which code reads one field of a record found by its name. NHL_WATCH_TEXT_UPPER_AT=<n>
// also needs a capital letter n bytes from the text (an object's next text field, e.g. a
// player's birthplace after his last name, where a database row has numbers), and
// NHL_WATCH_TEXT_EVERY_MS=<ms> looks again that often (default 3000) for copies made and
// changed in a moment. NHL_WATCH_TEXT_NEW=1 leaves the copies of the first look alone and
// watches only copies made after it (a record a screen creates, not the database's).
//
//   NHL_WATCH_READS_LATER=1
//
// Keeps the watch machinery running for WatchReads (a probe adding addresses).
//
//   NHL_SAMPLE=<ms>
//
// Every <ms>, each thread running guest code is paused for a moment and its
// guest call chain logged when it differs from the last one: where a screen
// that waits forever is waiting.
//
//   NHL_CRASH_STACK=1
//
// Each access violation with a call chain not seen before is written to crash_stack.txt in
// the working directory: time, thread, the fault, its address and the chain. Handled ones
// (the emulator's own write traps on graphics memory) show up too; a crash is the last.

#include "shared/diagnostics/dev_watch.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <rex/logging.h>
#include <rex/ppc/context.h>

namespace nhl::dev {

std::recursive_mutex& DbgHelpMutex() {
  static std::recursive_mutex m;
  return m;
}

namespace {

struct Watch {
  uint32_t guest = 0;
  uint8_t* host = nullptr;
  int len = 4;
  uint32_t pointer = 0;  // *pointer+offset: guest = [pointer] + offset
  uint32_t offset = 0;
  bool read = false;     // NHL_WATCH_TEXT: break on reads too
};

uint8_t* g_guest_base = nullptr;

std::vector<Watch> g_watches;
std::mutex g_seen_mutex;
uint32_t g_last[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};  // last value logged per watch
int g_logged = 0;
std::atomic<bool> g_rearm{false};  // WatchReads added one: arm every thread again

uint32_t LoadBE(const uint8_t* p, int len) {
  uint32_t v = 0;
  for (int i = 0; i < len && i < 4; ++i) v = (v << 8) | p[i];
  return v;
}

std::string SymbolOf(DWORD64 address) {
  std::lock_guard dbghelp(DbgHelpMutex());
  static std::once_flag once;
  std::call_once(once, [] {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
  });
  alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256] = {};
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO);
  sym->MaxNameLen = 255;
  DWORD64 displacement = 0;
  if (SymFromAddr(GetCurrentProcess(), address, &displacement, sym))
    return std::string(sym->Name) + "+0x" + std::to_string(displacement);
  // No pdb (the opt build drops -g): the nearest recompiled function at or below the address, from
  // the recompiler's guest -> host table. Inlined or hooked callees are named by their host caller.
  static const std::vector<std::pair<uintptr_t, size_t>> starts = [] {
    std::vector<std::pair<uintptr_t, size_t>> v;
    for (const PPCFuncMapping* m = PPCFuncMappings; m->host; ++m) v.emplace_back(uintptr_t(m->host), m->guest);
    std::sort(v.begin(), v.end());
    return v;
  }();
  auto it = std::upper_bound(starts.begin(), starts.end(), std::pair<uintptr_t, size_t>(uintptr_t(address), ~size_t(0)));
  if (it != starts.begin()) {
    --it;
    char name[48];
    std::snprintf(name, sizeof name, "~sub_%08zX+0x%zx", it->second, size_t(address - it->first));
    return name;
  }
  return "?";
}

// "sub_A <- sub_B <- ..." for the code that wrote (the host stack, up to `frames`); with
// `rva`, each frame's offset in the exe too (llvm-symbolizer --relative-address finds the
// generated line, whose comment is the guest instruction).
std::string Chain(const CONTEXT& start, int frames = 6, bool rva = false) {
  std::lock_guard dbghelp(DbgHelpMutex());
  CONTEXT c = start;
#if defined(_M_ARM64) || defined(__aarch64__)
  std::string out;
  for (int i = 0; i < frames; ++i) {
    DWORD64 image = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Pc, &image, nullptr);
    if (!fn) {  // leaf: the return address is in LR
      c.Pc = c.Lr;
    } else {
      void* handler_data = nullptr;
      DWORD64 frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Pc, fn, &c, &handler_data, &frame, nullptr);
    }
    if (!c.Pc) break;
    std::string name = SymbolOf(c.Pc);
    if (const size_t plus = name.find('+'); plus != std::string::npos) name.resize(plus);
    if (name.rfind("__imp__", 0) == 0) name = name.substr(7);
    if (rva) {
      const auto exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
      if (c.Pc > exe) name += "@" + std::to_string(c.Pc - exe);
    }
    out += (out.empty() ? "" : " <- ") + name;
  }
  return out;
#else
  STACKFRAME64 f{};
  f.AddrPC.Offset = c.Rip;
  f.AddrPC.Mode = AddrModeFlat;
  f.AddrFrame.Offset = c.Rbp;
  f.AddrFrame.Mode = AddrModeFlat;
  f.AddrStack.Offset = c.Rsp;
  f.AddrStack.Mode = AddrModeFlat;
  std::string out;
  for (int i = 0; i < frames; ++i) {
    if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), GetCurrentThread(), &f, &c, nullptr,
                     SymFunctionTableAccess64, SymGetModuleBase64, nullptr) || !f.AddrPC.Offset)
      break;
    std::string name = SymbolOf(f.AddrPC.Offset);
    if (const size_t plus = name.find('+'); plus != std::string::npos) name.resize(plus);
    if (name.rfind("__imp__", 0) == 0) name = name.substr(7);
    if (rva) {
      const auto exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
      if (f.AddrPC.Offset > exe) name += "@" + std::to_string(f.AddrPC.Offset - exe);
    }
    out += (out.empty() ? "" : " <- ") + name;
  }
  return out;
#endif
}

LONG CALLBACK OnException(EXCEPTION_POINTERS* info) {
#if defined(_M_ARM64) || defined(__aarch64__)
  // Hardware watchpoints (DR0-DR7) are x64-only; Arm() is a no-op on ARM64.
  (void)info;
  return EXCEPTION_CONTINUE_SEARCH;
#else
  if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT* c = info->ContextRecord;
  const DWORD64 hit = c->Dr6 & 0xF;
  if (!hit) return EXCEPTION_CONTINUE_SEARCH;
  c->Dr6 = 0;
  for (size_t i = 0; i < g_watches.size(); ++i) {
    if (!(hit & (1ull << i)) || !g_watches[i].host) continue;
    if (g_watches[i].read) {
      static std::mutex mutex;
      static std::set<std::string> seen;
      std::lock_guard lock(mutex);  // guards `seen`
      if (seen.size() >= 400) continue;
      std::string chain = Chain(*c, 12);
      if (seen.insert(std::to_string(i) + chain).second)
        REXLOG_INFO("[watch-text] {:08X} read by {}", g_watches[i].guest, chain);
      continue;
    }
    const uint32_t value = LoadBE(g_watches[i].host, g_watches[i].len);
    {
      std::lock_guard lock(g_seen_mutex);
      if (value == g_last[i] || g_logged >= 2000) continue;
      g_last[i] = value;
      ++g_logged;
    }
    REXLOG_INFO("[watch] {:08X} <- {} by {}", g_watches[i].guest, value, Chain(*c));
  }
  return EXCEPTION_CONTINUE_EXECUTION;
#endif
}

LONG CALLBACK OnAccessViolation(EXCEPTION_POINTERS* info) {
  if (info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
  static std::mutex mutex;
  static std::set<std::string> seen;
  std::lock_guard lock(mutex);  // guards `seen`
  if (seen.size() >= 5000) return EXCEPTION_CONTINUE_SEARCH;
  const std::string chain = Chain(*info->ContextRecord, 24);
  if (!seen.insert(chain).second) return EXCEPTION_CONTINUE_SEARCH;
  const std::string offsets = Chain(*info->ContextRecord, 6, true);
  if (FILE* f = std::fopen("crash_stack.txt", "a")) {
    const auto* r = info->ExceptionRecord;
    SYSTEMTIME t;
    GetLocalTime(&t);
#if defined(_M_ARM64) || defined(__aarch64__)
    const DWORD64 fault_pc = info->ContextRecord->Pc;
#else
    const DWORD64 fault_pc = info->ContextRecord->Rip;
#endif
    std::fprintf(f, "%02d:%02d:%02d.%03d t%lu access violation (%s %016llX) in %s\n  %s\n  exe offsets: %s\n", t.wHour,
                 t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentThreadId(), r->ExceptionInformation[0] ? "write" : "read",
                 (unsigned long long)r->ExceptionInformation[1], SymbolOf(fault_pc).c_str(), chain.c_str(),
                 offsets.c_str());
    std::fclose(f);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

void Arm(DWORD tid) {
#if defined(_M_ARM64) || defined(__aarch64__)
  (void)tid;
#else
  HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, tid);
  if (!t) return;
  if (SuspendThread(t) != DWORD(-1)) {
    CONTEXT c{};
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(t, &c)) {
      DWORD64* dr[4] = {&c.Dr0, &c.Dr1, &c.Dr2, &c.Dr3};
      c.Dr7 = 0;
      for (size_t i = 0; i < g_watches.size() && i < 4; ++i) {
        if (!g_watches[i].host) continue;
        *dr[i] = reinterpret_cast<DWORD64>(g_watches[i].host);
        const DWORD64 len = g_watches[i].len == 1 ? 0 : g_watches[i].len == 2 ? 1 : g_watches[i].len == 8 ? 2 : 3;
        const DWORD64 rw = g_watches[i].read ? 3 : 1;  // reads and writes, or writes
        c.Dr7 |= (1ull << (i * 2)) | (rw << (16 + i * 4)) | (len << (18 + i * 4));  // local
      }
      SetThreadContext(t, &c);
    }
    ResumeThread(t);
  }
  CloseHandle(t);
#endif
}

// The return addresses on a paused thread's stack (RtlVirtualUnwind: no locks or
// allocation, so the paused thread may hold any of them).
int Unwind(CONTEXT c, DWORD64* out, int max) {
  int n = 0;
#if defined(_M_ARM64) || defined(__aarch64__)
  while (n < max && c.Pc) {
    out[n++] = c.Pc;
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
  while (n < max && c.Rip) {
    out[n++] = c.Rip;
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
  return n;
}

void StartSample() {
  const char* env = std::getenv("NHL_SAMPLE");
  const int ms = env ? std::atoi(env) : 0;
  if (ms <= 0) return;
  REXLOG_INFO("[sample] every {} ms", ms);
  std::thread([ms] {
    const DWORD self = GetCurrentThreadId();
    const HMODULE exe = GetModuleHandleW(nullptr);
    std::unordered_map<DWORD, std::string> last;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      THREADENTRY32 te{sizeof(te)};
      std::vector<DWORD> tids;
      if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te)) {
        do {
          if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != self)
            tids.push_back(te.th32ThreadID);
        } while (Thread32Next(snap, &te));
      }
      if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
      for (DWORD tid : tids) {
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, tid);
        if (!t) continue;
        DWORD64 pcs[96];
        int n = 0;
        if (SuspendThread(t) != DWORD(-1)) {
          CONTEXT c{};
          c.ContextFlags = CONTEXT_FULL;
          if (GetThreadContext(t, &c)) n = Unwind(c, pcs, 96);
          ResumeThread(t);
        }
        CloseHandle(t);
        std::string chain;
        int guest = 0;
        for (int i = 0; i < n && guest < 24; ++i) {
          HMODULE mod = nullptr;
          if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<LPCWSTR>(pcs[i]), &mod) || mod != exe)
            continue;
          std::string name = SymbolOf(pcs[i]);
          if (const size_t plus = name.find('+'); plus != std::string::npos) name.resize(plus);
          if (name.rfind("__imp__", 0) == 0) name = name.substr(7);
          if (name.rfind("sub_", 0) != 0) continue;
          chain += (chain.empty() ? "" : " <- ") + name;
          ++guest;
        }
        if (chain.empty() || last[tid] == chain) continue;
        last[tid] = chain;
        REXLOG_INFO("[sample] t{}: {}", tid, chain);
      }
    }
  }).detach();
}

}  // namespace

bool WatchReads(uint32_t guest, int len) {
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  if (!g_guest_base || g_watches.size() >= 4) return false;
  Watch w;
  w.guest = guest;
  w.host = g_guest_base + guest;
  w.len = len;
  w.read = true;
  g_watches.push_back(w);
  g_rearm = true;
  REXLOG_INFO("[watch-text] watching reads of {:08X} ({} bytes)", guest, len);
  return true;
}

std::string GuestCallers(int max) {
  CONTEXT c{};
  RtlCaptureContext(&c);
  DWORD64 pcs[96];
  const int n = Unwind(c, pcs, 96);
  const HMODULE exe = GetModuleHandleW(nullptr);
  std::string chain;
  int guest = 0;
  for (int i = 0; i < n && guest < max; ++i) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(pcs[i]), &mod) || mod != exe)
      continue;
    std::string name = SymbolOf(pcs[i]);
    if (const size_t plus = name.find('+'); plus != std::string::npos) name.resize(plus);
    if (name.rfind("__imp__", 0) == 0) name = name.substr(7);
    if (name.rfind("sub_", 0) != 0) continue;
    chain += (chain.empty() ? "" : " <- ") + name;
    ++guest;
  }
  return chain;
}

// NHL_WATCH_TEXT's texts as bytes and as UTF-16 big-endian.
std::vector<std::string> g_texts;
size_t g_text_copies = 0;  // copies found and watched so far

// std::search over guest memory, nullptr if the read faults: the guest keeps running
// and can free a region after VirtualQuery. No C++ objects here, so __try is allowed.
const char* SearchGuarded(const char* p, const char* hi,
                          const std::boyer_moore_horspool_searcher<std::string::const_iterator>& searcher) {
  __try {
    return std::search(p, hi, searcher);
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                               : EXCEPTION_CONTINUE_SEARCH) {
    return nullptr;
  }
}

// Looks for the texts in the guest's committed memory; watches new copies while
// slots are free. True when it added one.
bool FindTexts() {
  static const bool only_new = std::getenv("NHL_WATCH_TEXT_NEW") != nullptr;
  static std::set<uint32_t> first_look;
  static bool looked = false;
  bool added = false;
  int logged = 0;
  for (uint64_t at = 0; at < 0x100000000ull;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(g_guest_base + at, &mbi, sizeof(mbi))) break;
    const uint64_t start = reinterpret_cast<uint8_t*>(mbi.BaseAddress) - g_guest_base;
    const uint64_t end = std::min<uint64_t>(start + mbi.RegionSize, 0x100000000ull);
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE;
    if (mbi.State == MEM_COMMIT && (mbi.Protect & readable) && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
      const char* lo = reinterpret_cast<const char*>(g_guest_base + start);
      const char* hi = reinterpret_cast<const char*>(g_guest_base + end);
      for (const std::string& text : g_texts) {
        const std::boyer_moore_horspool_searcher searcher(text.begin(), text.end());
        for (const char* p = lo; (p = SearchGuarded(p, hi, searcher)) != nullptr && p != hi; p += text.size()) {
          const uint32_t guest = uint32_t(reinterpret_cast<const uint8_t*>(p) - g_guest_base);
          static const char* at_env = std::getenv("NHL_WATCH_TEXT_AT");
          const uint32_t at_off = uint32_t(at_env && *at_env ? std::atoi(at_env) : 0);
          const bool known = std::any_of(g_watches.begin(), g_watches.end(), [&](const Watch& w) {
            return w.read && ((w.guest - at_off) & 0x1FFFFFFF) == (guest & 0x1FFFFFFF);  // or a mirror of it
          });
          if (known) continue;
          if (at_env && *at_env) {
            if (p + text.size() >= hi || p[text.size()] != 0) continue;
          }
          static const char* upper_env = std::getenv("NHL_WATCH_TEXT_UPPER_AT");
          if (upper_env && *upper_env) {
            const char* u = p + std::atoi(upper_env);
            if (u < lo || u >= hi || *u < 'A' || *u > 'Z') continue;
          }
          if (only_new) {
            if (!looked) { first_look.insert(guest & 0x1FFFFFFF); continue; }
            if (first_look.count(guest & 0x1FFFFFFF)) continue;
          }
          if (logged++ < 48) REXLOG_INFO("[watch-text] text ({}) at {:08X}", text[0] ? "bytes" : "UTF-16", guest);
          if (g_watches.size() < 4) {
            Watch w;
            w.guest = guest + at_off;
            w.host = g_guest_base + w.guest;
            w.len = 1;
            w.read = true;
            g_watches.push_back(w);
            REXLOG_INFO("[watch-text] watching reads of {:08X}", w.guest);
            added = true;
          }
          ++g_text_copies;
        }
      }
    }
    at = end;
  }
  looked = true;
  return added;
}

void StartWatch(uint8_t* guest_base) {
  StartSample();
  if (const char* v = std::getenv("NHL_CRASH_STACK"); v && *v == '1') AddVectoredExceptionHandler(1, OnAccessViolation);
  if (const char* texts = std::getenv("NHL_WATCH_TEXT"); texts && *texts) {
    std::string list = texts;
    for (size_t at = 0; at <= list.size();) {
      size_t bar = list.find('|', at);
      if (bar == std::string::npos) bar = list.size();
      const std::string text = list.substr(at, bar - at);
      at = bar + 1;
      if (text.size() < 4) continue;
      std::string wide;
      for (char ch : text) wide += std::string{'\0', ch};
      g_texts.insert(g_texts.begin(), wide);  // UTF-16 first: a menu's own text
      g_texts.push_back(text);
    }
  }
  const char* env = std::getenv("NHL_WATCH");
  const bool later = std::getenv("NHL_WATCH_READS_LATER") != nullptr;
  if ((!env || !*env) && g_texts.empty() && !later) return;
  if (!guest_base) return;
  g_watches.reserve(4);  // never moves: the exception handler reads it while texts are added
  std::string list = env ? env : "";
  for (size_t at = 0; at < list.size() && g_watches.size() < 4;) {
    size_t comma = list.find(',', at);
    if (comma == std::string::npos) comma = list.size();
    const std::string item = list.substr(at, comma - at);
    at = comma + 1;
    Watch w;
    if (const size_t colon = item.find(':'); colon != std::string::npos) w.len = std::atoi(item.c_str() + colon + 1);
    if (item[0] == '*') {
      char* end = nullptr;
      w.pointer = uint32_t(std::strtoul(item.c_str() + 1, &end, 16));
      if (end && *end == '+') w.offset = uint32_t(std::strtoul(end + 1, nullptr, 16));
      if (w.pointer) g_watches.push_back(w);
      continue;
    }
    w.guest = uint32_t(std::strtoul(item.c_str(), nullptr, 16));
    w.host = guest_base + w.guest;
    if (w.guest) g_watches.push_back(w);
  }
  if (g_watches.empty() && g_texts.empty() && !later) return;
  g_guest_base = guest_base;
  AddVectoredExceptionHandler(1, OnException);
  for (const auto& w : g_watches)
    REXLOG_INFO("[watch] watching {:08X} *{:08X}+{:X} ({} bytes)", w.guest, w.pointer, w.offset, w.len);
  std::thread([] {
    std::unordered_set<DWORD> armed;
    const DWORD self = GetCurrentThreadId();  // also the one that searches: never armed
    const char* after = std::getenv("NHL_WATCH_TEXT_AFTER");
    auto next_search = std::chrono::steady_clock::now() + std::chrono::seconds(after ? std::atoi(after) : 5);
    for (;;) {
      bool moved = g_rearm.exchange(false);
      if (!g_texts.empty() && g_watches.size() < 4 && std::chrono::steady_clock::now() >= next_search) {
        moved = FindTexts();
        const char* every = std::getenv("NHL_WATCH_TEXT_EVERY_MS");
        next_search = std::chrono::steady_clock::now() + std::chrono::milliseconds(every ? std::atoi(every) : 3000);
      }
      for (auto& w : g_watches) {
        if (!w.pointer) continue;
        const uint32_t target = LoadBE(g_guest_base + w.pointer, 4);
        const uint32_t guest = target ? target + w.offset : 0;
        if (guest == w.guest) continue;
        w.guest = guest;
        w.host = guest ? g_guest_base + guest : nullptr;
        moved = true;
        REXLOG_INFO("[watch] *{:08X}+{:X} is now {:08X}", w.pointer, w.offset, guest);
      }
      if (moved) armed.clear();
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      THREADENTRY32 te{sizeof(te)};
      if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te)) {
        do {
          if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != self &&
              armed.insert(te.th32ThreadID).second)
            Arm(te.th32ThreadID);
        } while (Thread32Next(snap, &te));
      }
      if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }).detach();
}

}  // namespace nhl::dev
