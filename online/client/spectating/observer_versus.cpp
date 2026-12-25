// Versus/HUT observers (observer-spec.md section 9): an observer of a relay-hosted Versus (OSDK
// mode 1) or HUT (mode 6) match. Both use the 2-player comm (sub_83213F48), not the multi
// comm, so the feeder takes that comm's rules (PairRules, observer_modes.h):
// - its receive sub_83210EE8 posts "ours" to gd+0xA4 - 1 and "theirs" to 1 - that. On an
//   observer (index N + 1 = 3) "ours" is no player's slot and "theirs" is slot -1 (a1 finding
//   23), so it is muted like the multi comm's: the observer gets no CombinedInputs anyway;
// - Empty: nothing, so the merge waits, unless the players repeat (default; NHL_VERSUS_REPEAT=0 off). The
//   observer follows its own NHL_VERSUS_REPEAT, which must equal the players';
// - slot map: the 2-player comm keeps no ConnApi table, so relay slots map by rank.
// Magnum (setup state 5, which runs in these modes) needs nothing here: observer.cpp holds the
// players' type-9 chunks until its own state 5, zeroes both blobs and files each sender's
// transfer under that sender's side (spec 6.5).
// The mode comes from the game (OSDK mode at 0x83C172E0 + 4, the value sub_8313D450 tests).
// The named mode (teamplay|versus|hut: NHL_OBSERVER_MODE from Blaze's mint answer, or RSMODE on
// a C8 spectate join; nhl::observer::Mode()) is only checked against it.
// NHL_VERSUS_REPEAT is read once: like versus_repeat.cpp, it is this copy's setting, not the game's.

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"
#include "online/client/spectating/observer_modes.h"

REX_EXTERN(__imp__sub_83210EE8);

namespace {

constexpr uint32_t kGameMode = 0x83C172E4;  // u32: OSDK_gameMode (1 Versus, 6 HUT; 0x83C172E0 + 4)
constexpr uint32_t kGameData = 0x83BFE99C;  // u32: gd (+0xA4: 1-based local index)

nhl::observer::PairRules g_pair;
bool g_mode_checked = false;
int g_mapped = 0;  // slots in the last map handed to the feeder

bool RepeatWanted() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VERSUS_REPEAT");
    return !(v && v[0] == '0');  // on unless NHL_VERSUS_REPEAT=0
  }();
  return on;
}

bool TeamMode(uint32_t mode) {
  return mode == 3 || mode == 5 || mode == 7 || mode == 8 || mode == 9 || mode == 10;
}

// Logs the game's mode once per match and warns when Blaze's mint answer named another kind.
void CheckMode(uint32_t mode, bool pair) {
  const std::string named = nhl::observer::Mode();
  REXLOG_INFO("[observer] OSDK mode {}: {} comm{}", mode, pair ? "2-player" : "multi",
              pair ? (RepeatWanted() ? ", Empty repeats (NHL_VERSUS_REPEAT)" : ", Empty waits") : "");
  if (named.empty()) return;
  const bool named_pair = named == "versus" || named == "hut";
  if (named != "teamplay" && !named_pair)
    REXLOG_WARN("[observer] mode '{}' is not teamplay, versus or hut", named);
  else if (named_pair != pair)
    REXLOG_WARN("[observer] mode '{}' named but the game runs mode {}: following the game", named, mode);
}

}  // namespace

namespace nhl::observer {

bool PairComm(uint8_t* base) {
  if (!On()) return false;
  const uint32_t mode = REX_LOAD_U32(kGameMode);
  const bool pair = !TeamMode(mode);
  if (!g_mode_checked) {
    g_mode_checked = true;
    CheckMode(mode, pair);
  }
  return pair;
}

void TakeGameMode(uint8_t* base) {
  const int mode = nhl::online::OnlineGameMode();
  const uint32_t had = REX_LOAD_U32(kGameMode);
  if (mode <= 0 || had == uint32_t(mode)) return;
  REX_STORE_U32(kGameMode, uint32_t(mode));
  REXLOG_INFO("[observer] the match's mode is {}, this copy had {}", mode, had);
}

void ResetPair() {
  g_pair = PairRules(RepeatWanted());
  g_mode_checked = false;
  g_mapped = 0;
}

std::vector<Contribution> ApplyPair(const TickFrame& f) {
  std::vector<Contribution> out = g_pair.Apply(f);
  if (g_pair.Count() != g_mapped) {
    g_mapped = g_pair.Count();
    const auto map = g_pair.Map();
    std::string line;
    for (uint32_t s = 0; s < 12; ++s)
      if (map[s] >= 0) line += fmt::format(" {}->{}", s, map[s]);
    REXLOG_INFO("[observer] Versus relay slot -> game index:{} (by rank)", line);
    SetSlotMap(map);
  }
  return out;
}

}  // namespace nhl::observer

// 2-player comm receive (r3 comm): muted on an observer; the feeder replaces it. A player posts
// ours to gd+0xA4 - 1 and theirs to 1 - that, and the input handler writes that slot unchecked,
// so with any local index but 1 or 2 (a roster that lists another member first) it does not run.
extern "C" REX_FUNC(sub_83210EE8) {
  if (nhl::observer::On()) return;
  const uint32_t gd = REX_LOAD_U32(kGameData);
  const uint32_t local = gd ? REX_LOAD_U32(gd + 0xA4) : 0;
  if (local != 1 && local != 2) {
    static bool logged = false;
    if (!logged) REXLOG_ERROR("[versus-input] local index {} is not a 2-player slot: inputs not read", local);
    logged = true;
    return;
  }
  __imp__sub_83210EE8(ctx, base);
}
