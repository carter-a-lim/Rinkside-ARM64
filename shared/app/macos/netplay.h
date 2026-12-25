#pragma once
#include <atomic>
#include <rex/chrono.h>
#include <rex/hid/input_system.h>
#include <rex/kernel/guest_memory.h>
#include <rex/kernel/title_runtime.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <pthread.h>
#include <unistd.h>

namespace rex {
REX_API void SetFrameClock(u64 (*source)());
}

namespace rex::chrono {
// Clock names used by the Windows SDK.
struct Clock : rex::Clock {
  static double guest_time_scalar() { return GetGuestTimeScalar(); }
  static void set_guest_time_scalar(double value) { SetGuestTimeScalar(value); }
  static auto guest_system_time_base() { return GetGuestSystemTimeBase(); }
  static void set_guest_system_time_base(u64 value) { SetGuestSystemTimeBase(value); }
  static auto guest_tick_frequency() { return GetGuestTickFrequency(); }
  static auto guest_tick_ratio() { return GetGuestTickRatio(); }
  static auto QueryHostTickCount() { return GetHostTickCount(); }
  static void set_guest_tick_source(u64 (*source)()) { SetFrameClock(source); }
};
}

namespace nhl::netplay {
inline rex::hid::IInputSystem* input = nullptr;
inline uint8_t* membase = nullptr;
enum class Status { Waiting, Connected, TimedOut, Desynced, Disconnected };
Status ConnectionStatus();
uint32_t LocalSlot();
uint32_t FrameVBlanks();
inline std::atomic<uint64_t> swaps{0};
void Stop();
}
