#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
namespace nhl::branding {
// Decode a menu movie's picture directly from the installed BIG (mods first).
// The caller schedules this off the presentation thread.
struct MenuImage {
  unsigned width = 0, height = 0;
  std::vector<uint8_t> rgba;
};
std::vector<uint8_t> ThreesReplayTitle();
MenuImage LoadClubPortrait(int club, unsigned index);
MenuImage LoadMenuImage(const std::string &relative, bool playstation);

// Starts fetching the player's latest ranked game for the menu notification, so
// PrepareAssets need not wait for the match server. Call once, early.
void StartWelcomeFetch();
void PrepareAssets(const std::filesystem::path &compiled_root,
                   const std::filesystem::path &writable_cache);
// An arena .rx2 (rendering/ stadium, jumbotron, icesurface, puck, banner) with the EA logos in
// it redrawn as RinkSide art, base level and mips; nullptr when the file holds
// none of them (or cannot be patched, which is logged). *redrawn counts the
// replaced logos.
std::shared_ptr<const std::vector<uint8_t>> PatchArenaTextures(const std::vector<uint8_t> &rx2,
                                                               unsigned *redrawn = nullptr, bool plain_boards = false);
// Arcade Threes keeps separate native textures for the sheet, badge and stripe.
enum class ThreesLayer { None, Sheet, Center, Stripe };
ThreesLayer ThreesIceLayer(std::string_view filename);
std::shared_ptr<const std::vector<uint8_t>> ThreesIce(const std::vector<uint8_t> &rx2, ThreesLayer layer);
// An ice decal .rx2 (rendering/icesurface ad or centre-ice texture) laid onto the ice: every
// texel made opaque, its colour blended over the ice white where it was see-through, base
// level and mips. For the 3 on 3 outdoor rink (online/client/match/three_on_three.cpp), whose
// frost is drawn only where an ice piece's decal is opaque. nullptr when it cannot be done
// (logged).
std::shared_ptr<const std::vector<uint8_t>> OntoOutdoorIce(const std::vector<uint8_t> &rx2);
// An ice ad decal (ice_hotspot_*) holding the GM Connected logo instead (online/client/gm-connected/gmc_ice.cpp).
std::shared_ptr<const std::vector<uint8_t>> GmcIceLogo(const std::vector<uint8_t> &rx2);
// A centre-zone ice ad decal (ice_hotspot_0_*) holding a partner logo instead (shared/frontend/ice_partners.cpp):
// the Zamboni.gg icon or RinkSide's emblem over its name.
enum class IcePartner { kNone, kZamboni, kRinkSide };
std::shared_ptr<const std::vector<uint8_t>> IcePartnerLogo(const std::vector<uint8_t> &rx2, IcePartner partner);
bool NativeMenuThemeEnabled();
// Only the Threes card movies resolve to cropped roster art.
std::shared_ptr<const std::vector<uint8_t>> ThreesPortrait(std::string_view path,
                                                          const std::filesystem::path &host);
std::shared_ptr<const std::vector<uint8_t>> QuickSettings(std::string_view path,
                                                         const std::filesystem::path &host);
std::shared_ptr<const std::vector<uint8_t>> MenuLogo(std::string_view path,
                                                    const std::filesystem::path &host);
// Native menu artwork for Xbox face buttons or PlayStation controls. Sony uses
// RinkSide's artwork for face buttons, Start, Back and Guide,
// shoulders, triggers and sticks relettered (L1, R2, L, ...). nullptr for an icon that stays (the
// D-pad, the controller pictures) or cannot be redrawn (logged). Used by shared/input/ps_buttons.cpp.
std::shared_ptr<const std::vector<uint8_t>> ControllerButton(const std::vector<uint8_t> &big,
                                                            std::string_view stem, bool sony);
}
