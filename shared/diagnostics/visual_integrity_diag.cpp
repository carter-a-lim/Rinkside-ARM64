#include "shared/diagnostics/visual_integrity_diag.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/graphics/graphics_system.h>
#include <rex/graphics/pipeline/shader/shader.h>
#include <rex/graphics/register_file.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/ui/presenter.h>
#include "tools/replay/src/image_dump.h"

namespace nhl::visual_integrity_diag {
namespace {
constexpr uint32_t kPhase = 0x83C1D220, kPuck = 0x83C1D274, kReferee = 0x83C1D3B8;
constexpr uint32_t kObjects = 0x83C1D318, kPuckMagic = 0x8229746Cu, kSkelMagic = 0x822974A0u;
constexpr uint32_t kReplayModule = 0x83C31E9C, kReplayCursor = 0x83BE3778;
constexpr uint32_t kGameState = 0x83C87508;
constexpr uint32_t kCameraState = 0x83C9152C, kDirector = 0x83B6DD00;
constexpr uint32_t kMaxCaptures = 72;  // <= about 300 MB at 720p; bounded on low-disk machines.
constexpr uint32_t kMaxDraws = 3072;
constexpr uint32_t kMaxTraces = 4;
// Playback service vfn 0x48 (sub_8335CB90) returns the per-slot render record at
// M + 0x2810 + slot * 0x90: visibility at +12 (2 on ice, 1 bench, 0 hidden) and a
// pointer at +128 to 174 world-space 64-byte bone matrices (translation at +48).
// Slot order follows the biped table 0x83C1D318: 0..39 players, 40 referee.
constexpr uint32_t kRenderRecords = 0x2810, kRecordBytes = 0x90, kRecordSlots = 44;
constexpr uint32_t kRecordVisibility = 12, kRecordBones = 128, kRefSlot = 40;
constexpr uint32_t kBones = 174, kBoneBytes = 64;
// The officials renderer derives the hip from bone 0: root = bone0.apply({0, 1.094, 0}).
constexpr float kHipOffset = 1.094f;
constexpr uint32_t kPaletteSlot = 16;
constexpr uint32_t kPaletteRowBytes = 384 * 16;
constexpr uint32_t kPaletteRows = 160;
constexpr uint32_t kPaletteBytes = kPaletteRowBytes * kPaletteRows;  // 983040
constexpr uint32_t kRowConst = 0x4000 + 248 * 4;
constexpr uint64_t kPuckShaders[] = {0xdd540e5e24e2494bULL, 0xd47e58069bc07b98ULL,
                                     0xf7cd0783d8bd4876ULL};
constexpr auto kSampleEvery = std::chrono::seconds(4);

struct Point {
  float x = 0, y = 0, z = 0;
};

bool Enabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VISUAL_INTEGRITY_DIAG");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return on;
}

// Automatic screenshots are intentionally opt-in: readback itself causes a visible
// hitch on this ARM GPU. The normal diagnostic workflow is F10 at the instant a
// visual defect is visible; NHL_VISUAL_DIAG_PERIODIC=1 retains the old sampler.
bool Periodic() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VISUAL_DIAG_PERIODIC");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return on;
}

bool TraceEnabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VISUAL_DIAG_TRACE");
    return !v || !*v || std::strcmp(v, "0") != 0;
  }();
  return on;
}

bool SelfTest() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_VISUAL_DIAG_SELFTEST");
    return v && *v && std::strcmp(v, "0") != 0;
  }();
  return on;
}

const std::filesystem::path& OutDir() {
  static const std::filesystem::path dir = [] {
    const char* v = std::getenv("NHL_VISUAL_DIAG_DIR");
    return (v && *v) ? std::filesystem::path(v) : std::filesystem::path(".");
  }();
  return dir;
}

// Automated runs cannot rely on the game holding foreground (a person's window
// outranks it), so an opt-in file trigger stands in for F10 without injecting
// keys into whatever window is active.
const std::filesystem::path& TriggerFile() {
  static const std::filesystem::path path = [] {
    const char* v = std::getenv("NHL_VISUAL_DIAG_TRIGGER");
    return (v && *v) ? std::filesystem::path(v) : std::filesystem::path();
  }();
  return path;
}

bool Read(rex::memory::Memory* mem, uint32_t address, void* dst, size_t bytes) {
  if (!mem || address < 0x10000 || address >= 0xFFFF0000) return false;
  return ReadProcessMemory(GetCurrentProcess(), mem->TranslateVirtual(address), dst, bytes, nullptr);
}
bool ReadPhysical(rex::memory::Memory* mem, uint32_t address, void* dst, size_t bytes) {
  if (!mem || address < 0x10000 || address >= 0xFFFF0000) return false;
  return ReadProcessMemory(GetCurrentProcess(), mem->TranslatePhysical(address), dst, bytes, nullptr);
}
uint32_t Word(rex::memory::Memory* mem, uint32_t address) {
  uint32_t v = 0;
  return Read(mem, address, &v, sizeof(v)) ? __builtin_bswap32(v) : 0;
}
uint16_t Half(rex::memory::Memory* mem, uint32_t address) {
  uint16_t v = 0;
  return Read(mem, address, &v, sizeof(v)) ? __builtin_bswap16(v) : 0;
}
float Float(uint32_t v) { return std::bit_cast<float>(__builtin_bswap32(v)); }
uint64_t Fnv(const void* data, size_t bytes, uint64_t h = 0xCBF29CE484222325ull) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}

struct BoneInfo {
  bool ok = false, finite = false;
  uint64_t hash = 0;
  Point bone0{}, b1{}, b2{}, root{}, pelvis{}, head{}, b10{}, foot_l{}, foot_r{}, stick_a{}, stick_b{};
  float max_abs = 0;
};

struct ObjectState {
  uint32_t object = 0, visibility = 0;
  bool body_ok = false;
  Point pos{}, vel{};
  BoneInfo bones;
  float detached = 0;
  uint32_t anim_state = 0, anim_action = 0, anim_anim = 0;
};

struct GuestState {
  uint32_t phase = 0, tick = 0, period = 0;
  int16_t clock = 0;
  bool puck_ok = false;
  uint32_t puck_obj = 0;
  Point puck_pos{}, puck_vel{};
  int32_t carrier = -1;
  bool puck_play_ok = false;
  uint32_t puck_play_count = 0;
  uint64_t puck_play_hash = 0;
  bool ref_ok = false;
  uint32_t ref_obj = 0, ref_visibility = 0;
  Point ref_pos{}, ref_vel{};
  BoneInfo ref_bones;
  float ref_detached = 0;
  std::array<ObjectState, 40> players{};
  std::array<uint32_t, 4> extra_vis{};  // slots 40..43: referee, thespian, coaches
  int bodies = 0, bones_ok = 0, bones_bad = 0, sink = 0, detached = 0;
  int on_ice = 0, bench = 0, hidden = 0;
  float hip_min = 1e9f, hip_max = -1e9f, head_min = 1e9f, head_max = -1e9f, feet_min = 1e9f;
  uint64_t bone_hash = 0;
  uint32_t replay_module = 0, replay_newest = 0, replay_a = 0, replay_b = 0;
  float replay_frac = 0, lag_target = 0, lag_max = 0, lag_step = 0;
  bool replay_pair = false, replay_flag = false, live_play = false;
  uint64_t slot_hash = 0;
  uint32_t camera_id = 0;
  float cam_x = 0, cam_z = 0, cam_heading = 0;
};

struct DrawRecord {
  uint64_t vs_hash = 0, ps_hash = 0;
  uint64_t consts_hash = 0, verts_hash = 0, palette_hash = 0, palette_row_hash = 0;
  uint32_t index_count = 0, primitive = 0;
  uint32_t palette_base = 0, palette_format = 0, palette_w = 0, palette_h = 0, palette_bytes = 0;
  uint32_t flags = 0;  // 1 palette, 2 skipped, 4 consts_same, 8 verts_same, 16 row_same,
                       // 32 stale_transform, 64 stale_palette
  float c36[4] = {}, c39[4] = {}, row = 0;
};

struct PaletteCache {
  uint32_t base = 0;
  uint64_t hash = 0;
};
struct RowCache {
  uint32_t base = 0, row = 0;
  uint64_t hash = 0;
};

// CP thread: current frame's draws and the previous frame's draws (for staleness).
std::vector<DrawRecord> g_ring, g_prev;
std::array<PaletteCache, 8> g_tex_cache{};
uint32_t g_tex_cache_n = 0;
std::array<RowCache, 64> g_row_cache{};
uint32_t g_row_cache_n = 0;

// Published at IssueSwap (CP thread), read at F10 (guest thread).
std::mutex g_mu;
std::vector<DrawRecord> g_published;
uint64_t g_published_frame = 0;
uint32_t g_published_draws = 0;
bool g_published_valid = false;

std::atomic<bool> g_trace_request{false};
std::string g_trace_path;
std::mutex g_trace_mu;
std::atomic<uint32_t> g_trace_count{0};

bool ReadBody(rex::memory::Memory* mem, uint32_t object, bool puck, Point& pos, Point& vel) {
  uint32_t body[24]{};
  if (!object || !Read(mem, Word(mem, object + 32), body, sizeof(body)) ||
      __builtin_bswap32(body[0]) != (puck ? kPuckMagic : kSkelMagic))
    return false;
  pos = {Float(body[12]), Float(body[13]), Float(body[14])};
  vel = {Float(body[20]), Float(body[21]), Float(body[22])};
  return std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z) &&
         std::abs(pos.x) < 50.f && std::abs(pos.y) < 50.f && std::abs(pos.z) < 70.f;
}

// 174 world-space 64-byte bone matrices at the render record's +128 pointer.
// Translation is row 3 (+48); the basis rows are row 0..2 (+0/+16/+32), so the
// hip follows the officials renderer: root = bone0.translation + 1.094 * bone0.row1.
BoneInfo ReadBones(rex::memory::Memory* mem, uint32_t ptr) {
  BoneInfo b;
  if (!ptr) return b;
  std::vector<uint8_t> raw(kBones * kBoneBytes);
  if (!Read(mem, ptr, raw.data(), raw.size())) return b;
  b.ok = true;
  b.hash = Fnv(raw.data(), raw.size());
  b.finite = true;
  auto f = [&](uint32_t bone, uint32_t row, uint32_t col) {
    uint32_t v = 0;
    std::memcpy(&v, raw.data() + bone * kBoneBytes + row * 16 + col * 4, 4);
    return std::bit_cast<float>(__builtin_bswap32(v));
  };
  auto t = [&](uint32_t bone) { return Point{f(bone, 3, 0), f(bone, 3, 1), f(bone, 3, 2)}; };
  b.bone0 = t(0);
  b.b1 = t(1);
  b.b2 = t(2);
  b.root = b.b1;  // world-space skate root on the ice (jailbreak's pos(1))
  b.pelvis = b.b2;
  b.head = t(8);
  b.b10 = t(10);
  b.foot_l = t(144);  // ankles: leg bones 142-144 / 157-159
  b.foot_r = t(159);
  b.stick_a = t(160);
  b.stick_b = t(163);
  for (size_t i = 0; i + 4 <= raw.size(); i += 4) {
    uint32_t v = 0;
    std::memcpy(&v, raw.data() + i, 4);
    const float x = std::bit_cast<float>(__builtin_bswap32(v));
    if (!std::isfinite(x)) {
      b.finite = false;
      break;
    }
    b.max_abs = std::max(b.max_abs, std::abs(x));
  }
  return b;
}

GuestState ReadGuestState(rex::memory::Memory* mem) {
  GuestState g;
  g.phase = Word(mem, kPhase);
  g.tick = Word(mem, kGameState + 0xA8);
  g.clock = int16_t(Half(mem, kGameState + 0x1AA));
  g.period = Word(mem, kGameState + 0x1B0);
  g.puck_obj = Word(mem, kPuck);
  g.puck_ok = ReadBody(mem, g.puck_obj, true, g.puck_pos, g.puck_vel);
  if (g.puck_obj) {
    const uint32_t block = Word(mem, g.puck_obj + 0xB0);
    if (block) g.carrier = int32_t(Word(mem, block + 0x2B4));
  }
  g.replay_module = Word(mem, kReplayModule);
  if (g.replay_module) {
    uint8_t play[704]{};
    if (Read(mem, g.replay_module + 0x24F0, play, sizeof(play))) {
      g.puck_play_ok = true;
      g.puck_play_hash = Fnv(play, sizeof(play));
      uint32_t count = 0;
      std::memcpy(&count, play + 688, 4);
      g.puck_play_count = __builtin_bswap32(count);
    }
    g.replay_newest = Word(mem, g.replay_module + 0x43D8);
    g.replay_flag = (Word(mem, g.replay_module + 0x43DC) >> 24) == 1;
    g.lag_target = Float(Word(mem, g.replay_module + 0x43F4));
    g.lag_max = Float(Word(mem, g.replay_module + 0x43F8));
    g.lag_step = Float(Word(mem, g.replay_module + 0x43FC));
    uint32_t cursor[16]{};
    if (Read(mem, kReplayCursor, cursor, sizeof(cursor))) {
      auto sw = [&](int i) { return __builtin_bswap32(cursor[i]); };
      auto dec = [&](int slot) -> uint32_t {
        const uint32_t bucket = sw(slot), index = sw(slot + 1);
        return (bucket && index < 8) ? Word(mem, bucket + index * 228 + 240) : 0u;
      };
      g.replay_a = dec(11);
      g.replay_b = dec(14);
      g.replay_frac = std::bit_cast<float>(sw(0));
      g.replay_pair = g.replay_a && g.replay_b && g.replay_b == g.replay_a + 1 &&
                      g.replay_frac >= 0 && g.replay_frac <= 1;
    }
    uint8_t slots[kRecordSlots * kRecordBytes]{};
    if (Read(mem, g.replay_module + kRenderRecords, slots, sizeof(slots))) {
      g.slot_hash = Fnv(slots, sizeof(slots));
      auto sw = [&](uint32_t at) {
        uint32_t v = 0;
        std::memcpy(&v, slots + at, 4);
        return __builtin_bswap32(v);
      };
      for (uint32_t i = 0; i < kRecordSlots; ++i) {
        const uint32_t rec = i * kRecordBytes;
        const uint32_t vis = sw(rec + kRecordVisibility);
        const uint32_t bones = sw(rec + kRecordBones);
        if (i < 40) {
          g.players[i].visibility = vis;
          if (vis == 2) {
            ++g.on_ice;
            if (bones) g.players[i].bones = ReadBones(mem, bones);
          } else if (vis == 1) {
            ++g.bench;
          } else {
            ++g.hidden;
          }
        } else {
          if (i < kRefSlot + 4) g.extra_vis[i - kRefSlot] = vis;
          if (i == kRefSlot) {
            g.ref_visibility = vis;
            if (vis == 2 && bones) g.ref_bones = ReadBones(mem, bones);
          }
        }
      }
    }
  }
  // Live play: the render record is the playback pose a few frames behind the sim,
  // so a small offset from the live body position is expected; a large one is not.
  g.live_play = g.phase >= 3 && g.phase <= 7 && g.replay_pair && g.replay_newest >= g.replay_b &&
                g.replay_newest - g.replay_b <= 6;
  g.ref_obj = Word(mem, kReferee);
  g.ref_ok = ReadBody(mem, g.ref_obj, false, g.ref_pos, g.ref_vel);
  if (g.ref_bones.ok && g.ref_bones.finite && g.ref_ok && g.live_play) {
    const float dx = g.ref_bones.root.x - g.ref_pos.x, dz = g.ref_bones.root.z - g.ref_pos.z;
    g.ref_detached = std::sqrt(dx * dx + dz * dz);
    if (g.ref_detached > 2.0f) ++g.detached;
  }
  for (uint32_t i = 0; i < 40; ++i) {
    auto& o = g.players[i];
    o.object = Word(mem, kObjects + 4 * i);
    if (!o.object) continue;
    o.body_ok = ReadBody(mem, o.object, false, o.pos, o.vel);
    if (o.body_ok) ++g.bodies;
    if (o.bones.ok) {
      ++g.bones_ok;
      if (!o.bones.finite) ++g.bones_bad;
      g.hip_min = std::min(g.hip_min, o.bones.pelvis.y);
      g.hip_max = std::max(g.hip_max, o.bones.pelvis.y);
      g.head_min = std::min(g.head_min, o.bones.head.y);
      g.head_max = std::max(g.head_max, o.bones.head.y);
      g.feet_min = std::min(g.feet_min, std::min(o.bones.foot_l.y, o.bones.foot_r.y));
      if (o.bones.pelvis.y < 0.45f || o.bones.foot_l.y < -0.2f || o.bones.foot_r.y < -0.2f)
        ++g.sink;
      if (o.bones.finite && o.body_ok && g.live_play) {
        const float dx = o.bones.root.x - o.pos.x, dz = o.bones.root.z - o.pos.z;
        o.detached = std::sqrt(dx * dx + dz * dz);
        if (o.detached > 2.0f) ++g.detached;
      }
      g.bone_hash = Fnv(&o.bones.hash, sizeof(o.bones.hash), g.bone_hash);
    }
    o.anim_state = Word(mem, o.object + 144);
    o.anim_action = Word(mem, Word(mem, o.object + 92) + 48);
    o.anim_anim = Word(mem, Word(mem, Word(mem, Word(mem, o.object + 80) + 76) + 4) + 0);
  }
  const uint32_t dir = Word(mem, kDirector);
  if (dir) {
    g.camera_id = Word(mem, dir + 0x1C0);
    const uint32_t cam = Word(mem, dir + 584);
    if (cam) {
      g.cam_x = Float(Word(mem, cam + 16));
      g.cam_z = Float(Word(mem, cam + 24));
      g.cam_heading = Float(Word(mem, cam + 36));
    }
  }
  return g;
}

uint64_t PaletteHash(rex::memory::Memory* memory, uint32_t base) {
  for (uint32_t i = 0; i < g_tex_cache_n; ++i)
    if (g_tex_cache[i].base == base) return g_tex_cache[i].hash;
  uint64_t h = 0xCBF29CE484222325ull;
  uint8_t buf[65536];
  for (uint32_t off = 0; off < kPaletteBytes; off += sizeof(buf)) {
    const uint32_t n = std::min<uint32_t>(sizeof(buf), kPaletteBytes - off);
    if (!ReadPhysical(memory, base + off, buf, n)) {
      h = 0;
      break;
    }
    h = Fnv(buf, n, h);
  }
  if (g_tex_cache_n < g_tex_cache.size()) {
    g_tex_cache[g_tex_cache_n].base = base;
    g_tex_cache[g_tex_cache_n].hash = h;
    ++g_tex_cache_n;
  }
  return h;
}

// One skater's 174 bones span two 6144-byte palette rows (128 bones per row);
// the draw's c248*160 selector names the first row.
uint64_t RowHash(rex::memory::Memory* memory, uint32_t base, uint32_t row) {
  for (uint32_t i = 0; i < g_row_cache_n; ++i)
    if (g_row_cache[i].base == base && g_row_cache[i].row == row) return g_row_cache[i].hash;
  const uint32_t rows = std::min<uint32_t>(2, kPaletteRows - row);
  const uint32_t bytes = rows * kPaletteRowBytes;
  std::vector<uint8_t> buf(bytes);
  uint64_t h = 0;
  if (ReadPhysical(memory, base + row * kPaletteRowBytes, buf.data(), bytes))
    h = Fnv(buf.data(), bytes);
  if (g_row_cache_n < g_row_cache.size()) {
    g_row_cache[g_row_cache_n] = {base, row, h};
    ++g_row_cache_n;
  }
  return h;
}

struct PaletteCheck {
  bool available = false;
  uint32_t base = 0;
  uint64_t hash = 0;
  int matched = 0, total = 0;
  float worst_dist = 0;
  std::vector<uint8_t> raw;
  std::string missing;
};

// The bone palette is the VS texture in slot 16: 384x160 R32G32B32A32_FLOAT, linear,
// 128 bones x 48-byte 3x4 matrices per 6144-byte row (translation at bytes 12/28/44).
// Compare the render record's bone translations against the arena the renderer sampled.
PaletteCheck CheckPalette(rex::memory::Memory* mem, const std::vector<DrawRecord>& draws,
                          const GuestState& g) {
  PaletteCheck pc;
  for (const auto& d : draws) {
    if (d.flags & 1) {
      pc.base = d.palette_base;
      pc.hash = d.palette_hash;
      break;
    }
  }
  if (!pc.base) return pc;
  pc.raw.resize(kPaletteBytes);
  if (!ReadPhysical(mem, pc.base, pc.raw.data(), pc.raw.size())) {
    pc.base = 0;
    return pc;
  }
  pc.available = true;
  // The palette rows are the GPU skinning output (world bone * inverse bind), so a
  // row's bone 0 translation sits near the render record's world skate root (bone 1)
  // within the inverse-bind offset (~0.3-0.7 m), not exactly on it.
  auto nearest = [&](const Point& p) {
    float best = 1e9f;
    for (uint32_t off = 0; off + 48 <= pc.raw.size(); off += 48) {
      auto f = [&](uint32_t at) {
        uint32_t v = 0;
        std::memcpy(&v, pc.raw.data() + off + at, 4);
        return std::bit_cast<float>(__builtin_bswap32(v));
      };
      const float dy = f(28) - p.y;
      if (std::abs(dy) > 0.8f) continue;
      const float dx = f(12) - p.x, dz = f(44) - p.z;
      best = std::min(best, std::sqrt(dx * dx + dz * dz));
    }
    return best;
  };
  auto check = [&](const BoneInfo& b, const std::string& who) {
    if (!b.ok || !b.finite) return;
    ++pc.total;
    const float d = nearest(b.b1);
    pc.worst_dist = std::max(pc.worst_dist, d);
    if (d <= 1.0f) {
      ++pc.matched;
    } else if (!pc.missing.empty()) {
      pc.missing += ",";
      pc.missing += who;
    } else {
      pc.missing = who;
    }
  };
  check(g.ref_bones, "ref");
  for (uint32_t i = 0; i < 40; ++i)
    if (g.players[i].bones.ok) check(g.players[i].bones, fmt::format("{}", i));
  return pc;
}

struct Verdict {
  bool guest_ok = true;
  bool palette_ok = true;
  bool renderer_stale = false;
  std::string reasons;
};

Verdict Classify(const GuestState& g, const std::vector<DrawRecord>& draws,
                 const PaletteCheck& pc) {
  Verdict v;
  auto add = [&](const std::string& s) {
    if (!v.reasons.empty()) v.reasons += "; ";
    v.reasons += s;
  };
  if (!g.puck_ok) {
    v.guest_ok = false;
    add("puck_body_invalid");
  }
  if (!g.ref_ok) {
    v.guest_ok = false;
    add("ref_body_invalid");
  }
  if (g.bodies < 35) {
    v.guest_ok = false;
    add(fmt::format("bodies={}", g.bodies));
  }
  if (g.bones_bad) {
    v.guest_ok = false;
    add(fmt::format("bones_nan={}", g.bones_bad));
  }
  if (g.sink) {
    v.guest_ok = false;
    add(fmt::format("sink={}", g.sink));
  }
  if (g.detached) {
    v.guest_ok = false;
    add(fmt::format("detached={}", g.detached));
  }
  if (g.puck_ok && g.puck_pos.y < -0.2f) {
    v.guest_ok = false;
    add(fmt::format("puck_y={:.2f}", g.puck_pos.y));
  }
  if (g.replay_module && !g.replay_pair && g.phase >= 3 && g.phase <= 7)
    add(fmt::format("replay_pair=0 a={} b={} frac={:.2f}", g.replay_a, g.replay_b, g.replay_frac));
  if (pc.available && pc.total > 0 && pc.matched < pc.total) {
    v.palette_ok = false;
    add(fmt::format("palette_missing={}/{} [{}]", pc.total - pc.matched, pc.total, pc.missing));
  }
  int zero_palette = 0;
  for (const auto& d : draws) {
    if (d.flags & 2) continue;
    if (!(d.flags & 1)) continue;
    if (d.palette_hash == 0) ++zero_palette;
  }
  if (zero_palette) {
    v.renderer_stale = true;
    add(fmt::format("palette_zero={}", zero_palette));
  }
  if (!v.guest_ok)
    add("=> A");
  else if (!v.palette_ok || v.renderer_stale)
    add("=> B");
  else
    add("=> C (or B live GPU cache; replay test separates)");
  return v;
}

void RunSelfTest() {
  GuestState good;
  good.puck_ok = good.ref_ok = true;
  good.bodies = 40;
  good.bones_ok = 40;
  good.players[0].bones.ok = true;
  good.players[0].bones.finite = true;
  good.players[0].bones.bone0 = {0, 0, 0};
  good.players[0].bones.root = {0, 1.0f, 0};
  good.players[0].bones.head = {0, 1.8f, 0};
  PaletteCheck ok;
  ok.available = true;
  ok.total = 1;
  ok.matched = 1;

  GuestState a = good;
  a.players[0].bones.root = {0, -0.5f, 0};
  a.sink = 1;
  const Verdict va = Classify(a, {}, ok);

  PaletteCheck missing = ok;
  missing.matched = 0;
  const Verdict vb = Classify(good, {}, missing);

  DrawRecord static_draw;
  static_draw.flags = 4 | 8;
  const Verdict vs = Classify(good, {static_draw}, ok);
  DrawRecord zero_pal;
  zero_pal.flags = 1;
  zero_pal.palette_hash = 0;
  const Verdict vz = Classify(good, {zero_pal}, ok);

  const Verdict vc = Classify(good, {}, ok);
  const bool pass = va.reasons.ends_with("=> A") && vb.reasons.ends_with("=> B") &&
                    vz.reasons.ends_with("=> B") &&
                    vs.reasons.ends_with("=> C (or B live GPU cache; replay test separates)") &&
                    vc.reasons.ends_with("=> C (or B live GPU cache; replay test separates)");
  REXLOG_INFO("[visual-diag] selftest {}: A=[{}] B=[{}] Bz=[{}] static=[{}] C=[{}]",
              pass ? "PASS" : "FAIL", va.reasons, vb.reasons, vz.reasons, vs.reasons, vc.reasons);
}

std::atomic<uint32_t> g_serial{0};

void Capture(const GuestState& g, const std::vector<DrawRecord>& draws, uint64_t frame,
             uint32_t draws_total, const PaletteCheck& pc, const Verdict& v, const char* reason,
             bool allow_trace) {
  const uint32_t n = g_serial.fetch_add(1) + 1;
  if (n > kMaxCaptures) return;
  auto* gs = static_cast<rex::graphics::GraphicsSystem*>(REX_KERNEL_STATE()->emulator()->graphics_system());
  auto* presenter = gs ? gs->presenter() : nullptr;
  rex::ui::RawImage img;
  std::string png = "unavailable";
  if (presenter && presenter->CaptureGuestOutput(img) && img.width && img.height) {
    std::vector<uint8_t> rgba(size_t(img.width) * img.height * 4);
    for (uint32_t y = 0; y < img.height; ++y)
      for (uint32_t x = 0; x < img.width; ++x) {
        const auto* src = img.data.data() + size_t(y) * img.stride + x * 4;
        auto* dst = rgba.data() + (size_t(y) * img.width + x) * 4;
        dst[0] = src[0];
        dst[1] = src[1];
        dst[2] = src[2];
        dst[3] = 255;
      }
    // Keep evidence from separate launches instead of overwriting sample 001 on
    // the next diagnostic play session.
    const auto name = fmt::format("visual_diag_{}_{:03}.png", GetCurrentProcessId(), n);
    const auto path = OutDir() / name;
    png = nhl::replay::WritePng(path.string(), img.width, img.height, rgba.data()) ? path.string()
                                                                                   : "failed";
  } else {
    REXLOG_WARN("[visual-diag] sample {:03}: screenshot unavailable", n);
  }

  // Per-draw summary and the puck's rendered translation (c39) from the last frame.
  int skinned = 0, skipped = 0, zero_palette = 0, stale_transform = 0, stale_palette = 0;
  int static_draws = 0;
  bool puck_draw = false;
  Point puck_draw_pos{};
  for (const auto& d : draws) {
    if (d.flags & 2) {
      ++skipped;
      continue;
    }
    if ((d.flags & 4) && (d.flags & 8)) ++static_draws;
    if (d.flags & 1) {
      ++skinned;
      if (d.palette_hash == 0) ++zero_palette;
      if (d.flags & 32) ++stale_transform;
      if (d.flags & 64) ++stale_palette;
    }
    for (uint64_t s : kPuckShaders) {
      if (d.vs_hash == s && !puck_draw) {
        puck_draw = true;
        puck_draw_pos = {d.c39[0], d.c39[1], d.c39[2]};
      }
    }
  }
  const float puck_delta =
      puck_draw && g.puck_ok
          ? std::sqrt((puck_draw_pos.x - g.puck_pos.x) * (puck_draw_pos.x - g.puck_pos.x) +
                      (puck_draw_pos.y - g.puck_pos.y) * (puck_draw_pos.y - g.puck_pos.y) +
                      (puck_draw_pos.z - g.puck_pos.z) * (puck_draw_pos.z - g.puck_pos.z))
          : -1.f;

  // Text report with the full guest state and draw ring (bounded, one file per capture).
  const auto report_name = fmt::format("visual_diag_{}_{:03}.txt", GetCurrentProcessId(), n);
  const auto report_path = OutDir() / report_name;
  {
    std::string out;
    out += fmt::format("visual-diag sample {:03} reason={} pid={}\n", n, reason, GetCurrentProcessId());
    out += fmt::format("verdict: {}\n", v.reasons);
    out += fmt::format("phase={} tick={} clock={} period={} live_play={} camera_id={} cam=({:.2f},{:.2f}) heading={:.2f}\n",
                       g.phase, g.tick, g.clock, g.period, g.live_play ? 1 : 0, g.camera_id,
                       g.cam_x, g.cam_z, g.cam_heading);
    out += fmt::format("replay: module={:08X} newest={} a={} b={} frac={:.3f} pair={} flag={} lag={:.2f}/{:.2f}/{:.2f} slot_hash={:016X}\n",
                       g.replay_module, g.replay_newest, g.replay_a, g.replay_b, g.replay_frac,
                       g.replay_pair ? 1 : 0, g.replay_flag ? 1 : 0, g.lag_target, g.lag_max,
                       g.lag_step, g.slot_hash);
    out += fmt::format("slots: on_ice={} bench={} hidden={} extra_vis=[{} {} {} {}]\n", g.on_ice,
                       g.bench, g.hidden, g.extra_vis[0], g.extra_vis[1], g.extra_vis[2],
                       g.extra_vis[3]);
    out += fmt::format("puck: obj={:08X} ok={} pos=({:.2f},{:.2f},{:.2f}) vel=({:.2f},{:.2f},{:.2f}) carrier={} play_ok={} play_count={} play_hash={:016X}\n",
                       g.puck_obj, g.puck_ok ? 1 : 0, g.puck_pos.x, g.puck_pos.y, g.puck_pos.z,
                       g.puck_vel.x, g.puck_vel.y, g.puck_vel.z, g.carrier, g.puck_play_ok ? 1 : 0,
                       g.puck_play_count, g.puck_play_hash);
    out += fmt::format("ref: obj={:08X} ok={} vis={} pos=({:.2f},{:.2f},{:.2f}) b0=({:.2f},{:.2f},{:.2f}) b1=({:.2f},{:.2f},{:.2f}) b2=({:.2f},{:.2f},{:.2f}) head=({:.2f},{:.2f},{:.2f}) b10=({:.2f},{:.2f},{:.2f}) feet=({:.2f},{:.2f},{:.2f})/({:.2f},{:.2f},{:.2f}) det={:.2f} bone_hash={:016X}\n",
                       g.ref_obj, g.ref_ok ? 1 : 0, g.ref_visibility, g.ref_pos.x, g.ref_pos.y,
                       g.ref_pos.z, g.ref_bones.bone0.x, g.ref_bones.bone0.y, g.ref_bones.bone0.z,
                       g.ref_bones.b1.x, g.ref_bones.b1.y, g.ref_bones.b1.z, g.ref_bones.b2.x,
                       g.ref_bones.b2.y, g.ref_bones.b2.z, g.ref_bones.head.x, g.ref_bones.head.y,
                       g.ref_bones.head.z, g.ref_bones.b10.x, g.ref_bones.b10.y, g.ref_bones.b10.z,
                       g.ref_bones.foot_l.x, g.ref_bones.foot_l.y, g.ref_bones.foot_l.z,
                       g.ref_bones.foot_r.x, g.ref_bones.foot_r.y, g.ref_bones.foot_r.z,
                       g.ref_detached, g.ref_bones.hash);
    out += fmt::format("players: bodies={} bones_ok={} nan={} sink={} detached={} hip_y=[{:.2f},{:.2f}] head_y=[{:.2f},{:.2f}] feet_min={:.2f} bone_hash={:016X}\n",
                       g.bodies, g.bones_ok, g.bones_bad, g.sink, g.detached, g.hip_min, g.hip_max,
                       g.head_min, g.head_max, g.feet_min, g.bone_hash);
    for (uint32_t i = 0; i < 40; ++i) {
      const auto& o = g.players[i];
      if (!o.object) continue;
      out += fmt::format("  player {:02}: obj={:08X} vis={} body={} pos=({:.2f},{:.2f},{:.2f}) vel=({:.2f},{:.2f},{:.2f}) b0=({:.2f},{:.2f},{:.2f}) b1=({:.2f},{:.2f},{:.2f}) b2=({:.2f},{:.2f},{:.2f}) head=({:.2f},{:.2f},{:.2f}) b10=({:.2f},{:.2f},{:.2f}) feet=({:.2f},{:.2f},{:.2f})/({:.2f},{:.2f},{:.2f}) det={:.2f} bones={} finite={} hash={:016X} anim={}/{}/{}\n",
                         i, o.object, o.visibility, o.body_ok ? 1 : 0, o.pos.x, o.pos.y, o.pos.z,
                         o.vel.x, o.vel.y, o.vel.z, o.bones.bone0.x, o.bones.bone0.y, o.bones.bone0.z,
                         o.bones.b1.x, o.bones.b1.y, o.bones.b1.z, o.bones.b2.x, o.bones.b2.y,
                         o.bones.b2.z, o.bones.head.x, o.bones.head.y, o.bones.head.z, o.bones.b10.x,
                         o.bones.b10.y, o.bones.b10.z, o.bones.foot_l.x, o.bones.foot_l.y,
                         o.bones.foot_l.z, o.bones.foot_r.x, o.bones.foot_r.y, o.bones.foot_r.z,
                         o.detached, o.bones.ok ? 1 : 0, o.bones.finite ? 1 : 0, o.bones.hash,
                         o.anim_state, o.anim_action, o.anim_anim);
    }
    out += fmt::format("palette: available={} base={:08X} hash={:016X} matched={}/{} worst_dist={:.2f} missing=[{}]\n",
                       pc.available ? 1 : 0, pc.base, pc.hash, pc.matched, pc.total, pc.worst_dist,
                       pc.missing);
    out += fmt::format("renderer: frame={} draws={} ring={} skipped={} skinned={} zero_palette={} stale_transform={} stale_palette={} static_draws={} puck_draw={} puck_draw_pos=({:.2f},{:.2f},{:.2f}) puck_delta={:.2f}\n",
                       frame, draws_total, draws.size(), skipped, skinned, zero_palette,
                       stale_transform, stale_palette, static_draws, puck_draw ? 1 : 0,
                       puck_draw_pos.x, puck_draw_pos.y, puck_draw_pos.z, puck_delta);
    for (size_t i = 0; i < draws.size(); ++i) {
      const auto& d = draws[i];
      out += fmt::format("  draw {:04}: vs={:016X} ps={:016X} idx={} prim={} flags={:02X} consts={:016X} verts={:016X} pal={:08X}/{:016X} row={:.1f} row_hash={:016X} c39=({:.2f},{:.2f},{:.2f})\n",
                         i, d.vs_hash, d.ps_hash, d.index_count, d.primitive, d.flags, d.consts_hash,
                         d.verts_hash, d.palette_base, d.palette_hash, d.row, d.palette_row_hash,
                         d.c39[0], d.c39[1], d.c39[2]);
    }
    if (std::FILE* f = std::fopen(report_path.string().c_str(), "wb")) {
      std::fwrite(out.data(), 1, out.size(), f);
      std::fclose(f);
    }
  }

  REXLOG_INFO("[visual-diag] sample {:03} reason={} phase={} tick={} replay=newest={} a={} b={} frac={:.2f} pair={} flag={} lag={:.2f}/{:.2f}/{:.2f}",
              n, reason, g.phase, g.tick, g.replay_newest, g.replay_a, g.replay_b, g.replay_frac,
              g.replay_pair ? 1 : 0, g.replay_flag ? 1 : 0, g.lag_target, g.lag_max, g.lag_step);
  REXLOG_INFO("[visual-diag] sample {:03} guest: puck={} pos=({:.2f},{:.2f},{:.2f}) carrier={} ref={} vis={} pos=({:.2f},{:.2f},{:.2f}) root_y={:.2f} bodies={} bones={} nan={} sink={} det={} on_ice={} bench={} hidden={} hip_y=[{:.2f},{:.2f}] head_y=[{:.2f},{:.2f}] feet_min={:.2f}",
              n, g.puck_ok ? 1 : 0, g.puck_pos.x, g.puck_pos.y, g.puck_pos.z, g.carrier,
              g.ref_ok ? 1 : 0, g.ref_visibility, g.ref_pos.x, g.ref_pos.y, g.ref_pos.z,
              g.ref_bones.root.y, g.bodies, g.bones_ok, g.bones_bad, g.sink, g.detached, g.on_ice,
              g.bench, g.hidden, g.hip_min, g.hip_max, g.head_min, g.head_max, g.feet_min);
  REXLOG_INFO("[visual-diag] sample {:03} renderer: frame={} draws={} ring={} skipped={} skinned={} palette={:08X}/{:016X} match={}/{} zero={} stale_transform={} stale_palette={} static={} puck_draw={} delta={:.2f}",
              n, frame, draws_total, draws.size(), skipped, skinned, pc.base, pc.hash, pc.matched,
              pc.total, zero_palette, stale_transform, stale_palette, static_draws,
              puck_draw ? 1 : 0, puck_delta);
  REXLOG_INFO("[visual-diag] sample {:03} verdict: A={} B={} C={} reasons=[{}] screenshot={} report={}",
              n, !v.guest_ok ? 1 : 0, (v.guest_ok && (!v.palette_ok || v.renderer_stale)) ? 1 : 0,
              (v.guest_ok && v.palette_ok && !v.renderer_stale) ? 1 : 0, v.reasons, png,
              report_path.string());

  if (allow_trace && TraceEnabled() && g_trace_count.load() < kMaxTraces) {
    std::lock_guard lock(g_trace_mu);
    g_trace_path = (OutDir() / "gpu_trace" / fmt::format("visual_{}_{:03}", GetCurrentProcessId(), n))
                       .string();
    g_trace_count.fetch_add(1);
    g_trace_request.store(true);
  }
}
}  // namespace

void OnDraw(const rex::graphics::RegisterFile& regs, rex::memory::Memory* memory,
            rex::graphics::Shader* vs, rex::graphics::Shader* ps, uint32_t index_count,
            uint32_t primitive, bool skipped) {
  if (!Enabled() || g_ring.size() >= kMaxDraws) return;
  DrawRecord r;
  r.vs_hash = vs ? vs->ucode_data_hash() : 0;
  r.ps_hash = ps ? ps->ucode_data_hash() : 0;
  r.index_count = index_count;
  r.primitive = primitive;
  if (skipped) r.flags |= 2;
  if (vs) {
    const auto& map = vs->constant_register_map();
    bool any = false;
    for (int i = 0; i < 4; ++i) any |= map.float_bitmap[i] != 0;
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < 256; ++i) {
      if (any && !(map.float_bitmap[i / 64] & (uint64_t(1) << (i % 64)))) continue;
      h = Fnv(&regs[0x4000 + i * 4], 16, h);
    }
    r.consts_hash = h;
  }
  if (memory) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < 96; ++i) {
      const auto vf = regs.GetVertexFetch(i);
      if (vf.type != rex::graphics::xenos::FetchConstantType::kVertex || !vf.size) continue;
      const uint32_t bytes = std::min<uint32_t>(vf.size * 4, 512);
      uint8_t buf[512];
      if (!ReadPhysical(memory, vf.address << 2, buf, bytes)) continue;
      h = Fnv(buf, bytes, h);
    }
    r.verts_hash = h;
  }
  bool vs_reads_palette = false;
  if (vs) {
    for (const auto& tb : vs->texture_bindings())
      if (tb.fetch_constant == kPaletteSlot) {
        vs_reads_palette = true;
        break;
      }
  }
  const auto pal = regs.GetTextureFetch(kPaletteSlot);
  r.row = std::bit_cast<float>(regs[kRowConst]) * 160.f;
  if (vs_reads_palette && pal.type == rex::graphics::xenos::FetchConstantType::kTexture &&
      pal.base_address && pal.format == rex::graphics::xenos::TextureFormat::k_32_32_32_32_FLOAT &&
      pal.size_2d.width == 383 && pal.size_2d.height == 159 && !pal.tiled) {
    r.flags |= 1;
    r.palette_base = pal.base_address << 12;
    r.palette_format = uint32_t(pal.format);
    r.palette_w = pal.size_2d.width + 1;
    r.palette_h = pal.size_2d.height + 1;
    r.palette_bytes = kPaletteBytes;
    r.palette_hash = PaletteHash(memory, r.palette_base);
    const int row_index = int(std::floor(r.row));
    if (row_index >= 0 && row_index < int(kPaletteRows))
      r.palette_row_hash = RowHash(memory, r.palette_base, uint32_t(row_index));
  }
  for (int i = 0; i < 4; ++i) {
    r.c36[i] = std::bit_cast<float>(regs[0x4000 + 36 * 4 + i]);
    r.c39[i] = std::bit_cast<float>(regs[0x4000 + 39 * 4 + i]);
  }
  g_ring.push_back(r);
}

void OnSwap(uint64_t frame, uint32_t draws) {
  if (!Enabled()) return;
  for (size_t i = 0; i < g_ring.size(); ++i) {
    auto& cur = g_ring[i];
    if (i < g_prev.size() && g_prev[i].vs_hash == cur.vs_hash &&
        g_prev[i].ps_hash == cur.ps_hash && g_prev[i].index_count == cur.index_count) {
      const bool consts_same = g_prev[i].consts_hash == cur.consts_hash;
      const bool verts_same = g_prev[i].verts_hash == cur.verts_hash;
      if (consts_same) cur.flags |= 4;
      if (verts_same) cur.flags |= 8;
      if (cur.flags & 1) {
        const bool row_same = g_prev[i].palette_row_hash == cur.palette_row_hash;
        if (row_same) cur.flags |= 16;
        // A skinned draw whose transform froze while its palette row moved, or whose
        // palette row froze while its transform moved, is a stale renderer input.
        if (consts_same && !row_same) cur.flags |= 32;
        if (!consts_same && row_same) cur.flags |= 64;
      }
    }
  }
  {
    std::lock_guard lock(g_mu);
    g_published.assign(g_ring.begin(), g_ring.end());
    g_published_frame = frame;
    g_published_draws = draws;
    g_published_valid = true;
  }
  g_prev.swap(g_ring);
  g_ring.clear();
  g_tex_cache_n = 0;
  g_row_cache_n = 0;
}

std::string TakeTraceRequest() {
  if (!g_trace_request.exchange(false)) return {};
  std::lock_guard lock(g_trace_mu);
  return g_trace_path;
}

void OnFrame() {
  if (!Enabled()) return;
  static bool announced = false;
  if (!announced) {
    announced = true;
    REXLOG_INFO("[visual-diag] armed: press F10 to capture visual state; periodic={} max={} trace={}",
                Periodic(), kMaxCaptures, TraceEnabled());
    if (SelfTest()) RunSelfTest();
  }
  auto* mem = REX_KERNEL_STATE()->memory();
  if (!mem) return;
  const auto now = std::chrono::steady_clock::now();
  static auto next = now;
  bool trigger = false;
  if (!TriggerFile().empty()) {
    std::error_code ec;
    if (std::filesystem::exists(TriggerFile(), ec)) {
      std::filesystem::remove(TriggerFile(), ec);
      trigger = true;
    }
  }
  const bool hotkey = (GetAsyncKeyState(VK_F10) & 1) != 0;
  if (!hotkey && !trigger && (!Periodic() || now < next)) return;
  next = now + kSampleEvery;

  const GuestState g = ReadGuestState(mem);
  // Menus have no active skater bodies. Preserve the bounded capture budget for
  // on-ice presentation, where a screenshot can be compared with its state line.
  if (!hotkey && !trigger && g.bodies < 35) return;

  std::vector<DrawRecord> draws;
  uint64_t frame = 0;
  uint32_t draws_total = 0;
  bool valid = false;
  {
    std::lock_guard lock(g_mu);
    draws = g_published;
    frame = g_published_frame;
    draws_total = g_published_draws;
    valid = g_published_valid;
  }
  const PaletteCheck pc = CheckPalette(mem, draws, g);
  Verdict v = Classify(g, draws, pc);
  if (!valid) {
    v.reasons += "; renderer_snapshot=unavailable";
  }
  const char* reason = hotkey ? "F10" : (trigger ? "trigger" : "periodic");
  Capture(g, draws, frame, draws_total, pc, v, reason, hotkey || trigger);
}
}  // namespace nhl::visual_integrity_diag
