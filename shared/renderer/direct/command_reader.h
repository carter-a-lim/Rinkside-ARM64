// Reads the Xbox 360 GPU's command packets and keeps the state each draw needs.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace nhl::direct {

inline constexpr uint32_t kMemorySize = 512u << 20;
inline constexpr uint32_t kMemoryMask = kMemorySize - 1;
inline constexpr uint32_t kRegisterCount = 0x5003;

namespace reg {
inline constexpr uint32_t kScratchMask = 0x01DC, kScratchAddress = 0x01DD, kScratch0 = 0x0578;
inline constexpr uint32_t kCoherence = 0x0A31, kSampleCountAddress = 0x2325;
inline constexpr uint32_t kGammaMode = 0x1921, kGammaIndex = 0x1922, kGammaSequence = 0x1923, kGammaColor = 0x1925, kGammaMask = 0x1927;
inline constexpr uint32_t kEventInitiator = 0x21F9, kIndexBase = 0x21FA, kIndexSize = 0x21FB, kDrawInitiator = 0x21FC;
inline constexpr uint32_t kProgramControl = 0x2180, kContextMisc = 0x2181;
inline constexpr uint32_t kModeControl = 0x2208, kVizQuery = 0x2293, kVertexConstants = 0x2307, kPixelConstants = 0x2308;
inline constexpr uint32_t kCopyAddress = 0x2319;
inline constexpr uint32_t kContext = 0x2000, kFloatConstants = 0x4000, kFetchConstants = 0x4800;
inline constexpr uint32_t kBoolConstants = 0x4900, kLoopConstants = 0x4908;
}  // namespace reg

enum class ShaderStage : uint32_t { kVertex = 0, kPixel = 1 };

struct ShaderCode {
  ShaderStage stage;
  uint64_t hash;                // Of the code as the console stores it (big-endian).
  std::vector<uint32_t> words;  // Host byte order.
};

struct DrawCommand {
  uint32_t primitive;    // The console's primitive type.
  uint32_t index_count;
  bool indexed;
  uint32_t index_base;   // Byte address, when indexed.
  uint32_t index_bytes;  // 2 or 4.
  uint32_t index_endian;
};

// Copy index_count elements from the start of the index data into host byte order.
void CopyIndices(const DrawCommand& draw, const uint8_t* from, uint8_t* to);

// 64-bit hash used for shaders and for comparing register state between renderers.
uint64_t HashWords(const uint32_t* words, size_t count, uint64_t seed = 0);

uint32_t SwapEndian(uint32_t value, uint32_t endian);

class CommandReader {
 public:
  class Sink {
   public:
    virtual ~Sink() = default;
    // The state is in the reader. Copies (resolves) are draws too, told apart by the mode register.
    virtual void Draw(const CommandReader& state, const DrawCommand& draw) = 0;
    virtual void Swap(uint32_t /*address*/, uint32_t /*width*/, uint32_t /*height*/) {}
  };

  // The running console around the GPU. Without one (recordings), waits, interrupts and calls to other command buffers
  // are skipped: a recording holds the packets of those buffers in order.
  class Host {
   public:
    virtual ~Host() = default;
    virtual void Interrupt(uint32_t processors) = 0;
    // A wait is not over yet. Pauses (0: only lets other threads run). False ends the wait: shutting down.
    virtual bool Wait(uint32_t milliseconds) = 0;
    // Other threads may have written memory since the last command (a wait has ended).
    virtual void Resumed() = 0;
    virtual uint32_t FrameCounter() = 0;
  };

  // The registers may live elsewhere, where other code looks at them.
  CommandReader(uint8_t* memory, Sink* sink, uint32_t* registers = nullptr, Host* host = nullptr);

  // Runs the commands from one position of a ring buffer to another, in dwords.
  void RunRing(uint32_t address, uint32_t size, uint32_t from, uint32_t to);

  // Runs one packet (big-endian). False if it is malformed or does not use exactly `count` dwords.
  bool Execute(const uint32_t* packet, uint32_t count);

  void SetRegisters(uint32_t first, const uint32_t* values, uint32_t count);
  void SetRegister(uint32_t index, uint32_t value);
  uint32_t Register(uint32_t index) const { return registers_[index]; }
  const uint32_t* registers() const { return registers_; }
  const ShaderCode* shader(ShaderStage stage) const { return shaders_[uint32_t(stage)]; }
  uint8_t* memory() const { return memory_; }
  // What the TV output does to each colour: 10 bits each of blue, green and red from bit 0, by 8-bit input.
  const std::array<uint32_t, 256>& gamma() const { return gamma_; }
  uint64_t malformed() const { return malformed_; }

  // Packets by type 3 opcode that were not understood.
  const std::unordered_map<uint32_t, uint32_t>& unknown() const { return unknown_; }

 private:
  void WriteSwapped(uint32_t first, const uint32_t* big_endian, uint32_t count);
  bool WriteConstants(uint32_t target, const uint32_t* big_endian, uint32_t count);
  bool LoadShader(uint32_t stage, const uint32_t* big_endian, uint32_t count);
  bool Draw(const uint32_t* data, uint32_t count);
  void RunBuffer(uint32_t address, uint32_t dwords, uint32_t depth);
  uint32_t Run(const uint32_t* commands, uint32_t dwords, uint32_t depth);
  bool Wait(uint32_t info, uint32_t address, uint32_t reference, uint32_t mask, uint32_t interval);
  void WriteGamma(uint32_t index, uint32_t value);
  void StoreMemory(uint32_t address_and_endian, uint32_t value);
  const uint32_t* Memory(uint32_t address, uint32_t dwords) const;

  uint8_t* memory_;
  Sink* sink_;
  Host* host_;
  std::vector<uint32_t> own_registers_;
  uint32_t* registers_;
  std::array<uint32_t, 256> gamma_;
  uint32_t gamma_component_ = 0;
  uint64_t malformed_ = 0;
  uint32_t depth_ = 0;
  std::vector<uint32_t> wrapped_;
  const ShaderCode* shaders_[2] = {};
  std::unordered_map<uint64_t, std::unique_ptr<ShaderCode>> shader_cache_;
  std::unordered_map<uint32_t, uint32_t> unknown_;
  uint64_t bin_mask_ = 0xFFFFFFFF, bin_select_ = 0xFFFFFFFF;
  uint32_t frame_ = 0;
};

}  // namespace nhl::direct
