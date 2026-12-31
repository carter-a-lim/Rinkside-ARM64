#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace nhl::arcade {
// The four pucks can be reconstructed from the match seed and goal index.
struct ScoreCheckpoint {
  uint32_t seed, goals, home, away;
  bool operator==(const ScoreCheckpoint&) const = default;
};
std::optional<ScoreCheckpoint> SaveScore();
void RestoreScore(const ScoreCheckpoint& state);
void StartScore();
void EndScore();
void ScoreCutaway();
void ResetPuck();
void CountGoal(uint8_t* base);
bool ScoreClock(uint8_t* base, bool hidden);
int ShadowPuck();
std::string HudText(std::string_view field);
}  // namespace nhl::arcade
