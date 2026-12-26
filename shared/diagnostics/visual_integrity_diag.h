// Opt-in F10-triggered capture for presentation problems which may not be simulation
// problems: guest render-record bones, palette arena, draw ring and a one-frame trace.
// NHL_VISUAL_INTEGRITY_DIAG=1 arms it; output goes to NHL_VISUAL_DIAG_DIR.
#pragma once

#include <cstdint>
#include <string>

namespace rex::graphics {
class RegisterFile;
class Shader;
}  // namespace rex::graphics
namespace rex::memory {
class Memory;
}  // namespace rex::memory

namespace nhl::visual_integrity_diag {
void OnFrame();
void OnDraw(const rex::graphics::RegisterFile& regs, rex::memory::Memory* memory,
            rex::graphics::Shader* vs, rex::graphics::Shader* ps, uint32_t index_count,
            uint32_t primitive, bool skipped);
void OnSwap(uint64_t frame, uint32_t draws);
std::string TakeTraceRequest();
}  // namespace nhl::visual_integrity_diag
