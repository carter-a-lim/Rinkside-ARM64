// shaders <output folder> <recording>...: converts, compiles and validates every shader the recordings draw with.
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#include "../shader_converter.h"
#include "compile.h"
#include "recording.h"

using namespace nhl::direct;

int Shaders(int argc, char** argv) {
  struct Item {
    ShaderCode code;
    ConvertOptions options;
    uint32_t draws = 0;
  };
  struct Sink : CommandReader::Sink {
    std::map<std::pair<uint64_t, int>, Item> items;
    void Draw(const CommandReader& state, const DrawCommand&) override {
      const uint32_t mode = state.Register(reg::kModeControl) & 7;
      for (uint32_t stage = 0; stage < 2; ++stage) {
        const ShaderCode* code = state.shader(ShaderStage(stage));
        // Copies and depth-only draws do not run the pixel shader.
        if (!code || (stage && mode != 4)) continue;
        const int position = stage && state.Register(reg::kProgramControl) >> 18 & 1
                                 ? int(state.Register(reg::kContextMisc) >> 8 & 0xFF) : -1;
        Item& item = items[{code->hash, position}];
        if (!item.draws++) item.code = *code, item.options.pixel_position_register = position;
      }
    }
  } sink;
  const std::filesystem::path folder = argv[0];
  std::filesystem::create_directories(folder);
  for (int i = 1; i < argc; ++i) {
    Recording recording;
    if (!recording.Play(argv[i], &sink)) return 1;
  }
  std::vector<const Item*> list;
  for (auto& [key, item] : sink.items) list.push_back(&item);
  std::atomic<size_t> next = 0;
  std::mutex mutex;
  uint32_t failed = 0, counts[2] = {}, jumps = 0, loops = 0, relative = 0;
  double convert_seconds = 0, compile_seconds = 0;
  auto work = [&] {
    for (size_t i; (i = next++) < list.size();) {
      const Item& item = *list[i];
      const bool pixel = item.code.stage == ShaderStage::kPixel;
      char name[64];
      std::snprintf(name, sizeof(name), "%s_%016llX%s", pixel ? "ps" : "vs", (unsigned long long)item.code.hash,
                    item.options.pixel_position_register >= 0 ? "_pos" : "");
      std::string error;
      double seconds[2] = {};
      ConvertedShader shader;
      for (const bool test : {false, true}) {
        ConvertOptions options = item.options;
        options.test = test;
        const auto start = std::chrono::steady_clock::now();
        ConvertedShader converted = ConvertShader(item.code, options);
        const auto middle = std::chrono::steady_clock::now();
        error = converted.error;
        if (error.empty()) {
          std::ofstream(folder / (std::string(name) + (test ? ".comp" : pixel ? ".frag" : ".vert"))) << converted.glsl;
          CompileGlsl(converted.glsl, test ? GlslStage::kCompute : pixel ? GlslStage::kPixel : GlslStage::kVertex, error);
        }
        if (!test) {
          seconds[0] = std::chrono::duration<double>(middle - start).count();
          seconds[1] = std::chrono::duration<double>(std::chrono::steady_clock::now() - middle).count();
          shader = std::move(converted);
        }
        if (!error.empty()) break;
      }
      std::lock_guard lock(mutex);
      ++counts[pixel];
      jumps += shader.has_jumps;
      loops += !shader.loops.empty();
      relative += shader.all_constants;
      convert_seconds += seconds[0];
      compile_seconds += seconds[1];
      if (!error.empty()) std::printf("FAIL %s (%u draws): %s\n", name, item.draws, error.substr(0, 600).c_str()), ++failed;
    }
  };
  std::vector<std::thread> threads;
  for (int i = 0; i < 8; ++i) threads.emplace_back(work);
  for (auto& thread : threads) thread.join();
  std::printf("%s %u vertex and %u pixel shaders, %u failed. With loops %u, jumps %u, indexed constants %u. "
              "Converting %.3f ms each, compiling %.1f ms each\n",
              failed || list.empty() ? "FAIL" : "PASS", counts[0], counts[1], failed, loops, jumps, relative,
              convert_seconds * 1000 / list.size(), compile_seconds * 1000 / list.size());
  return failed || list.empty() ? 1 : 0;
}
