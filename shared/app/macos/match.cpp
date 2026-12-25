// Match hooks are shared with the Windows client. Only native stack symbol
// lookup for the GM diagnostics differs on Darwin.
#include <dlfcn.h>
#include <execinfo.h>
#include <string>
#include <string_view>
#include "shared/diagnostics/dev_watch.h"

namespace nhl::dev {
std::string GuestCallers(int max) {
  void* stack[96];
  const int n = backtrace(stack, 96);
  std::string result;
  for (int i = 0; i < n && max > 0; ++i) {
    Dl_info frame{};
    if (!dladdr(stack[i], &frame) || !frame.dli_sname) continue;
    std::string_view name(frame.dli_sname);
    if (name.starts_with("__imp__")) name.remove_prefix(7);
    if (!name.starts_with("sub_")) continue;
    if (!result.empty()) result += " <- ";
    result += name;
    --max;
  }
  return result;
}
}
