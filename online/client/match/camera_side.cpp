// Online, the camera always looks from behind this copy's own team: it attacks up the screen.
//
// The game's CameraPerspective option (profile setting 9, u32 0x83BEF4E0 + 452) can say otherwise: 0 PreferUp
// (the default), 1 PreferDown, 2 Alternate, 3 HomeUp, 4 AwayUp. It is saved with the profile and holds in
// every mode, so a player who has it changed attacks down the screen in his online games.
//
// Director vf+0x6C, sub_83454E18 (director, option), turns the option into the side it keeps (+440: 3 home,
// 4 away, 2 one end all match), which sub_83434428 makes the camera's end from. Called as a match's director
// starts (sub_834549E0) and as the option changes (sub_829F97F8). The option itself stays as saved: offline
// play still follows it.
//
// NHL_CAMERA_OWN_SIDE=0 leaves the option alone online. NHL_TEST_CAMERA_PERSPECTIVE=<0-4> (rigs) stands in
// for the saved option.

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/match/match_rules.h"

REX_EXTERN(__imp__sub_83454E18);
extern "C" REX_FUNC(sub_83454E18) {
  static const bool own_side = [] {
    const char* v = std::getenv("NHL_CAMERA_OWN_SIDE");
    return !(v && std::strcmp(v, "0") == 0);
  }();
  static const char* const test = std::getenv("NHL_TEST_CAMERA_PERSPECTIVE");
  const uint32_t director = ctx.r3.u32;
  if (test && *test) ctx.r4.u64 = uint32_t(std::atoi(test));
  const uint32_t saved = ctx.r4.u32;
  const bool online = nhl::online::InOnlineGame();
  if (online && own_side) ctx.r4.u64 = 0;
  const uint32_t used = ctx.r4.u32;
  __imp__sub_83454E18(ctx, base);
  if (online)
    REXLOG_INFO("[camera-side] perspective option {}, used {}: side {}", saved, used, uint32_t(REX_LOAD_U32(director + 440)));
}
