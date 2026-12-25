#pragma once
// Player mods (documentation/game/mods.md).
//
// A mod is a folder under <game>/mods: its subfolders mirror _compiled (fe/, rendering/, db/, ...)
// and go over the game's files, and its *.patch.toml (Xenia's patch format) / patches.txt change the
// game's own values. Folders are on in name order (a later one wins a file); a name starting with
// '.' or '_' is off; <game>/mods/enabled.txt, when present, lists the ones that are on, in order.
// The launcher's mods menu (rinkside-launcher's mods-menu branch) instead lays mod files into _mods
// and lists them in _mods/modfiles.txt: those count as mods too.
//
// What mods change:
// - Files: served over _mods and _compiled (LooseTreeDevice::overlay_roots), and RinkSide's own
//   startup patches read them first (branding Source()). A file a mod brings wins over RinkSide's
//   branding redraws (boot splash, PRESS START title, menu logos) and over Utah's built-in logo and
//   names (favorite_team_probe.cpp).
// - Patches: the game's code is recompiled, so an instruction patch cannot be poked into memory.
//   Known instruction patches (the crowd and team-sort team counts, base disc and TU1 addresses)
//   set the value the recompiled code reads; a patch on data (outside the code) is written to guest
//   memory before the game starts; any other code patch is refused and logged.
// - Online: only the launcher's local music bank and titles may differ online (online.cpp Cfg()).
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nhl::mods {

// Reads <game>/mods, _mods/modfiles.txt and the patches once, at startup before the loose tree is
// mounted (NhllegacyApp::OnPostSetup). With a dedicated Mac online roster, only the
// launcher overlay is mounted, so skip local mod folders and their patches.
void Scan(const std::filesystem::path& game_root, bool launcher_only = false);

// The mods' file folders (each mirrors _compiled), highest priority first.
const std::vector<std::filesystem::path>& FileRoots();

// The mod file that replaces `rel` (a _compiled-relative path, '/' or '\\', any case), from a mods
// folder only.
std::optional<std::filesystem::path> Find(std::string_view rel);

// A mod brings `rel`: a mods-folder mod has it, or the launcher laid it into _mods (modfiles.txt).
bool Provides(std::string_view rel);

// Loose mod folders and launcher files outside the music bank require offline play.
bool BlocksOnline();

// One line for the log and the online notice: what is on.
const std::string& Summary();

// The corner card's text when the launcher asked for online play (NHL_ONLINE) and mods kept it off, else "".
// nhl::chat::UpdateNotice shows it (online/client/ui/nhl_chat_overlay.cpp DrawUpdateNotice).
std::string OnlineNotice();

// Which mods are on, for the generated files' stamp (branding_assets.cpp): another set remakes them.
std::string StampKey();

// The data patches (writes outside the code), applied once the image is in guest memory and before
// the game starts (NhllegacyApp::OnPreLaunchModule).
void ApplyDataPatches(uint8_t* base);

// Team 22's colour rows differ between the installed roster (mods, _mods) and the game's own: the
// roster has Utah's colours, which then win over the built-in ones.
bool RosterHasOwnColours(uint32_t team);

}  // namespace nhl::mods

// Read by the recompiled crowd and team-sort functions (tools/codegen/gmc32_sites.py, stage MODS).
// The crowd functions keep a team's own crowd textures below 30 and use the generic crowd (998)
// from 30 up. nhl_crowd_cap(team) is the "30" they compare with: team + 1 when the team has its four
// crowd textures (rendering/crowd/team_<t>_{0,1}_cm.rx2, prop_team_{0,1}_<t>_cm.rx2) and is below a
// mod patch's limit, else 30. So Seattle (30) and Vegas (31) get a crowd of their own as soon as
// their textures are there, and a team without them never asks for a file that is missing.
extern "C" int32_t nhl_crowd_cap(int32_t team);
// The team lists put NHL teams below this number first, in the game's order, and the rest by name:
// the game's 30, 32 with the 32-team roster, or a mod patch's number.
extern "C" uint32_t nhl_team_sort_limit(uint32_t game_limit);
