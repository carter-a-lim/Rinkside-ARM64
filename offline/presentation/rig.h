// World-space playback skeleton shared by offline presentation shots.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include "generated/default/nhllegacy_init.h"

namespace nhl::presentation {
inline float get(uint8_t* base, uint32_t a) { return std::bit_cast<float>(uint32_t(REX_LOAD_U32(a))); }
inline void put(uint8_t* base, uint32_t a, float v) { REX_STORE_U32(a, std::bit_cast<uint32_t>(v)); }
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
inline Vec read(uint8_t* base, uint32_t a) { return {get(base, a), get(base, a + 4), get(base, a + 8)}; }
inline void write(uint8_t* base, uint32_t a, Vec v) {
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
struct Rig {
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

  void arm(int upper, Vec goal, Vec fingers, Vec thumb, float side, float tuck = 0.f,
           Vec elbowPole = {}) {
    const int elbow = upper + 2, wrist = upper + 5, last = upper + 29;
    if (elbowPole.dot(elbowPole) == 0) elbowPole = {-.42f, -1, side * .68f};
    auto joint = bend(upper, elbow, wrist, goal, elbowPole);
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

  void lookAt(Vec target, float lean, float depart, float skatingYaw, float nod, float look) {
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

};

struct Camera {
  Vec eye, angles;
  float lens;
};
inline thread_local const Camera* shot = nullptr;
// sub_8335CB90 indexes the presentation service's per-skater records.
inline uint32_t body(uint32_t service, uint32_t id) { return service + 10256 + 144 * id; }

}  // namespace nhl::presentation
