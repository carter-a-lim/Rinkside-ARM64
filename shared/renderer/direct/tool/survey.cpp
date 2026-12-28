// survey <recording>: counts the draw state a renderer has to support.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "../shader_converter.h"
#include "recording.h"

using namespace nhl::direct;

namespace {

struct Sink : CommandReader::Sink {
  std::map<std::string, std::map<std::string, uint32_t>> counts;
  std::string pass;
  uint32_t draws = 0, pass_draws = 0, first = 0;

  template <typename... Args>
  void Count(const char* group, const char* format, Args... args) {
    char text[256];
    std::snprintf(text, sizeof(text), format, args...);
    ++counts[group][text];
  }
  void EndPass() {
    if (pass_draws) std::printf("%5u %4u draws  %s\n", first, pass_draws, pass.c_str());
    pass_draws = 0;
  }
  void Draw(const CommandReader& s, const DrawCommand& d) override {
    const uint32_t index = draws++;
    const uint32_t mode = s.Register(0x2208) & 7;
    const uint32_t surface = s.Register(0x2000), depth = s.Register(0x2002);
    char text[300];
    if (mode == 6) {
      EndPass();
      const uint32_t control = s.Register(0x2318), info = s.Register(0x231B), pitch = s.Register(0x231A);
      const uint32_t* fetch = s.registers() + 0x4800;
      float v[6] = {};
      const uint32_t at = fetch[0] & 0x1FFFFFFC;
      for (int i = 0; i < 6; ++i) {
        uint32_t w;
        std::memcpy(&w, s.memory() + at + i * 4, 4);
        w = SwapEndian(w, fetch[1] & 3);
        std::memcpy(&v[i], &w, 4);
      }
      std::printf("%5u COPY source %u sample %u clear %u%u command %u to %08X pitch %u height %u format %u number %u exp %d "
                  "swap %u endian %u array %u slice %u | rect %.1f,%.1f %.1f,%.1f %.1f,%.1f | surface %u msaa %u color %X fmt %u exp %d "
                  "depth %X fmt %u | offset %08X clearcolor %08X %08X cleardepth %08X\n",
                  index, control & 7, control >> 4 & 7, control >> 8 & 1, control >> 9 & 1, control >> 20 & 3, s.Register(0x2319),
                  pitch & 0x3FFF, pitch >> 16 & 0x3FFF, info >> 7 & 63, info >> 13 & 7, int32_t(info << 10) >> 26, info >> 24 & 1,
                  info & 7, info >> 3 & 1, info >> 4 & 7, v[0], v[1], v[2], v[3], v[4], v[5], surface & 0x3FFF, surface >> 16 & 3,
                  s.Register(0x2001) & 0xFFF, s.Register(0x2001) >> 16 & 15, int32_t(s.Register(0x2001) << 6) >> 26, depth & 0xFFF,
                  depth >> 16 & 1, s.Register(0x2080), s.Register(0x231E), s.Register(0x231F), s.Register(0x231D));
      return;
    }
    const uint32_t mask = s.Register(0x2104), dc = s.Register(0x2200), color = s.Register(0x2001);
    std::snprintf(text, sizeof(text), "mode %u surface %u msaa %u color %X fmt %u exp %d depth %X fmt %u", mode, surface & 0x3FFF,
                  surface >> 16 & 3, color & 0xFFF, color >> 16 & 15, int32_t(color << 6) >> 26, depth & 0xFFF, depth >> 16 & 1);
    if (pass != text) EndPass(), pass = text, first = index;
    ++pass_draws;
    Count("mode", "%u", mode);
    if (d.primitive == 8 || d.primitive == 2 || (s.Register(0x2202) & 16) || s.Register(0x2205) >> 11 & 7) {
    const ShaderCode* pixel = s.shader(ShaderStage::kPixel);
    const uint32_t* fetch = s.registers() + 0x4800;
    std::printf("  %5u special: primitive %u count %u fetch %08X %08X shaders %016llX %016llX mask %X depth %08X stencil %08X scissor %08X c0", index,
                d.primitive, d.index_count, fetch[0], fetch[1], (unsigned long long)s.shader(ShaderStage::kVertex)->hash,
                pixel ? (unsigned long long)pixel->hash : 0ull, mask, dc, s.Register(0x210D), s.Register(0x2082));
    for (int i = 0; i < 4; ++i) {
      float c;
      std::memcpy(&c, s.registers() + 0x4400 + i, 4);
      std::printf(" %g", c);
    }
    std::printf(" v");
    for (int i = 0; i < 12; ++i) {
      uint32_t w;
      std::memcpy(&w, s.memory() + (fetch[0] & 0x1FFFFFFC) + i * 4, 4);
      w = SwapEndian(w, fetch[1] & 3);
      float c;
      std::memcpy(&c, &w, 4);
      std::printf(" %g", c);
    }
    std::printf("\n");
  }
  if (const char* chosen = std::getenv("DIRECT_TOOL_DRAW"); chosen && uint32_t(std::atoi(chosen)) == index) {
    for (uint32_t stage = 0; stage < 2; ++stage) {
      const ShaderCode* code = s.shader(ShaderStage(stage));
      if (!code) continue;
      ConvertOptions options;
      if (stage && s.Register(0x2180) >> 18 & 1) options.pixel_position_register = int(s.Register(0x2181) >> 8 & 255);
      const ConvertedShader shader = ConvertShader(*code, options);
      std::printf("  color control %08X alpha ref %08X blend %08X depth %08X mask %X raster %08X\n", s.Register(0x2202), s.Register(0x210E), s.Register(0x2201), s.Register(0x2200), s.Register(0x2104), s.Register(0x2205));
      std::printf("draw %u stage %u shader %016llX constants from %u to %u\n", index, stage, (unsigned long long)code->hash,
                  s.Register(0x2307 + stage) & 0x1FF, s.Register(0x2307 + stage) >> 12 & 0x1FF);
      for (const TextureUse& use : shader.textures) {
        const uint32_t* f = s.registers() + 0x4800 + use.slot * 6;
        std::printf("  texture %u: %08X %08X %08X %08X %08X %08X\n", use.slot, f[0], f[1], f[2], f[3], f[4], f[5]);
      }
      const uint32_t base = s.Register(0x2307 + stage) & 0x1FF;
      for (uint16_t c : shader.constants) {
        float v[4];
        std::memcpy(v, s.registers() + 0x4000 + (base + c) * 4, 16);
        std::printf("  c%u: %g %g %g %g\n", c, v[0], v[1], v[2], v[3]);
      }
      std::printf("%s\n", shader.glsl.substr(shader.glsl.find("void Program")).c_str());
    }
  }
  Count("primitive", "%u indexed %u size %u endian %u", d.primitive, d.indexed, d.index_bytes, uint32_t(d.index_endian));
    Count("color mask", "%04X", mask);
    Count("depth control", "test %u write %u func %u stencil %u back %u ops %06X", dc >> 1 & 1, dc >> 2 & 1, dc >> 4 & 7, dc & 1,
          dc >> 7 & 1, dc & 1 ? dc >> 8 : 0);
    if (dc & 1) Count("stencil ref", "%08X", s.Register(0x210D));
    Count("blend", "%08X", s.Register(0x2201));
    Count("color control", "alpha test %u func %u to mask %u", s.Register(0x2202) >> 3 & 1, s.Register(0x2202) & 7, s.Register(0x2202) >> 4 & 1);
    Count("raster", "%08X", s.Register(0x2205));
    Count("vte", "%08X", s.Register(0x2206));
    Count("clip", "%08X", s.Register(0x2204));
    Count("vtx", "%08X", s.Register(0x2302));
    Count("window offset", "%08X", s.Register(0x2080));
    Count("cliprect", "%08X", s.Register(0x2083));
    Count("scissor", "%08X %08X screen %08X %08X", s.Register(0x2081), s.Register(0x2082), s.Register(0x200E), s.Register(0x200F));
    Count("index offset", "%d reset %08X min %X max %X", int32_t(s.Register(0x2102)), s.Register(0x2103), s.Register(0x2101), s.Register(0x2100));
    float vp[6];
    std::memcpy(vp, s.registers() + 0x210F, sizeof(vp));
    Count("viewport", "%g %g %g %g %g %g", vp[0], vp[1], vp[2], vp[3], vp[4], vp[5]);
    if (s.Register(0x2205) >> 11 & 7) {
      float po[4];
      std::memcpy(po, s.registers() + 0x2380, sizeof(po));
      Count("polygon offset", "%g %g %g %g", po[0], po[1], po[2], po[3]);
    }
  }
};

}  // namespace

int Survey(int argc, char** argv) {
  if (argc < 1) return 2;
  Sink sink;
  Recording recording;
  if (!recording.Play(argv[0], &sink)) return 1;
  sink.EndPass();
  for (auto& [group, values] : sink.counts) {
    std::printf("== %s\n", group.c_str());
    for (auto& [text, count] : values) std::printf("%6u %s\n", count, text.c_str());
  }
  return 0;
}
