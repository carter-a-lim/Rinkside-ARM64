// Goal camera hold (EASHL only, not matchmade Online Team Play): after a goal the gameplay camera stays on the scorer for a
// beat, easing in on him, before the game's celebration close-ups take the screen.
//
// The game cuts to its first celebration shot 1.3 s after the puck goes in. That shot is a "cut-in"
// camera which the simulation makes (director vf+0xC4 sub_834677A0) and updates each tick; while one is
// live, human skating input is ignored (online/client/netplay/sim_camera_gate.cpp; a scorer's own
// celebrations still come). So the hold leaves the
// cut-in alone: it is made, updated and killed on the same ticks as ever, and only the render thread's
// choice of view is changed. The game itself keeps the two apart: every tick is stored as a snapshot
// (sub_8336E8A8), the render thread blends two of them into its own copy (sub_83373118: director +320 the
// cut-in's view, byte +428 "a cut-in is live"), and at the top of each frame's camera work (vf+0x28
// sub_83467E18) decides from that byte whether the cut-in or the main camera is on screen (+507).
// During the hold the byte reads 0 there, which is the game's own "no cut-in" path. Nothing the
// simulation reads changes, so copies with and without the hold, or with different hold times, play
// the same match.
//
// While it holds, the view turned and zoomed towards the scorer is made in the renderer's view build
// only (sub_836673D8): the camera object, and the camera yaw sent with a player's stick, stay as they are.
//
//   NHL_GOAL_CAM_HOLD=<seconds>    the gameplay camera stays until the first celebration shot that starts at
//                                  least this long after the goal, or 0.8 s longer (default 2.8; 0: off)
//   NHL_GOAL_CAM_HOLD_ANYMODE=1    every mode, not only EASHL (offline rigs)
//   NHL_GOAL_CAM_PUSH=0            no slow turn and zoom towards the scorer during the hold
#pragma once

#include <cstdint>

namespace nhl::goal_camera {

// The goal handler counted a goal by global player `scorer` (sim thread, online/client/match/scorer_banner.cpp).
void OnGoal(uint8_t* base, int scorer);

// The director is asked for cut-in `id` on `target` (0: destroy it), before it happens
// (shared/gameplay/camera_director_lock.cpp).
void OnCutIn(int id, uint32_t target);

// The gameplay camera is being kept on screen over a live cut-in.
bool Holding();

// A goal's hold is on or may still start: cut-ins are not on screen yet. When it ends, the latest one is
// told to the scorer card (scorer_banner::OnShotShown).
bool Armed();

// Jailbreak's own camera (offline/pwhl/jailbreak.cpp): writes the angles and returns true while its shot
// is on. Null in builds without it. The angles' guest function can only be hooked once, here.
extern bool (*scene_angles)(uint8_t* base, uint32_t out);

}  // namespace nhl::goal_camera
