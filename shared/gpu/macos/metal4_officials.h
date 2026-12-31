// The Direct decoder bypasses MetalCommandProcessor::IssueDraw. Feed its
// indexed draws to the same crew logic, preserving the reader's own shaders.
#pragma once
#include "metal_officials_common.h"
#include "metal4/live.h"
#include <rex/xenos/texture.h>
#include "xxhash.h"

namespace rex::gpu::metal {

class Metal4Officials final : public nhl::direct::CommandReader::Sink {
  using Reader = nhl::direct::CommandReader;
  using DrawCommand = nhl::direct::DrawCommand;
  using Code = nhl::direct::ShaderCode;
  using Live = nhl::direct::metal4::Live;
  struct Officials;
  struct IndexBuffer {
    DrawCommand draw;
    uint32_t count;
  };
  struct Shader {
    const Code* code;
    uint64_t hash;
    uint64_t GetUcodeDataHash() const { return hash; }
  };

  Live& live_;
  rex::xenos::RegisterFile* register_file_;
  const Reader* state_ = nullptr;
  std::unique_ptr<Officials> officials_;
  bool enabled_ = false;
  uint64_t swap_count_ = ~0ull, draw_count_ = 0;
  Shader *active_vertex_shader_ = nullptr, *active_pixel_shader_ = nullptr;
  std::unordered_map<const Code*, Shader> shaders_;

  // Direct's shader cache has stable addresses but a different hash. Compute
  // the SDK mesh ID once per vertex shader from the original big-endian words.
  Shader* Bind(const Code* code) {
    auto [it, added] = shaders_.try_emplace(code, Shader{code, 0});
    if (added && code->stage == nhl::direct::ShaderStage::kVertex) {
      auto words = code->words;
      for (auto& word : words) word = std::byteswap(word);
      it->second.hash = XXH3_64bits(words.data(), words.size() * sizeof(uint32_t));
    }
    return &it->second;
  }
  void WriteRegister(uint32_t index, uint32_t value) { (*register_file_)[index] = value; }
  void IssueDrawDirect(rex::xenos::PrimitiveType, unsigned, IndexBuffer* indices, bool) {
    live_.DrawWithShaders(*state_, indices->draw, active_vertex_shader_->code, active_pixel_shader_->code);
  }

 public:
  Metal4Officials(Live& renderer, rex::xenos::RegisterFile* registers);
  void Swap(uint32_t a, uint32_t w, uint32_t h) override { live_.Swap(a, w, h); }
  void Draw(const Reader& reader, const DrawCommand& draw) override;
};
}  // namespace rex::gpu::metal

#define NHL_METAL_OFFICIALS
#define NHL_METAL4_OFFICIALS
#include "../../renderer/core/officials_vk.inl"
#undef NHL_METAL4_OFFICIALS
#undef NHL_METAL_OFFICIALS

namespace rex::gpu::metal {
inline Metal4Officials::Metal4Officials(Live& renderer, rex::xenos::RegisterFile* registers)
    : live_(renderer), register_file_(registers) {}

inline void Metal4Officials::Draw(const Reader& reader, const DrawCommand& draw) {
  if (swap_count_ != live_.counts.frames) {
    swap_count_ = live_.counts.frames;
    const auto* host = officials_host.load(std::memory_order_acquire);
    const bool show = host && host->enabled();
    if (enabled_ != show) {
      enabled_ = show;
      if (!enabled_ && officials_) officials_->clear();
      REXLOG_INFO("[metal-officials] enabled={}", enabled_);
    }
  }
  if (draw.index_count == 6) {
    const int puck = ShadowPuckValue();
    const auto* vs = reader.shader(nhl::direct::ShaderStage::kVertex);
    if (puck != 1 && vs && Bind(vs)->hash == nhl::puck_shadow::kVertex) {
      nhl::puck_shadow::Tint(puck, *register_file_,
          [&](uint32_t i, uint32_t v) { WriteRegister(i, v); },
          [&] { live_.Draw(reader, draw); return true; });
      return;
    }
  }
  if (enabled_ && draw.indexed && draw.index_count >= 6 &&
      (officials_ || (draw.index_count > 1000 && register_file_->GetTextureFetch(16).size_2d.height == 159))) {
    const auto* vs = reader.shader(nhl::direct::ShaderStage::kVertex);
    const auto* ps = reader.shader(nhl::direct::ShaderStage::kPixel);
    if (vs && ps) {
      if (!officials_) {
        officials_ = std::make_unique<Officials>();
        officials_->memory = officials_host.load(std::memory_order_acquire)->memory;
      }
      state_ = &reader;
      active_vertex_shader_ = Bind(vs);
      active_pixel_shader_ = Bind(ps);
      draw_count_ = live_.counts.draws;
      IndexBuffer indices{draw, draw.index_count};
      if (officials_->handle(*this, static_cast<rex::xenos::PrimitiveType>(draw.primitive), draw.index_count,
                            &indices, false)) return;
    }
  }
  live_.Draw(reader, draw);
}
}  // namespace rex::gpu::metal
