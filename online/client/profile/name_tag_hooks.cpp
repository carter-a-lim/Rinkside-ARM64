// In-game player indicator labels in the gamertag's rank / role color.
//
// sub_8365FC48 draws each indicator label (an online gamertag, or a player
// name offline) through sub_836589C8, passing the label texture (white glyph
// coverage) and an RGBA tint in r9 whose RGB it sets to 1.0. Only that call
// (return address 0x8365FDC8) is restyled: the tint's RGB is replaced, its
// alpha (the indicator's fade) is kept. At that call:
//   r3  = indicator renderer          r30 -> draw entry; u32[r30] = indicator id
//   r28 = flattened skater index      r9  -> RGBA tint (4 big-endian floats)
// The label is a gamertag when u32[r3 + 2444 + 24*id] == 2 and id < 14; its
// text is cached by the name-texture owner (u32[u32[r3 + 144] + 116]) at
// owner + 6320 + 17*(bank*6 + slot), slot = u32[owner + 6264 + 4*id], bank =
// r28 >= 20 (the same lookup sub_836141B8 uses to pick its texture).

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "shared/diagnostics/hang_watchdog.h"
#include "online/client/profile/name_tags.h"
#include "online/client/match/scorer_banner.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <rex/logging.h>
#include <set>
#include <string>
#include <unordered_map>

REX_EXTERN(__imp__sub_836589C8);
REX_EXTERN(__imp__sub_82E302D0);
REX_EXTERN(__imp__sub_82E2CE90);
REX_EXTERN(__imp__sub_83610A68);

namespace {
constexpr uint32_t kLabelDraw = 0x8365FDC8;

std::string Gamertag(PPCContext &ctx, uint8_t *base) {
  const uint32_t self = ctx.r3.u32, id = REX_LOAD_U32(ctx.r30.u32);
  if (id >= 14 || REX_LOAD_U32(self + 2444 + 24 * id) != 2) return {};
  const uint32_t owner = REX_LOAD_U32(REX_LOAD_U32(self + 144) + 116);
  if (!owner) return {};
  const uint32_t slot = REX_LOAD_U32(owner + 6264 + 4 * id), bank = ctx.r28.s32 >= 20;
  if (slot >= 6) return {};
  std::string tag;
  for (uint32_t at = owner + 6320 + 17 * (bank * 6 + slot), i = 0; i < 16; ++i) {
    const char c = char(REX_LOAD_U8(at + i));
    if (!c) break;
    if (c < 0x20 || c > 0x7E) return {};
    tag += c;
  }
  return tag;
}

// NHL_NAME_TAG_SHOTS=1 with NHL_DEV_PAD: screenshot the first few frames that draw
// a styled gamertag label (the dev pad takes "shot" commands from its file).
void ShotForTesting(const std::string &tag) {
  static const bool on = std::getenv("NHL_NAME_TAG_SHOTS") && std::getenv("NHL_DEV_PAD");
  static int taken = 0;
  static auto last = std::chrono::steady_clock::time_point{};
  if (!on || taken >= 6 || std::chrono::steady_clock::now() - last < std::chrono::milliseconds(300))
    return;
  last = std::chrono::steady_clock::now();
  if (FILE *pad = std::fopen(std::getenv("NHL_DEV_PAD"), "a")) {
    std::fprintf(pad, "shot nametag_%d_%s\n", taken++, tag.c_str());
    std::fclose(pad);
  }
}

// The label texture is glyph coverage in one channel, sampled as black with
// coverage alpha, so the tint alone can't color it. While a label is styled,
// its fetch constant's swizzle reads RGB as 1 (alpha stays the coverage), so the
// text takes the tint color; unstyled labels get their original swizzle back.
// r29 = label texture object; u32[+0x34] = its D3D header, whose fetch constant
// starts at +0x1C (dword 3 bits 1..12: swizzle, 3 bits per channel, 5 = one).
// Only the swizzle is kept, and refreshed whenever it is not ours: label textures are
// made again between matches, and a new one can reuse an old one's header address.
void SetLabelSwizzle(PPCContext &ctx, uint8_t *base, bool styled) {
  static std::mutex mutex;
  static std::unordered_map<uint32_t, uint32_t> original;  // header -> its own swizzle bits
  const uint32_t header = REX_LOAD_U32(ctx.r29.u32 + 0x34);
  if (!header || REX_LOAD_U32(ctx.r29.u32 + 0x14) != 20) return;  // a label texture
  const uint32_t at = header + 0x1C + 12;
  std::lock_guard lock(mutex);
  const uint32_t current = REX_LOAD_U32(at);
  constexpr uint32_t kSwizzleBits = 0xFFFu << 1, kOnesCoverage = (5u | 5u << 3 | 5u << 6) << 1;
  uint32_t &own = original.try_emplace(header, current & kSwizzleBits).first->second;
  if ((current & kSwizzleBits) != kOnesCoverage) own = current & kSwizzleBits;
  const uint32_t wanted = (current & ~kSwizzleBits) | (styled ? kOnesCoverage : own);
  if (current != wanted) REX_STORE_U32(at, wanted);
}

// Glow: the label routine sets constants (sub_836589C8), binds the texture,
// applies the pass (sub_82E302D0) and draws (sub_82E2CE90). For a label with a
// glow color, the draw hook first replays constants + texture + pass + draw for
// two rings of copies around the text in the glow color at low alpha. Finally the
// text's constants, texture and pass are restored and the real draw goes on top.
// (No outline: the rank colors are deep enough to read on white ice.)
constexpr uint32_t kLabelBind = 0x8365FDF4, kLabelApply = 0x8365FE08, kLabelSubmit = 0x8365FE18;
struct GlowDraw {
  bool pending = false, have_bind = false, have_apply = false;
  uint32_t glow = 0;
  PPCContext setup, bind, apply;
};
thread_local GlowDraw g_glow;
// Halo: two rings of 8 copies, outer and fainter first. Radii are in screen
// units of height (f2 spans -1..1 over the screen); x is scaled by 9/16 so the
// rings are round on a 16:9 screen.
struct Ring {
  float radius, alpha;
};
constexpr Ring kRings[] = {{0.016f, 0.05f}, {0.008f, 0.12f}};
constexpr float kAspect = 9.0f / 16.0f, kDiagonal = 0.7071f;
constexpr float kTaps[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                               {kDiagonal, kDiagonal}, {-kDiagonal, kDiagonal},
                               {kDiagonal, -kDiagonal}, {-kDiagonal, -kDiagonal}};

void SetTint(PPCContext &ctx, uint8_t *base, uint32_t rgb, std::optional<float> alpha) {
  for (int channel = 0; channel < 3; ++channel) {
    const float value = float((rgb >> (16 - 8 * channel)) & 0xFF) / 255.0f;
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    REX_STORE_U32(ctx.r9.u32 + 4 * channel, bits);
  }
  if (alpha) {
    uint32_t bits;
    std::memcpy(&bits, &*alpha, 4);
    REX_STORE_U32(ctx.r9.u32 + 12, bits);
  }
}

bool RestyleTint(PPCContext &ctx, uint8_t *base) {
  g_glow.pending = false;
  auto style = nhl::name_tags::TestStyle();
  std::string tag = "test";
  if (!style) {
    tag = Gamertag(ctx, base);
    if (tag.empty()) return false;
    // Who is on the ice, by global player (r28, team * 20 + roster index): the scorer banner's names.
    nhl::scorer_banner::NoteGamertag(tag, ctx.r28.s32);
    nhl::scorer_banner::LogLineup(base);
    static const bool probe = std::getenv("NHL_NAME_TAG_PROBE") != nullptr;
    if (probe) {
      static std::mutex mutex;
      static std::set<std::string> seen;
      if (std::lock_guard lock(mutex); seen.insert(tag).second)
        REXLOG_INFO("[name-tags] indicator label for gamertag {}", tag);
    }
    style = nhl::name_tags::ForGamertag(tag);
    if (!style) return false;
  }
  uint32_t alpha_bits = REX_LOAD_U32(ctx.r9.u32 + 12);  // the label's fade
  float alpha;
  std::memcpy(&alpha, &alpha_bits, 4);
  if (alpha > 0.9f) {
    static int logged = 0;
    static const bool shots = std::getenv("NHL_NAME_TAG_SHOTS") != nullptr;
    if (shots && logged < 12)
      REXLOG_INFO("[name-tags] visible label {} at x={:.1f} y={:.1f} alpha={:.2f}", logged++,
                  ctx.f1.f64, ctx.f2.f64, alpha);
    ShotForTesting(tag);
  }
  SetTint(ctx, base, style->color, std::nullopt);
  // NHL_NAME_TAG_GLOW=0 turns the halo off.
  static const bool glow_on = [] {
    const char *v = std::getenv("NHL_NAME_TAG_GLOW");
    return !v || std::strcmp(v, "0") != 0;
  }();
  if (style->glow && glow_on) {
    g_glow.pending = true;
    g_glow.have_bind = g_glow.have_apply = false;
    g_glow.glow = *style->glow;
    g_glow.setup = ctx;
  }
  return true;
}

// Runs before the text's own draw: two rings of copies around it in the glow color
// at low alpha, then the text's constants, texture and pass again so the real
// draw lands on top of its halo.
void DrawGlow(const PPCContext &submit, uint8_t *base) {
  GlowDraw glow = g_glow;
  g_glow.pending = false;
  if (!glow.pending || !glow.have_bind || !glow.have_apply) return;
  const uint32_t tint = glow.setup.r9.u32;
  uint32_t saved[4];
  for (int i = 0; i < 4; ++i) saved[i] = REX_LOAD_U32(tint + 4 * i);
  float alpha;
  std::memcpy(&alpha, &saved[3], 4);
  if (alpha <= 0.0f) return;
  const auto replay = [&](PPCContext c) {
    __imp__sub_836589C8(c, base);
    PPCContext t = glow.bind;
    __imp__sub_83610A68(t, base);
    PPCContext a = glow.apply;
    __imp__sub_82E302D0(a, base);
  };
  const auto copies = [&](const Ring &ring, uint32_t color) {
    for (const auto &tap : kTaps) {
      PPCContext c = glow.setup;
      c.f1.f64 += tap[0] * ring.radius * kAspect;
      c.f2.f64 += tap[1] * ring.radius;
      SetTint(c, base, color, alpha * ring.alpha);
      replay(c);
      PPCContext s = submit;
      __imp__sub_82E2CE90(s, base);
    }
  };
  for (const Ring &ring : kRings) copies(ring, glow.glow);
  for (int i = 0; i < 4; ++i) REX_STORE_U32(tint + 4 * i, saved[i]);
  replay(glow.setup);
}

void Restyle(PPCContext &ctx, uint8_t *base) {
  const bool styled = RestyleTint(ctx, base);
  SetLabelSwizzle(ctx, base, styled);
}
}  // namespace

// NHL_NAME_TAG_PROBE=1: log where name / gamertag label textures are bound for
// drawing (caller LR of the texture bind), to find the on-ice label draw.
namespace {
std::mutex g_probe_mutex;
std::set<uint32_t> g_label_textures;
bool Probing() {
  static const bool on = std::getenv("NHL_NAME_TAG_PROBE") != nullptr;
  return on;
}
}  // namespace

REX_EXTERN(__imp__sub_83614068);
extern "C" REX_FUNC(sub_83614068) {
  const uint32_t owner = ctx.r3.u32;
  __imp__sub_83614068(ctx, base);
  if (!Probing()) return;
  std::lock_guard lock(g_probe_mutex);
  for (uint32_t i = 0; i < 40; ++i) g_label_textures.insert(REX_LOAD_U32(owner + 6524 + 4 * i));
  for (uint32_t i = 0; i < 12; ++i) g_label_textures.insert(REX_LOAD_U32(owner + 6684 + 4 * i));
  g_label_textures.erase(0);
  REXLOG_INFO("[name-tags] probe: owner {:08X}, {} label textures", owner, g_label_textures.size());
}

extern "C" REX_FUNC(sub_83610A68) {
  if (ctx.lr == kLabelBind && g_glow.pending) {
    g_glow.bind = ctx;
    g_glow.have_bind = true;
  }
  if (Probing()) {
    static std::set<uint32_t> callers;
    std::lock_guard lock(g_probe_mutex);
    if (g_label_textures.count(ctx.r5.u32) && callers.insert(ctx.lr).second) {
      REXLOG_INFO("[name-tags] probe: label texture {:08X} bound from LR {:08X}", ctx.r5.u32, ctx.lr);
      std::string words;
      for (uint32_t i = 0; i < 32; ++i)
        words += fmt::format("{:08X} ", REX_LOAD_U32(ctx.r5.u32 + 4 * i));
      REXLOG_INFO("[name-tags] probe: texture object {}", words);
    }
  }
  __imp__sub_83610A68(ctx, base);
}

extern "C" REX_FUNC(sub_82E302D0) {
  if (ctx.lr == kLabelApply && g_glow.pending) {
    g_glow.apply = ctx;
    g_glow.have_apply = true;
  }
  __imp__sub_82E302D0(ctx, base);
}

extern "C" REX_FUNC(sub_82E2CE90) {
  if (ctx.lr == kLabelSubmit && g_glow.pending) DrawGlow(ctx, base);
  __imp__sub_82E2CE90(ctx, base);
}

extern "C" REX_FUNC(sub_836589C8) {
  if (ctx.lr == kLabelDraw) Restyle(ctx, base);
  __imp__sub_836589C8(ctx, base);
}

// Hold: sub_83665BC0 updates the indicator records (r3 = indicator renderer,
// record at r3 + 2432 + 24*id: +2432 timer, +2440 label alpha, +2444 state, 2 =
// gamertag). Each update eases the alpha toward a per-status target, so gamertags
// faded out within a second or so of appearing. After the update, a gamertag
// label whose alpha started dropping keeps its peak alpha for the hold time
// (NHL_NAME_TAG_HOLD_MS, default 3000, 0 = the game's own fade), then the game's
// fade carries on from there. A rising target always resets the hold.
REX_EXTERN(__imp__sub_83665BC0);
namespace {
struct Held {
  float peak = 0.0f;
  std::optional<std::chrono::steady_clock::time_point> falling_since;
};
int HoldMs() {
  static const int ms = [] {
    const char *v = std::getenv("NHL_NAME_TAG_HOLD_MS");
    return v && *v ? std::max(0, std::atoi(v)) : 3000;
  }();
  return ms;
}
float LoadFloat(uint8_t *base, uint32_t at) {
  const uint32_t bits = REX_LOAD_U32(at);
  float value;
  std::memcpy(&value, &bits, 4);
  return value;
}
}  // namespace

extern "C" REX_FUNC(sub_83665BC0) {
  const uint32_t self = ctx.r3.u32, view = ctx.r4.u32;
  // A mid-match joiner's copy: its teammates' and opponents' arrow colours (online/client/spectating/midjoin.cpp).
  nhl::midjoin::DrawArrows(ctx, base, __imp__sub_83665BC0);
  nhl::scorer_banner::NoteIndicators(ctx, base, self, view);  // where players are on screen, for the scorer card
#ifndef __APPLE__
  nhl::hang::TestStall();  // NHL_HANG_TEST only: a frozen render thread for the freeze report rig
#endif
  const int hold_ms = HoldMs();
  if (!hold_ms || !self) return;
  static std::mutex mutex;
  static std::unordered_map<uint64_t, Held> held;  // (renderer << 8 | id)
  std::lock_guard lock(mutex);
  const auto now = std::chrono::steady_clock::now();
  for (uint32_t id = 0; id < 14; ++id) {
    const uint32_t record = self + 2432 + 24 * id;
    const uint64_t key = uint64_t(self) << 8 | id;
    if (REX_LOAD_U32(record + 12) != 2) {
      held.erase(key);
      continue;
    }
    Held &h = held[key];
    const float alpha = LoadFloat(base, record + 8);
    if (!(alpha >= 0.0f && alpha <= 1.0f)) continue;
    if (alpha >= h.peak - 1e-4f) {  // fading in or steady
      h.peak = alpha;
      h.falling_since.reset();
      continue;
    }
    if (!h.falling_since) h.falling_since = now;
    if (now - *h.falling_since < std::chrono::milliseconds(hold_ms)) {
      uint32_t bits;
      std::memcpy(&bits, &h.peak, 4);
      REX_STORE_U32(record + 8, bits);
    } else {
      h.peak = alpha;  // hold over: follow the game's fade
    }
  }
}
