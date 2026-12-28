#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct PPCContext;

namespace nhl::online::custom {
constexpr uint32_t kControl = 0x72737472;
constexpr uint16_t kPort = 49315;
using Bytes = std::vector<uint8_t>;
using Attribute = std::function<std::string(const char*)>;

// Network pump and the front end (the only place we enter the roster loader).
void Session(uint64_t game, int mode, const Attribute& attr);
std::string Command();
void Tick(PPCContext& ctx, uint8_t* base);
bool Keep(const char* required);
void Checked(const char* required, bool matched);
bool BlockStart();
bool BlockPublic();
std::string Status();

// Native match creation settings. Index zero is always the live roster.
void Settings(int mode, bool reset);
int OptionCount(int mode);
std::string Option(int index);
int Selection();
void SelectOption(int index);
void CopySaveSection(uint8_t* output, uint32_t size);
bool Offer(uint64_t friend_id, Bytes& info);
bool IsCustom(const Bytes& info);
void Accept(const Bytes& info);
bool OpenSaveList();
std::string SuggestedName();
void SaveListClosed();
bool Saving();
void JoinedInvite(uint64_t tag, const Bytes& info);
void Signal(uint32_t ip, std::span<const uint8_t> b);
void Direct(uint32_t ip, std::span<const uint8_t> b);

// roster_sync.cpp: swap only in memory, retaining the original offline snapshot.
std::string Apply(PPCContext& ctx, uint8_t* base, const Bytes& file);
void Live(PPCContext& ctx, uint8_t* base);
}  // namespace nhl::online::custom
