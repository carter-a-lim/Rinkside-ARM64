// The F1 menu's HUT page: the website's HUT tab (documentation/servers/zamboni-hut.md) in the game. My Team with the lineup on the ice
// (nhl_overlay_hut_lineup.cpp) and the collection, every team, the auction house and the store's packs.
#include "shared/renderer/core/nhl_overlay_hut.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <vector>

#include "online/client/hut/hut_pictures.h"
#include "online/client/profile/account.h"
#include "shared/renderer/core/nhl_overlay.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui {
namespace hut {

bool Hit(const char* id, ImVec2 min, ImVec2 max, bool* lit, bool* held) {
  const ImGuiID item = ImGui::GetID(id);
  const ImRect box(min, max);
  bool hovered = false, holding = false;
  if (!ImGui::ItemAdd(box, item)) return false;
  const bool pressed = ImGui::ButtonBehavior(box, item, &hovered, &holding);
  ImGui::RenderNavCursor(box, item);
  if (lit) *lit = hovered;
  if (held) *held = holding;
  return pressed;
}

void DrawFitted(ImDrawList* draw, ImFont* font, float size, ImVec2 min, float width, float align, ImU32 color, const std::string& text) {
  if (!font) font = ImGui::GetFont();
  std::string shown = text;
  ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0, shown.c_str());
  if (extent.x > width) {
    std::string cut = text;
    while (!cut.empty() && extent.x > width) {
      do cut.pop_back();
      while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80);
      if (!cut.empty() && static_cast<unsigned char>(cut.back()) >= 0xC0) cut.pop_back();
      shown = cut + "...";
      extent = font->CalcTextSizeA(size, FLT_MAX, 0, shown.c_str());
    }
  }
  draw->AddText(font, size, ImVec2(min.x + std::max(0.0f, width - extent.x) * align, min.y), color, shown.c_str());
}

const char* PositionOf(const hut_site::Card& card) {
  static const char* const kNames[] = {"C", "LW", "RW", "LD", "RD", "G"};
  return card.kind == hut_site::Kind::kCoaches ? "HC" : card.kind == hut_site::Kind::kPlayers && card.sub_type >= 0 ? kNames[card.sub_type] : "";
}

std::string Num(int n) {
  std::string s = std::to_string(std::abs(n));
  for (int at = int(s.size()) - 3; at > 0; at -= 3) s.insert(size_t(at), ",");
  return n < 0 ? "-" + s : s;
}
std::string Many(int n, const char* one) { return Num(n) + " " + one + (n == 1 ? "" : "s"); }

void DrawMark(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& picture, const std::string& letters, uint32_t color,
              ImVec2 min, ImVec2 max, float alpha) {
  if (hut_pictures::Draw(draw, drawer, picture, min, max, hut_pictures::Fit::kCentre, alpha) || letters.empty()) return;
  const int r = color >> 16 & 255, g = color >> 8 & 255, b = color & 255;
  const ImVec2 c((min.x + max.x) / 2, (min.y + max.y) / 2);
  const float radius = std::min(max.x - min.x, max.y - min.y) * 0.44f, size = radius * 0.8f;
  draw->AddCircleFilled(c, radius, ImGui::GetColorU32(IM_COL32(r, g, b, int(255 * alpha))), 40);
  DrawFitted(draw, rinkside::GetFonts().bold, size, ImVec2(c.x - radius, c.y - size * 0.55f), 2 * radius, 0.5f,
             ImGui::GetColorU32(r * 299 + g * 587 + b * 114 > 150000 ? IM_COL32(17, 17, 17, int(255 * alpha)) : IM_COL32(255, 255, 255, int(255 * alpha))),
             letters.substr(0, 3));
}

void DrawWide(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const hut_site::Card& card, const char* type, ImVec2 min, float width, float alpha) {
  const auto color = [&](int r, int g, int b, float a = 1) { return ImGui::GetColorU32(IM_COL32(r, g, b, int(255 * a * alpha))); };
  const float height = width / kCardShape, side = width * 0.27f;
  const ImVec2 max(min.x + width, min.y + height), middle(min.x + side, max.y);
  const ImU32 tone = card.tier == 3 ? color(240, 220, 82) : card.tier == 2 ? color(223, 229, 234) : color(212, 154, 110);
  draw->AddRectFilled(min, max, color(16, 17, 18));
  // The picture: the player over their team's logo.
  const ImVec2 pic(min.x + side, min.y);
  draw->AddRectFilledMultiColor(pic, max, color(48, 52, 57), color(60, 64, 70), color(15, 17, 19), color(15, 17, 19));
  draw->PushClipRect(pic, max, true);
  const bool person = card.kind == hut_site::Kind::kPlayers;
  const bool mark = !card.team_name.empty();
  if (mark) {
    const float inset = person ? 0 : height * 0.1f;
    DrawMark(draw, drawer, card.team_picture, card.team_short, card.team_color, ImVec2(pic.x - (person ? width * 0.05f : 0), pic.y + inset),
             ImVec2(person ? pic.x + height : max.x, max.y - inset), alpha * (person ? 0.55f : 1));
  }
  if (person && !hut_pictures::Draw(draw, drawer, card.picture, ImVec2(pic.x + (width - side) * 0.16f, pic.y + height * 0.05f),
                                    ImVec2(max.x + width * 0.02f, max.y), hut_pictures::Fit::kBottom, alpha)) {
    const ImVec2 c(pic.x + (width - side) * 0.6f, min.y + height * 0.44f);
    draw->AddCircleFilled(c, height * 0.19f, color(107, 113, 120), 32);
    draw->AddEllipseFilled(ImVec2(c.x, max.y), ImVec2(height * 0.36f, height * 0.34f), color(107, 113, 120), 0, 40);
  } else if (!person && !mark) {
    std::string initials;
    for (size_t i = 0; i < card.name.size() && initials.size() < 2; ++i)
      if (!i || card.name[i - 1] == ' ') initials += card.name[i];
    DrawMark(draw, drawer, "", initials, 0xE1E1DB, ImVec2(pic.x, pic.y + height * 0.12f), ImVec2(max.x, max.y - height * 0.12f), alpha);
  }
  draw->PopClipRect();
  // The side: league, position, type and rating.
  draw->AddRectFilledMultiColor(min, middle, color(52, 55, 58), color(52, 55, 58), color(22, 24, 26), color(22, 24, 26));
  const rinkside::Fonts& fonts = rinkside::GetFonts();
  const float tiny = width * 0.085f, text = width * 0.105f, big = width * 0.17f;
  const std::string league = card.set == 2 ? "Legend" : card.set == 1 ? "Legacy" : card.league.substr(0, 4);
  if (!league.empty()) {
    draw->AddRectFilled(min, ImVec2(middle.x, min.y + tiny * 1.3f), color(233, 236, 238));
    const float fit = league.size() > 4 ? tiny * 0.8f : tiny;
    DrawFitted(draw, fonts.bold, fit, ImVec2(min.x + 1, min.y + (tiny * 1.3f - fit) * 0.45f), side - 2, 0.5f, color(21, 24, 27), league);
  }
  DrawFitted(draw, fonts.semibold, text, ImVec2(min.x, min.y + tiny * 1.55f), side, 0.5f, tone, PositionOf(card));
  DrawFitted(draw, fonts.semibold, text, ImVec2(min.x, min.y + tiny * 1.55f + text * 1.1f), side, 0.5f, tone, type);
  if (card.rating) DrawFitted(draw, fonts.semibold, big, ImVec2(min.x, max.y - big * 1.15f), side, 0.5f, tone, std::to_string(card.rating));
  draw->AddRect(min, max, color(5, 5, 5), 0, 0, std::max(1.0f, width * 0.012f));
}

namespace {
using hut_site::Auction;
using hut_site::Card;
using hut_site::Kind;
using hut_site::Site;
using rinkside::Px;

enum View { kMyTeam, kTeams, kAuctions, kPacks };

// What is open over the lists: a card of mine or another's, an auction, or a pack.
struct Open {
  enum What { kNothing, kCard, kAuction, kPack } what = kNothing;
  int id = 0;
  Card card;
  bool mine = false;
  // Selling and bidding
  bool quoted = false, sure = false, quick_sure = false, done = false;
  hut_site::Quote quote;
  int start = 0, price = 0, hours = 24, bid = 0;
  std::vector<hut_site::Pulled> pulled;
};

struct Page {
  std::string player;
  int view = kMyTeam;
  std::string team;  // on Teams: whose team is open
  Open open;
  int ticket = 0;
  enum Doing { kNone, kBid, kBuy, kOpen, kKeep, kQuote, kSell, kQuick, kRename } doing = kNone;
  std::string said;
  bool good = false;
  char find[48] = {}, name[32] = {}, abbr[8] = {};
  bool renaming = false;
  int kind = 0, sort = 0, shown = 40;
};
Page g_page;

void Start(Page::Doing doing, int ticket) {
  Page& p = g_page;
  p.good = false;
  p.said = ticket ? "" : "One moment: something else is still under way.";
  if (ticket) p.ticket = ticket, p.doing = doing;
}

void PutAway() { g_page.open = {}, g_page.said.clear(); }

void OpenCard(const Card& card, bool mine) {
  PutAway();
  g_page.open.what = Open::kCard, g_page.open.id = card.id, g_page.open.card = card, g_page.open.mine = mine;
}

int LeastBid(const Site& site, const Auction& a) {
  const int n = a.bid ? a.bid + site.me.bid_step : std::max(1, a.start);
  return a.buy > 0 ? std::min(n, a.buy) : n;
}

// The result of what was asked for last.
void TakeResult() {
  Page& p = g_page;
  hut_site::Result r;
  if (!p.ticket || !hut_site::Take(p.ticket, &r)) return;
  const auto doing = p.doing;
  p.ticket = 0, p.doing = Page::kNone;
  p.good = r.ok;
  if (!r.ok) {
    p.said = r.error;
    p.open.sure = p.open.quick_sure = false;
    return;
  }
  p.said.clear();
  switch (doing) {
    case Page::kBid: p.said = r.bought ? "It's yours. The card is in New Items." : "You have the highest bid."; p.open.done = r.bought, p.open.bid = 0; break;
    case Page::kBuy: p.said = "It's yours. The card is in New Items."; p.open.done = true; break;
    case Page::kOpen: p.open.pulled = std::move(r.pulled), p.open.sure = false; p.said = "The cards are in New Items."; break;
    case Page::kKeep: p.said = r.moved ? Many(r.moved, "card") + " sent to your collection." : "None of them could go: your collection has those cards already."; break;
    case Page::kSell: p.said = "It's up for auction."; p.open.done = true; break;
    case Page::kQuick: p.said = "Sold. You have " + Many(r.coins, "coin") + "."; p.open.done = true; break;
    case Page::kRename: p.said = "Your team has its new name."; p.renaming = false; break;
    case Page::kQuote: {
      const auto& q = p.open.quote = r.quote;
      p.open.quoted = true;
      const auto snap = [&](int n, int low) { return std::min(q.max, std::max(low, (n + q.step / 2) / q.step * q.step)); };
      const int going = q.average ? q.average : q.last;
      p.open.price = snap(going ? going : q.cheapest ? q.cheapest : q.min_buy * 2, q.min_buy);
      p.open.start = snap(p.open.price * 7 / 10, q.min);
      break;
    }
    default: break;
  }
}

void Said() {
  const Page& p = g_page;
  if (p.said.empty()) return;
  ImGui::PushStyleColor(ImGuiCol_Text, p.good ? rinkside::P().good : rinkside::P().bad);
  ImGui::TextWrapped("%s", p.said.c_str());
  ImGui::PopStyleColor();
}

std::string TimeLeft(int64_t ends) {
  const int64_t s = ends - int64_t(std::time(nullptr));
  if (s <= 0) return "Ending";
  if (s < 60) return std::to_string(s) + " s";
  if (s < 3600) return std::to_string(s / 60) + " min";
  if (s < 48 * 3600) return std::to_string(s / 3600) + " h " + std::to_string(s % 3600 / 60) + " min";
  return std::to_string(s / 86400) + " days";
}

// Cards in a grid; the one pressed, else null.
const Card* Grid(rex::ui::ImGuiDrawer* drawer, const std::vector<const Card*>& cards, int shown) {
  const float room = ImGui::GetContentRegionAvail().x, gap = Px(10), line = Px(14);
  const int columns = std::max(3, int((room + gap) / (Px(132) + gap))), count = std::min(int(cards.size()), shown);
  const float w = (room - gap * float(columns - 1)) / float(columns), h = w / kCardShape + 2.6f * line + gap;
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const ImRect visible = rinkside::CurrentWindow()->ClipRect;
  ImDrawList* d = ImGui::GetWindowDrawList();
  static const char* const kMarks[] = {"", "Up for auction", "New Items", "Trade Pile"};
  const Card* pressed = nullptr;
  for (int i = 0; i < count; ++i) {
    const Card& c = *cards[size_t(i)];
    const ImVec2 p(at.x + float(i % columns) * (w + gap), at.y + float(i / columns) * h);
    ImGui::PushID(i);
    bool lit = false;
    if (Hit("##card", p, ImVec2(p.x + w, p.y + h - gap), &lit)) pressed = &c;
    ImGui::PopID();
    if (p.y > visible.Max.y || p.y + h < visible.Min.y) continue;  // its picture isn't asked for either
    if (lit) d->AddRectFilled(ImVec2(p.x - Px(4), p.y - Px(4)), ImVec2(p.x + w + Px(4), p.y + h - gap + Px(2)), rinkside::U32(rinkside::P().ground3), Px(6));
    DrawWide(d, drawer, c, "", p, w);
    DrawFitted(d, rinkside::GetFonts().semibold, line, ImVec2(p.x, p.y + w / kCardShape + 2), w, 0, rinkside::U32(rinkside::P().ink), c.name);
    const std::string under = c.mark ? kMarks[std::clamp(c.mark, 0, 3)] : c.kind == Kind::kPlayers ? c.team_name : c.about;
    DrawFitted(d, rinkside::GetFonts().regular, line, ImVec2(p.x, p.y + w / kCardShape + 2 + line * 1.15f), w, 0, rinkside::U32(rinkside::P().ink3), under);
  }
  ImGui::SetCursorScreenPos(at);
  ImGui::Dummy(ImVec2(room, h * float((count + columns - 1) / columns)));
  return pressed;
}

void Collection(rex::ui::ImGuiDrawer* drawer, const Site& site, bool mine) {
  Page& p = g_page;
  const auto& cards = site.team.cards;
  rinkside::Section(mine ? "Collection" : "Cards");
  std::vector<const char*> names{"All cards"};
  std::vector<int> kinds{-1};
  for (int k = 0; k < hut_site::kKinds; ++k)
    if (std::any_of(cards.begin(), cards.end(), [&](const Card& c) { return int(c.kind) == k; })) names.push_back(hut_site::kKindNames[k]), kinds.push_back(k);
  if (p.kind >= int(kinds.size())) p.kind = 0;
  ImGui::SetNextItemWidth(Px(170));
  if (rinkside::Combo("##kind", &p.kind, names.data(), int(names.size()))) p.shown = 40;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(Px(250));
  if (ImGui::InputTextWithHint("##find", "Find a card or team", p.find, sizeof(p.find))) p.shown = 40;
  const std::string q = hut_site::Fold(p.find);
  std::vector<const Card*> list;
  for (const Card& c : cards)
    if ((kinds[size_t(p.kind)] < 0 || int(c.kind) == kinds[size_t(p.kind)]) && (q.empty() || c.text.find(q) != std::string::npos)) list.push_back(&c);
  std::sort(list.begin(), list.end(), [](const Card* a, const Card* b) { return hut_site::Better(*a, *b); });
  rinkside::Note(Many(int(list.size()), "card").c_str());
  if (const Card* c = Grid(drawer, list, p.shown)) return OpenCard(*c, mine);
  if (int(list.size()) > p.shown && rinkside::Button("Show more", rinkside::Kind::Line)) p.shown += 60;
}

void MyTeam(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  Page& p = g_page;
  const auto& me = site.me;
  if (!me.loaded) return rinkside::Note("Loading...");
  if (!me.club) return rinkside::Note("You have no Hockey Ultimate Team yet. Open it once in the game and give it a name: it shows up here.");
  ImGui::PushFont(rinkside::GetFonts().bold, Px(24));
  ImGui::TextUnformatted(me.team.c_str());
  ImGui::PopFont();
  rinkside::Note((Many(me.coins, "coin") + ", " + std::to_string(me.new_items) + " of " + std::to_string(me.new_items_max) + " in New Items").c_str());
  const bool free = !p.ticket;
  if (me.new_items && rinkside::Button("Send New Items to my collection", rinkside::Kind::Line, ImVec2(0, 0), free)) Start(Page::kKeep, hut_site::Keep(0));
  if (me.new_items) ImGui::SameLine();
  if (rinkside::Button(p.renaming ? "Keep the name" : "Rename team", rinkside::Kind::Ghost, ImVec2(0, 0), free)) {
    p.renaming = !p.renaming;
    std::snprintf(p.name, sizeof(p.name), "%s", me.team.c_str());
    std::snprintf(p.abbr, sizeof(p.abbr), "%s", me.abbr.c_str());
  }
  if (p.renaming) {
    ImGui::SetNextItemWidth(Px(250));
    ImGui::InputTextWithHint("##name", "Team name", p.name, sizeof(p.name));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(Px(90));
    ImGui::InputTextWithHint("##abbr", "ABC", p.abbr, sizeof(p.abbr), ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if (rinkside::Button("Save name", rinkside::Kind::Solid, ImVec2(0, ImGui::GetFrameHeight()), free && p.name[0] && p.abbr[0])) Start(Page::kRename, hut_site::Rename(p.name, p.abbr));
  }
  Said();
  ImGui::Dummy(ImVec2(0, Px(4)));
  if (site.lineup.loaded) {
    if (const int see = DrawLineup(drawer, site)) {
      const auto it = site.lineup.cards.find(see);
      if (it != site.lineup.cards.end()) return OpenCard(it->second.card, true);
    }
  } else {
    rinkside::Note("Loading your lineup...");
  }
  if (site.team.asked == p.player) Collection(drawer, site, true);
}

void Teams(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  Page& p = g_page;
  if (!p.team.empty()) {
    if (rinkside::Button("Back to all teams", rinkside::Kind::Line)) return void(p.team.clear());
    if (site.team.asked != p.team) return rinkside::Note("Loading...");
    if (site.team.missing) return rinkside::Note("This player has no team any more.");
    const auto& t = site.team;
    rinkside::Section(t.name.c_str());
    rinkside::Note((t.player + "'s team").c_str());
    std::vector<const Card*> lineup;
    for (const int i : t.lineup) lineup.push_back(&t.cards[size_t(i)]);
    for (const int i : t.scratches) lineup.push_back(&t.cards[size_t(i)]);
    if (t.coach >= 0) lineup.push_back(&t.cards[size_t(t.coach)]);
    const Card* c = nullptr;
    if (!lineup.empty()) {
      rinkside::Section("Lineup");
      ImGui::PushID("lineup");
      c = Grid(drawer, lineup, 40);
      ImGui::PopID();
    }
    if (c) return OpenCard(*c, false);
    return Collection(drawer, site, false);
  }
  if (!site.clubs_loaded) return rinkside::Note("Loading...");
  ImGui::SetNextItemWidth(Px(280));
  ImGui::InputTextWithHint("##find", "Find a team or player", p.find, sizeof(p.find));
  const std::string q = hut_site::Fold(p.find);
  if (!ImGui::BeginTable("##clubs", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) return;
  ImGui::TableSetupColumn("#");
  ImGui::TableSetupColumn("Team", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("Record");
  ImGui::TableSetupColumn("Win %");
  ImGui::TableSetupColumn("Lineup");
  ImGui::TableHeadersRow();
  int rank = 0;
  for (const auto& c : site.clubs) {
    ++rank;
    if (!q.empty() && hut_site::Fold(c.team + " " + c.player).find(q) == std::string::npos) continue;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    if (c.Played()) ImGui::Text("%d", rank);
    else ImGui::TextUnformatted("-");
    ImGui::TableNextColumn();
    ImGui::PushID(rank);
    if (ImGui::Selectable("##open", false, ImGuiSelectableFlags_SpanAllColumns)) p.team = c.player, p.find[0] = 0, p.kind = 0, p.shown = 40;
    ImGui::PopID();
    ImGui::SameLine();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float side = ImGui::GetTextLineHeight() * 1.3f;
    DrawMark(ImGui::GetWindowDrawList(), drawer, c.logo >= 0 ? "/hut-picture/teams/" + std::to_string(c.logo) + ".png" : "", c.abbr, 0xD6D6D0,
             ImVec2(at.x, at.y - side * 0.12f), ImVec2(at.x + side, at.y + side * 0.88f));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + side + Px(8));
    ImGui::Text("%s", c.team.c_str());
    ImGui::SameLine();
    ImGui::TextColored(rinkside::P().ink3, "%s", c.player.c_str());
    ImGui::TableNextColumn();
    ImGui::Text("%d-%d-%d", c.w, c.l, c.otl);
    ImGui::TableNextColumn();
    if (c.Played()) ImGui::Text("%d%%", 100 * c.w / (c.w + c.l + c.otl));
    else ImGui::TextUnformatted("-");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(c.lineup ? std::to_string(c.lineup).c_str() : "-");
  }
  ImGui::EndTable();
}

void Auctions(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  Page& p = g_page;
  if (!site.auctions_loaded) return rinkside::Note("Loading...");
  static const char* const kSorts[] = {"Ending soon", "Lowest price", "Best card"};
  std::vector<const char*> kinds{"All cards", "My bids", "My auctions"};
  for (const char* k : hut_site::kKindNames) kinds.push_back(k);
  p.kind = std::clamp(p.kind, 0, int(kinds.size()) - 1), p.sort = std::clamp(p.sort, 0, 2);
  ImGui::SetNextItemWidth(Px(160));
  if (rinkside::Combo("##kind", &p.kind, kinds.data(), int(kinds.size()))) p.shown = 40;
  ImGui::SameLine();
  ImGui::SetNextItemWidth(Px(160));
  rinkside::Combo("##sort", &p.sort, kSorts, 3);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
  if (ImGui::InputTextWithHint("##find", "Find a card or team", p.find, sizeof(p.find))) p.shown = 40;
  const auto& me = site.me;
  const auto bid_on = [&](int id) { return std::find_if(me.bids.begin(), me.bids.end(), [&](const auto& b) { return b.id == id; }); };
  const std::string q = hut_site::Fold(p.find);
  const int64_t now = int64_t(std::time(nullptr));
  std::vector<const Auction*> list;
  for (const Auction& a : site.auctions) {
    if (a.ends <= now || (!q.empty() && a.card.text.find(q) == std::string::npos)) continue;
    if (p.kind == 1 && bid_on(a.id) == me.bids.end()) continue;
    if (p.kind == 2 && std::find(me.listed.begin(), me.listed.end(), a.id) == me.listed.end()) continue;
    if (p.kind > 2 && int(a.card.kind) != p.kind - 3) continue;
    list.push_back(&a);
  }
  std::sort(list.begin(), list.end(), [&](const Auction* a, const Auction* b) {
    if (p.sort == 1 && a->Price() != b->Price()) return a->Price() < b->Price();
    if (p.sort == 2 && a->card.db != b->card.db) return hut_site::Better(a->card, b->card);
    return a->ends != b->ends ? a->ends < b->ends : a->id < b->id;
  });
  rinkside::Note((Many(int(list.size()), "auction") + (me.club ? ". You have " + Many(me.coins, "coin") + "." : ".")).c_str());
  ImDrawList* d = ImGui::GetWindowDrawList();
  const float room = ImGui::GetContentRegionAvail().x, card_w = Px(96), row = card_w / kCardShape + Px(12), text = Px(16);
  const ImVec2 top = ImGui::GetCursorScreenPos();
  const ImRect visible = rinkside::CurrentWindow()->ClipRect;
  const int count = std::min(int(list.size()), p.shown);
  const rinkside::Palette& pal = rinkside::P();
  for (int i = 0; i < count; ++i) {
    const Auction& a = *list[size_t(i)];
    const ImVec2 at(top.x, top.y + float(i) * row), end(at.x + room, at.y + row - Px(4));
    ImGui::PushID(a.id);
    bool lit = false;
    if (Hit("##auction", at, end, &lit)) {
      PutAway();
      p.open.what = Open::kAuction, p.open.id = a.id, p.open.card = a.card;
    }
    ImGui::PopID();
    if (at.y > visible.Max.y || end.y < visible.Min.y) continue;
    d->AddRectFilled(at, end, rinkside::U32(lit ? pal.ground3 : pal.ground2), Px(8));
    DrawWide(d, drawer, a.card, "", ImVec2(at.x + Px(6), at.y + Px(4)), card_w);
    const float x = at.x + card_w + Px(18), price = Px(150), when = Px(110), name = room - card_w - Px(30) - price - when, y = at.y + row / 2 - text * 1.25f;
    const auto cell = [&](float cx, float w, const std::string& a1, const std::string& a2, const ImVec4& c1) {
      DrawFitted(d, rinkside::GetFonts().semibold, text, ImVec2(cx, y), w - Px(8), 0, rinkside::U32(c1), a1);
      DrawFitted(d, rinkside::GetFonts().regular, text * 0.88f, ImVec2(cx, y + text * 1.25f), w - Px(8), 0, rinkside::U32(pal.ink3), a2);
    };
    cell(x, name, a.card.name, "from " + a.seller, pal.ink);
    const auto mine = bid_on(a.id);
    cell(x + name, price, Num(a.Price()) + (a.bids ? "" : " to start"), a.buy ? "Buy now " + Num(a.buy) : Many(a.bids, "bid"), pal.ink);
    cell(x + name + price, when, TimeLeft(a.ends), mine == me.bids.end() ? "" : mine->leading ? "Your bid leads" : "Outbid", a.ends - now < 300 ? pal.bad : pal.ink);
  }
  ImGui::SetCursorScreenPos(top);
  ImGui::Dummy(ImVec2(room, row * float(count)));
  if (int(list.size()) > count && rinkside::Button("Show more", rinkside::Kind::Line)) p.shown += 60;
}

void Packs(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  if (!site.packs_loaded) return rinkside::Note("Loading...");
  if (site.me.club)
    rinkside::Note(("You have " + Many(site.me.coins, "coin") + ". New Items holds " + std::to_string(site.me.new_items) + " of " + std::to_string(site.me.new_items_max) + " cards.").c_str());
  const float room = ImGui::GetContentRegionAvail().x, gap = Px(14), line = Px(15);
  const int columns = std::max(2, int((room + gap) / (Px(150) + gap)));
  const float w = (room - gap * float(columns - 1)) / float(columns), art = w * 1.25f, h = art + line * 3.2f + gap;
  const ImVec2 top = ImGui::GetCursorScreenPos();
  ImDrawList* d = ImGui::GetWindowDrawList();
  const rinkside::Palette& pal = rinkside::P();
  for (size_t i = 0; i < site.packs.size(); ++i) {
    const auto& pack = site.packs[i];
    const ImVec2 at(top.x + float(int(i) % columns) * (w + gap), top.y + float(int(i) / columns) * h);
    ImGui::PushID(pack.id);
    bool lit = false;
    if (Hit("##pack", at, ImVec2(at.x + w, at.y + h - gap), &lit)) {
      PutAway();
      g_page.open.what = Open::kPack, g_page.open.id = pack.id;
    }
    ImGui::PopID();
    d->AddRectFilled(at, ImVec2(at.x + w, at.y + h - gap), rinkside::U32(lit ? pal.ground3 : pal.ground2), Px(12));
    hut_pictures::Draw(d, drawer, "/hut-picture/packs/wrapper-" + std::to_string(pack.art) + ".png", ImVec2(at.x + Px(10), at.y + Px(10)), ImVec2(at.x + w - Px(10), at.y + art));
    DrawFitted(d, rinkside::GetFonts().semibold, line, ImVec2(at.x + Px(8), at.y + art + line * 0.4f), w - Px(16), 0.5f, rinkside::U32(pal.ink), pack.name);
    DrawFitted(d, rinkside::GetFonts().regular, line, ImVec2(at.x + Px(8), at.y + art + line * 1.6f), w - Px(16), 0.5f, rinkside::U32(pal.ink3), Many(pack.cost, "coin"));
  }
  ImGui::SetCursorScreenPos(top);
  ImGui::Dummy(ImVec2(room, h * float((int(site.packs.size()) + columns - 1) / columns)));
}

// --- What is open ---

void BigCard(rex::ui::ImGuiDrawer* drawer, const Card& c) {
  const float w = std::min(Px(300), ImGui::GetContentRegionAvail().x);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  DrawWide(ImGui::GetWindowDrawList(), drawer, c, "", at, w);
  ImGui::Dummy(ImVec2(w, w / kCardShape));
  rinkside::Section(c.name.c_str());
  std::string about = c.about;
  const auto add = [&](const std::string& s) { if (!s.empty()) about += (about.empty() ? "" : ", ") + s; };
  if (c.kind == Kind::kPlayers) add(PositionOf(c)), add("rated " + std::to_string(c.rating));
  add(c.tier == 3 ? "gold" : c.tier == 2 ? "silver" : "bronze");
  if (c.rare) add("rare");
  if (c.team_name != c.name) add(c.team_name);
  if (c.league != c.about) add(c.league);
  rinkside::Note(about.c_str());
}

// A coin amount: typed, or by steps.
void Amount(const char* id, const char* label, int* value, int step, int low, int high) {
  rinkside::Note(label);
  ImGui::SetNextItemWidth(Px(230));
  ImGui::InputInt(id, value, step, step * 10);
  if (ImGui::IsItemDeactivatedAfterEdit() || !ImGui::IsItemActive()) *value = std::clamp((*value + step / 2) / step * step, low, std::max(low, high));
}

void SellForm(const Site& site) {
  Page& p = g_page;
  Open& o = p.open;
  const bool free = !p.ticket;
  if (o.done || !o.mine || !site.me.club) return;
  if (o.card.mark == 1) return rinkside::Note("This card is up for auction.");
  if (o.card.mark == 2 && rinkside::Button("Send to my collection", rinkside::Kind::Line, ImVec2(0, 0), free)) return Start(Page::kKeep, hut_site::Keep(o.card.id));
  if (!o.quoted) {
    if (rinkside::Button("Sell this card", rinkside::Kind::Solid, ImVec2(0, 0), free)) Start(Page::kQuote, hut_site::AskQuote(o.card.id));
    return;
  }
  const auto& q = o.quote;
  if (!q.why.empty()) {
    ImGui::TextWrapped("%s", q.why.c_str());
  } else {
    rinkside::Section("Put it up for auction");
    std::string prices = q.average ? "Sells for about " + Num(q.average) + ". " : "";
    if (q.last) prices += "Last sold for " + Num(q.last) + ". ";
    prices += q.up ? std::to_string(q.up) + " up for auction now, from " + Num(q.cheapest) + "." : "None up for auction now.";
    rinkside::Note(prices.c_str());
    Amount("##start", "Starting price", &o.start, q.step, q.min, q.max);
    Amount("##price", "Buy Now price", &o.price, q.step, q.min_buy, q.max);
    std::vector<std::string> times;
    std::vector<const char*> names;
    int at = 0;
    for (const int h : q.hours) times.push_back(h < 48 ? std::to_string(h) + " h" : std::to_string(h / 24) + " days");
    for (size_t i = 0; i < times.size(); ++i) {
      names.push_back(times[i].c_str());
      if (q.hours[i] == o.hours) at = int(i);
    }
    if (!names.empty()) {
      rinkside::Note("Time");
      rinkside::Segmented("##hours", &at, names.data(), int(names.size()));
      o.hours = q.hours[size_t(at)];
    }
    if (o.price < o.start) rinkside::Note("The Buy Now price can't be under the starting price.");
    if (rinkside::Button("Put up for auction", rinkside::Kind::Solid, ImVec2(0, 0), free && o.price >= o.start)) Start(Page::kSell, hut_site::Sell(o.card.id, o.start, o.price, o.hours));
    rinkside::Note("It can't be taken back before the time is up. Unsold, it waits in your Trade Pile.");
  }
  if (!q.quick_why.empty()) return rinkside::Note(q.quick_why.c_str());
  const std::string label = o.quick_sure ? "Yes, quick sell for " + Many(q.quick, "coin") : "Quick sell for " + Many(q.quick, "coin");
  if (rinkside::Button((label + "##quick").c_str(), o.quick_sure ? rinkside::Kind::Danger : rinkside::Kind::Line, ImVec2(0, 0), free)) {
    if (o.quick_sure) Start(Page::kQuick, hut_site::QuickSell(o.card.id, q.quick));
    o.quick_sure = !o.quick_sure;
  }
  if (o.quick_sure) rinkside::Note("The game buys this card right away. It's gone for good.");
}

void AuctionForm(const Site& site) {
  Page& p = g_page;
  Open& o = p.open;
  if (o.done) return;
  const auto it = std::find_if(site.auctions.begin(), site.auctions.end(), [&](const Auction& a) { return a.id == o.id; });
  if (it == site.auctions.end() || it->ends <= int64_t(std::time(nullptr))) return rinkside::Note("This auction is over.");
  const Auction& a = *it;
  const auto& me = site.me;
  ImGui::Text("%s%s", Num(a.Price()).c_str(), a.bids ? (", " + Many(a.bids, "bid")).c_str() : " to start");
  rinkside::Note(("From " + a.seller + ", " + TimeLeft(a.ends) + " left").c_str());
  if (!me.club) return rinkside::Note("Open Hockey Ultimate Team once in the game to bid.");
  if (std::find(me.listed.begin(), me.listed.end(), a.id) != me.listed.end()) return rinkside::Note("This is your auction.");
  const auto mine = std::find_if(me.bids.begin(), me.bids.end(), [&](const auto& b) { return b.id == a.id; });
  const bool leading = mine != me.bids.end() && mine->leading, free = !p.ticket;
  if (mine != me.bids.end()) rinkside::Note(leading ? ("Your bid of " + Num(mine->bid) + " leads.").c_str() : ("You were outbid: you had " + Num(mine->bid) + ".").c_str());
  // The coins of a bid that leads are held already.
  const int can = me.coins + (leading ? mine->bid : 0), least = LeastBid(site, a);
  if (!(a.buy > 0 && least >= a.buy)) {
    if (o.bid < least) o.bid = least;
    ImGui::SetNextItemWidth(Px(230));
    ImGui::InputInt("##bid", &o.bid, me.bid_step, me.bid_step * 10);
    ImGui::SameLine();
    if (rinkside::Button("Bid", rinkside::Kind::Solid, ImVec2(Px(110), ImGui::GetFrameHeight()), free && !leading && o.bid >= least && o.bid <= can)) Start(Page::kBid, hut_site::Bid(a.id, o.bid, false));
    rinkside::Note((least > can ? "You need " + Num(least - can) + " more coins to bid." : Num(least) + " or more. You have " + Many(me.coins, "coin") + ".").c_str());
  }
  if (a.buy > 0) {
    const std::string label = can < a.buy ? "Buy now needs " + Num(a.buy - can) + " more coins" : (o.sure ? "Yes, buy it for " : "Buy now for ") + Num(a.buy);
    if (rinkside::Button((label + "##buy").c_str(), o.sure ? rinkside::Kind::Solid : rinkside::Kind::Line, ImVec2(0, 0), free && can >= a.buy)) {
      if (o.sure) Start(Page::kBuy, hut_site::Bid(a.id, a.buy, true));
      o.sure = !o.sure;
    }
  }
}

void PackForm(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  Page& p = g_page;
  Open& o = p.open;
  const auto it = std::find_if(site.packs.begin(), site.packs.end(), [&](const auto& x) { return x.id == o.id; });
  if (it == site.packs.end()) return rinkside::Note("The store doesn't have this pack any more.");
  const auto& pack = *it;
  const auto& me = site.me;
  const bool free = !p.ticket;
  rinkside::Section(pack.name.c_str());
  if (!o.pulled.empty()) {
    std::vector<const Card*> cards;
    int held = 0;
    for (auto i = o.pulled.rbegin(); i != o.pulled.rend(); ++i) cards.push_back(&i->card), held += i->held;
    Grid(drawer, cards, 100);
    if (held) rinkside::Note(("Your collection has " + Many(held, "of these card") + " already.").c_str());
    if (rinkside::Button("Send to my collection", rinkside::Kind::Line, ImVec2(0, 0), free)) return Start(Page::kKeep, hut_site::Keep(0));
    ImGui::SameLine();
  } else {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 size(Px(170), Px(212));
    hut_pictures::Draw(ImGui::GetWindowDrawList(), drawer, "/hut-picture/packs/wrapper-" + std::to_string(pack.art) + ".png", at, ImVec2(at.x + size.x, at.y + size.y));
    ImGui::Dummy(size);
    rinkside::Note(pack.about.c_str());
  }
  if (!me.club) return rinkside::Note("Open Hockey Ultimate Team once in the game to open packs.");
  if (p.doing == Page::kOpen) return rinkside::Note("Opening...");
  if (me.new_items + pack.cards > me.new_items_max) {
    rinkside::Note(("New Items holds " + std::to_string(me.new_items) + " of " + std::to_string(me.new_items_max) + " cards, too many for this pack.").c_str());
    if (o.pulled.empty() && rinkside::Button("Send them to my collection", rinkside::Kind::Line, ImVec2(0, 0), free)) Start(Page::kKeep, hut_site::Keep(0));
    return;
  }
  const std::string label = me.coins < pack.cost ? "Needs " + Num(pack.cost - me.coins) + " more coins" : (o.sure ? "Yes, open it for " : o.pulled.empty() ? "Open for " : "Open another for ") + Num(pack.cost);
  if (rinkside::Button((label + "##open").c_str(), o.sure ? rinkside::Kind::Solid : rinkside::Kind::Line, ImVec2(0, 0), free && me.coins >= pack.cost)) {
    if (o.sure) Start(Page::kOpen, hut_site::OpenPack(pack.id, pack.cost));
    o.sure = !o.sure;
  }
  rinkside::Note(("You have " + Many(me.coins, "coin") + ".").c_str());
}

void Opened(rex::ui::ImGuiDrawer* drawer, const Site& site) {
  Page& p = g_page;
  if (rinkside::Button("Back", rinkside::Kind::Line) || (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) return PutAway();
  ImGui::Dummy(ImVec2(0, Px(4)));
  if (p.open.what == Open::kPack) {
    PackForm(drawer, site);
  } else {
    BigCard(drawer, p.open.card);
    if (p.open.what == Open::kAuction) AuctionForm(site); else SellForm(site);
  }
  if (p.ticket) rinkside::Note("One moment...");
  Said();
}

}  // namespace
}  // namespace hut

void NhlEnhancementsDialog::DrawHutTab() {
  using namespace hut;
  auto& p = g_page;
  if (!nhl::account::Available()) {
    ImGui::TextWrapped("Sign in to the RinkSide launcher and start the game from it to see your Hockey Ultimate Team here.");
    return;
  }
  if (const std::string player = nhl::account::Username(); player != p.player) p = {}, p.player = player;
  static const char* const kViews[] = {"My Team", "Teams", "Auctions", "Packs"};
  if (rinkside::Segmented("##hut", &p.view, kViews, 4)) {
    PutAway();
    p.team.clear();
    p.find[0] = 0, p.kind = p.sort = 0, p.shown = 40;
  }
  ImGui::Dummy(ImVec2(0, rinkside::Px(4)));
  const bool team = p.view == kMyTeam || !p.team.empty();
  hut_site::Look(team ? hut_site::View::kTeam : p.view == kAuctions ? hut_site::View::kAuctions : p.view == kPacks ? hut_site::View::kPacks : hut_site::View::kTeams,
                 p.view == kMyTeam ? p.player : p.team);
  const auto site = hut_site::Get();
  if (!site->trouble.empty()) ImGui::TextColored(rinkside::P().bad, "%s", site->trouble.c_str());
  TakeResult();
  // A view of its own, so the list keeps its place while a card is open.
  ImGui::PushID(p.open.what != Open::kNothing ? 100 : p.view);
  if (p.open.what != Open::kNothing) {
    Opened(imgui_drawer(), *site);
  } else if (p.view == kMyTeam) {
    MyTeam(imgui_drawer(), *site);
  } else if (p.view == kTeams) {
    Teams(imgui_drawer(), *site);
  } else if (p.view == kAuctions) {
    Auctions(imgui_drawer(), *site);
  } else {
    Packs(imgui_drawer(), *site);
  }
  ImGui::PopID();
}

}  // namespace nhl::ui
