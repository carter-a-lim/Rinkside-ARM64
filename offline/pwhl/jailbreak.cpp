// Offline Jailbreak goal presentation. Stage the match's own skaters on the
// render thread, after playback and before culling. This never moves a
// simulation body or changes the game camera director's state.
#include "offline/pwhl/pwhl.h"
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
#include "online/client/netplay/sim_pass.h"

namespace nhl::pwhl {
namespace {

float get(uint8_t* base, uint32_t a) { return std::bit_cast<float>(uint32_t(REX_LOAD_U32(a))); }
void put(uint8_t* base, uint32_t a, float v) { REX_STORE_U32(a, std::bit_cast<uint32_t>(v)); }
struct Vec {
  float x, y, z;
  Vec operator+(Vec v) const { return {x + v.x, y + v.y, z + v.z}; }
  Vec operator-(Vec v) const { return {x - v.x, y - v.y, z - v.z}; }
  Vec operator*(float k) const { return {x * k, y * k, z * k}; }
  float dot(Vec v) const { return x * v.x + y * v.y + z * v.z; }
  Vec cross(Vec v) const { return {y * v.z - z * v.y, z * v.x - x * v.z, x * v.y - y * v.x}; }
  Vec unit() const { return *this * (1.f / std::max(.00001f, length())); }
  float length() const { return std::sqrt(dot(*this)); }
};
Vec read(uint8_t* base, uint32_t a) { return {get(base, a), get(base, a + 4), get(base, a + 8)}; }
void write(uint8_t* base, uint32_t a, Vec v) {
  put(base, a, v.x);
  put(base, a + 4, v.y);
  put(base, a + 8, v.z);
}
// World space matrices from the skinning job in sub_83619A68. Row 3 is
// translation. Keep the fourth component of every row in the original
// guest format. Joint 1 is the skate root, 2 pelvis, 7 neck, 80/111
// clavicles, 86/117 wrists and 160..168 the stick and grip transforms.
constexpr int kBones = 174;
constexpr uint32_t kPoseBytes = kBones * 64;
struct Pose {
  Vec row[kBones][4];
  Vec pos(int i) const { return row[i][3]; }
  void load(uint8_t* base, uint32_t a) {
    for (auto& bone : row)
      for (auto& v : bone) {
        v = read(base, a);
        a += 16;
      }
  }
  void store(uint8_t* base, uint32_t a) const {
    for (auto& bone : row)
      for (auto v : bone) {
        write(base, a, v);
        a += 16;
      }
  }
  void rotate(int lo, int hi, Vec pivot, Vec axis, float angle, Vec move = {}) {
    float s = std::sin(angle), c = std::cos(angle);
    for (int i = lo; i <= hi; ++i) {
      row[i][3] = row[i][3] - pivot;
      for (auto& v : row[i]) v = v * c + axis.cross(v) * s + axis * (axis.dot(v) * (1 - c));
      row[i][3] = row[i][3] + pivot + move;
    }
  }
  void place(Vec to, float yaw) {
    Vec f = row[1][0], p = pos(1);
    rotate(1, kBones - 1, p, {0, 1, 0}, std::atan2(f.z, f.x) - yaw, to - p);
  }
  void aim(int first, int last, Vec pivot, Vec from, Vec to) {
    Vec axis = from.cross(to);
    float n = axis.length();
    if (n > .00001f) rotate(first, last, pivot, axis * (1.f / n), std::atan2(n, from.dot(to)));
  }
  // Solve a two-link limb, preserving the length of both segments. The
  // pole chooses which side of the line the elbow or knee bends toward.
  Vec bend(int root, int joint, int end, Vec goal, Vec pole) const {
    const float a = (pos(joint) - pos(root)).length();
    const float b = (pos(end) - pos(joint)).length();
    Vec delta = goal - pos(root);
    const float d = std::clamp(delta.length(), std::abs(a - b) + .001f, a + b - .001f);
    Vec axis = delta.unit();
    const float along = (a * a - b * b + d * d) / (2 * d);
    Vec normal = (pole - axis * pole.dot(axis)).unit();
    return pos(root) + axis * along + normal * std::sqrt(std::max(0.f, a * a - along * along));
  }

  void arm(int upper, Vec goal, Vec fingers, Vec thumb, float side, float tuck = 0.f) {
    const int elbow = upper + 2, wrist = upper + 5, last = upper + 29;
    auto joint = bend(upper, elbow, wrist, goal, {-.42f, -1, side * .68f});
    Vec upperArm = (joint - pos(upper)).unit();
    Vec forearm = (goal - joint).unit();
    if (tuck > 0) {
      // Beside the boards the elbow draws back and the forearm opens
      // to the outside. Carry the shaft across a straight wrist instead
      // of pinning the wrist to the hip and turning the hand forward.
      const Vec back = Vec{-1.f, -1.f, side * .10f}.unit();
      const Vec out{.32f, 0, side};
      const Vec relaxed = (out - thumb * out.dot(thumb)).unit();
      upperArm = upperArm * (1 - tuck) + back * tuck;
      forearm = forearm * (1 - tuck) + relaxed * tuck;
      fingers = fingers.unit() * (1 - tuck) + relaxed * tuck;
    }
    aim(upper, last, pos(upper), pos(elbow) - pos(upper), upperArm);
    aim(elbow, last, pos(elbow), pos(wrist) - pos(elbow), forearm);
    // Rotate the glove and fingers at the end of the forearm. Bones
    // 165 and 166 are the matching grip transforms on the stick rig.
    aim(wrist, last, pos(wrist), pos(wrist + 7) - pos(wrist), fingers);
    // Aiming the middle knuckle leaves the glove free to roll. Use the
    // pinky-to-index line to keep the thumb up on either hand, including
    // when the skater held the stick palm-up in the captured pose.
    const Vec axis = fingers.unit();
    const Vec knuckles = pos(wrist + 2) - pos(wrist + 12);
    const Vec across = knuckles - axis * axis.dot(knuckles);
    rotate(wrist, last, pos(wrist), axis, std::atan2(axis.dot(across.cross(thumb)), across.dot(thumb)));
    std::copy_n(row[wrist], 4, row[upper == 81 ? 165 : 166]);
  }

  void carry(int upper, Vec shaft) {
    const int wrist = upper + 5;
    // Balance each skater's shaft in the closed glove, halfway from the
    // butt (160) to the heel (163). Keep the curved blade out of the span.
    const Vec grip = (pos(wrist + 7) + pos(wrist + 8)) * .5f;
    const Vec midpoint = (pos(160) + pos(163)) * .5f;
    const Vec axis = pos(163) - pos(160);
    for (auto first : {160, 167}) {
      int last = first == 160 ? 164 : 168;
      aim(first, last, midpoint, axis, shaft);
      for (int i = first; i <= last; ++i) row[i][3] = row[i][3] + grip - midpoint;
    }
  }

  void leg(int hip, Vec target, float yaw, float pitch, float side, float stride) {
    const int knee = hip + 1, ankle = hip + 2;
    float shinLength = (pos(ankle) - pos(knee)).length();
    const Vec forward{std::cos(yaw), 0, std::sin(yaw)};
    const Vec across{-forward.z, 0, forward.x};
    const Vec blade = forward * std::cos(pitch) + Vec{0, std::sin(pitch), 0};
    const Vec up = across.cross(blade);

    // The boot leans into the push with the shin. Roll around the
    // runner, keeping its contact with the ice as the ankle moves in.
    constexpr float ankleHeight = .17f;
    const Vec runner = target - up * ankleHeight;
    const Vec load = pos(hip) - runner;
    const float edge = stride * std::clamp(std::atan2(load.dot(across), load.dot(up)), -.68f, .68f);
    target = runner + (up * std::cos(edge) + across * std::sin(edge)) * ankleHeight;
    const Vec pole = (forward + Vec{0, 0, side * .08f}) * (1 - stride) + blade * stride;
    auto joint = bend(hip, knee, ankle, target, pole);
    // The thigh twist bone follows the thigh, not the shin. Solve the
    // ankle independently so the blade stays level on a weight transfer.
    Vec thigh = pos(knee) - pos(hip);
    aim(hip + 5, hip + 5, pos(hip), thigh, joint - pos(hip));
    aim(hip, knee, pos(hip), thigh, joint - pos(hip));
    Vec shin = target - pos(knee);
    aim(knee, knee, pos(knee), row[knee][0], shin);
    // Keep the shin pad facing along the skate through the turn.
    const Vec hinge = (pos(hip) - target).cross(pole).unit();
    const Vec spin = shin.unit();
    const Vec pad = row[knee][2];
    rotate(knee, knee, pos(knee), spin, stride * std::atan2(spin.dot(pad.cross(hinge)), pad.dot(hinge)));
    Vec foot = pos(ankle);
    // The toe bone can flex in the source pose. Orient the rigid boot
    // from the actual ankle-to-blade vector instead. Keep its length and
    // align the runner to the ice before applying pitch and edge roll.
    const Vec toBlade = pos(ankle + 1) - foot;
    const Vec neutral = forward * .205f + Vec{0, -ankleHeight, 0};
    const Vec along = neutral.unit();
    aim(ankle, ankle + 2, foot, toBlade, along);
    // Both skate rigs use local -Z for the lateral axis. Preserve
    // handedness even when the captured skate was turned away.
    const Vec lateral = row[ankle][2] * -1.f;
    rotate(ankle, ankle + 2, foot, along, std::atan2(along.dot(lateral.cross(across)), lateral.dot(across)));
    rotate(ankle, ankle + 2, foot, across, pitch);
    rotate(ankle, ankle + 2, foot, blade, edge, pos(knee) + shin.unit() * shinLength - foot);
    std::copy_n(row[ankle], 4, row[hip == 142 ? 154 : 157]);
  }

  Vec eyes() const { return (pos(33) + pos(35)) * .5f; }

  void watchTeammate(Vec target, float lean, float depart, float skatingYaw, float nod, float look) {
    // Unfold the neck independently of the skater's captured crouch.
    // Keep the base anchored between the shoulders as the chest recoils.
    aim(7, 79, pos(7), pos(10) - pos(7), {.18f + lean, 1, 0});

    // The head's local Y points out through the face, X toward the crown.
    // Aim from eye height, then ease into the skating glance after the tap.
    const float eyeHeight = (eyes() - pos(10)).dot(row[10][0].unit());
    const Vec delta = target - pos(10) - Vec{0, eyeHeight, 0};
    const float yaw = (std::atan2(delta.z, delta.x) + look) * (1 - depart) + skatingYaw * depart;
    const float elevation = std::atan2(delta.y, std::hypot(delta.x, delta.z));
    const float pitch = (std::clamp(elevation, -.17f, .38f) + nod) * (1 - depart) - .07f * depart;
    const Vec forward{std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch)};
    aim(10, 77, pos(10), row[10][1], forward);
    // Level the helmet about the sight line. The shoulder wind-up
    // should not roll the eyes away from the player behind the glass.
    const Vec lateral{std::sin(yaw), 0, -std::cos(yaw)};
    const Vec side = row[10][2];
    rotate(10, 77, pos(10), forward, std::atan2(forward.dot(side.cross(lateral)), side.dot(lateral)));
  }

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
      watchTeammate(target, inclination, depart, mirror * (shoulderTurn + glance), nod, mirror * flank * look);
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

struct Camera {
  Vec eye, angles;
  float lens;
};
thread_local const Camera* shot = nullptr;
Camera cameraAt(float frame, float side) {
  using namespace sequence;
  const auto [x, y, z, pitch, yaw, lens] = frame < kCut ? sample(glass, frame) : sample(gate, frame);
  return {{x, y, z * side}, {pitch, -1.57079633f + side * yaw, 0}, lens};
}

// sub_8335CB90 indexes the presentation service's per-skater records.
uint32_t body(uint32_t service, uint32_t id) { return service + 10256 + 144 * id; }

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
  if (nhl::pwhl::shot) ctx.f1.f64 = nhl::pwhl::shot->lens;
}
