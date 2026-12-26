// Players' pictures beside their gamertags on every menu screen (lobbies, team
// select, friends, results): wherever the game's menus draw a label that is
// exactly an online RinkSide player's name (or "name [ELO: ...]"), the label is
// moved right by about its height and the overlay (shared/renderer/core/
// nhl_lobby_pictures.cpp) draws their Discord picture, or their first letter, in
// the gap. A verified player (the match server's "verified", granted by hand like a
// role) also gets a badge between the picture and the name, on the menus only: not
// while a match is on (pause menus included), and never on the on-ice gamertags.
// A leaderboard leader's name (the first three of a board: /api/online's "leaders") is
// drawn in their colour with a halo of it, online or not.
//
// The menus lay a text field out once (sub_825AF500, which this file hooks to learn
// each layout's text and size) and draw the layout every frame (sub_825AF628, with
// the field's screen transform in the draw state). Labels are in the menus'
// 1280x720 space.
//
// Who is a player: the match server's /api/online (online/client/profile/account.h), polled every
// 10 s while signed in, narrowed to the names this game has received from the Blaze
// server in the last half hour (sign-in, lobby rooms, sessions, friends; its
// connection isn't encrypted): a menu label or a roster's player that happens to
// share an online player's name gets no picture. Pictures are downloaded from
// Discord's image server only, on this file's own thread, and kept in memory.
//
// A name that's see-through (its colour transform), off the screen, or under a
// label drawn after it in the same frame (a panel's own text over it) gets no
// picture. Right-aligned names get theirs after the name.
//
//   NHL_LOBBY_PICTURES=0        off
//   NHL_LOBBY_PICTURES_LOG=1    log each name's box, draw state and the covered check
//   NHL_LOBBY_PICTURES_TEST=[*][#rrggbb ]<label>[=<picture url>][,...]
//                               offline test: treat these menu labels as players
//                               (* = verified, #rrggbb = a leader's name in this colour)
//                               (e.g. COMMUNITY=https://cdn.discordapp.com/embed/avatars/1.png)
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nhl::lobby_pictures {

// The last complete menu frame, in guest coordinates. Collected only while
// the full-screen front end is enabled. Empty when the menus stop drawing.
struct MenuField {
  std::string text;
  float x, y, scale, alpha;
  // The field's box in the menus' 1280x720 space, for direct touch (iOS).
  float bx = 0, by = 0, bw = 0, bh = 0;
};
void CaptureMenu(bool enabled);
std::vector<MenuField> MenuFrame();

// A picture decoded to straight RGBA, kPicturePixels square.
constexpr int kPicturePixels = 64;
struct Picture {
  std::string url;
  std::vector<uint8_t> rgba;
};

// A player's label drawn in the last moment, in the menus' 1280x720 space.
struct Label {
  std::string name;
  float x = 0, y = 0;  // where the picture goes: its left edge and vertical centre
  float size = 0;      // its diameter
  float alpha = 1;     // the label's own opacity (menus fade in and out)
  std::shared_ptr<const Picture> picture;  // null: no picture (or not loaded yet), draw the letter
  bool verified = false;  // draw the verified badge: left edge badge_x, diameter badge_size, centre y
  float badge_x = 0, badge_size = 0;
};

// The labels drawn within the last few frames (the overlay's copy).
std::vector<Label> Current();

// The online player cards (the Team Play lobby's own card and the selected player's,
// fe/ion/online/components/playermodulecomponent.big): the overlay draws the card's player's
// equipped card background over the whole card (EA's avatar placeholder and the stats panel),
// then the card's text again on top of it. A card is known by its gamertag field (a 20-point
// field whose box runs -2..237.9 x -2..25.7); the card and its other fields are at fixed offsets
// from it (kCardRect, kCardFields in the .cpp). Drawn within the last few frames, not covered by
// a label drawn after it (a popup's text).
struct CardText {
  std::string text;
  float x0 = 0, x1 = 0;  // the field's box, left to right (gutters off)
  float y = 0;           // the top of its line
  float size = 0;        // font size
  int align = 0;         // 0 left, 1 right, 2 centre
  enum Role { kName, kLabel, kValue } role = kValue;
};
struct Card {
  std::string gamertag;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // the card, in the menus' 1280x720 space
  float picture_x0 = 0;  // its picture square's left edge (Player Stats: the header's right end)
  float picture_x1 = 0;                   // the picture square's right edge (the square: x0..picture_x1, y0..y1)
  float alpha = 1;
  std::vector<CardText> texts;  // the gamertag (moved for its picture, as drawn) and the stats
};
std::vector<Card> Cards();

// A picture by its address (a Discord picture from the match server) once it's
// downloaded; null until then (asking starts the download) or if it won't load.
std::shared_ptr<const Picture> PictureFor(const std::string& url);

// An online player's picture by username (/api/online), as PictureFor; null for
// someone not online, without a picture, or not downloaded yet. For the chat.
std::shared_ptr<const Picture> PictureForName(const std::string& name);

// A leaderboard leader's name colour (0xRRGGBB) on dark grounds; nothing for anyone else.
std::optional<uint32_t> LeaderColor(const std::string& name);

// Bytes the game received on a socket (online/client/network/live_imports.cpp): online players'
// names in them (as Blaze writes a string: the name, then a zero byte) mark them as
// seen by this game.
void SawNetworkData(const uint8_t* data, size_t size);

}  // namespace nhl::lobby_pictures
