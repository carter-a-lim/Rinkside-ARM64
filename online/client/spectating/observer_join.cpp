// Live join at the latest faceoff (documentation/online/spectating-live-join.md section 3); NHL_LIVE_JOIN=0
// turns it off (the spectator then plays the match from kickoff).
//
// A spectator that joins a match in progress does not simulate it from kickoff. Its feeder
// (observer_feed.cpp, JoinGate) feeds the pre-game the match's first record, again and again,
// until the game-start milestone is taken (mgr+0x15), then holds. With the newest faceoff
// checkpoint (online/client/spectating/c1.h; the relay stream's SNAP, or the players' files in NHL_C1_DIR) it
// drops every record before that faceoff's X and pushes X. Then, on this copy:
// - X's first frame (the skip check): the frame-skip counter and staged flags are set to the
//   capturing player's until its A tick, so this copy skips the same frames and R comes on the same record;
// - X's A tick: when the milestone driver returns, the clock stops (AD+0xC9 = 1); at the SITCOM
//   driver a busy script is flushed and the state is forced into SYNCHING, whose update sees X's
//   all-valid 0x10 and runs the stock exit into FACEOFF, which requests the restore (f5 finding 8);
// - R: at the restore's entry the checkpoint is written over this copy's own milestone (its
//   game-start take), with SitcomData, the line bytes, the FightMachine, the sync counter and the
//   controllers; the restore then loads it as the players' copies load theirs.
// From R the feeder pushes every record and the x8 catch-up runs to live. Whistles after that
// need nothing: the copy is the players' and takes its own milestones. At a period end its FE
// runs the intermission with A taps (SpectatorATick) and resumes with the players
// (observer_alias.cpp, sub_8360C910).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "generated/default/nhllegacy_init.h"
#include "online/client/spectating/midjoin.h"
#include "shared/diagnostics/test_events.h"
#include "online/client/spectating/midjoin_pro.h"
#include "online/client/spectating/ai_agents.h"
#include "online/client/spectating/c1.h"
#include "online/client/spectating/observer.h"
#include "online/client/diagnostics/probe.h"

REX_EXTERN(__imp__sub_8337D6E0);
REX_EXTERN(__imp__sub_8330C830);
REX_EXTERN(__imp__sub_83426430);

namespace {

constexpr uint32_t kG = 0x83C1E89C;               // u32: +0x174 the milestone manager, +0x17C the ScriptsManager
constexpr uint32_t kCurrentGame = 0x83BFE998;     // u32: +0x2C sub-state
constexpr uint32_t kSitcom = 0x83C1D220;          // +0 state, +0x1C age
constexpr uint32_t kAd = 0x83C87508;              // +0xC9: the clock is stopped
constexpr uint32_t kTakeByte = 0x83C60F00;        // a take pending at R
constexpr uint32_t kSyncRecording = 0x83AE83B4;   // u32 -> byte: sync recording on
constexpr uint32_t kTeamSides = 0x83C1D26C;
constexpr uint32_t kFightMachine = 0x83C716D4;
constexpr uint32_t kSyncCounterBase = 0x83C19FD8;
constexpr uint32_t kInputSystem = 0x83D18BE8;
constexpr uint32_t kGameModeFlags = 0x83AC5F60;   // +0x10: online (the restore keeps the LCG)
constexpr uint32_t kArchiveCapacity = 0x55F0;
constexpr uint32_t kSynching = 2;

const bool g_on = [] {
  const char* v = std::getenv("NHL_LIVE_JOIN");
  return !(v && *v == '0');
}();
const std::string g_dir = [] {
  const char* v = std::getenv("NHL_C1_DIR");
  return std::string(v ? v : "");
}();

enum class Step { kPreGame, kHold, kAtX, kLive };
Step g_step = Step::kPreGame;  // the feeder's thread
bool g_join_restore = false;   // sim thread: inside the restore that loads the join's checkpoint
uint32_t g_n_first = 0;        // relay tick of the match's first record
// This record's index on the players' copies, counted: a relay tick with nobody's input makes no
// record, so ticks run ahead of it (20 by record 8266 in run e1).
uint32_t g_at = 0, g_at_n = 0;
std::array<uint32_t, 8> g_trail{};  // RecordHash of the last records, this one's last
uint32_t g_hold_logged = 0;
std::optional<nhl::c1::Checkpoint> g_c1;
std::atomic<bool> g_entry_pending{false}, g_force_pending{false}, g_restore_pending{false};
uint32_t g_x_index = 0;  // this copy's record index at X's first frame
uint32_t g_paused = 0;   // the feeder's thread: records still to leave out after X (PausedRecords)
bool g_at_r = false;     // the feeder's thread: after them, on the players' R until this copy has restored
// Until when a spectator's intermission screens get A taps (steady ms; sim thread writes).
std::atomic<int64_t> g_confirm_until{0};
constexpr uint32_t kXWindow = 48;  // records either side of X's index searched for X
std::string g_window;              // the feeder's thread: the X search so far, for its error

uint32_t Mgr(uint8_t* base) {
  const uint32_t g = REX_LOAD_U32(kG);
  return g ? REX_LOAD_U32(g + 0x174) : 0;
}

// 12 entries {u32 flags, u8 valid} 8 bytes apart: does every valid one show `bit`?
bool AllValidHave(uint8_t* base, uint32_t entries, uint32_t bit) {
  bool any = false;
  for (uint32_t i = 0; i < 12; ++i) {
    if (!REX_LOAD_U8(entries + 8 * i + 4)) continue;
    any = true;
    if (!(REX_LOAD_U32(entries + 8 * i) & bit)) return false;
  }
  return any;
}

// The newest checkpoint for a faceoff at or after players' record index `from`: the stream's,
// else NHL_C1_DIR's (lowest slot first).
std::optional<nhl::c1::Checkpoint> NewestC1(uint32_t from) {
  if (const auto snap = nhl::observer::NewestSnap(); !snap.empty()) {
    auto c = nhl::c1::Parse(snap);
    static bool logged = false;
    if (!c && !logged) REXLOG_ERROR("[join] the stream's checkpoint does not parse");
    logged |= !c;
    if (c && c->x >= from) return c;
  }
  if (g_dir.empty()) return std::nullopt;
  static const std::regex name(R"(c1_(\d+)_s(\d+)\.bin)");
  std::error_code ec;
  std::filesystem::path best;
  uint64_t best_key = 0;
  for (const auto& e : std::filesystem::directory_iterator(g_dir, ec)) {
    std::smatch m;
    const std::string leaf = e.path().filename().string();
    if (!std::regex_match(leaf, m, name)) continue;
    const uint64_t x = std::stoull(m[1]), slot = std::stoull(m[2]);
    if (x < from) continue;
    const uint64_t key = (x << 8) | (255 - std::min<uint64_t>(slot, 255));
    if (key > best_key) best_key = key, best = e.path();
  }
  if (best.empty()) return std::nullopt;
  std::ifstream f(best, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto c = nhl::c1::Parse(bytes);
  if (!c) REXLOG_ERROR("[join] {}: not a checkpoint", best.string());
  return c;
}

// A frame of our own below the caller's stack, for calling guest functions.
PPCContext Frame(PPCContext& ctx, uint8_t* base) {
  PPCContext c = ctx;
  c.r1.u64 = (ctx.r1.u32 - 0x100) & ~0xFu;
  REX_STORE_U32(c.r1.u32, ctx.r1.u32);
  return c;
}

// X's A tick, at the SITCOM driver (f5 finding 8, steps 2-6).
void ForceSynching(PPCContext& ctx, uint8_t* base) {
  const uint32_t g = REX_LOAD_U32(kG);
  const uint32_t sm = g ? REX_LOAD_U32(g + 0x17C) : 0;
  const uint32_t game = REX_LOAD_U32(kCurrentGame);
  const uint32_t sub = game ? REX_LOAD_U32(game + 0x2C) : 0xFFFFFFFF;
  const uint32_t state = REX_LOAD_U32(kSitcom);
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  const bool barrier = input && AllValidHave(base, input + 0x14, 0x10);
  const bool busy = sm && (sub == 2 || REX_LOAD_U8(sm + 0x57A) || (REX_LOAD_U8(sm + 0x568) & 0x80));
  REXLOG_INFO("[join] X's A tick: SITCOM {}, sub-state {}, scripts busy {} (+0x3EC {:08X}), all-valid 0x10 {}",
              int32_t(state), int32_t(sub), busy, sm ? REX_LOAD_U32(sm + 0x3EC) : 0, barrier);
  if (!barrier || sub > 2) REXLOG_ERROR("[join] X is not a barrier exit here: the join will not hold");
  if (busy) {
    PPCContext c = Frame(ctx, base);
    c.r3.u64 = sm;
    sub_834D51B8(c, base);  // the game's flush: skip, 20 updates, script end
    c = Frame(ctx, base);
    c.r3.u64 = sm;
    c.r4.u64 = 0;
    sub_834D2630(c, base);  // and the second script end the rematch reset runs
  }
  REX_STORE_U8(kTakeByte, 0);
  if (const uint32_t recording = REX_LOAD_U32(kSyncRecording)) REX_STORE_U8(recording, 0);
  if (state == kSynching) {
    __imp__sub_8330C830(ctx, base);
  } else {
    PPCContext c = Frame(ctx, base);
    c.r3.u64 = kSynching;
    sub_8330C890(c, base);  // the setter: exit, SYNCHING enter, then the update, which exits at X
    REX_STORE_U32(kSitcom + 0x1C, REX_LOAD_U32(kSitcom + 0x1C) + 1);
  }
  REXLOG_INFO("[join] forced: SITCOM now {}", int32_t(REX_LOAD_U32(kSitcom)));
  g_restore_pending = true;
}

// R, at the restore's entry: the checkpoint replaces this copy's own milestone.
void Load(uint8_t* base, uint32_t mgr) {
  const nhl::c1::Checkpoint& c = *g_c1;
  const uint32_t archive = REX_LOAD_U32(mgr + 4);
  const uint32_t buffer = archive ? REX_LOAD_U32(archive + 4) : 0;
  if (!buffer || c.archive.size() > kArchiveCapacity) {
    REXLOG_ERROR("[join] no archive to load into (manager {:08X}): not loaded", mgr);
    return;
  }
  // The restore keeps the archive's gameplay LCG (AD+0xAC) only with the online byte set
  // (0x8341C974); without it the copy reseeds from its own main RNG and differs from R on. The
  // FE's online setup sets it; a website-Watch spectator sent from the main menu to the match
  // load never ran that (run watch-8). Every player's copy has it set.
  const uint8_t online = REX_LOAD_U8(kGameModeFlags + 0x10);
  REXLOG_INFO("[join] game mode bytes +5 {} +0xF {} +0x10 {}", REX_LOAD_U8(kGameModeFlags + 5),
              REX_LOAD_U8(kGameModeFlags + 0xF), online);
  if (!online) REX_STORE_U8(kGameModeFlags + 0x10, 1);
  std::memcpy(REX_RAW_ADDR(buffer), c.archive.data(), c.archive.size());
  REX_STORE_U32(archive + 8, buffer + uint32_t(c.archive.size()));
  REX_STORE_U32(mgr + 0xC, c.take_tick);
  REX_STORE_U32(mgr + 0x10, 0);  // no swap to the other archive in the restore
  std::memcpy(REX_RAW_ADDR(kSitcom), c.sitcom.data(), c.sitcom.size());
  for (uint32_t t = 0; t < 2; ++t)
    if (const uint32_t team = REX_LOAD_U32(kTeamSides + 4 * t)) REX_STORE_U8(team + 0x148, c.line[t]);
  if (const uint32_t fight = REX_LOAD_U32(kFightMachine)) std::memcpy(REX_RAW_ADDR(fight), c.fight.data(), 16);
  if (const uint32_t counter = REX_LOAD_U32(kSyncCounterBase))
    std::memcpy(REX_RAW_ADDR(counter + 0x3C0C), c.sync_counter.data(), 2);
  uint32_t matched = 0;
  const uint32_t input = REX_LOAD_U32(kInputSystem);
  for (uint32_t node = input ? REX_LOAD_U32(input) : 0, n = 0; node && n < 64; node = REX_LOAD_U32(node + 4), ++n) {
    const uint32_t code = REX_LOAD_U32(node + 0x54);
    for (const auto& k : c.controllers)
      if (k.code == code) {
        std::memcpy(REX_RAW_ADDR(node + 0x10), k.bytes.data(), k.bytes.size());
        ++matched;
        break;
      }
  }
  nhl::c1::AgreeRng(base, c, true);
  const uint32_t own_r = nhl::probe::StreamIndex();
  REXLOG_INFO("[join] R: checkpoint X {} R {} loaded ({} archive bytes, {} of {} controllers); here X {} R {} "
              "({} records apart, the players' {})",
              c.x, c.r, c.archive.size(), matched, c.controllers.size(), g_x_index, own_r, own_r - g_x_index, c.r - c.x);
  nhl::probe::SetStreamIndex(c.r);  // digests line up with the players' indices from here
}

}  // namespace

namespace nhl::observer {

bool JoinSettled() { return !g_on || (g_step == Step::kLive && !g_join_restore); }

void JoinReset() {
  g_match_runs = false;
  if (!g_on) return;
  g_step = Step::kPreGame;
  g_n_first = g_hold_logged = g_paused = 0;
  g_at_r = false;
  g_at = g_at_n = 0;
  g_trail = {};
  g_c1.reset();
  g_entry_pending = g_force_pending = g_restore_pending = false;
}

// X is the next record the sim takes.
static JoinAct StartAtX() {
  g_paused = PausedRecords(g_c1->x, g_c1->r);
  g_at_r = g_paused != 0;
  if (g_paused)
    REXLOG_INFO("[join] the players paused between X {} and R {}: leaving out {} records", g_c1->x, g_c1->r, g_paused);
  g_step = Step::kAtX;
  g_entry_pending = true;
  return JoinAct::kPush;
}

// A spectator out of step comes back at the players' next faceoff by itself only while its own match waits for one
// (SYNCHING). In open play it went past theirs (game 13654, 2026-12-30: 40 s lost), so there it joins again at X. It
// runs half a second behind meanwhile, for the checkpoint comes about 100 ms after its X.
static JoinAct ResyncGate(uint8_t* base, uint32_t n, uint32_t merged, uint32_t queued) {
  constexpr uint32_t kBehind = 15;
  if (n != g_at_n) {
    g_at_n = n;
    std::copy(g_trail.begin() + 1, g_trail.end(), g_trail.begin());
    g_trail.back() = nhl::probe::RecordHash(REX_RAW_ADDR(merged));
  }
  if (!OutOfStep() || nhl::midjoin::Playing()) return JoinAct::kPush;
  if (LiveTick() < n + kBehind) return JoinAct::kHold;
  if (!AllValidHave(base, merged + 0xC, 0x10)) return JoinAct::kPush;
  auto c = nhl::c1::Parse(NewestSnap());
  if (!c || c->trail != g_trail) return JoinAct::kPush;
  if (queued) return JoinAct::kHold;
  const uint32_t game = REX_LOAD_U32(kCurrentGame), state = REX_LOAD_U32(kSitcom);
  if (state == kSynching || !game || REX_LOAD_U32(game + 0x2C) > 2) return JoinAct::kPush;
  REXLOG_INFO("[join] out of step: starting again from the players' faceoff X {} (SITCOM {} here)", c->x, state);
  g_c1 = std::move(c);
  return StartAtX();
}

JoinAct JoinGate(uint8_t* base, uint32_t n, uint32_t merged, uint32_t queued) {
  if (g_paused) {
    --g_paused;
    return JoinAct::kSkip;
  }
  if (g_at_r) {
    // One record or two to the restore, by the flags in them (run pf3: one, with a counter that says two at a plain
    // faceoff). So R goes in until this copy has restored, and the next record is the players' next.
    if (g_step == Step::kAtX) return queued ? JoinAct::kHold : JoinAct::kPushAgain;
    g_at_r = false;
    return JoinAct::kSkip;
  }
  if (!g_on || g_step == Step::kAtX) return JoinAct::kPush;
  if (g_step == Step::kLive) return ResyncGate(base, n, merged, queued);
  // Asked again for a record it held: counted once.
  if (n != g_at_n) {
    if (!g_n_first) g_n_first = n;
    else ++g_at;
    g_at_n = n;
    std::copy(g_trail.begin() + 1, g_trail.end(), g_trail.begin());
    g_trail.back() = nhl::probe::RecordHash(REX_RAW_ADDR(merged));
  }
  if (g_step == Step::kPreGame) {
    // The pre-game runs until this copy's own front end is ready (1583 records in run live-j1),
    // whatever the input: the first record goes in again and again, one at a time, so the
    // stream stays at the match's start until the game-start milestone is taken.
    const uint32_t mgr = Mgr(base);
    if (!mgr || !REX_LOAD_U8(mgr + 0x15)) return queued ? JoinAct::kHold : JoinAct::kPushAgain;
    g_step = Step::kHold;
    REXLOG_INFO("[join] game-start milestone taken at relay tick {} (the match's first is {}): holding", n, g_n_first);
  }
  const uint32_t at = g_at;
  if (!g_c1) {
    // NHL_JOIN_MIN_X (tests): no checkpoint before that record, so a copy that joins early still
    // starts from a later faceoff's (mid-match-join.md, run 35).
    static const uint32_t min_x = [] {
      const char* v = std::getenv("NHL_JOIN_MIN_X");
      return v ? uint32_t(std::strtoul(v, nullptr, 10)) : 0u;
    }();
    g_c1 = NewestC1(std::max(at > kXWindow ? at - kXWindow : 0, min_x));
    if (!g_c1) {
      if (g_hold_logged++ % 600 == 0) REXLOG_INFO("[join] no checkpoint for a faceoff at or after record {} yet", at);
      return JoinAct::kHold;
    }
    REXLOG_INFO("[join] checkpoint for X {} (sequence {}, about relay tick {}): dropping about {} records", g_c1->x,
                g_c1->seq_x, g_n_first + g_c1->x, int64_t(g_c1->x) - int64_t(at));
  }
  // X is the record whose last eight are the checkpoint's, for every player, with everybody's 0x10.
  // Nothing less will do: a joiner that starts on another record, or with one player's inputs a tick
  // off, splits from the lobby later. None found: it waits for the next faceoff.
  if (at + kXWindow < g_c1->x) return JoinAct::kDrop;
  const uint32_t seq = REX_LOAD_U8(merged + 2);
  const bool barrier = AllValidHave(base, merged + 0xC, 0x10);
  if (!barrier || g_trail != g_c1->trail) {
    // What the window held, for the error below: record:sequence, '*' on all-valid 0x10, '=' on X's
    // own record after others than X's.
    g_window += fmt::format(" {}:{}{}{}", at, seq, barrier ? "*" : "", g_trail.back() == g_c1->trail.back() ? "=" : "");
    if (at <= g_c1->x + kXWindow) return JoinAct::kDrop;
    REXLOG_ERROR("[join] no X for checkpoint {} (sequence {}) by record {}: waiting for the next one; window{}",
                 g_c1->x, g_c1->seq_x, at, g_window);
    g_window.clear();
    g_c1.reset();
    return JoinAct::kHold;
  }
  if (queued) return JoinAct::kHold;  // X must be the next record the sim takes
  g_window.clear();
  REXLOG_INFO("[join] X at relay tick {} (record {} here, the players' {}): sequence {}", n, at, g_c1->x, seq);
#ifdef __APPLE__
  REXLOG_INFO("{}", fmt::format("[join] X {}, records up to it: {:08x}", g_c1->x, fmt::join(g_trail, " ")));
#else
  REXLOG_INFO("[join] X {}, records up to it: {:08x}", g_c1->x, fmt::join(g_trail, " "));
#endif
  return StartAtX();
}

// Period ends (f5 finding 6; runs relay-3diag, full-2). STORYTELLER hands the FE the callback
// sub_8330D1E0 and parks (S+0x3C = 2); the FE runs it (S+0x3C = 3), shows the intermission
// screens and holds the intermission (sub-state 3) until every player's input shows 0x4, which
// a spectator's FE takes as its own too (observer_alias.cpp). Its screens wait for A, so they
// get A taps (shared/input/input_block.cpp), until they are gone. Taps stop 2 s after the last A tick
// that saw the intermission (a match that ended).
void SpectatorATick(uint8_t* base) {
  if (!On()) return;
  g_match_runs = true;
  const bool intermission = REX_LOAD_U32(kSitcom) == 10 && REX_LOAD_U32(kSitcom + 0x3C) >= 2;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  if (intermission && g_confirm_until.exchange(now + 2000) < now)
    REXLOG_INFO("[observer] intermission screens: tapping A (record {})", nhl::probe::StreamIndex());
  // The players may be back before this copy's screens are through.
  static int64_t last = 0;
  if (intermission) last = now;
  else g_confirm_until = nhl::midjoin::ScreenUp() && now - last < 15000 ? now + 500 : 0;
}

bool AutoConfirm() {
  // A spectator who took a position plays with their pad: no taps in their input.
  if (nhl::midjoin::Playing()) return false;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  return now < g_confirm_until.load(std::memory_order_relaxed);
}

bool JoinApplyXEntry(uint8_t* base, uint32_t skip_object) {
  // Every frame until X's A tick, whose own check the players' counter was read at. Set at X's first frame only, it
  // was one frame ahead when the A tick came on the second: this copy then skipped other frames than theirs for as
  // long as every slot's 0x200 stayed up, and ran a tick apart from them (run lw1 2026-12-23).
  const bool first = g_entry_pending.exchange(false);
  if (!first && !g_force_pending.load()) return false;
  const nhl::c1::Checkpoint& c = *g_c1;
  REX_STORE_U32(skip_object + 0x1C, c.skip_counter);
  if (const uint32_t input = REX_LOAD_U32(kInputSystem))
    std::memcpy(REX_RAW_ADDR(input + 0x14), c.staged.data(), c.staged.size());
  if (!first) return true;
  g_x_index = nhl::probe::StreamIndex();
  g_force_pending = true;
  REXLOG_INFO("[join] X's first frame: skip counter {} and staged flags set (record index here {})", c.skip_counter,
              g_x_index);
  return true;
}

}  // namespace nhl::observer

// The milestone driver (AI0, 0x8340A8B0); on R it runs the restore. On X's A tick the clock
// stops when it returns, before the clock, the 0:00 whistle and the officials run (f5 8.1).
extern "C" REX_FUNC(sub_8337D6E0) {
  __imp__sub_8337D6E0(ctx, base);
  nhl::test_events::InATick(ctx, base);
  if (g_force_pending.load()) REX_STORE_U8(kAd + 0xC9, 1);
}

// The SITCOM driver (AI0, 0x8340A978).
extern "C" REX_FUNC(sub_8330C830) {
  if (!g_force_pending.exchange(false)) return __imp__sub_8330C830(ctx, base);
  ForceSynching(ctx, base);
}

// The restore (r3 the milestone manager).
extern "C" REX_FUNC(sub_83426430) {
  bool loaded = false;
  if (g_restore_pending.exchange(false) && g_c1) {
    nhl::midjoin::RepeatHandOvers(ctx, base, g_c1->humans);
    nhl::midjoin::AgreePros(ctx, base, g_c1->pros, g_c1->left);
    nhl::c1::TakeRatings(ctx, base, *g_c1);
    Load(base, ctx.r3.u32);
    g_step = Step::kLive;
    nhl::observer::InStep();
    loaded = true;
  }
  g_join_restore = loaded;
  __imp__sub_83426430(ctx, base);
  g_join_restore = false;
  if (nhl::observer::On() || nhl::observer::RelayPort()) {
    nhl::observer::RenewAiAgents(ctx, base);
    nhl::observer::ForgetEvents(base);
  }
  nhl::probe::DumpStatics(base);
}
