#include <algorithm>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include "generated/default/nhllegacy_init.h"

#include "shared/rosters/guest_roster.h"
#include "shared/runtime/guest_memory.h"

using nhl::guest::GuestAlloc;
using nhl::guest::LoadBE32;
using nhl::guest::StoreBE32;

REX_EXTERN(sub_82A07D88);  // -> game database owner (+8 = database)
REX_EXTERN(sub_82A08100);  // (manager, out, size): roster version string
REX_EXTERN(sub_82A150B8);  // (manager, data): load a roster
REX_EXTERN(sub_827AE8F8);  // (owner, data, size): import roster tables
REX_EXTERN(sub_827B5D48);  // (database, id) -> roster file
REX_EXTERN(sub_827B5DB0);  // (database, id) -> roster file
REX_EXTERN(sub_827B8AA8);  // (roster file) -> exported size
REX_EXTERN(sub_827B8CA8);  // (roster file, out, size*): export
REX_EXTERN(sub_82A08410);  // (manager): after a roster load

namespace nhl::rosters {
constexpr uint32_t kRosterManager = 0x83BD72A0;   // made by sub_82A171A8
constexpr uint32_t kRosterSetup = 0x83BD7188;     // what sub_82A14F40 sets up (sub_82BB6F98)
constexpr uint32_t kRostersFile = 0x82056EDC;     // "rosters": what a roster save holds
constexpr uint32_t kRosterTableIds = 0x82057188;  // +108 export, +112 size
constexpr uint32_t kGameDatabase = 0x82D93ADC;    // sub_8256F748's database owner
uint32_t g_roster_buffer = 0;          // guest copy handed to the export and the load
uint32_t g_roster_buffer_size = 0;

uint32_t RosterOwner(rex::CallFrame& call, uint8_t* base) {
  sub_82A07D88(call.ctx, base);
  return call.ctx.r3.u32;
}

std::string RosterVersion(PPCContext& ctx, uint8_t* base) {
  if (!LoadBE32(base + kGameDatabase)) return "";  // not made yet: asking would make it
  rex::CallFrame call(ctx);
  SideFrame(call);
  const uint32_t text = call.ctx.r1.u32 + 128;
  std::memset(base + text, 0, 64);
  call.ctx.r3.u32 = LoadBE32(base + kRosterManager);
  call.ctx.r4.u32 = text;
  call.ctx.r5.u32 = 64;
  sub_82A08100(call.ctx, base);
  const char* s = reinterpret_cast<const char*>(base + text);
  return std::string(s, strnlen(s, 63));
}

// A guest buffer of at least size bytes.
uint32_t RosterBuffer(uint32_t size) {
  if (size > g_roster_buffer_size) {
#ifdef __APPLE__
    if (g_roster_buffer) (void)REX_GUEST_MEMORY()->Free(g_roster_buffer);
#else
    if (g_roster_buffer) REX_KERNEL_MEMORY()->SystemHeapFree(g_roster_buffer);
#endif
    g_roster_buffer = GuestAlloc(size);
    g_roster_buffer_size = g_roster_buffer ? size : 0;
  }
  return g_roster_buffer;
}

// The roster in memory as the game's own export writes it (sub_831E7410's backup).
std::vector<uint8_t> ExportRoster(PPCContext& ctx, uint8_t* base) {
  rex::CallFrame call(ctx);
  SideFrame(call);
  const uint32_t owner = RosterOwner(call, base);
  const uint32_t db = owner ? LoadBE32(base + owner + 8) : 0;
  uint32_t size = 0;
  if (db) {
    call.ctx.r3.u32 = db;
    call.ctx.r4.u32 = LoadBE32(base + kRosterTableIds + 112);
    sub_827B5D48(call.ctx, base);
    if (call.ctx.r3.u32) {
      sub_827B8AA8(call.ctx, base);
      size = call.ctx.r3.u32;
    }
  }
  const uint32_t buffer = size && size <= 64u << 20 ? RosterBuffer(size) : 0;
  if (!buffer) return {};
  const uint32_t written = call.ctx.r1.u32 + 128;
  StoreBE32(base + written, size);
  call.ctx.r3.u32 = db;
  call.ctx.r4.u32 = LoadBE32(base + kRosterTableIds + 108);
  sub_827B5DB0(call.ctx, base);
  if (!call.ctx.r3.u32) return {};
  call.ctx.r4.u32 = buffer;
  call.ctx.r5.u32 = written;
  sub_827B8CA8(call.ctx, base);
  return std::vector<uint8_t>(base + buffer, base + buffer + size);
}

// The "rosters" file as the game's roster save writes it (sub_82BB7F58).
static std::vector<uint8_t> ExportFile(PPCContext& ctx, uint8_t* base, uint32_t name) {
  rex::CallFrame call(ctx);
  SideFrame(call);
  const uint32_t owner = RosterOwner(call, base);
  const uint32_t db = owner ? LoadBE32(base + owner + 8) : 0;
  if (!db) return {};
  call.ctx.r3.u32 = db;
  call.ctx.r4.u32 = name;
  sub_827B5D48(call.ctx, base);
  const uint32_t file = call.ctx.r3.u32;
  if (!file) return {};
  sub_827B8AA8(call.ctx, base);
  const uint32_t size = call.ctx.r3.u32;
  const uint32_t buffer = size && size <= 64u << 20 ? RosterBuffer(size) : 0;
  if (!buffer) return {};
  const uint32_t written = call.ctx.r1.u32 + 128;
  StoreBE32(base + written, size);
  call.ctx.r3.u32 = file;
  call.ctx.r4.u32 = buffer;
  call.ctx.r5.u32 = written;
  sub_827B8CA8(call.ctx, base);
  return std::vector<uint8_t>(base + buffer, base + buffer + size);
}

std::vector<uint8_t> ExportRosterSave(PPCContext& ctx, uint8_t* base) {
  return ExportFile(ctx, base, kRostersFile);
}

std::vector<uint8_t> ExportDynasty(PPCContext& ctx, uint8_t* base) {
  return ExportFile(ctx, base, 0x82056ECC);  // "dynasty"
}

bool ImportDynasty(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& data) {
  const uint32_t size = uint32_t(data.size());
  const auto buffer = RosterBuffer(size);
  if (!buffer || !size) return false;
  rex::CallFrame call(ctx);
  SideFrame(call);
  std::memcpy(base + buffer, data.data(), size);
  call.ctx.r3.u32 = RosterOwner(call, base);
  call.ctx.r4.u32 = buffer;
  call.ctx.r5.u32 = size;
  sub_827AE8F8(call.ctx, base);
  return true;
}

// A roster save loaded as the game's Load Roster does it (sub_82BB6F98).
void LoadRosterSave(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& save) {
  const uint32_t size = uint32_t(save.size());
  const uint32_t buffer = RosterBuffer(size);
  if (!buffer) return;
  rex::CallFrame call(ctx);
  SideFrame(call);
  std::memcpy(base + buffer, save.data(), size);
  call.ctx.r3.u32 = RosterOwner(call, base);
  call.ctx.r4.u32 = buffer;
  call.ctx.r5.u32 = size;
  sub_827AE8F8(call.ctx, base);
  call.ctx.r3.u32 = LoadBE32(base + kRosterSetup);
  sub_82A14F40(call.ctx, base);
  call.ctx.r3.u32 = LoadBE32(base + kRosterManager);
  sub_82A08410(call.ctx, base);
}

// The game's roster load, then the same data imported once more.
void LoadRoster(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& roster) {
  const uint32_t size = uint32_t(roster.size());
  const uint32_t buffer = RosterBuffer(size);
  if (!buffer) return;
  rex::CallFrame call(ctx);
  SideFrame(call);
  std::memcpy(base + buffer, roster.data(), size);
  call.ctx.r3.u32 = LoadBE32(base + kRosterManager);
  call.ctx.r4.u32 = buffer;
  sub_82A150B8(call.ctx, base);
  std::memcpy(base + buffer, roster.data(), size);
  call.ctx.r3.u32 = RosterOwner(call, base);
  call.ctx.r4.u32 = buffer;
  call.ctx.r5.u32 = size;
  sub_827AE8F8(call.ctx, base);
}
}  // namespace nhl::rosters
