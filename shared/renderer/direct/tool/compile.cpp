#include "compile.h"

#include <shaderc/shaderc.h>
#include <spirv-tools/libspirv.h>

std::vector<uint32_t> CompileGlsl(const std::string& glsl, GlslStage stage, std::string& error) {
  const shaderc_shader_kind kind = stage == GlslStage::kVertex  ? shaderc_glsl_vertex_shader
                                   : stage == GlslStage::kPixel ? shaderc_glsl_fragment_shader
                                                                : shaderc_glsl_compute_shader;
  shaderc_compiler_t compiler = shaderc_compiler_initialize();
  shaderc_compile_options_t options = shaderc_compile_options_initialize();
  shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
  shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
  shaderc_compilation_result_t result =
      shaderc_compile_into_spv(compiler, glsl.data(), glsl.size(), kind, "shader", "main", options);
  std::vector<uint32_t> spirv;
  if (shaderc_result_get_compilation_status(result) == shaderc_compilation_status_success) {
    const auto* words = reinterpret_cast<const uint32_t*>(shaderc_result_get_bytes(result));
    spirv.assign(words, words + shaderc_result_get_length(result) / 4);
  } else {
    error = shaderc_result_get_error_message(result);
  }
  shaderc_result_release(result);
  shaderc_compile_options_release(options);
  shaderc_compiler_release(compiler);
  if (spirv.empty()) return spirv;

  spv_context context = spvContextCreate(SPV_ENV_VULKAN_1_3);
  spv_const_binary_t binary{spirv.data(), spirv.size()};
  spv_diagnostic diagnostic = nullptr;
  if (spvValidate(context, &binary, &diagnostic) != SPV_SUCCESS) {
    error = std::string("spirv-val: ") + (diagnostic ? diagnostic->error : "failed");
    spirv.clear();
  }
  spvDiagnosticDestroy(diagnostic);
  spvContextDestroy(context);
  return spirv;
}
