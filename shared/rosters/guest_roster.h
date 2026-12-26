#pragma once

#include <string>
#include <vector>
#include <rex/hook.h>
#include <rex/types.h>

namespace nhl::rosters {
// A frame for side calls below the hook's own stack.
inline void SideFrame(rex::CallFrame& call) { call.ctx.r1.u32 = (call.ctx.r1.u32 & ~15u) - 256; }

std::vector<uint8_t> ExportDynasty(PPCContext& ctx, uint8_t* base);
bool ImportDynasty(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& data);
std::string RosterVersion(PPCContext& ctx, uint8_t* base);
std::vector<uint8_t> ExportRoster(PPCContext& ctx, uint8_t* base);
std::vector<uint8_t> ExportRosterSave(PPCContext& ctx, uint8_t* base);
void LoadRosterSave(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& save);
void LoadRoster(PPCContext& ctx, uint8_t* base, const std::vector<uint8_t>& roster);
}  // namespace nhl::rosters
