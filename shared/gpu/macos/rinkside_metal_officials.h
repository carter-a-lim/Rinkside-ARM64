// Included by the Metal command processor. The SDK builds as a separate
// dylib, so the title supplies its own memory and local settings at launch.
#pragma once
#include <atomic>
#include <bit>
#include <rex/platform.h>
#include <mach/mach.h>
#if REX_PLATFORM_IOS
// mach/mach_vm.h is unsupported in the iOS SDK; vm_map.h has vm_read_overwrite.
#include <mach/vm_map.h>
#else
#include <mach/mach_vm.h>
#endif
#include <rex/kernel/heap.h>
#include "officials_host.h"
#include "../../gameplay/skater_state.h"
#include "../../renderer/core/officials.h"

static std::atomic<const OfficialsHost*> officials_host{nullptr};

extern "C" void RinkSideInstallOfficials(const OfficialsHost* host) {
  officials_host.store(host, std::memory_order_release);
}

#define NHL_METAL_OFFICIALS
#include "../../renderer/core/officials_vk.inl"
#undef NHL_METAL_OFFICIALS

namespace rex::graphics::metal {

bool MetalCommandProcessor::IssueDraw(xenos::PrimitiveType type, uint32_t count, IndexBuffer* indices,
                                      bool major) {
  if (officials_swap_ != swap_count_) {
    officials_swap_ = swap_count_;
    const auto* host = officials_host.load(std::memory_order_acquire);
    const bool enabled = host && host->enabled();
    if (enabled != show_officials_) {
      show_officials_ = enabled;
      if (!enabled && officials_) officials_->clear();
      REXLOG_INFO("[metal-officials] enabled={}", enabled);
    }
  }
  if (show_officials_ && indices && count >= 6 && active_vertex_shader_ && active_pixel_shader_ &&
      (officials_ || (count > 1000 && register_file_->GetTextureFetch(16).size_2d.height == 159))) {
    if (!officials_) {
      officials_ = std::make_shared<Officials>();
      officials_->memory = officials_host.load(std::memory_order_acquire)->memory;
    }
    if (officials_->handle(*this, type, count, indices, major)) return true;
  }
  return IssueDrawDirect(type, count, indices, major);
}

}  // namespace rex::graphics::metal
