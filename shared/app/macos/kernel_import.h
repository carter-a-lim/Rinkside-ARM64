#pragma once

#include <rex/hook.h>
#include <rex/platform.h>
#include <dlfcn.h>
#include <stdexcept>
namespace {
using Import = void (*)(PPCContext&, uint8_t*);
inline Import KernelImport(const char* name) {
#if REX_PLATFORM_IOS
  // iOS links rexkernel statically into the app; its __imp__ symbols are
  // exported from the main executable, so look them up in the global scope.
  auto fn = reinterpret_cast<Import>(dlsym(RTLD_DEFAULT, name));
#else
  static void* kernel = dlopen("@executable_path/librexkernel.dylib", RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
  auto fn = kernel ? reinterpret_cast<Import>(dlsym(kernel, name)) : nullptr;
#endif
  if (!fn) throw std::runtime_error(std::string("Missing kernel import ") + name);
  return fn;
}
}
