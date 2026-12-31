#include "command_reader.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#if defined(__x86_64__) || defined(_M_X64)
#include <tmmintrin.h>
#endif

namespace nhl::direct {
namespace {

uint32_t Swap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }

enum Opcode : uint32_t {
  kNop = 0x10, kRegisterModify = 0x21, kDrawIndexed = 0x22, kVizQuery = 0x23, kWaitIdle = 0x26, kLoadShader = 0x27,
  kLoadShaderInline = 0x2B, kSetConstant = 0x2D, kLoadConstant = 0x2F, kDrawAuto = 0x36, kIndirectPrefetch = 0x37,
  kInvalidateState = 0x3B, kWaitRegister = 0x3C, kMemoryWrite = 0x3D, kRegisterToMemory = 0x3E, kIndirect = 0x3F,
  kConditionalWrite = 0x45, kEvent = 0x46, kInitialize = 0x48, kSetBinMask = 0x50, kSetBinSelect = 0x51,
  kInterrupt = 0x54, kSetConstant2 = 0x55, kSetShaderConstants = 0x56, kEventShader = 0x58, kEventExtent = 0x5A,
  kEventDepthCount = 0x5B, kContextUpdate = 0x5E, kBinMaskLow = 0x60, kBinMaskHigh = 0x61, kBinSelectLow = 0x62,
  kBinSelectHigh = 0x63, kSwap = 0x64,
};

bool Compare(uint32_t function, uint32_t value, uint32_t reference) {
  switch (function & 7) {
    case 0: return false;
    case 1: return value < reference;
    case 2: return value <= reference;
    case 3: return value == reference;
    case 4: return value != reference;
    case 5: return value >= reference;
    case 6: return value > reference;
    default: return true;
  }
}

}  // namespace

uint64_t HashWords(const uint32_t* words, size_t count, uint64_t seed) {
  uint64_t h = seed ^ (count * 0x9E3779B97F4A7C15ull);
  size_t i = 0;
  if (count >= 16) {  // Shaders: four independent sums, which a processor works on at the same time.
    uint64_t lanes[4] = {h, h ^ 0x9E3779B97F4A7C15ull, h ^ 0xC2B2AE3D27D4EB4Full, h ^ 0x165667B19E3779F9ull};
    for (; i + 8 <= count; i += 8)
      for (int k = 0; k < 4; ++k) {
        uint64_t v;
        std::memcpy(&v, words + i + k * 2, 8);
        lanes[k] = (lanes[k] ^ v) * 0xFF51AFD7ED558CCDull;
        lanes[k] ^= lanes[k] >> 29;
      }
    for (uint64_t lane : lanes) h = (h ^ lane) * 0xFF51AFD7ED558CCDull, h ^= h >> 32;
  }
  for (; i < count; ++i) {
    h = (h ^ words[i]) * 0xFF51AFD7ED558CCDull;
    h ^= h >> 32;
  }
  return h;
}

uint32_t SwapEndian(uint32_t v, uint32_t endian) {
  switch (endian & 3) {
    case 1: return ((v << 8) & 0xFF00FF00) | ((v >> 8) & 0x00FF00FF);
    case 2: return Swap32(v);
    case 3: return (v >> 16) | (v << 16);
    default: return v;
  }
}

void CopyIndices(const DrawCommand& draw, const uint8_t* from, uint8_t* to) {
#ifdef RINKSIDE_METAL4
  // The Metal upload buffer is separate from guest memory. Select the swap
  // once per draw so Clang can vectorize the loop, including unaligned data.
  const size_t count = draw.index_count;
  const auto endian = draw.index_endian;
  if (!count) return;
  if (draw.index_bytes == 2) {
    if (endian != 1 && endian != 2) {
      std::memcpy(to, from, count * 2);
      return;
    }
    for (size_t i = 0; i < count; ++i) {
      uint16_t v;
      std::memcpy(&v, from + i * 2, 2);
      v = __builtin_bswap16(v);
      std::memcpy(to + i * 2, &v, 2);
    }
    return;
  }
  auto copy = [&](uint32_t mode) {
    for (size_t i = 0; i < count; ++i) {
      uint32_t v;
      std::memcpy(&v, from + i * 4, 4);
      v = SwapEndian(v, mode);
      std::memcpy(to + i * 4, &v, 4);
    }
  };
  switch (endian & 3) {
    case 1: return copy(1);
    case 2: return copy(2);
    case 3: return copy(3);
    default: std::memcpy(to, from, count * 4);
  }
#else
  if (draw.index_bytes == 2) {
    for (uint32_t i = 0; i < draw.index_count; ++i) {
      uint16_t v;
      std::memcpy(&v, from + i * 2, 2);
      if (draw.index_endian == 1 || draw.index_endian == 2) v = uint16_t(v >> 8 | v << 8);
      std::memcpy(to + i * 2, &v, 2);
    }
  } else {
    for (uint32_t i = 0; i < draw.index_count; ++i) {
      uint32_t v;
      std::memcpy(&v, from + i * 4, 4);
      v = SwapEndian(v, draw.index_endian);
      std::memcpy(to + i * 4, &v, 4);
    }
  }
#endif
}

CommandReader::CommandReader(uint8_t* memory, Sink* sink, uint32_t* registers, Host* host)
    : memory_(memory), sink_(sink), host_(host), own_registers_(registers ? 0 : kRegisterCount),
      registers_(registers ? registers : own_registers_.data()) {
  for (uint32_t i = 0; i < 256; ++i) gamma_[i] = (i * 1023 / 255) * 0x100401;
}

const uint32_t* CommandReader::Memory(uint32_t address, uint32_t dwords) const {
  address &= kMemoryMask & ~3u;
  return uint64_t(dwords) * 4 <= kMemorySize - address ? reinterpret_cast<const uint32_t*>(memory_ + address) : nullptr;
}

void CommandReader::StoreMemory(uint32_t address, uint32_t value) {
  value = SwapEndian(value, address);
  // The game's threads wait on such values, and may then reuse what earlier commands read.
  std::atomic_ref(*reinterpret_cast<uint32_t*>(memory_ + (address & kMemoryMask & ~3u))).store(value, std::memory_order_release);
}

void CommandReader::SetRegisters(uint32_t first, const uint32_t* values, uint32_t count) {
  std::memcpy(registers_ + first, values, size_t(count) * 4);
}

void CommandReader::SetRegister(uint32_t index, uint32_t value) {
  if (index >= kRegisterCount) return;
  registers_[index] = value;
  // Scratch registers are mirrored to memory, the game's CPU code waits on them.
  if (index >= reg::kGammaMode && index <= reg::kGammaMask) return WriteGamma(index, value);
  const uint32_t scratch = index - reg::kScratch0;
  if (scratch < 8 && (registers_[reg::kScratchMask] >> scratch) & 1)
    StoreMemory(((registers_[reg::kScratchAddress] & ~3u) + scratch * 4) | 2, value);
}

void CommandReader::WriteGamma(uint32_t index, uint32_t value) {
  uint32_t& entry = registers_[reg::kGammaIndex];
  if (index == reg::kGammaIndex) gamma_component_ = 0;
  if (index == reg::kGammaColor) {  // All three at once.
    const uint32_t enabled = registers_[reg::kGammaMask];
    const uint32_t mask = (enabled & 1 ? 0x3FF : 0) | (enabled & 2 ? 0xFFC00 : 0) | (enabled & 4 ? 0x3FF00000 : 0);
    uint32_t& color = gamma_[entry & 255];
    color = (color & ~mask) | (value & mask);
    ++entry;
    gamma_component_ = 0;
  } else if (index == reg::kGammaSequence) {  // Red, green, blue, one after the other, in the upper bits.
    const uint32_t shift = 10 * (2 - gamma_component_);
    uint32_t& color = gamma_[entry & 255];
    if (registers_[reg::kGammaMask] >> (2 - gamma_component_) & 1) color = (color & ~(0x3FFu << shift)) | (value >> 6 & 0x3FF) << shift;
    if (++gamma_component_ == 3) gamma_component_ = 0, ++entry;
  }
}

// Most of the commands' bytes pass through here.
#if defined(__x86_64__) || defined(_M_X64)
__attribute__((target("ssse3")))
#endif
static void SwapWords(uint32_t* out, const uint32_t* data, uint32_t count) {
  uint32_t i = 0;
#if defined(__x86_64__) || defined(_M_X64)
  const __m128i order = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
  for (; i + 4 <= count; i += 4)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i)), order));
#endif
  for (; i < count; ++i) out[i] = Swap32(data[i]);
}

void CommandReader::WriteSwapped(uint32_t first, const uint32_t* data, uint32_t count) {
  // Draw state and constants have no side effects, which makes them one plain loop.
  if (first >= reg::kContext && first < kRegisterCount && count <= kRegisterCount - first) {
    uint32_t* out = registers_ + first;
    SwapWords(out, data, count);
    return;
  }
  for (uint32_t i = 0; i < count; ++i) SetRegister(first + i, Swap32(data[i]));
}

bool CommandReader::WriteConstants(uint32_t target, const uint32_t* data, uint32_t count) {
  static constexpr uint32_t kBase[] = {reg::kFloatConstants, reg::kFetchConstants, reg::kBoolConstants,
                                       reg::kLoopConstants, reg::kContext};
  const uint32_t type = (target >> 16) & 0xFF;
  if (type >= 5) return false;
  WriteSwapped(kBase[type] + (target & 0x7FF), data, count);
  return true;
}

bool CommandReader::LoadShader(uint32_t stage, const uint32_t* data, uint32_t count) {
  if (stage > 1 || !data || !count) return false;
  const uint64_t hash = HashWords(data, count, stage);
  auto& entry = shader_cache_[hash];
  if (!entry) {
    entry = std::make_unique<ShaderCode>(ShaderCode{ShaderStage(stage), hash, {data, data + count}});
    for (uint32_t& word : entry->words) word = Swap32(word);
  }
  shaders_[stage] = entry.get();
  return true;
}

bool CommandReader::Draw(const uint32_t* data, uint32_t count) {
  if (!count) return false;
  const uint32_t initiator = Swap32(data[0]);
  SetRegister(reg::kDrawInitiator, initiator);
  DrawCommand draw{};
  draw.primitive = initiator & 0x3F;
  draw.index_count = initiator >> 16;
  const uint32_t source = (initiator >> 6) & 3;
  if (source == 0) {  // Indices from memory.
    if (count < 3) return false;
    draw.indexed = true;
    draw.index_bytes = (initiator >> 11) & 1 ? 4 : 2;
    SetRegister(reg::kIndexBase, Swap32(data[1]));
    SetRegister(reg::kIndexSize, Swap32(data[2]));
    draw.index_base = registers_[reg::kIndexBase] & kMemoryMask & ~(draw.index_bytes - 1);
    draw.index_endian = registers_[reg::kIndexSize] >> 30;
  } else if (source != 2) {  // Indices inside the packet: the game never does this.
    return false;
  }
  // Skipped when a visibility query says to drop its pixels.
  if ((registers_[reg::kVizQuery] & 1) && (registers_[reg::kVizQuery] >> 7) & 1) return true;
  sink_->Draw(*this, draw);
  return true;
}

uint32_t CommandReader::Run(const uint32_t* commands, uint32_t dwords, uint32_t depth) {
  uint32_t at = 0;
  depth_ = depth;
  while (at < dwords) {
    const uint32_t header = Swap32(commands[at]), type = header >> 30;
    const uint32_t size = !header || type == 2 ? 1 : type == 1 ? 3 : ((header >> 16) & 0x3FFF) + 2;
    if (size > dwords - at) break;
    if (!Execute(commands + at, size)) ++malformed_;
    depth_ = depth;
    at += size;
  }
  return at;
}

void CommandReader::RunBuffer(uint32_t address, uint32_t dwords, uint32_t depth) {
  const uint32_t* commands = Memory(address, dwords);
  if (!commands || depth > 8 || Run(commands, dwords, depth) != dwords) ++malformed_;
}

void CommandReader::RunRing(uint32_t address, uint32_t size, uint32_t from, uint32_t to) {
  const uint32_t* ring = Memory(address, size);
  if (!ring || from >= size || to >= size) return void(++malformed_);
  if (to < from) {
    from += Run(ring + from, size - from, 0);
    if (from < size) {
      // The last packet continues at the start of the ring.
      const uint32_t header = Swap32(ring[from]), length = header >> 30 == 1 ? 3 : ((header >> 16) & 0x3FFF) + 2;
      const uint32_t head = size - from, rest = length - head;
      if (rest > to) return void(++malformed_);
      wrapped_.assign(ring + from, ring + size);
      wrapped_.insert(wrapped_.end(), ring, ring + rest);
      Run(wrapped_.data(), length, 0);
      from = rest;
    } else {
      from = 0;
    }
  }
  if (from < to && Run(ring + from, to - from, 0) != to - from) ++malformed_;
}

bool CommandReader::Wait(uint32_t info, uint32_t address, uint32_t reference, uint32_t mask, uint32_t interval) {
  if (!host_) return true;
  bool waited = false;
  for (;;) {
    uint32_t value;
    if (info & 0x10) {
      value = SwapEndian(std::atomic_ref(*reinterpret_cast<uint32_t*>(memory_ + (address & kMemoryMask & ~3u))).load(std::memory_order_acquire), address);
    } else {
      // Caches are always in step here, so a flush is done as soon as it is waited for.
      if (address == reg::kCoherence) registers_[address] = 0;
      value = address < kRegisterCount ? std::atomic_ref(registers_[address]).load(std::memory_order_acquire) : 0;
    }
    if (Compare(info, value & mask, reference)) break;
    waited = true;
    if (!host_->Wait(interval >> 8)) return true;
  }
  if (waited) host_->Resumed();
  return true;
}

bool CommandReader::Execute(const uint32_t* packet, uint32_t size) {
  if (!size) return false;
  const uint32_t header = Swap32(packet[0]);
  const uint32_t* data = packet + 1;
  const uint32_t type = header >> 30;
  if (header == 0 || type == 2) return size == 1;
  if (type == 1) {
    if (size != 3) return false;
    SetRegister(header & 0x7FF, Swap32(data[0]));
    SetRegister((header >> 11) & 0x7FF, Swap32(data[1]));
    return true;
  }
  const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
  if (size != count + 1) return false;
  if (type == 0) {
    const uint32_t first = header & 0x7FFF;
    if (header & 0x8000) {  // All values go to one register, a FIFO port.
      for (uint32_t i = 0; i < count; ++i) SetRegister(first, Swap32(data[i]));
    } else {
      WriteSwapped(first, data, count);
    }
    return true;
  }

  const uint32_t opcode = (header >> 8) & 0x7F;
  // Predicated: only runs for the selected screen bins.
  if ((header & 1) && (!(bin_select_ & bin_mask_) || opcode == kSwap)) return true;
  auto at = [&](uint32_t i) { return Swap32(data[i]); };
  auto needs = [&](uint32_t n) { return count >= n; };
  switch (opcode) {
    case kNop:
    case kWaitIdle:
    case kInvalidateState:
    case kInitialize:
    case kContextUpdate:
      return true;
    case kWaitRegister:
      return needs(5) && Wait(at(0), at(1), at(2), at(3), at(4));
    case kIndirect:
    case kIndirectPrefetch:
      if (!needs(2)) return false;
      if (host_) RunBuffer(at(0), at(1) & 0xFFFFF, depth_ + 1);
      return true;
    case kInterrupt:
      if (!needs(1)) return false;
      if (host_) host_->Interrupt(at(0) & 0x3F), host_->Resumed();
      return true;
    case kRegisterModify: {
      if (!needs(3)) return false;
      const uint32_t info = at(0), index = info & 0x1FFF;
      uint32_t value = registers_[index];
      value &= info >> 31 ? registers_[at(1) & 0x1FFF] : at(1);
      value |= (info >> 30) & 1 ? registers_[at(2) & 0x1FFF] : at(2);
      SetRegister(index, value);
      return true;
    }
    case kDrawIndexed:  // Starts with a visibility query token.
      return needs(2) && Draw(data + 1, count - 1);
    case kDrawAuto:
      return Draw(data, count);
    case kVizQuery:
      SetRegister(reg::kEventInitiator, at(0) & 0x100 ? 8 : 7);
      return true;
    case kLoadShader: {
      if (!needs(2)) return false;
      const uint32_t dwords = at(1) & 0xFFFF;
      return LoadShader(at(0) & 3, Memory(at(0), dwords), dwords);
    }
    case kLoadShaderInline: {
      if (!needs(2)) return false;
      const uint32_t dwords = at(1) & 0xFFFF;
      return dwords <= count - 2 && LoadShader(at(0), data + 2, dwords);
    }
    case kSetConstant:
      return WriteConstants(at(0), data + 1, count - 1);
    case kSetConstant2:
    case kSetShaderConstants:
      WriteSwapped(at(0) & 0xFFFF, data + 1, count - 1);
      return true;
    case kLoadConstant: {
      if (!needs(3)) return false;
      const uint32_t dwords = at(2) & 0xFFF;
      const uint32_t* source = Memory(at(0), dwords);
      return source && WriteConstants(at(1), source, dwords);
    }
    case kMemoryWrite:
      for (uint32_t i = 1; i < count; ++i) StoreMemory(at(0) + (i - 1) * 4, at(i));
      return true;
    case kRegisterToMemory:
      if (!needs(2)) return false;
      StoreMemory(at(1), at(0) < kRegisterCount ? registers_[at(0)] : 0);
      return true;
    case kConditionalWrite: {
      if (!needs(6)) return false;
      uint32_t value;
      if (at(0) & 0x10) {
        value = SwapEndian(*Memory(at(1), 1), at(1));
      } else {
        value = at(1) < kRegisterCount ? registers_[at(1)] : 0;
      }
      if (!Compare(at(0), value & at(3), at(2))) return true;
      if (at(0) & 0x100) {
        StoreMemory(at(4), at(5));
      } else {
        SetRegister(at(4), at(5));
      }
      return true;
    }
    case kEventDepthCount: {
      SetRegister(reg::kEventInitiator, at(0) & 0x3F);
      if (!host_) return true;
      // Start or end of counting visible pixels: 8 counters, and the game marks the ones it expects an end in.
      // We report a fixed number of visible pixels.
      const uint32_t address = registers_[reg::kSampleCountAddress] & kMemoryMask & ~3u;
      if (address > kMemorySize - 32) return true;
      uint32_t counts[8];
      std::memcpy(counts, memory_ + address, 32);
      constexpr uint32_t kUnfinished = 0xEDFEFFFF;
      const bool end = (counts[4] == kUnfinished && counts[5] == kUnfinished) || (counts[2] == kUnfinished && counts[3] == kUnfinished);
      std::memset(counts, 0, 32);
      if (end) counts[0] = counts[4] = 1000;
      for (uint32_t i = 0; i < 8; ++i) StoreMemory(address + i * 4, counts[i]);
      return true;
    }
    case kEvent:
      SetRegister(reg::kEventInitiator, at(0) & 0x3F);
      return true;
    case kEventShader:
      if (!needs(3)) return false;
      SetRegister(reg::kEventInitiator, at(0) & 0x3F);
      StoreMemory(at(1), at(0) >> 31 ? host_ ? host_->FrameCounter() : frame_ : at(2));
      return true;
    case kEventExtent: {
      if (!needs(2)) return false;
      SetRegister(reg::kEventInitiator, at(0) & 0x3F);
      // Screen area touched by earlier draws, in units of 8 pixels. We report all of it.
      static constexpr uint16_t kExtent[] = {0, 8192 >> 3, 0, 8192 >> 3, 0, 1};
      for (uint32_t i = 0; i < 6; i += 2)
        StoreMemory(((at(1) & ~3u) + i * 2) | 2, uint32_t(kExtent[i]) << 16 | kExtent[i + 1]);
      return true;
    }
    case kSetBinMask:
    case kSetBinSelect:
      if (!needs(2)) return false;
      (opcode == kSetBinMask ? bin_mask_ : bin_select_) = uint64_t(at(0)) << 32 | at(1);
      return true;
    case kBinMaskLow: bin_mask_ = (bin_mask_ & ~0xFFFFFFFFull) | at(0); return true;
    case kBinMaskHigh: bin_mask_ = (bin_mask_ & 0xFFFFFFFFull) | uint64_t(at(0)) << 32; return true;
    case kBinSelectLow: bin_select_ = (bin_select_ & ~0xFFFFFFFFull) | at(0); return true;
    case kBinSelectHigh: bin_select_ = (bin_select_ & 0xFFFFFFFFull) | uint64_t(at(0)) << 32; return true;
    case kSwap:
      if (!needs(4)) return false;
      ++frame_;
      sink_->Swap(at(1), at(2), at(3));
      return true;
    default:
      ++unknown_[opcode];
      return true;
  }
}

}  // namespace nhl::direct
