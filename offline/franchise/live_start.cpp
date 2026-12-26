#include "offline/franchise/live_start.h"
#include "offline/franchise/live_data.h"
#include "offline/mods/mods.h"
#include "online/client/gm-connected/gmc32.h"
#include "shared/rosters/guest_roster.h"

#include <atomic>
#include <chrono>
#include <ctime>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <rex/logging.h>
#include <rex/hook.h>
#include "generated/default/nhllegacy_init.h"

REX_EXTERN(sub_82A22028);
REX_EXTERN(sub_82BBA5E8);

namespace nhl::live {
namespace {
using Clock = std::chrono::steady_clock;
struct Job {
  std::atomic<bool> cancelled{false};
  std::atomic<int> progress{0};
  std::atomic<bool> finished{false};
  std::string error;
  Season season;
};
struct Setup {
  std::mutex mutex;
  std::atomic<bool> visible{false};
  std::string builtin;
  bool available = false, selected = false, creating = false;
  std::shared_ptr<Job> job;
  std::string notice;
  Clock::time_point until{};
  std::jthread worker;
};
Setup setup;

int Today() {
  const auto now = std::time(nullptr);
  std::tm t{};
#ifdef _WIN32
  localtime_s(&t, &now);
#else
  localtime_r(&now, &t);
#endif
  return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

// The daily GM events live outside the TDB in the dynasty save. Replaying
// several months of them in the first advance overruns the guest's daily
// event storage. Use its normal end-of-day drain through yesterday without
// notifying the league listeners. Today's tasks stay queued for the player.
bool SyncEvents(PPCContext& ctx, uint8_t* base, int day) {
  constexpr uint32_t logAddress = 0x83BDCAB0, listenerCount = 0x83BDCAB4;
  const uint32_t log = REX_LOAD_U32(logAddress);
  if (!log || !REX_LOAD_U32(log + 4) || !REX_LOAD_U32(log + 924)) return false;
  rex::CallFrame call(ctx);
  rosters::SideFrame(call);
  call.ctx.r3.u64 = log;
  call.ctx.r4.u64 = call.ctx.r1.u32 + 128;
  REX_STORE_U32(call.ctx.r4.u32, day - 1);
  const auto count = REX_LOAD_U32(listenerCount);
  REX_STORE_U32(listenerCount, 0);
  sub_82BBA5E8(call.ctx, base);
  REX_STORE_U32(listenerCount, count);
  auto next = REX_LOAD_U32(log + 924);
  REXLOG_INFO("[live-start] next GM event on {}", next ? REX_LOAD_U32(next + 8) : 0);
  return true;
}

void Reset() {
  if (setup.job) setup.job->cancelled = true;
  setup.job.reset();
  setup.creating = setup.visible = false;
  setup.notice.clear();
}

void Fetch(const std::shared_ptr<Job>& job) {
  try {
    job->season = Download(Today(), [job](int percent) {
      if (job->cancelled) throw std::runtime_error("Cancelled");
      job->progress = percent;
    });
    REXLOG_INFO("[live-start] downloaded {} games, {} stat lines and {} contracts", job->season.games.size(),
                job->season.lines.size(), job->season.contracts.size());
  } catch (const std::exception& e) {
    REXLOG_WARN("[live-start] {}", e.what());
    job->error = e.what();
    if (job->error.starts_with("[json.") || job->error.size() > 45) job->error = "Incomplete league data";
  }
  job->finished = true;
}
}  // namespace

void RememberRoster(PPCContext& ctx, uint8_t* base) {
  if (nhl_gmc32_roster_ready() && !mods::Provides("db/nhlng.db"))
    setup.builtin = rosters::RosterVersion(ctx, base);
}

bool OnlineRosterActive() {
  std::lock_guard lock(setup.mutex);
  return setup.available;
}

void Screen(PPCContext& ctx, uint8_t* base, std::string_view trace) {
  constexpr std::string_view marker = "changeMainScreen() [sScreenId, objContextData] ";
  const auto pos = trace.find(marker);
  if (pos == trace.npos && !trace.starts_with("LiveStart:")) return;
  std::lock_guard lock(setup.mutex);
  if (trace.starts_with("LiveStart:")) {
    setup.selected = setup.available && trace == "LiveStart:value=1";
    return;
  }
  const auto screen = trace.substr(pos + marker.size());
  const bool team = screen.starts_with("game/screens/dynasty/SelectTeamScreen,");
  const bool start = team && setup.selected;
  setup.selected = false;
  if (setup.notice.empty()) Reset();
  if (screen.starts_with("game/screens/dynasty/modeEntry,") ||
      screen.starts_with("external/ion_sports07/screens/misc/gameSettings,") || team) {
    setup.available = !setup.builtin.empty() && setup.builtin == rosters::RosterVersion(ctx, base);
  }
  if (start && setup.available && nhl_gmc32_offline) {
    Reset();
    setup.visible = true;
    setup.job = std::make_shared<Job>();
    setup.worker = std::jthread(Fetch, setup.job);
    REXLOG_INFO("[live-start] downloading for new GM");
  }
}

Card Current() {
  if (!setup.visible) return {};
  std::lock_guard lock(setup.mutex);
  if (!setup.visible) return {};
  if (!setup.notice.empty()) {
    if (Clock::now() >= setup.until) {
      Reset();
      return {};
    }
    return {"Live Start", setup.notice};
  }
  const auto& job = setup.job;
  if (!job) return {};
  if (!job->finished) {
    int progress = job->progress;
    std::string label =
        progress < 20 ? "Downloading rosters, contracts and stats" : "Importing NHL and AHL game reports";
    return {"Live Start   " + std::to_string(progress) + "%", label + "   /   B to cancel", progress};
  }
  if (!job->error.empty()) return {"Live Start   Off", job->error + "   /   Back to Quick Settings"};
  if (setup.creating) return {"Live Start", "Updating the calendar, standings and team rosters", 98};
  return {"Live Start   On", "Season ready   /   Choose your team"};
}

bool FilterPad(unsigned user, uint16_t buttons) {
  if (!setup.visible) return false;
  std::lock_guard lock(setup.mutex);
  if (!setup.visible || !setup.job) return false;
  if (setup.creating) return true;
  if (setup.job->finished) return false;
  if (!user && (buttons & 0x2000)) setup.job->cancelled = true;
  return true;
}

// Only the new offline league path reaches the prospects setup. A normal save
// load shares the reader below, but can never arm it on its own.
void NewLeague() {
  if (!setup.visible) return;
  std::lock_guard lock(setup.mutex);
  if (setup.job && setup.job->finished && setup.job->error.empty())
    setup.creating = true;
  else
    Reset();
}

void BeforeLeagueLoad(PPCContext& ctx, uint8_t* base) {
  if (!setup.visible || !nhl_gmc32_offline) return;
  std::shared_ptr<Job> job;
  {
    std::lock_guard lock(setup.mutex);
    if (!setup.creating || !setup.job) return;
    job = setup.job;
  }
  std::string notice;
  try {
    const uint32_t states = REX_LOAD_U32(0x83BD7914);
    if (!states) throw std::runtime_error("League states unavailable");
    auto original = rosters::ExportDynasty(ctx, base);
    auto edited = original;
    const auto report = Apply(job->season, edited);
    if (!rosters::ImportDynasty(ctx, base, edited)) throw std::runtime_error("League buffer unavailable");
    try {
      Verify(edited, rosters::ExportDynasty(ctx, base));
      if (!SyncEvents(ctx, base, report.day)) throw std::runtime_error("League events unavailable");
    } catch (...) {
      rosters::ImportDynasty(ctx, base, original);
      throw;
    }
    // The guest has already cached the preseason flags. Its next save
    // flushes that cache over the DB, so publish the same values there.
    for (int type : {0, 1, 2, 95}) {
      rex::CallFrame call(ctx);
      call.ctx.r1.u32 -= 0x70;
      call.ctx.r3.u64 = states;
      call.ctx.r4.u64 = type;
      call.ctx.r5.u64 = type == 0 ? report.day : type == 2 ? 2 : 0;
      call.ctx.r6.u64 = call.ctx.r7.u64 = 0;
      sub_82A22028(call.ctx, base);
    }
    REXLOG_INFO("[live-start] applied {} finals, {} players, {} substitutes, {} contracts, {} stat lines",
                report.finals, report.players, report.substitutes, report.contracts, report.lines);
    notice = "Season updated   /   " + std::to_string(report.finals) + " games imported";
  } catch (const std::exception& e) {
    REXLOG_WARN("[live-start] import failed: {}", e.what());
    notice = "Import failed. This is a standard preseason career.";
  }
  std::lock_guard lock(setup.mutex);
  setup.job.reset();
  setup.creating = false;
  setup.notice = std::move(notice);
  setup.until = Clock::now() + std::chrono::seconds(8);
}
}  // namespace nhl::live
