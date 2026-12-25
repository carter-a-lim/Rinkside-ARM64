// Precompiles the warmup shader set for iOS.
//
// iOS has no runtime shader conversion: Apple's Metal Shader Converter is a
// macOS-only library and dxilconv is not built for it. The metallibs are
// therefore produced here, on the Mac, through the same DXBC -> DXIL ->
// metallib chain the macOS backend runs, and written into a
// MetalPipelineStorage title directory that the iOS app opens read-only from
// its bundle (MetalPipelineStorage::OpenPrecompiled).
//
// Usage: rinkside_shader_precompile <shader-dir> <cache-root> [title-id]
//   shader-dir  the game's _compiled/shaders directory (the .fxo files the
//               warmup table's ranges point into)
//   cache-root  the store is written to <cache-root>/metal/<title-id>/
//
// The keys are the ones MetalPipelineCache::TranslateShader computes on the
// device: XXH3 of the translated DXBC bytes and the stage. The warmup records
// are walked in the same order the iOS replay walks them, so the pixel fetch
// pattern indices (and therefore the DXBC) match on both sides.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#import <Metal/Metal.h>

#include "xxhash.h"

#include <rex/logging/log_category.h>
#include <rex/string/text.h>
#include <rex/types.h>
#include <rex/xenos/state.h>

#include "gpu/xenos/pipeline/shader/dxbc_translator.h"
#include "rex/graphics/metal/dxbc_to_dxil_converter.h"
#include "rex/graphics/metal/metal_pipeline_storage.h"
#include "rex/graphics/metal/metal_settings.h"
#include "rex/graphics/metal/metal_shader.h"
#include "rex/graphics/metal/metal_shader_converter.h"

#include "rinkside_metal_warmup.h"

namespace xenos = rex::xenos;

namespace {

using rex::graphics::metal::DxbcToDxilConverter;
using rex::graphics::metal::MetalPipelineStorage;
using rex::graphics::metal::MetalPipelineStorageIdentity;
using rex::graphics::metal::MetalShader;
using rex::graphics::metal::MetalShaderConverter;
using rex::graphics::metal::MetalTranslatorConfig;

constexpr uint32_t kTitleId = 0x454109EC;
constexpr uint32_t kPipelineVersion = 0x20261027;
// Mirrors kDxbcLibrarySeed in metal_pipeline_cache.mm.
constexpr uint64_t kDxbcLibrarySeed = 0x4D53434458424301ull;

// Mirrors MetalPipelineCache::StoredPipelineDescription / PipelineStoredDescription
// (private in metal_pipeline_cache.h). The warmup table's Pipeline is the same
// packed record with the description hash first; Append's static_assert pins
// the size.
#pragma pack(push, 1)
struct StoredPipelineDescription {
  uint64_t vertex_shader_hash;
  uint64_t vertex_shader_modification;
  uint64_t pixel_shader_hash;
  uint64_t pixel_shader_modification;
  uint64_t color_formats[xenos::kMaxColorRenderTargets];
  uint64_t depth_format;
  uint32_t sample_count;
  uint32_t blend_controls[xenos::kMaxColorRenderTargets];
  uint32_t color_write_mask;
  MetalShader::FetchPattern pixel_fetch_pattern;
};
struct PipelineStoredDescription {
  uint64_t description_hash;
  StoredPipelineDescription description;
};
#pragma pack(pop)
static_assert(sizeof(PipelineStoredDescription) == sizeof(rinkside::warmup::Pipeline),
              "warmup Pipeline layout");

uint64_t MetallibKey(const MetalShader::MetalTranslation& translation) {
  const std::vector<uint8_t>& dxbc = translation.GetTranslatedBinary();
  return XXH3_64bits_withSeed(
      dxbc.data(), dxbc.size(),
      kDxbcLibrarySeed ^ uint64_t(translation.GetShader().GetType()));
}

// XenosSettings' constructor is protected (the graphics driver derives from
// it); the translator only reads the settings, so a local subclass is enough.
struct ToolXenosSettings : rex::gpu::XenosSettings {
  ToolXenosSettings() : XenosSettings() {}
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <shader-dir> <cache-root> [title-id]\n", argv[0]);
    return 2;
  }
  const std::filesystem::path shader_dir = argv[1];
  const std::filesystem::path cache_root = argv[2];
  const uint32_t title_id =
      argc > 3 ? uint32_t(std::strtoul(argv[3], nullptr, 16)) : kTitleId;

  // The warmup table reads the shader programs from RINKSIDE_METAL_SHADER_DIR.
  setenv("RINKSIDE_METAL_SHADER_DIR", shader_dir.string().c_str(), 1);
  setenv("RINKSIDE_METAL_WARMUP", "1", 1);
  // The iOS runtime forces MetalDeferredKillEnabled() off (the deferred kill is
  // a non-Apple-GPU path). Pin the same schema bit here so the manifest's
  // translator_schema matches what the device computes, whatever GPU this Mac
  // has: a paravirtualised runner GPU does not report Apple7 and would
  // otherwise write deferred_kill=1 and the device would reject the store.
  setenv("XE_METAL_DEFERRED_KILL", "0", 1);

  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      std::fprintf(stderr, "precompile: no Metal device\n");
      return 1;
    }

    // 1. The warmup pipeline records and the shaders they need.
    std::vector<PipelineStoredDescription> records;
    std::unordered_map<uint64_t, MetalShader*> shaders;
    auto load = [&](uint32_t stage, const uint32_t* words, uint32_t count) {
      const uint64_t hash = XXH3_64bits(words, size_t(count) * sizeof(uint32_t));
      if (shaders.find(hash) != shaders.end()) {
        return;
      }
      auto* shader = new MetalShader(static_cast<xenos::ShaderType>(stage), hash, words, count);
      shaders.emplace(hash, shader);
    };
    rinkside::warmup::Append(title_id, kPipelineVersion, records, shaders, load);
    std::printf("precompile: warmup %zu pipelines, %zu shaders\n", records.size(),
                shaders.size());
    if (records.empty()) {
      std::fprintf(stderr,
                   "precompile: the warmup table produced no pipelines (wrong shader dir?)\n");
      return 1;
    }

    // 2. The store the iOS app will open read-only. It holds the whole warmup
    //    set, not one session's cache, so lift the per-title admission ceiling.
    if (auto cap = rex::graphics::metal::GetMetalSettings()
                       .metal_pipeline_cache_title_cap_mib.Set(1024u);
        !cap) {
      std::fprintf(stderr, "precompile: cannot raise the title cap: %s\n",
                   cap.error().message.c_str());
      return 1;
    }
    MetalPipelineStorage storage;
    const MetalPipelineStorageIdentity identity =
        rex::graphics::metal::ComputeMetalPipelineStorageIdentity((__bridge void*)device, 1, 1);
    if (!storage.Open(cache_root, title_id, identity)) {
      std::fprintf(stderr, "precompile: cannot open the store under %s\n",
                   cache_root.string().c_str());
      return 1;
    }

    // 3. The same translator and converters the macOS backend builds.
    ToolXenosSettings xenos_settings;
    rex::gpu::DXBCShaderTranslator translator(
        xenos_settings, rex::gpu::DXBCOptions{},
        rex::gpu::GraphicsProvider::GPUVendorID::kApple,
        MetalTranslatorConfig::kBindlessResourcesUsed,
        MetalTranslatorConfig::kEdramRovUsed,
        MetalTranslatorConfig::GammaRenderTargetAsUnorm8(),
        /*msaa_2x_supported=*/true, 1, 1);
    DxbcToDxilConverter dxc;
    std::string error;
    if (!dxc.Initialize(&error)) {
      std::fprintf(stderr, "precompile: dxilconv init failed: %s\n", error.c_str());
      return 1;
    }
    MetalShaderConverter msc;
    if (!msc.Initialize(MetalTranslatorConfig::kMscBindlessResourcesUsed, &error)) {
      std::fprintf(stderr, "precompile: Metal Shader Converter init failed: %s\n",
                   error.c_str());
      return 1;
    }

    // 4. Translate every shader translation the warmup pipelines reference.
    //    Records are walked in order so FindOrAddFetchPattern assigns the same
    //    pattern indices the iOS replay will.
    size_t translated = 0, stored = 0, failed = 0;
    rex::string::StringBuffer ucode_disasm;
    auto translate = [&](MetalShader::MetalTranslation* translation) {
      if (translation->IsTranslated()) {
        return true;
      }
      MetalShader& shader = static_cast<MetalShader&>(translation->GetShader());
      if (!shader.IsUcodeAnalyzed()) {
        shader.AnalyzeUcode(ucode_disasm, std::string());
      }
      if (!translator.TranslateAnalyzedShader(*translation)) {
        std::fprintf(stderr, "precompile: DXBC translation failed for shader %016llX\n",
                     (unsigned long long)shader.GetUcodeDataHash());
        return false;
      }
      ++translated;
      const std::vector<uint8_t>& dxbc = translation->GetTranslatedBinary();
      std::vector<uint8_t> dxil;
      if (!dxc.Convert(dxbc, dxil, &error)) {
        std::fprintf(stderr, "precompile: DXBC->DXIL failed for shader %016llX: %s\n",
                     (unsigned long long)shader.GetUcodeDataHash(), error.c_str());
        return false;
      }
      const MetalShaderConverter::Stage stage =
          shader.GetType() == xenos::ShaderType::kVertex
              ? MetalShaderConverter::Stage::kVertex
              : MetalShaderConverter::Stage::kFragment;
      std::vector<uint8_t> metallib;
      if (!msc.Convert(stage, dxil, metallib, &error)) {
        std::fprintf(stderr, "precompile: DXIL->metallib failed for shader %016llX: %s\n",
                     (unsigned long long)shader.GetUcodeDataHash(), error.c_str());
        return false;
      }
      // Load it on this Mac before publishing it: a blob the device rejects
      // must never reach the store.
      if (!translation->CreateMetalFunction((__bridge void*)device, metallib)) {
        std::fprintf(stderr, "precompile: MTLFunction creation failed for shader %016llX\n",
                     (unsigned long long)shader.GetUcodeDataHash());
        return false;
      }
      if (!storage.StoreMetallib(MetallibKey(*translation), metallib)) {
        std::fprintf(stderr, "precompile: storing metallib for shader %016llX failed\n",
                     (unsigned long long)shader.GetUcodeDataHash());
        return false;
      }
      ++stored;
      return true;
    };

    for (const PipelineStoredDescription& record : records) {
      const StoredPipelineDescription& description = record.description;
      auto vertex_it = shaders.find(description.vertex_shader_hash);
      if (vertex_it == shaders.end()) {
        ++failed;
        continue;
      }
      auto* vertex = static_cast<MetalShader::MetalTranslation*>(
          vertex_it->second->GetOrCreateTranslation(description.vertex_shader_modification));
      if (!translate(vertex)) {
        ++failed;
      }
      if (!description.pixel_shader_hash) {
        continue;
      }
      auto pixel_it = shaders.find(description.pixel_shader_hash);
      if (pixel_it == shaders.end()) {
        ++failed;
        continue;
      }
      MetalShader* pixel_shader = pixel_it->second;
      rex::gpu::DXBCShaderTranslator::Modification modification(
          description.pixel_shader_modification);
      if (description.pixel_fetch_pattern.fetch_mask) {
        modification.pixel.fetch_plain_pattern =
            pixel_shader->FindOrAddFetchPattern(description.pixel_fetch_pattern);
      }
      auto* pixel = static_cast<MetalShader::MetalTranslation*>(
          pixel_shader->GetOrCreateTranslation(modification.value));
      if (!translate(pixel)) {
        ++failed;
      }
    }

    std::printf("precompile: %zu translations, %zu metallibs stored, %zu failed\n", translated,
                stored, failed);
    for (auto& entry : shaders) {
      delete entry.second;
    }
    return failed == 0 && stored > 0 ? 0 : 1;
  }
}
