// cpu_affinity.cpp - Intel hybrid (P/E-core) thread placement.
//
// On Intel 12th-gen+ "hybrid" CPUs the OS scheduler can park the recompiled
// game's heavy threads (NHL Sim / Render / JobManager workers, plus the SDK's
// own GPU-Command / VSync threads) on the low-clock Efficiency (E) cores. For a
// CPU/draw-submission-bound recomp that is a large perf cliff. This pins the
// process's DEFAULT CPU set to the Performance (P) cores so every thread — guest
// threads created through the SDK's KeSetAffinityThread mapping AND the SDK's own
// host threads — inherits the P-core preference without per-thread plumbing.
//
// Env-gated by NHL_PIN_PCORES (default ON). Set NHL_PIN_PCORES=0 (or "off"/"false")
// to disable, e.g. to A/B the effect. On non-hybrid CPUs (all AMD, pre-Alder-Lake
// Intel) every core reports the same EfficiencyClass, so this is a no-op; so is a
// hybrid chip with fewer than 8 P-core logical processors.
//
// Windows headers are confined to this TU (the widely-included nhllegacy_app.h
// deliberately avoids <windows.h>); the app calls the plain extern below.

#include <windows.h>
#include <timeapi.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>

#include "shared/performance/pacing_priority.h"

void rex_pin_pcores_if_hybrid();
void rex_request_timer_resolution();

namespace {

bool env_disabled() {
  const char* v = std::getenv("NHL_PIN_PCORES");
  if (!v || !*v) return false;  // unset/empty => enabled (default ON)
  return std::strcmp(v, "0") == 0 || _stricmp(v, "off") == 0 ||
         _stricmp(v, "false") == 0 || _stricmp(v, "no") == 0;
}

// ---- Pacing-thread priority (NHL_PRIORITY, default ON) ----
//
// The guest paces itself through these threads: the SDK's "GPU VSync" XThread (vblank
// dispatch, 1 ms timer), the renderer's "GPU Commands" XThread (guest command processing and
// the direct renderer's OnSwap; the SDK's own command thread has the same name in the
// Standard renderer), the Vulkan submission worker ("GPU Submission") and the UI thread that
// presents (NotePresentedSwap; WaitForPresenter blocks the command processor on it).
//
// At base NORMAL priority a foreground app's threads (base NORMAL + the +2 foreground boost =
// 10) preempt them on the P-cores the process is pinned to. The 2026-12-30 log 082 showed fps
// 72 -> 30-50, gpu_wait 10.5 -> 0 ms, idle 0.02 -> 2-4 ms, 12-19 ms/frame unaccounted in the
// GPU Commands thread and sim ticks 31 -> 50-350 ms the moment another window took the
// foreground, with gpu_ms and per-frame process CPU unchanged.
//
// All of them get THREAD_PRIORITY_HIGHEST (base 10, level with foreground work) from the
// moment they exist. While a match is live (SITCOM 3/4/5) and the game window is not in
// front, they go one notch higher, THREAD_PRIORITY_TIME_CRITICAL (15), and drop back to
// HIGHEST when the game is back in front or the match is over. Only these threads are
// touched, so other apps keep their share of the P-cores.
//
// The guest simulation thread (the SITCOM state machine's thread) is deliberately left at
// its base priority: its frame poll is a spin loop, so at HIGHEST it burns 0.5 core instead
// of 0.2 and costs ~14 fps in plain unfocused play (ARMN-321: 63.8 fps with it at HIGHEST vs
// 77.7 at base, same hour), and at TIME_CRITICAL it starves the UI/present thread and the job
// workers (26 fps vs 44 under the hog load).

std::atomic<bool> g_match_live{false};
std::atomic<DWORD> g_present_tid{0};

bool priority_disabled() {
  const char* v = std::getenv("NHL_PRIORITY");
  if (!v || !*v) return false;  // unset/empty => enabled (default ON)
  return std::strcmp(v, "0") == 0 || _stricmp(v, "off") == 0 ||
         _stricmp(v, "false") == 0 || _stricmp(v, "no") == 0;
}

// The game window is the foreground window (any window of this process).
bool game_in_front() {
  const HWND fg = GetForegroundWindow();
  if (!fg) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(fg, &pid);
  return pid == GetCurrentProcessId();
}

const char* pacing_kind(const wchar_t* name) {
  if (!name) return nullptr;
  if (wcsncmp(name, L"GPU VSync", 9) == 0) return "GPU VSync";
  if (wcsncmp(name, L"GPU Commands", 12) == 0) return "GPU Commands";
  if (wcsncmp(name, L"GPU Submission", 14) == 0) return "GPU Submission";
  return nullptr;
}

struct PacingThread {
  DWORD tid = 0;
  const char* kind = nullptr;
  int level = 0;  // relative priority currently applied
};

void pacing_priority_watcher() {
  const DWORD pid = GetCurrentProcessId();
  std::vector<PacingThread> threads;
  std::vector<DWORD> seen;
  const int bump_level = [] {
    const char* v = std::getenv("NHL_PRIORITY_LEVEL");
    const int l = (v && *v) ? int(std::strtol(v, nullptr, 10)) : THREAD_PRIORITY_TIME_CRITICAL;
    return (l >= THREAD_PRIORITY_HIGHEST && l <= THREAD_PRIORITY_TIME_CRITICAL) ? l : THREAD_PRIORITY_TIME_CRITICAL;
  }();
  const DWORD start = GetTickCount();
  DWORD last_scan = 0;
  bool named_complete = false;

  auto has = [&](DWORD tid) {
    for (const auto& t : threads) {
      if (t.tid == tid) return true;
    }
    return false;
  };

  for (;;) {
    const bool live = g_match_live.load(std::memory_order_relaxed);
    const bool front = game_in_front();
    const DWORD present_tid = g_present_tid.load(std::memory_order_relaxed);
    const DWORD now = GetTickCount();

    // Rescan the thread list while the named threads are still missing (first seconds), then
    // every 2 s to pick up a restarted one. A snapshot walks every thread on the system, so
    // it is not done per tick.
    if (!named_complete || now - last_scan >= 2000) {
      last_scan = now;
      seen.clear();
      const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te;
        te.dwSize = sizeof(te);
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
          if (te.th32OwnerProcessID == pid) seen.push_back(te.th32ThreadID);
        }
        CloseHandle(snap);
      }
      for (size_t i = 0; i < threads.size();) {
        bool alive = false;
        for (DWORD tid : seen) {
          if (tid == threads[i].tid) { alive = true; break; }
        }
        if (alive) ++i;
        else threads.erase(threads.begin() + static_cast<ptrdiff_t>(i));
      }
      int named = 0;
      for (const auto& t : threads) {
        if (t.kind != nullptr && t.kind[0] == 'G') ++named;
      }
      for (DWORD tid : seen) {
        if (has(tid)) continue;
        const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
        if (!h) continue;
        PWSTR desc = nullptr;
        if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc) {
          if (const char* k = pacing_kind(desc)) {
            threads.push_back(PacingThread{tid, k, 0});
            ++named;
          }
          LocalFree(desc);
        }
        CloseHandle(h);
      }
      named_complete = named >= 3 || (now - start) >= 20000;
    }

    // The UI/present thread is identified by itself (rex_note_present_thread), not by name.
    if (present_tid && !has(present_tid)) {
      const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_INFORMATION, FALSE, present_tid);
      if (h) {
        CloseHandle(h);
        threads.push_back(PacingThread{present_tid, "present", 0});
      }
    }

    for (auto& t : threads) {
      const int want = (live && !front) ? bump_level : THREAD_PRIORITY_HIGHEST;
      if (t.level == want) continue;
      const HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_SET_INFORMATION, FALSE, t.tid);
      if (!h) continue;
      const int cur = GetThreadPriority(h);
      if (cur == want) {
        t.level = want;
      } else if (SetThreadPriority(h, want)) {
        REXLOG_INFO("[nhl-priority] {} thread {} priority {} -> {}{}", t.kind, t.tid, cur, want,
                    (want == bump_level && bump_level != THREAD_PRIORITY_HIGHEST && live && !front)
                        ? " (match live, game not in front)"
                        : "");
        t.level = want;
      }
      CloseHandle(h);
    }
    Sleep(250);
  }
}

}  // namespace

void rex_start_pacing_priority() {
  if (priority_disabled()) {
    REXLOG_INFO("[nhl-priority] disabled via NHL_PRIORITY");
    return;
  }
  REXLOG_INFO("[nhl-priority] GPU VSync/Commands/Submission + present -> HIGHEST; TIME_CRITICAL while a match is live and the game is not in front");
  std::thread(pacing_priority_watcher).detach();
}

void rex_note_match_live(bool live) {
  g_match_live.store(live, std::memory_order_relaxed);
}

void rex_note_present_thread() {
  if (g_present_tid.load(std::memory_order_relaxed) == 0) {
    g_present_tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
  }
}

void rex_pin_pcores_if_hybrid() {
  if (env_disabled()) {
    std::fprintf(stderr, "[nhl-affinity] disabled via NHL_PIN_PCORES\n");
    return;
  }

  const HANDLE proc = GetCurrentProcess();

  // Size the CPU-set buffer (first call with a null buffer returns the length).
  ULONG bytes = 0;
  GetSystemCpuSetInformation(nullptr, 0, &bytes, proc, 0);
  if (bytes == 0) return;  // API unavailable / no info — leave scheduling to the OS.

  std::vector<unsigned char> buf(bytes);
  if (!GetSystemCpuSetInformation(
          reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()), bytes,
          &bytes, proc, 0)) {
    return;
  }

  // Walk the variable-length records, tracking the max EfficiencyClass (P-cores
  // report the highest value) and collecting the CPU-set Ids in that class.
  BYTE max_eff = 0;
  bool multiple_classes = false;
  BYTE first_eff = 0;
  bool first_seen = false;
  std::vector<ULONG> pcore_ids;

  auto walk = [&](auto visitor) {
    ULONG off = 0;
    while (off + sizeof(SYSTEM_CPU_SET_INFORMATION) <= bytes) {
      auto* info = reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data() + off);
      if (info->Size == 0) break;
      if (info->Type == CpuSetInformation) visitor(info->CpuSet);
      off += info->Size;
    }
  };

  // Pass 1: find the highest efficiency class and whether the system is hybrid.
  walk([&](const auto& cs) {
    if (!first_seen) { first_eff = cs.EfficiencyClass; first_seen = true; }
    else if (cs.EfficiencyClass != first_eff) { multiple_classes = true; }
    if (cs.EfficiencyClass > max_eff) max_eff = cs.EfficiencyClass;
  });

  if (!first_seen) return;
  if (!multiple_classes) {
    // Single efficiency class (AMD / non-hybrid Intel) — nothing to gain.
    std::fprintf(stderr, "[nhl-affinity] non-hybrid CPU; no P-core pinning\n");
    return;
  }

  // Pass 2: collect the P-core (max EfficiencyClass) CPU-set Ids.
  walk([&](const auto& cs) {
    if (cs.EfficiencyClass == max_eff) pcore_ids.push_back(cs.Id);
  });

  // Every thread of the process inherits the default set, and the sim, render, job, GPU
  // command and vblank threads all run at once: on a chip with few P-cores (2P+8E laptops)
  // pinning them to 4 logical processors costs more than the E-cores would.
  constexpr size_t kMinPinned = 8;
  if (pcore_ids.size() < kMinPinned) {
    std::fprintf(stderr,
                 "[nhl-affinity] hybrid CPU with only %zu P-core logical processors; no pinning\n",
                 pcore_ids.size());
    return;
  }

  if (SetProcessDefaultCpuSets(proc, pcore_ids.data(),
                               static_cast<ULONG>(pcore_ids.size()))) {
    std::fprintf(stderr,
                 "[nhl-affinity] hybrid CPU: pinned process default to %zu "
                 "P-cores (EfficiencyClass %u)\n",
                 pcore_ids.size(), static_cast<unsigned>(max_eff));
  } else {
    std::fprintf(stderr,
                 "[nhl-affinity] SetProcessDefaultCpuSets failed (err %lu)\n",
                 GetLastError());
  }
}

// 1 ms system timer for this process. Windows only gives a process a finer timer
// than its 15.6 ms default when that process asks (Windows 10 2004+), and the SDK
// paces with Sleep(1): the guest vblank worker (shared/performance/frame_pacing.cpp's 1000 Hz
// rate), the GPU thread's WAIT_REG_MEM wait and the timer queue. Unrequested, each
// of those sleeps lasts ~15.6 ms, so vblanks arrive in bursts and frames are
// presented unevenly. Also opts out of Windows 11 power throttling, which drops a
// background or occluded process back to the coarse timer and to EcoQoS cores.
// Held for the process lifetime. NHL_TIMER_RESOLUTION=0 skips it, for A/B.
void rex_request_timer_resolution() {
  if (const char* v = std::getenv("NHL_TIMER_RESOLUTION"); v && std::strcmp(v, "0") == 0) {
    std::fprintf(stderr, "[nhl-timer] disabled via NHL_TIMER_RESOLUTION\n");
    return;
  }
  const MMRESULT result = timeBeginPeriod(1);
  PROCESS_POWER_THROTTLING_STATE throttling = {};
  throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED |
                           PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  throttling.StateMask = 0;
  BOOL unthrottled = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
                                           &throttling, sizeof(throttling));
  if (!unthrottled) {
    // IGNORE_TIMER_RESOLUTION is Windows 11 only; Windows 10 refuses the whole mask for it.
    throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    unthrottled = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
                                        &throttling, sizeof(throttling));
  }
  std::fprintf(stderr, "[nhl-timer] 1 ms timer %s, power throttling %s\n",
               result == TIMERR_NOERROR ? "on" : "unavailable",
               unthrottled ? "off" : "unchanged");
}
