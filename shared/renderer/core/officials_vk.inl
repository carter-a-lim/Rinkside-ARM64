#include <filesystem>
#include <fstream>

// Shared by the Vulkan and Metal command processors. Only the SDK types,
// memory reads and direct draw entry points differ between the two ports.
#if defined(NHL_METAL4_OFFICIALS)
namespace rex::gpu::metal {
namespace crew_gpu = rex::xenos;
using CrewProcessor = Metal4Officials;
#elif defined(NHL_METAL_OFFICIALS)
namespace rex::graphics::metal {
namespace crew_gpu = rex::xenos;
using CrewProcessor = MetalCommandProcessor;
#else
#include "online/client/match/scorer_banner.h"
#include "offline/presentation/referee.h"
namespace nhl::graphics {
namespace crew_gpu = rex::graphics::xenos;
using CrewProcessor = NhlVkCommandProcessor;
#endif

struct CrewProcessor::Officials {
  using Point = nhl::officials::Point;
  using Scene = nhl::officials::Scene;
#ifdef NHL_METAL_OFFICIALS
  using IndexBufferInfo = IndexBuffer;
#ifdef NHL_METAL4_OFFICIALS
  using Shader = Metal4Officials::Shader;
#else
  using Shader = rex::gpu::Shader;
#endif
  using Registers = crew_gpu::RegisterFile;
  using Texture = crew_gpu::TextureFetch;
  using Memory = rex::kernel::GuestAddressSpace;
  static constexpr auto physical = rex::kernel::kSystemHeapPhysical;
  static auto swaps(const CrewProcessor& cp) { return cp.swap_count_; }
  static auto draws(const CrewProcessor& cp) { return cp.draw_count_; }
  static uint64_t shader_hash(Shader* shader) { return shader->GetUcodeDataHash(); }
  static uint32_t goals() { return officials_host.load(std::memory_order_acquire)->goals(); }
  static int tiled_offset(int x, int y, int width) { return rex::xenos::GetTiledOffset2D(x, y, width, 3); }
  static bool copy(const void* src, void* dst, size_t bytes) {
    mach_vm_size_t copied = 0;
    return mach_vm_read_overwrite(mach_task_self(), reinterpret_cast<mach_vm_address_t>(src), bytes,
                                  reinterpret_cast<mach_vm_address_t>(dst), &copied) == KERN_SUCCESS &&
           copied == bytes;
  }
  static void submit(CrewProcessor& cp, crew_gpu::PrimitiveType type, unsigned count,
                     IndexBufferInfo* indices, bool major, bool /*extra*/ = false) {
    cp.IssueDrawDirect(type, count, indices, major);
  }
#else
  using Registers = rex::graphics::RegisterFile;
  using Texture = crew_gpu::xe_gpu_texture_fetch_t;
  using Memory = rex::memory::Memory;
  using Shader = rex::graphics::Shader;
  static constexpr auto physical = rex::memory::kSystemHeapPhysical;
  static auto swaps(const CrewProcessor& cp) { return cp.frame_log_.frames(); }
  static auto draws(const CrewProcessor& cp) { return cp.draws_this_frame_; }
  static uint64_t shader_hash(Shader* shader) { return shader->ucode_data_hash(); }
  static uint32_t goals() { return scorer_banner::GoalSequence(); }
  static int tiled_offset(int x, int y, int width) {
    return rex::graphics::texture_util::GetTiledOffset2D(x, y, width, 3);
  }
  static bool copy(const void* src, void* dst, size_t bytes) {
    return ReadProcessMemory(GetCurrentProcess(), src, dst, bytes, nullptr);
  }
  static void submit(CrewProcessor& cp, crew_gpu::PrimitiveType type, unsigned count,
                     IndexBufferInfo* indices, bool major, bool extra = false) {
    cp.rex::graphics::vulkan::VulkanCommandProcessor::IssueDraw(type, count, indices, major);
    if (extra) ++cp.draws_this_frame_;
  }
#endif
  static uint32_t swap_word(uint32_t word) {
#ifdef NHL_METAL_OFFICIALS
    return std::byteswap(word);
#else
    return _byteswap_ulong(word);
#endif
  }
  static constexpr unsigned kFetch = 0x4800, kRow = 0x4000 + 248 * 4;
  static constexpr unsigned kRowBytes = 384 * 16, kPoseBytes = 3 * kRowBytes;
  static constexpr unsigned kPaletteBytes = 32 * kRowBytes, kJerseyBytes = 172032;
  // Rows 120..122 are the official's body, head and equipment. Distinguish
  // materials by shader and atlas size, as mesh index counts vary by LOD.
  static constexpr unsigned kWidths[] = {512, 1024, 1024, 128};
  static constexpr uint64_t kBodyShader = 0xc7e8417a32b7309bULL;

  // The game culls individual parts, even when another official is in view.
  // Retain the match's static indexed mesh bindings, never its camera or
  // targets.
  struct Part {
    Shader *vs = nullptr, *ps = nullptr;
    IndexBufferInfo indices{};
    uint32_t fetch[192], skin[32];
    crew_gpu::PrimitiveType primitive{};
    int row;
    uint32_t dma[3], flags[40], vsdata[232 * 4], psdata[256 * 4], raster[3];
    uint32_t vertex[4], program[3];
  } parts[9]{}, detail[16]{};
  struct Pose {
    uint32_t data[kPoseBytes / 4];
  };
  nhl::officials::Crew crew;
  uint64_t boxed = 0;
  uint32_t allocation = 0, page = 0, source = 0;
  uint32_t match = 0;
  uint64_t frame = ~0ull;
  unsigned previous = 0, visible = 0;
  bool active = false, detailed = false, rink_pass = false;
  uint32_t drawn_camera[16]{};
  Texture palette{};
  Memory* memory = nullptr;

  ~Officials() {
    if (allocation) memory->SystemHeapFree(allocation);
  }

  void clear() {
    for (auto& part : parts) part.vs = nullptr;
    for (auto& part : detail) part.vs = nullptr;
    source = previous = visible = 0;
    palette = {};
    rink_pass = detailed = first_angle = turn_drop = false;
    newest = 0;
    display = {};
    play_fraction = 0;
    std::fill(history.begin(), history.end(), Sample{});
    crew = {};
    boxed = 0;
    sampled = play_key = pending_seek = restart_key = 0;
    playback = false;
    for (auto& row : recorded) row.key = 0;
    run.clear();
    checked_strides = false;
    for (auto& cycle : cycles) cycle.clear();
    cycle_start[0] = cycle_start[1] = 0;
    active = false;
  }

  // Render and simulation run on different threads. An object may have
  // disappeared since its pointer was read. Never dereference a stale body.
  bool read(uint32_t a, void* dst, size_t bytes) const {
    return a >= 0x10000 && a < 0xFFFF0000 &&
           copy(memory->TranslateVirtual(a), dst, bytes);
  }
  uint32_t word(uint32_t a) const {
    uint32_t value;
    return read(a, &value, 4) ? swap_word(value) : 0;
  }
  static float number(uint32_t v) { return std::bit_cast<float>(swap_word(v)); }

  bool position(uint32_t object, Point& p, bool puck = false, Point* ahead = nullptr) const {
    uint32_t body[23];
    if (!object || !read(word(object + 32), body, sizeof(body)) ||
        swap_word(body[0]) != (puck ? 0x8229746Cu : 0x822974A0u))
      return false;
    p = {number(body[12]), number(body[14])};
    if (ahead) {
      const Point v{number(body[20]), number(body[22])};
      *ahead = p + (v * 8.f).limit(4.f);
    }
    return std::abs(p.x) < 16 && std::abs(p.z) < 34;
  }

  bool scene(Scene& s) {
    s.phase = word(0x83C1D220);
    s.goals = goals();
    s.seconds = word(0x83C876B0) & 65535;
    // The online test rig can shorten the game clock itself (period_length.cpp).
    // Keep the first regulation drop with a referee even in a shortened match.
    static const int cap = [] {
      const char* value = std::getenv("NHL_TEST_PERIOD_SECONDS");
      return value ? std::atoi(value) : 0;
    }();
    if (cap > 0 && cap < 1200) s.regulation_seconds = cap;
    s.period = word(0x83C876B8);
    // Game state +432 and +440 (83403848). Exclude the 0xEE warm-up.
    uint8_t shot = 0;
    if (s.phase < 3 || s.phase > 7 || (s.period > 20 && s.period != 0xFF) ||
        !read(0x83C876C0, &shot, 1) || !position(word(0x83C1D274), s.puck, true, &s.ahead))
      return false;
    s.attempt = s.period == 0xFF || shot != 0;
    if (s.attempt) return true;
    // A cutaway can retire the native actor while the play continues.
    s.has_native = position(word(0x83C1D3B8), s.native);
    if (!s.has_native && s.phase == 3) return false;
    // 834877D8 updates the two puck-in-zone latches and the per-team
    // offside flags. Team +196 (834020C8) changes sign when ends switch.
    // A disabled ruleset leaves the zone latches stale.
    uint8_t entered[2]{}, warning[2]{}, pending = 0;
    const uint32_t rules = word(0x83C1D218);
    const bool enabled =
        rules && word(rules + 12) != 0 && read(0x83C952C8, entered, 2) && read(0x83C85EE0 + 112, warning, 2);
    s.penalty = read(nhl::skaters::kPenaltyBox + 2168, &pending, 1) && pending > 0 && pending <= 10;
    // An immediate call can skip the pending byte between two frames.
    // Read the box once per recorded tick, including coincidental minors.
    if (s.tick != newest) {
      uint8_t entries[40][48];
      if (read(nhl::skaters::Penalty(0, 0), entries, sizeof(entries))) {
        uint64_t current = 0;
        for (unsigned i = 0; i < 40; i++)
          if (entries[i][2]) current |= uint64_t{1} << i;
        s.boxed = (current & ~boxed) != 0;
        boxed = current;
      }
    }
    for (unsigned team = 0; team < 2; ++team) {
      const uint32_t club = word(0x83C1D26C + team * 4);
      if (!club) continue;
      const float attack = std::bit_cast<float>(word(club + 196));
      if (enabled && std::abs(attack) == 1.f)
        s.zones[attack > 0 ? 1 : 0] = {entered[team] == 1, warning[team] == 1};
      uint32_t slots[7];
      if (!read(club + 424, slots, sizeof(slots))) continue;
      for (unsigned slot = 0; slot < std::size(slots); ++slot) {
        auto& t = s.traffic[s.count];
        t.goalie = slot == 0;
        t.team = team;
        if (position(swap_word(slots[slot]), t.pos, false, &t.ahead)) ++s.count;
      }
    }
    return true;
  }

  bool allocate() {
    if (allocation) return true;
    allocation =
        memory->SystemHeapAlloc(kPaletteBytes + kJerseyBytes, 4096, physical);
    if (!allocation) return false;
    page = memory->GetPhysicalAddress(allocation) >> 12;
    return true;
  }

  // Use the league's actual BC1 jersey. At the three gameplay mip levels,
  // continue the vertical stripes over the bands and darken the folded seams.
  // Only this private texture is edited. Keep the crest and chest untouched.
  bool uniform(Texture t) {
    if (source && source == t.base_address) return true;
    if (!t.tiled || t.format != crew_gpu::TextureFormat::k_DXT1 || t.size_2d.width != 1023 ||
        t.size_2d.height != 1023 || !t.mip_address || t.mip_max_level < 3)
      return false;
    if (!allocate()) return false;
    auto* target = memory->TranslateVirtual<uint8_t*>(allocation) + kPaletteBytes;
    // Stage through ordinary memory. Reusing the private texture in a
    // second matchup must notify the SDK's page write tracking.
    std::vector<uint8_t> pixels(kJerseyBytes);
    auto* original = pixels.data();
    if (!copy(memory->TranslatePhysical(t.mip_address << 12), original, kJerseyBytes))
      return false;
    std::memcpy(target, original, kJerseyBytes);
    for (int width : {128, 64, 32}) {
      auto block = [&](int x, int y) {
        return tiled_offset(x, y, width);
      };
      for (int y = 0; y < width; ++y) {
        for (int x = 0; x < width; ++x) {
          const int u = std::min(x, width - 1 - x) * 1024 / width;
          const int v = y * 1024 / width;
          if (u < 252 && v >= 160 && v <= 304) {
            std::memcpy(target + block(x, y), original + block(x, width * 5 / 16), 8);
          } else if (u < 216 && v >= 600) {
            std::memcpy(target + block(x, y), original + block(width / 4, width / 3), 8);
          }
        }
      }
      target += width * width * 8;
      original += width * width * 8;
    }
    source = t.base_address;
    return true;
  }

  Texture stripes(Texture t) const {
    t.base_address = page + kPaletteBytes / 4096;
    t.mip_address = t.base_address + 32;
    t.size_2d.width = t.size_2d.height = 511;
    t.pitch = 16;
    t.mip_max_level = 2;
    return t;
  }

  // Rigid bind-to-ice transforms. Adjacent bones share the same pivot,
  // including the separate hand and finger meshes in the other skin rows.
  struct Vec {
    float x, y, z;
    Vec operator+(Vec b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vec operator-(Vec b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vec operator*(float k) const { return {x * k, y * k, z * k}; }
    float dot(Vec b) const { return x * b.x + y * b.y + z * b.z; }
    Vec cross(Vec b) const { return {y * b.z - z * b.y, z * b.x - x * b.z, x * b.y - y * b.x}; }
    Vec unit() const { return *this * (1.f / std::sqrt(std::max(.000001f, dot(*this)))); }
  };

  struct Joint {
    Vec x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1}, offset{};
    Vec rotate(Vec v) const { return x * v.x + y * v.y + z * v.z; }
    Vec apply(Vec v) const { return offset + rotate(v); }
    Joint blend(const Joint& b, float t) const {
      auto mix = [&](Vec a, Vec v) { return a + (v - a) * t; };
      return {mix(x, b.x), mix(y, b.y), mix(z, b.z), mix(offset, b.offset)};
    }
    // Keep the longitudinal and transverse axes orthogonal while blending
    // a sampled stride into a signal. No scale or shear goes into the limb.
    Joint rotation_toward(const Joint& other, float amount) const {
      const Vec forward = (z + (other.z - z) * amount).unit();
      const Vec right = (y + (other.y - y) * amount).cross(forward).unit();
      return {right, forward.cross(right), forward};
    }
    Joint anchor(Vec bind, Vec point) const { return {x, y, z, point - rotate(bind)}; }
    Joint then(const Joint& outer) const {
      return {outer.rotate(x), outer.rotate(y), outer.rotate(z), outer.apply(offset)};
    }
    static Joint pitch(float angle) {
      const float c = std::cos(angle), s = std::sin(angle);
      return {{1, 0, 0}, {0, c, s}, {0, -s, c}};
    }
    static Joint roll(float angle) {
      const float c = std::cos(angle), s = std::sin(angle);
      return {{c, s, 0}, {-s, c, 0}, {0, 0, 1}};
    }
    static Joint yaw(float angle) {
      const float c = std::cos(angle), s = std::sin(angle);
      return {{c, 0, -s}, {0, 1, 0}, {s, 0, c}};
    }
    static Joint twist(Vec axis, float angle) {
      axis = axis.unit();
      const float c = std::cos(angle), s = std::sin(angle);
      auto turn = [&](Vec v) { return v * c + axis.cross(v) * s + axis * (axis.dot(v) * (1 - c)); };
      return {turn({1, 0, 0}), turn({0, 1, 0}), turn({0, 0, 1})};
    }
    static Joint aim(Vec from, Vec to) {
      const Vec a = from.unit(), b = to.unit(), axis = a.cross(b);
      const float k = 1.f / std::max(.0001f, 1.f + a.dot(b));
      auto turn = [&](Vec v) { return v + axis.cross(v) + axis.cross(axis.cross(v)) * k; };
      return {turn({1, 0, 0}), turn({0, 1, 0}), turn({0, 0, 1})};
    }
  };

  static uint32_t encode(float f) { return swap_word(std::bit_cast<uint32_t>(f)); }

  // Capture the game's own official in motion. Keep poses in rink metres
  // relative to his pelvis and heading, so each official can skate a
  // different route. Only full strides can be reused in later matches.
  struct Step {
    Joint bones[128];
    bool legs_only = false;
    Vec foot(int leg) const { return bones[leg].apply({leg == 112 ? .126f : -.126f, .175f, -.033f}); }
  };

  // One source pose per tick, shared by the four officials. The native
  // skin texture can be stale or absent when the replay camera pans away.
  // Keep just the most recent 34 seconds (6 MiB), then use the stride loops.
  struct RecordedStep {
    uint32_t key = 0;
    int reporting = -1;
    Step step;
  };
  std::vector<RecordedStep> recorded = std::vector<RecordedStep>(1024);
  uint32_t play_key = 0;
  float play_fraction = 0;

  bool recorded_step(Step& out) const {
    if (!play_key) return false;
    const auto& a = recorded[play_key % recorded.size()];
    const auto& b = recorded[(play_key + 1) % recorded.size()];
    if (a.key != play_key || a.reporting != display.reporting) return false;
    if (play_fraction == 0 || b.key != play_key + 1 || b.reporting != a.reporting ||
        a.step.legs_only != b.step.legs_only)
      out = a.step;
    else {
      out.legs_only = a.step.legs_only;
      for (int n = 0; n < 128; ++n) out.bones[n] = a.step.bones[n].blend(b.step.bones[n], play_fraction);
    }
    return true;
  }

  std::vector<Step> run, cycles[2];
  uint32_t cycle_start[2]{};
  Point previous_hip{};
  float previous_height = 0;
  uint32_t sampled = 0;
  int direction = 0;

  // Raw, local 30 Hz poses from this game's referee. Keep private
  // resource files separate from the writable per-profile cache.
  bool checked_strides = false;
  static const char* stride_name(int dir) {
    return dir ? "official-backward-v1.bin" : "official-forward-v1.bin";
  }
  static bool load_stride(const std::filesystem::path& path, std::vector<Step>& cycle) {
    static_assert(sizeof(Joint) == 12 * sizeof(float));
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    constexpr std::streamoff bytes = sizeof(Step::bones);
    const auto size = static_cast<std::streamoff>(file.tellg());
    if (size < 14 * bytes || size > 30 * bytes || size % bytes) return false;
    file.seekg(0);
    std::vector<Step> frames(size / bytes);
    float low = 0, high = 0;
    for (auto& step : frames) {
      if (!file.read(reinterpret_cast<char*>(step.bones), bytes)) return false;
      for (const auto& b : step.bones) {
        if (!(b.offset.dot(b.offset) < 64.f)) return false;
        for (Vec axis : {b.x, b.y, b.z})
          if (!(axis.dot(axis) <= 1.1f)) return false;
      }
      const float y = step.bones[0].apply({0, 1.094f, 0}).y;
      if (!(y > .72f && y < 1.1f)) return false;
      const float lead = step.foot(112).z - step.foot(118).z;
      low = std::min(low, lead);
      high = std::max(high, lead);
    }
    if (low >= -.07f || high <= .07f) return false;
    cycle.swap(frames);
    return true;
  }

  void load_strides() {
    if (checked_strides) return;
    checked_strides = true;
    const auto* local = std::getenv("NHL_OFFICIALS_STRIDES");
    for (int dir : {0, 1}) {
      const auto* name = stride_name(dir);
      if (!(local && load_stride(std::filesystem::path(local) / name, cycles[dir])))
        load_stride(std::filesystem::path("cache") / name, cycles[dir]);
      if (!cycles[dir].empty() && std::getenv("NHL_OFFICIALS_TRACE"))
        REXLOG_INFO("[officials-ready] backwards={} frames={}", dir, cycles[dir].size());
    }
  }

  // Compare both ankles and hands across a four-frame overlap. Only
  // loop a full stride with a matching recovery, never a turn or stop.
  void finish_run(uint32_t tick) {
    constexpr int overlap = 4;
    float best = .8f;
    int start = 0, length = 0;
    for (int n = 14; n <= 30; ++n) {
      for (int j = 0; j + n + overlap <= int(run.size()); ++j) {
        float error = 0;
        for (int k = 0; k < overlap; ++k) {
          const auto& a = run[j + k];
          const auto& b = run[j + n + k];
          auto sq = [](Vec d) { return d.dot(d); };
          for (int leg : {112, 118}) error += sq(a.foot(leg) - b.foot(leg));
          for (int arm : {54, 85}) {
            const Vec wrist{arm == 54 ? .484f : -.484f, 1.332f, .282f};
            error += .23f * sq(a.bones[arm].apply(wrist) - b.bones[arm].apply(wrist));
          }
        }
        // A glide matches its own endpoints perfectly. Require the skates
        // to trade the lead before accepting a loop for the whole match.
        if (error >= best) continue;
        float low = 0, high = 0;
        for (int k = 0; k < n; ++k) {
          const auto& step = run[j + k];
          const float lead = step.foot(112).z - step.foot(118).z;
          low = std::min(low, lead);
          high = std::max(high, lead);
        }
        if (low < -.07f && high > .07f) {
          best = error;
          start = j;
          length = n;
        }
      }
    }
    if (length) {
      auto& cycle = cycles[direction];
      cycle_start[direction] = tick;
      cycle.assign(run.begin() + start, run.begin() + start + length);
      for (int k = 0; k < overlap; ++k) {
        for (int i = 0; i < 128; i++) {
          auto& joint = cycle[k].bones[i];
          joint = run[start + length + k].bones[i].blend(joint, float(k) / (overlap - 1));
        }
      }
      // Reuse a clean native stride on subsequent launches as well.
      std::ofstream file(std::filesystem::path("cache") / stride_name(direction), std::ios::binary);
      if (file)
        for (const auto& step : cycle)
          file.write(reinterpret_cast<const char*>(step.bones), sizeof(step.bones));
      if (std::getenv("NHL_OFFICIALS_TRACE"))
        REXLOG_INFO("[officials-stride] backwards={} frames={} match={:.3f}", direction, length, best);
    }
    run.clear();
  }

  // The game skins its referee every rendered frame, including between
  // replay keys. His body pointer is for positioning, not pose validity.
  bool read_step(Texture bones, Step& out, Vec& root, Point& facing, bool& hands_down) const {
    Pose native;
    auto* src = memory->TranslatePhysical<const uint8_t*>(bones.base_address << 12);
    if (!copy(src + 120 * kRowBytes, &native, kRowBytes)) return false;
    auto bone = [&](unsigned n) {
      auto* m = native.data + 12 * n;
      auto column = [&](int j) { return Vec{number(m[j]), number(m[4 + j]), number(m[8 + j])}; };
      return Joint{column(0), column(1), column(2), column(3)};
    };
    const Joint pelvis = bone(0);
    facing = {pelvis.z.x, pelvis.z.z};
    root = pelvis.apply({0, 1.094f, 0});
    if (!(root.y > .72f && root.y < 1.15f && std::abs(root.x) < 16 && std::abs(root.z) < 34)) return false;
    for (unsigned n = 0; n < kRowBytes / 4; ++n)
      if (!(std::abs(number(native.data[n])) < 64.f)) return false;
    hands_down = bone(54).apply({.484f, 1.332f, .282f}).y < 1.3f &&
                 bone(85).apply({-.484f, 1.332f, .282f}).y < 1.3f;
    const auto local = Joint::yaw(-std::atan2(pelvis.z.x, pelvis.z.z)).anchor({root.x, 0, root.z}, {});
    for (int i = 0; i < 128; ++i) {
      const Joint m = bone(i);
      // Leave empty padding rows neutral. Applying the inverse translation
      // would store the rink origin and invalidate strides near the boards.
      const bool padding = i >= 122 && m.x.dot(m.x) + m.y.dot(m.y) + m.z.dot(m.z) == 0.f;
      out.bones[i] = padding ? Joint{} : m.then(local);
    }
    out.legs_only = false;
    return true;
  }

  // Keep a clean shirt over the current hips during a call. If a match
  // starts with a raised hand, use only the native lower body until the
  // first clean upper body is available.
  static void mask_call(Step& step, const Step* clean) {
    if (!clean || clean->legs_only) {
      step.legs_only = true;
      return;
    }
    const Vec bind{0, 1.094f, 0};
    const Vec shift = step.bones[0].apply(bind) - clean->bones[0].apply(bind);
    for (int n = 1; n < 110; ++n) {
      step.bones[n] = clean->bones[n];
      step.bones[n].offset = step.bones[n].offset + shift;
    }
  }

  // Only the replay history and optional pace-matched loops run at 30 Hz.
  void sample(const Scene& s, Texture bones) {
    load_strides();
    const int reporter = crew.reporting;
    const bool live_stride = crew.live && !crew.at_dot && !crew.scoring_end && !crew.attempt;
    const auto& previous_step = recorded[newest % recorded.size()];
    const bool carry = newest && s.tick > newest && s.tick - newest <= 4 && previous_step.key == newest &&
                       previous_step.reporting == reporter;
    const bool consecutive = sampled && sampled + 1 == s.tick;
    auto& frame_step = recorded[s.tick % recorded.size()];
    frame_step.key = 0;
    Vec root{};
    Point facing{};
    bool hands_down = false;
    const bool valid = (live_stride || (reporter >= 0 && s.has_native)) &&
                       read_step(bones, frame_step.step, root, facing, hands_down);
    const Point hip{root.x, root.z};
    const Point v = (hip - previous_hip) * 30.f;
    const bool stable = consecutive && std::abs(root.y - previous_height) < .055f;
    const bool usable = valid && live_stride && (!consecutive || stable);
    const bool call = s.penalty || !hands_down;
    const float forward = valid ? v.dot(facing) : 0.f;
    const bool skating = usable && stable && !call && root.y > .74f && root.y < 1.01f &&
                         std::abs(forward) > 2.f && v.length() < 11.f;
    if (usable || (valid && reporter >= 0)) {
      if (usable && call) mask_call(frame_step.step, carry ? &previous_step.step : nullptr);
      frame_step.key = s.tick;
      frame_step.reporting = reporter;
    }
    if (valid) {
      previous_hip = hip;
      previous_height = root.y;
    }
    sampled = valid && live_stride ? s.tick : 0;
    const int backwards = forward < 0;
    if (!skating || backwards != direction || run.size() >= 34) finish_run(s.tick);
    if (skating) {
      direction = backwards;
      if (cycles[direction].empty()) run.push_back(frame_step.step);
    }

    // Fade out the last clean stride instead of switching between a
    // crouch and the planted pose. Hold a call if the actor is culled.
    const float fade = .15f * std::clamp(s.tick - newest, 1u, 4u);
    bool needed = false;
    for (int i = 0; i < 4; ++i) {
      auto& skater = crew.skaters[i];
      const float pace = skater.velocity.dot({std::sin(skater.heading), std::cos(skater.heading)});
      const bool have_cycle = !cycles[skater.backward >= .5f].empty();
      const bool same_pace = skating && pace * forward > 0 && std::abs(pace - forward) < 1.2f;
      const bool matches = reporter >= 0 ? i == reporter && (valid || carry)
                                         : usable && (!have_cycle || same_pace);
      if (!carry) skater.native = usable && !have_cycle ? 1.f : 0.f;
      skater.native += std::clamp(float(matches) - skater.native, -fade, fade);
      needed |= skater.native > 0;
    }
    if (carry && needed && !frame_step.key) {
      frame_step = previous_step;
      frame_step.key = s.tick;
    }
  }

  // Pose in the official's own skating frame. The phase comes from distance
  // travelled, so a replay pause, reversal or slow motion also drives the feet.
  void skate(unsigned i, uint32_t* data, const Step* stock) const {
    const auto& p = display.skaters[i];
    const float drive = p.drive;
    const float phase = p.stride + i * 4.f;
    // Sit facing into the rink, including on the curved corner glass.
    // The contact point is the hip above the dasher, never the blades.
    const float tuck = p.perch;
    const float side_wall = p.pos.x < 0 ? 1.f : -1.f;
    const float corner = std::clamp(p.pos.z, -21.95f, 21.95f) - p.pos.z;
    const float inward = std::atan2(side_wall * (std::abs(p.pos.x) - 4.42f), corner);
    const Joint facing = Joint::yaw(p.heading + std::remainder(inward - p.heading, 6.2831853f) * tuck);
    const float seat = i >= 2 ? .61f : .43f;
    const Joint world = facing.anchor({}, Vec{p.pos.x, 0, p.pos.z} - facing.z * (seat * tuck));
    const float report = int(i) == display.reporting && stock ? p.native : 0.f;
    const bool direct = stock && display.reporting < 0;
    const float live = direct ? p.native : 0.f;
    // Cached strides are ready at the draw. Fade new ones in on the recorded timeline.
    auto learned = [&](int dir) {
      if (cycles[dir].empty() || play_key < cycle_start[dir]) return 0.f;
      if (!cycle_start[dir]) return 1.f;
      return std::min(1.f, (float(play_key - cycle_start[dir]) + play_fraction) / 8.f);
    };
    const float front = learned(0) * (1.f - p.backward);
    const float back = learned(1) * p.backward;
    const float loop = front + back;
    const float moving = loop * (1.f - live) + live;
    auto stride = [&](int dir) {
      const auto& cycle = cycles[dir];
      const auto size = std::max<size_t>(1, cycle.size());
      const float time = std::fmod(phase, float(size));
      const size_t a = size_t(time), b = (a + 1) % size;
      return [&cycle, a, b, t = time - float(a)](int n) {
        return cycle[a].bones[n].blend(cycle[b].bones[n], t);
      };
    };
    const auto forward = stride(0), backward = stride(1);
    const Vec pelvis{0, 1.094f, 0};
    const float standing = 1.035f - .09f * drive;
    const Vec centre{0, standing + (1.225f - standing) * tuck + .32f * tuck * (1.f - tuck), 0};
    // Signals replace only the upper body. A raised hand in the source
    // palette must never be copied onto the rest of the crew.
    const float signal = live > 0 && stock->legs_only ? 1.f : std::max({p.raised, p.wave, p.point});
    const float weight = moving * std::min(1.f, drive * 4.f) * (1.f - tuck);
    auto motion = [&](int n) {
      if (!loop) return stock->bones[n];
      Joint step = front ? forward(n) : backward(n);
      if (front && back) step = step.blend(backward(n), back / loop);
      if (live > 0) step = step.blend(stock->bones[n], live / moving);
      return step;
    };
    const Vec hip_offset = weight > 0 ? (motion(0).apply(pelvis) - centre) * weight : Vec{};
    const Vec transfer = hip_offset * signal;
    // Retarget only the announcement above the belt. Keep this referee's
    // pelvis, skates and position, including when the camera cuts away.
    const Vec correction = report > 0 ? centre + hip_offset - stock->bones[0].apply(pelvis) : Vec{};
    auto pose = [&](int first, int last, const Joint& local, bool articulated = false) {
      for (int n = first; n <= last; ++n) {
        const bool upper = n >= 1 && n < 110;
        const float blend = articulated ? 0.f : upper ? weight * (1.f - signal) : weight;
        Joint transform = blend > 0 ? local.blend(motion(n), blend) : local;
        if (upper) {
          transform.offset = transform.offset + transfer;
          if (report > 0) {
            Joint call = stock->bones[n];
            call.offset = call.offset + correction;
            transform = transform.blend(call, report);
          }
        }
        const Joint m = transform.then(world);
        const uint32_t encoded[12] = {encode(m.x.x), encode(m.y.x), encode(m.z.x), encode(m.offset.x),
                                      encode(m.x.y), encode(m.y.y), encode(m.z.y), encode(m.offset.y),
                                      encode(m.x.z), encode(m.y.z), encode(m.z.z), encode(m.offset.z)};
        std::memcpy(data + n * 12, encoded, sizeof(encoded));
      }
    };
    const Joint hips = Joint{}.anchor(pelvis, centre);
    const Joint torso = Joint::pitch(.17f + .16f * drive - .10f * tuck).anchor(pelvis, centre);
    const Vec neck{0, 1.678f, -.029f};
    const Joint head = Joint::pitch(.055f).then(Joint::yaw(p.look)).anchor(neck, torso.apply(neck));
    pose(0, 0, hips);
    pose(1, 4, torso);
    pose(5, 47, head);

    for (int half = 0; half < 2; ++half) {
      const float side = half ? -1.f : 1.f;
      const int arm = 49 + half * 31;
      const Vec shoulder{side * .207f, 1.555f, -.031f};
      const Vec elbow{side * .404f, 1.396f, .039f};
      const Vec wrist{side * .484f, 1.332f, .282f};
      const float high = half ? 0.f : p.raised;
      const float point = half ? 0.f : p.point;
      const float gesture = std::min(1.f, p.wave + high + point);
      // Build the arm in its lowered frame. Unbend the elbow there, then
      // lift the entire chain about one transverse axis at the shoulder.
      const float bend_elbow = half ? 0.f : p.windup;
      const float brace = tuck * (1.f - gesture);
      const float lift = 1.14f * point + .54f * bend_elbow - .34f * brace;
      const float arm_angle = .14f + 1.43f * p.wave - .14f * point + .15f * brace;
      const Joint shoulder_turn = Joint::roll(side * arm_angle).then(Joint::pitch(-lift));
      const Joint rest = Joint::roll(-side * .892f).then(Joint::pitch(.27f));
      Joint upper = rest.then(Joint::pitch(.08f - .16f * gesture)).then(shoulder_turn);
      // Fingers run along +Z in the bind pose. Both thumbs face forward
      // at rest, palms inward. The forearm straightens as the arm rises.
      const Joint grip{{0, 0, -side}, {side, 0, 0}, {0, -1, 0}};
      // Lead with the elbow. The forearm rises past it before snapping
      // down in line with the upper arm. Keep the thumb on top throughout.
      const float flex = .35f - .27f * gesture + .58f * drive * (1.f - gesture) + 1.38f * bend_elbow;
      const Joint forearm = grip.then(Joint::pitch(-flex)).then(shoulder_turn);
      // These are bind corrections, constant from rest through arm-up.
      // The washout, goal point and board brace have their own grips.
      const float neutral = side * (1.f - std::max({p.wave, point, brace}));
      upper = Joint::twist(elbow - shoulder, -.54f * neutral).then(upper);
      const Joint turn = Joint::roll(1.12f * point + .65f * neutral);
      const Joint cuff = Joint::roll(.78f * point + 1.37f * neutral);
      Joint lower = Joint::aim(wrist - elbow, {0, 0, 1}).then(cuff).then(forearm);
      Joint hand = turn.then(forearm).then(Joint::pitch(-.25f * point));
      // Share the lift with the collar so the jersey has room to fold.
      Joint collar = torso;
      if (high > 0) {
        const Vec sternum{.022f, 1.610f, .050f};
        collar = Joint::pitch(-1.35f * high).then(Joint::roll(.30f * high)).anchor(sternum, sternum).then(torso);
      }
      const bool articulated = point > 0 || high > 0;
      Vec pivot = collar.apply(shoulder);
      if (articulated && weight > 0) {
        // Interpolate orientations, never the two endpoint positions.
        // Finish leaving the stride before the forearm swings past vertical.
        const float blend = weight * (1.f - signal);
        const float follow = blend * std::max(0.f, 1.f - point * 2.f);
        pivot = pivot + (motion(arm).apply(shoulder) - pivot) * blend;
        upper = upper.rotation_toward(motion(arm), follow);
        lower = lower.rotation_toward(motion(arm + 2), follow);
        hand = hand.rotation_toward(motion(arm + 5), follow);
      }
      if (high > 0) {
        const Joint raise = Joint::pitch(-3.02f * high);
        upper = upper.then(raise);
        lower = lower.then(raise);
        hand = hand.then(raise);
      }
      upper = upper.anchor(shoulder, pivot);
      lower = lower.anchor(elbow, upper.apply(elbow));
      hand = hand.anchor(wrist, lower.apply(wrist));
      pose(arm - 1, arm - 1, collar);
      // The shoulder seam rides with the upper sleeve. The forearm's
      // helper bones share the same hinge and wrist axis.
      const Vec radius = wrist - elbow;
      const Joint hinge = upper.then(Joint::aim(upper.rotate(radius), lower.rotate(radius)));
      // Both rotations agree on the elbow-to-wrist axis. Halve the
      // roll in the perpendicular plane to keep the entire seam on axis.
      const Vec seam = radius.cross({0, 1, 0});
      const Vec start = hinge.rotate(seam), end = lower.rotate(seam);
      const Joint middle = hinge.then(Joint::aim(start, start + end));
      pose(arm, arm + 1, upper, articulated);
      pose(arm + 2, arm + 2, lower, articulated);
      pose(arm + 3, arm + 3, hinge.anchor(elbow, upper.apply(elbow)), articulated);
      pose(arm + 4, arm + 4, middle.anchor(elbow, upper.apply(elbow)), articulated);
      pose(arm + 5, arm + 29, hand, articulated);

      // Stable planted stance for stops, signals and a tuck at the wall.
      // In motion the native ankle and blade matrices pass through intact.
      const int leg = 110 + half * 6;
      const Vec hip{side * .115f, 1.089f, .014f};
      const Vec knee{side * .118f, .629f, .038f};
      const Vec ankle{side * .126f, .175f, -.033f};
      const Vec origin = hips.apply(hip);
      // Knees over the ice, shins hanging down from horizontal thighs.
      const Vec blade{side * (.222f - .045f * tuck), .175f + .565f * tuck, -.03f + (i >= 2 ? .355f : .465f) * tuck};
      const float dy = blade.y - origin.y;
      const Point reach2 = Point{blade.x - origin.x, blade.z - origin.z}.limit(
          std::sqrt(std::max(0.f, .915f * .915f - dy * dy)));
      const Vec delta{reach2.x, dy, reach2.z};
      const float length = std::sqrt(delta.dot(delta));
      const Vec axis = delta.unit();
      const Vec pole{side * (.1f + .36f * drive), 0, 1};
      const Vec bend = (pole - axis * pole.dot(axis)).unit();
      constexpr float thigh = .4606f, shin = .4596f;
      const float along = .5f * (length + (thigh * thigh - shin * shin) / length);
      const Vec mid = origin + axis * along + bend * std::sqrt(std::max(0.f, thigh * thigh - along * along));
      const Joint femur = Joint::aim(knee - hip, mid - origin).anchor(hip, origin);
      const Joint calf = Joint::aim(ankle - knee, origin + delta - mid).anchor(knee, femur.apply(knee));
      const Joint skate = Joint::yaw(side * .08f).anchor(ankle, calf.apply(ankle));
      pose(leg, leg, femur);
      pose(leg + 1, leg + 1, calf);
      pose(leg + 2, leg + 4, skate);
      pose(leg + 5, leg + 5, femur);
    }
    pose(122, 127, hips);
    std::memcpy(data + 128 * 12, data, kRowBytes);
    std::memcpy(data + 256 * 12, data, kRowBytes);
  }

  void place(unsigned i, const Pose& native, const Step* stock = nullptr) {
    auto* data = memory->TranslateVirtual<uint32_t*>(allocation + i * kPoseBytes);
    if (!display.at_dot || int(i) != display.dropper) {
      skate(i, data, stock);
      return;
    }
    // Rotate the complete native release animation about the centre dot.
    // The palette is in guest byte order, unlike the puck's float registers.
    for (int j = 0; j < 384 * 12; ++j)
      data[j] = j % 12 / 4 == 1 ? native.data[j] : encode(-number(native.data[j]));
  }

  // Record formations with the game's replay keys. In instant replay the
  // playhead is clip-relative, but the decoded A/B bucket entries retain
  // absolute frame numbers (ReplayHeap seek, 0x82D62500).
  struct Sample {
    uint32_t key = 0;
    nhl::officials::Formation formation;
  };
  static constexpr unsigned kHistory = 4096;
  std::vector<Sample> history = std::vector<Sample>(kHistory);
  nhl::officials::Formation display;
  uint32_t newest = 0;
  bool playback = false;

  uint32_t pending_seek = 0, restart_key = 0;

  bool timeline(Scene& s, Texture bones) {
    const uint32_t module = word(0x83C31E9C);
    // A missing recording head during a seek is not a match change.
    const uint32_t key = module ? word(module + 0x43D8) : 0;
    if (!key) return play_key && (playback || word(0x83C1D274) == match);
    // Read t and the two bucket/index pairs together. ReplayHeap walks
    // intermediate buckets even on a paused frame. During that walk A
    // can point to a different play and B to the end of the recording.
    uint32_t cursor[16]{};
    if (!read(0x83BE3778, cursor, sizeof(cursor))) return play_key != 0;
    auto decoded = [&](int slot) {
      const uint32_t bucket = swap_word(cursor[slot]);
      const uint32_t index = swap_word(cursor[slot + 1]);
      return bucket && index < 8 ? word(bucket + index * 228 + 240) : 0u;
    };
    const uint32_t a = decoded(11), b = decoded(14);
    const float fraction = number(cursor[0]);
    const bool pair = a && b && b == a + 1 && fraction >= 0 && fraction <= 1;
    const bool replay_flag = (word(module + 0x43DC) >> 24) == 1;
    // Paused Instant Replay can leave the broadcast replay flag clear.
    playback = replay_flag || (pair && key > a && key - a > 6) || (playback && key == newest);
    // The recorder can briefly publish an older head with the replay
    // bit clear. Only a confirmed restart should discard an entire match.
    if (key < newest && !playback) {
      if (!restart_key || key <= restart_key || key - restart_key > 8) {
        restart_key = key;
        return play_key != 0;
      }
      clear();
      return false;
    }
    restart_key = 0;
    if (playback) {
      if (!pair) return play_key != 0;
      // Fast scrubbing advances about 1.5 keys per frame at 60 Hz.
      // Confirm a large seek on the next coherent pair. A single stray
      // read must not teleport a linesman to another point in the clip.
      auto close = [](uint32_t x, uint32_t y) { return std::max(x, y) - std::min(x, y) <= 8; };
      if (play_key && !close(a, play_key) && !(pending_seek && close(a, pending_seek))) {
        pending_seek = a;
        return true;
      }
    }
    pending_seek = 0;
    if (!playback) {
      s.tick = key;
      if (!scene(s)) return play_key && s.phase >= 3 && s.phase <= 7 && key >= newest && key - newest <= 3;
      if (newest != key) {
        crew.update(s);
        sample(s, bones);
        history[key % kHistory] = {key, crew};
        newest = key;
      }
    }
    if (!newest) return false;
    const auto& first = history[a % kHistory];
    const auto& next = history[b % kHistory];
    const bool known = pair && first.key == a;
    if (playback && !known) {
      // Cuts sometimes skip a few recorded keys. Hold the closest pose
      // instead of dropping the whole crew. Allow a longer lead-in to
      // the first draw, before a skater pass has captured the uniform.
      for (unsigned off = 1; off <= 100; ++off) {
        const auto& prior = history[(a - off) % kHistory];
        if (a > off && prior.key == a - off) {
          play_fraction = 0;
          play_key = prior.key;
          display = prior.formation;
          return true;
        }
        const auto& other = history[(a + off) % kHistory];
        if (other.key && other.key == a + off) {
          play_fraction = 0;
          play_key = other.key;
          display = other.formation;
          return true;
        }
      }
      // A clip can extend beyond the local ring. Do not toggle back
      // to one referee or change the interpolation of the held pose.
      return play_key != 0;
    }
    play_fraction = 0;
    play_key = known ? a : newest;
    display = known ? first.formation : static_cast<const nhl::officials::Formation&>(crew);
    if (known && next.key == b && display.at_dot == next.formation.at_dot &&
        display.dropper == next.formation.dropper && display.attempt == next.formation.attempt &&
        display.reporting == next.formation.reporting) {
      play_fraction = fraction;
      for (int i = 0; i < 4; ++i) {
        auto& p = display.skaters[i];
        const auto& q = next.formation.skaters[i];
        p.pos = p.pos + (q.pos - p.pos) * fraction;
        p.heading += std::remainder(q.heading - p.heading, 6.2831853f) * fraction;
        p.velocity = p.velocity + (q.velocity - p.velocity) * fraction;
        p.look += (q.look - p.look) * fraction;
        p.stride += (q.stride - p.stride) * fraction;
        p.drive += (q.drive - p.drive) * fraction;
        p.point += (q.point - p.point) * fraction;
        p.windup += (q.windup - p.windup) * fraction;
        p.perch += (q.perch - p.perch) * fraction;
        p.native += (q.native - p.native) * fraction;
        p.backward += (q.backward - p.backward) * fraction;
        p.wave += (q.wave - p.wave) * fraction;
        p.raised += (q.raised - p.raised) * fraction;
      }
    }
    static const bool trace = std::getenv("NHL_OFFICIALS_TRACE") != nullptr;
    if (trace && frame % 10 == 0) {
      float clearance = 99.f;
      for (int j = 0; j < s.count; ++j)
        for (int i = 0; i < 2; ++i)
          clearance = std::min(clearance, (crew.skaters[i].pos - s.traffic[j].pos).length());
      REXLOG_INFO(
          "[officials] period={} phase={} clock={} drop={} key={} "
          "view={}/{}+{:.2f} replay={} puck={:.1f}/{:.1f} refs={:.1f}/{:.1f} "
          "lines={:.1f}/{:.1f} wall={} wave={:.1f}/{:.1f} arm={:.1f}/{:.1f} "
          "penalty={} refsUp={:.1f}/{:.1f} zone={}/{} off={}/{} clearance={:.2f} dropPos={:.1f}/{:.1f} "
          "back={} returning={} point={:.2f}/{:.2f} perch={:.2f}/{:.2f} refX={:.1f}/{:.1f} "
          "lineX={:.1f}/{:.1f} lineHop={:.2f}/{:.2f} reporting={} attempt={}",
          s.period, s.phase, s.seconds, display.dropper, key, a, b, fraction, playback, s.puck.x, s.puck.z,
          display.skaters[0].pos.z, display.skaters[1].pos.z, display.skaters[2].pos.z,
          display.skaters[3].pos.z, crew.wall, display.skaters[2].wave, display.skaters[3].wave,
          display.skaters[2].raised, display.skaters[3].raised, s.penalty, display.skaters[0].raised,
          display.skaters[1].raised, s.zones[0].entered, s.zones[1].entered, s.zones[0].offside,
          s.zones[1].offside, clearance, display.skaters[display.dropper].pos.x,
          display.skaters[display.dropper].pos.z, crew.backing, crew.returning, display.skaters[0].point,
          display.skaters[1].point, display.skaters[0].perch, display.skaters[1].perch,
          display.skaters[0].pos.x, display.skaters[1].pos.x, display.skaters[2].pos.x,
          display.skaters[3].pos.x, display.skaters[2].perch, display.skaters[3].perch, display.reporting,
          display.attempt);
    }
    return true;
  }

  bool turn_drop = false, first_angle = false;
  int native_index() const {
    return display.at_dot && !turn_drop ? display.dropper : -1;
  }
  bool original() const { return native_index() >= 0; }

  void prepare(Texture bones) {
    active = false;
    visible = 0;
    first_angle = turn_drop = false;
    bool ready = source != 0;
    for (int k = 0; k < 7; k++) ready &= parts[k].vs != nullptr;
    if (!ready) {
      // The first broadcast camera precedes the regular gameplay meshes.
      // Rotate the native palette directly until we have a full crew.
      const uint32_t phase = word(0x83C1D220);
      if ((phase != 3 && phase != 2) || word(0x83C876B8) == 0xFF || (word(0x83C876C0) >> 24)) return;
      Point puck;
      if (!position(word(0x83C1D274), puck, true) || std::abs(puck.z) > 3.f || !allocate()) return;
      Pose native;
      auto* src = memory->TranslatePhysical<const uint8_t*>(bones.base_address << 12);
      if (!copy(src + 120 * kRowBytes, &native, kPoseBytes))
        return;
      const float hip = number(native.data[3]) + 1.094f * number(native.data[1]);
      if (std::abs(hip) > 6.f || !(hip < -.1f || (std::abs(hip) <= .1f && number(native.data[2]) > 0)))
        return;
      display.at_dot = display.holding = display.centre = true;
      display.dropper = 0;
      display.reporting = -1;
      first_angle = turn_drop = true;
      place(0, native);
      if (std::getenv("NHL_OFFICIALS_TRACE") && frame % 15 == 0)
        REXLOG_INFO("[officials-intro] phase={} hip={:.2f}", phase, hip);
      return;
    }
    const auto last_key = newest;
    Scene scene_data{};
    if (!timeline(scene_data, bones)) return;
    Pose current;
    turn_drop = false;
    Step stock;
    bool have_stock = false;
    const bool skating = !playback && scene_data.tick == newest && crew.live && !crew.at_dot &&
                         !crew.scoring_end && !crew.attempt && !display.at_dot && display.reporting < 0;
    if (skating) {
      const auto& first = recorded[newest % recorded.size()];
      const bool current_pose = first.key == newest && first.reporting < 0;
      // The first draw for a key already read the palette in sample().
      // On later draws use the live Windows path, including the blades.
      if (last_key == newest) {
        Vec root{};
        Point facing{};
        bool hands_down = false;
        have_stock = current_pose && read_step(bones, stock, root, facing, hands_down) &&
                     (!sampled || std::abs(root.y - previous_height) < .055f);
        if (have_stock && (scene_data.penalty || !hands_down))
          mask_call(stock, &first.step);
      }
      if (!have_stock && current_pose) {
        stock = first.step;
        have_stock = true;
      }
    }
    if (!have_stock) have_stock = recorded_step(stock);
    auto* src = memory->TranslatePhysical<const uint8_t*>(bones.base_address << 12);
    if (display.at_dot && display.centre &&
        copy(src + 120 * kRowBytes, &current, kPoseBytes)) {
      // The simulation actor can still be approaching the dot at setup.
      // Use the rendered pelvis for this frame, including when scrubbing.
      const auto* m = current.data;
      const float hip_x = number(m[3]) + 1.094f * number(m[1]);
      turn_drop = std::abs(hip_x) > .1f ? hip_x < 0 : number(m[2]) > 0;
      static const bool trace = std::getenv("NHL_OFFICIALS_TRACE") != nullptr;
      if (trace && frame % 20 == 0)
        REXLOG_INFO("[officials-draw] drop={} hipX={:.2f} facingX={:.2f} turn={}", display.dropper, hip_x,
                    number(m[2]), turn_drop);
    }
    // A later pass can use a different camera. Prepare all four palettes
    // once, then cull independently for each view.
    for (unsigned i = 0; i < 4; ++i) {
      if (int(i) == native_index()) continue;
      place(i, current, have_stock ? &stock : nullptr);
      if (skating && last_key != newest && newest - crew.release < 180 && std::getenv("NHL_OFFICIALS_TRACE")) {
        [[maybe_unused]] const auto& skater = display.skaters[i];
        const auto* rows = memory->TranslateVirtual<uint32_t*>(allocation + i * kPoseBytes);
        [[maybe_unused]] const auto ankle = [&](int n) {
          const auto* m = rows + 12 * n;
          return number(m[4]) * (n == 112 ? .126f : -.126f) + number(m[5]) * .175f -
                 number(m[6]) * .033f + number(m[7]);
        };
        REXLOG_INFO("[officials-feet] key={} id={} speed={:.2f} stock={} legs={} source={:.4f}/{:.4f} blades={:.4f}/{:.4f}",
                    newest, i, skater.velocity.length(), have_stock, have_stock && stock.legs_only,
                    have_stock ? stock.foot(112).y : 0.f, have_stock ? stock.foot(118).y : 0.f,
                    ankle(112), ankle(118));
      }
      visible |= 1u << i;
    }
    active = true;
  }

  unsigned in_view(const Registers& regs) const {
    if (playback || regs[0x2104] != 15) return visible;
#ifndef NHL_METAL_OFFICIALS
    if (!nhl::frame_pacing::InGameplay()) return visible;
#endif
    unsigned mask = visible;
    for (unsigned i = 0; i < 4; ++i) {
      const auto p = display.skaters[i].pos;
      auto clip = [&](unsigned j) {
        auto v = [&](unsigned r) { return std::bit_cast<float>(regs[0x4030 + r * 4 + j]); };
        return p.x * v(0) + v(1) + p.z * v(2) + v(3);
      };
      const float w = clip(3);
      if (w < 0 || std::abs(clip(0)) > w + 3.f || std::abs(clip(1)) > w + 5.f) mask &= ~(1u << i);
    }
    return mask;
  }

  // The SDK primitive processor reads the three DMA registers directly,
  // including the vertex count and index address, even on indexed draws.
  static void snapshot(const Registers& regs, Part& part) {
    std::memcpy(part.flags, &regs[0x4900], sizeof(part.flags));
    std::memcpy(part.vsdata, &regs[0x4040], sizeof(part.vsdata));
    std::memcpy(part.psdata, &regs[0x4400], sizeof(part.psdata));
    std::memcpy(part.raster, &regs[0x2204], sizeof(part.raster));
    std::memcpy(part.dma, &regs[0x21fa], sizeof(part.dma));
    // Include the strip restart index (0xffff for skaters, zero for
    // rink triangles) or separate strips connect across the ice.
    std::memcpy(part.vertex, &regs[0x2100], sizeof(part.vertex));
    std::memcpy(part.program, &regs[0x2180], sizeof(part.program));
    std::memcpy(part.fetch, &regs[kFetch], sizeof(part.fetch));
    std::memcpy(part.skin, &regs[kRow], sizeof(part.skin));
  }

  void draw(CrewProcessor& cp, bool major) {
    std::memcpy(drawn_camera, &(*cp.register_file_)[0x4030], sizeof(drawn_camera));
    const unsigned mask = in_view(*cp.register_file_);
    if (!mask) return;
    // The guest can cull each native mesh independently in a close-up.
    // Submit a complete uniform, head and equipment from one known LOD,
    // using the current skater pass's camera, even when no ref is in shot.
    const bool hd = detailed && detail[0].vs && detail[1].vs && detail[2].vs;
    auto& regs = *cp.register_file_;
    auto* vs = cp.active_vertex_shader_;
    auto* ps = cp.active_pixel_shader_;
    auto set = [&](unsigned reg, uint32_t value) {
      if (regs[reg] != value) cp.WriteRegister(reg, value);
    };
    auto write = [&](unsigned reg, const auto& data) {
      for (auto v : data) set(reg++, v);
    };
    auto bind = [&](unsigned slot, Texture t) {
      write(kFetch + 6 * slot, std::bit_cast<std::array<uint32_t, 6>>(t));
    };
    auto apply = [&](const Part& part) {
      write(0x4900, part.flags);
      write(0x4040, part.vsdata);
      write(0x4400, part.psdata);
      write(0x2204, part.raster);
      write(0x21fa, part.dma);
      write(0x2100, part.vertex);
      write(0x2180, part.program);
      write(kFetch, part.fetch);
      write(kRow, part.skin);
    };
    Part saved;
    snapshot(regs, saved);
    // An arena draw has no skin texture in slot 16. Reuse the known
    // skin layout, with all lookups redirected to our private page.
    auto bones = palette;
    bones.base_address = page;
    bones.size_2d.height = 31;
    for (unsigned k = 0; k < (hd ? std::size(detail) : std::size(parts)); ++k) {
      auto& part = hd ? detail[k] : parts[k];
      if (!part.vs) continue;
      cp.active_vertex_shader_ = part.vs;
      cp.active_pixel_shader_ = part.ps;
      apply(part);
      bind(16, bones);
      const auto jersey = regs.GetTextureFetch(1);
      for (unsigned i = 0; i < 4; ++i) {
        if (!(mask & (1u << i))) continue;
        if (i >= 2 && (k == 1 || (jersey.base_address == source && jersey.size_2d.width == 1023)))
          bind(1, stripes(jersey));
        set(kRow, std::bit_cast<uint32_t>((i * 3 + part.row + .5f) / 32.f));
        submit(cp, part.primitive, part.indices.count, &part.indices, major, true);
      }
    }
    apply(saved);

    cp.active_vertex_shader_ = vs;
    cp.active_pixel_shader_ = ps;
  }

  void begin_frame(CrewProcessor& cp, Texture bones) {
    // The rink can precede the skater pass. Remember the most recent
    // skin binding even if this frame already has its formation.
    palette = bones;
    if (frame == swaps(cp)) return;
    const uint32_t current = word(0x83C1D274);
    if (current != match && (current || !playback || !word(0x83C31E9C))) {
      clear();
      match = current;
      palette = bones;
    }
    frame = swaps(cp);
    previous = 0;
    rink_pass = false;
    prepare(bones);
#ifdef NHL_METAL4_OFFICIALS
    // These CPU writes occur inside a packet batch, before Direct next
    // consumes write-watch notifications. Upload this frame's poses now.
    if (active || first_angle) cp.live_.MemoryWritten(page << 12, kPaletteBytes);
#endif
  }

  // Keep the native referee and shadow for the entire announcement
  // pass. Preserve the crew cache and replay history across this cut.
  uint64_t checked_swap = ~uint64_t{0};
  bool announcement = false;
  bool handle(CrewProcessor& cp, crew_gpu::PrimitiveType type, unsigned count,
              IndexBufferInfo* indices, bool major) {
    if (checked_swap != swaps(cp)) {
      checked_swap = swaps(cp);
#ifdef NHL_METAL_OFFICIALS
      announcement = officials_host.load(std::memory_order_acquire)->announcement();
#else
      announcement = nhl::referee::OnCamera();
#endif
    }
    if (announcement) return false;
    auto& regs = *cp.register_file_;
    const auto bones = regs.GetTextureFetch(16);
    const auto shader = shader_hash(cp.active_vertex_shader_);
    // The puck and its shadow have separate rigid models at c36..39.
    // Turn their translation with the referee only until the release.
    if ((active || first_angle) && display.holding && turn_drop &&
        ((shader == 0xdd540e5e24e2494bULL && count == 708) ||
         (shader == 0xd47e58069bc07b98ULL && count == 6) ||
         (shader == 0xf7cd0783d8bd4876ULL && count == 2247))) {
      const auto x = regs[0x409c], z = regs[0x409e];
      if (std::abs(std::bit_cast<float>(x)) < 3.f && std::abs(std::bit_cast<float>(z)) < 2.f) {
        cp.WriteRegister(0x409c, x ^ 0x80000000);
        cp.WriteRegister(0x409e, z ^ 0x80000000);
        submit(cp, type, count, indices, major);
        cp.WriteRegister(0x409c, x);
        cp.WriteRegister(0x409e, z);
        return true;
      }
    }
    // Each high-detail opaque pass begins with the same rink mesh.
    // A tight free-roam shot can cull every skater, including all three
    // native referee rows. Use the rink's camera and depth state here,
    // once per pass, even when no character draws follow.
    if (shader == 0x20eeb84c09ffe162ULL && count == 240 && regs[0x2104] == 15 && source &&
        palette.base_address) {
      begin_frame(cp, palette);
      if (active) {
        detailed = rink_pass = true;
        draw(cp, major);
      }
      return false;
    }
    if (count <= 20) return false;
    if (bones.format != crew_gpu::TextureFormat::k_32_32_32_32_FLOAT ||
        bones.size_2d.height != 159 || bones.size_2d.width != 383 || bones.tiled || bones.pitch != 12 ||
        !bones.base_address)
      return false;
    const float row = std::bit_cast<float>(regs[kRow]) * 160.f;

    const bool shadow = (shader == 0x7846333b29935ce1ULL || shader == 0x15c603521838fa6cULL) && row >= 120 &&
                        row < 123 && regs[0x2104] == 8;
    // Close-up and replay cameras use a second, high-detail skin shader.
    const bool body =
        shader == kBodyShader || shader == 0xd47a68d5c58edfecULL || shader == 0xe5ebd03181e061d2ULL;
    if (shadow || (count > 1000 && body && row < 121 && regs[0x2104] == 15)) {
      begin_frame(cp, bones);
      if (shadow) {
        if (!active) return false;
        auto swap = [&](Texture t) {
          unsigned j = kFetch + 96;
          for (auto value : std::bit_cast<std::array<uint32_t, 6>>(t)) cp.WriteRegister(j++, value);
        };
        auto extra = bones;
        extra.base_address = page;
        extra.size_2d.height = 31;
        auto old = regs[kRow];
        swap(extra);
        for (int i = 0; i < 4; ++i) {
          if (!(visible & (1u << i))) continue;
          cp.WriteRegister(kRow, std::bit_cast<uint32_t>((i * 3 + int(row) - 120 + .5f) / 32.f));
          submit(cp, type, count, indices, major, true);
        }
        swap(bones);
        cp.WriteRegister(kRow, old);
        return !original();
      }
      detailed = rink_pass || shader != kBodyShader;
      // An earlier rink draw only covers its own view. A cut-in can
      // render a second camera without another 240-index rink mesh.
      const bool changed = std::memcmp(drawn_camera, &regs[0x4030], sizeof(drawn_camera)) != 0;
      if (active && (changed || (!rink_pass && (!previous || draws(cp) > previous + 100))))
        draw(cp, major);
      previous = draws(cp);
      if (row < 120) return false;
    }
    if (!(row >= 120 && row < 123)) return false;
    // Keep the high-detail colour meshes, including small material draws.
    // The earlier stencil pass has the same rows and no material texture.
    auto opening = [&]() {
      if (!first_angle || frame != swaps(cp) || shader == 0xf7cd0783d8bd4876ULL) return false;
      const auto old = regs[kRow];
      auto release_palette = bones;
      release_palette.base_address = page;
      release_palette.size_2d.height = 31;
      auto bind = [&](Texture t) {
        unsigned j = kFetch + 96;
        for (auto x : std::bit_cast<std::array<uint32_t, 6>>(t)) cp.WriteRegister(j++, x);
      };
      bind(release_palette);
      cp.WriteRegister(kRow, std::bit_cast<uint32_t>((int(row) - 120 + .5f) / 32.f));
      submit(cp, type, count, indices, major);
      cp.WriteRegister(kRow, old);
      bind(bones);
      return true;
    };
    if (detailed && shader != kBodyShader && regs[0x2104] == 15 && shader != 0xf7cd0783d8bd4876ULL &&
        active && frame == swaps(cp)) {
      const auto shirt = regs.GetTextureFetch(1);
      const bool jersey = int(row) == 120 && shirt.size_2d.width == 1023 &&
                          (shader == 0xe5ebd03181e061d2ULL || shader == 0xd47a68d5c58edfecULL);
      // Do not swap in a newly visible LOD halfway through a replay.
      if (!playback && shirt.size_2d.width && (int(row) != 120 || shader != 0x8cfcb54b75eb6514ULL)) {
        for (unsigned k = jersey ? 1 : 0; k < std::size(detail); ++k) {
          if (k == 1 && !jersey) continue;
          auto& part = detail[k];
          if (!jersey && part.vs &&
              (part.indices.count != count || part.row != int(row) - 120 ||
               part.vs != cp.active_vertex_shader_))
            continue;
          part.vs = cp.active_vertex_shader_;
          part.ps = cp.active_pixel_shader_;
          part.indices = *indices;
          part.primitive = type;
          part.row = int(row) - 120;
          snapshot(regs, part);
          break;
        }
      }
      if (!original()) return true;
      if (!jersey || native_index() < 2) return false;
      auto put = [&](Texture t) {
        unsigned j = kFetch + 6;
        for (auto value : std::bit_cast<std::array<uint32_t, 6>>(t)) cp.WriteRegister(j++, value);
      };
      put(stripes(shirt));
      submit(cp, type, count, indices, major);
      put(shirt);
      return true;
    }
    for (unsigned k = 0; k < std::size(parts); ++k) {
      if (int(row) != (k < 4 ? 120 : k < 6 ? 121 : 122) || regs[0x2104] != 15) continue;
      constexpr uint64_t shaders[]{kBodyShader,           kBodyShader,           0x8cfcb54b75eb6514ULL,
                                   kBodyShader,           0x856418f1f39a8c84ULL, 0x5a0391b42b53888aULL,
                                   0xc279a2e7823abdccULL, 0x17bd51c7ca5aad7eULL, 0xea9609b9bcdd2515ULL};
      if (shader != shaders[k] || (k < 4 && regs.GetTextureFetch(1).size_2d.width + 1 != kWidths[k]) ||
          (k == 8 && count != 1536))
        continue;
      // Freeze gameplay materials as well as detail meshes during
      // playback. A transient jersey binding must not clear both rings.
      if (!playback) {
        // Keep the last known good uniform across incomplete bindings
        // during the transition into and out of broadcast replays.
        if (k == 1) {
          const auto shirt = regs.GetTextureFetch(1);
#ifdef NHL_METAL4_OFFICIALS
          const bool changed = source != shirt.base_address;
#endif
          if (!uniform(shirt)) return active && !original();
#ifdef NHL_METAL4_OFFICIALS
          if (changed) cp.live_.MemoryWritten((page << 12) + kPaletteBytes, kJerseyBytes);
#endif
        }
        auto& part = parts[k];
        part.vs = cp.active_vertex_shader_;
        part.ps = cp.active_pixel_shader_;
        part.primitive = type;
        part.indices = *indices;
        part.row = int(row) - 120;
        snapshot(regs, part);
      }
      if (!active || frame != swaps(cp)) return opening();
      if (!original()) return true;
      if (k == 1 && native_index() >= 2) {
        auto old = regs.GetTextureFetch(1);
        auto bind = [&](Texture t) {
          unsigned j = kFetch + 6;
          for (auto value : std::bit_cast<std::array<uint32_t, 6>>(t)) cp.WriteRegister(j++, value);
        };
        bind(stripes(old));
        submit(cp, type, count, indices, major);
        bind(old);
        return true;
      }
    }
    return opening();
  }
};

}  // namespace of the active graphics backend
