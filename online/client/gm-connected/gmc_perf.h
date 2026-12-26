#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include "generated/default/nhllegacy_init.h"

namespace nhl::gmc {
// Snapshot cumulative counters at the boundaries of an advance. No per-request logging
// or cross-thread synchronization, and no pointers into an advance's stack frame.
struct Timings {
  uint64_t requests = 0;
  std::chrono::steady_clock::duration waiting{};
  std::chrono::steady_clock::duration reading{};
};
inline thread_local Timings timings;

inline const bool kFastAdvance = [] {
  const char* value = std::getenv("NHL_GMC_FAST");
  return !value || *value != '0';
}();

// Limit the writer and transfer changes to the synchronous commissioner advance.
inline thread_local bool advancing = false;

inline thread_local bool draftAlreadyMade = false;
bool DraftComplete(uint8_t* base, uint32_t picks, uint32_t count);
void LoadDraftProspects(PPCContext& ctx, uint8_t* base);

// One append-only JSON output buffer, owned by the current serializer call.
// The game's append returns the full length even when it truncated the text.
struct Writer {
  uint32_t buffer = 0, capacity = 0, used = 0;
};
inline thread_local Writer writer;

// Each blocking request needs the network pump to make progress, including sending the
// request. Start promptly, then return to the game's cadence on long transfers/timeouts.
// The pump can deliver a large reply a few KiB at a time. Back off only while
// idle. Socket progress on the pumping thread is a scheduling hint, never completion.
inline thread_local uint32_t leagueTransfers = 0;
class RequestPoll {
 public:
  uint32_t Delay() {
    if (progress_ != leagueTransfers) {
      progress_ = leagueTransfers;
      idle_ = 0;
      // The game's zero delay yields. Limit consecutive yields and sleep
      // immediately on any poll that makes no progress.
      if (advancing && ++burst_ < 8) return 0;
    }
    burst_ = 0;
    const auto poll = idle_++;
    if (poll < 2) return 1;
    if (poll < 5) return 2;
    if (poll < 19) return 4;
    if (poll < 27) return 8;
    return 16;
  }

 private:
  uint32_t progress_ = leagueTransfers;
  unsigned burst_ = 0;
  uint32_t idle_ = 0;
};

// One sub_8312D960 invocation has one descriptor. Remember only its successful field
// resolutions, never values or pointers into the tokenizer's reusable buffer. A collision
// or a full bucket just takes the original container-first scan. Entry zero means empty.
class ReplyFields {
 public:
  int32_t Find(uint8_t* base, uint32_t table, uint32_t parent, uint32_t key) {
    slot_ = nullptr;
    if (!key) return -1;
    uint32_t hash = parent;
    for (uint32_t i = 0; i < 64; ++i) {
      const auto c = REX_LOAD_U8(key + i);
      if (!c) break;
      hash = hash * 33 + c;
    }
    // Triangular probing keeps clusters of similarly named ratings from filling a run.
    for (unsigned i = 0; i < 8; ++i) {
      hash += i;
      auto& entry = indices_[hash & 511];
      if (!entry) {
        slot_ = &entry;
        break;
      }
      const uint32_t field = table + (entry - 1) * 24;
      if (REX_LOAD_U32(field) != parent) continue;
      const uint32_t name = REX_LOAD_U32(field + 4);
      if (std::strcmp(reinterpret_cast<const char*>(REX_RAW_ADDR(name)),
                      reinterpret_cast<const char*>(REX_RAW_ADDR(key))) == 0)
        return int32_t(entry - 1);
    }
    return -1;
  }

  void Remember(uint32_t index) {
    if (slot_) *slot_ = index + 1;
  }

 private:
  uint32_t indices_[512]{};
  uint32_t* slot_ = nullptr;
};
}  // namespace nhl::gmc
