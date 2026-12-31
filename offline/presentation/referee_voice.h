#pragma once

#include <cstdint>
#include <string>

namespace nhl::referee {
struct Announcement {
  std::string team, duration, foul;
  unsigned number = 0;
};
void Speak(const Announcement& call);
void StopSpeaking();
float JawOpening();
void MixVoice(uint32_t buffer, uint8_t* base);
}  // namespace nhl::referee
