// Boot movies wait on guest time between asset requests. Limit the default
// speed-up to unattended phases so language selection and Start run normally.
#include "shared/app/fast_boot.h"
#include "shared/frontend/branding.h"
#include "shared/input/menu_kbm.h"

#include <atomic>
#include <cstdlib>
#include <mutex>

#ifdef __APPLE__
#include <rex/chrono.h>
#else
#include <rex/chrono/clock.h>
#endif
#include <rex/logging.h>

namespace nhl::fast_boot {
namespace {
std::atomic<bool> g_active{false};
bool automatic = false;
std::mutex title_mutex;
bool title_loading = false;
void SetClock(double speed) {
#ifdef __APPLE__
  rex::Clock::SetGuestTimeScalar(speed);
#else
  rex::chrono::Clock::set_guest_time_scalar(speed);
#endif
}
void Speed(double speed) {
  SetClock(speed);
  REXLOG_INFO("[fast-boot] guest clock x{}", speed);
}
}

void Start() {
  const char* v = std::getenv("NHL_FAST_BOOT");
  if (!v && nhl::branding::NativeMenuThemeEnabled()) {
    automatic = true;
    g_active = true;
    return;
  }
  const double speed = v ? std::atof(v) : 0.0;
  if (speed <= 1.0) return;
  SetClock(speed);
  g_active = true;
  REXLOG_INFO("[fast-boot] guest clock x{} until the main menu", speed);
}

void SetTitleLoading(bool loading) {
  if (!automatic) return;
  // Input and file notifications can race. A late Start must never speed up
  // the main menu after the title state has already been cleared.
  std::lock_guard lock(title_mutex);
  if (loading == title_loading || (loading && !menu_kbm::OnTitle())) return;
  title_loading = loading;
  Speed(loading ? 4 : 1);
}

void OnAssetOpen(std::string_view path) {
  if (!g_active.load()) return;
  if (automatic) {
    if (path.ends_with("bootscenedef.lua")) Speed(4);
    else if (path.ends_with("languageselect.big")) Speed(1);
    else if (path.ends_with("01_legal.big")) Speed(4);
    else if (path.ends_with("ealogo.vp6") || path.ends_with("03_pressstart.big") ||
             path.ends_with("nhlmainmenubackground.big")) {
      if (g_active.exchange(false)) Speed(1);
    }
  } else if (path.ends_with("nhlmainmenubackground.big") && g_active.exchange(false)) {
    Speed(1);
  }
}
}  // namespace nhl::fast_boot
