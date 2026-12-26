// Opt-in automatic evidence capture for a referee that remains short of a faceoff dot.
// NHL_FACEOFF_DIAG=1: reads the native referee actor and the puck from guest memory on
// every presented frame (VdSwap), logs each draw's duration and closest approach, and
// writes faceoff_short_NNN.png + a [faceoff-diag] SHORT_DROP line when the referee stays
// more than 3.25 m from the puck through a centre draw.
#pragma once

namespace nhl::faceoff_diag {
// Called from VdSwap (render thread), where the presented guest image can be captured.
void OnFrame();
}  // namespace nhl::faceoff_diag
