// In-game text chat box (online/client/social/chat.h), drawn with the SDK ImGui drawer.
//
// The configured open key (Enter by default) opens the text box in the lower-left corner.
// Enter sends and Esc cancels. The game ignores the controller while the box is open.
// Up (Down: back) cycles the letter before the cursor through its accents
// (e, e acute, e grave, e circumflex, e umlaut); accented letters a keyboard
// types itself work too (online/client/social/chat_filter.h lists what chat accepts).
// In an online session the box has a GAME and a GLOBAL tab (Tab or a click
// switches; a tab shows how many lines came while it wasn't showing). Recent
// lines of both rooms pop up above it, see-through, and hide themselves a few
// seconds after arriving (an empty box closes itself too), so they stay out of
// the way of play. F6 or the box's HIDE button stops the pop-ups (saved as
// chat_hidden); the box still opens and shows both rooms.
// Styled after the game's menus: navy panels, an orange accent, white input
// bar, condensed type (Windows' Bahnschrift).
#pragma once

#include <cstdint>
#include <string>

#include <rex/ui/imgui_dialog.h>
#include "online/client/social/chat.h"

struct ImFont;
struct ImFontAtlas;

namespace nhl::ui {

// The chat font (Bahnschrift at 26 px), or null before AddFont / if missing.
ImFont* ChatFont();

// The chat box's theme (nhl::ChatTheme) and size in percent, from the F1 menu's
// Chat settings (saved there; the chat reads them once at start).
void SetChatLook(int theme, int scale_percent);
// How solid the box's and the pop-ups' glass is, percent.
void SetChatOpacity(int percent);
// New messages popping up at the bottom left while the box is closed (F6 toggles them
// too; saved). The open box shows the messages either way.
bool ChatPopupsShown();
void ShowChatPopups(bool shown);

class NhlChatDialog : public rex::ui::ImGuiDialog {
 public:
  explicit NhlChatDialog(rex::ui::ImGuiDrawer* drawer);
  ~NhlChatDialog();

  // From the app's OnConfigureFonts: adds the chat font to the atlas.
  static void AddFont(ImFontAtlas* atlas);

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  void DrawMessages(ImGuiIO& io, float scale, float x, float bottom, float width);
  void DrawHeader(float scale, float x, float top, float width, float height, float size);
  void DrawInput(ImGuiIO& io, float scale, float x, float bottom, float width);
  void DrawVoice(ImGuiIO& io);  // who is talking (voice chat)

  bool open_ = false;
  bool focus_pending_ = false;
  int closed_frame_ = -1;  // the frame the box closed (its Enter must not reopen it)
  double last_typed_ = 0;  // ImGui time of the last keystroke (idle close)
  char buffer_[128] = {};
  std::vector<nhl::chat::Message> messages_;
  uint64_t messages_revision_ = UINT64_MAX;
  size_t messages_limit_ = 0;
  nhl::chat::Room messages_room_ = nhl::chat::Room::kNone;
  uint64_t seen_[3] = {};  // per room: its Count() when last shown in the open box
  bool game_was_open_ = false;
};

}  // namespace nhl::ui
