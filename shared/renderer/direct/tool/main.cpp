// Runs the direct renderer's parts on graphics recordings. See documentation/renderer-direct.md.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>

#include "../command_reader.h"
#include "../reference.h"
#include "recording.h"

using namespace nhl::direct;

int Shaders(int argc, char** argv);
int ShaderResults(int argc, char** argv);
int Textures(int argc, char** argv);
int Survey(int argc, char** argv);
int Render(int argc, char** argv);
int Bench(int argc, char** argv);

namespace {

// draws <recording> [reference]: reads the commands, and compares every draw with the shipping renderer's.
int Draws(int argc, char** argv) {
  struct Sink : CommandReader::Sink {
    FILE* reference = nullptr;
    uint32_t draws = 0, swaps = 0, differ = 0, missing = 0;
    std::map<uint32_t, uint32_t> register_differs;
    std::unique_ptr<ReferenceDraw> want = std::make_unique<ReferenceDraw>();

    void Swap(uint32_t, uint32_t, uint32_t) override { ++swaps; }
    void Draw(const CommandReader& state, const DrawCommand& draw) override {
      ++draws;
      if (!reference) return;
      if (std::fread(want.get(), sizeof(ReferenceDraw), 1, reference) != 1 || want->magic != kReferenceMagic) {
        ++missing;
        return;
      }
      bool same = want->primitive == draw.primitive && want->index_count == draw.index_count &&
                  want->indexed == uint32_t(draw.indexed);
      if (!same && differ < 5)
        std::printf("draw %u: primitive %u/%u count %u/%u indexed %u/%u\n", draws - 1, draw.primitive, want->primitive,
                    draw.index_count, want->index_count, draw.indexed, want->indexed);
      for (uint32_t stage = 0; stage < 2; ++stage) {
        const ShaderCode* code = state.shader(ShaderStage(stage));
        const uint32_t words = code ? uint32_t(code->words.size()) : 0;
        const uint32_t check = code ? ReferenceCheck(code->words.data(), words) : 0;
        if (words != want->shader_words[stage] || check != want->shader_check[stage]) {
          if (differ < 5) std::printf("draw %u: stage %u shader %u/%u words\n", draws - 1, stage, words, want->shader_words[stage]);
          same = false;
        }
      }
      auto compare = [&](uint32_t first, const uint32_t* values, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i)
          if (state.Register(first + i) != values[i]) {
            if (!register_differs[first + i]++ && register_differs.size() < 20)
              std::printf("draw %u: register %04X is %08X, reference %08X\n", draws - 1, first + i,
                          state.Register(first + i), values[i]);
            same = false;
          }
      };
      compare(kReferenceContextFirst, want->context, kReferenceContextCount);
      compare(kReferenceConstantFirst, want->constants, kReferenceConstantCount);
      differ += !same;
    }
  } sink;
  if (argc > 1 && !(sink.reference = std::fopen(argv[1], "rb"))) return std::printf("FAIL cannot open %s\n", argv[1]), 1;
  Recording recording;
  if (!recording.Play(argv[0], &sink)) return 1;
  uint32_t extra = 0;
  while (sink.reference && std::fread(sink.want.get(), sizeof(ReferenceDraw), 1, sink.reference) == 1) ++extra;
  if (sink.reference) std::fclose(sink.reference);
  const bool ok = sink.draws && !sink.differ && !sink.missing && !extra;
  std::printf("%s draws %u swaps %u packets %llu in %.2f ms, differing %u, not in reference %u, only in reference %u%s\n",
              ok ? "PASS" : "FAIL", sink.draws, sink.swaps, (unsigned long long)recording.packets,
              recording.packet_seconds * 1000, sink.differ, sink.missing, extra, sink.reference ? "" : " (no reference)");
  return ok ? 0 : 1;
}

// memory <recording> <draw> <file>: saves guest memory and registers as they are at one draw.
int Memory(char** argv) {
  struct Sink : CommandReader::Sink {
    uint32_t left;
    FILE* file;
    bool done = false;
    void Draw(const CommandReader& state, const DrawCommand&) override {
      if (done || left--) return;
      done = std::fwrite(state.memory(), 1, kMemorySize, file) == kMemorySize &&
             std::fwrite(state.registers(), 4, kRegisterCount, file) == kRegisterCount;
    }
  } sink;
  sink.left = uint32_t(std::atoi(argv[1]));
  sink.file = std::fopen(argv[2], "wb");
  if (!sink.file) return 1;
  Recording recording;
  const bool ok = recording.Play(argv[0], &sink) && sink.done;
  std::fclose(sink.file);
  std::printf("%s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string command = argc > 1 ? argv[1] : "";
  if (command == "draws" && argc > 2) return Draws(argc - 2, argv + 2);
  if (command == "render" && argc > 3) return Render(argc - 2, argv + 2);
  if (command == "bench") return Bench(argc - 2, argv + 2);
  if (command == "survey" && argc > 2) return Survey(argc - 2, argv + 2);
  if (command == "textures" && argc > 3) return Textures(argc - 2, argv + 2);
  if (command == "memory" && argc == 5) return Memory(argv + 2);
  if (command == "shaders" && argc > 3) return Shaders(argc - 2, argv + 2);
  if (command == "results" && argc > 3) return ShaderResults(argc - 2, argv + 2);
  std::printf("usage: direct_tool draws <recording.xtr> [reference file]\n"
              "       direct_tool shaders <output folder> <recording.xtr>...\n"
              "       direct_tool results <recording.xtr> <shader reference file>\n"
              "       direct_tool textures <output folder> <recording.xtr> [texture reference file]\n"
              "       direct_tool render <recording.xtr> <picture.png> [repeats] [shader folder] [no-validation]\n"
              "       direct_tool survey <recording.xtr>\n"
              "       direct_tool memory <recording.xtr> <draw> <file>\n");
  return 2;
}
