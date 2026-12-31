// Dispatch guest menu events even when optional trace logging is off.
#include "offline/threes/lineup.h"
#include "online/client/network/online.h"
#include "generated/default/nhllegacy_init.h"
#include "offline/franchise/live_start.h"
#include "online/client/profile/level_card.h"
#include "online/client/spectating/midjoin.h"
#include "shared/input/menu_kbm.h"
#include <cstdlib>
#include <cstring>
#include <rex/hook.h>
#include <rex/logging.h>

// Dev: NHL_APT_TRACE=1 logs the front end's ActionScript trace() lines ([apt] ...). The Trace
// opcode (sub_82486E28, slot 0x26 of the interpreter's table at 0x83B4B028) prints through
// the callback at 0x83D95448+24 with "AptTrace: %s"; retail points it at sub_833FBEA0, the
// shared empty stub (also the table's unimplemented opcodes), so only calls with that format
// are traces.
REX_HOOK_RAW(sub_833FBEA0) {
  static const bool on = [] {
    const char* v = std::getenv("NHL_APT_TRACE");
    return v && *v && *v != '0';
  }();
  // r4 is the text (char *). Unprintable bytes show as '.'.
  // Every build hands the lines to online/client/lobby/lobby_positions.cpp (the players' picks).
  if (ctx.r3.u32 == 0x8232FA64 && ctx.r4.u32) {
    const char* t = reinterpret_cast<const char*>(base + ctx.r4.u32 + REX_PHYS_HOST_OFFSET(ctx.r4.u32));
#if defined(__APPLE__) || defined(NHL_HAVE_VULKAN_BACKEND)
    nhl::live::Screen(ctx, base, std::string_view(t, strnlen(t, 400)));
#endif
    nhl::threes::Menu(std::string_view(t, strnlen(t, 400)));
    nhl::online::OnAptTrace(std::string_view(t, strnlen(t, 400)));
    nhl::midjoin::OnAptTrace(std::string_view(t, strnlen(t, 400)));  // the screen a joiner has up
    nhl::level_card::OnAptTrace(std::string_view(t, strnlen(t, 400)));  // the post-match level card
    nhl::menu_kbm::OnMenuTrace(std::string_view(t, strnlen(t, 400)));
  }
  if (on && ctx.r3.u32 == 0x8232FA64 && ctx.r4.u32) {
    const uint8_t* s = base + ctx.r4.u32 + REX_PHYS_HOST_OFFSET(ctx.r4.u32);
    std::string text;
    for (uint32_t i = 0; i < 400 && s[i]; ++i) {
      const uint8_t b = s[i];
      text += (b >= 32 && b < 127) ? char(b) : '.';
    }
#ifdef __APPLE__
    REXLOG_INFO("[apt] {}", text);
#else
    REXKRNL_INFO("[apt] {}", text);
#endif
  }
  __imp__sub_833FBEA0(ctx, base);
}
