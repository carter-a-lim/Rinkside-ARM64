#include "shader_converter.h"

#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>

namespace nhl::direct {
namespace {

// Names of the constant-index sample helpers per texture kind (2D, 3D, cube).
constexpr const char* kSampleHelpers[3] = {"T2", "T3", "TC"};

uint32_t Bits(uint32_t value, uint32_t first, uint32_t count) { return (value >> first) & ((1u << count) - 1); }
int32_t SignedBits(uint32_t value, uint32_t first, uint32_t count) {
  return int32_t(value << (32 - first - count)) >> (32 - count);
}

std::string Format(const char* format, ...) {
  char text[512];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  return text;
}

// "xz" for mask 0101.
std::string Mask(uint32_t mask) {
  std::string text;
  for (int i = 0; i < 4; ++i)
    if (mask >> i & 1) text += "xyzw"[i];
  return text;
}

// Control flow instruction: 48 bits, two packed in three dwords.
struct Flow {
  uint32_t low, high;
  uint32_t opcode() const { return Bits(high, 12, 4); }
  bool relative() const { return Bits(high, 11, 1) == 0; }
  bool condition() const { return Bits(high, 10, 1); }
  uint32_t exec_address() const { return Bits(low, 0, 12); }
  uint32_t exec_count() const { return Bits(low, 12, 3); }
  uint32_t exec_sequence() const { return Bits(low, 16, 12); }
  uint32_t exec_bool() const { return Bits(high, 2, 8); }
  uint32_t jump_address() const { return Bits(low, 0, 13); }
  uint32_t loop_constant() const { return Bits(low, 16, 5); }
  bool loop_breaks_on_predicate() const { return Bits(low, 21, 1); }
  bool loop_repeats() const { return Bits(low, 13, 1); }
  bool jump_always() const { return Bits(low, 13, 1); }
  bool jump_on_predicate() const { return Bits(low, 14, 1); }
};

enum FlowOpcode : uint32_t {
  kNop, kExec, kExecEnd, kExecBool, kExecBoolEnd, kExecPredicate, kExecPredicateEnd, kLoopStart, kLoopEnd, kCall,
  kReturn, kJump, kAllocate, kExecBoolClean, kExecBoolCleanEnd, kFetchDone,
};

bool IsExec(uint32_t opcode) { return (opcode >= kExec && opcode <= kExecPredicateEnd) || opcode == kExecBoolClean || opcode == kExecBoolCleanEnd; }
bool EndsShader(uint32_t opcode) {
  return opcode == kExecEnd || opcode == kExecBoolEnd || opcode == kExecPredicateEnd || opcode == kExecBoolCleanEnd;
}

constexpr char kHelpers[] = R"(
vec4 M(vec4 a, vec4 b) { precise vec4 p = a * b; return mix(p, vec4(0), equal(min(abs(a), abs(b)), vec4(0))); }
float M(float a, float b) { precise float p = a * b; return min(abs(a), abs(b)) == 0.0 ? 0.0 : p; }
vec4 Mx(vec4 a, vec4 b) { return mix(b, a, greaterThanEqual(a, b)); }
vec4 Mn(vec4 a, vec4 b) { return mix(b, a, lessThan(a, b)); }
float D4(vec4 a, vec4 b) { vec4 p = M(a, b); precise float d = p.x + p.y + p.z + p.w; return d; }
float D3(vec4 a, vec4 b) { vec4 p = M(a, b); precise float d = p.x + p.y + p.z; return d; }
float D2(vec4 a, vec4 b) { vec4 p = M(a, b); precise float d = p.x + p.y; return d; }
float M4(vec4 a) { float m = a.z >= a.w ? a.z : a.w; m = a.y >= m ? a.y : m; return a.x >= m ? a.x : m; }
vec4 Sat(vec4 a) { return min(max(a, vec4(0)), vec4(1)); }
float Sat(float a) { return min(max(a, 0.0), 1.0); }
const float kMax = 3.402823466e38;
float Top(float a) { return isinf(a) ? (a < 0.0 ? -kMax : kMax) : a; }
float Low(float a) { return isinf(a) ? 0.0 : a; }
float Lit(float a, float b, float p) { return p == -kMax || isinf(p) || isnan(p) || isinf(b) || isnan(b) || b <= 0.0 ? -kMax : M(a, p); }
int Address(float a) { return int(clamp(a, -256.0, 255.0)); }
vec4 Cube(vec4 a) {
  float z = a.x, x = a.z, y = a.w;
  if (abs(z) >= abs(x) && abs(z) >= abs(y)) return vec4(-y, z < 0.0 ? -x : x, 2.0 * z, z < 0.0 ? 5.0 : 4.0);
  if (abs(y) >= abs(x)) return vec4(y < 0.0 ? -z : z, x, 2.0 * y, y < 0.0 ? 3.0 : 2.0);
  return vec4(-y, x < 0.0 ? z : -z, 2.0 * x, x < 0.0 ? 1.0 : 0.0);
}
)";

constexpr char kVertexHelpers[] = R"(
uint Word(uint address, uvec4 fetch) {
  if (address < fetch.x || address >= fetch.y) return 0u;
  // A fetch range can run past the end of the 512 MiB of guest memory; the single buffer returned 0 there.
  if (address >= (4u << 25)) return 0u;
  uint v = memory_slices[address >> 25].memory[address & ((1u << 25) - 1u)];
  if (fetch.z == 2u) return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
  if (fetch.z == 1u) return ((v << 8) & 0xFF00FF00u) | ((v >> 8) & 0x00FF00FFu);
  if (fetch.z == 3u) return (v >> 16) | (v << 16);
  return v;
}
float Half(uint v) {
  if ((v & 0x7C00u) != 0x7C00u) return unpackHalf2x16(v & 0xFFFFu).x;
  float m = 65536.0 * (1.0 + float(v & 0x3FFu) / 1024.0);
  return (v & 0x8000u) != 0u ? -m : m;
}
)";

constexpr char kTextureHelpers[] = R"(
float Linear(float g) {
  float v = Sat(g) * 255.0, s = 1.0;
  if (v >= 192.0) { v = v * 8.0 - 1024.0; s = 8.0; }
  else if (v >= 96.0) { v = v * 4.0 - 256.0; s = 4.0; }
  else if (v >= 64.0) { v = v * 2.0 - 64.0; s = 2.0; }
  return (v + trunc(v * s / 1024.0)) / 1023.0;
}
float Bias(vec4 info) { return float(bitfieldExtract(floatBitsToInt(info.w), 22, 10)) / 32.0; }
vec4 Texel(vec4 v, vec4 info) {
  uint signs = floatBitsToUint(info.w) & 0xFFu;
  if (signs != 0u) {
    for (int i = 0; i < 4; ++i) {
      uint s = (signs >> (2 * i)) & 3u;
      if (s == 2u) v[i] = v[i] * 2.0 - 1.0;
      else if (s == 3u) v[i] = Linear(v[i]);
    }
  }
  return v * info.z;
}
vec3 Direction(vec3 c) {
  float s = c.x * 2.0 - 3.0, t = c.y * 2.0 - 3.0;
  int face = int(c.z);
  if (face == 0) return vec3(1.0, -t, -s);
  if (face == 1) return vec3(-1.0, -t, s);
  if (face == 2) return vec3(s, 1.0, t);
  if (face == 3) return vec3(s, -1.0, -t);
  if (face == 4) return vec3(s, -t, 1.0);
  return vec3(-s, -t, -1.0);
}
)";

class Converter {
 public:
  Converter(const ShaderCode& code, const ConvertOptions& options)
      : words_(code.words), options_(options), vertex_(code.stage == ShaderStage::kVertex) {}

  ConvertedShader Run() {
    if (!ReadFlow()) return std::move(out_);
    Survey();
    if (!out_.error.empty()) return std::move(out_);
    out_.has_jumps ? EmitWithJumps() : EmitStructured();
    if (out_.error.empty()) Assemble();
    return std::move(out_);
  }

 private:
  void Fail(const std::string& what) {
    if (out_.error.empty()) out_.error = what;
  }
  void Line(const std::string& text) { body_.append(indent_ * 2, ' ').append(text).append("\n"); }

  bool ReadFlow() {
    // The program's instructions start after the control flow, so the first one used ends the list.
    uint32_t end = uint32_t(words_.size() / 3) * 2;
    for (uint32_t i = 0; i < end; ++i) {
      const uint32_t* pair = &words_[size_t(i / 2) * 3];
      Flow flow = i & 1 ? Flow{pair[1] >> 16 | pair[2] << 16, pair[2] >> 16} : Flow{pair[0], pair[1] & 0xFFFF};
      if (IsExec(flow.opcode())) {
        if (flow.exec_count()) end = std::min(end, flow.exec_address() * 2);
        if ((size_t(flow.exec_address()) + flow.exec_count()) * 3 > words_.size()) return Fail("code outside the program"), false;
        if (flow.exec_count() > 6) return Fail("too many instructions in one exec"), false;
      }
      flow_.push_back(flow);
    }
    // Padding after the last end.
    size_t last = flow_.size();
    while (last && flow_[last - 1].opcode() == kNop) --last;
    flow_.resize(last);
    if (flow_.empty()) Fail("empty program");
    return !flow_.empty();
  }

  const uint32_t* Instruction(uint32_t address) const { return &words_[size_t(address) * 3]; }

  template <typename F>
  void ForEachInstruction(F&& f) const {
    for (const Flow& flow : flow_) {
      if (!IsExec(flow.opcode())) continue;
      for (uint32_t i = 0; i < flow.exec_count(); ++i)
        f(Instruction(flow.exec_address() + i), bool(flow.exec_sequence() >> (2 * i) & 1));
    }
  }

  static bool ScalarUsesConstantAndRegister(uint32_t opcode) { return opcode >= 42 && opcode <= 47; }
  static bool ScalarUsesOperand(uint32_t opcode) { return opcode != 33 && opcode != 50; }
  static uint32_t VectorOperands(uint32_t opcode) {
    if (opcode >= 11 && opcode <= 14) return 3;
    if (opcode == 17) return 3;
    if ((opcode >= 8 && opcode <= 10) || opcode == 18 || opcode == 19) return 1;
    return 2;
  }
  // The operation does more than write its result.
  static bool VectorHasEffect(uint32_t opcode) { return (opcode >= 20 && opcode <= 27) || opcode == 29; }

  static bool OperandIsRegister(const uint32_t* w, uint32_t i) { return w[2] >> (32 - i) & 1; }
  static uint32_t OperandIndex(const uint32_t* w, uint32_t i) { return Bits(w[2], 24 - 8 * i, 8); }
  static uint32_t OperandSwizzle(const uint32_t* w, uint32_t i) { return Bits(w[1], 24 - 8 * i, 8); }
  static bool OperandNegated(const uint32_t* w, uint32_t i) { return w[1] >> (27 - i) & 1; }
  static bool OperandRelative(const uint32_t* w, uint32_t i) {
    bool earlier_constant = false;
    for (uint32_t j = 1; j < i; ++j) earlier_constant |= !OperandIsRegister(w, j);
    return w[1] >> (earlier_constant ? 30 : 31) & 1;
  }

  static uint32_t VectorMask(const uint32_t* w) {
    const uint32_t v = Bits(w[0], 16, 4), s = Bits(w[0], 20, 4);
    return Bits(w[0], 15, 1) ? v & ~s : v;
  }
  static uint32_t ScalarMask(const uint32_t* w) {
    const uint32_t v = Bits(w[0], 16, 4), s = Bits(w[0], 20, 4);
    return Bits(w[0], 15, 1) ? s & ~v : s;
  }
  static bool VectorRuns(const uint32_t* w) { return VectorMask(w) || VectorHasEffect(Bits(w[2], 24, 5)); }

  // First pass: which registers, constants and textures the program uses.
  void Survey() {
    std::set<uint16_t> constants;
    std::set<uint8_t> fetches, loops;
    uint32_t top = 0;
    auto use = [&](uint32_t index) { top = std::max(top, index + 1); };
    for (const Flow& flow : flow_) {
      const uint32_t opcode = flow.opcode();
      if (opcode == kJump || opcode == kCall || opcode == kReturn) out_.has_jumps = true;
      if (opcode == kCall) Fail("subroutine call");
      if (opcode == kExecBool || opcode == kExecBoolEnd || opcode == kExecBoolClean || opcode == kExecBoolCleanEnd ||
          (opcode == kJump && !flow.jump_always() && !flow.jump_on_predicate()))
        out_.uses_bools = true;
      if (opcode == kLoopStart) {
        loops.insert(uint8_t(flow.loop_constant()));
        if (flow.loop_repeats()) Fail("loop that keeps its counter");
      }
      if (opcode == kAllocate && Bits(flow.high, 9, 2) == 3) Fail("memory export");
    }
    ForEachInstruction([&](const uint32_t* w, bool fetch) {
      if (fetch) {
        if (Bits(w[0], 11, 1) || Bits(w[0], 18, 1)) array_ = true;
        use(Bits(w[0], 12, 6));
        const uint32_t opcode = Bits(w[0], 0, 5);
        if (opcode == 0) {
          if (!Bits(w[1], 30, 1)) {
            use(Bits(w[0], 5, 6));
            fetches.insert(uint8_t(Bits(w[0], 20, 5) * 3 + Bits(w[0], 25, 2)));
          }
        } else {
          use(Bits(w[0], 5, 6));
        }
        return;
      }
      const uint32_t vector = Bits(w[2], 24, 5), scalar = Bits(w[0], 26, 6);
      const uint32_t operands = VectorRuns(w) ? VectorOperands(vector) : 0;
      for (uint32_t i = 1; i <= 3; ++i) {
        const bool used = i <= operands || (i == 3 && ScalarUsesOperand(scalar));
        if (!used) continue;
        const uint32_t index = OperandIndex(w, i);
        const bool constant = !OperandIsRegister(w, i) || (i == 3 && ScalarUsesConstantAndRegister(scalar));
        if (!constant) {
          use(index & 63);
          if (index & 64) array_ = true;
        } else if (OperandRelative(w, i)) {
          out_.all_constants = true;
        } else {
          constants.insert(uint16_t(index));
        }
      }
      if (ScalarUsesConstantAndRegister(scalar)) use(ConstantOpRegister(w));
      if (Bits(w[0], 15, 1)) {
        SurveyExport(Bits(w[0], 0, 6));
      } else {
        if (VectorMask(w)) use(Bits(w[0], 0, 6));
        if (ScalarMask(w)) use(Bits(w[0], 8, 6));
        if ((VectorMask(w) && Bits(w[0], 6, 1)) || (ScalarMask(w) && Bits(w[0], 14, 1))) array_ = true;
      }
      out_.can_discard |= !vertex_ && ((VectorRuns(w) && vector >= 24 && vector <= 27) || (scalar >= 35 && scalar <= 39));
    });
    if (!vertex_) {
      if (options_.pixel_position_register >= 0) use(uint32_t(options_.pixel_position_register));
      out_.inputs = (1u << std::min(top, 16u)) - 1;
    }
    out_.register_count = array_ ? 64 : std::max(top, 1u);
    if (out_.all_constants) {
      for (uint16_t i = 0; i < 256; ++i) out_.constants.push_back(i);
    } else {
      out_.constants.assign(constants.begin(), constants.end());
    }
    out_.vertex_fetches.assign(fetches.begin(), fetches.end());
    out_.loops.assign(loops.begin(), loops.end());
  }

  void SurveyExport(uint32_t target) {
    if (vertex_) {
      if (target < 16) out_.outputs |= 1u << target;
      else if (target == 63) out_.writes_misc = true;
      else if (target != 62) Fail(Format("vertex export %u", target));
    } else {
      if (target < 4) out_.outputs |= 1u << target;
      else if (target == 61) out_.writes_depth = true;
      else Fail(Format("pixel export %u", target));
    }
  }

  static uint32_t ConstantOpRegister(const uint32_t* w) {
    return Bits(w[0], 26, 1) | (w[2] >> 29 & 1) << 1 | (OperandSwizzle(w, 3) & 0x3C);
  }

  std::string Register(uint32_t index, bool relative) const {
    if (relative) return Format("r[(%u + aL) & 63]", index);
    return Format(array_ ? "r[%u]" : "r%u", index);
  }

  std::string Constant(uint32_t index, bool relative, bool from_a0) const {
    if (relative) return Format("C(%u + %s)", index, from_a0 ? "a0" : "aL");
    const size_t slot = std::lower_bound(out_.constants.begin(), out_.constants.end(), index) - out_.constants.begin();
    return Format("p.c[%zu]", slot);
  }

  static std::string Component(uint32_t swizzle, uint32_t i) { return std::string(1, "xyzw"[((swizzle >> (2 * i)) + i) & 3]); }

  static std::string Signed(std::string text, bool absolute, bool negated) {
    if (absolute) text = "abs(" + text + ")";
    return negated ? "(-" + text + ")" : text;
  }

  // The whole operand before swizzling, and whether its absolute value is taken.
  std::string OperandSource(const uint32_t* w, uint32_t i, bool& absolute) const {
    const uint32_t index = OperandIndex(w, i);
    if (OperandIsRegister(w, i)) {
      absolute = index & 0x80;
      return Register(index & 63, index & 0x40);
    }
    absolute = Bits(w[0], 7, 1);
    return Constant(index, OperandRelative(w, i), Bits(w[1], 29, 1));
  }

  std::string VectorOperand(const uint32_t* w, uint32_t i) const {
    bool absolute;
    std::string text = OperandSource(w, i, absolute);
    if (const uint32_t swizzle = OperandSwizzle(w, i)) {
      text += ".";
      for (uint32_t c = 0; c < 4; ++c) text += Component(swizzle, c);
    }
    return Signed(text, absolute, OperandNegated(w, i));
  }

  void Alu(const uint32_t* w) {
    const uint32_t vector = Bits(w[2], 24, 5), scalar = Bits(w[0], 26, 6);
    const uint32_t vector_mask = VectorMask(w), scalar_mask = ScalarMask(w);
    const bool runs = VectorRuns(w);
    // Both operations read the registers before either writes them.
    if (runs) Vector(w, vector);
    Scalar(w, scalar);
    const char* v = Bits(w[0], 24, 1) ? "Sat(v)" : "v";
    const char* s = Bits(w[0], 25, 1) ? "Sat(s)" : "s";
    auto write = [&](const std::string& target, uint32_t mask, const std::string& value, bool is_vector) {
      if (!mask) return;
      const int n = std::popcount(mask);
      std::string right = value;
      if (is_vector) {
        if (mask != 15) right += "." + Mask(mask);
      } else if (n > 1) {
        right = Format("vec%d(", n) + value + ")";
      }
      Line(target + (mask == 15 ? "" : "." + Mask(mask)) + " = " + right + ";");
    };
    if (Bits(w[0], 15, 1)) {
      const uint32_t target_index = Bits(w[0], 0, 6);
      const std::string target = target_index == 62   ? "position"
                                 : target_index == 63 ? "misc"
                                 : target_index == 61 ? "depth"
                                                      : Format("o%u", target_index);
      const uint32_t raw_vector = Bits(w[0], 16, 4), raw_scalar = Bits(w[0], 20, 4);
      write(target, vector_mask, v, true);
      write(target, scalar_mask, s, false);
      // Asked for by both operations: 1. By neither, with the scalar's relative bit set: 0.
      write(target, raw_vector & raw_scalar, "1.0", false);
      if (Bits(w[0], 14, 1)) write(target, 15 & ~(raw_vector | raw_scalar), "0.0", false);
    } else {
      write(Register(Bits(w[0], 0, 6), Bits(w[0], 6, 1)), vector_mask, v, true);
      write(Register(Bits(w[0], 8, 6), Bits(w[0], 14, 1)), scalar_mask, s, false);
    }
  }

  void Discard(const std::string& condition) {
    if (!vertex_) Line(options_.test ? "if (" + condition + ") killed = 1.0;" : "if (" + condition + ") demote;");
  }

  void Vector(const uint32_t* w, uint32_t opcode) {
    const uint32_t count = VectorOperands(opcode);
    const std::string a = VectorOperand(w, 1);
    const std::string b = count >= 2 ? VectorOperand(w, 2) : "";
    const std::string c = count >= 3 ? VectorOperand(w, 3) : "";
    auto set = [&](const std::string& value) { Line("v = " + value + ";"); };
    auto compare = [&](const char* name) { set(std::string("vec4(") + name + "(" + a + ", " + b + "))"); };
    auto select = [&](const char* name) { set("mix(" + c + ", " + b + ", " + name + "(" + a + ", vec4(0)))"); };
    auto push = [&](const char* op) {
      Line("va = " + a + "; vb = " + b + ";");
      Line(Format("p0 = va.w == 0.0 && vb.w %s 0.0;", op));
      Line(Format("v = vec4(va.x == 0.0 && vb.x %s 0.0 ? 0.0 : va.x + 1.0);", op));
    };
    auto kill = [&](const char* name) {
      Line(std::string("v = vec4(any(") + name + "(" + a + ", " + b + ")) ? 1.0 : 0.0);");
      Discard("v.x != 0.0");
    };
    switch (opcode) {
      case 0: set(a + " + " + b); break;
      case 1: set("M(" + a + ", " + b + ")"); break;
      case 2: set(a == b ? a : "Mx(" + a + ", " + b + ")"); break;  // max of itself is the console's move.
      case 3: set("Mn(" + a + ", " + b + ")"); break;
      case 4: compare("equal"); break;
      case 5: compare("greaterThan"); break;
      case 6: compare("greaterThanEqual"); break;
      case 7: compare("notEqual"); break;
      case 8: set("fract(" + a + ")"); break;
      case 9: set("trunc(" + a + ")"); break;
      case 10: set("floor(" + a + ")"); break;
      case 11: set("M(" + a + ", " + b + ") + " + c); break;
      case 12: select("equal"); break;
      case 13: select("greaterThanEqual"); break;
      case 14: select("greaterThan"); break;
      case 15: set("vec4(D4(" + a + ", " + b + "))"); break;
      case 16: set("vec4(D3(" + a + ", " + b + "))"); break;
      case 17: set("vec4(D2(" + a + ", " + b + ") + " + c + ".x)"); break;
      case 18: set("Cube(" + a + ")"); break;
      case 19: set("vec4(M4(" + a + "))"); break;
      case 20: push("=="); break;
      case 21: push("!="); break;
      case 22: push(">"); break;
      case 23: push(">="); break;
      case 24: kill("equal"); break;
      case 25: kill("greaterThan"); break;
      case 26: kill("greaterThanEqual"); break;
      case 27: kill("notEqual"); break;
      case 28:
        Line("va = " + a + "; vb = " + b + ";");
        set("vec4(1.0, M(va.y, vb.y), va.z, vb.w)");
        break;
      case 29:
        Line("va = " + a + ";");
        Line("a0 = Address(floor(va.w + 0.5));");
        set("Mx(va, " + b + ")");
        break;
      default: Fail(Format("vector operation %u", opcode));
    }
  }

  void Scalar(const uint32_t* w, uint32_t opcode) {
    if (opcode == 50) return;  // Keeps the previous result.
    std::string a, b;
    if (ScalarUsesConstantAndRegister(opcode)) {
      const bool absolute = Bits(w[0], 7, 1), negated = OperandNegated(w, 3);
      const uint32_t swizzle = OperandSwizzle(w, 3);
      a = Signed(Constant(OperandIndex(w, 3), OperandRelative(w, 3), Bits(w[1], 29, 1)) + "." + Component(swizzle, 3),
                 absolute, negated);
      b = Signed(Register(ConstantOpRegister(w), false) + "." + Component(swizzle, 0), absolute, negated);
    } else if (ScalarUsesOperand(opcode)) {
      bool absolute;
      const std::string source = OperandSource(w, 3, absolute);
      const uint32_t swizzle = OperandSwizzle(w, 3);
      a = Signed(source + "." + Component(swizzle, 3), absolute, OperandNegated(w, 3));
      b = Signed(source + "." + Component(swizzle, 0), absolute, OperandNegated(w, 3));
    }
    auto set = [&](const std::string& value) { Line("s = " + value + ";"); };
    auto test = [&](const char* op) { set(a + " " + op + " 0.0 ? 1.0 : 0.0"); };
    auto predicate = [&](const char* op) {
      Line("p0 = " + a + " " + op + " 0.0;");
      set("p0 ? 0.0 : 1.0");
    };
    auto kill = [&](const char* op) {
      set(a + " " + op + " ? 1.0 : 0.0");
      Discard("s != 0.0");
    };
    switch (opcode) {
      case 0: set(a + " + " + b); break;
      case 1: set(a + " + s"); break;
      case 2: set("M(" + a + ", " + b + ")"); break;
      case 3: set("M(" + a + ", s)"); break;
      case 4: set("Lit(" + a + ", " + b + ", s)"); break;
      case 5: set(a == b ? a : a + " >= " + b + " ? " + a + " : " + b); break;
      case 6: set(a + " < " + b + " ? " + a + " : " + b); break;
      case 7: test("=="); break;
      case 8: test(">"); break;
      case 9: test(">="); break;
      case 10: test("!="); break;
      case 11: set("fract(" + a + ")"); break;
      case 12: set("trunc(" + a + ")"); break;
      case 13: set("floor(" + a + ")"); break;
      case 14: set("exp2(" + a + ")"); break;
      case 15: set("log2(" + a + ")"); Line("if (isinf(s) && s < 0.0) s = -kMax;"); break;
      case 16: set("log2(" + a + ")"); break;
      case 17: set("Top(1.0 / " + a + ")"); break;
      case 18: set("Low(1.0 / " + a + ")"); break;
      case 19: set("1.0 / " + a); break;
      case 20: set("Top(inversesqrt(" + a + "))"); break;
      case 21: set("Low(inversesqrt(" + a + "))"); break;
      case 22: set("inversesqrt(" + a + ")"); break;
      case 23:
      case 24:
        Line("a0 = Address(floor(" + a + (opcode == 23 ? " + 0.5));" : "));"));
        set(a + " >= " + b + " ? " + a + " : " + b);
        break;
      case 25: set(a + " - " + b); break;
      case 26: set(a + " - s"); break;
      case 27: predicate("=="); break;
      case 28: predicate("!="); break;
      case 29: predicate(">"); break;
      case 30: predicate(">="); break;
      case 31: Line("s = " + a + ";"); Line("p0 = s == 1.0;"); set("p0 ? 0.0 : s == 0.0 ? 1.0 : s"); break;
      case 32: Line("s = " + a + " - 1.0;"); Line("p0 = s <= 0.0;"); set("p0 ? 0.0 : s"); break;
      case 33: Line("p0 = false;"); set("kMax"); break;
      case 34: Line("s = " + a + ";"); Line("p0 = s == 0.0;"); set("p0 ? 0.0 : s"); break;
      case 35: kill("== 0.0"); break;
      case 36: kill("> 0.0"); break;
      case 37: kill(">= 0.0"); break;
      case 38: kill("!= 0.0"); break;
      case 39: kill("== 1.0"); break;
      case 40: set("sqrt(" + a + ")"); break;
      case 42: case 43: set("M(" + a + ", " + b + ")"); break;
      case 44: case 45: set(a + " + " + b); break;
      case 46: case 47: set(a + " - " + b); break;
      case 48: set("sin(" + a + ")"); break;
      case 49: set("cos(" + a + ")"); break;
      default: Fail(Format("scalar operation %u", opcode));
    }
  }

  // Writes f to the target register as the fetch's own swizzle says.
  void StoreFetch(const uint32_t* w) {
    const uint32_t swizzle = Bits(w[1], 0, 12);
    std::string left, right;
    int n = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t s = swizzle >> (3 * i) & 7;
      if (s == 7) continue;
      if (s == 6) return Fail("fetch swizzle 6");
      left += "xyzw"[i];
      right += (n++ ? ", " : "") + (s < 4 ? std::string("f.") + "xyzw"[s] : std::string(s == 4 ? "0.0" : "1.0"));
    }
    if (!n) return;
    Line(Register(Bits(w[0], 12, 6), Bits(w[0], 18, 1)) + "." + left + " = " + (n > 1 ? Format("vec%d(", n) + right + ")" : right) + ";");
  }

  void VertexFetch(const uint32_t* w) {
    if (!vertex_) return Fail("vertex fetch in a pixel shader");
    if (!Bits(w[1], 30, 1)) {  // Otherwise it reads on at the previous fetch's address.
      const uint8_t constant = uint8_t(Bits(w[0], 20, 5) * 3 + Bits(w[0], 25, 2));
      const size_t slot = std::lower_bound(out_.vertex_fetches.begin(), out_.vertex_fetches.end(), constant) - out_.vertex_fetches.begin();
      const std::string index = Register(Bits(w[0], 5, 6), Bits(w[0], 11, 1)) + "." + "xyzw"[Bits(w[0], 30, 2)];
      Line(Format("vf = p.vertex[%zu];", slot));
      Line("at = vf.x + uint(int(floor(" + index + (Bits(w[1], 15, 1) ? " + 0.5" : "") + Format("))) * %uu;", Bits(w[2], 0, 8)));
    }
    const int32_t offset = SignedBits(w[2], 8, 23);
    const uint32_t format = Bits(w[1], 16, 6);
    const bool is_signed = Bits(w[1], 12, 1), normalized = !Bits(w[1], 13, 1), no_zero = Bits(w[1], 14, 1);
    uint32_t needed = 0;
    for (uint32_t i = 0; i < 4; ++i)
      if (const uint32_t s = Bits(w[1], 3 * i, 3); s < 4) needed |= 1u << s;
    auto word = [&](uint32_t i) { return Format("Word(at + uint(%d), vf)", offset + int32_t(i)); };

    struct Packed { uint32_t word, first, width; };
    std::vector<Packed> parts;
    uint32_t halves = 0, dwords = 0;
    bool is_float = false;
    switch (format) {
      case 6: parts = {{0, 0, 8}, {0, 8, 8}, {0, 16, 8}, {0, 24, 8}}; break;
      case 7: parts = {{0, 0, 10}, {0, 10, 10}, {0, 20, 10}, {0, 30, 2}}; break;
      case 16: parts = {{0, 0, 11}, {0, 11, 11}, {0, 22, 10}}; break;
      case 17: parts = {{0, 0, 10}, {0, 10, 11}, {0, 21, 11}}; break;
      case 25: parts = {{0, 0, 16}, {0, 16, 16}}; break;
      case 26: parts = {{0, 0, 16}, {0, 16, 16}, {1, 0, 16}, {1, 16, 16}}; break;
      case 31: halves = 2; break;
      case 32: halves = 4; break;
      case 33: dwords = 1; break;
      case 34: dwords = 2; break;
      case 35: dwords = 4; break;
      case 36: dwords = 1; is_float = true; break;
      case 37: dwords = 2; is_float = true; break;
      case 38: dwords = 4; is_float = true; break;
      case 57: dwords = 3; is_float = true; break;
      default: if (needed) return Fail(Format("vertex format %u", format));
    }
    const uint32_t components = uint32_t(parts.size()) + halves + dwords;
    uint32_t loaded = 0;
    for (uint32_t i = 0; i < components; ++i) {
      if (!(needed >> i & 1)) continue;
      const uint32_t source = !parts.empty() ? parts[i].word : halves ? i / 2 : i;
      if (!(loaded >> source & 1)) Line(Format("w%u = ", source) + word(source) + ";");
      loaded |= 1u << source;
    }
    std::string value = "f = vec4(";
    for (uint32_t i = 0; i < 4; ++i) {
      std::string text = "0.0";
      if (i < components && needed >> i & 1) {
        if (halves) {
          text = Format(i & 1 ? "Half(w%u >> 16)" : "Half(w%u)", i / 2);
        } else if (is_float) {
          text = Format("uintBitsToFloat(w%u)", i);
        } else {
          const Packed part = parts.empty() ? Packed{i, 0, 32} : parts[i];
          const char* read = is_signed ? "float(bitfieldExtract(int(w%u), %u, %u))" : "float(bitfieldExtract(w%u, %u, %u))";
          text = Format(read, part.word, part.first, part.width);
          const double unsigned_top = double((uint64_t(1) << part.width) - 1), signed_top = double((uint64_t(1) << (part.width - 1)) - 1);
          if (normalized) {
            if (!is_signed) text += Format(" / %.1f", unsigned_top);
            else if (no_zero) text = "(" + text + Format(" + 0.5) * 2.0 / %.1f", unsigned_top);
            else text = "max(-1.0, " + text + Format(" / %.1f)", signed_top);
          }
        }
      }
      value += (i ? ", " : "") + text;
    }
    value += ")";
    if (const int32_t adjust = SignedBits(w[1], 24, 6)) value += Format(" * exp2(%d.0)", adjust);
    Line(value + ";");
    StoreFetch(w);
  }

  size_t TextureSlot(const uint32_t* w) {
    const uint32_t dimension = Bits(w[2], 14, 2);
    TextureUse use{};
    use.slot = uint8_t(Bits(w[0], 20, 5));
    use.kind = dimension == 3 ? TextureKind::kCube : dimension == 2 ? TextureKind::k3D : TextureKind::k2D;
    use.mag_filter = uint8_t(Bits(w[1], 12, 2));
    use.min_filter = uint8_t(Bits(w[1], 14, 2));
    use.mip_filter = uint8_t(Bits(w[1], 16, 2));
    use.aniso_filter = uint8_t(Bits(w[1], 18, 3));
    const auto found = std::find(out_.textures.begin(), out_.textures.end(), use);
    if (found != out_.textures.end()) return size_t(found - out_.textures.begin());
    out_.textures.push_back(use);
    return out_.textures.size() - 1;
  }

  void TextureFetch(const uint32_t* w, uint32_t opcode) {
    const std::string source = Register(Bits(w[0], 5, 6), Bits(w[0], 11, 1));
    auto coordinate = [&](uint32_t i) { return source + "." + "xyzw"[Bits(w[0], 26 + 2 * i, 2)]; };
    const std::string all = "vec3(" + coordinate(0) + ", " + coordinate(1) + ", " + coordinate(2) + ")";
    switch (opcode) {
      case 24: Line("lod = " + coordinate(0) + ";"); return;
      case 25: Line("gx = " + all + ";"); return;
      case 26: Line("gy = " + all + ";"); return;
      case 18:
        if (options_.test || vertex_) Line("f = vec4(0);");
        else Line("f = vec4(dFdx(" + coordinate(0) + "), dFdx(" + coordinate(1) + "), dFdy(" + coordinate(0) + "), dFdy(" + coordinate(1) + "));");
        StoreFetch(w);
        return;
      case 1:
      case 17:
      case 19: break;
      default: return Fail(Format("texture operation %u", opcode));
    }
    if (options_.test) {
      Line("f = vec4(0);");
      StoreFetch(w);
      return;
    }
    const size_t slot = TextureSlot(w);
    const TextureKind kind = out_.textures[slot].kind;
    const bool unnormalized = Bits(w[0], 25, 1);
    const double x = SignedBits(w[2], 16, 5) * 0.5, y = SignedBits(w[2], 21, 5) * 0.5, z = SignedBits(w[2], 26, 5) * 0.5;
    // Moves point samples off the exact edge between two texels, where PC cards may pick the other one.
    const double nudge = 1.5 / 1024;
    if (opcode == 19) {  // How far the sample is between texels.
      if (kind != TextureKind::k2D) return Fail("filter weights of a 3D or cube texture");
      Line(Format("f = vec4(fract(vec2(%s, %s)%s + vec2(%.8f, %.8f)), 0.0, 0.0);", coordinate(0).c_str(), coordinate(1).c_str(),
                  unnormalized ? "" : Format(" / p.texture_info[%zu].xy", slot).c_str(), x - 0.5 + nudge, y - 0.5 + nudge));
      StoreFetch(w);
      return;
    }
    std::string at;
    if (kind == TextureKind::kCube) {
      at = "Direction(" + all + ")";
    } else {
      const std::string plane = "vec2(" + coordinate(0) + ", " + coordinate(1) + ")";
      const std::string inverse = Format("p.texture_info[%zu].xy", slot);
      const std::string offset = Format("vec2(%.8f, %.8f)", x + nudge, y + nudge);
      at = unnormalized ? "(" + plane + " + " + offset + ") * " + inverse : plane + " + " + offset + " * " + inverse;
      if (kind == TextureKind::k3D) {
        const std::string depth = Format("float(%sZ(floatBitsToUint(p.texture_info[%zu].w) >> 8 & 0x3FFFu).z)", kSampleHelpers[int(kind)], slot);
        at = "vec3(" + at + ", (" + coordinate(2) + (unnormalized ? "" : " * " + depth) + Format(" + %.8f) / ", z + nudge) + depth + ")";
      }
    }
    const double bias = SignedBits(w[2], 2, 7) / 16.0;
    const bool computed = Bits(w[1], 28, 1) && !vertex_, from_register = Bits(w[1], 29, 1);
    if (opcode == 17) {
      if (vertex_) return Fail("computed level of detail in a vertex shader");
      // The sampler's bias is in the answer, and would be added again when the shader samples with it.
      Line(Format("f = vec4(%sQ(floatBitsToUint(p.texture_info[%zu].w) >> 8 & 0x3FFFu, ", kSampleHelpers[int(kind)], slot) + at + Format(").y - Bias(p.texture_info[%zu]));", slot));
      StoreFetch(w);
      return;
    }
    std::string sample;
    const std::string level = Format("%.4f", bias) + (from_register ? " + lod" : "");
    if (Bits(w[2], 0, 1)) {
      const char* size = kind == TextureKind::k2D ? ".xy" : "";
      sample = Format("%sG(floatBitsToUint(p.texture_info[%zu].w) >> 8 & 0x3FFFu, ", kSampleHelpers[int(kind)], slot) + at + ", gx" + size + " * exp2(" + level + "), gy" + size + " * exp2(" + level + "))";
    } else if (computed) {
      sample = Format("%s(floatBitsToUint(p.texture_info[%zu].w) >> 8 & 0x3FFFu, ", kSampleHelpers[int(kind)], slot) + at + (bias != 0 || from_register ? ", " + level : "") + ")";
    } else {
      sample = Format("%sL(floatBitsToUint(p.texture_info[%zu].w) >> 8 & 0x3FFFu, ", kSampleHelpers[int(kind)], slot) + at + ", " + level + ")";
    }
    Line("f = Texel(" + sample + Format(", p.texture_info[%zu]);", slot));
    StoreFetch(w);
  }

  static std::string BoolTest(uint32_t index, bool condition) {
    return Format("((p.bools[%u][%u] >> %u) & 1u) %s 0u", index >> 7, index >> 5 & 3, index & 31, condition ? "!=" : "==");
  }

  void Exec(const Flow& flow) {
    std::string condition;
    switch (flow.opcode()) {
      case kExecBool: case kExecBoolEnd: case kExecBoolClean: case kExecBoolCleanEnd:
        condition = BoolTest(flow.exec_bool(), flow.condition());
        break;
      case kExecPredicate: case kExecPredicateEnd:
        condition = flow.condition() ? "p0" : "!p0";
        break;
    }
    if (!condition.empty()) {
      Line("if (" + condition + ") {");
      ++indent_;
    }
    for (uint32_t i = 0; i < flow.exec_count(); ++i) {
      const uint32_t* w = Instruction(flow.exec_address() + i);
      const bool fetch = flow.exec_sequence() >> (2 * i) & 1;
      const bool predicated = fetch ? w[1] >> 31 : Bits(w[1], 28, 1);
      if (predicated) {
        Line((fetch ? w[2] >> 31 : Bits(w[1], 27, 1)) ? "if (p0) {" : "if (!p0) {");
        ++indent_;
      }
      if (!fetch) Alu(w);
      else if (const uint32_t opcode = Bits(w[0], 0, 5)) TextureFetch(w, opcode);
      else VertexFetch(w);
      if (predicated) {
        --indent_;
        Line("}");
      }
    }
    if (EndsShader(flow.opcode())) Line("return;");
    if (!condition.empty()) {
      --indent_;
      Line("}");
    }
  }

  std::string LoopConstant(const Flow& flow) const {
    const size_t slot = std::lower_bound(out_.loops.begin(), out_.loops.end(), flow.loop_constant()) - out_.loops.begin();
    return Format("p.loops[%zu][%zu]", slot / 4, slot % 4);
  }

  // Loops become plain loops. aL is the loop's index, and goes back to the outer loop's when it ends.
  void EmitStructured() {
    uint32_t depth = 0;
    for (const Flow& flow : flow_) {
      if (IsExec(flow.opcode())) {
        Exec(flow);
      } else if (flow.opcode() == kLoopStart) {
        const std::string constant = LoopConstant(flow);
        Line("{");
        ++indent_;
        Line(Format("uint loop%u = %s; int outer%u = aL;", depth, constant.c_str(), depth));
        Line(Format("for (uint i%u = 0u; i%u < (loop%u & 255u); ++i%u) {", depth, depth, depth, depth));
        ++indent_;
        Line(Format("aL = clamp(int(i%u) * (int(loop%u << 8) >> 24) + int((loop%u >> 8) & 255u), -256, 256);", depth, depth, depth));
        ++depth;
      } else if (flow.opcode() == kLoopEnd) {
        if (!depth) return Fail("loop end without a start");
        --depth;
        if (flow.loop_breaks_on_predicate()) Line(flow.condition() ? "if (p0) break;" : "if (!p0) break;");
        --indent_;
        Line("}");
        Line(Format("aL = outer%u;", depth));
        --indent_;
        Line("}");
      }
    }
    if (depth) Fail("loop start without an end");
  }

  // With jumps: every control flow instruction is one case of a switch, and falls into the next.
  void EmitWithJumps() {
    Line("int next = 0, depth = 0; uint loop_value[4]; int loop_i[4];");
    Line("for (;;) switch (next) {");
    ++indent_;
    for (size_t i = 0; i < flow_.size(); ++i) {
      const Flow& flow = flow_[i];
      Line(Format("case %zu:", i));
      const auto address = Format("aL = clamp(loop_i[depth - 1] * (int(loop_value[depth - 1] << 8) >> 24) + int((loop_value[depth - 1] >> 8) & 255u), -256, 256);");
      if (IsExec(flow.opcode())) {
        Exec(flow);
      } else if (flow.opcode() == kLoopStart) {
        Line("loop_value[depth] = " + LoopConstant(flow) + "; loop_i[depth] = 0;");
        Line(Format("if ((loop_value[depth] & 255u) == 0u) { next = %u; continue; }", flow.jump_address()));
        Line("++depth; " + address);
      } else if (flow.opcode() == kLoopEnd) {
        const std::string stay = !flow.loop_breaks_on_predicate() ? "" : flow.condition() ? " && !p0" : " && p0";
        Line("if (uint(++loop_i[depth - 1]) < (loop_value[depth - 1] & 255u)" + stay + ") { " + address + Format(" next = %u; continue; }", flow.jump_address()));
        Line("if (--depth > 0) { " + address + " }");
      } else if (flow.opcode() == kJump) {
        const std::string go = Format("{ next = %u; continue; }", flow.jump_address());
        if (flow.jump_address() >= flow_.size()) return Fail("jump outside the program");
        if (flow.jump_always()) Line("if (true) " + go);
        else if (flow.jump_on_predicate()) Line(std::string(flow.condition() ? "if (p0) " : "if (!p0) ") + go);
        else Line("if (" + BoolTest(flow.exec_bool(), flow.condition()) + ") " + go);
      }
    }
    Line("default: return;");
    --indent_;
    Line("}");
  }

  void Assemble() {
    std::string& g = out_.glsl;
    g = "#version 460\n";
    if (!vertex_ && !options_.test) g += "#extension GL_EXT_demote_to_helper_invocation : require\n";
    if (options_.test) g += "layout(local_size_x = 1) in;\n";
    const int stage = vertex_ ? 0 : 1;
    g += "layout(set = 0, binding = 0, std430) readonly buffer Memory { uint memory[]; } memory_slices[4];\n";
    g += "// constants:";
    for (uint16_t index : out_.constants) g += Format(" %u", index);
    g += "\n// vertex fetches:";
    for (uint8_t index : out_.vertex_fetches) g += Format(" %u", index);
    g += "\n";
    if (out_.ParameterWords()) {
      g += Format("layout(set = 0, binding = %d, std140) uniform Parameters {\n", 2 + stage);
      if (!out_.vertex_fetches.empty()) g += Format("  uvec4 vertex[%zu];\n", out_.vertex_fetches.size());
      if (!out_.textures.empty()) g += Format("  vec4 texture_info[%zu];\n", out_.textures.size());
      if (out_.uses_bools) g += "  uvec4 bools[2];\n";
      if (!out_.loops.empty()) g += Format("  uvec4 loops[%zu];\n", (out_.loops.size() + 3) / 4);
      if (!out_.constants.empty()) g += Format("  vec4 c[%zu];\n", out_.constants.size());
      g += "} p;\n";
    }
    // One table per kind holds every texture; the parameters say which entry to use.
    bool kinds[3] = {};
    for (const TextureUse& use : out_.textures) kinds[int(use.kind)] = true;
    if (kinds[0] || kinds[1] || kinds[2]) g += "#extension GL_EXT_nonuniform_qualifier : require\n";
    static constexpr const char* kSampler[] = {"sampler2D", "sampler3D", "samplerCube"};
    for (int i = 0; i < 3; ++i)
      if (kinds[i]) g += Format("layout(set = 1, binding = %d) uniform %s textures%d[];\n", i, kSampler[i], i);
    // A sample through a table entry is a switch over constant indices: a sampler indexed by a value computed
    // from the parameters hangs the Adreno driver on some shaders (ARMN-313).
    static constexpr uint32_t kCases[3] = {256, 64, 256};
        for (int k = 0; k < 3; ++k) {
      if (!kinds[k]) continue;
      const std::string co = k ? "vec3" : "vec2", sz = k == 1 ? "ivec3" : "ivec2", nm = kSampleHelpers[k];
      const uint32_t last = kCases[k] - 1;
      g += Format("vec4 %s(uint i, %s a) {\n  i = min(i, %uu);\n  switch (i) {\n", nm.c_str(), co.c_str(), last);
      for (uint32_t c = 0; c <= last; ++c) g += Format("    case %uu: return texture(textures%d[%u], a);\n", c, k, c);
      g += "    default: break;\n  }\n  return vec4(0.0);\n}\n";
      g += Format("vec4 %sL(uint i, %s a, float l) {\n  i = min(i, %uu);\n  switch (i) {\n", nm.c_str(), co.c_str(), last);
      for (uint32_t c = 0; c <= last; ++c) g += Format("    case %uu: return textureLod(textures%d[%u], a, l);\n", c, k, c);
      g += "    default: break;\n  }\n  return vec4(0.0);\n}\n";
      g += Format("vec4 %sG(uint i, %s a, %s dx, %s dy) {\n  i = min(i, %uu);\n  switch (i) {\n", nm.c_str(), co.c_str(), co.c_str(), co.c_str(), last);
      for (uint32_t c = 0; c <= last; ++c) g += Format("    case %uu: return textureGrad(textures%d[%u], a, dx, dy);\n", c, k, c);
      g += "    default: break;\n  }\n  return vec4(0.0);\n}\n";
      g += Format("vec2 %sQ(uint i, %s a) {\n  i = min(i, %uu);\n  switch (i) {\n", nm.c_str(), co.c_str(), last);
      for (uint32_t c = 0; c <= last; ++c) g += Format("    case %uu: return textureQueryLod(textures%d[%u], a);\n", c, k, c);
      g += "    default: break;\n  }\n  return vec2(0.0);\n}\n";
      g += Format("%s %sZ(uint i) {\n  i = min(i, %uu);\n  switch (i) {\n", sz.c_str(), nm.c_str(), last);
      for (uint32_t c = 0; c <= last; ++c) g += Format("    case %uu: return textureSize(textures%d[%u], 0);\n", c, k, c);
      g += Format("    default: break;\n  }\n  return %s(0);\n}\n", sz.c_str());
    }
    std::string names;  // Everything that can end up in a result.
    auto global = [&](const std::string& name, const char* value) {
      g += "vec4 " + name + value + ";\n";
      names += (names.empty() ? "" : ", ") + name.substr(0, name.find('['));
    };
    if (array_) {
      global("r[64]", "");
    } else {
      for (uint32_t i = 0; i < out_.register_count; ++i) global(Format("r%u", i), " = vec4(0)");
    }
    global("v", " = vec4(0)");
    global("f", " = vec4(0)");
    g += "vec4 va, vb; float s = 0.0;\n";
    g += "bool p0 = false; int a0 = 0, aL = 0; float lod = 0.0; vec3 gx = vec3(0), gy = vec3(0);\n";
    if (vertex_) {
      global("position", " = vec4(0)");
      global("misc", " = vec4(0)");
      g += "uvec4 vf = uvec4(0); uint at = 0u, w0, w1, w2, w3;\n";
    } else {
      g += "vec4 depth = vec4(0); float killed = 0.0;\n";
    }
    for (uint32_t i = 0; i < 16; ++i)
      if (out_.outputs >> i & 1) global(Format("o%u", i), " = vec4(0)");
    // Different vertex shaders must give bit-identical positions for the same input, or depth-equal passes flicker.
    // On its own line: glslang turns an initialised `precise` global into a local.
    if (vertex_) g += "precise " + names + ", va, vb, s;\n";
    g += kHelpers;
    if (vertex_) g += kVertexHelpers;
    if (!out_.textures.empty()) g += kTextureHelpers;
    if (out_.all_constants) g += "vec4 C(int i) { return i < 0 || i > 255 ? vec4(0) : p.c[i]; }\n";
    g += "void Program() {\n" + body_ + "}\n";
    options_.test ? AssembleTestMain() : vertex_ ? AssembleVertexMain() : AssemblePixelMain();
  }

  void AssembleVertexMain() {
    std::string& g = out_.glsl;
    g += "layout(set = 0, binding = 1, std140) uniform Frame { vec4 position_scale, position_offset; uvec4 flags; } frame;\n";
    const uint32_t declared = out_.outputs | options_.extra_outputs;
    for (uint32_t i = 0; i < 16; ++i)
      if (declared >> i & 1) g += Format("layout(location = %u) out vec4 out%u;\n", i, i);
    g += "invariant gl_Position;\nvoid main() {\n  " + Register(0, false) + ".x = float(gl_VertexIndex);\n  Program();\n";
    // The console may get x, y and z already divided by w, and w as its reciprocal.
    g += "  if ((frame.flags.x & 4u) == 0u) position.w = 1.0 / position.w;\n"
         "  if ((frame.flags.x & 1u) != 0u) position.xy *= position.w;\n"
         "  if ((frame.flags.x & 2u) != 0u) position.z *= position.w;\n"
         "  gl_Position = vec4(position.xyz * frame.position_scale.xyz + frame.position_offset.xyz * position.w, position.w);\n";
    if (out_.writes_misc) g += "  gl_PointSize = misc.x;\n";
    for (uint32_t i = 0; i < 16; ++i)
      if (declared >> i & 1) g += Format(out_.outputs >> i & 1 ? "  out%u = o%u;\n" : "  out%u = vec4(0);\n", i, i);
    g += "}\n";
  }

  void AssemblePixelMain() {
    std::string& g = out_.glsl;
    g += "layout(set = 0, binding = 4, std140) uniform Pixel { vec4 color_scale; uvec4 alpha_test; } pixel;\n";
    const int position = options_.pixel_position_register;
    if (position >= 0) out_.inputs &= ~(1u << position);
    for (uint32_t i = 0; i < 16; ++i) {
      if (out_.inputs >> i & 1) g += Format("layout(location = %u) %sin vec4 in%u;\n", i, options_.centroid_inputs >> i & 1 ? "centroid " : "", i);
      if (out_.outputs >> i & 1) g += Format("layout(location = %u) out vec4 color%u;\n", i, i);
    }
    g += "void main() {\n";
    for (uint32_t i = 0; i < 16; ++i)
      if (out_.inputs >> i & 1) g += "  " + Register(i, false) + Format(" = in%u;\n", i);
    // Position in whole pixels. The sign of x tells back faces.
    if (position >= 0) {
      const std::string at = options_.scale == 1 ? "gl_FragCoord" : Format("(gl_FragCoord / %.1f)", options_.scale);
      g += "  " + Register(uint32_t(position), false) +
           " = vec4(floor(" + at + ".x) * (gl_FrontFacing ? 1.0 : -1.0), floor(" + at + ".y), gl_PointCoord);\n"
           "  if (!gl_FrontFacing && " + at + ".x < 1.0) " + Register(uint32_t(position), false) + ".x = -0.0;\n";
    }
    g += "  Program();\n";
    if (out_.outputs & 1)
      g += "  float reference = uintBitsToFloat(pixel.alpha_test.y); bool keep = true;\n"
           "  switch (pixel.alpha_test.x) {\n"
           "    case 0u: keep = false; break;\n    case 1u: keep = o0.w < reference; break;\n"
           "    case 2u: keep = o0.w == reference; break;\n    case 3u: keep = o0.w <= reference; break;\n"
           "    case 4u: keep = o0.w > reference; break;\n    case 5u: keep = o0.w != reference; break;\n"
           "    case 6u: keep = o0.w >= reference; break;\n  }\n  if (!keep) demote;\n";
    if (options_.alpha_to_mask_samples && out_.outputs & 1) {
      // The console compares alpha with a threshold per sample, moved by a 2 by 2 pixel pattern from the register.
      // Its samples have other numbers than Vulkan's.
      g += "  uvec2 cell = uvec2(gl_FragCoord.xy) & 1u;\n"
           "  float shift = float(pixel.alpha_test.z >> ((cell.x | cell.y << 1u) * 2u) & 3u);\n";
      if (options_.alpha_to_mask_samples == 4)
        g += "  bvec4 on = greaterThanEqual(vec4(o0.w), vec4(0.75, 0.5, 0.25, 1.0) - shift / 16.0);\n"
             "  gl_SampleMask[0] = int(on.x) | int(on.y) << 1 | int(on.z) << 2 | int(on.w) << 3;\n";
      else if (options_.alpha_to_mask_samples == 2)
        g += "  gl_SampleMask[0] = int(o0.w >= 1.0 - shift / 8.0) | int(o0.w >= 0.5 - shift / 8.0) << 1;\n";
      else
        g += "  gl_SampleMask[0] = int(o0.w >= 1.0 - shift / 4.0);\n";
    }
    for (uint32_t i = 0; i < 4; ++i)
      if (out_.outputs >> i & 1) g += Format("  color%u = o%u * pixel.color_scale[%u];\n", i, i, i);
    if (out_.writes_depth) g += "  gl_FragDepth = depth.x;\n";
    g += "}\n";
  }

  // 64 registers in; 16 outputs, position (or depth), misc (or killed) out.
  void AssembleTestMain() {
    std::string& g = out_.glsl;
    g += "layout(set = 0, binding = 4, std430) readonly buffer In { vec4 values_in[]; };\n"
         "layout(set = 0, binding = 5, std430) writeonly buffer Out { vec4 values_out[]; };\n"
         "void main() {\n  uint n = gl_GlobalInvocationID.x;\n";
    for (uint32_t i = 0; i < out_.register_count; ++i) g += "  " + Register(i, false) + Format(" = values_in[n * 64u + %uu];\n", i);
    g += "  Program();\n";
    for (uint32_t i = 0; i < 16; ++i)
      g += Format(out_.outputs >> i & 1 ? "  values_out[n * 18u + %uu] = o%u;\n" : "  values_out[n * 18u + %uu] = vec4(0);\n", i, i);
    g += vertex_ ? "  values_out[n * 18u + 16u] = position;\n  values_out[n * 18u + 17u] = misc;\n}\n"
                 : "  values_out[n * 18u + 16u] = depth;\n  values_out[n * 18u + 17u] = vec4(killed);\n}\n";
  }

  const std::vector<uint32_t>& words_;
  const ConvertOptions options_;
  const bool vertex_;
  std::vector<Flow> flow_;
  ConvertedShader out_;
  std::string body_;
  size_t indent_ = 1;
  bool array_ = false;  // Registers are addressed with an index.
};

}  // namespace

ConvertedShader ConvertShader(const ShaderCode& code, const ConvertOptions& options) {
  return Converter(code, options).Run();
}

void FillParameters(const ConvertedShader& shader, ShaderStage stage, const uint32_t* registers,
                    const TextureParameters* textures, uint32_t* out) {
  for (uint8_t fetch : shader.vertex_fetches) {
    const uint32_t* constant = registers + reg::kFetchConstants + fetch * 2;
    const uint32_t first = (constant[0] & kMemoryMask) >> 2;
    out[0] = first;
    out[1] = first + (constant[1] >> 2 & 0xFFFFFF);
    out[2] = constant[1] & 3;
    out[3] = 0;
    out += 4;
  }
  if (!shader.textures.empty()) {
    static_assert(sizeof(TextureParameters) == 16);
    std::memcpy(out, textures, shader.textures.size() * 16);
    out += shader.textures.size() * 4;
  }
  if (shader.uses_bools) {
    std::memcpy(out, registers + reg::kBoolConstants, 32);
    out += 8;
  }
  for (size_t i = 0; i < shader.loops.size(); ++i) out[i] = registers[reg::kLoopConstants + shader.loops[i]];
  out += (shader.loops.size() + 3) / 4 * 4;
  const uint32_t range = registers[stage == ShaderStage::kVertex ? reg::kVertexConstants : reg::kPixelConstants];
  const uint32_t base = range & 0x1FF, last = range >> 12 & 0x1FF;
  for (uint16_t index : shader.constants) {
    if (index <= last && base + index < 512) std::memcpy(out, registers + reg::kFloatConstants + (base + index) * 4, 16);
    else std::memset(out, 0, 16);
    out += 4;
  }
}

}  // namespace nhl::direct
