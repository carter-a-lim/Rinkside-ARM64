// Failures to catch: missing USB dependency, lost startup or hotplug event,
// duplicate pads, wrong family, dropped buttons/axes, stuck state after release,
// stale device on disconnect, or a crash/hang at shutdown. Virtual reports test
// the SDL -> title path only. Real USB/Bluetooth detection still needs hardware.
#include <SDL3/SDL.h>
#include <rex/driver_context.h>
#include <rex/driver_module.h>
#include <rex/hid/input_driver.h>
#include <rex/logging/logger.h>
#include <rex/settings_registry.h>

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

using namespace rex;
using namespace rex::hid;
extern "C" IInterface* ReXCreateInterface(const char*, u32);

struct Context final : IDriverContext {
  ISettingsRegistry& GetSettingsRegistry() override { return rex::GetSettingsRegistry(); }
  ILogger& GetLogger() override { return rex::GetLogger(); }
  Result<void> RunOnUIThread(MoveOnlyFunction<void()> fn) override { fn(); return {}; }
  void PostToUIThread(MoveOnlyFunction<void()> fn) override { fn(); }
};

void Check(bool ok, const char* step) {
  if (!ok) {
    std::fprintf(stderr, "FAIL %s (last SDL error %s)\n", step, SDL_GetError());
    std::exit(1);
  }
}

struct Profile {
  const char* name;
  u16 vendor, product;
  PadType type;
};

int main() {
  alarm(20);
  std::setbuf(stdout, nullptr);
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  Context context;
  constexpr auto key = IDriverModule::kInterface;
  auto* module = static_cast<IDriverModule*>(ReXCreateInterface(key.name, key.version));
  Check(module && module->GetDrivers().size() == 1, "load gamepad module");
  auto driver = module->GetDrivers()[0].create();
  auto& input = static_cast<IInputDriver&>(*driver);
  Check(bool(input.Initialize(context)), "initialize");
  std::vector<PadDevice> pads;
  for (int i = 0; i < 30; ++i) {
    input.EnumerateDevices(pads);
    SDL_Delay(10);
  }
  int count = 0;
  SDL_free(SDL_GetGamepads(&count));
  Check(count == int(pads.size()), "startup enumeration");
  for (const auto& p : pads) {
    std::printf("Physical %s %04x:%04x family=%u\n", p.name.c_str(), p.info.vendor, p.info.product, unsigned(p.info.type));
    Check(bool(input.GetDeviceState(p.id)), "physical state");
  }
  const Profile profiles[] = {
    {"Xbox One", 0x045e, 0x02ea, PadType::kXOne},
    {"DualShock 4", 0x054c, 0x09cc, PadType::kPS4},
    {"DualSense", 0x054c, 0x0ce6, PadType::kPS5},
    {"Switch Pro", 0x057e, 0x2009, PadType::kSwitchPro},
  };
  for (const auto& p : profiles) {
    auto before = input.GetDeviceRevision();
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = p.vendor;
    desc.product_id = p.product;
    desc.name = p.name;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
    auto instance = SDL_AttachVirtualJoystick(&desc);
    auto* joy = SDL_OpenJoystick(instance);
    Check(joy && input.GetDeviceRevision() != before, "connect");
    input.EnumerateDevices(pads);
    Check(int(pads.size()) == count + 1, "one new device");
    const auto& device = pads.back();
    auto id = device.id;
    std::printf("Virtual %s family=%u ", p.name, unsigned(device.info.type));
    Check(device.info.type == p.type, "profile");
    for (bool pressed : {true, false}) {
      SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, pressed);
      SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_EAST, pressed);
      SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, pressed ? 23000 : 0);
      SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHTY, pressed ? -21000 : 0);
      SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, pressed ? 32767 : -32768);
      SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, pressed ? 32767 : -32768);
      SDL_UpdateJoysticks();
      auto state = input.GetDeviceState(id);
      Check(state && state->buttons == (pressed ? (kPadA | kPadB) : 0), "buttons");
      Check(state->thumb_lx == (pressed ? 23000 : 0) && state->thumb_ry == (pressed ? 20999 : -1), "sticks");
      Check(state->left_trigger == (pressed ? 255 : 0) && state->right_trigger == state->left_trigger, "triggers");
    }
    before = input.GetDeviceRevision();
    SDL_CloseJoystick(joy);
    Check(SDL_DetachVirtualJoystick(instance) && input.GetDeviceRevision() != before, "remove");
    input.EnumerateDevices(pads);
    Check(int(pads.size()) == count && !input.GetDeviceState(id), "disconnected state");
    std::puts("PASS");
  }
  // A different subsystem may keep SDL alive across a driver restart.
  Check(SDL_InitSubSystem(SDL_INIT_GAMEPAD), "retain SDL");
  input.Shutdown();
  SDL_VirtualJoystickDesc early;
  SDL_INIT_INTERFACE(&early);
  early.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  early.name = "Early DualSense";
  early.vendor_id = 0x054c;
  early.product_id = 0x0ce6;
  early.naxes = SDL_GAMEPAD_AXIS_COUNT;
  early.nbuttons = SDL_GAMEPAD_BUTTON_DPAD_RIGHT + 1;
  auto id = SDL_AttachVirtualJoystick(&early);
  Check(id && bool(input.Initialize(context)), "restart");
  input.EnumerateDevices(pads);
  Check(int(pads.size()) == count + 1, "already connected before startup");
  SDL_Event duplicate{};
  duplicate.type = SDL_EVENT_GAMEPAD_ADDED;
  duplicate.gdevice.which = id;
  Check(SDL_PushEvent(&duplicate), "late event");
  input.EnumerateDevices(pads);
  Check(int(pads.size()) == count + 1, "duplicate event");
  Check(SDL_DetachVirtualJoystick(id), "detach early pad");
  std::puts("PASS startup and duplicate event");
  input.Shutdown();
  SDL_Quit();
  std::puts("PASS shutdown");
}
