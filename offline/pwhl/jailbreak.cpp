// Offline Jailbreak goal presentation. Stage the match's own skaters on the
// render thread, after playback and before culling. This never moves a
// simulation body or changes the game camera director's state.
#include "offline/pwhl/pwhl.h"
#include "offline/presentation/referee.h"
#include "offline/presentation/rig.h"
#include "offline/pwhl/jailbreak_sequence.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <rex/hook.h>
#include <rex/logging.h>
#include "generated/default/nhllegacy_init.h"
#include "shared/runtime/guest_memory.h"
#include "online/client/match/goal_camera.h"
#include "online/client/match/match_rules.h"
#include "online/client/netplay/sim_pass.h"

namespace nhl::pwhl {
namespace {

using namespace nhl::presentation;

struct Pose : Rig {
  void animate(int role, float frame, float mirror, Vec teammateEyes) {
    using namespace sequence;
    const auto [x, y, z, heading, push] = role == 0   ? sample(freed, frame)
                                          : role == 1 ? sample(left, frame)
                                                      : sample(right, frame);
    const float support = role == 0 ? kBoxFloor * sample(boxSupport, frame)[0] : 0.f;
    const float flank = role == 2 ? -1.f : 1.f;
    const float tapFrame = role == 1 ? kFirstTap : kSecondTap;
    const float beat = role == 2 ? frame - 2 - 10 * std::clamp((frame - kCut) / 45.f, 0.f, 1.f) : frame;
    const auto [lift, strike, nod, lean, look, tilt] = role == 0 ? sample(answer, frame) : sample(knocks, beat);
    const float knock = role ? sample(contact, beat)[0] : 0.f;
    const auto [pull, level, coil, brace] = role == 1 ? sample(scorerKnock, frame) : sample(teammateKnock, frame);
    const auto [weight, twist, bank, bendForward, glance] = role == 0   ? sample(freedOut, frame)
                                                            : role == 1 ? sample(scorerOut, frame)
                                                                        : sample(teammateOut, frame);
    const float depart = sample(exitBlend, frame - tapFrame)[0];
    const float shoulderTurn = knock * coil * flank + depart * twist;
    const float height = y + support;
    auto local = [&](float px, float py, float pz) {
      float dx = px - x, dz = pz - z;
      return Vec{dx * std::cos(heading) + dz * std::sin(heading), py,
                 mirror * (dz * std::cos(heading) - dx * std::sin(heading))};
    };
    place({}, 0);
    const Vec shift = Vec{0, height, 0} - pos(2);
    for (int i = 2; i <= 168; ++i) row[i][3] = row[i][3] + shift;
    // Take out any residual shoulder turn in the source pose first.
    Vec shoulders = pos(81) - pos(112);
    if (shoulders.z < 0) shoulders = shoulders * -1.f;
    rotate(3, 141, pos(2), {0, 1, 0}, -std::atan2(shoulders.x, shoulders.z));
    const float inclination = lean + knock * (brace - lean) + depart * (bendForward - lean);
    aim(3, 141, pos(2), pos(7) - pos(2), {inclination, 1, mirror * bank * depart});
    rotate(3, 141, pos(2), {0, 1, 0}, -mirror * shoulderTurn);
    if (role == 0) {
      rotate(7, 79, pos(7), {0, 0, 1}, nod * (1 - depart) + .045f * depart);
      rotate(7, 79, pos(7), {0, 1, 0}, -mirror * (look * (1 - depart) + glance * depart));
    } else {
      const Vec target = local(teammateEyes.x, teammateEyes.y, mirror * teammateEyes.z);
      lookAt(target, inclination, depart, mirror * (shoulderTurn + glance), nod, mirror * flank * look);
    }

    // The flanking skaters knock with their inside hands. Both targets
    // are on the same hinged panel, either side of its centre line.

    float side = role == 0 ? mirror : mirror * flank;
    int nearArm = (pos(81).z > pos(112).z) == (side > 0) ? 81 : 112;
    float narrow = role == 0 ? sample(clearance, frame)[0] : 0.f;
    const int stickArm = nearArm == 81 ? 112 : 81;
    Vec grip{.32f + .07f * lift, 1.08f + support + .14f * lift, -side * (.39f - .17f * narrow)};
    const float tuck = role ? sample(alongGlass, beat)[0] : 0.f;
    Vec gripDirection{.88f, .14f + lift * .35f, -side * .16f};
    Vec hand{.31f + .16f * strike, 1.03f + support + .54f * lift, side * (.34f - .14f * narrow)};
    Vec fist{.85f + .4f * strike, .25f + lift, -side * .15f};
    if (knock > 0) {
      // Pull straight off the glass, letting the elbow open out on the
      // backswing. Keep the contact point fixed as the shoulders follow.
      const Vec hit = local(kGlassX + .135f + pull, level, kGateZ + flank * (.17f + pull * .63f));
      const Vec normal = local(x - 1, 0, z);
      hand = hand * (1 - knock) + hit * knock;
      fist = fist * (1 - knock) + Vec{normal.x, .20f + pull * 1.5f, normal.z} * knock;
    }
    // One moving target per pair of gloves. Offset both wrists along
    // the line of contact by the distance to the padded knuckles.
    auto bump = [&](int other, Vec& wrist, Vec& fingers) {
      float t = frame - (other == 1 ? kFirstTap : kSecondTap);
      float amount = sample(tap, t)[0];
      if (amount <= 0) return;
      auto a = sample(freed, frame);
      auto b = other == 1 ? sample(left, frame) : sample(right, frame);
      Vec direction = Vec{b[0] - a[0], 0, b[2] - a[2]}.unit() * (role ? -1.f : 1.f);
      Vec target = local((a[0] + b[0]) * .5f, other == 1 ? 1.34f : 1.27f, (a[2] + b[2]) * .5f);
      Vec normal = local(x + direction.x, 0, z + direction.z);
      wrist = wrist * (1 - amount) + (target - normal * .14f) * amount;
      fingers = fingers * (1 - amount) + (normal + Vec{0, .14f, 0}) * amount;
    };
    if (!role) {
      bump(1, hand, fist);
      bump(2, grip, gripDirection);
    } else {
      bump(role, hand, fist);
    }

    // The free arm travels forward as the same-side leg extends.
    // The carrying arm stays bent and the stick stays high on the glide.
    const float drive = flank * weight;
    const float wide = role == 1 ? sample(wideCarry, frame)[0] : 0.f;
    hand = hand * (1 - depart) + Vec{.26f + .26f * drive, height + .13f + .14f * drive, side * .36f} * depart;
    grip = grip * (1 - depart) +
           Vec{.36f - .12f * drive - .08f * wide, height + .31f - .055f * drive, -side * (.40f + .12f * wide)} * depart;
    fist = fist * (1 - depart) + Vec{.72f + .32f * drive, -.48f + .40f * drive, -side * .24f} * depart;
    gripDirection = gripDirection * (1 - depart) + Vec{.88f, .18f, -side * .16f} * depart;
    const float angle = tilt * (1 - tuck) - .05f * tuck + .04f * drive - .18f * wide;
    const Vec shaft = Vec{std::sin(angle), std::cos(angle), -side * (.16f - .10f * tuck)}.unit();
    arm(nearArm, hand, fist, {0, 1, 0}, side);
    arm(stickArm, grip, gripDirection, shaft, -side, tuck);
    carry(stickArm, shaft);

    for (int hip : {142, 148}) {
      float s = pos(hip).z > 0 ? 1.f : -1.f;
      float reach = std::max(0.f, push * s * mirror);
      Vec foot{.03f - .35f * reach, .17f + support + .13f * reach, s * (.21f + .17f * reach)};
      float yaw = s * (.16f + .38f * reach), pitch = -.31f * reach;
      if (!role && frame >= kCut && frame < 131) {
        auto [px, py, pz, headingFoot, liftFoot] = s * mirror < 0 ? sample(lead, frame) : sample(trail, frame);
        // Roll around a stationary front contact on the mat. The
        // runner reaches .205 m forward and .17 m below the ankle.
        if (s * mirror > 0 && frame >= 73 && frame <= 84) {
          const float roll = std::clamp((84 - frame) / 3.f, 0.f, 1.f);
          const float rise = .17f * (std::cos(liftFoot) - 1) - .205f * std::sin(liftFoot);
          const float retreat = .205f * (std::cos(liftFoot) - 1) + .17f * std::sin(liftFoot);
          px -= retreat * std::cos(headingFoot) * roll;
          pz -= retreat * std::sin(headingFoot) * roll;
          py += rise * roll;
        }
        float w = std::clamp((131 - frame) / 10.f, 0.f, 1.f);
        foot = foot * (1 - w) + local(px, py, pz) * w;
        yaw = yaw * (1 - w) + mirror * (headingFoot - heading) * w;
        pitch = liftFoot * w;
      }
      if (role && frame > tapFrame) {
        const float t = (frame - tapFrame) * (role == 2 ? .62f : 1.f);
        const auto [forward, width, up, out, toe] =
            s * mirror * flank > 0 ? sample(openTurn, t) : sample(followTurn, t);
        foot = {forward, .17f + up, s * width};
        yaw = s * out;
        pitch = toe;
      }
      // The scorer takes a second short push. The others glide through
      // the cut. Phase zero is the last instant on the inside edge.
      const float phase = frame - (role == 0 ? 138 : role == 1 ? 117 : 141);
      const float skating = sample(exitBlend, phase + 18)[0];
      if (skating > 0) {
        const float blade = s * mirror;
        auto step = [&](float t, float pushing) { return blade == pushing ? sample(power, t) : sample(glide, t); };
        auto track = step(phase, role == 0 ? 1.f : -1.f);
        if (role == 1 && phase > 10) {
          const auto second = step(phase - 27, 1.f);
          const float blend = std::clamp((phase - 10) / 5, 0.f, 1.f);
          for (size_t j = 0; j < track.size(); ++j) track[j] += blend * (second[j] - track[j]);
        }
        auto [forward, width, up, out, toe] = track;
        foot = foot * (1 - skating) + Vec{forward, .17f + up, s * width} * skating;
        yaw = yaw * (1 - skating) + s * out * skating;
        pitch += (toe - pitch) * skating;
      }
      leg(hip, foot, yaw, pitch, s, depart);
    }
    place({x, 0, mirror * z}, mirror * heading);
  }
};

Camera cameraAt(float frame, float side) {
  using namespace sequence;
  const auto [x, y, z, pitch, yaw, lens] = frame < kCut ? sample(glass, frame) : sample(gate, frame);
  return {{x, y, z * side}, {pitch, -1.57079633f + side * yaw, 0}, lens};
}

struct Actor {
  uint32_t id;
  Pose pose;
};

struct Scene {
  uint32_t scratch = 0;
  int player = -1;
  Actor actors[3];

  bool cast(uint8_t* base, uint32_t service, uint32_t id, uint32_t scorer) {
    if (!scratch) scratch = guest::GuestAlloc(3 * kPoseBytes);
    if (!scratch) return false;
    actors[0].id = id;
    // The first tap gives the scorer time to turn up ice ahead of both
    // teammates. Keep a substitute for own goals or a scorer off the ice.
    int count = 1;
    if (scorer != id && scorer / 20 == id / 20 && scorer % 20 < 18) {
      const auto b = body(service, scorer);
      if (REX_LOAD_U32(b + 12) == 2 && REX_LOAD_U32(b + 128)) actors[count++].id = scorer;
    }
    for (uint32_t i = id / 20 * 20; i < id / 20 * 20 + 18 && count < 3; ++i) {
      uint32_t b = body(service, i);
      if (i == id || i == scorer || REX_LOAD_U32(b + 12) != 2 || !REX_LOAD_U32(b + 128)) continue;
      actors[count++].id = i;
    }
    if (count != 3) return false;
    for (auto& a : actors) {
      auto b = body(service, a.id);
      auto bones = REX_LOAD_U32(b + 128);
      if (!bones || !REX_LOAD_U32(b + 12)) return false;
      a.pose.load(base, bones);
    }
    // Retarget the keys to a standing skater when the box player is seated.
    if (REX_LOAD_U32(body(service, id) + 12) != 2) actors[0].pose = actors[1].pose;
    player = int(id);

    REXLOG_INFO("[pwhl] Jailbreak camera: player {} with {} and {}, scorer {}", id, actors[1].id, actors[2].id, scorer);
    return true;
  }
};
// Publish both actors and the cue together so a reset cannot leave a stale
// play request for the next match. Actor indices are in [0, 40).
constexpr int kScorerShift = 6;
constexpr int kActorMask = (1 << kScorerShift) - 1;
constexpr int kPlaying = 1 << (2 * kScorerShift);
std::atomic<int> release{-1};
std::atomic<int> firstTick{-1};
constexpr uint32_t kSitcom = 0x83C1D220;
constexpr uint32_t kAge = kSitcom + 28;
}  // namespace
void JailbreakRelease(uint32_t team, uint32_t player, uint32_t scorer) {
  REXLOG_INFO("[pwhl] rule Jailbreak: shorthanded goal ends a minor of team {} player {}", team, player);
  if (player < 40 && player / 20 == team && player % 20 < 18) {
    firstTick = -1;
    release = int(player | ((scorer & kActorMask) << kScorerShift));
  }
}
bool HideJailbreakScorebug(uint8_t* base) {
  return release.load() >= 0 && firstTick.load() >= 0 && REX_LOAD_U32(kSitcom) == 5 && !REX_LOAD_U8(kSitcom + 22);
}
void EndJailbreak() { release = -1; }
}  // namespace nhl::pwhl

// sub_834D4188 chooses the post-goal script on the first stoppage tick,
// before the camera cue. Route only the two goal requests, while this
// release is pending. The native bench scripts own the card and replay.
// sub_834D21C8 maps scripts.bin entries 53 (home) and 54 (away) to 13/18.
REX_EXTERN(__imp__sub_834D3260);
extern "C" REX_FUNC(sub_834D3260) {
  using namespace nhl::pwhl;
  if (ctx.lr == 0x834D4538 || ctx.lr == 0x834D45B0) {
    // Keep the event and actor arguments. Script 16 goes directly to
    // the skippable replay instead of the bench skate in scripts 13/18.
    if (nhl::online::ArcadeThrees()) {
      ctx.r3.s64 = 16;
      return __imp__sub_834D3260(ctx, base);
    }
    const int pending = release.load();
    if (pending >= 0 && pending < kPlaying && RuleOn(kJailbreak) && REX_LOAD_U32(kSitcom) == 5) {
      const int team = (pending & kActorMask) / 20;
      const int scorer = pending >> kScorerShift;
      // A deflection can make the normal script target the defender.
      // Use the credited scorer and retain the goal event and goalie.
      if (scorer / 20 == team) {
        const int bench = team == 0 ? 13 : 18;
        REXLOG_INFO("[pwhl] Jailbreak bench: script {} for scorer {} (original {})", bench, scorer, ctx.r3.s32);
        ctx.r3.s64 = bench;
        ctx.r4.s64 = team;
        ctx.r5.s64 = scorer;
      }
    }
  }
  __imp__sub_834D3260(ctx, base);
}

// The goal update and its outgoing transition read the same deadline.
// At the game's own transition cue, insert this shot before the wipe,
// STORYTELLER's bench celebration and replay. Keep the
// original pre-roll for the wipe. A skip (+22) still exits immediately.
REX_EXTERN(__imp__sub_83315808);
extern "C" REX_FUNC(sub_83315808) {
  using namespace nhl::pwhl;
  const uint32_t caller = ctx.lr;
  __imp__sub_83315808(ctx, base);
  if (caller != 0x83326DFC && caller != 0x83326978) return;
  if (nhl::online::ArcadeThrees() && REX_LOAD_U32(kSitcom) == 5) {
    // Give the scorer five seconds on the ice. Both the live reaction and
    // outgoing transition read this deadline. Respect skips and zero timers.
    constexpr int kCelebrationTicks = 5 * 30;
    if (!REX_LOAD_U8(kSitcom + 22) && ctx.r3.s32 > 0 && ctx.r3.s32 < kCelebrationTicks)
      ctx.r3.s64 = kCelebrationTicks;
    return;
  }
  ctx.r3.s64 = nhl::referee::Deadline(base, ctx.r3.s32);
  int actor = release.load();
  if (actor < 0 || REX_LOAD_U32(kSitcom) != 5 || REX_LOAD_U8(kSitcom + 22)) return;
  const int age = int(REX_LOAD_U32(kAge));
  // sub_83326950 checks for exactly this many ticks left before the cut.
  const int lead = int(REX_LOAD_U32(0x83CBA564));
  if (actor < kPlaying) {
    // The native scorebug slides off over several HUD updates. Start
    // that exit before the first frame without moving the camera cue.
    constexpr int kHudLead = 7;
    const int untilCut = ctx.r3.s32 - age - lead;
    if (untilCut < 0 || untilCut > kHudLead || !RuleOn(kJailbreak)) return;
    firstTick = age + untilCut;
    if (untilCut != 0) return;
    if (!release.compare_exchange_strong(actor, actor + kPlaying)) return;
    REXLOG_INFO("[pwhl] Jailbreak cue: goal tick {}, transition lead {}", age, lead);
  }
  // The director counts its transition lead back from this deadline.
  ctx.r3.s64 = firstTick.load() + sequence::kBenchCut;
}

REX_EXTERN(__imp__sub_8361CAE8);
extern "C" REX_FUNC(sub_8361CAE8) {
  using namespace nhl::pwhl;

  // The sim publishes the released skater and scorer. Playback owns both
  // the cast and the temporary skinning buffers.
  static Scene scene;
  if (nhl::referee::Render(ctx, base)) return;
  const int cast = release.load() - kPlaying;
  if (cast < 0) {
    scene.player = -1;
    __imp__sub_8361CAE8(ctx, base);
    return;
  }
  const int id = cast & kActorMask;
  const uint32_t service = REX_LOAD_U32(0x83B6DDE8);
  // State 5 is goal presentation. A skip or replay can end it early.
  if (!service || !RuleOn(kJailbreak) || ReadPlayState(base).sitcom != 5) {
    EndJailbreak();
    scene.player = -1;
    __imp__sub_8361CAE8(ctx, base);
    return;
  }
  if (scene.player != id && !scene.cast(base, service, id, cast >> kScorerShift)) {
    EndJailbreak();
    __imp__sub_8361CAE8(ctx, base);
    return;
  }
  const float frame = float(int(REX_LOAD_U32(kAge)) - firstTick.load());
  const float side = id < 20 ? 1.f : -1.f;

  const Camera camera = cameraAt(frame, side);
  // sub_83619A68 queues pointers for asynchronous skinning. Give it
  // persistent guest memory, then restore the original record pointers
  // before playback sees them again.
  uint32_t originals[3] = {};
  Vec teammateEyes{};
  for (int i = 0; i < 3; ++i) {
    auto& a = scene.actors[i];
    // The released skater goes first so both knocks follow the same
    // moving target, including the step down from the raised box floor.
    Pose pose = a.pose;
    pose.animate(i, frame, side, teammateEyes);
    if (i == 0) teammateEyes = pose.eyes();
    auto p = body(service, a.id);
    auto b = REX_LOAD_U32(p + 128);
    if (!b) continue;
    const auto target = scene.scratch + kPoseBytes * i;
    std::memcpy(base + target, base + b, kPoseBytes);
    pose.store(base, target);
    originals[i] = b;
    REX_STORE_U32(p + 128, target);
  }
  // Playback vf+104 (sub_8335CC38) returns the rink prop angles.
  // The first two are the away and home penalty box doors.
  const uint32_t door = service + 16964 + (id < 20 ? 4 : 0);
  const uint32_t saved = REX_LOAD_U32(door);
  put(base, door, sequence::sample(sequence::door, frame)[0]);
  // Keep unrelated skaters and officials from crossing the close-up.
  // Only the playback records are touched and only for this render pass.
  std::array<uint32_t, 44> visibility{};
  for (uint32_t i = 0; i < visibility.size(); ++i) {
    if (i == scene.actors[0].id || i == scene.actors[1].id || i == scene.actors[2].id) continue;
    auto flag = body(service, i) + 12;
    if (REX_LOAD_U32(flag) == 2) {
      visibility[i] = 2;
      REX_STORE_U32(flag, 0);
    }
  }
  shot = &camera;
  __imp__sub_8361CAE8(ctx, base);
  shot = nullptr;
  for (uint32_t i = 0; i < visibility.size(); ++i)
    if (visibility[i]) REX_STORE_U32(body(service, i) + 12, visibility[i]);
  REX_STORE_U32(door, saved);
  for (int i = 0; i < 3; i++)
    if (originals[i]) REX_STORE_U32(body(service, scene.actors[i].id) + 128, originals[i]);
}
// Override only the output values read by this render pass. Stock goal
// shots and gameplay keep updating normally underneath the cut.
REX_EXTERN(__imp__sub_834551C8);
extern "C" REX_FUNC(sub_834551C8) {
  using namespace nhl::pwhl;
  __imp__sub_834551C8(ctx, base);
  if (shot) write(base, ctx.r3.u32, shot->eye);
}
// The goal camera hooks the angles, sub_834553D8, and asks here first.
[[maybe_unused]] static const bool angles_installed = [] {
  nhl::goal_camera::scene_angles = [](uint8_t* base, uint32_t out) {
    using namespace nhl::pwhl;
    if (!shot) return false;
    write(base, out, shot->angles);
    return true;
  };
  return true;
}();
REX_EXTERN(__imp__sub_83434860);
extern "C" REX_FUNC(sub_83434860) {
  __imp__sub_83434860(ctx, base);
  if (nhl::presentation::shot) ctx.f1.f64 = nhl::presentation::shot->lens;
}
