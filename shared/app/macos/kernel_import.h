#pragma once

#include <rex/hook.h>
#include <rex/platform.h>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
namespace {
using Import = void (*)(PPCContext&, uint8_t*);
inline Import KernelImport(const char* name) {
#if REX_PLATFORM_IOS
  // iOS links rexkernel statically into the app, so a title's strong __imp__
  // hook replaces the SDK's weak export. The SDK keeps its own implementation
  // under __rex_sdk_<name>; look that up, never the interposed hook.
  const std::string sdk_name = std::string("__rex_sdk_") + name;
  auto fn = reinterpret_cast<Import>(dlsym(RTLD_DEFAULT, sdk_name.c_str()));
#else
  static void* kernel = dlopen("@executable_path/librexkernel.dylib", RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
  auto fn = kernel ? reinterpret_cast<Import>(dlsym(kernel, name)) : nullptr;
#endif
  if (!fn) throw std::runtime_error(std::string("Missing kernel import ") + name);
  return fn;
}
}
