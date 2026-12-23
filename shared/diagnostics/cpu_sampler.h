// Built-in CPU sampler (shared/diagnostics/cpu_sampler.cpp): NHL_CPU_SAMPLE.
#pragma once

namespace nhl::dev {

// Called once per second with the guest frame rate (nhl_vk_backend.cpp). Used by
// NHL_CPU_SAMPLE_TRIGGER=<fps> to start sampling when a stall cluster begins.
void CpuSamplerNoteFps(double fps);

}  // namespace nhl::dev
