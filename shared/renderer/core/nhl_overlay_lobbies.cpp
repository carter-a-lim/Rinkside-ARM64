// The F1 menu's Lobbies page: every game going on or being set up (the launcher's Lobbies list,
// GET /api/lobbies), with Join where this player may join it now, or why not. A match in progress
// is joined at a free position from the next faceoff (documentation/online/mid-match-join.md), and
// can be watched (Spectate) whatever its mode, full or not.
#include "shared/renderer/core/nhl_overlay.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <string>

#include "online/client/profile/account.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui {
namespace {

// Blaze's position names and how the list shows them.
struct SeatName {
  const char* id;
  const char* label;
};
constexpr SeatName kSeatNames[] = {
    {"H:C", "Home C"},  {"H:LW", "Home LW"}, {"H:RW", "Home RW"}, {"H:LD", "Home LD"}, {"H:RD", "Home RD"}, {"H:G", "Home G"},
    {"A:C", "Away C"},  {"A:LW", "Away LW"}, {"A:RW", "Away RW"}, {"A:LD", "Away LD"}, {"A:RD", "Away RD"}, {"A:G", "Away G"},
};

const char* SeatLabel(const std::string& id) {
  for (const SeatName& s : kSeatNames)
    if (id == s.id) return s.label;
  return id.c_str();
}

bool SameName(const std::string& a, const std::string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

// What the player chose per game while the page is open: the position ("" any) and the password
// typed. The position by name: the open ones change under the list.
struct Choice {
  std::string seat;
  char password[64] = {};
};
std::map<std::string, Choice> g_choices;

const char* AccessText(const std::string& access) {
  if (access == "password") return "Password";
  if (access == "friends") return "Friends only";
  return "Public";
}

void DrawGame(const nhl::account::LiveGame& g, const std::string& me) {
  const rinkside::Palette& pal = rinkside::P();
  ImGui::PushID(g.id.c_str());
  rinkside::Rule(0.6f);
  ImGui::Dummy(ImVec2(0, rinkside::Px(4)));
  rinkside::Chip(g.mode.empty() ? "Game" : g.mode.c_str(), pal.ink2);
  ImGui::SameLine();
  rinkside::Chip(AccessText(g.access), g.access == "public" ? pal.good : pal.warn);
  ImGui::SameLine();
  std::string state;
  if (g.playing) {
    state = g.board.empty() ? "Playing" : "Playing: " + g.board;
    if (g.board.empty() && g.minutes > 0) state += ", " + std::to_string(g.minutes) + " min";
  } else {
    state = "Setting up";
  }
  state += "  (" + std::to_string(g.players.size()) + (g.capacity > 0 ? "/" + std::to_string(g.capacity) : "") + ")";
  if (g.watchers > 0) state += "  " + std::to_string(g.watchers) + " watching";
  ImGui::TextUnformatted(state.c_str());

  std::string who;
  for (size_t i = 0; i < g.players.size() && i < 12; ++i) who += (i ? ", " : "") + g.players[i];
  if (!who.empty()) rinkside::Note(who.c_str());

  const bool mine = std::any_of(g.players.begin(), g.players.end(), [&](const std::string& p) { return SameName(p, me); });
  if (mine) {
    rinkside::Note("You're in this game.");
  } else {
    if (!g.joinable) {
      ImGui::PushStyleColor(ImGuiCol_Text, pal.ink3);
      ImGui::TextWrapped("%s: %s", g.watchable ? "Spectate only" : "Can't join", g.why.empty() ? "not open right now" : g.why.c_str());
      ImGui::PopStyleColor();
    }
    Choice& c = g_choices[g.id];
    const bool offered = g.joinable || g.watchable;
    if (g.joinable && g.in_progress) {
      // "Any position" first, then the open ones; the chooser opens in the match for "Any".
      std::vector<const char*> items{"Any position"};
      for (const std::string& s : g.open) items.push_back(SeatLabel(s));
      const auto at = std::find(g.open.begin(), g.open.end(), c.seat);
      int seat = at == g.open.end() ? 0 : int(at - g.open.begin()) + 1;  // taken meanwhile: any
      ImGui::SetNextItemWidth(rinkside::Px(190));
      rinkside::Combo("##seat", &seat, items.data(), int(items.size()));
      c.seat = seat > 0 ? g.open[size_t(seat - 1)] : "";
      ImGui::SameLine();
    }
    if (offered && g.access == "password") {
      ImGui::SetNextItemWidth(rinkside::Px(190));
      ImGui::InputTextWithHint("##password", "Lobby password", c.password, sizeof(c.password), ImGuiInputTextFlags_Password);
      ImGui::SameLine();
    }
    const bool ready = g.access != "password" || c.password[0];
    const char* label = g.in_progress ? "Join match" : "Join lobby";
    const ImVec2 size(0, ImGui::GetFrameHeight());
    if (g.joinable && rinkside::Button(label, rinkside::Kind::Solid, size, ready)) {
      nhl::account::JoinLiveGame(g.id, g.in_progress ? c.seat : "", c.password);
    }
    if (g.watchable) {
      if (g.joinable) ImGui::SameLine();
      if (rinkside::Button("Spectate", rinkside::Kind::Line, size, ready)) nhl::account::WatchLiveGame(g.id, c.password);
    }
  }
  ImGui::Dummy(ImVec2(0, rinkside::Px(6)));
  ImGui::PopID();
}

}  // namespace

void NhlEnhancementsDialog::DrawLobbiesTab() {
  const rinkside::Palette& pal = rinkside::P();
  rinkside::Section("Games now");
  if (!nhl::account::Available()) {
    ImGui::TextWrapped("Sign in to the RinkSide launcher and start the game from it to see the games "
                       "going on here.");
    return;
  }
  if (ImGui::GetTime() - lobbies_polled_at_ > 2.0) {
    nhl::account::RefreshLiveGames();
    lobbies_polled_at_ = ImGui::GetTime();
  }
  rinkside::Note("Join a lobby being set up, or take a free position in a Team Play match being played: you "
                 "play from its next faceoff. Or spectate a match: where a position is free, you can drop in "
                 "while you watch. A private game needs its lobby's password; a friends' game "
                 "needs a friend in it.");
  if (const std::string status = nhl::account::JoinStatus(); !status.empty()) {
    ImGui::Dummy(ImVec2(0, rinkside::Px(4)));
    ImGui::TextColored(pal.ink2, "%s", status.c_str());
  }
  ImGui::Dummy(ImVec2(0, rinkside::Px(6)));
  const nhl::account::LiveGames live = nhl::account::GetLiveGames();
  if (!live.loaded) {
    rinkside::Note("Loading...");
    return;
  }
  if (live.games.empty()) {
    rinkside::Note("No games right now.");
    return;
  }
  const std::string me = nhl::account::Username();
  for (const auto& g : live.games) DrawGame(g, me);
}

}  // namespace nhl::ui
