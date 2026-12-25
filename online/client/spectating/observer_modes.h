// Observer modes beyond v1's Team Play with a free index (observer-spec.md section 9):
// - Versus/HUT (observer_versus.cpp): matches on the 2-player comm. The feeder takes that
//   comm's Empty rule and slot map instead of the multi comm's (PairRules below).
// - Full lobbies (observer_alias.cpp, A2-12): with 12 players there is no free index, so the
//   observer takes index 12 (local slot 11), which is player 12's too. The alias hooks keep
//   that player remote on this copy.
// PairRules is free of guest state, so tools/tests/test_observer_pair.cpp can check it.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "online/client/spectating/observer.h"

namespace nhl::observer {

// Versus/HUT (observer_versus.cpp).
// True on an observer whose match uses the 2-player comm: every OSDK mode but the team modes
// 3/5/7/8/9/10, the test sub_8313D450 makes when it picks the comm.
bool PairComm(uint8_t* base);
// The match's mode, which its players' menus set and this copy's did not.
void TakeGameMode(uint8_t* base);
// StartMatch prep: forget the pair's slots, gate and saved inputs.
void ResetPair();
// One TICK frame through the 2-player comm's rules; keeps the feeder's slot map current.
std::vector<Contribution> ApplyPair(const TickFrame& f);

// Full lobbies (observer_alias.cpp): set by the local-index preset, true when it found 12
// players and wrote index 12.
void SetAliased(bool on);
bool IsAliased();

// The 2-player comm's input rules (sub_83210EE8 with sub_825831F0; l5 findings 3 and 7) for
// the match's two relay slots. Game index = rank of the relay slot: slots are Blaze mSlotIds,
// and the roster every copy builds its list from is in mSlotId order (HYPOTHESIS, spec D3).
// - Stock: a real input (kind 2/3 with more than 1 byte; the QueueManager handler drops
//   shorter ones) is queued. Empty posts nothing, so the merge waits for that player.
// - Repeat (default; NHL_VERSUS_REPEAT=0 off on the players, versus_repeat.cpp): nothing is posted until
//   both slots have sent anything but Empty (one gate for the pair, not one per slot); from
//   then on Empty, and kind 2/3 with no bytes, repeat the slot's last saved input.
// A slot missing from a frame reads as kind 5 (not in the roster mask), as on the players.
// The 2-player comm never turns Disconnected or missing into a drop (r8 finding 15), so this
// never does either; its drops come from the link-down handler and the agreed disconnect.
class PairRules {
 public:
  explicit PairRules(bool repeat = false) : repeat_(repeat) {}

  int Count() const { return n_; }
  std::array<int32_t, 12> Map() const {
    std::array<int32_t, 12> map;
    map.fill(-1);
    for (int i = 0; i < n_; ++i) map[slot_[i]] = i;
    return map;
  }

  std::vector<Contribution> Apply(const TickFrame& f) {
    for (const TickEntry& e : f.entries) Learn(e.slot);
    uint8_t kind[2] = {5, 5};
    const std::vector<uint8_t>* bytes[2] = {nullptr, nullptr};
    for (const TickEntry& e : f.entries)
      for (int i = 0; i < n_; ++i)
        if (e.slot == slot_[i]) {
          kind[i] = e.kind;
          bytes[i] = &e.bytes;
        }
    if (repeat_ && !gate_) {
      for (int i = 0; i < 2; ++i) latched_[i] |= kind[i] != kEmpty;
      gate_ = latched_[0] && latched_[1];
    }
    std::vector<Contribution> out;
    for (int i = 0; i < n_; ++i) {
      uint8_t k = kind[i] & ~8;  // bit 8 is a flag on the kind (the parser masks it too)
      const size_t len = bytes[i] ? bytes[i]->size() : 0;
      const bool real = k == kGuaranteed || k == kSupersedable;
      std::vector<uint8_t> post;
      if (!repeat_) {
        if (real) post = *bytes[i];
      } else {
        if (gate_ && real && len == 0) k = kEmpty;
        if (k == kGuaranteed || k == kSupersedable) {
          saved_[i] = len <= kMaxSaved ? *bytes[i] : std::vector<uint8_t>{};
          post = *bytes[i];
        } else if (k == kEmpty) {
          post = saved_[i];
        }
        if (!gate_) post.clear();
      }
      if (post.size() > 1) out.push_back({slot_[i], false, std::move(post)});
    }
    return out;
  }

 private:
  static constexpr size_t kMaxSaved = 0x130;  // versus_repeat.cpp's buffer

  // ponytail: slots are learned as frames name them. Both players are connected before the
  // relay's first tick, so the first frame names both; a late second slot would re-rank.
  void Learn(uint8_t slot) {
    if (slot >= 12 || n_ == 2 || (n_ == 1 && slot_[0] == slot)) return;
    if (n_ == 1 && slot < slot_[0]) {
      slot_[1] = slot_[0];
      slot_[0] = slot;
    } else {
      slot_[n_] = slot;
    }
    ++n_;
  }

  bool repeat_;
  int n_ = 0;
  uint8_t slot_[2] = {};
  bool gate_ = false;
  bool latched_[2] = {};
  std::vector<uint8_t> saved_[2];
};

}  // namespace nhl::observer
