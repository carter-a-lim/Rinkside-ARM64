#include "online/client/ui/nhl_chat_overlay.h"
#include "online/client/profile/account.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>

#include <atomic>
#include <mutex>

#include <rex/logging.h>
#include <rex/ui/keybinds.h>

#include "shared/renderer/core/nhl_input_gate.h"
#include "shared/renderer/core/nhl_keyboard.h"
#include "online/client/ui/nhl_lobby_pictures.h"
#include "online/client/lobby/lobby_pictures.h"
#include "shared/renderer/core/nhl_settings.h"
#include "shared/renderer/core/rinkside_style.h"
#include "online/client/social/chat.h"
#include "online/client/network/online.h"
#include "online/client/social/chat_filter.h"
#include "online/client/profile/name_tags.h"
#include "online/client/spectating/spectate_ui.h"
#include "online/client/ui/nhl_join_chooser.h"
#include "online/client/ui/nhl_spectator_menu.h"
#include "online/client/social/voice.h"
#include "online/client/match/forfeit.h"
#include "online/client/match/vote_kick.h"
#include "online/client/match/waiting_players.h"

namespace nhl::ui {
namespace {

ImFont* g_font = nullptr;
constexpr float kFontPixels = 26.0f;  // at 1080p; scaled with the screen height

constexpr float kCardPad = 18.0f, kInputHeight = 50.0f, kHeaderHeight = 52.0f;  // at 1080p
constexpr float kFace = 38.0f, kPopFace = 34.0f;  // picture sizes: in the box, in a pop-up
constexpr int kShownClosed = 5;   // lines shown while the box is closed
constexpr int kShownOpen = 8;     // and while typing
// Rocket League-style: lines hide themselves soon after arriving, and an
// empty box closes itself when the player stops typing.
constexpr float kHoldSeconds = 5.0f, kFadeSeconds = 1.5f, kIdleCloseSeconds = 8.0f;

// RinkSide's look over the game: see-through glass in the website's palette (dark by
// default, it reads on ice and menus alike; light, or the F1 menu's theme, in its
// Chat settings), Archivo, round pictures, pill controls.
std::atomic<int> g_theme{nhl::kChatDark};
std::atomic<int> g_size{100};  // percent
std::atomic<int> g_opacity{30};  // percent: the glass's fill
float Setting() { return float(g_opacity.load(std::memory_order_relaxed)) / 100.0f; }
bool Dark() {
  const int t = g_theme.load(std::memory_order_relaxed);
  return t == nhl::kChatLikeMenu ? rinkside::P().dark : t != nhl::kChatLight;
}
const rinkside::Palette& Pal() { return Dark() ? rinkside::DarkPalette() : rinkside::LightPalette(); }
// The glass's fill: the setting on dark glass; light glass, with dark text on it, can't
// go faint over the game (the text would sit on whatever is behind), so it maps onto 60..100%.
float Opacity() { return Dark() ? Setting() : 0.6f + 0.4f * Setting(); }
ImU32 Col(const ImVec4& c, float alpha = 1.0f) {
  return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alpha));
}
// The glass (#0e0e0d dark, #fbfbf9 light), its hairline edge and the raised fills in
// it (the ink at a few percent).
ImU32 Glass(float alpha) {
  return Dark() ? IM_COL32(14, 14, 13, int(255 * alpha)) : IM_COL32(251, 251, 249, int(255 * std::min(1.0f, alpha * 1.1f)));
}
ImU32 Hair(float alpha = 1.0f) {
  return Dark() ? IM_COL32(242, 242, 238, int(20 * alpha)) : IM_COL32(17, 17, 17, int(30 * alpha));
}
ImU32 Lift(float alpha = 1.0f) {
  return Dark() ? IM_COL32(242, 242, 238, int(18 * alpha)) : IM_COL32(17, 17, 17, int(15 * alpha));
}
ImFont* Regular() {
  const auto& f = rinkside::GetFonts();
  return f.regular ? f.regular : g_font ? g_font : ImGui::GetFont();
}
ImFont* Semibold() {
  const auto& f = rinkside::GetFonts();
  return f.semibold ? f.semibold : Regular();
}
ImFont* Bold() {
  const auto& f = rinkside::GetFonts();
  return f.bold ? f.bold : Semibold();
}
// A glass card: see-through near-black, a hairline edge and a soft shadow under it.
void Card(ImDrawList* draw, ImVec2 min, ImVec2 max, float radius, float alpha, float scale, float fill) {
  const float shade = alpha * std::min(1.0f, fill / 0.6f);  // faint glass, faint shadow
  for (int i = 1; i <= 4; ++i) {
    const float g = float(i) * 3.0f * scale;
    draw->AddRectFilled(ImVec2(min.x - g * 0.3f, min.y + g * 0.4f), ImVec2(max.x + g * 0.3f, max.y + g * 1.2f),
                        IM_COL32(0, 0, 0, int(shade * (Dark() ? 26 : 14) / i)), radius + g);
  }
  draw->AddRectFilled(min, max, Glass(fill * alpha), radius);
  draw->AddRect(min, max, Hair(alpha), radius, 0, std::max(1.0f, scale));
}

// Text that reads over faint glass: under it, a soft shadow in the glass's colour
// (dark glass, dark shadow; light glass, a light one), stronger the fainter the glass.
void Text(ImDrawList* draw, ImFont* font, float size, ImVec2 at, ImU32 color, const char* text,
          const char* end = nullptr, float wrap = 0.0f) {
  const float faint = std::clamp((0.7f - Opacity()) / 0.6f, 0.0f, 1.0f);
  if (faint > 0) {
    const float a = float((color >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f * faint;
    const ImU32 shadow = Dark() ? IM_COL32(0, 0, 0, int(150 * a)) : IM_COL32(255, 255, 255, int(170 * a));
    const ImU32 glow = Dark() ? IM_COL32(0, 0, 0, int(70 * a)) : IM_COL32(255, 255, 255, int(90 * a));
    const float o = std::max(1.0f, size * 0.06f);
    for (const ImVec2 d : {ImVec2(-o, 0), ImVec2(o, 0), ImVec2(0, -o), ImVec2(0, o)})
      draw->AddText(font, size, ImVec2(at.x + d.x, at.y + d.y), glow, text, end, wrap);
    draw->AddText(font, size, ImVec2(at.x + o * 0.6f, at.y + o), shadow, text, end, wrap);
  }
  draw->AddText(font, size, at, color, text, end, wrap);
}

// Pop-ups hidden (F6 / the box's HIDE button), remembered across restarts.
std::atomic<bool> g_hidden{false};

void SetHidden(bool hidden) {
  g_hidden.store(hidden, std::memory_order_relaxed);
  nhl::SaveSetting("chat_hidden", hidden ? "1" : "0");
  REXLOG_INFO("[chat] pop-ups {}", hidden ? "hidden" : "shown");
}

ImU32 NameColor(const std::string& name, float alpha) {
  // A leaderboard leader's colour is bright: for the dark glass only.
  if (const auto leader = Dark() ? nhl::lobby_pictures::LeaderColor(name) : std::nullopt)
    return Col(rinkside::Rgb(*leader), alpha);
  // The player's gamertag colour (rank / role, online/client/profile/name_tags.h) when known: made for
  // dark grounds, so pulled towards the ink on light glass to stay readable.
  if (auto style = nhl::name_tags::ForGamertag(name); style && style->color != 0xFFFFFF) {
    const ImVec4 tag = rinkside::Rgb(style->color);
    return Col(Dark() ? tag : rinkside::Mix(tag, Pal().ink, 0.45f), alpha);
  }
  return Col(Pal().ink, alpha);
}

// A player's name in its colour; a leaderboard leader's with a halo.
void NameText(ImDrawList* draw, ImFont* font, float size, ImVec2 at, const std::string& name, float alpha) {
  if (const auto leader = nhl::lobby_pictures::LeaderColor(name)) DrawNameHalo(draw, font, size, at, *leader, alpha, name.c_str());
  Text(draw, font, size, at, NameColor(name, alpha), name.c_str());
}

// The accent key: Up (Down: the other way) turns the letter before the cursor into
// its next accented form, e, e acute, e grave, e circumflex, e umlaut, e (online/client/social/chat_filter.h NextAccent),
// for keyboards without accents. Text is UTF-8; the forms are all two-byte Latin-1.
int AccentKey(ImGuiInputTextCallbackData* d) {
  if (d->EventFlag != ImGuiInputTextFlags_CallbackHistory || d->HasSelection() || d->CursorPos <= 0) return 0;
  const int end = d->CursorPos;
  int start = end - 1;
  while (start > 0 && (static_cast<unsigned char>(d->Buf[start]) & 0xC0) == 0x80) --start;
  const auto* b = reinterpret_cast<const unsigned char*>(d->Buf + start);
  char32_t c = 0;
  if (end - start == 1 && b[0] < 0x80) c = b[0];
  else if (end - start == 2 && (b[0] & 0xE0) == 0xC0) c = char32_t(((b[0] & 0x1F) << 6) | (b[1] & 0x3F));
  const char32_t next = c ? nhl::chat::NextAccent(c, d->EventKey == ImGuiKey_DownArrow) : 0;
  if (!next) return 0;
  char out[2];
  int size = 1;
  if (next < 0x80) out[0] = char(next);
  else out[0] = char(0xC0 | (next >> 6)), out[1] = char(0x80 | (next & 0x3F)), size = 2;
  if (d->BufTextLen - (end - start) + size > d->BufSize - 1) return 0;  // the line is full
  d->DeleteChars(start, end - start);
  d->InsertChars(start, out, out + size);
  return 0;
}

}  // namespace

ImFont* ChatFont() { return g_font; }

bool ChatPopupsShown() { return !g_hidden.load(std::memory_order_relaxed); }
void ShowChatPopups(bool shown) {
  if (shown == ChatPopupsShown()) return;
  SetHidden(!shown);
}

void SetChatOpacity(int percent) { g_opacity.store(std::clamp(percent, 10, 100), std::memory_order_relaxed); }

void SetChatLook(int theme, int scale_percent) {
  g_theme.store(theme, std::memory_order_relaxed);
  g_size.store(std::clamp(scale_percent, 60, 160), std::memory_order_relaxed);
}

NhlChatDialog::NhlChatDialog(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {
  static std::once_flag bound;
  std::call_once(bound, [] {
    g_hidden.store(nhl::LoadBool("chat_hidden", false), std::memory_order_relaxed);
    SetChatLook(nhl::LoadChatTheme(), nhl::LoadChatScale());
    SetChatOpacity(nhl::LoadChatOpacity());
    rex::ui::RegisterBind("bind_nhl_chat_hide", "F6", "Hide / show chat messages",
                          [] { SetHidden(!g_hidden.load(std::memory_order_relaxed)); });
    rex::ui::RegisterBind("bind_nhl_voice_mic", "F7", "Mute / unmute the microphone (voice chat)",
                          [] { nhl::voice::SetMicMuted(!nhl::voice::MicMuted()); });
    // A forfeit vote (online/client/match/forfeit.h) takes the keys first, then a vote kick.
    rex::ui::RegisterBind("bind_nhl_vote_yes", "F8", "Vote yes on a forfeit or a vote kick (team games)", [] {
      if (!nhl::forfeit::Vote(true)) nhl::vote_kick::Vote(true);
    });
    rex::ui::RegisterBind("bind_nhl_vote_no", "F9", "Vote no on a forfeit or a vote kick (team games)", [] {
      if (!nhl::forfeit::Vote(false)) nhl::vote_kick::Vote(false);
    });
  });
}

NhlChatDialog::~NhlChatDialog() { nhl::g_chat_typing.store(false, std::memory_order_relaxed); }

void NhlChatDialog::AddFont(ImFontAtlas* atlas) {
  // Bahnschrift (Windows 10+) is a condensed DIN-style sans close to the game's
  // menu type; Segoe UI Semibold, then ImGui's own font, if it's missing.
  for (const char* path : {"C:\\Windows\\Fonts\\bahnschrift.ttf", "C:\\Windows\\Fonts\\seguisb.ttf",
                           "C:\\Windows\\Fonts\\segoeui.ttf"}) {
    if (!std::filesystem::exists(path)) continue;
    ImFontConfig config;
    config.OversampleH = 2;
    config.OversampleV = 2;
    g_font = atlas->AddFontFromFileTTF(path, kFontPixels, &config, atlas->GetGlyphRangesDefault());
    if (g_font) {
      REXLOG_INFO("[chat] font {}", path);
      return;
    }
  }
}

// Top-right corner (menus and play): a newer RinkSide is out (online services only take
// the newest), or the servers restart soon. A card with a red dot, as the website flags
// news. It shows for kNoticeSeconds, then fades out; it comes back when its text changes
// (a newer release, the restart countdown's next minute). Players found the card, which
// stayed up over menus and play, too heavy: it is see-through glass now, not near-black.
constexpr double kNoticeSeconds = 15.0;
constexpr float kNoticeFill = 0.55f;

// One corner card at `top` (its title, then the body, a dot in `dot_color` before the title);
// returns its height.
float CornerCard(ImGuiIO& io, float top, const std::string& heading, const std::string& body, float alpha,
                 const ImVec4& dot_color) {
  const rinkside::Palette& p = Pal();
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  const float title_size = 21.0f * scale, body_size = 18.0f * scale;
  const float pad = 18.0f * scale, margin = 24.0f * scale, dot = 10.0f * scale;
  const float wrap = std::min(520.0f * scale, io.DisplaySize.x * 0.42f);
  const char* title = heading.c_str();
  const ImVec2 t = Bold()->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title);
  const ImVec2 b = body.empty() ? ImVec2(0, 0) : Regular()->CalcTextSizeA(body_size, FLT_MAX, wrap, body.c_str());
  const float text_x = pad + dot + 10.0f * scale;
  const float w = text_x + std::max(t.x, b.x) + pad;
  const float h = pad + t.y + (body.empty() ? 0.0f : 6.0f * scale + b.y) + pad;
  const float y = top < 0 ? margin : top;
  const ImVec2 min(io.DisplaySize.x - margin - w, y), max(io.DisplaySize.x - margin, y + h);
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  Card(draw, min, max, 18.0f * scale, alpha, scale, kNoticeFill);
  draw->AddCircleFilled(ImVec2(min.x + pad + dot / 2, min.y + pad + t.y / 2), dot / 2, Col(dot_color, alpha), 20);
  // Text() shadows the text by the chat's own glass setting; this card's glass is fixed.
  const ImU32 shadow = Dark() ? IM_COL32(0, 0, 0, int(140 * alpha)) : IM_COL32(255, 255, 255, int(160 * alpha));
  const float o = std::max(1.0f, scale);
  const ImVec2 at_title(min.x + text_x, min.y + pad), at_body(min.x + text_x, min.y + pad + t.y + 6.0f * scale);
  draw->AddText(Bold(), title_size, ImVec2(at_title.x + o, at_title.y + o), shadow, title);
  draw->AddText(Bold(), title_size, at_title, Col(p.ink, alpha), title);
  if (!body.empty()) {
    draw->AddText(Regular(), body_size, ImVec2(at_body.x + o, at_body.y + o), shadow, body.c_str(), nullptr, wrap);
    draw->AddText(Regular(), body_size, at_body, Col(p.ink2, alpha), body.c_str(), nullptr, wrap);
  }
  return h;
}

// Returns the bottom of the card (the next card's top), or -1 when nothing is shown.
float DrawUpdateNotice(ImGuiIO& io) {
  std::string heading;
  const std::string notice = nhl::chat::UpdateNotice(&heading);
  static std::string shown;  // the text on screen since `shown_at` (render thread only)
  static double shown_at = 0.0;
  if (notice.empty()) {
    shown.clear();
    return -1.0f;
  }
  const double now = ImGui::GetTime();
  if (notice != shown) {
    shown = notice;
    shown_at = now;
  }
  // In a match the scorebug shows it in its own drop-down message: the card is only the
  // fallback (menus, the shootout scorebug), and stays away for this text.
  if (nhl::spectate_ui::HudShowsNotices()) shown_at = -1e9;
  const double age = now - shown_at;
  if (age >= kNoticeSeconds + kFadeSeconds) return -1.0f;
  const float alpha = age > kNoticeSeconds ? float(1.0 - (age - kNoticeSeconds) / kFadeSeconds) : 1.0f;
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  const float top = 24.0f * scale;
  return top + CornerCard(io, top, heading, notice, alpha, Pal().red) + 10.0f * scale;
}

// Match news (nhl::chat::PostMatchNotice: a player joined the match in progress), under the
// update notice: each for kMatchNoticeSeconds, then it fades.
constexpr double kMatchNoticeSeconds = 6.0;

void DrawMatchNotices(ImGuiIO& io, float top) {
  static std::map<uint32_t, double> first_seen;  // render thread only
  const double now = ImGui::GetTime();
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  if (top < 0) top = 24.0f * scale;
  for (const auto& n : nhl::chat::MatchNotices()) {
    auto [it, fresh] = first_seen.try_emplace(n.id, now);
    const double age = now - it->second;
    if (age >= kMatchNoticeSeconds + kFadeSeconds) continue;
    const float alpha = age > kMatchNoticeSeconds ? float(1.0 - (age - kMatchNoticeSeconds) / kFadeSeconds) : 1.0f;
    top += CornerCard(io, top, n.title, n.body, alpha, Pal().good) + 10.0f * scale;
  }
}

// Vote kick (online/client/match/vote_kick.h): a panel at the left edge, as shooters show a kick vote. The
// target's teammates see it, the target too (who has no ballot); the other team doesn't: header with the seconds left and a
// draining time bar, "Kick <name>?", who called it, then the F8 YES / F9 NO rows with the yes
// tally against what it needs. After the vote the same panel shows VOTE PASSED / VOTE FAILED for
// 6 s (20 s for the player voted out), then fades. Fixed dark colours, whatever the chat theme.
static void DrawVoteKick(ImGuiIO& io) {
  const nhl::vote_kick::State vk = nhl::vote_kick::Get();
  float alpha = 1.0f;
  if (!vk.active) {
    if (vk.notice.empty()) return;
    const double show = vk.notice_is_me ? 20.0 : 6.0;
    if (vk.notice_age >= show + kFadeSeconds) return;
    if (vk.notice_age > show) alpha = float(1.0 - (vk.notice_age - show) / kFadeSeconds);
  }
  auto rgba = [alpha](int r, int g, int b, int a) { return IM_COL32(r, g, b, int(a * alpha)); };
  const ImU32 panel = rgba(14, 16, 20, 215), head = rgba(28, 31, 38, 235), line = rgba(255, 255, 255, 28);
  const ImU32 white = rgba(240, 240, 236, 255), grey = rgba(160, 164, 170, 255), faint = rgba(110, 114, 120, 255);
  const ImU32 green = rgba(76, 175, 80, 255), red = rgba(214, 48, 49, 255), amber = rgba(240, 180, 40, 255);
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  const float w = 340.0f * scale, pad = 14.0f * scale, accent = 4.0f * scale, round = 6.0f * scale;
  const float head_h = 34.0f * scale, row_h = 30.0f * scale;
  const float big = 21.0f * scale, mid = 17.0f * scale, fine = 15.0f * scale;
  const float x = 16.0f * scale, top = io.DisplaySize.y * 0.36f;
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  auto text = [&](ImFont* f, float size, ImVec2 at, ImU32 c, const char* s) {
    draw->AddText(f, size, ImVec2(at.x + 1, at.y + 1), rgba(0, 0, 0, 160), s);
    draw->AddText(f, size, at, c, s);
  };
  auto right_text = [&](ImFont* f, float size, float right, float y, ImU32 c, const char* s) {
    text(f, size, ImVec2(right - f->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x, y), c, s);
  };
  // A key cap ("F8"); returns its right edge.
  auto key = [&](ImVec2 at, const char* cap, ImU32 edge) {
    const ImVec2 t = Bold()->CalcTextSizeA(fine, FLT_MAX, 0.0f, cap);
    const ImVec2 mx(at.x + t.x + 12.0f * scale, at.y + row_h - 8.0f * scale);
    draw->AddRectFilled(at, mx, rgba(255, 255, 255, 20), 4.0f * scale);
    draw->AddRect(at, mx, edge, 4.0f * scale, 0, std::max(1.0f, scale));
    text(Bold(), fine, ImVec2(at.x + 6.0f * scale, at.y + (mx.y - at.y - t.y) / 2), white, cap);
    return mx.x;
  };
  auto frame = [&](ImVec2 min, ImVec2 max, ImU32 stripe) {
    draw->AddRectFilled(min, max, panel, round);
    draw->AddRectFilled(min, ImVec2(max.x, min.y + head_h), head, round, ImDrawFlags_RoundCornersTop);
    draw->AddRectFilled(min, ImVec2(min.x + accent, max.y), stripe, round, ImDrawFlags_RoundCornersLeft);
  };

  if (!vk.active) {
    // The outcome card.
    const ImU32 c = vk.notice_passed ? green : red;
    const float wrap = w - 2 * pad - accent;
    const ImVec2 b = Regular()->CalcTextSizeA(mid, FLT_MAX, wrap, vk.notice.c_str());
    const ImVec2 min(x, top), max(x + w, top + head_h + pad + b.y + pad);
    frame(min, max, c);
    text(Bold(), big, ImVec2(min.x + accent + pad, min.y + (head_h - big) / 2), c,
         vk.notice_passed ? "VOTE PASSED" : "VOTE FAILED");
    draw->AddText(Regular(), mid, ImVec2(min.x + accent + pad, min.y + head_h + pad), white, vk.notice.c_str(),
                  nullptr, wrap);
    return;
  }

  const float h = head_h + pad + big + 4.0f * scale + fine + pad + 2 * row_h + pad + fine + pad;
  const ImVec2 min(x, top), max(x + w, top + h);
  const float left = min.x + accent + pad, right = max.x - pad;
  frame(min, max, amber);
  text(Bold(), big, ImVec2(left, min.y + (head_h - big) / 2), amber, "VOTE KICK");
  char secs[16];
  std::snprintf(secs, sizeof(secs), "%ds", vk.seconds);
  right_text(Bold(), big, right, min.y + (head_h - big) / 2, vk.seconds <= 5 ? red : white, secs);
  // Time left: a bar under the header that drains over the vote's 30 s.
  const float frac = std::clamp(vk.seconds / 30.0f, 0.0f, 1.0f);
  const float bar_top = min.y + head_h - 2.0f * scale;
  draw->AddRectFilled(ImVec2(min.x + accent, bar_top), ImVec2(max.x, min.y + head_h), line);
  draw->AddRectFilled(ImVec2(min.x + accent, bar_top),
                      ImVec2(min.x + accent + (max.x - min.x - accent) * frac, min.y + head_h), amber);

  float y = min.y + head_h + pad;
  const std::string question = vk.is_target ? "Kick you?" : "Kick " + vk.target + "?";
  text(Bold(), big, ImVec2(left, y), white, question.c_str());
  y += big + 4.0f * scale;
  const std::string called = "Called by " + vk.starter;
  text(Regular(), fine, ImVec2(left, y), grey, called.c_str());
  y += fine + pad;

  const float cell = row_h - 4.0f * scale;
  auto highlight = [&](float at, ImU32 c) {
    draw->AddRectFilled(ImVec2(left - 6.0f * scale, at), ImVec2(right + 6.0f * scale, at + cell), c, 4.0f * scale);
  };
  // YES: key, label, the tally bar and "yes / needed".
  {
    const bool chosen = vk.mine == 1;
    if (chosen) highlight(y, rgba(76, 175, 80, 40));
    const float after = vk.is_target ? left - 10.0f * scale : key(ImVec2(left, y + 2.0f * scale), "F8", chosen ? green : line);
    text(Bold(), mid, ImVec2(after + 10.0f * scale, y + (cell - mid) / 2), green, "YES");
    char tally[24];
    std::snprintf(tally, sizeof(tally), "%d / %d", vk.yes, vk.needed);
    right_text(Bold(), mid, right, y + (cell - mid) / 2, white, tally);
    const float bar_l = after + 60.0f * scale, bar_r = right - 56.0f * scale, bar_y = y + cell / 2 - 3.0f * scale;
    if (bar_r > bar_l) {
      draw->AddRectFilled(ImVec2(bar_l, bar_y), ImVec2(bar_r, bar_y + 6.0f * scale), line, 3.0f * scale);
      const float f = vk.needed > 0 ? std::clamp(float(vk.yes) / float(vk.needed), 0.0f, 1.0f) : 0.0f;
      if (f > 0)
        draw->AddRectFilled(ImVec2(bar_l, bar_y), ImVec2(bar_l + (bar_r - bar_l) * f, bar_y + 6.0f * scale), green,
                            3.0f * scale);
    }
    y += row_h;
  }
  // NO (one no ends the vote).
  {
    const bool chosen = vk.mine == 2;
    if (chosen) highlight(y, rgba(214, 48, 49, 40));
    const float after = vk.is_target ? left - 10.0f * scale : key(ImVec2(left, y + 2.0f * scale), "F9", chosen ? red : line);
    text(Bold(), mid, ImVec2(after + 10.0f * scale, y + (cell - mid) / 2), red, "NO");
    right_text(Regular(), fine, right, y + (cell - fine) / 2, faint, "one no ends it");
    y += row_h;
  }
  y += pad - 4.0f * scale;
  const char* footer = vk.is_target    ? "You can't vote on your own kick."
                       : vk.mine == 1 ? "You voted YES."
                       : vk.mine == 2 ? "You voted NO."
                                      : "Everyone else must vote yes.";
  text(Regular(), fine, ImVec2(left, y), vk.mine || vk.is_target ? white : grey, footer);
}

// Who the match is waiting for (online/client/match/waiting_players.h): the gamertags alone, small, in one line at
// the bottom right corner (no panel or heading); a name goes away when that player presses A. This
// player's own name is amber. Shadowed white text, whatever the chat theme.
static void DrawWaiting(ImGuiIO& io) {
  const nhl::waiting::State w = nhl::waiting::Get();
  if (w.kind == nhl::waiting::Kind::kNone || w.names.empty()) return;
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  const float size = 17.0f * scale, gap = 16.0f * scale;
  const ImU32 white = IM_COL32(235, 235, 230, 220), amber = IM_COL32(240, 180, 40, 235);
  float total = 0.0f;
  for (const auto& n : w.names)
    total += Bold()->CalcTextSizeA(size, FLT_MAX, 0.0f, n.gamertag.c_str()).x + (total > 0.0f ? gap : 0.0f);
  const float margin = 12.0f * scale;
  float x = io.DisplaySize.x - margin - total;  // bottom right corner
  const float y = io.DisplaySize.y - size - margin;
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  const float o = std::max(1.0f, scale);
  for (const auto& n : w.names) {
    draw->AddText(Bold(), size, ImVec2(x + o, y + o), IM_COL32(0, 0, 0, 170), n.gamertag.c_str());
    draw->AddText(Bold(), size, ImVec2(x, y), n.self ? amber : white, n.gamertag.c_str());
    x += Bold()->CalcTextSizeA(size, FLT_MAX, 0.0f, n.gamertag.c_str()).x + gap;
  }
}

// Forfeit vote (online/client/match/forfeit.h): a panel at the right edge (a vote kick has the left), seen by the
// starter's team only: header with the seconds left and a draining bar, who called it, the F8 YES /
// F9 NO rows with the yes tally. After it, the result card for every player: FORFEIT (won or lost,
// 20 s) or VOTE FAILED (6 s), or why a vote can't start (6 s), then it fades. Drawn even with chat
// hidden (F6): forfeit messages never go to chat. Fixed dark colours, whatever the chat theme.
static void DrawForfeit(ImGuiIO& io) {
  const nhl::forfeit::State ff = nhl::forfeit::Get();
  float alpha = 1.0f;
  if (!ff.active) {
    if (ff.notice.empty()) return;
    const bool passed = ff.notice_kind == nhl::forfeit::State::Notice::kPassed;
    const double show = passed ? 20.0 : 6.0;
    if (ff.notice_age >= show + kFadeSeconds) return;
    if (ff.notice_age > show) alpha = float(1.0 - (ff.notice_age - show) / kFadeSeconds);
  }
  auto rgba = [alpha](int r, int g, int b, int a) { return IM_COL32(r, g, b, int(a * alpha)); };
  const ImU32 panel = rgba(14, 16, 20, 215), head = rgba(28, 31, 38, 235), line = rgba(255, 255, 255, 28);
  const ImU32 white = rgba(240, 240, 236, 255), grey = rgba(160, 164, 170, 255), faint = rgba(110, 114, 120, 255);
  const ImU32 green = rgba(76, 175, 80, 255), red = rgba(214, 48, 49, 255), amber = rgba(240, 180, 40, 255);
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  const float w = 340.0f * scale, pad = 14.0f * scale, accent = 4.0f * scale, round = 6.0f * scale;
  const float head_h = 34.0f * scale, row_h = 30.0f * scale;
  const float big = 21.0f * scale, mid = 17.0f * scale, fine = 15.0f * scale;
  const float x = io.DisplaySize.x - 16.0f * scale - w, top = io.DisplaySize.y * 0.30f;
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  auto text = [&](ImFont* f, float size, ImVec2 at, ImU32 c, const char* s) {
    draw->AddText(f, size, ImVec2(at.x + 1, at.y + 1), rgba(0, 0, 0, 160), s);
    draw->AddText(f, size, at, c, s);
  };
  auto right_text = [&](ImFont* f, float size, float right, float y, ImU32 c, const char* s) {
    text(f, size, ImVec2(right - f->CalcTextSizeA(size, FLT_MAX, 0.0f, s).x, y), c, s);
  };
  auto key = [&](ImVec2 at, const char* cap, ImU32 edge) {
    const ImVec2 t = Bold()->CalcTextSizeA(fine, FLT_MAX, 0.0f, cap);
    const ImVec2 mx(at.x + t.x + 12.0f * scale, at.y + row_h - 8.0f * scale);
    draw->AddRectFilled(at, mx, rgba(255, 255, 255, 20), 4.0f * scale);
    draw->AddRect(at, mx, edge, 4.0f * scale, 0, std::max(1.0f, scale));
    text(Bold(), fine, ImVec2(at.x + 6.0f * scale, at.y + (mx.y - at.y - t.y) / 2), white, cap);
    return mx.x;
  };
  auto frame = [&](ImVec2 min, ImVec2 max, ImU32 stripe) {
    draw->AddRectFilled(min, max, panel, round);
    draw->AddRectFilled(min, ImVec2(max.x, min.y + head_h), head, round, ImDrawFlags_RoundCornersTop);
    draw->AddRectFilled(min, ImVec2(min.x + accent, max.y), stripe, round, ImDrawFlags_RoundCornersLeft);
  };

  if (!ff.active) {
    using N = nhl::forfeit::State::Notice;
    const ImU32 c = ff.notice_kind == N::kRefused ? amber : ff.notice_kind == N::kFailed ? red : ff.notice_won ? green : amber;
    const float wrap = w - 2 * pad - accent;
    const ImVec2 b = Regular()->CalcTextSizeA(mid, FLT_MAX, wrap, ff.notice.c_str());
    const ImVec2 min(x, top), max(x + w, top + head_h + pad + b.y + pad);
    frame(min, max, c);
    text(Bold(), big, ImVec2(min.x + accent + pad, min.y + (head_h - big) / 2), c,
         ff.notice_kind == N::kRefused ? "CAN'T FORFEIT" : ff.notice_kind == N::kFailed ? "VOTE FAILED"
         : ff.notice_won                ? "WIN BY FORFEIT"
                                        : "FORFEIT");
    draw->AddText(Regular(), mid, ImVec2(min.x + accent + pad, min.y + head_h + pad), white, ff.notice.c_str(),
                  nullptr, wrap);
    return;
  }

  const float h = head_h + pad + big + 4.0f * scale + fine + pad + 2 * row_h + pad + fine + pad;
  const ImVec2 min(x, top), max(x + w, top + h);
  const float left = min.x + accent + pad, right = max.x - pad;
  frame(min, max, amber);
  text(Bold(), big, ImVec2(left, min.y + (head_h - big) / 2), amber, "FORFEIT VOTE");
  char secs[16];
  std::snprintf(secs, sizeof(secs), "%ds", ff.seconds);
  right_text(Bold(), big, right, min.y + (head_h - big) / 2, ff.seconds <= 5 ? red : white, secs);
  const float frac = std::clamp(ff.seconds / 30.0f, 0.0f, 1.0f);
  const float bar_top = min.y + head_h - 2.0f * scale;
  draw->AddRectFilled(ImVec2(min.x + accent, bar_top), ImVec2(max.x, min.y + head_h), line);
  draw->AddRectFilled(ImVec2(min.x + accent, bar_top),
                      ImVec2(min.x + accent + (max.x - min.x - accent) * frac, min.y + head_h), amber);

  float y = min.y + head_h + pad;
  text(Bold(), big, ImVec2(left, y), white, "Forfeit the match?");
  y += big + 4.0f * scale;
  const std::string called = ff.starter + " started a forfeit";
  text(Regular(), fine, ImVec2(left, y), grey, called.c_str());
  y += fine + pad;

  const float cell = row_h - 4.0f * scale;
  auto highlight = [&](float at, ImU32 c) {
    draw->AddRectFilled(ImVec2(left - 6.0f * scale, at), ImVec2(right + 6.0f * scale, at + cell), c, 4.0f * scale);
  };
  {
    const bool chosen = ff.mine == 1;
    if (chosen) highlight(y, rgba(76, 175, 80, 40));
    const float after = key(ImVec2(left, y + 2.0f * scale), "F8", chosen ? green : line);
    text(Bold(), mid, ImVec2(after + 10.0f * scale, y + (cell - mid) / 2), green, "ACCEPT");
    char tally[24];
    std::snprintf(tally, sizeof(tally), "%d / %d", ff.yes, ff.needed);
    right_text(Bold(), mid, right, y + (cell - mid) / 2, white, tally);
    const float bar_l = after + 90.0f * scale, bar_r = right - 56.0f * scale, bar_y = y + cell / 2 - 3.0f * scale;
    if (bar_r > bar_l) {
      draw->AddRectFilled(ImVec2(bar_l, bar_y), ImVec2(bar_r, bar_y + 6.0f * scale), line, 3.0f * scale);
      const float f = ff.needed > 0 ? std::clamp(float(ff.yes) / float(ff.needed), 0.0f, 1.0f) : 0.0f;
      if (f > 0)
        draw->AddRectFilled(ImVec2(bar_l, bar_y), ImVec2(bar_l + (bar_r - bar_l) * f, bar_y + 6.0f * scale), green,
                            3.0f * scale);
    }
    y += row_h;
  }
  {
    const bool chosen = ff.mine == 2;
    if (chosen) highlight(y, rgba(214, 48, 49, 40));
    const float after = key(ImVec2(left, y + 2.0f * scale), "F9", chosen ? red : line);
    text(Bold(), mid, ImVec2(after + 10.0f * scale, y + (cell - mid) / 2), red, "DECLINE");
    right_text(Regular(), fine, right, y + (cell - fine) / 2, faint, "one no ends it");
    y += row_h;
  }
  y += pad - 4.0f * scale;
  const char* footer = ff.mine == 1 ? "You accepted." : ff.mine == 2 ? "You declined." : "Your whole team must accept.";
  text(Regular(), fine, ImVec2(left, y), ff.mine ? white : grey, footer);
}

// A microphone glyph (capsule, cradle, stem), centred on `c`, `h` tall; crossed out when muted.
static void MicGlyph(ImDrawList* draw, ImVec2 c, float h, ImU32 color, bool crossed, ImU32 cross_color) {
  const float w = h * 0.36f, lw = std::max(1.2f, h * 0.09f);
  draw->AddRectFilled(ImVec2(c.x - w / 2, c.y - h / 2), ImVec2(c.x + w / 2, c.y + h * 0.12f), color, w / 2);
  draw->PathArcTo(ImVec2(c.x, c.y - h * 0.08f), w * 0.95f, 0.0f, 3.14159f, 12);
  draw->PathStroke(color, 0, lw);
  draw->AddLine(ImVec2(c.x, c.y + h * 0.3f), ImVec2(c.x, c.y + h / 2), color, lw);
  draw->AddLine(ImVec2(c.x - w * 0.6f, c.y + h / 2), ImVec2(c.x + w * 0.6f, c.y + h / 2), color, lw);
  if (crossed) draw->AddLine(ImVec2(c.x - h * 0.42f, c.y - h * 0.42f), ImVec2(c.x + h * 0.42f, c.y + h * 0.42f),
                             cross_color, lw * 1.4f);
}

// Voice chat (online/client/social/voice.h), at the left edge above the chat: a pill for each player talking
// (their picture, name and a lit microphone), "You" while this player is on the air, and a
// crossed-out microphone while F7 has it muted.
void NhlChatDialog::DrawVoice(ImGuiIO& io) {
  const nhl::voice::Status s = nhl::voice::GetStatus();
  if (!s.enabled || !s.active) return;  // voice off or not in a game: nothing at all
  const rinkside::Palette& p = Pal();
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f) *
                      float(g_size.load(std::memory_order_relaxed)) / 100.0f;
  // Mic muted (F7): a small crossed-out microphone in the top-left corner.
  if (s.mic_muted) {
    const float d = 30.0f * scale, m = 14.0f * scale;
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    const ImVec2 c(m + d / 2, m + d / 2);
    fg->AddCircleFilled(c, d / 2, Glass(std::max(0.55f, Opacity())), 24);
    fg->AddCircle(c, d / 2, Hair(), 24, std::max(1.0f, scale));
    MicGlyph(fg, c, d * 0.52f, Col(p.ink2), true, Col(p.red));
  }
  // Who is talking: pills as the chat's pop-ups (picture, gamertag in its colour, then a
  // small microphone where a message's text would be), in the order they started; one
  // fades out kVoiceFade after the voice stops.
  constexpr double kVoiceFade = 0.35;
  struct Talk {
    double started = 0, last = 0;
  };
  static std::map<std::string, Talk> talks;  // render thread only
  const std::string me = [] {  // followed live (online/client/profile/account.h)
    std::string n = nhl::account::Username();
    return n.empty() ? std::string("You") : n;
  }();
  const double now = ImGui::GetTime();
  auto heard = [&](const std::string& name) {
    Talk& t = talks[name];
    if (now - t.last > kVoiceFade) t.started = now;
    t.last = now;
  };
  if (!s.mic_muted && s.transmitting) heard(me);
  for (const auto& m : s.members)
    if (m.talking) heard(m.name);
  struct Pill {
    const std::string* name;
    double started;
    float alpha;
  };
  std::vector<Pill> pills;
  for (auto it = talks.begin(); it != talks.end();) {
    const double quiet = now - it->second.last;
    if (quiet > kVoiceFade) {
      it = talks.erase(it);
      continue;
    }
    const double fade = quiet <= 0.05 ? 0.0 : (quiet - 0.05) / (kVoiceFade - 0.05);
    pills.push_back({&it->first, it->second.started, float(1.0 - fade)});
    ++it;
  }
  if (pills.empty()) return;
  std::sort(pills.begin(), pills.end(), [](const Pill& a, const Pill& b) { return a.started < b.started; });
  // The chat pop-up's measures (DrawMessages, closed box).
  const float face = kPopFace * scale, name_size = 20.0f * scale, text_size = 20.0f * scale;
  const float pop_pad = 6.0f * scale, pop_right = 18.0f * scale, face_gap = 10.0f * scale, gap = 8.0f * scale;
  const float h = std::max(face, text_size * 1.2f) + 2 * pop_pad, mic = text_size * 0.9f;
  const float x = 28.0f * scale;
  float y = io.DisplaySize.y * 0.30f;
  ImDrawList* draw = ImGui::GetBackgroundDrawList();
  for (const Pill& pill : pills) {
    const std::string& name = *pill.name;
    const float a = std::clamp(pill.alpha, 0.0f, 1.0f);
    const ImVec2 ns = Bold()->CalcTextSizeA(name_size, FLT_MAX, 0, name.c_str());
    const float text_x = pop_pad + face + face_gap;
    const float w = text_x + ns.x + 8.0f * scale + mic + pop_right;
    Card(draw, ImVec2(x, y), ImVec2(x + w, y + h), std::min(h / 2, 26.0f * scale), a, scale, Opacity());
    const float cy = y + h / 2;
    DrawPerson(draw, imgui_drawer(), name, ImVec2(x + pop_pad + face / 2, y + pop_pad + face / 2), face, a,
               Col(p.ink), Col(p.ground), Bold());
    NameText(draw, Bold(), name_size, ImVec2(x + text_x, cy - ns.y / 2), name, a);
    MicGlyph(draw, ImVec2(x + text_x + ns.x + 8.0f * scale + mic / 2, cy), mic, Col(p.red, a), false, 0);
    y += h + gap;
  }
}

// A spectator joining the match (nhl::spectate_ui::JoinCardNow): what it is choosing or waiting for, as a
// small notice in the top right corner, out of the way of the play it watches, under the one that ends at
// `top` (-1: none). While the copy replays the match up to live play the whole screen is covered and the
// card centred: the player first sees the match at the current time. Returns where the next notice goes.
float DrawJoinCard(ImGuiIO& io, rex::ui::ImGuiDrawer* drawer, float top) {
  nhl::spectate_ui::JoinCard card;
  if (!nhl::spectate_ui::JoinCardNow(&card)) return top;
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  if (card.cover) draw->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(8, 10, 14, 255));
  if (card.chooser.on) {
    // Choosing a position: the chooser (over the catch-up cover while the copy still replays).
    nhl::ui::DrawJoinChooser(draw, drawer, io, card.chooser, card.cover && !card.lines.empty() ? card.lines.back().c_str() : nullptr);
    return top;
  }
  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f);
  if (!card.cover) {
    if (top < 0) top = 24.0f * scale;
    return top + CornerCard(io, top, card.title, card.lines.empty() ? "" : card.lines.front(), 1.0f, Pal().good) + 10.0f * scale;
  }
  const float title_size = 34.0f * scale, line_size = 20.0f * scale, gap = 8.0f * scale;
  const ImVec2 t = Bold()->CalcTextSizeA(title_size, FLT_MAX, 0.0f, card.title.c_str());
  float h = t.y;
  for (const std::string& line : card.lines) h += gap + Regular()->CalcTextSizeA(line_size, FLT_MAX, 0.0f, line.c_str()).y;
  float y = (io.DisplaySize.y - h) / 2;
  draw->AddText(Bold(), title_size, ImVec2((io.DisplaySize.x - t.x) / 2, y), IM_COL32(240, 242, 246, 255), card.title.c_str());
  y += t.y;
  for (const std::string& line : card.lines) {
    const ImVec2 s = Regular()->CalcTextSizeA(line_size, FLT_MAX, 0.0f, line.c_str());
    y += gap;
    draw->AddText(Regular(), line_size, ImVec2((io.DisplaySize.x - s.x) / 2, y), IM_COL32(170, 176, 186, 255), line.c_str());
    y += s.y;
  }
  return top;
}

void NhlChatDialog::OnDraw(ImGuiIO& io) {
  const float top = DrawUpdateNotice(io);
  DrawMatchNotices(io, DrawJoinCard(io, imgui_drawer(), top));
  nhl::spectator_menu::Draw(ImGui::GetForegroundDrawList(), imgui_drawer(), io);
  DrawVoteKick(io);
  DrawWaiting(io);
  DrawForfeit(io);
  DrawVoice(io);
  const nhl::chat::Room room = nhl::chat::CurrentRoom();
  if (room == nhl::chat::Room::kNone) {
    if (open_) {  // the room went away (an offline match started): close the box
      open_ = false;
      closed_frame_ = ImGui::GetFrameCount();
      nhl::g_chat_typing.store(false, std::memory_order_relaxed);
    }
    return;
  }
  const int frame = ImGui::GetFrameCount();
  // A new session: what both rooms hold so far counts as read.
  const bool game_open = nhl::chat::GameOpen();
  if (game_open && !game_was_open_)
    for (auto r : {nhl::chat::Room::kGame, nhl::chat::Room::kGlobal}) seen_[int(r)] = nhl::chat::Count(r);
  game_was_open_ = game_open;
  const bool opening = !open_ && frame != closed_frame_ && !io.WantTextInput &&
      !g_block_guest_input.load() && !io.KeyAlt && !io.KeySuper &&
      online::CurrentRoomForm() == online::RoomForm::None &&
      match_keys::ChatPressed(menu_kbm::MatchKeysActive(), g_menu_enter.load(),
                              [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); });
  if (opening) {
    // Don't type the shortcut into a new draft.
    io.InputQueueCharacters.resize(0);
    open_ = true;
    focus_pending_ = true;
    buffer_[0] = 0;
    last_typed_ = ImGui::GetTime();
  }
  if (open_ && buffer_[0] == 0 && ImGui::GetTime() - last_typed_ > kIdleCloseSeconds) {
    open_ = false;
    closed_frame_ = frame;
  }
  // Tab switches rooms while the box is open (both are open in a session).
  if (open_ && !opening && game_open && nhl::chat::GlobalOpen() && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
    nhl::chat::Select(room == nhl::chat::Room::kGame ? nhl::chat::Room::kGlobal : nhl::chat::Room::kGame);
    focus_pending_ = true;
    last_typed_ = ImGui::GetTime();
  }
  nhl::g_chat_typing.store(open_, std::memory_order_relaxed);

  const float scale = std::clamp(io.DisplaySize.y / 1080.0f, 0.5f, 3.0f) *
                      float(g_size.load(std::memory_order_relaxed)) / 100.0f;
  const float x = 28.0f * scale;
  const float width = std::max(560.0f * scale, io.DisplaySize.x * 0.29f);
  const float bottom = io.DisplaySize.y - 110.0f * scale;
  // Open: the card's padding, the input row and the gap above it under the messages.
  const float pad = kCardPad * scale, input_height = kInputHeight * scale;
  DrawMessages(io, scale, x, open_ ? bottom - pad - input_height - 12.0f * scale : bottom, width);
  // An Escape or Enter chosen to open chat must not also cancel or send it.
  if (open_ && !opening) DrawInput(io, scale, x + pad, bottom - pad, width - 2 * pad);
}

void NhlChatDialog::DrawMessages(ImGuiIO& io, float scale, float x, float bottom, float width) {
  if (!open_ && g_hidden.load(std::memory_order_relaxed)) return;
  const rinkside::Palette& p = Pal();
  const size_t limit = open_ ? kShownOpen : kShownClosed;
  // Open: the selected room. Closed: what just arrived in either room.
  const nhl::chat::Room room = open_ ? nhl::chat::CurrentRoom() : nhl::chat::Room::kNone;
  if (open_) seen_[int(room)] = nhl::chat::Count(room);
  const bool both = nhl::chat::GameOpen() && nhl::chat::GlobalOpen();
  const uint64_t revision = nhl::chat::Revision();
  if (revision != messages_revision_ || limit != messages_limit_ || room != messages_room_) {
    messages_ = nhl::chat::Recent(room, limit);
    messages_revision_ = revision;
    messages_limit_ = limit;
    messages_room_ = room;
  }
  const auto& messages = messages_;
  const auto now = std::chrono::steady_clock::now();
  ImDrawList* draw = ImGui::GetBackgroundDrawList();
  ImFont* bold = Bold();
  ImFont* regular = Regular();
  const float pad = kCardPad * scale;
  // Open: picture, then the name over the text (Discord-style). Closed: a pill per
  // message, picture, name and text on one line.
  const float face = (open_ ? kFace : kPopFace) * scale;
  const float name_size = (open_ ? 16.0f : 20.0f) * scale, text_size = 20.0f * scale, chip_size = 12.0f * scale;
  const float face_gap = (open_ ? 12.0f : 10.0f) * scale;
  const float gap = (open_ ? 14.0f : 8.0f) * scale;
  const float pop_pad = 6.0f * scale, pop_right = 18.0f * scale;
  const float inner = open_ ? width - 2 * pad : width;
  const float text_x = open_ ? face + face_gap : pop_pad + face + face_gap;
  const float wrap = open_ ? inner - text_x : inner - text_x - pop_right;
  const char* kChip = "Global";

  struct Line {
    const nhl::chat::Message* m;
    float alpha, height, width, chip_width, lead;
  };
  std::vector<Line> lines;
  for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
    float alpha = 1.0f;
    if (!open_) {
      const float age = std::chrono::duration<float>(now - it->at).count();
      if (age >= kHoldSeconds + kFadeSeconds) break;  // older ones are gone too
      if (age > kHoldSeconds) alpha = 1.0f - (age - kHoldSeconds) / kFadeSeconds;
    }
    Line l{&*it, alpha, 0, 0, 0, 0};
    const ImVec2 name = bold->CalcTextSizeA(name_size, FLT_MAX, 0, it->from.c_str());
    if (open_) {
      const ImVec2 text = regular->CalcTextSizeA(text_size, FLT_MAX, wrap, it->text.c_str());
      l.height = std::max(face, name.y + 2.0f * scale + text.y);
    } else {
      l.chip_width = both && it->room == nhl::chat::Room::kGlobal
                         ? Semibold()->CalcTextSizeA(chip_size, FLT_MAX, 0, kChip).x
                         : 0.0f;
      l.lead = (l.chip_width > 0 ? l.chip_width + 8.0f * scale : 0.0f) + name.x + 8.0f * scale;
      const ImVec2 text = regular->CalcTextSizeA(text_size, FLT_MAX, wrap - l.lead, it->text.c_str());
      l.height = std::max(face, text.y) + 2 * pop_pad;
      l.width = text_x + l.lead + text.x + pop_right;
    }
    lines.push_back(l);
  }
  if (lines.empty() && !open_) return;

  float y = bottom;
  if (open_) {
    // One glass card for the box: the header, the messages, the input under them.
    float total = 0;
    for (const Line& l : lines) total += l.height + gap;
    if (lines.empty()) total = text_size * 2.2f;
    const float header = kHeaderHeight * scale;
    const float card_bottom = bottom + 12.0f * scale + kInputHeight * scale + pad;
    const float top = bottom - total - 4.0f * scale - header - pad * 0.4f;
    Card(draw, ImVec2(x, top), ImVec2(x + width, card_bottom), 20.0f * scale, 1.0f, scale, Opacity());
    draw->AddRectFilled(ImVec2(x + pad, top + header), ImVec2(x + width - pad, top + header + std::max(1.0f, scale)),
                        Hair());
    DrawHeader(scale, x, top, width, header, text_size);
    if (lines.empty()) {
      const char* none = "No messages yet. Say hi.";
      const ImVec2 ns = regular->CalcTextSizeA(text_size * 0.9f, FLT_MAX, 0, none);
      Text(draw, regular, text_size * 0.9f, ImVec2(x + pad, bottom - total / 2 - ns.y / 2), Col(p.ink3), none);
    }
    y = bottom - gap * 0.5f;
  }
  for (const Line& l : lines) {
    const float top = y - l.height;
    const nhl::chat::Message& m = *l.m;
    if (open_) {
      const float left = x + pad;
      DrawPerson(draw, imgui_drawer(), m.from, ImVec2(left + face / 2, top + face / 2), face, 1.0f,
                 Col(p.ink), Col(p.ground), bold);
      NameText(draw, bold, name_size, ImVec2(left + text_x, top), m.from, 1.0f);
      const float name_h = bold->CalcTextSizeA(name_size, FLT_MAX, 0, m.from.c_str()).y;
      Text(draw, regular, text_size, ImVec2(left + text_x, top + name_h + 2.0f * scale), Col(p.ink),
                    m.text.c_str(), nullptr, wrap);
      y = top - gap;
      continue;
    }
    // A pop-up: a pill with the picture at its left end.
    const float w = std::min(l.width, width);
    Card(draw, ImVec2(x, top), ImVec2(x + w, y), std::min(l.height / 2, 26.0f * scale), l.alpha, scale, Opacity());
    const float cy = top + l.height / 2;
    DrawPerson(draw, imgui_drawer(), m.from, ImVec2(x + pop_pad + face / 2, top + pop_pad + face / 2), face, l.alpha,
               Col(p.ink), Col(p.ground), bold);
    const float tx = x + text_x;
    const float line_y = l.height > face + 2 * pop_pad + 1.0f ? top + pop_pad : cy - text_size * 0.62f;
    float at = tx;
    if (l.chip_width > 0) {
      Text(draw, Semibold(), chip_size, ImVec2(at, line_y + (text_size * 1.2f - chip_size) / 2 - 1.0f * scale),
           Col(p.ink3, l.alpha), kChip);
      at += l.chip_width + 8.0f * scale;
    }
    NameText(draw, bold, name_size, ImVec2(at, line_y), m.from, l.alpha);
    const float name_w = bold->CalcTextSizeA(name_size, FLT_MAX, 0, m.from.c_str()).x + 8.0f * scale;
    Text(draw, regular, text_size, ImVec2(at + name_w, line_y), Col(p.ink, l.alpha), m.text.c_str(), nullptr,
                  wrap - l.lead);
    y = top - gap;
  }
  (void)io;
}

// The open box's header: the room (a Game / Global pill switch in a session, the
// chosen room raised in white) and Hide / Show chat. Clicks go through an invisible
// window over the strip.
void NhlChatDialog::DrawHeader(float scale, float x, float top, float width, float height, float size) {
  using nhl::chat::Room;
  const rinkside::Palette& p = Pal();
  ImFont* semi = Semibold();
  const float pad = kCardPad * scale, label = 15.0f * scale;
  const Room room = nhl::chat::CurrentRoom();
  const bool tabs = nhl::chat::GameOpen() && nhl::chat::GlobalOpen();
  const bool hidden = g_hidden.load(std::memory_order_relaxed);
  (void)size;

  ImGui::SetNextWindowPos(ImVec2(x, top));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::Begin("##nhl_chat_header", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  bool clicked = false;
  const float mid = top + height / 2 + 2.0f * scale;

  const float left = x + pad;
  if (tabs) {
    const char* names[] = {"Game", "Global"};
    const Room rooms[] = {Room::kGame, Room::kGlobal};
    float widths[2];
    uint64_t unread[2];
    for (int i = 0; i < 2; ++i) {
      unread[i] = rooms[i] == room ? 0 : std::min<uint64_t>(nhl::chat::Count(rooms[i]) - seen_[int(rooms[i])], 99);
      char n[8];
      std::snprintf(n, sizeof(n), "%llu", static_cast<unsigned long long>(unread[i]));
      widths[i] = semi->CalcTextSizeA(label, FLT_MAX, 0, names[i]).x + 32.0f * scale +
                  (unread[i] ? semi->CalcTextSizeA(label, FLT_MAX, 0, n).x + 6.0f * scale : 0.0f);
    }
    const float track_h = 36.0f * scale, inset = 4.0f * scale, track_top = mid - track_h / 2;
    draw->AddRectFilled(ImVec2(left, track_top), ImVec2(left + widths[0] + widths[1] + 2 * inset, track_top + track_h),
                        Lift(), track_h / 2);
    float at = left + inset;
    for (int i = 0; i < 2; ++i) {
      const bool selected = rooms[i] == room;
      const ImVec2 a(at, track_top + inset), b(at + widths[i], track_top + track_h - inset);
      ImGui::SetCursorScreenPos(a);
      if (ImGui::InvisibleButton(i ? "##tab_global" : "##tab_game", ImVec2(widths[i], b.y - a.y))) {
        nhl::chat::Select(rooms[i]);
        clicked = true;
      }
      if (selected) draw->AddRectFilled(a, b, Col(p.ink), (b.y - a.y) / 2);
      const ImVec2 ts = semi->CalcTextSizeA(label, FLT_MAX, 0, names[i]);
      float tx = a.x + 16.0f * scale;
      Text(draw, semi, label, ImVec2(tx, mid - ts.y / 2), selected ? Col(p.ground) : Col(p.ink3), names[i]);
      if (unread[i]) {
        char n[8];
        std::snprintf(n, sizeof(n), "%llu", static_cast<unsigned long long>(unread[i]));
        Text(draw, semi, label, ImVec2(tx + ts.x + 6.0f * scale, mid - ts.y / 2), Col(p.red), n);
      }
      at += widths[i];
    }
  } else {
    const char* title = room == Room::kGlobal ? "Global chat" : "Game chat";
    const ImVec2 ts = Bold()->CalcTextSizeA(18.0f * scale, FLT_MAX, 0, title);
    Text(draw, Bold(), 18.0f * scale, ImVec2(left, mid - ts.y / 2), Col(p.ink), title);
  }

  // Hide / Show chat at the right, quiet until hovered.
  const char* toggle = hidden ? "Show chat" : "Hide chat";
  const float ts = 14.0f * scale;
  const ImVec2 tsz = semi->CalcTextSizeA(ts, FLT_MAX, 0, toggle);
  const float tw = tsz.x + 24.0f * scale, th = 30.0f * scale;
  const ImVec2 ta(x + width - pad - tw + 12.0f * scale, mid - th / 2);
  ImGui::SetCursorScreenPos(ta);
  if (ImGui::InvisibleButton("##chat_hide", ImVec2(tw, th))) {
    SetHidden(!hidden);
    clicked = true;
  }
  if (ImGui::IsItemHovered()) draw->AddRectFilled(ta, ImVec2(ta.x + tw, ta.y + th), Lift(), th / 2);
  Text(draw, semi, ts, ImVec2(ta.x + 12.0f * scale, mid - tsz.y / 2), Col(p.ink2), toggle);
  ImGui::End();
  ImGui::PopStyleVar(2);
  // A click took the keyboard from the text box: give it back.
  if (clicked) {
    focus_pending_ = true;
    last_typed_ = ImGui::GetTime();
  }
}

// The text field: a pill inside the open card (x, width: the card's inner edges;
// bottom: above its padding), the count and a red send button at its right.
void NhlChatDialog::DrawInput(ImGuiIO& io, float scale, float x, float bottom, float width) {
  const rinkside::Palette& p = Pal();
  const float height = kInputHeight * scale, size = 20.0f * scale, pad_x = 18.0f * scale;
  const float send = 34.0f * scale, send_gap = 8.0f * scale;
  ImGui::SetNextWindowPos(ImVec2(x, bottom - height));
  ImGui::SetNextWindowSize(ImVec2(width, height));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, height / 2);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, Glass(std::max(0.6f, Opacity() + 0.3f)));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Text, Col(p.ink));
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, Col(p.ink3));
  ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Col(p.red, 0.40f));
  ImGui::PushStyleColor(ImGuiCol_NavHighlight, IM_COL32(0, 0, 0, 0));
  ImGui::PushFont(Regular(), size);
  ImGui::Begin("##nhl_chat_input", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
  char count[16];
  std::snprintf(count, sizeof(count), "%zu/%zu", std::strlen(buffer_), nhl::chat::kMaxLength);
  const float count_size_px = 15.0f * scale;
  const ImVec2 count_size = Regular()->CalcTextSizeA(count_size_px, FLT_MAX, 0, count);
  const float right = width - (height - send) / 2;  // the send button's right edge
  ImGui::SetCursorPos(ImVec2(pad_x, (height - ImGui::GetFrameHeight()) / 2));
  ImGui::SetNextItemWidth(right - send - send_gap - count_size.x - 14.0f * scale - pad_x);
  if (focus_pending_) {
    ImGui::SetKeyboardFocusHere();
    focus_pending_ = false;
  }
  bool sent = ImGui::InputTextWithHint(
      "##chat", nhl::chat::CanSend() ? "Message (Up/Down: accents)" : "Chat connects in an online game", buffer_,
      nhl::chat::kMaxLength + 1, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory,
      AccentKey);
  if (ImGui::IsItemEdited()) last_typed_ = ImGui::GetTime();
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetWindowPos();
  draw->AddText(Regular(), count_size_px,
                ImVec2(origin.x + right - send - send_gap - count_size.x, origin.y + (height - count_size.y) / 2),
                Col(p.ink3), count);
  // Send: a red circle with the website's arrow.
  const ImVec2 c(origin.x + right - send / 2, origin.y + height / 2);
  ImGui::SetCursorScreenPos(ImVec2(c.x - send / 2, c.y - send / 2));
  const bool typed = buffer_[0] != 0;
  if (ImGui::InvisibleButton("##chat_send", ImVec2(send, send)) && typed) sent = true;
  draw->AddCircleFilled(c, send / 2, Col(p.red, typed ? (ImGui::IsItemHovered() ? 0.85f : 1.0f) : 0.45f), 32);
  const float s3 = send * 0.2f, lw = std::max(1.5f, 2.4f * scale);
  draw->AddLine(ImVec2(c.x - s3, c.y), ImVec2(c.x + s3, c.y), IM_COL32_WHITE, lw);
  draw->AddLine(ImVec2(c.x + s3 * 0.1f, c.y - s3 * 0.9f), ImVec2(c.x + s3, c.y), IM_COL32_WHITE, lw);
  draw->AddLine(ImVec2(c.x + s3 * 0.1f, c.y + s3 * 0.9f), ImVec2(c.x + s3, c.y), IM_COL32_WHITE, lw);
  const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  ImGui::End();
  ImGui::PopFont();
  ImGui::PopStyleColor(6);
  ImGui::PopStyleVar(5);

  if (sent || cancel) {
    if (sent && nhl::chat::CanSend() && buffer_[0]) nhl::chat::Post(buffer_);
    buffer_[0] = 0;
    open_ = false;
    closed_frame_ = ImGui::GetFrameCount();
    nhl::g_chat_typing.store(false, std::memory_order_relaxed);
  }
  (void)io;
}

}  // namespace nhl::ui
