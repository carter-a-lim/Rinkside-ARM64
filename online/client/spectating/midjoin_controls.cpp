// A mid-match joiner's own control settings (Skill Stick or not, auto back-skate, left stick hitting, ...).
//
// They are part of the match: each copy works out every human's pad with them, so they are in the lineup entry
// (sub_8313D6F0 puts them in the input system from there) and a change in the pause menu sends the lineup
// (sub_829FC5E8). A joiner's entry is made on every copy and was another human's, settings and all: he played
// with theirs. They come with his player now (observer_feed.cpp SendOwnPro).
#include "online/client/spectating/midjoin_controls.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"

namespace {

// The game's settings object: seven users of 1968 bytes, this copy's player the first (its lineup code is 0).
// +3193 the scheme, +3194 (entry +0x24), +3195..+3198 (entry +0x2C..+0x2F).
constexpr uint32_t kSettings = 0x83BD3074, kScheme = 3193;

std::mutex g_mutex;
std::map<std::string, nhl::midjoin::Controls> g_kept;  // under it: by join text

}  // namespace

namespace nhl::midjoin {

Controls EntryControls(uint8_t* base, uint32_t entry) {
  Controls c{uint8_t(REX_LOAD_U32(entry + 0x20)), REX_LOAD_U8(entry + 0x24)};
  for (uint32_t i = 0; i < 4; ++i) c[2 + i] = REX_LOAD_U8(entry + 0x2C + i);
  return c;
}

void SetEntryControls(uint8_t* base, uint32_t entry, const Controls& c) {
  REX_STORE_U32(entry + 0x20, uint32_t(c[0]));
  REX_STORE_U8(entry + 0x24, c[1]);
  for (uint32_t i = 0; i < 4; ++i) REX_STORE_U8(entry + 0x2C + i, c[2 + i]);
}

Controls OwnControls(uint8_t* base) {
  const uint32_t settings = REX_LOAD_U32(kSettings);
  if (!settings) return kDefaultControls;
  Controls c{REX_LOAD_U8(settings + kScheme)};
  for (uint32_t i = 1; i < 6; ++i) c[i] = REX_LOAD_U8(settings + kScheme + i) != 0;
  return c;
}

void KeepControls(const std::string& join, const Controls& controls) {
  std::lock_guard lock(g_mutex);
  g_kept[join] = controls;
}

Controls ControlsOf(const std::string& join) {
  std::lock_guard lock(g_mutex);
  const auto it = g_kept.find(join);
  return it == g_kept.end() ? kDefaultControls : it->second;
}

// The six asked for with NHL_TEST_CONTROLS=<six digits>@<profile name>[+<six digits>@<name>...]; first 0xFF: none.
static const Controls& Wanted() {
  static const Controls want = [] {
    Controls c{0xFF};
    const char* v = std::getenv("NHL_TEST_CONTROLS");
    const char* me = std::getenv("NHL_PROFILE_NAME");
    const std::string all = v ? "+" + std::string(v) + "+" : "";
    const size_t at = me ? all.find("@" + std::string(me) + "+") : std::string::npos;
    if (at != std::string::npos && at >= 7)
      for (size_t i = 0; i < 6; ++i) c[i] = uint8_t(all[at - 6 + i] - '0');
    return c;
  }();
  return want;
}

// Logs any change to the saved settings the test started with.
void TestControls(uint8_t* base) {
  if (Wanted()[0] == 0xFF) return;
  const uint32_t settings = REX_LOAD_U32(kSettings);
  if (!settings) return;
  static std::mutex mutex;
  static Controls last = Wanted();
  std::lock_guard lock(mutex);
  Controls now{};
  for (uint32_t i = 0; i < 6; ++i) now[i] = REX_LOAD_U8(settings + kScheme + i);
  if (now == last) return;
  REXLOG_WARN("[controls] the saved settings changed: {}{}{}{}{}{} -> {}{}{}{}{}{}", last[0], last[1], last[2], last[3], last[4],
              last[5], now[0], now[1], now[2], now[3], now[4], now[5]);
  last = now;
}

}  // namespace nhl::midjoin

// The loaded profile's settings (r3 the settings object, r4 the user) into the input system, which the lineup of
// every later match is built from. The rig's go in here, as a player's own do.
REX_EXTERN(__imp__sub_829FA000);
extern "C" REX_FUNC(sub_829FA000) {
  const auto& want = nhl::midjoin::Wanted();
  if (want[0] != 0xFF && ctx.r4.u32 == 0) {
    for (uint32_t i = 0; i < 6; ++i) REX_STORE_U8(ctx.r3.u32 + kScheme + i, want[i]);
    REXLOG_INFO("[controls] test: the profile's settings are the ones asked for");
  }
  __imp__sub_829FA000(ctx, base);
}
