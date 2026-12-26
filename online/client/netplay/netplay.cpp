// Lockstep netplay transport + frame sync. See netplay.h for the model.

#ifdef __APPLE__
#include "shared/app/macos/netplay.h"
#include "shared/app/macos/social.h"
#include <rex/logging.h>
using SOCKET = int;
constexpr int INVALID_SOCKET = -1;
static uint32_t GetCurrentThreadId() { return pthread_mach_thread_np(pthread_self()); }
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// winsock2 must precede any <windows.h> pulled in by the SDK headers.
#include <winsock2.h>
#include <ws2tcpip.h>

#endif
#include "online/client/netplay/netplay.h"
#include "shared/input/pad_tuning.h"
#include "shared/input/menu_kbm.h"
#include "online/client/diagnostics/probe.h"

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

// rexruntime doesn't export xxHash; compile the (header-only capable) impl here.
#define XXH_INLINE_ALL
#include <xxhash.h>

#ifndef __APPLE__
#include <rex/chrono/clock.h>
#include <rex/graphics/graphics_system.h>
#include <rex/ui/presenter.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "tools/replay/src/image_dump.h"
#include "shared/renderer/core/nhl_input_gate.h"

#endif
namespace nhl::netplay {
namespace {

constexpr uint32_t kMagic = 0x4E484C4E;  // 'NHLN'
constexpr uint8_t kProtocolVersion = 3;
constexpr uint16_t kDefaultPort = 47700;
constexpr uint32_t kRing = 256;          // frames of input history kept per slot
constexpr uint32_t kMaxWindow = 32;      // frames resent per INPUT packet
constexpr uint32_t kHashRing = 64;

constexpr uint32_t kXErrorSuccess = 0x0;
constexpr uint32_t kXErrorDeviceNotConnected = 0x48F;

enum PacketType : uint8_t {
  kHello = 1,     // guest -> host: {u64 guest_ticks}
  kHelloAck = 2,  // host -> guest: {u8 delay, u32 hash_every, u64 time_base, u64 clock_base}
  kInput = 3,     // {u32 first_frame, u8 count, u32 ack, Pad[count]}
  kHash = 4,      // {u32 frame, u64 hash}
  kBye = 5,
  kSimHash = 7,  // live tick and pointer-free state hash, repeated until the next sample
  kSimPad = 6,   // optional v3 extension: slot, count, first tick, 12 bytes per tick
};

// Host-endian pad; the guest X_INPUT_GAMEPAD is big-endian.
#pragma pack(push, 1)
struct Pad {
  uint16_t buttons;
  uint8_t left_trigger;
  uint8_t right_trigger;
  int16_t thumb_lx;
  int16_t thumb_ly;
  int16_t thumb_rx;
  int16_t thumb_ry;
};
struct Header {
  uint32_t magic;
  uint8_t version;
  uint8_t type;
};
#pragma pack(pop)
static_assert(sizeof(Pad) == 12);

enum class Role { kOff, kHost, kGuest };

// Guest clock while netplay is active (rex::chrono::Clock tick source).
// Host time drives the clock until the handshake; from then on both peers use
// clock_base + frame * ticks_per_frame, with clock_base >= both peers' clocks
// at sync so time never runs backwards on either side.
//   kStrict: time advances only at frame boundaries (fully deterministic).
//   kQuantized (default): inside a frame time advances in whole vblanks of
//            real time, capped at one frame. The guest presents once its
//            vblank-time check sees a full frame elapsed (as on hardware, so
//            30 fps stays 30 fps), while each frame starts at the same value
//            on both peers.
//   kLoose:  also advances with host time inside a frame, capped one tick short
//            of the next boundary - for code that busy-waits on the clock.
enum class ClockMode { kOff, kStrict, kQuantized, kLoose };

struct State {
  Role role = Role::kOff;
  SOCKET sock = INVALID_SOCKET;
  sockaddr_in peer{};
  bool peer_known = false;
  bool simulation_pads = false;
  bool connected = false;
  std::atomic<bool> peer_gone{false};

  uint32_t delay = 3;
  uint32_t hash_every = 60;

  ClockMode clock_mode = ClockMode::kQuantized;
  uint32_t fps = 30;
  uint32_t rng_seed = 0;
  std::atomic<bool> synced{false};
  uint64_t ticks_per_frame = 0;
  uint64_t ticks_per_vblank = 0;  // 60 Hz
  uint64_t clock_base = 0;
  std::atomic<uint64_t> frame_start_host_tick{0};
  // Host thread that calls VdSwap (the guest's present/limiter thread). Only it
  // sees time advance inside a frame; every other thread reads the frame start.
  std::atomic<uint32_t> frame_thread{0};

  // inputs[slot][frame % kRing] is valid when tag[slot][...] == frame + 1.
  std::array<std::array<Pad, kRing>, 2> inputs{};
  std::array<std::array<uint32_t, kRing>, 2> tag{};
  uint32_t local_slot = 0;
  uint32_t remote_slot = 1;
  uint32_t peer_ack = 0;  // peer has all our frames < peer_ack

  // Frame the guest is currently simulating; read by GetState from any thread.
  std::atomic<uint32_t> frame{0};

  struct HashEntry {
    uint32_t frame = 0;
    uint64_t local = 0, remote = 0;
    bool have_local = false, have_remote = false, reported = false;
  };
  std::array<HashEntry, kHashRing> hashes{};
  uint32_t desyncs = 0;
};

State g;
static std::atomic<bool> stopping{false};
std::once_flag g_init_once;
// Guards everything in g except `frame`; GetState only reads input slots for
// frames that OnFrame already finalized (published via the release store).
std::mutex g_mu;

uint64_t NetplayGuestTicks();

uint32_t EnvU32(const char* name, uint32_t def) {
  const char* v = std::getenv(name);
  return (v && *v) ? static_cast<uint32_t>(std::strtoul(v, nullptr, 10)) : def;
}

bool IsValid(uint32_t slot, uint32_t frame) {
  return g.tag[slot][frame % kRing] == frame + 1;
}

void Store(uint32_t slot, uint32_t frame, const Pad& pad) {
  g.inputs[slot][frame % kRing] = pad;
  g.tag[slot][frame % kRing] = frame + 1;
}

void SendRaw(uint8_t type, const void* payload, size_t len) {
  if (!g.peer_known) return;
  uint8_t buf[512];
  Header h{kMagic, kProtocolVersion, type};
  std::memcpy(buf, &h, sizeof(h));
  if (len) std::memcpy(buf + sizeof(h), payload, len);
  sendto(g.sock, reinterpret_cast<const char*>(buf), int(sizeof(h) + len), 0,
         reinterpret_cast<const sockaddr*>(&g.peer), sizeof(g.peer));
}

// Only the frame thread touches the socket. The simulation publishes each
// active slot to a short rolling window. Send previous records again to
// cover packet loss. Both machines consume the same delayed host record.
constexpr uint32_t kLead = 12;
constexpr uint32_t kHistory = 512;
constexpr uint32_t kRepeat = 24;
constexpr uint8_t kCapability[] = {'P','A','D','1'};
struct GamePad {
  uint32_t tick = 0;
  uint8_t bytes[12]{};
};
struct SimSlot {
  GamePad records[kHistory]{};
  uint32_t newest = 0;
  bool initialized = false;
  uint8_t initial[12]{};
};
std::mutex sim_mutex;
std::array<SimSlot, 12> sim_slots;
uint32_t sim_tick = 0;
bool live_tick = false;

// A shared video frame can correspond to different simulation steps after
// loading. Compare the first live step, then every 120 live steps, keyed
// by the simulation rather than the window swap counter.
constexpr uint32_t kSamplePeriod = 120;
std::array<State::HashEntry, 4> samples;
std::atomic_bool diverged{false};
uint32_t latest_sample = 0;

void RecordSample(uint32_t tick, uint64_t hash, bool local) {
  auto& entry = samples[(tick / kSamplePeriod) % samples.size()];
  if (entry.frame > tick) return;
  if (entry.frame != tick) entry = State::HashEntry{tick};
  if (local) {
    entry.have_local = true;
    entry.local = hash;
    latest_sample = tick;
  } else {
    entry.have_remote = true;
    entry.remote = hash;
  }
  if (!entry.have_local || !entry.have_remote || entry.reported) return;
  entry.reported = true;
  if (entry.local != entry.remote) {
    REXLOG_ERROR("[netplay] DESYNC at live tick {}: local={:016x} peer={:016x}", tick, entry.local, entry.remote);
    diverged.store(true);
  } else {
    REXLOG_INFO("[netplay] live tick {} confirmed ({:016x})", tick, hash);
  }
}

void SendSimulationPads() {
  if (!g.simulation_pads) return;
  std::lock_guard lock(sim_mutex);
  if (latest_sample) {
    const auto& sample = samples[(latest_sample / kSamplePeriod) % samples.size()];
    uint8_t packet[12];
    std::memcpy(packet, &latest_sample, 4);
    std::memcpy(packet + 4, &sample.local, 8);
    SendRaw(kSimHash, packet, sizeof(packet));
  }
  if (g.role != Role::kHost) return;
  for (size_t i = 0; i < sim_slots.size(); ++i) {
    const auto& slot = sim_slots[i];
    if (!slot.newest || slot.newest + kRepeat < sim_tick) continue;
    uint8_t packet[6 + kRepeat * 12];
    packet[0] = uint8_t(i);
    uint32_t first = slot.newest;
    while (first > 1 && slot.newest - first + 1 < kRepeat &&
           slot.records[(first - 1) % kHistory].tick == first - 1) --first;
    packet[1] = uint8_t(slot.newest - first + 1);
    std::memcpy(packet + 2, &first, 4);
    for (unsigned j = 0; j < packet[1]; ++j)
      std::memcpy(packet + 6 + j * 12, slot.records[(first + j) % kHistory].bytes, 12);
    SendRaw(kSimPad, packet, 6 + packet[1] * 12);
  }
}

void ReceiveSimulationPads(const uint8_t* data, int size) {
  if (g.role != Role::kGuest || !g.simulation_pads || size < 6 ||
      data[0] >= sim_slots.size() || data[1] > kRepeat || size != 6 + data[1] * 12) return;
  uint32_t first;
  std::memcpy(&first, data + 2, 4);
  std::lock_guard lock(sim_mutex);
  auto& slot = sim_slots[data[0]];
  for (unsigned j = 0; j < data[1]; ++j) {
    const uint32_t tick = first + j;
    if (!tick || (tick < sim_tick && sim_tick - tick > kLead) || tick > sim_tick + kHistory / 2) continue;
    auto& pad = slot.records[tick % kHistory];
    if (pad.tick == tick) continue;
    pad.tick = tick;
    std::memcpy(pad.bytes, data + 6 + j * 12, 12);
  }
}

// Highest frame F such that we hold every remote frame < F.
uint32_t RemoteContiguous() {
  uint32_t f = g.frame.load(std::memory_order_relaxed);
  while (IsValid(g.remote_slot, f)) ++f;
  return f;
}

void SendInputs(uint32_t newest) {
  uint32_t first = std::min(g.peer_ack, newest + 1);
  if (newest + 1 - first > kMaxWindow) first = newest + 1 - kMaxWindow;
  uint8_t count = static_cast<uint8_t>(newest + 1 - first);
  uint8_t payload[9 + kMaxWindow * sizeof(Pad)];
  uint32_t ack = RemoteContiguous();
  std::memcpy(payload, &first, 4);
  payload[4] = count;
  std::memcpy(payload + 5, &ack, 4);
  for (uint32_t i = 0; i < count; ++i) {
    std::memcpy(payload + 9 + i * sizeof(Pad), &g.inputs[g.local_slot][(first + i) % kRing],
                sizeof(Pad));
  }
  SendRaw(kInput, payload, 9 + count * sizeof(Pad));
  SendSimulationPads();
}

void CheckHash(State::HashEntry& e) {
  if (!e.have_local || !e.have_remote || e.reported) return;
  e.reported = true;
  if (e.local != e.remote) {
    ++g.desyncs;
    REXLOG_ERROR("[netplay] DESYNC at frame {}: local={:016x} remote={:016x} (total {})",
                 e.frame, e.local, e.remote, g.desyncs);
  } else if ((e.frame / g.hash_every) % 10 == 0) {
    REXLOG_INFO("[netplay] frame {} in sync ({:016x})", e.frame, e.local);
  }
}

void HandlePacket(const uint8_t* buf, int len, const sockaddr_in& from) {
  if (len < int(sizeof(Header))) return;
  Header h;
  std::memcpy(&h, buf, sizeof(h));
  if (h.magic != kMagic) return;
  if (h.version != kProtocolVersion) {
    REXLOG_ERROR("[netplay] peer protocol v{} != ours v{}; ignoring", h.version,
                 kProtocolVersion);
    return;
  }
  // Only the established peer may talk to us once connected.
  if ((g.connected || g.role == Role::kGuest) && (from.sin_addr.s_addr != g.peer.sin_addr.s_addr ||
                      from.sin_port != g.peer.sin_port)) {
    return;
  }
  if (!g.connected && h.type != kHello && h.type != kHelloAck) return;
  const uint8_t* p = buf + sizeof(Header);
  int n = len - int(sizeof(Header));

  switch (h.type) {
    case kHello:
      if (g.role != Role::kHost || n < 8) return;
      g.peer = from;
      g.peer_known = true;
      if (!g.connected) {
        g.simulation_pads = n >= 12 && !std::memcmp(p + 8, kCapability, 4);
        uint64_t guest_ticks;
        std::memcpy(&guest_ticks, p, 8);
        g.clock_base = std::max(rex::chrono::Clock::QueryGuestTickCount(), guest_ticks) +
                       g.ticks_per_frame;
        char ip[64];
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        REXLOG_INFO("[netplay] guest connected from {}:{}", ip, ntohs(from.sin_port));
      }
      g.connected = true;
      {
        uint8_t ack[25];
        ack[0] = static_cast<uint8_t>(g.delay);
        std::memcpy(ack + 1, &g.hash_every, 4);
        uint64_t base = rex::chrono::Clock::guest_system_time_base();
        std::memcpy(ack + 5, &base, 8);
        std::memcpy(ack + 13, &g.clock_base, 8);
        std::memcpy(ack + 21, kCapability, 4);
        SendRaw(kHelloAck, ack, g.simulation_pads ? 25 : 21);
      }
      break;
    case kHelloAck:
      if (g.role != Role::kGuest || n < 21 || p[0] >= kRing / 4) return;
      if (!g.connected) {
        g.simulation_pads = n >= 25 && !std::memcmp(p + 21, kCapability, 4);
        g.delay = p[0];
        std::memcpy(&g.hash_every, p + 1, 4);
        // Same wall-clock base as the host, so guest dates/times match too.
        uint64_t base;
        std::memcpy(&base, p + 5, 8);
        rex::chrono::Clock::set_guest_system_time_base(base);
        std::memcpy(&g.clock_base, p + 13, 8);
        REXLOG_INFO("[netplay] connected to host (delay={} hash_every={})", g.delay,
                    g.hash_every);
      }
      g.connected = true;
      break;
    case kSimHash: {
      if (!g.simulation_pads || n != 12) return;
      uint32_t tick;
      uint64_t hash;
      std::memcpy(&tick, p, 4);
      std::memcpy(&hash, p + 4, 8);
      std::lock_guard lock(sim_mutex);
      if (tick % kSamplePeriod == 1 && tick <= sim_tick + kSamplePeriod)
        RecordSample(tick, hash, false);
      break;
    }
    case kSimPad: return ReceiveSimulationPads(p, n);
    case kInput: {
      if (n < 9) return;
      uint32_t first, ack;
      std::memcpy(&first, p, 4);
      uint8_t count = p[4];
      std::memcpy(&ack, p + 5, 4);
      if (count > kMaxWindow || n < int(9 + count * sizeof(Pad))) return;
      if (ack > g.peer_ack && ack <= g.frame.load() + g.delay + 2) g.peer_ack = ack;
      uint32_t now = g.frame.load(std::memory_order_relaxed);
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t f = first + i;
        // Ignore anything outside the live window (stale or impossibly far ahead).
        if (f < now || f >= now + kRing / 2 || IsValid(g.remote_slot, f)) continue;
        Pad pad;
        std::memcpy(&pad, p + 9 + i * sizeof(Pad), sizeof(Pad));
        Store(g.remote_slot, f, pad);
      }
      break;
    }
    case kHash: {
      if (n < 12 || !g.hash_every) return;
      uint32_t f;
      uint64_t hv;
      std::memcpy(&f, p, 4);
      std::memcpy(&hv, p + 4, 8);
      auto& e = g.hashes[(f / std::max(1u, g.hash_every)) % kHashRing];
      if (e.frame != f) e = State::HashEntry{f};
      e.remote = hv;
      e.have_remote = true;
      CheckHash(e);
      break;
    }
    case kBye:
      REXLOG_WARN("[netplay] peer left the session");
      g.peer_gone = true;
      break;
  }
}

// Drains the socket, waiting up to timeout_ms for the first datagram.
void Pump(int timeout_ms) {
  fd_set rs;
  FD_ZERO(&rs);
  FD_SET(g.sock, &rs);
  timeval tv{0, timeout_ms * 1000};
#ifdef __APPLE__
  if (select(g.sock + 1, &rs, nullptr, nullptr, &tv) <= 0) return;
#else
  if (select(0, &rs, nullptr, nullptr, &tv) <= 0) return;
#endif
  // Give input and shutdown a turn even on a continuously busy socket.
  for (int budget = 128; budget > 0; --budget) {
    uint8_t buf[1500];
    sockaddr_in from{};
#ifdef __APPLE__
    socklen_t fl = sizeof(from);
#else
    int fl = sizeof(from);
#endif
    int len = recvfrom(g.sock, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                       reinterpret_cast<sockaddr*>(&from), &fl);
#ifdef __APPLE__
    if (len < 0) {
      if (errno == EINTR) continue;
      return;
    }
#else
    if (len == SOCKET_ERROR) {
      // WSAECONNRESET = ICMP port-unreachable from a previous send; harmless.
      if (WSAGetLastError() == WSAECONNRESET) continue;
      return;
    }
#endif
    HandlePacket(buf, len, from);
  }
}

struct Range {
  uint64_t begin, end;
};

// "begin-end[,begin-end...]" in hex guest addresses.
std::vector<Range> ParseRanges(const char* spec) {
  std::vector<Range> out;
  std::string s(spec);
  size_t pos = 0;
  while (pos < s.size()) {
    size_t comma = s.find(',', pos);
    std::string item = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
    size_t dash = item.find('-');
    if (dash != std::string::npos) {
      uint64_t b = std::strtoull(item.substr(0, dash).c_str(), nullptr, 16);
      uint64_t e = std::strtoull(item.substr(dash + 1).c_str(), nullptr, 16);
      if (e > b) out.push_back({b, e});
    }
    if (comma == std::string::npos) break;
    pos = comma + 1;
  }
  return out;
}

// Default hash coverage: all committed guest memory except the thread stacks
// (0x70000000-0x7FFFFFFF: per-thread scratch, differs between runs without
// affecting the simulation). 0xC0000000+ re-views physical memory already
// covered through 0xA0000000+.
const std::vector<Range>& HashRanges() {
  static const std::vector<Range> ranges = [] {
    const char* spec = std::getenv("NHL_NETPLAY_HASH_RANGES");
    auto r = ParseRanges(spec && *spec ? spec : "00010000-70000000,80000000-C0000000");
    if (r.empty()) REXLOG_ERROR("[netplay] NHL_NETPLAY_HASH_RANGES parsed to nothing");
    return r;
  }();
  return ranges;
}

// Hash of all committed, readable guest pages in [begin, end). Optionally
// dumps per-64KiB hashes so two sides' dumps can be diffed to locate
// divergence.
void HashRange(XXH3_state_t* st, uint64_t begin, uint64_t end, FILE* dump) {
#ifdef __APPLE__
  constexpr uint32_t chunk = 64 * 1024;
  auto* memory = REX_GUEST_MEMORY();
  for (uint64_t addr = begin; addr < end && addr < (1ull << 32); addr += chunk) {
    auto bytes = memory->GetReadOnlySpan(uint32_t(addr), uint32_t(std::min<uint64_t>(end - addr, chunk)));
    if (!bytes) continue;
    XXH3_64bits_update(st, bytes->data(), bytes->size());
    if (dump) std::fprintf(dump, "%08llx %016llx\n", (unsigned long long)addr,
                          (unsigned long long)XXH3_64bits(bytes->data(), bytes->size()));
  }
#else
  auto* mem = REX_KERNEL_STATE()->memory();
  uint8_t* base = mem->virtual_membase();
  constexpr uint32_t kChunk = 64 * 1024;
  uint64_t addr = begin;
  while (addr < end) {
    auto* heap = mem->LookupHeap(static_cast<uint32_t>(addr));
    rex::memory::HeapAllocationInfo info{};
    if (!heap || !heap->QueryRegionInfo(static_cast<uint32_t>(addr), &info) ||
        info.region_size == 0) {
      addr += kChunk;
      continue;
    }
    uint64_t region_end = uint64_t(info.base_address) + info.region_size;
    if (region_end <= addr) region_end = addr + kChunk;
    bool readable = (info.state & rex::memory::kMemoryAllocationCommit) &&
                    (info.protect & rex::memory::kMemoryProtectRead);
    if (readable) {
      for (uint64_t a = addr; a < region_end && a < end; a += kChunk) {
        uint32_t len = static_cast<uint32_t>(std::min<uint64_t>(kChunk, region_end - a));
        const uint8_t* host = base + a;
        XXH3_64bits_update(st, host, len);
        if (dump) std::fprintf(dump, "%08llx %016llx\n", (unsigned long long)a,
                               (unsigned long long)XXH3_64bits(host, len));
      }
    }
    addr = region_end;
  }
#endif

}

uint64_t HashGuestMemory(FILE* dump) {
  XXH3_state_t* st = XXH3_createState();
  XXH3_64bits_reset(st);
  for (const Range& r : HashRanges()) HashRange(st, r.begin, r.end, dump);
  uint64_t h = XXH3_64bits_digest(st);
  XXH3_freeState(st);
  return h;
}

// NHL_NETPLAY_RAW=begin-end[,...]: raw guest bytes of those ranges, appended
// back to back, for byte-level host/guest diffs (tools/re/netplay_page_diff.py
// --raw). The caller must keep the ranges inside committed memory.
void DumpRaw(uint32_t frame) {
  static const std::vector<Range> ranges = [] {
    const char* spec = std::getenv("NHL_NETPLAY_RAW");
    return spec && *spec ? ParseRanges(spec) : std::vector<Range>{};
  }();
  if (ranges.empty()) return;
  char name[96];
  std::snprintf(name, sizeof(name), "netplay_raw_%06u_%s.bin", frame,
                g.role == Role::kHost ? "host" : "guest");
  FILE* f = std::fopen(name, "wb");
  if (!f) return;
#ifdef __APPLE__
  uint8_t* base = membase;
#else
  uint8_t* base = REX_KERNEL_STATE()->memory()->virtual_membase();
#endif
  for (const Range& r : ranges) std::fwrite(base + r.begin, 1, size_t(r.end - r.begin), f);
  std::fclose(f);
}

void DoHashCheck(uint32_t frame) {
  FILE* dump = nullptr;
  if (std::getenv("NHL_NETPLAY_DUMP")) {
    char name[96];
    std::snprintf(name, sizeof(name), "netplay_pages_%06u_%s.txt", frame,
                  g.role == Role::kHost ? "host" : "guest");
    dump = std::fopen(name, "w");
  }
  uint64_t h = HashGuestMemory(dump);
  if (dump) {
    std::fclose(dump);
    char name[96];
    std::snprintf(name, sizeof(name), "netplay_rng_%06u_%s.txt", frame,
                  g.role == Role::kHost ? "host" : "guest");
    if (FILE* rng = std::fopen(name, "w")) {
      DumpRngCallers(rng);
      std::fclose(rng);
    }
  }
  DumpRaw(frame);
  auto& e = g.hashes[(frame / g.hash_every) % kHashRing];
  if (e.frame != frame) e = State::HashEntry{frame};
  e.local = h;
  e.have_local = true;
  uint8_t payload[12];
  std::memcpy(payload, &frame, 4);
  std::memcpy(payload + 4, &h, 8);
  SendRaw(kHash, payload, sizeof(payload));
  CheckHash(e);
}

Pad SampleController();

// NHL_NETPLAY_SHOT_EVERY=<n>: every n frames, write the game's presented image
// (not the desktop) to netplay_shot_<frame>_<side>.png, so the two peers'
// pictures can be compared at the same lockstep frame.
void MaybeCaptureFrame(uint32_t frame) {
#ifndef __APPLE__
  static const uint32_t every = EnvU32("NHL_NETPLAY_SHOT_EVERY", 0);
  if (!every || frame % every) return;
  auto* gs = static_cast<rex::graphics::GraphicsSystem*>(
      REX_KERNEL_STATE()->emulator()->graphics_system());
  auto* presenter = gs ? gs->presenter() : nullptr;
  rex::ui::RawImage img;
  if (!presenter || !presenter->CaptureGuestOutput(img) || !img.width || !img.height) return;
  std::vector<uint8_t> rgba(size_t(img.width) * img.height * 4);
  for (uint32_t y = 0; y < img.height; ++y) {
    for (uint32_t x = 0; x < img.width; ++x) {
      const uint8_t* src = img.data.data() + size_t(y) * img.stride + x * 4;
      uint8_t* dst = rgba.data() + (size_t(y) * img.width + x) * 4;
      dst[0] = src[0];
      dst[1] = src[1];
      dst[2] = src[2];
      dst[3] = 255;
    }
  }
  char name[96];
  std::snprintf(name, sizeof(name), "netplay_shot_%06u_%s.png", frame,
                g.role == Role::kHost ? "host" : "guest");
  nhl::replay::WritePng(name, img.width, img.height, rgba.data());
#endif

}

// Input recording / replay, so a play session can be re-run on both peers
// without a person at the controller:
//   NHL_NETPLAY_RECORD=<file>     append "frame buttons lt rt lx ly rx ry" per frame
//   NHL_NETPLAY_PAD=replay:<file> feed a recording instead of the controller
//   NHL_NETPLAY_PAD=none          idle pad (same-PC tests: one physical controller)
struct PadSource {
  enum Kind { kController, kNone, kReplay } kind = kController;
  std::vector<std::pair<uint32_t, Pad>> replay;  // sorted by frame
  FILE* record = nullptr;
};

const PadSource& LocalPadSource() {
  static PadSource src = [] {
    PadSource s;
    const char* v = std::getenv("NHL_NETPLAY_PAD");
    std::string mode = v ? v : "";
    if (mode == "none") {
      s.kind = PadSource::kNone;
    } else if (mode.rfind("replay:", 0) == 0) {
      s.kind = PadSource::kReplay;
      if (FILE* f = std::fopen(mode.substr(7).c_str(), "r")) {
        unsigned fr, b, lt, rt;
        int lx, ly, rx, ry;
        while (std::fscanf(f, "%u %x %u %u %d %d %d %d", &fr, &b, &lt, &rt, &lx, &ly, &rx, &ry) ==
               8) {
          s.replay.push_back({fr, Pad{uint16_t(b), uint8_t(lt), uint8_t(rt), int16_t(lx),
                                      int16_t(ly), int16_t(rx), int16_t(ry)}});
        }
        std::fclose(f);
        REXLOG_INFO("[netplay] replaying {} recorded frames from {}", s.replay.size(),
                    mode.substr(7));
      } else {
        REXLOG_ERROR("[netplay] cannot open replay file {}", mode.substr(7));
      }
    }
    if (const char* rec = std::getenv("NHL_NETPLAY_RECORD"); rec && *rec) {
      s.record = std::fopen(rec, "w");
      REXLOG_INFO("[netplay] recording local input to {}", rec);
    }
    return s;
  }();
  return src;
}

Pad SampleLocalPad(uint32_t frame) {
  const PadSource& src = LocalPadSource();
  Pad pad{};
  if (src.kind == PadSource::kReplay) {
    auto it = std::lower_bound(src.replay.begin(), src.replay.end(), frame,
                               [](const auto& e, uint32_t f) { return e.first < f; });
    if (it != src.replay.end() && it->first == frame) pad = it->second;
  } else if (src.kind == PadSource::kController) {
    pad = SampleController();
  }
  if (src.record) {
    std::fprintf(src.record, "%u %04x %u %u %d %d %d %d\n", frame, pad.buttons, pad.left_trigger,
                 pad.right_trigger, pad.thumb_lx, pad.thumb_ly, pad.thumb_rx, pad.thumb_ry);
    if (frame % 300 == 0) std::fflush(src.record);
  }
  return pad;
}

Pad SampleController() {
  Pad pad{};
#ifdef __APPLE__
  // Neutralize only the local pad before lockstep sends it to both players.
  if (input && !nhl::social::Capturing() && !nhl::menu_kbm::editing_keys) {
    rex::input::X_INPUT_STATE st{};
    auto& gp = st.gamepad;
    uint32_t result = kXErrorDeviceNotConnected;
    if (const auto reading = input->GetState(0)) {
      const auto& s = reading->state;
      gp.buttons = s.buttons;
      gp.left_trigger = s.left_trigger;
      gp.right_trigger = s.right_trigger;
      gp.thumb_lx = s.thumb_lx;
      gp.thumb_ly = s.thumb_ly;
      gp.thumb_rx = s.thumb_rx;
      gp.thumb_ry = s.thumb_ry;
      nhl::pad_tuning::Apply(0, &st);
      result = kXErrorSuccess;
    }
    nhl::menu_kbm::Apply(0, &result, &st);
    if (result == kXErrorSuccess) {
      pad = {gp.buttons, gp.left_trigger, gp.right_trigger, gp.thumb_lx, gp.thumb_ly,
             gp.thumb_rx, gp.thumb_ry};
    }
  }
#else
  auto* is = static_cast<rex::input::InputSystem*>(
      REX_KERNEL_STATE()->emulator()->input_system());
  rex::input::X_INPUT_STATE st{};
  uint32_t result = is ? is->GetState(0, &st) : kXErrorDeviceNotConnected;
  if (result == kXErrorSuccess) nhl::pad_tuning::Apply(0, &st);
  // Merge only into the local sample before recording and sending it. Both peers
  // must read the same stream, even if one player's overlay is open.
  if (!nhl::g_block_guest_input.load() && !nhl::g_chat_typing.load())
    nhl::menu_kbm::Apply(0, &result, &st);
  if (result == kXErrorSuccess) {
    pad.buttons = st.gamepad.buttons;
    pad.left_trigger = st.gamepad.left_trigger;
    pad.right_trigger = st.gamepad.right_trigger;
    pad.thumb_lx = st.gamepad.thumb_lx;
    pad.thumb_ly = st.gamepad.thumb_ly;
    pad.thumb_rx = st.gamepad.thumb_rx;
    pad.thumb_ry = st.gamepad.thumb_ry;
  }
#endif
  return pad;
}

// Guest RNGs seeded from the clock during boot, i.e. before the peers connect
// and the virtual clock engages, so each side starts from a different state.
// At sync both sides re-seed them with the shared value. Add entries as the
// desync tooling (tools/re/netplay_page_diff.py + tools/re/find_global_refs.py)
// finds more.
struct GuestRng {
  const char* name;
  uint32_t state;              // guest address of the state words
  uint32_t seed_offsets[6];    // state[i] = seed + seed_offsets[i]
};
constexpr GuestRng kGuestRngs[] = {
    // Seeded by sub_82775F68(seed) from sub_828B0720 with a system-time word;
    // drawn by sub_82775F58 -> sub_82775E30 (36 call sites).
    {"main", 0x83B3A88C,
     {0xF22D0E56, 0x883126E9, 0xC624DD2F, 0x0702C49C, 0x9E353F7D, 0x6FDF3B64}},
};

void ReseedGuestRngs(uint32_t seed, bool log = true) {
#ifdef __APPLE__
  uint8_t* base = membase;
#else
  uint8_t* base = REX_KERNEL_STATE()->memory()->virtual_membase();
#endif
  for (const GuestRng& rng : kGuestRngs) {
    for (uint32_t i = 0; i < 6; ++i) {
      uint32_t be = std::byteswap(seed + rng.seed_offsets[i]);
      std::memcpy(base + rng.state + i * 4, &be, 4);
    }
    if (log) REXLOG_INFO("[netplay] re-seeded guest RNG '{}' at {:08X}", rng.name, rng.state);
  }
}

// Must run after runtime setup: the SDK retunes the guest tick frequency to the
// console's 50 MHz timebase there, after netplay::Init has already run.
void ComputeClockConstants() {
  const uint64_t freq = rex::chrono::Clock::guest_tick_frequency();
  g.ticks_per_vblank = std::max<uint64_t>(1, freq / 60);
  // A whole number of vblanks per frame (30 fps = 2), so the vblank-stepped
  // quantized clock lands exactly on the frame length.
  g.ticks_per_frame = g.ticks_per_vblank * std::max(1u, 60u / g.fps);
  REXLOG_INFO("[netplay] guest timebase {} Hz, {} ticks/frame", freq, g.ticks_per_frame);
}

void Handshake() {
  ComputeClockConstants();
  REXLOG_INFO("[netplay] waiting for {}...", g.role == Role::kHost ? "a guest" : "the host");
  auto last_log = std::chrono::steady_clock::now();
  const auto begin = last_log;
  while (!g.connected && !stopping.load()) {
    if (std::chrono::steady_clock::now() - begin > std::chrono::seconds(90)) {
      REXLOG_ERROR("[netplay] connection timed out");
      stopping.store(true);
      return;
    }
    if (g.role == Role::kGuest) {
      uint64_t ticks = rex::chrono::Clock::QueryGuestTickCount();
      uint8_t hello[12];
      std::memcpy(hello, &ticks, 8);
      std::memcpy(hello + 8, kCapability, 4);
      SendRaw(kHello, hello, sizeof(hello));
    }
    Pump(100);
    auto now = std::chrono::steady_clock::now();
    if (now - last_log > std::chrono::seconds(5)) {
      REXLOG_INFO("[netplay] still waiting for peer...");
      last_log = now;
    }
  }
  if (!g.connected) return;
  if (g.clock_mode != ClockMode::kOff) {
    g.frame_start_host_tick.store(rex::chrono::Clock::QueryHostTickCount());
    rex::chrono::Clock::set_guest_tick_source(&NetplayGuestTicks);
    REXLOG_INFO("[netplay] virtual guest clock engaged at tick {} (time base {:016X}, "
                "system time {:016X})",
                g.clock_base, rex::chrono::Clock::guest_system_time_base(),
                rex::chrono::Clock::QueryGuestSystemTime());
  }
  // clock_base is chosen by the host and identical on both sides.
  g.rng_seed = static_cast<uint32_t>(g.clock_base) ^ static_cast<uint32_t>(g.clock_base >> 32);
  REXLOG_INFO("[netplay] simulation pad sync {}", g.simulation_pads ? "on" : "unavailable");
  g.synced.store(true, std::memory_order_release);
  ReseedGuestRngs(g.rng_seed);
  // Frames [0, delay] have no sampled input yet: both sides start neutral.
  for (uint32_t f = 0; f <= g.delay; ++f) {
    Store(0, f, Pad{});
    Store(1, f, Pad{});
  }
}

uint64_t NetplayGuestTicks() {
  const uint64_t f = g.frame.load(std::memory_order_acquire);
  const uint64_t tpf = g.ticks_per_frame;
  // Frames are tpf+1 apart so the quantized mode's upper level (base + tpf)
  // stays below the next frame's base: time never runs backwards.
  const uint64_t base = g.clock_base + f * (tpf + 1);
  if (g.clock_mode == ClockMode::kStrict) return base;
  // Off the present thread, reads land at arbitrary real-time points in the
  // frame (e.g. a boot thread seeding an RNG from the clock), so they get the
  // frame start, which is identical on both peers.
  if (::GetCurrentThreadId() != g.frame_thread.load(std::memory_order_relaxed)) return base;
  // Host ticks -> guest ticks; the source runs at guest_tick_frequency, which
  // the SDK defaults to the host frequency (ratio 1) but may be retuned.
  uint64_t start = g.frame_start_host_tick.load(std::memory_order_relaxed);
  uint64_t now = rex::chrono::Clock::QueryHostTickCount();
  uint64_t elapsed = now > start ? now - start : 0;
  auto ratio = rex::chrono::Clock::guest_tick_ratio();
  elapsed = elapsed * ratio.first / ratio.second;
  if (g.clock_mode == ClockMode::kQuantized) {
    // Step in whole vblanks (rounded, so a read right at a vblank lands on it),
    // capped at one frame. The guest's limiter checks elapsed time at each
    // vblank and presents once a full frame has passed - exactly as on
    // hardware - while the frame start stays a pure function of the frame.
    const uint64_t unit = g.ticks_per_vblank;
    const uint64_t vblanks = (elapsed + unit / 2) / unit;
    return base + std::min(vblanks * unit, tpf);
  }
  return base + std::min(elapsed, tpf);
}

void InitImpl() {
  const char* mode = std::getenv("NHL_NETPLAY");
  if (!mode || !*mode) return;
  std::string m(mode);
  uint16_t port = static_cast<uint16_t>(EnvU32("NHL_NETPLAY_PORT", kDefaultPort));
  g.delay = EnvU32("NHL_NETPLAY_DELAY", 3);
  if (g.delay >= kRing / 4) g.delay = kRing / 4 - 1;
  g.hash_every = EnvU32("NHL_NETPLAY_HASH_EVERY", 60);

#ifndef __APPLE__
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    REXLOG_ERROR("[netplay] WSAStartup failed; netplay disabled");
    return;
  }
#endif
  g.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (g.sock == INVALID_SOCKET) {
    REXLOG_ERROR("[netplay] socket() failed; netplay disabled");
    return;
  }
#ifdef __APPLE__
  int nonblocking = 1;
  if (g.sock >= FD_SETSIZE || ioctl(g.sock, FIONBIO, &nonblocking) != 0) {
    close(g.sock);
    g.sock = INVALID_SOCKET;
    REXLOG_ERROR("[netplay] could not make the UDP socket nonblocking");
    return;
  }
#else
  u_long nonblocking = 1;
  ioctlsocket(g.sock, FIONBIO, &nonblocking);

#endif
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  if (m == "host") {
    g.role = Role::kHost;
    g.local_slot = 0;
    g.remote_slot = 1;
    local.sin_port = htons(port);
  } else if (m.rfind("join:", 0) == 0) {
    g.role = Role::kGuest;
    g.local_slot = 1;
    g.remote_slot = 0;
    local.sin_port = 0;  // ephemeral
    std::string ip = m.substr(5);
    g.peer.sin_family = AF_INET;
    g.peer.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &g.peer.sin_addr) != 1) {
      REXLOG_ERROR("[netplay] bad host address '{}'; netplay disabled", ip);
      g.role = Role::kOff;
      return;
    }
    g.peer_known = true;
  } else {
    REXLOG_ERROR("[netplay] NHL_NETPLAY must be 'host' or 'join:<ip>' (got '{}')", m);
    return;
  }
  if (bind(g.sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
    REXLOG_ERROR("[netplay] bind to port {} failed (in use?); netplay disabled",
                 ntohs(local.sin_port));
    g.role = Role::kOff;
    return;
  }
  // Virtual guest clock: guest time = f(frame number) on both peers.
  {
    const char* cm = std::getenv("NHL_NETPLAY_CLOCK");
    std::string c = cm && *cm ? cm : "quantized";
    g.clock_mode = c == "off"      ? ClockMode::kOff
                   : c == "strict" ? ClockMode::kStrict
                   : c == "loose"  ? ClockMode::kLoose
                                   : ClockMode::kQuantized;
    g.fps = std::clamp(EnvU32("NHL_NETPLAY_FPS", 30), 1u, 60u);
    REXLOG_INFO("[netplay] guest clock {} ({} fps)", c, g.fps);
  }
  REXLOG_INFO("[netplay] {} mode, port {}, input delay {} frames, hash every {} frames",
              g.role == Role::kHost ? "host" : "guest", port, g.delay, g.hash_every);
}

}  // namespace

void BeginSimulationTick(uint8_t* base, bool live) {
  if (!g.synced.load() || !g.simulation_pads) return;
  std::lock_guard lock(sim_mutex);
  live_tick = live;
  if (live && ++sim_tick % kSamplePeriod == 1)
    RecordSample(sim_tick, nhl::probe::SimulationHash(base), true);
}

void ApplySimulationPad(uint32_t index, uint8_t* record) {
  if (!g.synced.load() || !g.simulation_pads || index >= sim_slots.size()) return;
  std::lock_guard lock(sim_mutex);
  if (!live_tick || g.peer_gone.load()) return;
  auto& slot = sim_slots[index];
  if (!slot.initialized) {
    std::memcpy(slot.initial, record, 12);
    slot.initialized = true;
    REXLOG_INFO("[netplay] simulation slot {} active from tick {}", index, sim_tick);
  }
  if (g.role == Role::kHost) {
    auto& pad = slot.records[sim_tick % kHistory];
    if (pad.tick != sim_tick) {
      pad.tick = slot.newest = sim_tick;
      std::memcpy(pad.bytes, record, 12);
    }
  }
  if (sim_tick <= kLead) {
    std::memcpy(record, slot.initial, 12);
    return;
  }
  const uint32_t target = sim_tick - kLead;
  const auto& pad = slot.records[target % kHistory];
  if (pad.tick != target) {
    REXLOG_ERROR("[netplay] missing simulation input for slot {} tick {}", index, target);
    g.peer_gone.store(true);
    return;
  }
  std::memcpy(record, pad.bytes, 12);
}

void Init() { std::call_once(g_init_once, InitImpl); }

bool Active() { return g.role != Role::kOff; }

void ReseedRngs(uint32_t seed, bool log) { ReseedGuestRngs(seed, log); }

bool SharedRngSeed(uint32_t* seed) {
  if (!g.synced.load(std::memory_order_acquire)) return false;
  *seed = g.rng_seed;
  return true;
}

bool OnFrameThread() {
  return ::GetCurrentThreadId() == g.frame_thread.load(std::memory_order_relaxed);
}

#ifdef __APPLE__
// Direct Play advances this many virtual 60 Hz refreshes on every swap.
uint32_t FrameVBlanks() {
  return Active() && g.clock_mode != ClockMode::kOff ? std::max(1u, 60u / g.fps) : 0;
}

Status ConnectionStatus() {
  if (diverged.load()) return Status::Desynced;
  if (g.peer_gone.load()) return Status::Disconnected;
  if (stopping.load()) return Status::TimedOut;
  return g.synced.load() ? Status::Connected : Status::Waiting;
}

uint32_t LocalSlot() { return g.local_slot; }

void Stop() {
  if (!Active()) return;
  stopping.store(true);
  std::lock_guard<std::mutex> lock(g_mu);
  if (g.connected) SendRaw(kBye, nullptr, 0);
  if (g.sock != INVALID_SOCKET) close(g.sock);
  g.sock = INVALID_SOCKET;
}
#endif

void OnFrame() {
  if (!Active() || stopping.load()) return;
  std::lock_guard<std::mutex> lock(g_mu);
  if (stopping.load()) return;
  g.frame_thread.store(::GetCurrentThreadId(), std::memory_order_relaxed);
  if (!g.connected && !stopping.load()) Handshake();
  if (!g.connected) return;
  if (stopping.load()) g.peer_gone = true;
  // Once the peer has left (BYE) the frame still advances, with its pad neutral (GetState),
  // so the frame-driven guest clock keeps running: returning here froze the game.

  const uint32_t f = g.frame.load(std::memory_order_relaxed);
  const uint32_t next = f + 1;
  Store(g.local_slot, next + g.delay, SampleLocalPad(next + g.delay));
  SendInputs(next + g.delay);

  auto start = std::chrono::steady_clock::now();
  auto last_send = start;
  bool warned = false;
  while (!IsValid(g.remote_slot, next) && !g.peer_gone && !stopping.load()) {
    Pump(2);
    auto now = std::chrono::steady_clock::now();
    if (now - last_send > std::chrono::milliseconds(16)) {
      SendInputs(next + g.delay);
      last_send = now;
    }
    if (now - start > std::chrono::seconds(20)) {
      REXLOG_ERROR("[netplay] peer timed out at frame {}", next);
      g.peer_gone = true;
    }
    if (!warned && now - start > std::chrono::seconds(3)) {
      REXLOG_WARN("[netplay] stalled waiting for peer input (frame {})", next);
      warned = true;
    }
  }
  static const bool trace_input = EnvU32("NHL_NETPLAY_TRACE_INPUT", 0) != 0;
  if (trace_input && IsValid(g.remote_slot, next)) {
    const auto a = g.inputs[0][next % kRing].buttons;
    const auto b = g.inputs[1][next % kRing].buttons;
    if (a || b) REXLOG_INFO("[netplay] frame {} pads {:04x}/{:04x}", next, a, b);
  }
  // NHL_NETPLAY_HASH_FROM / _TO limit checks (and their dumps) to a frame window.
  static const uint32_t hash_from = EnvU32("NHL_NETPLAY_HASH_FROM", 0);
  static const uint32_t hash_to = EnvU32("NHL_NETPLAY_HASH_TO", UINT32_MAX);
  if (g.hash_every && f && f % g.hash_every == 0 && f >= hash_from && f <= hash_to) {
    DoHashCheck(f);
  }
  if (f % 300 == 0) REXLOG_INFO("[netplay] frame {} peer ack {}", f, g.peer_ack);
  MaybeCaptureFrame(f);
  g.frame_start_host_tick.store(rex::chrono::Clock::QueryHostTickCount(),
                                std::memory_order_relaxed);
  g.frame.store(next, std::memory_order_release);
}

namespace {
// NHL_NETPLAY_POLL_LOG=1: log every guest pad poll as run-length "thread frame
// user count" lines (threads numbered by first appearance, frame thread = F)
// to netplay_polls_<side>.txt, to compare which frame each poll observed.
struct PollLog {
  std::mutex mu;
  FILE* f = nullptr;
  std::vector<uint32_t> threads;  // host thread ids, index = number
  uint32_t last_thread = ~0u, last_frame = ~0u, last_user = ~0u, run = 0;
};
PollLog* PollLogger() {
  static PollLog* log = [] () -> PollLog* {
    if (!std::getenv("NHL_NETPLAY_POLL_LOG")) return nullptr;
    auto* l = new PollLog;
    char name[64];
    std::snprintf(name, sizeof(name), "netplay_polls_%s.txt",
                  g.role == Role::kHost ? "host" : "guest");
    l->f = std::fopen(name, "w");
    return l;
  }();
  return log;
}
void FlushRun(PollLog& l) {
  if (!l.run) return;
  bool ft = l.threads[l.last_thread] == g.frame_thread.load(std::memory_order_relaxed);
  std::fprintf(l.f, "%s%u %u %u %u\n", ft ? "F" : "T", l.last_thread, l.last_frame, l.last_user,
               l.run);
}
void LogPoll(uint32_t frame, uint32_t user) {
  PollLog* l = PollLogger();
  if (!l || !l->f) return;
  std::lock_guard<std::mutex> lock(l->mu);
  uint32_t tid = ::GetCurrentThreadId();
  uint32_t idx = 0;
  while (idx < l->threads.size() && l->threads[idx] != tid) ++idx;
  if (idx == l->threads.size()) l->threads.push_back(tid);
  if (idx == l->last_thread && frame == l->last_frame && user == l->last_user) {
    ++l->run;
    return;
  }
  FlushRun(*l);
  l->last_thread = idx;
  l->last_frame = frame;
  l->last_user = user;
  l->run = 1;
  if (frame % 300 == 0) std::fflush(l->f);
}
}  // namespace

bool GetState(uint32_t user_index, rex::input::X_INPUT_STATE* out, uint32_t* result) {
  if (!Active()) return false;
  LogPoll(g.frame.load(std::memory_order_relaxed), user_index);
  if (user_index > 1) {
    *result = kXErrorDeviceNotConnected;
    return true;
  }
  uint32_t f = g.frame.load(std::memory_order_acquire);
  const Pad& pad = IsValid(user_index, f) ? g.inputs[user_index][f % kRing] : Pad{};
  std::memset(out, 0, sizeof(*out));
  out->packet_number = f + 1;
  out->gamepad.buttons = pad.buttons;
  out->gamepad.left_trigger = pad.left_trigger;
  out->gamepad.right_trigger = pad.right_trigger;
  out->gamepad.thumb_lx = pad.thumb_lx;
  out->gamepad.thumb_ly = pad.thumb_ly;
  out->gamepad.thumb_rx = pad.thumb_rx;
  out->gamepad.thumb_ry = pad.thumb_ry;
  *result = kXErrorSuccess;
  return true;
}

bool IsUserConnected(uint32_t user_index, bool* connected) {
  if (!Active()) return false;
  *connected = user_index <= 1;
  return true;
}

}  // namespace nhl::netplay
