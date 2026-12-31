#include "translate.h"

#include <glslang/Include/glslang_c_interface.h>
#include <glslang/Public/resource_limits_c.h>
#include <spirv_msl.hpp>
#include <memory>
#include <stdexcept>

namespace nhl::direct::metal4 {
namespace {
// The existing Direct converter emits GLSL. Only the shader compiler uses
// SPIR-V. There is no Vulkan device, command queue or runtime here.
std::vector<uint32_t> Compile(const char* source, bool vertex) {
  static const bool initialized = glslang_initialize_process();
  if (!initialized) throw std::runtime_error("glslang initialization failed");
  glslang_input_t in{};
  in.language = GLSLANG_SOURCE_GLSL;
  in.stage = vertex ? GLSLANG_STAGE_VERTEX : GLSLANG_STAGE_FRAGMENT;
  in.client = GLSLANG_CLIENT_VULKAN;
  in.client_version = GLSLANG_TARGET_VULKAN_1_3;
  in.target_language = GLSLANG_TARGET_SPV;
  in.target_language_version = GLSLANG_TARGET_SPV_1_6;
  in.code = source;
  in.default_version = 460;
  in.default_profile = GLSLANG_NO_PROFILE;
  in.messages = glslang_messages_t(GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT);
  in.resource = glslang_default_resource();
  std::unique_ptr<glslang_shader_t, decltype(&glslang_shader_delete)> shader(glslang_shader_create(&in), glslang_shader_delete);
  if (!shader) throw std::runtime_error("glslang shader allocation failed");
  if (!glslang_shader_preprocess(shader.get(), &in) || !glslang_shader_parse(shader.get(), &in))
    throw std::runtime_error(glslang_shader_get_info_log(shader.get()));
  std::unique_ptr<glslang_program_t, decltype(&glslang_program_delete)> program(glslang_program_create(), glslang_program_delete);
  if (!program) throw std::runtime_error("glslang program allocation failed");
  glslang_program_add_shader(program.get(), shader.get());
  if (!glslang_program_link(program.get(), in.messages)) throw std::runtime_error(glslang_program_get_info_log(program.get()));
  glslang_program_SPIRV_generate(program.get(), in.stage);
  std::vector<uint32_t> words(glslang_program_SPIRV_get_size(program.get()));
  if (words.empty()) throw std::runtime_error("glslang emitted no code");
  glslang_program_SPIRV_get(program.get(), words.data());
  return words;
}
}  // namespace

Program Translate(const ShaderCode& code, ConvertOptions options) {
  options.per_draw_textures = true;
  Program result;
  result.layout = ConvertShader(code, options);
  if (!result.layout.error.empty()) throw std::runtime_error(result.layout.error);
  const bool vertex = code.stage == ShaderStage::kVertex;
  spirv_cross::CompilerMSL cross(Compile(result.layout.glsl.c_str(), vertex));
  auto msl = cross.get_msl_options();
  msl.set_msl_version(4, 0);
  msl.enable_decoration_binding = true;
  // Depth-equal lighting draws must reproduce the first pass's vertex positions.
  msl.invariant_float_math = vertex;
  cross.set_msl_options(msl);
  auto common = cross.get_common_options();
  common.vertex.flip_vert_y = true;
  cross.set_common_options(common);
  cross.rename_entry_point("main", "direct_main", vertex ? spv::ExecutionModelVertex : spv::ExecutionModelFragment);
  result.msl = cross.compile();
  if (vertex && result.msl.find("invariant") == std::string::npos)
    throw std::runtime_error("Metal vertex position lost its invariant qualifier");
  return result;
}
}  // namespace nhl::direct::metal4
