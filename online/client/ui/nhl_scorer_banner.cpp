#include "online/client/ui/nhl_scorer_banner.h"

#include <algorithm>
#include "offline/franchise/live_start.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/logging.h>

#include "online/client/ui/nhl_chat_overlay.h"
#include "online/client/ui/nhl_level_badge.h"
#include "online/client/ui/nhl_level_card.h"
#include "online/client/ui/nhl_scorer_backgrounds.h"
#include "online/client/profile/account.h"
#include "shared/renderer/core/nhl_settings.h"

namespace nhl::ui {
namespace {

constexpr float kPopIn = 0.25f, kHold = nhl::scorer_banner::kReadable, kFadeOut = 0.6f, kCutPop = 0.18f, kOffScreenFade = 0.15f;
constexpr float kLongest = nhl::scorer_banner::kLongest;

using scorer_backgrounds::Color;

// NHL_SCORER_BG_SHEET=1: every card background, a page of twelve at a time (six seconds each, then the
// next, round again), each as a scorer card and, under it, as a lobby player card (its centrepiece in
// the picture square, text to the right), for previews and tools/e2e/card_backgrounds_sheet.ps1.
bool BackgroundSheetEnabled() {
  static const bool on = [] {
    const char* v = std::getenv("NHL_SCORER_BG_SHEET");
    return v && *v == '1';
  }();
  return on;
}

// The scorer cards on `draw`, the lobby cards on `lobby` (two lists, and pages: one list holds at most
// 65535 vertices).
void DrawBackgroundSheet(ImDrawList* draw, ImDrawList* lobby, rex::ui::ImGuiDrawer* drawer, ImVec2 display, double t) {
  size_t count = 0;
  const auto* all = scorer_backgrounds::All(&count);
  ImFont* font = ChatFont() ? ChatFont() : ImGui::GetFont();
  constexpr int kColumns = 4, rows = 3, kPerPage = kColumns * rows;
  constexpr double kPageSeconds = 6.0;
  static const double started = t;
  const int pages = (int(count) + kPerPage - 1) / kPerPage, page = int((t - started) / kPageSeconds) % pages;
  // A cell: the scorer card (kScorerCardHeight + pointer), a gap, the lobby card (73 high), its name.
  constexpr float kLobbyW = 439, kLobbyH = 73, kCellH = kScorerCardHeight + 12 + kLobbyH + 22;
  const float s = std::min(display.x / (kColumns * (kScorerCardWidth + 30)), display.y / (rows * kCellH + 10));
  const float cell_w = (kScorerCardWidth + 30) * s, cell_h = kCellH * s;
  const float x0 = (display.x - cell_w * kColumns) / 2, y0 = (display.y - cell_h * float(rows)) / 2;
  lobby->AddRectFilled(ImVec2(0, 0), display, IM_COL32(28, 32, 40, 255));
  // The vertices each background takes as a lobby card (the most cards one list holds), logged as its page opens.
  std::string vertices;
  const float life = float(std::fmod(t - started, kPageSeconds));
  const size_t first = size_t(page * kPerPage), last = std::min(count, first + kPerPage);
  for (size_t i = first; i < last; ++i) {
    const auto& bg = all[i];
    const float cx = x0 + cell_w * float((i - first) % kColumns) + 15 * s, cy = y0 + cell_h * float((i - first) / kColumns);
    nhl::scorer_banner::Banner b;
    b.gamertag = "Player1";
    b.goals = 48, b.assists = 61, b.points = 109, b.games = 120, b.level = 1 + int(i) * 7 % 100;
    b.goals_this_game = 1;
    DrawScorerCard(draw, drawer, b, bg.id, ImVec2(cx, cy), s, 1.0f, life, cx + kScorerCardWidth * s / 2);
    // The lobby card: the background with a focus square, then stand-in text where the game puts it.
    const float ls = s * kScorerCardWidth / kLobbyW;
    const ImVec2 l0(cx, cy + (kScorerCardHeight + 12) * s), l1(cx + kLobbyW * ls, l0.y + kLobbyH * ls);
    lobby->PushClipRect(l0, l1, true);
    lobby->AddRectFilled(l0, l1, IM_COL32(0, 0, 0, 255));
    scorer_backgrounds::Canvas canvas{lobby, l0, l1, s, 1.0f, double(life), 0xF26A21u, font, scorer_backgrounds::kNoPicture};
    canvas.focus_min = l0;
    canvas.focus_max = ImVec2(l0.x + kLobbyH * ls, l1.y);
    const int before = lobby->VtxBuffer.Size;
    bg.draw(canvas);
    vertices += (i > first ? "," : "") + std::string(bg.id) + "=" + std::to_string(lobby->VtxBuffer.Size - before);
    lobby->PopClipRect();
    const float tx = canvas.focus_max.x + 12 * ls;
    draw->AddText(font, 20 * ls, ImVec2(tx + 1, l0.y + 8 * ls + 1), IM_COL32(0, 0, 0, 150), "Player1");
    draw->AddText(font, 20 * ls, ImVec2(tx, l0.y + 8 * ls), IM_COL32(255, 255, 255, 255), "Player1");
    draw->AddText(font, 15 * ls, ImVec2(tx, l0.y + 40 * ls), IM_COL32(255, 255, 255, 255), "W-L 52-31   PTS 109   LVL 23");
    const std::string label = std::string(bg.name) + "  (" + bg.id + ")";
    draw->AddText(font, 13 * s, ImVec2(cx, l1.y + 3 * s), IM_COL32(220, 226, 236, 255), label.c_str());
  }
  static bool logged = false;
  if (!logged) {
    logged = true;
    std::string ids;
    for (size_t i = 0; i < count; ++i) ids += (i ? "," : "") + std::string(all[i].id);
    REXLOG_INFO("[card-bg] sheet: {} backgrounds, {}x{}: {}", count, display.x, display.y, ids);
  }
  static int opened = -1;
  if (opened != page) {
    opened = page;
    REXLOG_INFO("[card-bg] sheet page {} of {}: {}", page + 1, pages, vertices);
  }
}

}  // namespace

// The Konami code's answer (online/client/profile/konami.h): the secret background zooms in as a card in the middle
// of the screen on a 16:9 panel, "SECRET UNLOCKED" and its name under it, for a few seconds; or why it
// didn't take.
void NhlScorerBanner::DrawSecretReveal(ImGuiIO& io) {
  const auto got = scorer_backgrounds::LastSecret();
  if (got.serial != secret_seen_) {
    secret_seen_ = got.serial;
    reveal_at_ = ImGui::GetTime();
    reveal_id_ = got.id;
    reveal_error_ = got.error;
    REXLOG_INFO("[konami] reveal {}", reveal_id_.empty() ? "failed: " + reveal_error_ : reveal_id_);
  }
  if (reveal_at_ < 0) return;
  constexpr float kIn = 0.4f, kHoldFor = 6.0f, kOut = 0.8f;
  const float t = float(ImGui::GetTime() - reveal_at_);
  if (t > kIn + kHoldFor + kOut) {
    reveal_at_ = -1;
    return;
  }
  const float alpha = t < kIn ? t / kIn : t > kIn + kHoldFor ? 1.0f - (t - kIn - kHoldFor) / kOut : 1.0f;
  const float s = std::clamp(io.DisplaySize.y / 1080.0f, 0.4f, 3.0f) * 1.25f;
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  ImFont* font = ChatFont() ? ChatFont() : ImGui::GetFont();
  draw->AddRectFilled(ImVec2(0, 0), io.DisplaySize, Color(0x000000, alpha * 0.7f));
  auto centred = [&](const char* text, float size, float y, uint32_t rgb) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, text);
    const ImVec2 p((io.DisplaySize.x - ts.x) / 2, y);
    draw->AddText(font, size, ImVec2(p.x + 2, p.y + 2), Color(0x000000, alpha * 0.8f), text);
    draw->AddText(font, size, p, Color(rgb, alpha), text);
  };
  if (reveal_id_.empty()) {
    const std::string why = "Couldn't unlock it: " + reveal_error_;
    centred("SECRET", 30 * s, io.DisplaySize.y / 2 - 40 * s, 0xFF3018);
    centred(why.c_str(), 20 * s, io.DisplaySize.y / 2 + 6 * s, 0xFFFFFF);
    centred("Sign in to RinkSide online and try again.", 16 * s, io.DisplaySize.y / 2 + 36 * s, 0xB0B8C4);
    return;
  }
  // The background alone on a 16:9 screen, its centrepiece filling it (the whole screen is its focus).
  const scorer_backgrounds::Background& bg = scorer_backgrounds::Find(reveal_id_);
  const float pw = 520 * s, ph = 292 * s, pop = 0.92f + 0.08f * std::min(1.0f, t / kIn);
  const ImVec2 c0((io.DisplaySize.x - pw * pop) / 2, io.DisplaySize.y / 2 - ph * pop / 2 - 40 * s);
  const ImVec2 c1(c0.x + pw * pop, c0.y + ph * pop);
  draw->AddRectFilled(ImVec2(c0.x - 8 * s, c0.y - 8 * s), ImVec2(c1.x + 8 * s, c1.y + 8 * s), Color(0x0A0A0C, alpha), 10 * s);
  draw->PushClipRect(c0, c1, true);
  scorer_backgrounds::Canvas canvas{draw, c0, c1, s, alpha, double(t), 0xF26A21u, font, scorer_backgrounds::kNoPicture};
  canvas.focus_min = c0;
  canvas.focus_max = c1;
  bg.draw(canvas);
  draw->PopClipRect();
  draw->AddRect(ImVec2(c0.x - 8 * s, c0.y - 8 * s), ImVec2(c1.x + 8 * s, c1.y + 8 * s), Color(0x8A1010, alpha * 0.8f), 10 * s, 0,
                1.5f * s);
  centred("SECRET UNLOCKED", 34 * s, c1.y + 20 * s, 0xFF3018);
  const std::string sub = std::string(bg.name) + " card. Equip it in F1 > Profile.";
  centred(sub.c_str(), 18 * s, c1.y + 62 * s, 0xFFFFFF);
}

namespace {
bool& GoalCards() {
  static bool on = nhl::LoadGoalCards();
  return on;
}
}  // namespace

bool GoalCardsShown() { return GoalCards(); }
void ShowGoalCards(bool shown) {
  GoalCards() = shown;
  nhl::SaveGoalCards(shown);
}

NhlScorerBanner::NhlScorerBanner(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer), drawer_(drawer) {
  nhl::scorer_banner::Enabled();  // starts the NHL_SCORER_BANNER_TEST preview
  scorer_backgrounds::SetDrawer(drawer);  // pictures' textures
}

void NhlScorerBanner::OnDraw(ImGuiIO& io) {
  const auto live = nhl::live::Current();
  if (!live.title.empty()) {
    auto* dl = ImGui::GetForegroundDrawList();
    const bool busy = live.progress >= 0;
    const float s = std::min(io.DisplaySize.x / 1280.f, io.DisplaySize.y / 720.f);
    const float w = (busy ? 600.f : 490.f) * s;
    const float x = busy ? (io.DisplaySize.x - w) * .5f : io.DisplaySize.x - w - 16*s;
    const float y = busy ? io.DisplaySize.y * .5f - 72*s : 8*s;
    constexpr auto ice = IM_COL32(99,214,255,255);
    if (busy) dl->AddRectFilled({0,0},io.DisplaySize,IM_COL32(6,16,31,240));
    dl->AddRectFilled({x,y},{x+w,y+(busy ? 144 : 76)*s},IM_COL32(9,24,42,248),8*s);
    dl->AddRectFilled({x,y},{x+w,y+3*s},ice);
    dl->AddText(ImGui::GetFont(),21*s,{x+18*s,y+13*s},IM_COL32_WHITE,live.title.c_str());
    dl->AddText(ImGui::GetFont(),16*s,{x+18*s,y+43*s},ice,live.detail.c_str());
    if (busy) {
      dl->AddRectFilled({x+18*s,y+86*s},{x+w-18*s,y+92*s},IM_COL32(33,59,85,255));
      dl->AddRectFilled({x+18*s,y+86*s},{x+18*s+(w-36*s)*live.progress/100,y+92*s},ice);
      dl->AddText(ImGui::GetFont(),13*s,{x+18*s,y+108*s},IM_COL32_WHITE,
                  "Official AHL statistics provided by the American Hockey League / HockeyTech");
    }
  }
  DrawLevelCard(io);  // the post-match level card (online/client/profile/level_card.h), over the game's own progress screen
  DrawSecretReveal(io);
  if (BackgroundSheetEnabled()) DrawBackgroundSheet(ImGui::GetForegroundDrawList(), ImGui::GetBackgroundDrawList(), drawer_, io.DisplaySize, ImGui::GetTime());
  if (level_badge::SheetEnabled())
    level_badge::DrawSheet(ImGui::GetForegroundDrawList(), ChatFont() ? ChatFont() : ImGui::GetFont(), io.DisplaySize,
                           ImGui::GetTime());
  if (!GoalCards()) {
    // Counted as seen, so turning the cards on again doesn't bring an old goal's up.
    if (const auto latest = nhl::scorer_banner::Latest(); latest && latest->serial != seen_serial_) {
      seen_serial_ = latest->serial;
      REXLOG_INFO("[scorer-banner] no card: goal cards are off");
    }
    shown_.reset();
    return;
  }
  if (auto latest = nhl::scorer_banner::Latest(); latest && latest->serial != seen_serial_) {
    seen_serial_ = latest->serial;
    shown_ = std::move(latest);
    shown_at_ = ImGui::GetTime();
    cut_at_ = -1;
    cuts_seen_ = shown_->cuts;
    visible_ = 1.0f;
    hidden_ = 0;
    have_anchor_ = false;
    logged_ = false;
    // Its background, fixed for the card's life ("cycle": the next one each card, for previews).
    background_ = scorer_backgrounds::ForGamertag(shown_->gamertag);
    if (background_ == "cycle") {
      size_t count = 0;
      const auto* all = scorer_backgrounds::All(&count);
      background_ = all[cycle_++ % count].id;
    }
  } else if (latest && shown_ && latest->serial == shown_->serial && latest->revision != shown_->revision) {
    shown_ = std::move(latest);  // its career line came in: same card, same timing
  }
  if (!shown_) return;
  const auto& b = *shown_;
  const float t = float(ImGui::GetTime() - shown_at_);
  // Readable for kHold: time out of the shot does not count, unless the game has moved on.
  const float end = b.over ? kPopIn + kHold : std::min(kPopIn + kHold + hidden_, kLongest - kFadeOut);
  if (t > end + kFadeOut) {
    REXLOG_INFO("[scorer-banner] card gone {:.2f} s after it came, on screen for {:.2f} s", t, t - hidden_);
    shown_.reset();
    return;
  }
  const float in = std::clamp(t / kPopIn, 0.0f, 1.0f);
  const float ease = 1.0f - (1.0f - in) * (1.0f - in);
  float alpha = t > end ? 1.0f - (t - end) / kFadeOut : ease;
  // A camera cut (a celebration shot): the card jumps to the scorer's new place and pops in
  // again there (kCutPop), as if it had hung over him all along.
  if (b.cuts != cuts_seen_) {
    cuts_seen_ = b.cuts;
    cut_at_ = t;
    have_anchor_ = false;
    logged_ = false;
  }
  float pop = ease;
  if (cut_at_ >= 0) {
    const float in2 = std::clamp((t - float(cut_at_)) / kCutPop, 0.0f, 1.0f);
    pop = 1.0f - (1.0f - in2) * (1.0f - in2);
    alpha = std::min(alpha, pop);
  }

  // Sized against the players at broadcast distance: the card is about five players wide.
  const float s = std::clamp(io.DisplaySize.y / 1080.0f, 0.4f, 3.0f);
  ImDrawList* draw = ImGui::GetForegroundDrawList();
  const float body_w = kScorerCardWidth * s, card_h = kScorerCardHeight * s, gap = 10 * s;

  // Where: right above the scorer's head (projected through the game's camera each frame, in
  // play and in the celebration shots alike; else his on-ice indicator), followed smoothly while
  // he skates; where he was last seen when the camera loses him; high in the middle of the
  // screen if he was never placed.
  // A shot without the scorer in it (beside or below the frame): the card fades out until he is back,
  // rather than hang at the screen's edge over nobody. Above the frame is fine (a close-up of his face
  // puts the head-room point there): the card rests at the top, over him.
  // A celebration shot on another player (the beaten goalie) hides it the same way, even when the
  // scorer's head projects into that shot.
  bool off_screen = b.off_scorer;
  if (const auto at = b.off_scorer ? std::nullopt : nhl::scorer_banner::PlayerScreen(b.player)) {
    const ImVec2 target((at->x + 1.0f) / 2.0f * io.DisplaySize.x, (1.0f - at->y) / 2.0f * io.DisplaySize.y);
    off_screen = target.x < -0.05f * io.DisplaySize.x || target.x > 1.05f * io.DisplaySize.x ||
                 target.y > 1.02f * io.DisplaySize.y;
    if (off_screen) {
      last_off_ = target;
    } else if (!have_anchor_) {
      anchor_ = target;
      have_anchor_ = true;
    } else {
      const float follow = std::clamp(io.DeltaTime * 12.0f, 0.0f, 1.0f);
      anchor_.x += (target.x - anchor_.x) * follow;
      anchor_.y += (target.y - anchor_.y) * follow;
    }
  }
  visible_ = std::clamp(visible_ + (off_screen ? -1.0f : 1.0f) * io.DeltaTime / kOffScreenFade, 0.0f, 1.0f);
  if (visible_ < 0.5f) hidden_ += io.DeltaTime;
  alpha *= visible_;
  const ImVec2 anchor = have_anchor_ ? anchor_ : ImVec2(io.DisplaySize.x / 2, 0.2f * io.DisplaySize.y + card_h + gap);
  const float margin = 12 * s;
  const float x = std::clamp(anchor.x - body_w / 2, margin, std::max(margin, io.DisplaySize.x - body_w - margin));
  // Pops up: rises a little into place.
  const float y = std::clamp(anchor.y - gap - card_h + (1.0f - pop) * 14 * s, margin,
                             std::max(margin, io.DisplaySize.y - card_h - margin));
  // Where it went, 1 s after it shows and 0.5 s into each cut (tools/e2e/scorer_banner_test.ps1).
  if (!logged_ && t >= (cut_at_ >= 0 ? float(cut_at_) + 0.5f : 1.0f)) {
    logged_ = true;
    REXLOG_INFO("[scorer-banner] card at x {:.0f} y {:.0f} w {:.0f} h {:.0f} of {:.0f}x{:.0f}, {} (background {}, cut {})", x, y, body_w,
                card_h, io.DisplaySize.x, io.DisplaySize.y,
                b.off_scorer   ? std::string("shot on another player, hidden")
                : off_screen   ? fmt::format("scorer off screen at {:.0f},{:.0f}, hidden", last_off_.x, last_off_.y)
                : have_anchor_ ? fmt::format("over the scorer at {:.0f},{:.0f}", anchor.x, anchor.y)
                               : std::string("scorer not placed"),
                background_, cuts_seen_);
  }
  DrawScorerCard(draw, drawer_, b, background_, ImVec2(x, y), s, alpha, t, anchor.x);
  // NHL_SCORER_BANNER_DEBUG=1: a red dot on the scorer's projected head (raw, this frame) and a green one on the anchor.
  static const bool debug = [] {
    const char* v = std::getenv("NHL_SCORER_BANNER_DEBUG");
    return v && *v == '1';
  }();
  if (debug) {
    if (const auto at = nhl::scorer_banner::PlayerScreen(b.player))
      draw->AddCircleFilled(ImVec2((at->x + 1.0f) / 2.0f * io.DisplaySize.x, (1.0f - at->y) / 2.0f * io.DisplaySize.y), 6 * s, IM_COL32(255, 0, 0, 255));
    draw->AddCircleFilled(anchor, 4 * s, IM_COL32(0, 255, 0, 255));
  }
}

}  // namespace nhl::ui
