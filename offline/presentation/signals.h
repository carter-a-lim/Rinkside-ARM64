// Wrist paths for penalty signals, in metres relative to the pelvis.
// +X faces the scorer, +Y points up and +Z is the referee's right.
#pragma once

#include "offline/presentation/rig.h"

namespace nhl::referee {
using presentation::Vec;

// Minimum-jerk reach, with stationary endpoints at each contact.
inline float reach(float t, float start, float end) {
  const float u = std::clamp((t - start) / (end - start), 0.f, 1.f);
  return u * u * u * (10.f + u * (-15.f + 6.f * u));
}

inline Vec mix(Vec a, Vec b, float t) { return a + (b - a) * t; }

struct Hand {
  Vec wrist, fingers, thumb;
  float grip = .22f;  // 0 is a flat hand, 1 is a closed fist.
};

// Solve both arms from one common clock so wrist contacts coincide.
// Secondary motions use shorter strokes inside the main reach.
inline Hand Signal(unsigned type, float t, bool right) {
  const float s = right ? 1.f : -1.f;
  const Vec up{0, 1, 0}, forward{1, 0, 0}, back{-1, 0, 0}, across{0, 0, -s};
  const float thrust = reach(t, 99, 110) - reach(t, 116, 128);
  const float chop = reach(t, 99, 108) - reach(t, 110, 124);
  const Hand rest{{.13f, .02f, s * .28f}, {.16f, -1, 0}, forward};
  switch (type) {
    case 1: case 8: case 27:  // Abuse, diving, unsportsmanlike conduct: T.
      return right ? Hand{{.41f, .325f, 0}, up, back, 0}
                   : Hand{{.41f, .526f, -.09f}, across, back, 0};
    case 2:  // Match penalty: palm down on the helmet.
      return right ? Hand{{.03f, .96f - .09f * chop, .12f}, across, back, 0} : rest;
    case 3:  // Boarding: closed fist into the opposite palm.
      return right ? Hand{{.40f, .39f, .26f - .27f * chop}, across, up, 1}
                   : Hand{{.40f, .30f, -.135f - .022f * chop}, up, back, 0};
    case 4: {  // Charging: roll the fists about a transverse axis.
      const float angle = (t - 99) * .33f;
      return {{.39f + s * .105f * std::sin(angle), .405f + s * .108f * std::cos(angle),
               s * .135f}, across, up, 1};
    }
    case 5: case 6: {  // Checking from behind (palms) / cross-checking (fists).
      const bool closed = type == 6;
      return {{.285f + .364f * thrust, .40f + .08f * thrust, s * .215f},
              closed ? forward : up, across, closed ? 1.f : 0.f};
    }
    case 7:  // Delay of game: sweep an open hand out from the chest.
      return right ? Hand{{.29f + .38f * thrust, .39f + .18f * thrust, -.085f + .33f * thrust},
                          mix(across, up, thrust), mix(up, across, thrust) + back * (4 * thrust * (1 - thrust)), 0} : rest;
    case 9:  // Lead with the right elbow. The other palm follows its joint.
      return right ? Hand{{.345f, .79f - .15f * chop, .165f}, {.16f, 1, -.2f}, back, 1}
                   : Hand{{.30f, .25f, .075f}, across, forward, 0};
    case 10: case 11:  // Fighting / instigating: raised fists.
      return {{.34f + s * .065f * thrust, .52f + s * .065f, s * .19f},
              {.6f, .8f, -s * .25f}, up, 1};
    case 12: case 19:  // Misconduct.
      return {{.08f, .10f, s * .205f}, {.36f, -.85f, -.36f * s}, forward};
    case 13: case 18:  // Interference: crossed forearms at chest level.
      return {{right ? .34f : .245f, .535f, -.09f * s}, {.02f, .6f, -s * .8f}, up, 1};
    case 15: case 16: case 20: {  // Offer the left wrist palm down, then cover it from above.
      const float stick = type == 16 ? reach(t, 111, 124) : 0.f;
      const float lift = type == 16 ? reach(t, 106, 114) : reach(t, 119, 128);
      const float close = reach(t, 97, 104) * (1 - lift);
      if (!right)
        return {mix({.413f, .397f, .048f}, {.44f, .28f, -.213f}, stick),
                mix({.32f, 0, .95f}, forward, stick), mix(back, up, stick), .88f};
      // The right hand arrives open. Its final pose depends on the
      // solved left forearm, not on a second independent wrist target.
      return {mix({.323f, .635f, .10f}, {.445f, .462f, .207f}, stick),
              mix({.50f, .035f, -.87f}, forward, stick), mix(back, up, stick),
              .08f + .55f * close + .89f * stick};
    }
    case 17: case 21: {
      // Reach to the right with an open grip. Catch, then draw both
      // hands down and in front of the stomach. Unload at the belt.
      const float pull = reach(t, 102, 120);
      const float close = reach(t, 96, 106);
      const Vec start = right ? Vec{.31f, .44f, .735f} : Vec{.435f, .292f, .162f};
      const Vec finish = right ? Vec{.295f, .176f, .288f} : Vec{.315f, .164f, -.116f};
      const Vec fingers = right ? Vec{.42f + .5f * pull, .24f, .87f - .70f * pull}
                                : Vec{.41f + .5f * pull, .04f, .91f - .49f * pull};
      return {mix(start, finish, pull), fingers, right ? Vec{-.86f, .32f, .25f} : up,
              .14f + .80f * close};
    }
    case 23: case 28:  // Roughing: extend one clenched fist laterally.
      return right ? Hand{{.23f, .48f, .73f}, {.25f, .07f, .96f}, up, 1} : rest;
    case 24:  // Start with a straight hand beside the helmet.
      return right ? Hand{{.355f, .784f, .225f}, {.08f, 1, -.24f}, back, 0}
                   : Hand{{.405f, .333f, .105f}, {.25f, .035f, .96f}, up, 1};
    case 25:  // Spearing: a two-handed jab.
      return {{.29f + .31f * chop + .098f * s, .27f + .04f * s, .14f + .12f * s},
              forward, up, 1};
    default: return rest;  // High sticking and tripping use full-body movement.
  }
}
}  // namespace nhl::referee
