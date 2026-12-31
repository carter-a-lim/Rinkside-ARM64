#pragma once
#include <cstdint>

struct PPCContext;
namespace nhl::career {
void NewLeague(PPCContext& ctx, uint8_t* base);
void BeforeLeagueLoad(PPCContext& ctx, uint8_t* base);
}
