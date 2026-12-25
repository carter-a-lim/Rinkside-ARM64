// Jailbreak. Two shots, authored in the home box coordinate
// system. The away version mirrors Z and yaw. Units are metres and radians.
// Frame numbers use the 30 Hz goal presentation clock.
#pragma once

#include <array>
#include <cstddef>

namespace nhl::pwhl::sequence {
// Tap the first glove just after the lead blade plants (81), then
// the other as the second skate lands (97). Turn into single file.
constexpr float kFirstTap = 86;
constexpr float kSecondTap = 98;
// Cut on the scorer's first recovery, before the next group of pushes.
constexpr int kBenchCut = 126;

template <size_t N>
struct Key {
  float frame;
  std::array<float, N> value;
};

// Ease to rest at extrema, keep moving through intermediate keys. Separate
// tracks on either side of an edit prevent interpolation across the cut.
template <size_t N, size_t M>
std::array<float, N> sample(const Key<N> (&track)[M], float frame) {
  if (frame <= track[0].frame) return track[0].value;
  size_t i = 1;
  while (i < M && frame > track[i].frame) ++i;
  if (i == M) return track[M - 1].value;
  const float span = track[i].frame - track[i - 1].frame;
  const float t = (frame - track[i - 1].frame) / span;
  std::array<float, N> result{};
  for (size_t j = 0; j < N; ++j) {
    auto slope = [&](size_t k) {
      return (track[k + 1].value[j] - track[k].value[j]) / (track[k + 1].frame - track[k].frame);
    };
    auto tangent = [&](size_t k) {
      if (!k || k + 1 == M) return 0.f;
      const float a = slope(k - 1), b = slope(k);
      return a * b > 0 ? 2 * a * b / (a + b) : 0.f;
    };
    const float a = track[i - 1].value[j], b = track[i].value[j];
    result[j] = a + (b - a) * t * t * (3 - 2 * t) + span * t * (1 - t) * ((1 - t) * tangent(i - 1) - t * tangent(i));
  }
  return result;
}

// Camera XYZ, pitch, yaw relative to the boards, vertical half angle.
// The first shot centres the moving panel. Keep the kickplate and both
// blades in the second shot until the trailing foot is on the ice.
constexpr float kCut = 51;
constexpr Key<6> glass[] = {
    {0, {-5.19f, 2.26f, 5.25f, .113f, -.350f, .232f}},
    {17, {-6.49f, 2.28f, 5.75f, .110f, -.452f, .201f}},
    {38, {-7.40f, 2.26f, 6.06f, .112f, -.545f, .177f}},
    {51, {-7.68f, 2.16f, 6.32f, .104f, -.603f, .182f}},
};
// Look across the step, then pull wide to follow the scorer out of the turn.
constexpr Key<6> gate[] = {
    {51, {-6.30f, 1.78f, 6.2f, .082f, -.435f, .203f}},    {72, {-6.14f, 1.62f, 6.42f, .080f, -.479f, .207f}},
    {86, {-5.63f, 1.53f, 5.38f, .078f, -.363f, .208f}},   {98, {-5.03f, 1.48f, 3.57f, .071f, -.101f, .221f}},
    {110, {-4.79f, 1.60f, 1.39f, .077f, .317f, .246f}},   {124, {-4.76f, 1.78f, -.92f, .099f, .729f, .282f}},
    {138, {-5.05f, 1.89f, -2.80f, .117f, 1.119f, .303f}}, {151, {-5.40f, 1.92f, -3.59f, .12f, 1.410f, .316f}},
    {173, {-3.19f, 1.96f, -3.85f, .115f, 1.56f, .319f}},
};
constexpr Key<1> door[] = {{48, {0}}, {64, {1.57079633f}}, {99, {1.57079633f}}, {116, {0}}};
constexpr float kGlassX = -12.95f;
constexpr float kGateZ = 2.80f;
// The rubber mat meets the top of the kickplate. Weight remains on
// the rear skate until the lead blade starts descending to the ice.
constexpr float kBoxFloor = .275f;
constexpr float kBoxAnkle = kBoxFloor + .17f;
constexpr Key<1> boxSupport[] = {{0, {1}}, {69, {1}}, {74, {.81f}}, {81, {.11f}}, {84, {0}}};

// Pelvis XYZ, heading, stride. The player stands just inside the door,
// shifts over the back leg, steps down and loads the front knee.
constexpr Key<5> freed[] = {
    {0, {-13.77f, .65f, 3.11f, -.38f, 0}},  {14, {-13.60f, .91f, 2.94f, -.16f, 0}},
    {25, {-13.53f, 1.01f, 2.87f, .06f, 0}}, {42, {-13.56f, 1.01f, 2.85f, -.08f, 0}},
    {52, {-13.75f, .94f, 3.08f, -.55f, 0}}, {61, {-13.53f, .99f, 2.92f, -.18f, 0}},
    {66, {-13.44f, .94f, 2.95f, -.06f, 0}}, {73, {-13.23f, .97f, 2.89f, -.09f, 0}},
    {78, {-13.03f, .98f, 2.78f, -.09f, 0}}, {81, {-12.91f, .96f, 2.74f, -.08f, 0}},
    {85, {-12.76f, .91f, 2.73f, .04f, 0}},  {90, {-12.56f, .96f, 2.75f, .03f, 0}},
    {98, {-12.24f, .92f, 2.85f, -.04f, 0}}, {105, {-11.92f, .87f, 2.96f, .23f, 0}},
    {113, {-11.38f, .92f, 3.22f, .46f, 0}}, {122, {-10.61f, .89f, 3.65f, .45f, 0}},
    {133, {-9.26f, .86f, 4.06f, .18f, 0}},  {149, {-7.12f, .91f, 4.36f, .14f, 0}},
    {175, {-3.35f, .94f, 4.89f, .14f, 0}},
};
constexpr Key<5> left[] = {
    {0, {-9.50f, .85f, 5.285f, 3.72f, .86f}}, {10, {-11.51f, .88f, 3.985f, 3.66f, -.47f}},
    {17, {-12.25f, .88f, 3.55f, 3.78f, 0}},   {21, {-12.39f, .92f, 3.45f, 3.78f, 0}},
    {26, {-12.36f, .96f, 3.46f, 3.78f, 0}},   {32, {-12.40f, .94f, 3.44f, 3.78f, 0}},
    {43, {-12.36f, .95f, 3.49f, 3.80f, 0}},   {57, {-12.20f, .87f, 3.97f, 4.02f, -.52f}},
    {71, {-12.09f, .93f, 4.11f, 3.87f, 0}},   {86, {-11.99f, .94f, 3.74f, 4.12f, 0}},
    {94, {-11.64f, .87f, 3.86f, 4.71f, 0}},   {103, {-11.11f, .83f, 3.96f, 5.89f, 0}},
    {111, {-10.36f, .86f, 4.01f, 6.35f, 0}},  {121, {-9.14f, .91f, 4.085f, 6.42f, 0}},
    {133, {-7.56f, .89f, 4.31f, 6.42f, 0}},   {149, {-5.16f, .93f, 4.64f, 6.42f, 0}},
    {175, {-1.18f, .96f, 5.20f, 6.42f, 0}},
};
// Hold back after the second tap and curve in behind the released skater.
constexpr Key<5> right[] = {
    {0, {-8.54f, .83f, .45f, 2.59f, -.61f}}, {12, {-11.25f, .86f, 1.55f, 2.61f, .68f}},
    {21, {-12.31f, .89f, 2.12f, 2.53f, 0}},  {26, {-12.41f, .94f, 2.16f, 2.53f, 0}},
    {31, {-12.38f, .97f, 2.14f, 2.53f, 0}},  {39, {-12.42f, .95f, 2.17f, 2.53f, 0}},
    {45, {-12.35f, .93f, 2.10f, 2.51f, 0}},  {60, {-12.12f, .88f, 1.56f, 2.22f, .49f}},
    {79, {-11.98f, .95f, 1.39f, 2.58f, 0}},  {90, {-11.74f, .90f, 1.55f, 2.41f, -.22f}},
    {98, {-11.50f, .95f, 1.78f, 2.15f, 0}},  {108, {-11.32f, .88f, 1.74f, 1.92f, 0}},
    {115, {-11.38f, .85f, 1.93f, 1.66f, 0}}, {123, {-11.53f, .87f, 2.63f, 1.51f, 0}},
    {131, {-11.27f, .86f, 3.42f, .92f, 0}},  {140, {-10.45f, .86f, 3.89f, .25f, 0}},
    {149, {-9.21f, .91f, 4.08f, .14f, 0}},   {175, {-5.50f, .93f, 4.59f, .14f, 0}},
};

// Ankle trajectory, blade heading and pitch. The front skate unweights,
// toes up to clear the ledge and pitches down to meet the ice. On the
// back skate the toe stays on the mat while the heel rolls up.
constexpr Key<5> lead[] = {
    {51, {-13.63f, kBoxAnkle, 2.875f, -.56f, 0}}, {61, {-13.47f, kBoxAnkle, 2.70f, -.14f, 0}},
    {65, {-13.47f, kBoxAnkle, 2.70f, -.14f, 0}},  {69, {-13.46f, .55f, 2.69f, -.15f, -.38f}},
    {73, {-13.15f, .63f, 2.64f, -.17f, -.20f}},   {76, {-12.85f, .57f, 2.61f, -.17f, .16f}},
    {79, {-12.66f, .315f, 2.60f, -.13f, .07f}},   {81, {-12.61f, .19f, 2.60f, -.10f, -.10f}},
    {83, {-12.60f, .17f, 2.60f, -.10f, 0}},       {87, {-12.60f, .17f, 2.60f, -.10f, 0}},
    {98, {-12.30f, .17f, 2.58f, -.035f, 0}},      {104, {-12.12f, .17f, 2.57f, -.03f, 0}},
    {111, {-11.78f, .31f, 2.69f, .08f, -.35f}},   {117, {-11.02f, .23f, 3.16f, .42f, -.19f}},
    {121, {-10.58f, .17f, 3.49f, .48f, 0}},       {131, {-9.44f, .17f, 3.86f, .21f, 0}},
};
constexpr Key<5> trail[] = {
    {51, {-13.70f, kBoxAnkle, 3.24f, -.25f, 0}},    {63, {-13.24f, kBoxAnkle, 3.00f, .14f, 0}},
    {73, {-13.24f, kBoxAnkle, 3.00f, .14f, 0}},     {77, {-13.24f, kBoxAnkle, 3.00f, .14f, -.28f}},
    {81, {-13.24f, kBoxAnkle, 3.00f, .14f, -.68f}}, {84, {-13.12f, .60f, 3.00f, .14f, -.79f}},
    {87, {-12.91f, .62f, 3.04f, .24f, -.62f}},      {91, {-12.56f, .46f, 3.08f, .28f, -.35f}},
    {95, {-12.25f, .23f, 3.07f, .20f, -.16f}},      {97, {-12.16f, .17f, 3.04f, .13f, 0}},
    {101, {-12.01f, .17f, 3.07f, .21f, 0}},         {112, {-11.52f, .17f, 3.32f, .50f, 0}},
    {121, {-10.91f, .17f, 3.82f, .47f, 0}},         {131, {-9.63f, .17f, 4.31f, .39f, 0}},
};

// One edge push, then a long glide. Each skater gets a different start
// and finish. Negative drive loads the skate on the negative Z side.
// Frame, weight transfer, shoulder turn, bank, forward lean, head turn.
// Shoulder and head angles are relative to the hips.
constexpr Key<5> scorerOut[] = {
    {86, {0, 0, 0, .33f, 0}},
    {94, {0, .43f, .12f, .42f, .36f}},
    {103, {-.18f, .29f, .21f, .53f, .23f}},
    {111, {-.79f, .02f, .12f, .56f, .03f}},
    {117, {-1, -.15f, .06f, .47f, -.02f}},
    {127, {-.13f, -.09f, 0, .34f, -.37f}},
    {134, {.12f, -.17f, -.07f, .34f, -.52f}},
    {144, {.81f, .07f, -.12f, .46f, -.08f}},
    {154, {.13f, .09f, -.02f, .34f, .03f}},
    {166, {0, 0, 0, .28f, 0}},
};
constexpr Key<5> freedOut[] = {
    {98, {0, 0, 0, .30f, 0}},
    {108, {-.72f, -.12f, .10f, .47f, .34f}},
    {117, {-.24f, -.04f, .04f, .37f, .42f}},
    {124, {0, .11f, -.03f, .32f, .21f}},
    {138, {.95f, .18f, -.13f, .48f, .07f}},
    {151, {.08f, 0, 0, .34f, .18f}},
    {161, {0, 0, 0, .29f, 0}},
};
constexpr Key<5> teammateOut[] = {
    {98, {0, 0, 0, .33f, 0}},
    {108, {0, -.36f, -.12f, .39f, -.26f}},
    {117, {.08f, -.20f, -.15f, .46f, .07f}},
    {126, {0, 0, .05f, .38f, .32f}},
    {134, {-.56f, .06f, .10f, .52f, .23f}},
    {141, {-1, -.14f, .12f, .47f, .18f}},
    {154, {-.08f, -.03f, 0, .33f, .08f}},
    {162, {0, 0, 0, .31f, 0}},
};
// Local blade tracks from the turn through the push. Set the receiving
// blade under the knee before extending the other leg. Recover toe last.
// Fore/aft, width, elevation, toe-out and pitch.
constexpr Key<5> power[] = {
    {-14, {.02f, .19f, 0, .18f, 0}},       {-9, {-.06f, .25f, 0, .40f, 0}},
    {-3, {-.29f, .45f, 0, .49f, 0}},        {0, {-.39f, .53f, .016f, .46f, -.08f}},
    {4, {-.42f, .46f, .125f, .26f, -.36f}}, {9, {-.18f, .24f, .08f, .07f, -.22f}},
    {13, {.01f, .18f, 0, .04f, 0}},        {17, {.07f, .17f, 0, .01f, 0}},
};
constexpr Key<5> glide[] = {
    {-14, {.05f, .19f, 0, .08f, 0}}, {-7, {.14f, .15f, 0, .05f, 0}},   {0, {.13f, .11f, 0, .01f, 0}},
    {8, {.04f, .12f, 0, .02f, 0}},   {13, {-.04f, .18f, 0, .035f, 0}},
};
// Both wrists converge on one moving contact, then recoil separately.
constexpr Key<1> tap[] = {{-12, {0}}, {-5, {.48f}}, {0, {1}}, {1, {1}}, {4, {.72f}}, {11, {0}}};
// Carry the stick a little wider during the scorer’s look back so the
// shaft stays to the outside of the helmet as the camera comes around.
constexpr Key<1> wideCarry[] = {{107, {0}}, {121, {.74f}}, {130, {1}}, {147, {.76f}}, {164, {0}}};
constexpr Key<1> exitBlend[] = {{0, {0}}, {5, {.47f}}, {11, {1}}};
// Open the inside blade while gliding backwards on the outside one.
// Plant before lifting the trailing skate so there is always a loaded edge.
// Local fore/aft, width, elevation, toe-out and pitch.
constexpr Key<5> openTurn[] = {
    {1, {.03f, .21f, 0, .16f, 0}},  {5, {.08f, .21f, .035f, .38f, -.08f}}, {9, {.16f, .22f, .07f, .78f, -.15f}},
    {13, {.19f, .22f, 0, .71f, 0}}, {18, {.14f, .17f, 0, .43f, 0}},        {24, {.06f, .17f, 0, .07f, 0}},
};
constexpr Key<5> followTurn[] = {
    {2, {.03f, .21f, 0, .16f, 0}},          {8, {-.11f, .26f, 0, .58f, 0}},         {13, {-.23f, .30f, 0, .82f, 0}},
    {16, {-.26f, .26f, .06f, .71f, -.13f}}, {20, {-.17f, .21f, .08f, .43f, -.19f}}, {24, {-.06f, .21f, 0, .23f, 0}},
};
// Draw both elbows in through the doorway. Blend to the knock targets
// only after the flanking skaters arrive and release before the gate moves.
constexpr Key<1> clearance[] = {{42, {0}}, {56, {1}}, {88, {1}}, {105, {0}}};
// Carry beside the hip until the skater has backed away from the boards.
constexpr Key<1> alongGlass[] = {{9, {0}}, {17, {1}}, {46, {1}}, {54, {.55f}}, {63, {0}}};
constexpr Key<1> contact[] = {{10, {0}}, {17, {1}}, {42, {1}}, {50, {0}}};
// Wind up, snap into the pane, recoil. The scorer gives three short
// knocks, the other skater arrives later with two heavier ones.
// Wrist distance off the pad, wrist height, shoulder wind-up, lean.
constexpr Key<4> scorerKnock[] = {
    {13, {.35f, 1.40f, .17f, .30f}}, {17, {.29f, 1.63f, .11f, .21f}}, {20, {0, 1.58f, -.14f, .32f}},
    {21, {0, 1.58f, -.20f, .34f}},   {25, {.21f, 1.63f, .05f, .25f}}, {28, {0, 1.56f, -.16f, .33f}},
    {29, {0, 1.56f, -.19f, .34f}},   {34, {.28f, 1.66f, .12f, .19f}}, {38, {0, 1.60f, -.19f, .34f}},
    {40, {0, 1.60f, -.23f, .36f}},   {46, {.25f, 1.48f, 0, .22f}},    {50, {.38f, 1.31f, 0, .23f}},
};
constexpr Key<4> teammateKnock[] = {
    {15, {.52f, 1.29f, .12f, .38f}}, {21, {.34f, 1.56f, .14f, .23f}},  {25, {0, 1.49f, -.22f, .31f}},
    {27, {0, 1.49f, -.25f, .35f}},   {32, {.27f, 1.55f, .09f, .23f}},  {35, {0, 1.51f, -.14f, .32f}},
    {37, {0, 1.51f, -.21f, .35f}},   {43, {.13f, 1.44f, -.12f, .29f}}, {48, {.31f, 1.24f, 0, .21f}},
};

// Glove lift, extension, chin pitch, spine lean, gaze and stick tilt from vertical.
// The player looks toward each teammate just before their gloves meet.
constexpr Key<6> answer[] = {
    {0, {.06f, 0, -.26f, .49f, .16f, .08f}},      {14, {.22f, 0, -.11f, .34f, .28f, .02f}},
    {24, {.83f, .28f, -.14f, .21f, -.14f, .10f}}, {32, {.68f, .10f, -.09f, .18f, -.24f, .07f}},
    {39, {.88f, .43f, -.13f, .30f, .15f, .02f}},  {49, {.38f, 0, -.08f, .27f, -.41f, -.06f}},
    {60, {.11f, 0, -.03f, .38f, .15f, .06f}},     {68, {.13f, 0, .13f, .52f, .12f, .09f}},
    {75, {.23f, .10f, .07f, .45f, .22f, .15f}},   {82, {.41f, .17f, -.13f, .43f, .47f, .05f}},
    {86, {.42f, .20f, -.06f, .35f, .37f, .04f}},  {93, {.26f, .13f, -.13f, .36f, -.41f, .08f}},
    {98, {.15f, .09f, -.07f, .30f, -.45f, .02f}}, {106, {.05f, .10f, -.14f, .43f, -.20f, .09f}},
    {121, {0, 0, -.23f, .55f, .02f, .13f}},
};
// For the two skaters outside the box, pitch and gaze are small
// accents relative to the other player's face, in radians.
constexpr Key<6> knocks[] = {
    {0, {.09f, 0, -.03f, .52f, 0, .12f}},          {12, {.48f, 0, 0, .34f, .01f, .03f}},
    {18, {.84f, 0, .01f, .20f, 0, .04f}},          {28, {.92f, 0, -.02f, .27f, -.02f, .10f}},
    {39, {.79f, 0, 0, .25f, .01f, .04f}},          {49, {.62f, 0, .02f, .16f, 0, .05f}},
    {62, {.15f, .04f, 0, .28f, .02f, .04f}},       {73, {.20f, .17f, -.01f, .26f, 0, .10f}},
    {81, {.50f, .24f, -.03f, .31f, 0, .03f}},      {86, {.44f, .21f, -.04f, .33f, 0, .02f}},
    {93, {.29f, .14f, 0, .30f, .02f, .08f}},       {103, {.10f, .15f, 0, .42f, 0, .14f}},
    {116, {0, 0, 0, .54f, 0, .09f}},
};
}  // namespace nhl::pwhl::sequence
