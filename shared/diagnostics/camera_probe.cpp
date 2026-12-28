// Dev aid (NHL_CAM_PROBE=1): which match cameras run and which end they face.
//
// Camera director = sub_8289F480() (also *(0x83B6DD00)). Its end orientation is byte
// +458; while the director updates its cut-in camera (slot +588) it sets +461 and the
// getter sub_83463040 returns +459 instead, which sub_83468D50 sets at cut-in creation
// to +458 or its inverse. sub_834665C0 copies the getter into camera state +833
// ([0x83C9152C]) every frame, and the follow cameras mirror their target when it is 1.
// The probe logs the setter, cut-in creations, +833 changes and the +833 readers that
// ran since the last change, and once a second in play how far off the puck the main camera looks.

#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numbers>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/diagnostics/trajectory_body.h"
#include "online/client/netplay/sim_pass.h"

REX_EXTERN(__imp__sub_83463060);
REX_EXTERN(__imp__sub_83463040);
REX_EXTERN(__imp__sub_83434428);
REX_EXTERN(__imp__sub_83454EE8);
REX_EXTERN(__imp__sub_833FB6E8);
REX_EXTERN(__imp__sub_83414DF8);
REX_EXTERN(__imp__sub_834325B8);
REX_EXTERN(__imp__sub_83439B68);
REX_EXTERN(__imp__sub_83439DD8);
REX_EXTERN(__imp__sub_8343A4D0);
REX_EXTERN(__imp__sub_8343AB20);
REX_EXTERN(__imp__sub_8343AE18);
REX_EXTERN(__imp__sub_83444B40);
REX_EXTERN(__imp__sub_834457D0);
REX_EXTERN(__imp__sub_8345F298);
REX_EXTERN(__imp__sub_8345F800);

namespace {

constexpr uint32_t kCameraState = 0x83C9152C;
constexpr uint32_t kDirector = 0x83B6DD00;

const bool g_on = [] {
  const char* v = std::getenv("NHL_CAM_PROBE");
  return v && *v && *v != '0';
}();

std::mutex g_mu;
uint32_t g_seen = 0;  // bit per reader, since the last report
std::string g_last_report;
int g_last[6] = {-1, -1, -1, -1, -1, -1};
uint64_t g_frames = 0;

constexpr const char* kReaders[] = {"83414DF8", "834325B8", "83439B68", "83439DD8", "8343A4D0", "8343AB20",
                                    "8343AE18", "83444B40", "834457D0", "8345F298", "8345F800", "SO1:834469B0", "SO2:83447300", "SO3:83447C50"};

void Seen(int i) {
  if (!g_on) return;
  std::lock_guard lock(g_mu);
  g_seen |= 1u << i;
}

void Report(uint8_t* base) {
  const uint32_t state = REX_LOAD_U32(kCameraState);
  const uint32_t dir = REX_LOAD_U32(kDirector);
  if (!state || !dir) return;
  const int now[6] = {REX_LOAD_U8(dir + 458), REX_LOAD_U8(dir + 459), REX_LOAD_U8(dir + 461),
                      REX_LOAD_U8(state + 833), REX_LOAD_U8(state + 834), REX_LOAD_U8(state + 835)};
  std::lock_guard lock(g_mu);
  ++g_frames;
  std::string readers;
  for (int i = 0; i < int(std::size(kReaders)); ++i)
    if (g_seen & (1u << i)) readers += std::string(" ") + kReaders[i];
  bool changed = readers != g_last_report;
  for (int i = 0; i < 6; ++i) changed |= now[i] != g_last[i];
  if (!changed && g_frames % 600) return;
  REXLOG_INFO(
      "[cam-probe] f{} dir +458 {} +459 {} +461 {} +8 {} +104 {} +440 {} | AD+424 {} | state +833 {} +834 {} +835 {} | "
      "readers:{}",
      g_frames, now[0], now[1], now[2], int32_t(REX_LOAD_U32(dir + 8)), uint8_t(REX_LOAD_U8(dir + 104)), int32_t(REX_LOAD_U32(dir + 440)),
      uint8_t(REX_LOAD_U8(0x83C87508 + 424)), now[3], now[4], now[5], readers.empty() ? " -" : readers);
  for (int i = 0; i < 6; ++i) g_last[i] = now[i];
  g_last_report = readers;
  g_seen = 0;
}

// The main camera's heading against the puck's direction from it: a follow camera at the wrong end looks
// at the puck's mirror image. Cut-ins (ids above 0x17) frame something else.
void ReportAim(uint8_t* base) {
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const uint32_t dir = REX_LOAD_U32(kDirector), puck = REX_LOAD_U32(0x83C1D274);
  if (now - last < std::chrono::seconds(1) || !dir || !puck || !ReadPlayState(base).live()) return;
  const uint32_t id = REX_LOAD_U32(dir + 0x1C0), camera = REX_LOAD_U32(dir + 584), body = REX_LOAD_U32(puck + 0x20);
  if (id > 0x17 || REX_LOAD_U8(dir + 461) || !camera || !body || !nhl::trajectory::BodySize(REX_LOAD_U32(body))) return;
  last = now;
  const auto f = [&](uint32_t at) { return std::bit_cast<float>(uint32_t(REX_LOAD_U32(at))); };
  const float x = f(camera + 16), z = f(camera + 24), px = f(body + nhl::trajectory::kPosition), pz = f(body + nhl::trajectory::kPosition + 8);
  const float off = std::remainder(f(camera + 36) - std::atan2(px - x, pz - z), 2 * std::numbers::pi_v<float>);
  REXLOG_INFO("[cam-probe] aim: id {} end {} ends swapped {} camera ({:.1f},{:.1f}) puck ({:.1f},{:.1f}) off {:.0f} deg", id,
              uint8_t(REX_LOAD_U8(dir + 458)), uint8_t(REX_LOAD_U8(0x83C87508 + 424)), x, z, px, pz,
              std::abs(off) * 180 / std::numbers::pi_v<float>);
}

}  // namespace

void CamProbeSeenShootout(int which) { Seen(11 + which); }

extern "C" REX_FUNC(sub_83463060) {
  // sub_834665C0 puts its own reading back every frame (lr 834669C4): only log changes there.
  const uint32_t field = REX_LOAD_U8(ctx.r3.u32 + 461) ? 459 : 458;
  if (g_on && uint32_t(ctx.lr) != 0x834669C4 && REX_LOAD_U8(ctx.r3.u32 + field) != ctx.r4.u8)
    REXLOG_INFO("[cam-probe] set end orientation {} (461={}) from {:08X}", ctx.r4.u8,
                uint8_t(REX_LOAD_U8(ctx.r3.u32 + 461)), uint32_t(ctx.lr));
  __imp__sub_83463060(ctx, base);
}

// vf+0x40: a goalie's camera (12, 13) in place of the skater's. A faceoff's cut-in asks for it too (0x834C6D5C), and
// only some have one: NHL_TEST_NO_CUTIN_GOALIE_CAMERA=1 (rigs) leaves that out, as a faceoff without one does.
extern "C" REX_FUNC(sub_83454EE8) {
  static const bool no_cutin = std::getenv("NHL_TEST_NO_CUTIN_GOALIE_CAMERA") != nullptr;
  const uint32_t self = ctx.r3.u32, lr = uint32_t(ctx.lr), had = REX_LOAD_U32(self + 0x1BC);
  if (no_cutin && lr == 0x834C6D5C) return;
  __imp__sub_83454EE8(ctx, base);
  if (g_on)
    REXLOG_INFO("[cam-probe] goalie camera: requested {} -> {}, player {}, apply {} from {:08X}", had, REX_LOAD_U32(self + 0x1BC),
                int32_t(REX_LOAD_U32(self + 8)), uint8_t(REX_LOAD_U8(self + 0x1FF)), lr);
}

// vf84: recompute +458 for a game situation (r4). sub_834665C0 asks for 1 and 12 every frame.
extern "C" REX_FUNC(sub_83434428) {
  const uint32_t self = ctx.r3.u32, situation = ctx.r4.u32, lr = uint32_t(ctx.lr);
  const uint8_t before = REX_LOAD_U8(self + 458);
  __imp__sub_83434428(ctx, base);
  if (g_on && lr != 0x83466964 && lr != 0x83466994) {
    static uint32_t last_key = 0;
    const uint32_t key = (situation << 16) ^ (REX_LOAD_U8(self + 458) << 8) ^ (REX_LOAD_U32(self + 8) & 0xFF) ^ lr;
    if (key != last_key) {
      last_key = key;
      REXLOG_INFO("[cam-probe] situation {} -> +458 {} (was {}) focus {} AD+424 {} from {:08X}", situation,
                  uint8_t(REX_LOAD_U8(self + 458)), before, int32_t(REX_LOAD_U32(self + 8)), uint8_t(REX_LOAD_U8(0x83C87508 + 424)), lr);
    }
  }
}

// Game state byte +424 setter (read by vf84).
extern "C" REX_FUNC(sub_833FB6E8) {
  if (g_on)
    REXLOG_INFO("[cam-probe] AD+424 {} -> {} (obj {:08X}) from {:08X}", uint8_t(REX_LOAD_U8(ctx.r3.u32 + 424)), ctx.r4.u8,
                ctx.r3.u32, uint32_t(ctx.lr));
  __imp__sub_833FB6E8(ctx, base);
}

// Called by shared/gameplay/camera_director_lock.cpp, which hooks these functions.
// Cut-in setup sub_83468D50: r4 non-zero = keep, r5 = camera, r6 non-zero = flip +458 into +459.
void CamProbeCutInOrientation(PPCContext& ctx, uint8_t* base) {
  if (g_on)
    REXLOG_INFO("[cam-probe] cut-in orient r4={} r5={:08X} flip={} +458={} from {:08X}", ctx.r4.u8, ctx.r5.u32,
                ctx.r6.u8, uint8_t(REX_LOAD_U8(ctx.r3.u32 + 458)), uint32_t(ctx.lr));
}

// vf+0xC4 sub_834677A0.
void CamProbeCutIn(PPCContext& ctx, uint8_t* base) {
  if (g_on && ctx.r4.s32 != 0)
    REXLOG_INFO("[cam-probe] cut-in id {} target {:08X} extra {:08X} mode {} from {:08X}", ctx.r4.s32, ctx.r5.u32,
                ctx.r6.u32, ctx.r7.s32, uint32_t(ctx.lr));
}

// After sub_834665C0.
void CamProbeRefreshed(uint8_t* base) {
  if (!g_on) return;
  Report(base);
  ReportAim(base);
}

// Experiment: NHL_CAM_FORCE=0|1 makes the director's end orientation that value.
// Ignored online (NHL_ONLINE set): the sim reads this getter, and one copy forcing it
// would split a lockstep match.
extern "C" REX_FUNC(sub_83463040) {
  static const int forced = [] {
    const char* online = std::getenv("NHL_ONLINE");
    if (online && *online && std::strcmp(online, "0") != 0) return -1;
    const char* v = std::getenv("NHL_CAM_FORCE");
    return v && *v ? std::atoi(v) : -1;
  }();
  __imp__sub_83463040(ctx, base);
  if (forced >= 0) ctx.r3.u64 = uint64_t(forced);
}

#define READER(i, addr)                 \
  extern "C" REX_FUNC(sub_##addr) {     \
    Seen(i);                            \
    __imp__sub_##addr(ctx, base);       \
  }
READER(0, 83414DF8)
READER(1, 834325B8)
READER(2, 83439B68)
READER(3, 83439DD8)
READER(4, 8343A4D0)
READER(5, 8343AB20)
READER(6, 8343AE18)
READER(7, 83444B40)
READER(8, 834457D0)
READER(9, 8345F298)
READER(10, 8345F800)
