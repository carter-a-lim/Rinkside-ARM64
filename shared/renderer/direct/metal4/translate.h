#pragma once
#include "shader_converter.h"

namespace nhl::direct::metal4 {
// Retain the parameter layout with the source for use by the draw encoder.
struct Program {
  ConvertedShader layout;
  std::string msl;
};
Program Translate(const ShaderCode& code, ConvertOptions options);
}  // namespace nhl::direct::metal4
