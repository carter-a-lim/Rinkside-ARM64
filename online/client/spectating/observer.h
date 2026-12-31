// Observer v1 (NHL_OBSERVER=1; documentation/archive/netcode-research/observer-spec.md): a copy that joins a
// relay-hosted Team Play match as an '@' member, sends nothing, and plays every slot's
// confirmed input from the relay's observer stream.
//   NHL_OBSERVER=1                 this copy is an observer (off: every hook only calls through)
//   NHL_OBSERVER_TOKEN=<token>     from Blaze's mint call
//   NHL_OBSERVER_STREAM=<ip:port>  the relay's observer TCP port
//   NHL_OBSERVER_MODE=teamplay|versus|hut  the menu path the copy walks (default teamplay)
// Or, in a game already running (contract C8): joining a live relay game whose NotifyGameSetup
// carries the attributes RSOBS (token), RSREL (stream address) and RSMODE turns the role on for
// that game, with no menu walk; leaving the game turns it off (observer_session.cpp).
// observer_session.cpp holds the on/off switch, observer.cpp the role hooks, observer_feed.cpp
// the stream client, the feeder, the catch-up and the self-check, observer_walk.cpp the menu
// walk, observer_camera.cpp the spectator camera. The frame parsers, the per-slot input rules,
// the sync self-check and the session rule are here, free of guest state, so
// tools/tests/test_observer_feed.cpp can check them.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "online/client/spectating/midjoin_controls.h"

struct PPCContext;

namespace nhl::observer {

// ---- Contract C9: the spectator API for the front end (exp/spectate-ui). Any thread. ----
// Spectating this game, by either path (NHL_OBSERVER=1 or a C8 spectate join).
bool Active();
// The guest clock runs x8 to reach live (mid-match join); how far behind live the shown play
// is, in seconds (0 when unknown); the game's spectator delay from RSDLY (-1 when unknown,
// as on the NHL_OBSERVER=1 path).
bool CatchingUp();
// Mid-match join (midjoin.cpp): one 'J' on the relay stream, which otherwise hears nothing after
// the hello, says this copy is live and may take its position at the next faceoff. False when no
// stream is open.
bool SendJoinReady();
// Before it: the player this copy brings into the match (midjoin_pro.h; empty: none).
bool SendOwnPro(std::vector<uint8_t> player, const nhl::midjoin::Controls& controls);
// A spectator asks for an open position ("H:RW"; "" withdraws): 'S', u8 length, the text on the
// same stream. Blaze claims it (or refuses) and announces it in RSWAIT / RSJOIN. False when no
// stream is open.
bool SendSeatRequest(const std::string& seat);
// Real seconds until the replay reaches live play at its measured speed; -1: not known yet.
int CatchUpSecondsLeft();
// The newest relay tick this copy knows of, and how many ticks its sim is behind it.
uint32_t LiveTick();
uint32_t BehindTicks();
int DelaySeconds();
// Leaves the game by a stock path, then the role resets (observer_session.cpp).
void RequestLeave();
// Camera presets (observer_camera.cpp): 0 broadcast, 1 follow puck, 2 follow player, 3 classic. The
// followed player moves by `dir` (+1 / -1) over the 40 player slots.
// Fallback bindings while spectating: Q/E or LB/RB (previous/next preset), Tab or Y (next player).
inline constexpr int kCameraPresets = 4;
int CameraPreset();
void SetCameraPreset(int preset);
void NextFollowPlayer(int dir);
// Spectators on the current game (attribute RSWCH, set by Blaze for players too); 0 when none
// or not in a game.
int WatchersOnThisGame();
// Where the live-games list comes from, or nullptr when not found (see observer-spec.md 6.6).
const char* LiveGamesHint();
// Website "Watch" (online/client/spectating/spectate_remote.cpp): joins Blaze game `gameId` from wherever
// the user is, through the game's own accepted-invite flow, which sends the JoinGame on the
// game's own thread; Blaze's C8 makes it a spectate join. Busy while in a game (lobby or
// match, as a player or spectator) or an offline match; it never takes a player out of a game (a
// spectator is taken out of theirs first by spectate_remote.cpp).
enum class SpectateRequest { Started, Busy, NotOnline, Failed };
SpectateRequest RequestSpectate(uint64_t gameId);
// From Started until the spectate setup begins (RSOBS seen) or fails (60 s, or a game joined
// without RSOBS).
bool RemoteSpectatePending();
// The game could not join and says so itself (its popup): no longer pending. True once after that.
void RemoteSpectateRefused();
bool TakeRefused();
// The joined game is a match in progress (Blaze's RSGO "1"): the front end goes straight to its
// loading screen, as a player's does when the match starts. The lobby screens drop a member who
// is not ready whenever the game moves on, and an observer never is.
bool GoToMatch();
// This spectating began with the website's Watch (RequestSpectate), not the game browser.
bool FromWebsiteWatch();
// ---- end of C9 ----

// The role is on: every hook tests this, never the startup environment.
bool On();
// A match ended under a spectator within the last minute (or their connection to it did).
bool WatchEnded();
// Stops the role for the current game (logged); every hook then calls through. A later game
// whose setup carries RSOBS turns it on again.
void Abort(const char* why);
// The network pump's current Blaze game (0: none), and a reader of its attributes
// (online/client/match/match_rules.cpp): C8's RSOBS, RSREL, RSDLY, RSMODE, and RSWCH.
void OnGame(uint32_t game, const std::function<std::string(const char*)>& attribute);
// The kind of game the role follows: RSMODE on a C8 spectate join, NHL_OBSERVER_MODE with
// NHL_OBSERVER=1 ("" when not given). Only checked against the game's own mode.
std::string Mode();
// RequestLeave was called for the current game: setup stops waiting (observer.cpp) and the
// feeder drops every player (observer_feed.cpp).
bool LeaveRequested();
// Asked to stop watching: the match's script quits (spectate_ui_assets.inc).
bool Leaving();
// From the match's state, every tick. True once per request, when the match's script has quit: the game's own quit is due.
bool TakeQuit();
// The match's script has quit.
void ScriptQuit();
// For the feeder: how far the sim is behind LIVE, in relay ticks.
void NoteBehind(uint32_t ticks);
// Role and camera state that must not outlive a game (observer.cpp, observer_camera.cpp).
void ResetRole();
void ResetCamera();
// The spectator's own buttons (observer_camera.cpp), from the start of the role: the menu and the
// position chooser work while the match still loads.
void StartInput();

// Feeder (observer_feed.cpp).
// Connects to the relay's stream with this token; replaces any earlier stream. `wait`: the
// start-up path, which lets logging start first.
void StartStream(const std::string& token, const std::string& relay, bool wait);
void StopStream();
// StartMatch prep: forget every slot's state and queued record.
void ResetFeed();
// Relay slot -> game index (-1: none), from the multi comm's ConnApi table.
void SetSlotMap(const std::array<int32_t, 12>& map);
// Replaces the stock merge (QueueManager `qm`): pushes every finished record into the OCUQ.
void FeedMerge(PPCContext& ctx, uint8_t* base, uint32_t qm);
// Guest clock back to x1 (catch-up over, or the role stopped).
void NormalSpeed();

// The newest faceoff checkpoint the stream brought (SNAP frames; online/client/spectating/c1.h bytes), empty
// when none yet. Any thread.
std::vector<uint8_t> NewestSnap();
// The stream's checkpoint for faceoff X (the first a player sent: the one every player loads),
// empty when it has not come (or is older than the last few); `newest` the newest X it brought.
std::vector<uint8_t> SnapFor(uint32_t x, uint32_t& newest);
// The current game's RSREL port (0: none). Blaze gives a relay game's players RSREL too: their
// copies send faceoff checkpoints to that port at the address their game reaches the relay on.
uint16_t RelayPort();

// Live join at the latest faceoff (observer_join.cpp; NHL_LIVE_JOIN=0 turns it off): what the
// feeder does with the merged record of relay tick n at guest `merged` before pushing it, with
// `queued` records in the OCUQ.
// kPushAgain: push it, keep it queued. kSkip: drop it, a player leaving in it leaves in the next one pushed.
enum class JoinAct { kPush, kDrop, kHold, kPushAgain, kSkip };
// The records a joiner leaves out between X and R. A copy takes one or two there (646 faceoffs, 2026-12-29); the
// players' take one for every record of a pause, which must not be played.
inline uint32_t PausedRecords(uint32_t x, uint32_t r) { return r > x + 2 ? r - x - 1 : 0; }
JoinAct JoinGate(uint8_t* base, uint32_t n, uint32_t merged, uint32_t queued);
// This spectator's match is another than the players' (observer_feed.cpp): JoinGate has it start again from their next
// faceoff. InStep: it has their state again.
bool OutOfStep();
void InStep();
void JoinReset();  // at StartMatch
// The skip check's start on X's first frame: sets the capturing copy's counter and staged flags;
// false on every other frame.
bool JoinApplyXEntry(uint8_t* base, uint32_t skip_object);
// A copy that joined the match live has loaded its checkpoint and plays on from it (or never
// joined late): its later faceoffs are the players'. False up to and during that load's restore.
bool JoinSettled();
// This copy's match has begun to run: past the loading screens, there is something to watch.
inline std::atomic<bool> g_match_runs{false};
inline bool MatchRuns() { return g_match_runs.load(std::memory_order_relaxed); }
// AI0's update, each A tick before it runs (online/client/netplay/sim_sync_jobs.cpp): a spectator's intermission
// screens get A taps.
void SpectatorATick(uint8_t* base);
// A spectator's FE is on its intermission screens, which wait for A: the input path taps A
// (shared/input/input_block.cpp). Any thread.
bool AutoConfirm();

// The input driver's slot (sub_8313A930, P5 and after each tick): after the end-of-match
// switch, keeps the sim ticking with empty records, as the players' own pushes do.
void FeedIdle(PPCContext& ctx, uint8_t* base);
// A sync record this copy's sim made (sub_8320EDB0, hooked in desync_trace.cpp).
void NoteOwnSync(uint8_t* base, uint32_t record);

// Camera rule (a8): the requested camera id, from online/client/netplay/sim_camera_gate.cpp's vfn 0x1E8 hook.
void NoteCamera(uint32_t id, bool camgate);

// Menu walk (observer_walk.cpp): every loose asset the guest opens (shared/filesystem/loose_tree_device.cpp),
// and the StartMatch prep.
void OnAssetOpen(std::string_view path);
void OnStartMatch();

// Which game the role belongs to (C8). It is on from start-up with NHL_OBSERVER=1 and then
// takes the first game joined; otherwise a game whose setup carries a token starts it. Leaving
// that game (none, or another one) stops it. A stopped game doesn't restart it while the copy
// is still in it (after an abort); once the copy has left, joining it again spectates again.
class SpectateSession {
 public:
  enum Action { kNothing, kStart, kStop };
  explicit SpectateSession(bool active) : active_(active) {}
  Action Update(uint32_t game, bool token) {
    if (active_) {
      if (game_ == 0) {
        game_ = game;
        return kNothing;
      }
      if (game == game_) return kNothing;
      Stopped();
      return kStop;
    }
    if (!game) {
      done_ = 0;
      return kNothing;
    }
    if (!token || game == done_) return kNothing;
    active_ = true;
    game_ = game;
    return kStart;
  }
  // Also after an abort, so the same game does not start it again.
  void Stopped() {
    if (!active_) return;
    active_ = false;
    done_ = game_;
    game_ = 0;
  }
  bool Active() const { return active_; }

 private:
  bool active_;
  uint32_t game_ = 0, done_ = 0;
};

// LIVE frame (type 2, contract C3): the newest relay tick the stream may send.
inline bool ParseLive(const uint8_t* p, size_t size, uint32_t& n) {
  if (size != 5 || p[0] != 2) return false;
  n = uint32_t(p[1]) | uint32_t(p[2]) << 8 | uint32_t(p[3]) << 16 | uint32_t(p[4]) << 24;
  return true;
}

// LOBBY frame (type 3, contract C3b): a lobby message the relay forwarded after the match's
// first TICK round, at relay tick n, from relay slot `slot`; `bytes` is the payload exactly as
// players got it over DirtySDK.
struct LobbyFrame {
  uint32_t n = 0;
  uint8_t slot = 0;
  std::vector<uint8_t> bytes;
};
inline bool ParseLobby(const uint8_t* p, size_t size, LobbyFrame& out) {
  if (size < 8 || p[0] != 3) return false;
  const size_t len = size_t(p[6]) | size_t(p[7]) << 8;
  if (size != 8 + len) return false;
  out.n = uint32_t(p[1]) | uint32_t(p[2]) << 8 | uint32_t(p[3]) << 16 | uint32_t(p[4]) << 24;
  out.slot = p[5];
  out.bytes.assign(p + 8, p + 8 + len);
  return true;
}
// Feeder -> role hooks: a C3b lobby message whose tick the sim has reached joins the
// held-message queue that the net pump hook drains (observer.cpp).
void InjectLobby(std::vector<uint8_t> msg);

// Catch-up (plan 6.1 fallback): the guest clock runs x8 from more than 2 s (60 relay ticks
// at 30 records a second) behind LIVE until within 1 s.
constexpr uint32_t kFastFrom = 60, kFastUntil = 30;
inline bool FastForward(bool fast, uint32_t live, uint32_t sim) {
  const uint32_t behind = live > sim ? live - sim : 0;
  return fast ? behind > kFastUntil : behind > kFastFrom;
}

// Self-check (spec 6.3): sync records {u8 tag, u8 flag, 2 unused, u32 state, u32 game time}.
// Players' records ride their Guaranteed inputs; this copy's sim makes its own. Records are
// matched by game time; a player's record repeats until acknowledged, so a (slot, time) pair
// is compared once.
struct SyncRecord {
  uint8_t tag = 0;
  uint32_t state = 0, time = 0;
};
struct SyncMismatch {
  uint8_t slot = 0;
  SyncRecord mine, theirs;
};
class SyncCheck {
 public:
  void Reset() { times_.clear(); compared_ = apart_ = 0; }
  void Restart() { times_.clear(); apart_ = 0; }  // after a restore: the records before it were another match's
  std::vector<SyncMismatch> Own(const SyncRecord& r) {
    Entry& e = At(r.time);
    e.own = true;
    e.mine = r;
    std::vector<SyncMismatch> out;
    for (const auto& [slot, theirs] : e.theirs) Compare(e, slot, theirs, out);
    e.theirs.clear();
    return out;
  }
  std::vector<SyncMismatch> Player(uint8_t slot, const SyncRecord& r) {
    Entry& e = At(r.time);
    std::vector<SyncMismatch> out;
    if (slot >= 32 || e.done & (1u << slot)) return out;
    if (e.own) {
      Compare(e, slot, r, out);
    } else {
      for (const auto& t : e.theirs)
        if (t.first == slot) return out;
      e.theirs.push_back({slot, r});
    }
    return out;
  }
  uint64_t Compared() const { return compared_; }
  // Records in a row that differed from every player's: one player out of step alone never adds up.
  uint32_t Apart() const { return apart_; }

 private:
  struct Entry {
    bool own = false;
    SyncRecord mine;
    uint32_t done = 0;  // slots compared
    std::vector<std::pair<uint8_t, SyncRecord>> theirs;
  };
  static constexpr size_t kKeep = 4096;  // game times kept (records come ~3 a second)
  Entry& At(uint32_t time) {
    if (times_.size() >= kKeep && !times_.count(time)) times_.erase(times_.begin());
    return times_[time];
  }
  void Compare(Entry& e, uint8_t slot, const SyncRecord& theirs, std::vector<SyncMismatch>& out) {
    e.done |= 1u << slot;
    ++compared_;
    if (theirs.state != e.mine.state) out.push_back({slot, e.mine, theirs}), ++apart_;
    else apart_ = 0;
  }
  std::map<uint32_t, Entry> times_;
  uint64_t compared_ = 0;
  uint32_t apart_ = 0;
};

// One relay TICK frame (spec 5.2).
enum Kind : uint8_t { kEmpty = 1, kGuaranteed = 2, kSupersedable = 3, kDisconnected = 4 };
struct TickEntry {
  uint8_t slot = 0, kind = 0;
  std::vector<uint8_t> bytes;
};
struct TickFrame {
  uint32_t n = 0;
  uint8_t flags = 0, roster = 0;
  std::vector<TickEntry> entries;
  std::vector<std::pair<uint8_t, std::string>> owners;  // relay slot, the join it is, from this frame on
};

// `p` holds the bytes after the frame's u32 length: u8 type, then the body (little-endian).
// False for another frame type or a malformed frame.
inline bool ParseTick(const uint8_t* p, size_t size, TickFrame& out) {
  auto u16 = [&](size_t i) { return uint32_t(p[i]) | uint32_t(p[i + 1]) << 8; };
  if (size < 8 || p[0] != 1) return false;
  out.n = u16(1) | u16(3) << 16;
  out.flags = p[5];
  out.roster = p[6];
  const uint32_t count = p[7];
  out.entries.clear();
  size_t i = 8;
  for (uint32_t k = 0; k < count; ++k) {
    if (i + 4 > size) return false;
    TickEntry e;
    e.slot = p[i];
    e.kind = p[i + 1];
    const size_t len = u16(i + 2);
    i += 4;
    if (i + len > size) return false;
    e.bytes.assign(p + i, p + i + len);
    i += len;
    out.entries.push_back(std::move(e));
  }
  return i == size;
}

// What one relay slot puts in for one frame: its wire bytes, or its drop.
struct Contribution {
  uint8_t slot = 0;
  bool drop = false;
  std::vector<uint8_t> bytes;
};

// The multi comm's per-slot input rules (r8 findings 2 and 15): inputs are saved but count for nobody
// until every slot has sent one (the start gate, sub_83210B60 / sub_8320EED0), then Empty repeats a
// slot's last bytes. Per slot instead (until 2026-12-21), two first inputs a tick apart left one
// slot's records a tick off for the whole match: a joiner missed his faceoffs, then split (run e1).
// A slot that comes later puts in nothing until its first input. One that shows Disconnected, or is
// missing after it appeared, drops once and stays gone.
class SlotRules {
 public:
  void Reset() { slots_ = {}; open_ = false; }
  std::vector<Contribution> Apply(const TickFrame& f) {
    std::vector<Contribution> out;
    std::array<bool, 256> seen{};
    if (!open_) {
      open_ = !f.entries.empty();
      for (const TickEntry& e : f.entries) {
        slots_[e.slot].sent |= e.kind != kEmpty;
        open_ &= slots_[e.slot].sent;
      }
    }
    for (const TickEntry& e : f.entries) {
      Slot& s = slots_[e.slot];
      seen[e.slot] = true;
      if (s.gone) {
        // The relay gives a leaver's slot to another after leaving it out for seconds (promotion.rs).
        if (s.away < kReuseAway || e.kind == kDisconnected) continue;
        s = Slot{};
        s.sent = true;
      }
      if (e.kind == kDisconnected) {
        if (s.present) Drop(e.slot, out);
        continue;
      }
      s.present = true;
      if ((e.kind == kGuaranteed || e.kind == kSupersedable) && !e.bytes.empty()) {
        s.saved = e.bytes;
        s.delivered = true;
      }
      if (open_ && s.delivered) out.push_back({e.slot, false, s.saved});
    }
    for (size_t k = 0; k < slots_.size(); ++k) {
      if (seen[k]) continue;
      if (slots_[k].present) Drop(uint8_t(k), out);
      else if (slots_[k].gone) ++slots_[k].away;
    }
    return out;
  }

 private:
  struct Slot {
    bool present = false, sent = false, delivered = false, gone = false;
    uint32_t away = 0;  // frames without it since it is gone
    std::vector<uint8_t> saved;
  };
  void Drop(uint8_t slot, std::vector<Contribution>& out) {
    slots_[slot].present = false;
    slots_[slot].gone = true;
    out.push_back({slot, true, {}});
  }
  static constexpr uint32_t kReuseAway = 30;
  std::array<Slot, 256> slots_{};
  bool open_ = false;  // the start gate
};

}  // namespace nhl::observer
