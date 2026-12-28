#pragma once
// Roster saves made before the 32-team roster (v0.28), upgraded on disk at boot.
//
// The 32-team roster (tools/content/bagm32_roster.py) changed what a roster save holds: the player
// bio's team rights field grew from 5 to 6 bits and two calendar tables got more room, so the
// game's roster in memory is bigger. The game reads a roster save only when the file is
// exactly as big as its own would be (0x2C header + the roster in memory + 4), so every
// roster saved before showed "<save> appears to be damaged and cannot be used".
//
// Once the game has set its roster up at boot (before a profile signs in and loads its
// roster), shared/rosters/guest_roster.cpp exports it ("rosters", as a roster save holds it) and every
// roster save under the user data folder on an older layout is rebuilt on it: the player's
// rows copied over field by field, the 32-team calendars, divisions and farm clubs' team rows
// kept from the game's roster, then bagm32_roster.py's fit_players run on it (Seattle's and
// Vegas's players signed with their rights, Coachella Valley and Henderson filled and given
// lines). The game's own inflate and deflate do the (de)compression. The original file is
// kept in <user data>/roster-backups.
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace nhl::roster_upgrade {

// Club slots 0..29 in the base game, plus 30 and 31 with the expanded roster.
using MenuPortraits = std::array<std::vector<uint32_t>, 32>;
MenuPortraits ClubPortraits(std::vector<uint8_t> database);

// Every row of table `table` whose int field `key` is `value`, each as its int fields in definition order
// (string fields left out). Empty when the database or the table cannot be read. offline/mods/mods.cpp compares a
// team's colour rows ("sozv", team "BSXd") between the installed roster and the game's own.
std::vector<std::vector<uint32_t>> RowsWhere(std::vector<uint8_t> database, const char* table, const char* key,
                                            uint32_t value);

void Initialize(const std::filesystem::path& user_root);
const std::filesystem::path& UserRoot();

// Every profile's roster save files (<xuid>/454109EC/00000001/ROSTER */ROSTER *).
std::vector<std::filesystem::path> RosterSaves();

// A roster save file's parts: the section size (0x24) and its zlib stream (after the u32 LE
// length at 0x2C). Nullopt when it is not a compressed "RosterFile" save with intact CRCs.
struct SaveParts {
  uint32_t section_size = 0;
  std::vector<uint8_t> zlib;
};
std::optional<SaveParts> ReadSave(const std::vector<uint8_t>& file);

// `old_file`'s header around a new section: u32 LE zlib length, `zlib`, zeros up to
// `section_size`; both CRCs recomputed. Nullopt when `zlib` does not fit.
std::optional<std::vector<uint8_t>> Rewrap(const std::vector<uint8_t>& old_file, const std::vector<uint8_t>& zlib,
                                           uint32_t section_size);

// True when `db` is a roster database ("DB" t3db) whose player bio table has a narrower
// team rights field than `current`'s: a roster saved before the 32-team roster.
bool IsOlderLayout(const std::vector<uint8_t>& db, const std::vector<uint8_t>& current);

// `old_db` on `current`'s layout (the result is current.size() bytes), or nullopt when it
// cannot be done (unreadable, a table holds more rows than the game has room for, ...).
// `why`: the reason on failure, what the farm clubs got on success.
std::optional<std::vector<uint8_t>> UpgradeRoster(const std::vector<uint8_t>& old_db,
                                                  const std::vector<uint8_t>& current,
                                                  std::string* why);

// True when `db` has `current`'s tables and fields but some table's room differs. The game sizes some
// tables of a roster save from the rows the roster lists, so content that adds rows changes the save
// size: 0.33.12's jerseys (stockteamjerseys 787 -> 987 rows: room 843 -> 1043; gear colours 6000 ->
// 6054 rows: room 6000 -> 11880) made every roster saved before it "damaged".
// `why` (optional): on false, the first difference that rules the save out (logged at boot).
// `compatible` is true only for an exact table, field and room match. A malformed file sets both results false.
bool IsOtherRoom(const std::vector<uint8_t>& db, const std::vector<uint8_t>& current,
                 std::string* why = nullptr, bool* compatible = nullptr);

// `old_db` on `current`'s room (the result is current.size() bytes): every table's rows as saved,
// except the stock jersey and gear-colour tables, which are game content and come from `current`.
// Nullopt when a table's rows do not fit (`why` says which).
std::optional<std::vector<uint8_t>> RefitRoster(const std::vector<uint8_t>& old_db,
                                                const std::vector<uint8_t>& current, std::string* why);

}  // namespace nhl::roster_upgrade
