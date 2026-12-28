// results <recording> <reference>: runs converted shaders on the GPU with the reference's inputs and compares.
#include <cmath>
#include <cstring>
#include <map>
#include <set>

#include "../reference.h"
#include "../shader_converter.h"
#include "compile.h"
#include "gpu.h"
#include "recording.h"

using namespace nhl::direct;

namespace {

bool Close(float a, float b) {
  if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
  if (a == b) return true;
  // GPUs may be a few steps off in divisions, powers and sines, and that adds up over a long shader.
  return std::fabs(a - b) <= 2e-4f * std::fmax(1.0f, std::fmax(std::fabs(a), std::fabs(b)));
}

}  // namespace

int ShaderResults(int argc, char** argv) {
  if (argc < 2) return 2;
  Gpu gpu;
  if (!gpu.Start()) return std::printf("FAIL no Vulkan device\n"), 1;
  constexpr VkBufferUsageFlags kStorage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  Buffer guest = gpu.Allocate(kMemorySize, kStorage);
  Buffer parameters = gpu.Allocate(65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  Buffer in = gpu.Allocate(kReferenceRuns * 64 * 16, kStorage);
  Buffer out = gpu.Allocate(kReferenceRuns * kReferenceOutputs * 16, kStorage);
  if (!guest.data || !parameters.data || !in.data || !out.data) return std::printf("FAIL out of memory\n"), 1;

  struct Compiled { ConvertedShader shader; std::vector<uint32_t> spirv; };
  struct Sink : CommandReader::Sink {
    std::multimap<uint32_t, ReferenceShader> references;
    std::map<uint64_t, Compiled> compiled;
    std::map<uint64_t, uint32_t> bad;
    std::set<uint64_t> tested[2];
    Gpu* gpu;
    Buffer *guest, *parameters, *in, *out;
    uint32_t draws = 0, runs = 0, broken = 0;
    uint64_t values = 0, different = 0, not_finite = 0;

    void Draw(const CommandReader& state, const DrawCommand&) override {
      const auto [first, last] = references.equal_range(draws++);
      for (auto it = first; it != last; ++it) Compare(state, it->second);
    }

    void Compare(const CommandReader& state, const ReferenceShader& want) {
      const ShaderStage stage = ShaderStage(want.stage);
      const ShaderCode* code = state.shader(stage);
      if (!code || ReferenceCheck(code->words.data(), uint32_t(code->words.size())) != want.check) {
        std::printf("FAIL draw %u: other shader than the reference\n", want.draw);
        ++broken;
        return;
      }
      Compiled& c = compiled[code->hash];
      std::string error;
      if (c.spirv.empty()) {
        ConvertOptions options;
        options.test = true;
        c.shader = ConvertShader(*code, options);
        error = c.shader.error;
        if (error.empty()) c.spirv = CompileGlsl(c.shader.glsl, GlslStage::kCompute, error);
      }
      std::memset(parameters->data, 0, size_t(parameters->size));
      std::vector<TextureParameters> textures(c.shader.textures.size());
      FillParameters(c.shader, stage, state.registers(), textures.data(), static_cast<uint32_t*>(parameters->data));
      for (uint32_t run = 0; run < kReferenceRuns; ++run) {
        float registers[64][4];
        ReferenceInputs(want.stage, want.draw, run, registers);
        std::memcpy(static_cast<uint8_t*>(in->data) + run * sizeof(registers), registers, sizeof(registers));
      }
      if (c.spirv.empty() || !gpu->Run(c.spirv, kReferenceRuns, *guest, *parameters, 2 + want.stage, *in, *out)) {
        std::printf("FAIL draw %u: did not run. %s\n", want.draw, error.c_str());
        ++broken;
        return;
      }
      ++runs;
      tested[want.stage].insert(code->hash);
      const auto* got = static_cast<const float(*)[kReferenceOutputs][4]>(out->data);
      uint32_t wrong = 0;
      for (uint32_t run = 0; run < kReferenceRuns; ++run)
        for (uint32_t slot = 0; slot < kReferenceOutputs; ++slot) {
          if (slot == 17 && want.stage) continue;  // Our own discard flag, not in the reference.
          for (uint32_t i = 0; i < 4; ++i) {
            const float a = got[run][slot][i], b = want.outputs[run][slot][i];
            ++values;
            not_finite += !std::isfinite(b);
            if (Close(a, b)) continue;
            ++different;
            if (!wrong++ && bad[code->hash] == 0)
              std::printf("%s_%016llX draw %u run %u output %u.%c: %g, reference %g\n", want.stage ? "ps" : "vs",
                          (unsigned long long)code->hash, want.draw, run, slot, "xyzw"[i], a, b);
          }
        }
      if (wrong) bad[code->hash] += wrong;
    }
  } sink;
  FILE* file = std::fopen(argv[1], "rb");
  if (!file) return std::printf("FAIL cannot open %s\n", argv[1]), 1;
  auto record = std::make_unique<ReferenceShader>();
  while (std::fread(record.get(), sizeof(*record), 1, file) == 1 && record->magic == kReferenceMagic)
    sink.references.emplace(record->draw, *record);
  std::fclose(file);
  sink.gpu = &gpu;
  sink.guest = &guest, sink.parameters = &parameters, sink.in = &in, sink.out = &out;
  bool ok;
  {
    // The GPU reads the same memory the recording plays into.
    Recording recording(static_cast<uint8_t*>(guest.data));
    ok = recording.Play(argv[0], &sink);
  }
  ok = ok && sink.runs && !sink.broken && sink.bad.empty() && sink.runs == sink.references.size();
  std::printf("%s %zu vertex and %zu pixel shaders in %u of %zu runs, %llu values, %llu different in %zu shaders "
              "(%llu reference values are infinite or not a number)\n",
              ok ? "PASS" : "FAIL", sink.tested[0].size(), sink.tested[1].size(), sink.runs, sink.references.size(),
              (unsigned long long)sink.values, (unsigned long long)sink.different, sink.bad.size(),
              (unsigned long long)sink.not_finite);
  for (Buffer* b : {&guest, &parameters, &in, &out}) gpu.Free(*b);
  return ok ? 0 : 1;
}
