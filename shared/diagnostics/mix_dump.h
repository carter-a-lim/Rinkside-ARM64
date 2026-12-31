#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include <rex/logging.h>
#include "generated/default/nhllegacy_init.h"

// NHL_MIX_DUMP=<file.wav>: record the game's 5.1 mix exactly as submitted to the
// SDK (sub_830ABBF8 copies the mixer's interleaved frame into a planar 6 x 256
// float buffer, post-processes it with sub_830AB9B0(state, buffer), then submits
// it). 48 kHz, 6-channel float WAV, all of the run. Used to measure the
// frame-rate envelope modulation without listening.
namespace {
FILE* g_mix_file = nullptr;
uint64_t g_mix_frames = 0;
void WriteWavHeader(FILE* f, uint64_t frames) {
  const uint32_t data = uint32_t(frames * 6 * 4);
  auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fseek(f, 0, SEEK_SET);
  std::fwrite("RIFF", 1, 4, f); u32(36 + data); std::fwrite("WAVEfmt ", 1, 8, f);
  u32(16); u16(3); u16(6); u32(48000); u32(48000 * 24); u16(24); u16(32);
  std::fwrite("data", 1, 4, f); u32(data);
  std::fseek(f, 0, SEEK_END);
}
// NHL_MIX_STAMPS=<file> (with NHL_MIX_DUMP): binary {u32 kind, u32 index, i64 ns}
// records on one steady clock: kind 0 = mix block <index> written to the WAV
// (256 samples), kind 1 = the game's D3D Swap (sub_827F0F38, one per rendered
// frame). Maps every frame boundary onto the WAV's sample clock so the audio
// envelope can be folded by frame phase.
FILE* g_stamp_file = nullptr;
std::mutex g_stamp_mutex;
[[maybe_unused]] void MixStamp(uint32_t kind, uint32_t index) {
  static const char* path = std::getenv("NHL_MIX_STAMPS");
  if (!path) return;
  if (kind != 0 && !g_mix_file) return;  // frames only once the WAV is running
  struct { uint32_t kind, index; int64_t ns; } rec{kind, index,
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch()).count()};
  std::lock_guard lock(g_stamp_mutex);
  if (!g_stamp_file) {
    g_stamp_file = std::fopen(path, "wb");
    if (!g_stamp_file) { path = nullptr; return; }
  }
  std::fwrite(&rec, sizeof(rec), 1, g_stamp_file);
  if (kind == 0 && index % 188 == 0) std::fflush(g_stamp_file);
}
void DumpMix(uint32_t buffer, uint8_t* base) {
  static const char* path = std::getenv("NHL_MIX_DUMP");
  if (!path) return;
  if (!g_mix_file) {
    g_mix_file = std::fopen(path, "wb");
    if (!g_mix_file) { path = nullptr; return; }
    WriteWavHeader(g_mix_file, 0);
    REXLOG_INFO("[audio-mixdump] start");  // aligns the WAV with [nhl-vk-fps] lines
  }
  // The WAV sizes are 32-bit: end the dump before the next block would wrap them.
  if ((g_mix_frames + 256) * 6 * 4 > 0xFFFFFFFFull - 36) {
    WriteWavHeader(g_mix_file, g_mix_frames);
    std::fclose(g_mix_file);
    g_mix_file = nullptr;
    path = nullptr;
    REXLOG_INFO("[audio-mixdump] stopped at the 4 GiB WAV limit");
    return;
  }
  float out[256 * 6];
  for (int s = 0; s < 256; ++s)
    for (int c = 0; c < 6; ++c) {
      const uint32_t v = REX_LOAD_U32(buffer + (c * 256 + s) * 4);
      std::memcpy(&out[s * 6 + c], &v, 4);
    }
  std::fwrite(out, sizeof(out), 1, g_mix_file);
  MixStamp(0, uint32_t(g_mix_frames / 256));
  g_mix_frames += 256;
  if ((g_mix_frames / 256) % 188 == 0) {  // ~1 s: keep the header valid if killed
    WriteWavHeader(g_mix_file, g_mix_frames);
    std::fflush(g_mix_file);
  }
}
}  // namespace
