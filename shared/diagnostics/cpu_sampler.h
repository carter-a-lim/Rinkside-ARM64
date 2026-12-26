// Built-in CPU sampler (shared/diagnostics/cpu_sampler.cpp): NHL_CPU_SAMPLE.
#pragma once

namespace nhl::dev {

// Called once per second with the guest frame rate (nhl_vk_backend.cpp). Used by
// NHL_CPU_SAMPLE_TRIGGER=<fps> to start sampling when a stall cluster begins.
void CpuSamplerNoteFps(double fps);

// Called for every guest frame (nhl_vk_backend.cpp) with the frame time in ms.
// NHL_CPU_SAMPLE_SLOW_FRAMES consecutive frames >= NHL_CPU_SAMPLE_SLOW_MS ms in
// gameplay start the trigger window at the first slow frame instead of waiting
// for the 1 Hz fps report.
void CpuSamplerNoteFrame(double ms);

}  // namespace nhl::dev
