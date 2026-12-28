#include "trace.h"

#include <chrono>
#include <cstdio>
#include <cstring>

#include "command_reader.h"

namespace nhl::direct {

bool SnappyUnpack(const uint8_t* in, size_t in_size, uint8_t* out, size_t out_size) {
  const uint8_t* const in_end = in + in_size;
  uint64_t length = 0;
  for (int shift = 0;; shift += 7) {
    if (in == in_end || shift > 28) return false;
    const uint8_t b = *in++;
    length |= uint64_t(b & 0x7F) << shift;
    if (!(b & 0x80)) break;
  }
  if (length != out_size) return false;
  size_t at = 0;
  while (in != in_end) {
    const uint8_t tag = *in++;
    uint32_t size, distance;
    if ((tag & 3) == 0) {
      size = tag >> 2;
      if (size >= 60) {
        const uint32_t extra = size - 59;
        if (size_t(in_end - in) < extra) return false;
        size = 0;
        for (uint32_t i = 0; i < extra; ++i) size |= uint32_t(in[i]) << (8 * i);
        in += extra;
      }
      const uint64_t bytes = uint64_t(size) + 1;
      if (bytes > size_t(in_end - in) || bytes > out_size - at) return false;
      std::memcpy(out + at, in, bytes);
      in += bytes;
      at += bytes;
      continue;
    }
    if ((tag & 3) == 1) {
      if (in == in_end) return false;
      size = ((tag >> 2) & 7) + 4;
      distance = (uint32_t(tag >> 5) << 8) | *in++;
    } else {
      const uint32_t bytes = (tag & 3) == 2 ? 2 : 4;
      if (size_t(in_end - in) < bytes) return false;
      size = (tag >> 2) + 1;
      distance = 0;
      for (uint32_t i = 0; i < bytes; ++i) distance |= uint32_t(in[i]) << (8 * i);
      in += bytes;
    }
    if (!distance || distance > at || size > out_size - at) return false;
    // The source may overlap the output (a repeated pattern), so copy byte by byte.
    for (uint32_t i = 0; i < size; ++i, ++at) out[at] = out[at - distance];
  }
  return at == out_size;
}

bool Trace::Fail(const char* what, size_t offset) {
  char text[160];
  std::snprintf(text, sizeof(text), "%s at file offset %zu", what, offset);
  error_ = text;
  return false;
}

bool Trace::Load(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return Fail("cannot open the recording", 0);
  std::fseek(file, 0, SEEK_END);
  data_.resize(size_t(_ftelli64(file)));
  std::fseek(file, 0, SEEK_SET);
  const bool read = std::fread(data_.data(), 1, data_.size(), file) == data_.size();
  std::fclose(file);
  if (!read) return Fail("cannot read the recording", 0);
  uint32_t version = 0;
  if (data_.size() >= 4) std::memcpy(&version, data_.data(), 4);
  return data_.size() >= 48 && version == 1 ? true : Fail("not a version 1 recording", 0);
}

bool Trace::Play(uint8_t* memory, const TraceHandler& handler) {
  enum : uint32_t {
    kPrimaryStart, kPrimaryEnd, kIndirectStart, kIndirectEnd, kPacketStart, kPacketEnd,
    kMemoryRead, kMemoryWrite, kEdram, kEvent, kRegisters, kGamma,
  };
  size_t at = 48;
  uint32_t head[6];
  // Reads the fields after the type, false when the file ends early.
  auto fields = [&](uint32_t count) {
    if (data_.size() - at < 4 + 4 * size_t(count)) return false;
    std::memcpy(head, data_.data() + at + 4, 4 * size_t(count));
    at += 4 + 4 * size_t(count);
    return true;
  };
  auto unpack = [&](uint32_t encoding, uint32_t packed, uint8_t* out, uint32_t size) {
    if (data_.size() - at < packed) return false;
    const uint8_t* in = data_.data() + at;
    if (benchmark) {
      auto [kept, added] = unpacked_.try_emplace(at);
      at += packed;
      if (added) {
        kept->second.resize(size);
        if (encoding == 1 ? !SnappyUnpack(in, packed, kept->second.data(), size) : packed != size) return false;
        if (encoding == 0) std::memcpy(kept->second.data(), in, size);
      }
      std::memcpy(out, kept->second.data(), size);
      return true;
    }
    at += packed;
    if (encoding == 1) return SnappyUnpack(in, packed, out, size);
    if (encoding != 0 || packed != size) return false;
    std::memcpy(out, in, size);
    return true;
  };
  // An indirect buffer packet holds other packets. They were flattened when recorded, so the outer one is dropped.
  std::vector<uint32_t> packet;
  std::vector<uint32_t> values;
  std::vector<uint8_t> bytes;
  auto store = [&](uint32_t address, const void* data, uint32_t size) {
    if (!size || !std::memcmp(memory + address, data, size)) return;
    std::memcpy(memory + address, data, size);
    if (handler.written) handler.written(address, size);
  };
  bool pending = false, running = false;
  std::chrono::steady_clock::time_point started;
  auto run = [&](bool on) {
    if (!benchmark || on == running) return;
    const auto now = std::chrono::steady_clock::now();
    if (running) packet_seconds += std::chrono::duration<double>(now - started).count();
    running = on;
    started = now;
  };
  while (at < data_.size()) {
    const size_t start = at;
    if (data_.size() - at < 4) return Fail("cut off", start);
    uint32_t type;
    std::memcpy(&type, data_.data() + at, 4);
    run(type != kMemoryRead && type != kMemoryWrite && type != kEdram && type != kRegisters);
    switch (type) {
      case kPrimaryStart:
      case kIndirectStart:
        if (!fields(2) || (data_.size() - at) / 4 < head[1]) return Fail("cut off buffer", start);
        at += size_t(head[1]) * 4;
        break;
      case kPrimaryEnd:
      case kIndirectEnd:
        fields(0);
        break;
      case kPacketStart: {
        if (!fields(2) || (data_.size() - at) / 4 < head[1]) return Fail("cut off packet", start);
        packet.resize(head[1]);
        std::memcpy(packet.data(), data_.data() + at, size_t(head[1]) * 4);
        at += size_t(head[1]) * 4;
        // Packets were in guest memory too, and draws can read vertices that sit between the commands.
        const uint32_t base = head[0] & kMemoryMask;
        if (packet.size() * 4 > kMemorySize - base) return Fail("packet outside guest RAM", start);
        store(base, packet.data(), uint32_t(packet.size() * 4));
        pending = true;
      } break;
      case kPacketEnd:
        fields(0);
        if (pending && !handler.packet(packet.data(), uint32_t(packet.size())))
          return Fail("packet rejected", start);
        pending = false;
        break;
      case kMemoryRead: {
        if (!fields(4)) return Fail("cut off memory", start);
        const uint32_t base = head[0] & kMemoryMask, size = head[3];
        if (size > kMemorySize - base) return Fail("memory outside guest RAM", start);
        bytes.resize(size);
        if (!unpack(head[1], head[2], bytes.data(), size)) return Fail("damaged memory", start);
        store(base, bytes.data(), size);
      } break;
      case kMemoryWrite:
        // The command reader does the same write itself.
        if (!fields(4) || data_.size() - at < head[2]) return Fail("cut off memory", start);
        at += head[2];
        break;
      case kEdram:
        // Render target contents from before the recording. The first frame is drawn without them.
        if (!fields(2) || data_.size() - at < head[1]) return Fail("cut off EDRAM", start);
        at += head[1];
        break;
      case kEvent:
        if (!fields(1)) return Fail("cut off event", start);
        if (head[0] == 0) handler.swap();
        break;
      case kRegisters:
        if (!fields(5)) return Fail("cut off registers", start);
        if (head[0] > kRegisterCount || head[1] > kRegisterCount - head[0]) return Fail("bad registers", start);
        values.resize(head[1]);
        if (!unpack(head[3], head[4], reinterpret_cast<uint8_t*>(values.data()), head[1] * 4))
          return Fail("damaged registers", start);
        handler.registers(head[0], values.data(), uint32_t(values.size()));
        break;
      case kGamma:
        if (!fields(3) || data_.size() - at < head[2]) return Fail("cut off gamma ramp", start);
        bytes.resize(256 * 4 + 3 * 128 * 4);
        if (!unpack(head[1], head[2], bytes.data(), uint32_t(bytes.size()))) return Fail("damaged gamma ramp", start);
        if (handler.gamma) handler.gamma(reinterpret_cast<const uint32_t*>(bytes.data()));
        break;
      default:
        return Fail("unknown record", start);
    }
  }
  run(false);
  return true;
}

}  // namespace nhl::direct
