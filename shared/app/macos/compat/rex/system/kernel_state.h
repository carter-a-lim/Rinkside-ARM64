#pragma once
// The Metal SDK moved the guest allocator and virtual mapping into TitleRuntime.
#include "shared/runtime/guest_memory.h"
namespace nhl::mac {
struct GuestHeap {
  uint8_t* virtual_membase() const { return static_cast<uint8_t*>(REX_RUNTIME()->GetMembase().GetBase()); }
  uint32_t SystemHeapAlloc(uint32_t size) const { return guest::GuestAlloc(size); }
  void SystemHeapFree(uint32_t address) const { (void)REX_GUEST_MEMORY()->Free(address); }
  template <class T> T TranslateVirtual(uint32_t address) const {
    return reinterpret_cast<T>(REX_RUNTIME()->GetMembase().GetBase() + address);
  }
};
inline constexpr GuestHeap guest_heap;
// What shared code asks the Windows SDK's kernel state for.
struct KernelState {
  const GuestHeap* memory() const { return &guest_heap; }
};
inline constexpr KernelState kernel_state;
}
#define REX_KERNEL_MEMORY() (&::nhl::mac::guest_heap)
#define REX_KERNEL_STATE() (REX_RUNTIME() ? &::nhl::mac::kernel_state : nullptr)
