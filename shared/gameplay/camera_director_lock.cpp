// Match cameras: one thread at a time in the camera director's end orientation.
//
// The follow cameras (gameplay, shootout, goal and replay cut-ins, Be a Pro / practice)
// mirror their target along the rink when camera state byte +833 ([0x83C9152C]) is 1.
// That byte is the director's end orientation (director = *(0x83B6DD00), vtable
// 0x82233598): getter vf+328 sub_83463040 returns byte +458, or +459 while +461 is set.
//
// Two threads work on it at once:
// - the render thread's director update (sub_83468230) refreshes the camera state every
//   frame through sub_834665C0, and sets +461 while it updates the cut-in camera;
// - the sim thread creates and kills cut-ins (vf+0xC4 sub_834677A0 at goals, shootout
//   attempts, penalty shots, faceoffs; vf+0x34 sub_83467988 every tick), which refresh
//   the same state, and sub_83468D50 sets +459 and +461 around the cut-in's setup;
//   a shootout attempt or penalty shot (sub_83454C70) writes +458 through vf+84.
//
// sub_834665C0 reads the orientation into +833, then asks vf+84 (sub_83434428) for the
// orientation of situations 1 and 12, which WRITES each answer into +458, reads it back
// into +834 / +835 and finally puts +833 back with the setter. A thread that reads +458
// inside that window (or while the other thread has +461 set, when +459 is stale)
// gets the wrong end, stores it into +833 and then "restores" it into +458 for good:
// from then on every follow camera frames the mirror image of its target, so it pans
// the other way as the player skates and drifts off into the boards and the crowd.
// Seen as: shootouts and penalty shots, Test on Ice with an EASHL pro, the goal camera
// that no longer stays on the scorer. The Xbox 360's timing rarely let the two meet.
//
// Each of these functions now holds one recursive lock. They only touch camera data,
// but they make virtual calls into the game, so a lock that cannot be had within a few
// milliseconds is given up and the call runs as before (no deadlock with game locks).
// NHL_CAM_LOCK=0 turns it off (for comparison).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifdef __APPLE__
#include "shared/app/macos/guest_pages.h"
#else
#include <windows.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/gameplay/threes_score.h"
#include "online/client/match/goal_camera.h"
#include "online/client/match/scorer_banner.h"
#include "online/client/netplay/sim_pass.h"

REX_EXTERN(__imp__sub_83468230);
REX_EXTERN(__imp__sub_83468D50);
REX_EXTERN(__imp__sub_83454C70);

// shared/diagnostics/camera_probe.cpp (NHL_CAM_PROBE=1).
void CamProbeRefreshed(uint8_t* base);
void CamProbeCutIn(PPCContext& ctx, uint8_t* base);
void CamProbeCutInOrientation(PPCContext& ctx, uint8_t* base);
// online/client/netplay/sim_camera_gate.cpp (NHL_DET_CAMGATE) and online/client/spectating/observer_camera.cpp (the spectator's
// camera) hook the same functions; they run inside the lock and call the originals themselves.
void CamGateCutIn(PPCContext& ctx, uint8_t* base);
void CamGateCutInKill(PPCContext& ctx, uint8_t* base);
void CamGateReset(PPCContext& ctx, uint8_t* base);
void ObserverCameraRefresh(PPCContext& ctx, uint8_t* base);

namespace {

const bool g_enabled = [] {
  const char* v = std::getenv("NHL_CAM_LOCK");
  return !(v && std::strcmp(v, "0") == 0);
}();

std::recursive_timed_mutex g_director;
std::atomic<uint64_t> g_waited{0}, g_gave_up{0};

template <void (*Original)(PPCContext&, uint8_t*)>
void Locked(PPCContext& ctx, uint8_t* base) {
  if (!g_enabled) return Original(ctx, base);
  std::unique_lock lock(g_director, std::try_to_lock);
  if (!lock.owns_lock()) {
    const uint64_t waited = ++g_waited;
    if (!lock.try_lock_for(std::chrono::milliseconds(4))) {
      const uint64_t gave_up = ++g_gave_up;
      if (gave_up <= 4 || gave_up % 1000 == 0)
        REXLOG_WARN("[camera-lock] director busy for 4 ms, running unlocked ({} times)", gave_up);
    } else if (waited <= 4 || waited % 10000 == 0) {
      REXLOG_INFO("[camera-lock] sim and render threads met in the camera director ({} times)", waited);
    }
  }
  Original(ctx, base);
}

}  // namespace

// The director's context object (*0x83C927AC: made at start-up by sub_834542F0 and handed to the director's
// constructor sub_83462C68, replaced by vf sub_83434080, cleared by the destructor sub_83463298). The refresh calls
// its vfs +40..+60 again and again. Crash reports 2026-11-08..20 (six, 0.23-0.29, online games): after the
// end-of-game win cut-scene the render thread's refresh (sub_834674D8 -> sub_834672F8) read a vtable that was no
// longer one (guest 000157C8) in the middle of its loop: the object was replaced or freed under it.
static constexpr uint32_t kCameraContext = 0x83C927AC;

// A vtable lies in the image's read-only data below the code, a vf inside the code (as in
// shared/runtime/heap_guard.cpp): a freed and reused block rarely starts with such a word.
static bool VtableOk(uint32_t vt) { return vt >= 0x82000000u && vt < uint32_t(REX_CODE_BASE) && (vt & 3) == 0; }
static bool CodeOk(uint32_t fn) { return fn - uint32_t(REX_CODE_BASE) < uint32_t(REX_CODE_SIZE) && (fn & 3) == 0; }

// Reads a guest word only if its page is committed: a stale context pointer can point anywhere.
// The last committed region this thread saw is kept, as in offline/franchise/list_guard.cpp: this runs on
// every refresh (each frame and each sim tick), and a VirtualQuery each time is a system call.
static bool SafeLoadU32(uint8_t* base, uint32_t guest, uint32_t* out) {
  thread_local uintptr_t lo = 0, hi = 0;
  const uintptr_t host = uintptr_t(base + guest + REX_PHYS_HOST_OFFSET(guest));
  if (host < lo || host + 4 > hi) {
#ifdef __APPLE__
    if (!nhl::mac::ReadableRegion(host, lo, hi)) return false;
#else
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(host), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;
    lo = uintptr_t(mbi.BaseAddress);
    hi = lo + mbi.RegionSize;
#endif
    if (host + 4 > hi) return false;
  }
  *out = REX_LOAD_U32(guest);
  return true;
}

// A context whose vtable or used vfs are not in the image is not the context any more.
static bool ContextOk(uint8_t* base, uint32_t obj, uint32_t* vt_out) {
  *vt_out = 0;
  if (obj < 0x10000u || (obj & 3)) return false;  // the bad one read 000157C8
  uint32_t vt = 0;
  if (!SafeLoadU32(base, obj, &vt)) return false;
  *vt_out = vt;
  if (!VtableOk(vt)) return false;
  for (uint32_t slot = 40; slot <= 60; slot += 4)
    if (!CodeOk(REX_LOAD_U32(vt + slot))) return false;
  return true;
}

// A refresh in progress and the context it uses (any thread).
static std::atomic<int> g_refreshing{0};
static std::atomic<uint32_t> g_refresh_obj{0};
static thread_local bool t_in_refresh = false;

// Camera state refresh (end orientation into +833..+835).
static void CheckedRefresh(PPCContext& ctx, uint8_t* base) {
  // Runs inside the lock (Locked below), so the context cannot be replaced between this check and the refresh.
  const uint32_t obj = REX_LOAD_U32(kCameraContext);
  uint32_t vt = 0;
  if (!ContextOk(base, obj, &vt)) {
    static std::atomic<int> logged{0};
    if (logged++ < 8)
      REXLOG_WARN("[camera-lock] camera context {:08X} is not valid (vtable {:08X}); refresh skipped", obj, vt);
    return;
  }
  // Seen by CameraContextFreed even when Locked gave up on the lock and runs unlocked.
  g_refresh_obj.store(obj);
  g_refreshing.fetch_add(1);
  t_in_refresh = true;
  ObserverCameraRefresh(ctx, base);
  t_in_refresh = false;
  g_refreshing.fetch_sub(1);
}

extern "C" REX_FUNC(sub_834665C0) {
  const uint32_t state = ctx.r3.u32;
  Locked<CheckedRefresh>(ctx, base);
  // State +832: "the gameplay camera is on screen" (vf+0x23C, the render thread's +501). While a goal's hold keeps
  // that camera up (online/client/match/goal_camera.h) the sim thread's cut-ins are told what they are without it.
  if (InSimPass() && nhl::goal_camera::Holding()) REX_STORE_U8(state + 832, 0);
  CamProbeRefreshed(base);
}

// vf: replace the context. Under the lock, so it cannot change while a refresh is using it.
extern "C" REX_FUNC(sub_83434080) {
  const uint32_t old = REX_LOAD_U32(kCameraContext);
  Locked<__imp__sub_83434080>(ctx, base);
  static std::atomic<int> logged{0};
  if (logged++ < 8)
    REXLOG_INFO("[camera-lock] camera context {:08X} -> {:08X} (lr {:08X})", old, ctx.r4.u32, uint32_t(ctx.lr));
}

// Called from the engine free hook (shared/runtime/heap_guard.cpp): the live context must not be freed. The
// returned lock is held by the caller across the free, so no locked refresh starts on the block
// while it is being freed.
std::unique_lock<std::recursive_timed_mutex> CameraContextFreed(uint8_t* base, uint32_t ptr, uint32_t lr) {
  std::unique_lock<std::recursive_timed_mutex> held(g_director, std::defer_lock);
  if (!ptr) return held;
  const bool live = ptr == REX_LOAD_U32(kCameraContext);
  const bool in_use = g_refreshing.load() > 0 && ptr == g_refresh_obj.load();
  if (!live && !in_use) return held;
  static std::atomic<int> logged{0};
  if (logged++ < 8)
    REXLOG_WARN("[camera-lock] camera context {:08X} freed while {} (lr {:08X})", ptr,
                live ? "live" : "a refresh uses it", lr);
  // A free from inside the refresh itself cannot wait for it.
  if (t_in_refresh) return held;
  // Take the director, as the refresh does: a locked refresh in progress finishes first. Bounded
  // (a refresh takes microseconds), so a game lock held around this free cannot deadlock.
  if (g_enabled && !held.try_lock_for(std::chrono::seconds(1)))
    REXLOG_WARN("[camera-lock] director busy for 1 s; camera context {:08X} freed unlocked", ptr);
  // A refresh that gave up on the lock (Locked) runs unlocked: wait it out as well.
  for (int i = 0; i < 1000 && g_refreshing.load() > 0 && ptr == g_refresh_obj.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return held;
}

// Director update (render thread): sets +461 around the cut-in camera's update.
extern "C" REX_FUNC(sub_83468230) { Locked<__imp__sub_83468230>(ctx, base); }

// Cut-in setup: +459 = +458 (or flipped), +461 = 1 while the cut-in initialises.
extern "C" REX_FUNC(sub_83468D50) {
  CamProbeCutInOrientation(ctx, base);
  Locked<__imp__sub_83468D50>(ctx, base);
}

// vf+0xC4: create (id != 0) or destroy the cut-in.
extern "C" REX_FUNC(sub_834677A0) {
  CamProbeCutIn(ctx, base);
  // The goal script sends 2 during the player celebration, then 7 for
  // each post-celebration shot. Only the first of those starts the count.
  if (uint32_t(ctx.lr) == 0x834CDA34 && ctx.r4.s32 > 0 && ctx.r6.u32 == 7)
    nhl::arcade::ScoreCutaway();
  nhl::scorer_banner::OnCutIn(base, ctx.r4.s32, ctx.r5.u32);  // goal celebration shots move or hide the scorer card
  nhl::goal_camera::OnCutIn(ctx.r4.s32, ctx.r5.u32);          // and wait for the goal camera's hold
  Locked<CamGateCutIn>(ctx, base);
}

// vf+0x34: per-tick cut-in kill.
extern "C" REX_FUNC(sub_83467988) { Locked<CamGateCutInKill>(ctx, base); }

// Shootout / penalty shot attempt setup (sim thread): +532 from the shooter, then vf+84
// situation 15 writes +458.
extern "C" REX_FUNC(sub_83454C70) { Locked<__imp__sub_83454C70>(ctx, base); }

// Director reset (construction and re-init).
extern "C" REX_FUNC(sub_83454748) { Locked<CamGateReset>(ctx, base); }
