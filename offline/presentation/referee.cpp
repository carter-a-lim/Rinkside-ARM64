// A local broadcast insert between the whistle and the penalty replay.
// Add time at the native replay cue, after the entire player reaction.
#include "offline/presentation/referee.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include "offline/presentation/referee_voice.h"
#include "offline/presentation/signals.h"
#include "online/client/netplay/netplay.h"
#include "online/client/network/online.h"
#include "online/client/spectating/observer.h"
#include "shared/gameplay/skater_state.h"
#include "shared/runtime/guest_memory.h"

REX_EXTERN(__imp__sub_8361CAE8);
REX_EXTERN(sub_83614AD0);

namespace nhl::referee {
namespace {
using namespace presentation;
using skaters::kPenaltyBox;
constexpr uint32_t kSitcom = 0x83C1D220;
constexpr uint32_t kOfficial = 40;
constexpr float kPi = 3.14159265f;
std::atomic<int> transition{-1};
std::atomic<bool> on_camera{false};
std::atomic<bool> ready{false};
std::atomic<bool> hold_booth{false};
constexpr int kShotTicks = 180;

bool enabled(const char* name, bool fallback) {
  const auto* value = std::getenv(name);
  return value && *value ? *value != '0' : fallback;
}

// The pending list is already empty on most whistles. Read the copy
// sub_83324440 committed for this stoppage (+88, stride 6, count +2169).
struct Call {
  unsigned team, slot, type, flags;

  Announcement describe(PPCContext& ctx, uint8_t* base) const {
    const auto entry = 0x83D1F7E0 + 76 * (team * 20 + slot);
    const auto table = REX_LOAD_U32(entry + 4);
    Announcement line;
    line.team = team ? "Visiting team" : "Home team";
    if (table && REX_LOAD_U32(entry + 12) == slot) {
      // Roster slots 24 and 25 are STL and SJS. The favorite-team menu reverses them.
      static constexpr const char* markets[] = {
          "Anaheim", "Winnipeg", "Boston", "Buffalo", "Calgary", "Carolina", "Chicago", "Colorado",
          "Columbus", "Dallas", "Detroit", "Edmonton", "Florida", "Los Angeles", "Minnesota", "Montreal",
          "Nashville", "New Jersey", "Islanders", "Rangers", "Ottawa", "Philadelphia", "Utah", "Pittsburgh",
          "Saint Louis", "San Jose", "Tampa Bay", "Toronto", "Vancouver", "Washington",
          "Seattle", "Vegas"};
      const unsigned club = REX_LOAD_U16(table + 4);
      if (club < std::size(markets)) line.team = markets[club];
      // Same accessor as the jersey stamp, including alternate lineups.
      rex::CallFrame call(ctx);
      call.ctx.r1.u32 -= 0x100;
      call.ctx.r3.u64 = entry;
      sub_83614AD0(call.ctx, base);
      const auto number = call.ctx.r3.u32;
      if (number && number <= 99) line.number = number;
    }
    line.duration = flags == 4 ? "Major penalty" : flags == 2 ? "Four minutes" : "Minor penalty";
    // Indices match the game's penalty name table at 0x839C9A20.
    static constexpr const char* names[] = {
        "", "abuse of officials", "attempt to injure", "boarding", "charging", "checking from behind",
        "cross checking", "delay of game", "diving", "elbowing", "fighting", "instigating", "game misconduct",
        "goaltender interference", "high sticking", "holding", "holding the stick", "hooking", "interference",
        "misconduct", "holding", "hooking", "tripping", "roughing", "slashing", "spearing", "tripping",
        "unsportsmanlike conduct", "roughing"};
    if (type && type < std::size(names)) line.foul = names[type];
    if (type == 12 || type == 19 || (type == 2 && flags == 32)) {
      line.duration = type == 19 ? "Ten minute misconduct" :
                      type == 12 ? "Game misconduct" : "Match penalty for attempt to injure";
      line.foul.clear();
    }
    return line;
  }
};

// Diagnostic reel. Exercise the same pose, camera and mixer paths for
// all 28 entries without imposing 28 penalties on the simulation.
constexpr unsigned kReel[] = {15, 16, 20, 17, 24, 26, 14, 1, 2, 3, 4, 5, 6, 7, 8,
                              9, 10, 11, 12, 13, 18, 19, 21, 22, 23, 25, 27, 28};

int ShotCount() {
  static const bool reel = enabled("NHL_REFEREE_SIGNAL_REEL", false);
  return reel ? int(std::size(kReel)) : 1;
}

struct Take {
  int start = -1, last = -1, index = -1;
  bool spoken = false, requested = false;
  Rig stance{};
  float best = 100.f;
  int sampled = -1;

  // A raised arm carries a shrug, a twisted jersey and often an
  // exaggerated face. Search for a relaxed frame before the cut.
  void sample(uint8_t* base, uint32_t original, int age) {
    if (age == sampled) return;
    sampled = age;
    Rig source;
    source.load(base, original);
    source.place({}, 0);
    const auto center = source.pos(2);
    if (!(center.y > .55f && center.y < 1.25f)) return;
    for (int i = 2; i <= 168; ++i) source.row[i][3] = source.pos(i) - center;
    const Vec neck = source.pos(7);
    if (neck.y < .51f) return;
    const Vec shoulders = source.pos(112) - source.pos(81);
    const float hands = std::max(source.pos(86).y, source.pos(117).y);
    const float cost = 5 * std::abs(shoulders.y) + std::abs(shoulders.x) +
                       2 * std::abs(neck.z) + std::abs(neck.x) +
                       1.3f * std::max(0.f, hands) + .002f * std::abs(age - 145);
    if (cost >= best) return;
    best = cost;
    start = age;
    stance = source;
  }
  std::chrono::steady_clock::time_point tick_time;

  void stop() {
    if (requested) StopSpeaking();
    if (spoken) REXLOG_INFO("[referee] cut back to broadcast");
    start = last = index = sampled = -1;
    best = 100.f;
    requested = spoken = false;
  }

  // Use the fractions between 30 Hz ticks on faster displays. A pause
  // or dropped frame cannot advance the animation past the game clock.
  float time(int age, int since) {
    const auto now = std::chrono::steady_clock::now();
    if (age != last) tick_time = now;
    last = age;
    const float fraction = std::chrono::duration<float>(now - tick_time).count() * 30;
    return std::min(174.f, (since + std::min(fraction, .99f)) * 166.f / kShotTicks);
  }

  // Build each finger from the metacarpals. A pointing hand may
  // already be partly closed, so solve absolute joint angles rather
  // than adding a curl to the pose the director happened to select.
  static void shapeHand(Rig& pose, int wrist, float grip) {
    const Vec along = (pose.pos(wrist + 7) - pose.pos(wrist)).unit();
    const Vec across = pose.pos(wrist + 2) - pose.pos(wrist + 12);
    const Vec palm = across.cross(along).unit() * (wrist == 117 ? 1.f : -1.f);
    for (int knuckle : {wrist + 2, wrist + 7, wrist + 12, wrist + 17}) {
      int j = knuckle;
      for (float bend : {1.38f, 3.07f, 4.06f}) {
        const float angle = bend * grip;
        const Vec direction = along * std::cos(angle) + palm * std::sin(angle);
        pose.aim(j, knuckle + 3, pose.pos(j), pose.pos(j + 1) - pose.pos(j), direction);
        ++j;
      }
    }
    // Bring the thumb in against the index finger, over a closed fist.
    const Vec index = pose.pos(wrist + 2);
    const Vec tip = index + along * (.044f - .055f * grip) + palm * (.006f + .05f * grip);
    const Vec base = pose.pos(wrist + 21);
    pose.aim(wrist + 21, wrist + 24, base, pose.pos(wrist + 24) - base, tip - base);
    // Fold the thumb across the curled fingers instead of letting it
    // hang below the fist, especially on the two-handed stick grip.
    const Vec joint = pose.pos(wrist + 22);
    const Vec end = pose.pos(wrist + 24);
    const Vec fold = pose.pos(wrist + 8) + palm * .018f;
    pose.aim(wrist + 22, wrist + 24, joint, end - joint, mix(end, fold, grip) - joint);
  }

  Rig animate(float t, float side, unsigned type) const {
    const bool trip = type == 26 || type == 22;
    const bool high_stick = type == 14;
    const bool hook = type == 17 || type == 21;
    const bool holding = type == 15 || type == 16 || type == 20;
    // The pose faces +X. +Z is the official's right, toward the switch.
    const float settle = reach(t, 0, 30);
    // The gaze leads the trunk, the collar leads the reaching hand.
    // Release the point through a lower arc than the approach.
    const float turn = reach(t, 17, 41) - reach(t, 56, 80);
    const float point = reach(t, 25, 47) - reach(t, 61, 82);
    const float release = reach(t, 45, 67);
    const float breath = std::sin(.068f * t - .7f);
    const float load = reach(t, 9, 37) - reach(t, 54, 79);
    const float accent = reach(t, 48, 57) - reach(t, 58, 71);
    const float off = reach(t, 133, 147);
    const float exit = reach(t, 149, 174);
    const float press = reach(t, 1, 15) - reach(t, 64, 82) + off - reach(t, 151, 168);
    const float click = reach(t, 12, 16) - reach(t, 16, 21) + reach(t, 144, 148) - reach(t, 148, 153);
    // Recover to a square stance before the signal. The native recording
    // can already be on its downswing when a short reaction is selected.
    const float signal = reach(t, 82, 101) - reach(t, 121, 141);
    const float raise = high_stick ? reach(t, 83, 105) - reach(t, 120, 141) : 0;
    // Turn over the right skate for a three-quarter view of the sweep.
    // The trunk folds first. The forearm swings through and back while
    // the upper body stays low, then the hips and chest extend.
    const float pivot = trip ? reach(t, 60, 94) - reach(t, 130, 160) : 0.f;
    const float scoop = trip ? reach(t, 79, 98) - reach(t, 124, 142) : 0.f;
    const float sweep = reach(t, 99, 113) - reach(t, 114, 128);
    const float dip = trip ? reach(t, 75, 101) - reach(t, 120, 144) : 0.f;
    const float transfer = .027f * dip + .05f * (1 - settle) + side * .045f * load +
                           .034f * off - .018f * signal - .011f * breath;
    const float height = .986f - .157f * dip - .055f * (1 - settle) - .035f * exit +
                         .008f * breath + .012f * load - .009f * accent;
    const Vec hips{-.151f * dip - .024f * (1 - settle) + .014f * turn, height, transfer};
    Rig pose = stance;
    // Level the chest and uncoil the pointing shoulder. A small weight
    // shift precedes the elbow, with the gaze returning to the table first.
    const Vec shoulders = pose.pos(112) - pose.pos(81);
    pose.rotate(3, 141, {}, {0, 1, 0}, -std::atan2(shoulders.x, shoulders.z));
    pose.aim(3, 141, {}, pose.pos(7), {.12f + .14f * (1 - settle) + .045f * click - .02f * breath, 1, -.045f * side * load + .04f * click});
    pose.rotate(3, 141, {}, {0, 1, 0}, -.19f * side * turn - .085f * raise + .09f * scoop + .18f * exit);
    const float glance = reach(t, 13, 30) - reach(t, 52, 70);
    const float nod = -.18f * (1 - reach(t, 11, 27)) - .065f * click - .048f * accent + .024f * breath;
    pose.lookAt({6, .75f, 0}, .08f, 0, 0, nod, side * .31f * glance - .48f * reach(t, 143, 169) + .065f * raise + .22f * pivot);

    // Send the hips back and the right shoulder down to bring the
    // lower shin within reach. Keep the face directed towards the table.
    if (dip > 0) {
      pose.rotate(3, 141, {}, {0, 0, 1}, -.98f * dip);
      pose.rotate(3, 141, {}, {1, 0, 0}, .19f * dip);
      pose.rotate(7, 79, pose.pos(7), {0, 0, 1}, .38f * dip);
    }

    // Right wrist approaches the belt from outside, then depresses and
    // releases the switch. Keep the palm clear of the jersey on return.
    const Vec low{.12f, -.018f, .30f};
    const Vec mic{.135f, .065f - .017f * click, .226f - .014f * click};
    Vec right = mix(low, mic, press);
    right.z += .22f * press * (1 - press);
    const Vec indicate{.39f - .045f * release, .36f - .085f * release, .50f - .035f * release};
    const float r = side > 0 ? point : 0.f;
    const float l = side < 0 ? point : 0.f;
    const float hold = press * (1 - r);
    // Resolve the receiving arm first so the moving hand or elbow
    // makes contact with the actual joint on this referee.
    const int first = type == 9 ? 1 : -1;
    for (int sign : {first, -first}) {
      const float lift = sign > 0 ? r : l;
      const int shoulder = sign > 0 ? 112 : 81;
      // Let the collar follow the upper arm rather than fixing its socket.
      pose.rotate(shoulder - 1, shoulder + 29, pose.pos(shoulder - 1), {1, 0, 0}, -sign * (.14f * (sign * side > 0 ? turn : 0.f) + .20f * raise + .065f * signal));
      Vec target = sign > 0 ? right : Vec{.10f, -.02f, -.3f};
      target = mix(target, {indicate.x, indicate.y, sign * indicate.z}, lift);
      target.x += (.27f - .20f * release) * lift * (1 - lift);
      target.z += sign * .25f * release * lift * (1 - lift);
      if (sign < 0) target.x += (.09f * (1 - settle) - .055f * turn + .045f * exit) * (1 - lift);
      Vec fingers = mix({.19f, -1, 0}, {.8f, -.6f, -.64f}, sign > 0 ? hold : 0);
      fingers = mix(fingers, {.65f, .05f, sign * .8f}, lift);
      Vec thumb{1 - lift, lift, 0};
      float grip = .21f * (1 - lift);
      Vec pole{-.42f, -1, sign * .68f};
      if (trip && sign > 0) {
        // Begin in front of the body. Swing down around the kneecap,
        // brush the outer shin and let momentum carry the hand back.
        const float arc = 4 * sweep * (1 - sweep);
        const Vec path{.65f - .72f * sweep, -.055f - .047f * sweep - .279f * arc,
                       .244f + .068f * arc};
        target = mix(target, path, scoop);
        grip *= 1 - scoop;
        fingers = mix(fingers, {.91f - 1.8f * sweep, .22f - 1.22f * arc, .07f}, scoop);
        thumb = mix(thumb, {arc, 1.f - 2 * sweep, -.14f}, scoop);
      } else if (trip) {
        // The other hand stays tucked near the ribs.
        target = mix(target, {.415f, .165f, -.135f}, dip);
        fingers = mix(fingers, {.05f, -.3f, .9f}, dip);
      } else if (!high_stick) {
        const Hand hand = Signal(type, t, sign > 0);
        const float u = holding ? (sign > 0 ? reach(t, 78, 96) : reach(t, 81, 99)) - reach(t, 126, 145) :
                        hook ? reach(t, 79, 99) - reach(t, 123, 141) :
                        sign > 0 ? signal : reach(t, 79, 98) - reach(t, 123, 143);
        Vec goal = hand.wrist;
        Vec direction = hand.fingers;
        Vec edge = hand.thumb;
        if ((hook || type == 24) && sign < 0) {
          // Keep the supporting elbow outboard of the ribs. With a
          // downward pole the forearm cuts back through the stomach.
          pole = mix(pole, {.58f, -.38f, -1.f}, u);
        }
        if (holding) {
          // Present a level sleeve. Roll the other palm down over the
          // cuff and close the fingers on the camera side of the arm.
          const float stick = type == 16 ? reach(t, 111, 124) : 0.f;
          const float release = type == 16 ? reach(t, 106, 114) : reach(t, 119, 129);
          const float contact = reach(t, 93, 101) * (1 - release);
          pole = mix(pole, {.55f, .04f, float(sign)}, u * (1 - stick));
          if (sign > 0) {
            const Vec sleeve = pose.pos(86) - pose.pos(83);
            const Vec along = Vec{sleeve.x, 0, sleeve.z}.unit();
            const Vec over{along.z, 0, -along.x};
            const Vec cuff = pose.pos(86) - along * .068f;
            // Seat the palm above the radius, leaving room for the
            // fingers to hook down past the outside of the sleeve.
            goal = mix(goal, cuff - over * .031f + Vec{0, .077f, .017f}, contact);
            direction = mix(direction, over + Vec{0, -.155f, -.18f}, contact);
            edge = mix(edge, along * -1.f, contact);
          }
        }
        if (type == 24 && sign > 0) {
          // Wind up next to the helmet, then strike once. Anchor at
          // the cuff, with the heel of the open hand on the sleeve.
          const Vec forearm = mix(pose.pos(83), pose.pos(86), .68f);
          const float chop = reach(t, 102, 113);
          const float rebound = reach(t, 117, 125);
          goal = mix(goal, forearm + Vec{.012f, .070f, .048f}, chop);
          goal.y += .058f * rebound;
          goal.x += .080f * chop * (1 - chop);
          direction = mix(direction, {-.05f, .675f, -.74f}, chop);
          edge = mix(edge, {.015f, .74f, .675f}, chop);
          pole = mix(pole, {-.18f, -.65f, .98f}, u);
        } else if (type == 9 && sign < 0) {
          // The open palm waits below the elbow as the elbow drops in.
          const Vec elbow = pose.pos(114);
          const float impact = reach(t, 99, 108) - reach(t, 110, 124);
          goal = elbow + Vec{0, -.068f - .115f * (1 - impact), -.105f};
        } else if ((type == 1 || type == 8 || type == 27) && sign > 0) {
          const Vec palm = mix(pose.pos(86), pose.pos(93), .95f);
          goal = palm + Vec{0, -.205f, 0};
        }
        target = mix(target, goal, u);
        target.x += .42f * u * (1 - u);
        fingers = mix(fingers, direction, u);
        fingers.x += 2.6f * u * (1 - u);
        thumb = mix(thumb, edge, u);
        // Roll through thumb-up on the way from the hip to the chest.
        // Interpolating opposing thumb directions straight through zero
        // would flip the wrist in a single frame.
        thumb.y += 3.f * u * (1 - u);
        grip += (hand.grip - grip) * u;
      }
      if (raise > 0) {
        // High sticking: bring both fists out in front before crossing
        // the low arm. Stack them just beside the helmet, then retrace.
        const bool upper = sign > 0;
        const float u = upper ? raise : reach(t, 86, 106) - reach(t, 118, 138);
        const Vec goal = upper ? Vec{.365f, .79f, .235f} : Vec{.40f, .68f, .097f};
        target = mix(target, goal, u);
        target.x += .64f * u * (1.f - u);
        target.y -= .025f * reach(t, 104, 121) * u;
        target.z += .033f * u * std::sin((t - 98) * .12f);
        fingers = mix(fingers, upper ? Vec{.4f, .73f, -.57f} : Vec{.45f, .46f, .78f}, u);
        fingers.x += 2.8f * u * (1 - u);
        thumb = mix(thumb, {-.55f, 1, 0}, u);
        grip += (1 - grip) * u;
      }
      pose.arm(shoulder, target, fingers, thumb.unit(), float(sign), 0, pole);
      shapeHand(pose, shoulder + 5, grip);
    }

    // Log the pelvis-relative arm path for checking front and side
    // clearances in the optional signal reel.
    static const bool trace = enabled("NHL_OFFICIALS_TRACE", false);
    if (trace && (hook || holding || type == 24) && t >= 80 && t < 138) {
      for (int j : {81, 83, 86, 112, 114, 117, 134}) {
        const Vec v = pose.pos(j);
        REXLOG_INFO("[signal-joint] {} {:.2f} {} {:.4f} {:.4f} {:.4f}", type, t, j, v.x, v.y, v.z);
      }
    }

    // A small jaw opening during speech. Keep the helmet, upper lip
    // and whistle independent. Follow the dry mic level before arena reflections.
    if (const float open = JawOpening(); open > 0) {
      const Vec chin = pose.row[10][0] * (-.009f * open);
      for (int i : {16, 21, 23, 25, 29, 31}) pose.row[i][3] = pose.pos(i) + chin;
    }
    // Keep the blades planted under the torso, even as the native signal
    // leans forward. Flexion is solved from the original segment lengths.
    for (int i = 2; i <= 168; ++i) pose.row[i][3] = pose.pos(i) + hips;
    for (int hip : {142, 148}) {
      const float s = hip == 142 ? -1.f : 1.f;
      pose.leg(hip, {.012f + .055f * s, .17f, .208f * s}, .17f * s, 0, s, 0);
    }
    const float glide = std::pow(std::max(0.f, 1 - t / 37), 3.f);
    // Turn around a planted runner, letting the trailing skate glide.
    if (pivot > 0) pose.rotate(2, 168, {.067f, 0, .208f}, {0, 1, 0}, .83f * pivot);
    pose.place({-5.4f + .93f * glide, 0, .27f * glide}, kPi + .11f * glide);
    return pose;
  }
};

Camera camera(float t, bool trip) {
  const float push = reach(t, 0, 88) * (trip ? .38f : 1.f);
  return {{-13.1f, 3.32f - .12f * push, .20f - .24f * push},
          {.294f - .020f * push, kPi / 2 + .006f * push, 0}, .196f - .017f * push};
}
}  // namespace

bool HoldCommentary() { return hold_booth.load(std::memory_order_relaxed); }
bool OnCamera() { return on_camera.load(std::memory_order_relaxed); }

int Deadline(uint8_t* base, int deadline) {
  static const bool enabled_here = enabled("NHL_REFEREE_ANNOUNCEMENTS", true);
  if (!enabled_here) return deadline;
  // The director compares the remaining duration for equality with the
  // transition lead. Latch the extension at that exact tick for both
  // callers, so the stock reaction and wipe each play once.
  static int extended = -1;
  const int age = int(REX_LOAD_U32(kSitcom + 28));
  if (REX_LOAD_U32(kSitcom) != 5 || REX_LOAD_U32(kSitcom + 12) != 3 ||
      REX_LOAD_U8(kSitcom + 22) || deadline <= 0 || online::InOnlineGame() ||
      netplay::Active() || observer::Active()) {
    extended = -1;
    transition = -1;
    return deadline;
  }
  const int cut = deadline - int(REX_LOAD_U32(0x83CBA564));
  if (age < cut) extended = -1;
  if (age == cut && ready && REX_LOAD_U8(kPenaltyBox + 2169) == 1)
    extended = deadline + kShotTicks * ShotCount();
  transition = cut;
  return extended > 0 ? extended : deadline;
}

bool Render(PPCContext& ctx, uint8_t* base) {
  static Take take;
  static uint32_t scratch = 0;
  auto leave = [] {
    if (take.start >= 0) take.stop();
    ready = false;
    on_camera = false;
    hold_booth = false;
    return false;
  };
  const int cut = transition.load();
  if (cut <= 0 || REX_LOAD_U32(kSitcom) != 5 || REX_LOAD_U32(kSitcom + 12) != 3 ||
      REX_LOAD_U8(kSitcom + 22) || REX_LOAD_U32(0x83C876B8) == 0xFF || REX_LOAD_U8(0x83C876C0) ||
      REX_LOAD_U8(kPenaltyBox + 2169) != 1) return leave();
  const auto replay = REX_LOAD_U32(0x83C31E9C);
  if (replay && REX_LOAD_U8(replay + 0x43DC) == 1) return leave();
  const int age = int(REX_LOAD_U32(kSitcom + 28));
  if (age < take.last || age >= cut + kShotTicks * ShotCount() + 25) return leave();
  const auto director = REX_LOAD_U32(0x83B6DD00);
  const auto service = REX_LOAD_U32(0x83B6DDE8);
  if (!service || !director || REX_LOAD_U8(director + 500) || online::InOnlineGame() ||
      netplay::Active() || observer::Active()) return leave();

  const auto actor = body(service, kOfficial);
  const auto original = REX_LOAD_U32(actor + 128);
  if (!original || REX_LOAD_U32(actor + 12) != 2) return leave();
  Call call{REX_LOAD_U8(kPenaltyBox + 88), REX_LOAD_U8(kPenaltyBox + 89),
                  REX_LOAD_U8(kPenaltyBox + 90), REX_LOAD_U8(kPenaltyBox + 91)};
  if (call.team > 1 || call.slot >= 20 || !call.type || call.type > 28 ||
      (call.flags != 1 && call.flags != 2 && call.flags != 4 &&
      call.flags != 16 && call.flags != 32))
    return leave();

  // Let the whistle sound, then give the referee the floor. The replay
  // has its own analysis, so stale pre-call commentary must not overlap it.
  hold_booth = age >= 2;
  if (age < 30) return false;
  // Show the stock official during the original cut-in even with the
  // extra-officials option enabled. Keep the player's reaction intact.
  on_camera = REX_LOAD_U8(director + 428) || age >= cut;
  if (age < cut) {
    if (age >= 75) take.sample(base, original, age);
    if (take.start >= 0 && !scratch) scratch = guest::GuestAlloc(kPoseBytes);
    ready = take.start >= 0 && scratch;
    return false;
  }
  if (!ready || take.start < 0) return false;
  const int index = std::min(ShotCount() - 1, (age - cut) / kShotTicks);
  if (ShotCount() > 1) {
    call.type = kReel[index];
    switch (call.type) {
      case 2: case 12: call.flags = 32; break;
      case 19: call.flags = 16; break;
      case 5: case 10: case 25: call.flags = 4; break;
      default: call.flags = 1;
    }
  }
  if (index != take.index) {
    take.index = index;
    take.spoken = false;
    REXLOG_INFO("[referee] mic on at {}, stance {}, type {}, team {}, slot {}", age, take.start,
                call.type, call.team, call.slot);
  }
  const float t = take.time(age, age - cut - index * kShotTicks);
  if (!take.spoken && t >= 26) {
    const auto line = call.describe(ctx, base);
    REXLOG_INFO("[referee] {}{}. {}{}.", line.team,
                line.number ? ", number " + std::to_string(line.number) : "",
                line.duration, line.foul.empty() ? "" : " for " + line.foul);
    static const bool voice = enabled("NHL_REFEREE_VOICE", true) && !enabled("NHL_MUTE", false);
    if (voice) {
      Speak(line);
      take.requested = true;
    }
    take.spoken = true;
  }
  const bool trip = call.type == 26 || call.type == 22;
  const Camera view = camera(t, trip);
  // Facing the scorer, the home box is to the official's left.
  const float boxSide = call.team == 0 ? -1.f : 1.f;
  const Rig pose = take.animate(t, boxSide, call.type);
  std::memcpy(base + scratch, base + original, kPoseBytes);
  pose.store(base, scratch);
  REX_STORE_U32(actor + 128, scratch);
  std::array<uint32_t, 40> hidden{};
  for (unsigned i = 0; i < hidden.size(); ++i) {
    const auto flag = body(service, i) + 12;
    if (REX_LOAD_U32(flag) == 2) {
      hidden[i] = flag;
      REX_STORE_U32(flag, 0);
    }
  }
  shot = &view;
  __imp__sub_8361CAE8(ctx, base);
  shot = nullptr;
  for (auto flag : hidden)
    if (flag) REX_STORE_U32(flag, 2);
  REX_STORE_U32(actor + 128, original);
  return true;
}
}  // namespace nhl::referee
