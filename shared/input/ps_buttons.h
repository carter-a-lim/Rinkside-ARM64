#pragma once
// Controller icons: Xbox artwork by default, Sony artwork for PlayStation pads, and the
// Xbox artwork with A/B and X/Y swapped for Switch pads (the pad's own labels: bottom B,
// right A, left Y, top X). NHL_BUTTON_ICONS=playstation / xbox / switch forces one set.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace nhl::ps_buttons {

// The icon set the menus draw their button prompts with.
enum class Icons { Xbox, PlayStation, Switch };

// The icon set in use: NHL_BUTTON_ICONS when set, else PlayStation for a Sony pad
// (a Sony HID game controller), else Xbox.
Icons ActiveIcons();

// The proxy-art icon stem the set draws a button prompt with: the icon itself, except on
// the Switch set the face buttons are swapped (a<->b, x<->y) to show the pad's own labels.
std::string_view ArtStem(Icons icons, std::string_view stem);

// A PlayStation controller (DualShock 3/4, DualSense) is connected (a Sony HID game controller).
bool PlayStationPad();

// The Switch icon set is in use (NHL_BUTTON_ICONS=switch): the face-button prompts show
// the Switch label of the physical button (bottom B, right A, left Y, top X).
bool SwitchPad();

// The bytes to serve for the game file at `path` (the loose tree's path, backslashes) whose
// copy on disk is `host`, or nullptr to serve it as it is.
std::shared_ptr<const std::vector<uint8_t>> Serve(std::string_view path, const std::filesystem::path &host);

}  // namespace nhl::ps_buttons
