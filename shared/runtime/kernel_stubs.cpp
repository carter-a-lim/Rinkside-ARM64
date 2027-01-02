// Host-side stubs for guest kernel imports not implemented by rexruntime 0.8.0.
//
// NHL Legacy imports the Xbox Live Vision camera API (XUsbcam*) from xam.xex.
// The game is fully playable without a camera, so report "no device".

#include <rex/hook.h>

#include "generated/default/nhllegacy_init.h"

namespace {
constexpr uint32_t kXErrorDeviceNotConnected = 0x48F;  // ERROR_DEVICE_NOT_CONNECTED
}

// DWORD XUsbcamGetState(): 0 = no camera present.
REX_EXTERN(__imp__XUsbcamGetState) {
  (void)base;
  ctx.r3.u64 = 0;
}

// DWORD XUsbcamSetConfig(XUSBCAM_CONFIG*): fail, no device attached.
REX_EXTERN(__imp__XUsbcamSetConfig) {
  (void)base;
  ctx.r3.u64 = kXErrorDeviceNotConnected;
}

// DWORD XamGetLanguage(): the console's language. The SDK leaves it a stub that returns whatever
// r3 held; its only caller (sub_830D89A0, building a request with the user's country, language and
// membership tier) then stored the low half of the user's XUID as the language. English (1), what
// the SDK's XGetLanguage and its user_language default answer. The game's text language is its own
// setting (shared/app/language.cpp) and does not come from here.
REX_EXTERN(__imp__XamGetLanguage) {
  (void)base;
  ctx.r3.u64 = 1;
}
