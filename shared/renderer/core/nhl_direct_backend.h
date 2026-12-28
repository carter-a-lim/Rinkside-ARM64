// Runs the direct renderer (shared/renderer/direct/) in the game, in place of the SDK's Vulkan renderer:
// NHL_DIRECT_RENDERER=1 or direct_renderer=1 in nhl_enhancements.ini. Off by default. See documentation/renderer-direct.md.
#pragma once

#include <memory>

#include <rex/graphics/command_processor.h>
#include <rex/graphics/graphics_system.h>

namespace nhl::graphics {

// Null when the option is off or the graphics card cannot run it (logged), so the caller uses the other renderer.
std::unique_ptr<rex::graphics::CommandProcessor> CreateDirectCommandProcessor(rex::graphics::GraphicsSystem* graphics,
                                                                              rex::system::KernelState* kernel);

}  // namespace nhl::graphics
