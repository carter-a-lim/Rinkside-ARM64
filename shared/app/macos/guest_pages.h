#pragma once
#include <rex/memory/virtual_memory.h>
#include <cstdint>
#include <cstring>

namespace nhl::mac {
inline bool ReadableRegion(uintptr_t address, uintptr_t& lo, uintptr_t& hi) {
  size_t remaining = 0;
  rex::memory::PageAccess access{};
  if (!rex::memory::QueryProtect(reinterpret_cast<void*>(address), remaining, access) ||
      access == rex::memory::PageAccess::kNoAccess) return false;
  lo = address;
  hi = address + remaining;
  return true;
}

// Only widen data-page access for the duration of a title data update. The
// caller supplies an image address, never a recompiled host code address.
inline bool WriteData(void* address, const void* source, size_t size) {
  using rex::memory::PageAccess;
  const auto page = rex::memory::GetPageSize();
  const auto p = reinterpret_cast<uintptr_t>(address);
  const auto start = p - p % page;
  auto* first = reinterpret_cast<void*>(start);
  const size_t length = (p - start + size + page - 1) / page * page;
  size_t remaining = 0;
  PageAccess access{};
  if (!size || !rex::memory::QueryProtect(first, remaining, access) || remaining < length ||
      (access != PageAccess::kReadOnly && access != PageAccess::kReadWrite)) return false;
  if (access == PageAccess::kReadOnly && !rex::memory::Protect(first, length, PageAccess::kReadWrite))
    return false;
  std::memcpy(address, source, size);
  return access == PageAccess::kReadWrite || rex::memory::Protect(first, length, access);
}
}
