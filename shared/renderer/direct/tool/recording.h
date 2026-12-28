// Plays one recording through the command reader.
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#include "../command_reader.h"
#include "../trace.h"

struct Recording {
  std::unique_ptr<uint8_t, decltype(&std::free)> owned{nullptr, &std::free};
  uint8_t* memory;
  uint64_t packets = 0;
  double packet_seconds = 0;

  // Guest memory may come from elsewhere, for example from a buffer the GPU can see.
  explicit Recording(uint8_t* guest = nullptr) : memory(guest) {
    if (memory) return;
    owned.reset(static_cast<uint8_t*>(std::calloc(nhl::direct::kMemorySize, 1)));
    memory = owned.get();
  }

  std::function<void(uint32_t address, uint32_t size)> written;
  std::vector<uint32_t> gamma;

  bool Play(const char* path, nhl::direct::CommandReader::Sink* sink) {
    nhl::direct::Trace trace;
    if (!trace.Load(path)) return std::printf("FAIL %s: %s\n", path, trace.error().c_str()), false;
    return Play(trace, sink);
  }
  bool Play(nhl::direct::Trace& trace, nhl::direct::CommandReader::Sink* sink) {
    nhl::direct::CommandReader reader(memory, sink);
    nhl::direct::TraceHandler handler;
    handler.written = written;
    handler.gamma = [&](const uint32_t* table) { gamma.assign(table, table + 256); };
    handler.packet = [&](const uint32_t* packet, uint32_t count) {
      ++packets;
      if (trace.benchmark) return reader.Execute(packet, count);  // It has a cheaper clock of its own.
      const auto start = std::chrono::steady_clock::now();
      const bool ok = reader.Execute(packet, count);
      packet_seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
      return ok;
    };
    handler.registers = [&](uint32_t first, const uint32_t* v, uint32_t n) { reader.SetRegisters(first, v, n); };
    handler.swap = [] {};
    if (!trace.Play(memory, handler)) {
      std::printf("FAIL %s\n", trace.error().c_str());
      return false;
    }
    for (auto [opcode, n] : reader.unknown()) std::printf("FAIL unknown packet 0x%02X, %u times\n", opcode, n);
    return reader.unknown().empty();
  }
};
