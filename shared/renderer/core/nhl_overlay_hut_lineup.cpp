// The F1 menu's HUT page: My Team on the ice, the website's editor (online/matchserver/web/hut-lineup.js) in the game. Drag a card
// where it goes, or press one and then its new place. The server makes each change by the game's rules and answers with the whole
// lineup, which is what is drawn; the game then reads it again (online/client/hut/hut_squad_reload.h).
#include "shared/renderer/core/nhl_overlay_hut.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

#include "online/client/profile/account.h"
#include "shared/renderer/core/rinkside_style.h"

namespace nhl::ui::hut {
namespace {
using hut_site::Card;
using hut_site::Kind;
using hut_site::Lineup;
using hut_site::LineupCard;
using rinkside::Px;

constexpr ImU32 kInk = IM_COL32(238, 241, 244, 255), kSoft = IM_COL32(169, 178, 187, 255), kLine = IM_COL32(255, 255, 255, 56);
constexpr ImU32 kGold = IM_COL32(240, 220, 82, 255), kGood = IM_COL32(126, 217, 87, 255), kBad = IM_COL32(255, 139, 128, 255);

// --- The pages: slots of the lines, by where they are on the ice (in % of it) ---
struct Spot {
  int slot;
  const char* name;
  float x, y;
};
struct Page {
  const char* name;
  std::vector<Spot> slots;
  int line = -1, pair = -1;  // a line whose chemistry and links are shown
  bool coach = false;
};

const std::vector<Page>& Pages() {
  static const std::vector<Page> pages = [] {
    const auto five = [](int n) {
      return std::vector<Spot>{{n, "LW", 17, 17}, {n + 1, "C", 50, 17}, {n + 2, "RW", 83, 17}, {n + 3, "LD", 29, 48}, {n + 4, "RD", 71, 48}};
    };
    const auto four = [](int n) { return std::vector<Spot>{{n, "F", 33, 22}, {n + 1, "F", 67, 22}, {n + 2, "LD", 29, 56}, {n + 3, "RD", 71, 56}}; };
    const auto three = [](int n) { return std::vector<Spot>{{n, "F", 50, 22}, {n + 1, "LD", 29, 56}, {n + 2, "RD", 71, 56}}; };
    std::vector<Page> p;
    static const char* const kLines[] = {"Line 1", "Line 2", "Line 3", "Line 4"};
    for (int n = 0; n < 4; ++n) {
      const int pair = n % 3, f = 3 * n, d = 12 + 2 * pair;
      p.push_back({kLines[n],
                   {{f, "LW", 17, 17}, {f + 1, "C", 50, 17}, {f + 2, "RW", 83, 17}, {d, "LD", 29, 48}, {d + 1, "RD", 71, 48}, {50, "G", 50, 82}, {51, "Backup", 83, 82}},
                   n, pair});
    }
    p.push_back({"Power play 1", five(18)});
    p.push_back({"Power play 2", five(23)});
    p.push_back({"4-man PP 1", four(28)});
    p.push_back({"4-man PP 2", four(32)});
    p.push_back({"Penalty kill 1", four(36)});
    p.push_back({"Penalty kill 2", four(40)});
    p.push_back({"3-man PK 1", three(44)});
    p.push_back({"3-man PK 2", three(47)});
    p.push_back({"Shootout", {{54, "Shooter 1", 17, 24}, {55, "Shooter 2", 50, 24}, {56, "Shooter 3", 83, 24}, {57, "Shooter 4", 33, 62}, {58, "Shooter 5", 67, 62}}});
    p.push_back({"Extra attackers", {{52, "First", 33, 40}, {53, "Second", 67, 40}}});
    p.push_back({"Coach", {}, -1, -1, true});
    return p;
  }();
  return pages;
}

// --- What is being done ---
struct From {
  int card = 0, slot = -1;
};
struct To {
  enum Where { kNone, kSlot, kPlace, kCoach, kOut } where = kNone;
  int n = 0;
  bool operator==(const To& o) const { return where == o.where && n == o.n; }
};
enum Filter { kAll = -1, kForwards = 10, kDefense = 11 };  // else a position

struct Edit {
  std::string player;  // whose lineup: another one starts afresh
  int page = 0;
  From picked;
  bool armed = false;  // the next press is where the picked card goes
  To target;           // or: an empty place, and the next card pressed goes there
  bool sure = false;   // Equip Best Team was pressed once
  std::string said, done;
  bool good = false;
  int ticket = 0;
  int filter = kAll, shown = 32;
  char find[48] = {};
  // Dragging
  From drag;
  ImVec2 grab{}, drag_size{};
  bool show_tray = false;
};
Edit g_edit;

struct Drop {
  To to;
  ImRect box;
};

bool GoalieSlot(int slot) { return slot == 50 || slot == 51; }
bool OnLines(int slot) { return slot < 18 || GoalieSlot(slot); }

const LineupCard* Find(const Lineup& l, int id) {
  const auto it = l.cards.find(id);
  return id && it != l.cards.end() ? &it->second : nullptr;
}

const char* TypeOf(const LineupCard& c) {
  static const char* const kTypes[] = {"", "DFD", "OFD", "EFD", "TWD", "GRN", "PLY", "SNP", "PWF", "TWF", "ENF"};
  static const char* const kStyles[] = {"STD", "HYB", "BUT"};
  if (c.type < 0) return "";
  if (c.card.sub_type == 5) return c.type < int(std::size(kStyles)) ? kStyles[c.type] : "";
  return c.card.sub_type < 5 && c.type < int(std::size(kTypes)) ? kTypes[c.type] : "";
}

// Why `from` can't go to `to`: "" when it can, "same" when nothing would change. The server has the last word.
std::string Wont(const Lineup& l, const From& from, const To& to) {
  const LineupCard* c = Find(l, from.card);
  if (!c) return "same";
  const bool goalie = c->card.sub_type == 5, coach = c->card.kind == Kind::kCoaches;
  const int place = l.PlaceOf(from.card);
  if (to.where == To::kOut) return place >= 0 || l.coach == from.card ? "" : "same";
  if (to.where == To::kCoach) return !coach ? "Only a coach goes there." : l.coach == from.card ? "same" : "";
  if (coach) return "A coach goes behind the bench.";
  if (to.where == To::kSlot) {
    if (from.slot == to.n || l.At(to.n) == from.card) return "same";
    if (goalie != GoalieSlot(to.n)) return goalie ? "A goalie can't play there." : "Only a goalie can play there.";
    if (!OnLines(to.n) && (place < 0 || place >= 20)) return "Put this player in lines 1 to 4 first.";
    return "";
  }
  const LineupCard* there = Find(l, l.places[size_t(to.n)]);
  if (there && there->card.id == from.card) return "same";
  if (there && place >= 0 && place < 20 && (there->card.sub_type == 5) != goalie) return "A goalie and a skater can't change places.";
  return "";
}

void Change(const char* op, int a, int b, std::string done) {
  Edit& e = g_edit;
  e.ticket = hut_site::Dress(op, a, b);
  e.done = std::move(done);
  e.said = e.ticket ? "" : "One moment: something else is still being saved.";
  e.good = false;
}

void Move(const Lineup& l, const From& from, const To& to) {
  Edit& e = g_edit;
  e.armed = e.sure = false;
  e.target = {};
  const std::string why = Wont(l, from, to);
  if (why == "same") return;
  if (!why.empty()) {
    e.said = why, e.good = false;
    return;
  }
  const LineupCard& c = *Find(l, from.card);
  const std::string& who = c.card.name;
  e.picked = {from.card, to.where == To::kSlot ? to.n : -1};
  if (to.where == To::kOut) {
    if (c.card.kind == Kind::kCoaches) return Change("coach", 0, 0, who + " is back in your collection.");
    return Change("remove", 0, from.card, who + " is out of the lineup.");
  }
  if (to.where == To::kCoach) return Change("coach", 0, from.card, who + " is your coach.");
  if (to.where == To::kPlace) return Change("reserve", to.n, from.card, who + " is a reserve.");
  if (from.slot >= 0 && OnLines(from.slot) && OnLines(to.n)) return Change("swap", from.slot, to.n, who + " changed places.");
  Change("put", to.n, from.card, who + " is in the lineup.");
}

// The collection shows who can take the place.
void Aim(const Lineup& l, const To& to) {
  Edit& e = g_edit;
  e.armed = false;
  if (to.where == To::kSlot && !OnLines(to.n)) {
    e.target = {};
    e.said = "Pick somebody from lines 1 to 4: press the player, then Move or swap.", e.good = false;
    return;
  }
  e.target = to;
  e.filter = kAll;
  if (const LineupCard* c = Find(l, to.where == To::kSlot ? l.At(to.n) : to.where == To::kPlace ? l.places[size_t(to.n)] : 0)) {
    e.filter = c->card.sub_type;
  } else if (to.where == To::kSlot) {
    static constexpr int kForward[] = {1, 0, 2};  // LW, C, RW
    e.filter = GoalieSlot(to.n) ? 5 : to.n < 12 ? kForward[to.n % 3] : 3 + to.n % 2;
  }
  e.find[0] = 0;
  e.shown = 32;
  e.show_tray = true;
}

void Press(const Lineup& l, const From& from, const To& to) {
  Edit& e = g_edit;
  if (e.ticket) return;
  e.said.clear();
  e.sure = false;
  if (e.armed && to.where != To::kNone) return Move(l, e.picked, to);
  if (e.target.where != To::kNone && from.card && to.where == To::kNone) return Move(l, from, e.target);
  if (from.card) {
    e.picked = from, e.armed = false, e.target = {};
    return;
  }
  e.picked = {};
  Aim(l, to);
}

// --- Drawing ---

struct Draw {
  rex::ui::ImGuiDrawer* drawer;
  const Lineup& lineup;
  std::vector<Drop> drops;

  void Flag(ImDrawList* d, const LineupCard& c, ImVec2 at, float width) const {
    const std::string text = c.hurt > 0 ? "Injured, " + Many(c.hurt, "game") : c.card.kind == Kind::kPlayers && c.uses <= 0 ? "No contracts" : "";
    if (text.empty()) return;
    const float size = std::max(width * 0.095f, Px(10)), h = size * 1.3f, left = at.x + width * 0.27f, bottom = at.y + width / kCardShape;
    d->AddRectFilled(ImVec2(left, bottom - h), ImVec2(at.x + width, bottom), rinkside::U32(rinkside::Rgb(0xC8102E)));
    DrawFitted(d, rinkside::GetFonts().bold, size, ImVec2(left + 2, bottom - h + size * 0.12f), at.x + width - left - 4, 0.5f, ImGui::GetColorU32(IM_COL32_WHITE), text);
  }

  // A place (to) and its card, or a card of the collection (to: none).
  void Box(const char* id, const To& to, int slot, int card, const char* name, ImVec2 at, float width, bool on_ice) {
    Edit& e = g_edit;
    const LineupCard* c = Find(lineup, card);
    const ImRect box(at, ImVec2(at.x + width, at.y + width / kCardShape));
    if (to.where != To::kNone) drops.push_back({to, box});
    ImDrawList* d = ImGui::GetWindowDrawList();
    bool lit = false, held = false;
    const bool pressed = Hit(id, box.Min, box.Max, &lit, &held);
    const From from{c ? card : 0, slot};
    const bool dragging = e.drag.card != 0;
    if (held && c && !dragging && !e.ticket && ImGui::GetCurrentContext()->ActiveIdSource == ImGuiInputSource_Mouse && ImGui::IsMouseDragging(0, Px(6))) {
      e.drag = from;
      e.drag_size = box.GetSize();
      e.grab = ImVec2(ImGui::GetIO().MouseClickedPos[0].x - box.Min.x, ImGui::GetIO().MouseClickedPos[0].y - box.Min.y);
      e.armed = e.sure = false;
      e.target = {};
      e.said.clear();
    }
    const std::string why = dragging && to.where != To::kNone ? Wont(lineup, e.drag, to) : "";
    const float alpha = dragging && c && e.drag.card == card && e.drag.slot == slot ? 0.35f : dragging && !why.empty() && why != "same" ? 0.4f : 1.0f;
    if (c) {
      DrawWide(d, drawer, c->card, TypeOf(*c), box.Min, width, alpha);
      Flag(d, *c, box.Min, width);
      if (lit && !dragging) d->AddRectFilled(box.Min, box.Max, ImGui::GetColorU32(IM_COL32(255, 255, 255, 26)));
    } else {
      const ImU32 edge = on_ice ? IM_COL32(20, 23, 26, 130) : kLine, ink = on_ice ? IM_COL32(44, 50, 56, 255) : kSoft;
      d->AddRectFilled(box.Min, box.Max, ImGui::GetColorU32(on_ice ? IM_COL32(20, 23, 26, lit ? 70 : 40) : IM_COL32(255, 255, 255, lit ? 34 : 13)), Px(3));
      d->AddRect(box.Min, box.Max, ImGui::GetColorU32(edge), Px(3), 0, Px(1.5f));
      const float size = std::clamp(width * 0.13f, Px(10), Px(15));
      DrawFitted(d, rinkside::GetFonts().bold, size * 1.5f, ImVec2(box.Min.x, box.GetCenter().y - size * 1.7f), width, 0.5f, ImGui::GetColorU32(ink), "+");
      DrawFitted(d, rinkside::GetFonts().semibold, size, ImVec2(box.Min.x, box.GetCenter().y + size * 0.1f), width, 0.5f, ImGui::GetColorU32(ink), name);
    }
    const bool over = dragging && to.where != To::kNone && box.Contains(ImGui::GetIO().MousePos);
    if (dragging && why.empty() && to.where != To::kNone) d->AddRect(box.Min, box.Max, ImGui::GetColorU32(IM_COL32(99, 193, 63, 255)), Px(3), 0, Px(2));
    if (!dragging && ((c && e.picked.card == card) || (to.where != To::kNone && e.target == to)) || over) {
      const ImVec2 out(Px(4), Px(4));
      d->AddRect(ImVec2(box.Min.x - out.x, box.Min.y - out.y), ImVec2(box.Max.x + out.x, box.Max.y + out.y), ImGui::GetColorU32(on_ice ? IM_COL32(20, 23, 26, 255) : IM_COL32_WHITE), Px(4), 0, Px(3));
    }
    if (pressed && !dragging) Press(lineup, from, to);
  }

  void Bar(const char* name, int value) const {
    ImGui::PushFont(rinkside::GetFonts().semibold, Px(15));
    ImGui::TextUnformatted(name);
    ImGui::PopFont();
    const float w = ImGui::GetContentRegionAvail().x - Px(34), h = Px(9);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float y = at.y + (ImGui::GetFontSize() - h) / 2;
    d->AddRectFilled(ImVec2(at.x, y), ImVec2(at.x + w, y + h), ImGui::GetColorU32(IM_COL32(42, 48, 70, 255)), h / 2);
    if (value > 0) d->AddRectFilled(ImVec2(at.x, y), ImVec2(at.x + std::max(h, w * float(std::min(value, 100)) / 100), y + h), ImGui::GetColorU32(kInk), h / 2);
    DrawFitted(d, rinkside::GetFonts().semibold, ImGui::GetFontSize(), ImVec2(at.x + w, at.y), Px(34), 1, ImGui::GetColorU32(kInk), std::to_string(value));
    ImGui::Dummy(ImVec2(w, ImGui::GetFontSize()));
  }

  // The game's stars for a star rating: half a star for every three points above 60 (sub_82F7AAE0).
  void Stars(int rating) const {
    const float n = std::clamp(float((rating - 60) / 3) / 2, 0.0f, 5.0f), r = Px(10), gap = Px(5), all = 5 * 2 * r + 4 * gap;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - all) / 2));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* d = ImGui::GetWindowDrawList();
    for (int i = 0; i < 5; ++i) {
      const ImVec2 c(at.x + r + float(i) * (2 * r + gap), at.y + r);
      ImVec2 points[10];
      for (int k = 0; k < 10; ++k) {
        const float a = -IM_PI / 2 + float(k) * IM_PI / 5, s = k % 2 ? r * 0.45f : r;
        points[k] = ImVec2(c.x + std::cos(a) * s, c.y + std::sin(a) * s);
      }
      d->AddConcavePolyFilled(points, 10, ImGui::GetColorU32(IM_COL32(255, 255, 255, 56)));
      if (const float part = std::clamp(n - float(i), 0.0f, 1.0f); part > 0) {
        d->PushClipRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x - r + 2 * r * part, c.y + r), true);
        d->AddConcavePolyFilled(points, 10, ImGui::GetColorU32(IM_COL32_WHITE));
        d->PopClipRect();
      }
    }
    ImGui::Dummy(ImVec2(all, 2 * r));
  }

  void Ice(const Page& page, ImVec2 at, ImVec2 size) {
    ImDrawList* d = ImGui::GetWindowDrawList();
    const auto p = [&](float x, float y) { return ImVec2(at.x + size.x * x / 100, at.y + size.y * y / 100); };
    const ImVec2 end(at.x + size.x, at.y + size.y);
    const float round = size.x * 0.09f;
    d->AddRectFilled(ImVec2(at.x - Px(5), at.y - Px(5)), ImVec2(end.x + Px(5), end.y + Px(5)), ImGui::GetColorU32(IM_COL32(48, 53, 59, 255)), round + Px(5));
    d->AddRectFilled(at, end, ImGui::GetColorU32(IM_COL32(236, 240, 243, 255)), round);
    const ImU32 red = ImGui::GetColorU32(IM_COL32(176, 24, 48, 140)), blue = ImGui::GetColorU32(IM_COL32(40, 74, 160, 153));
    d->AddLine(p(0, 13), p(100, 13), red, Px(2));
    d->AddLine(p(3, 95), p(97, 95), red, Px(2));
    d->AddLine(p(0, 34), p(100, 34), blue, Px(5));
    for (const float x : {17.0f, 83.0f}) d->AddEllipse(p(x, 73), ImVec2(size.x * 0.13f, size.y * 0.15f), red, 0, 48, Px(2));
    d->AddRectFilled(p(42, 89), p(58, 95), ImGui::GetColorU32(IM_COL32(120, 190, 225, 140)));
    d->AddRect(p(42, 89), p(58, 95), red, 0, 0, Px(2));
    if (page.line >= 0) {
      // LW-C, C-RW and LW-RW, then the pair and each of it to the goalie; under the cards.
      static constexpr ImU32 kLinks[] = {0, IM_COL32(224, 64, 47, 255), IM_COL32(242, 214, 47, 255), IM_COL32(95, 209, 54, 255)};
      const auto link = [&](int kind, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 e) {
        if (kind < 1 || kind > 3) return;
        d->AddBezierCubic(a, b, c, e, ImGui::GetColorU32(IM_COL32(40, 40, 30, 128)), Px(9), 24);
        d->AddBezierCubic(a, b, c, e, ImGui::GetColorU32(kLinks[kind]), Px(7), 24);
      };
      const auto& f = lineup.links[size_t(page.line)];
      const auto& b = lineup.links[size_t(4 + page.pair)];
      link(f[2], p(17, 22), p(30, 37), p(70, 37), p(83, 22));
      link(f[0], p(17, 17), p(28, 17), p(39, 17), p(50, 17));
      link(f[1], p(50, 17), p(61, 17), p(72, 17), p(83, 17));
      link(b[1], p(29, 50), p(47, 54), p(49, 62), p(49, 80));
      link(b[2], p(71, 50), p(53, 54), p(51, 62), p(51, 80));
      link(b[0], p(29, 48), p(43, 48), p(57, 48), p(71, 48));
    }
    const float w = size.x * 0.27f;
    const auto spot = [&](const To& to, int slot, int card, const char* name, float x, float y) {
      const ImVec2 c = p(x, y);
      ImGui::PushID(slot);
      Box("##slot", to, slot, card, name, ImVec2(c.x - w / 2, c.y - w / kCardShape / 2), w, true);
      ImGui::PopID();
    };
    if (page.coach) spot({To::kCoach, 0}, -1, lineup.coach, "Coach", 50, 45);
    for (const Spot& s : page.slots) spot({To::kSlot, s.slot}, s.slot, lineup.At(s.slot), s.name, s.x, s.y);
  }

  // The picked card: its ratings and what can be done. The id to look at, or 0.
  int Info() {
    Edit& e = g_edit;
    const LineupCard* c = Find(lineup, e.picked.card);
    const auto head = [](const char* text) {
      ImGui::PushFont(rinkside::GetFonts().semibold, Px(16));
      ImGui::TextUnformatted(text);
      ImGui::PopFont();
    };
    if (!c) {
      head("Player info");
      rinkside::Note("Press a player to see their ratings and what you can do. Drag a card to move it, or from your collection onto the ice.");
      return 0;
    }
    int see = 0;
    const bool coach = c->card.kind == Kind::kCoaches, goalie = c->card.sub_type == 5;
    const int place = lineup.PlaceOf(c->card.id);
    head(coach ? "Coach" : "Player info");
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    DrawWide(ImGui::GetWindowDrawList(), drawer, c->card, TypeOf(*c), at, w);
    Flag(ImGui::GetWindowDrawList(), *c, at, w);
    ImGui::Dummy(ImVec2(w, w / kCardShape));
    ImGui::PushFont(rinkside::GetFonts().bold, Px(17));
    ImGui::TextWrapped("%s", c->card.name.c_str());
    ImGui::PopFont();
    if (!coach) {
      static const char* const kSkater[] = {"SKT", "SHT", "HND", "CHK", "DEF"};
      static const char* const kGoalie[] = {"HGH", "LOW", "QCK", "POS", "RBC"};
      for (size_t i = 0; i < 5; ++i) {
        const int up = lineup.boosts[(goalie ? 5 : 0) + i] + c->training[i];
        ImGui::Text("%d", c->attrs[i]);
        ImGui::SameLine(Px(34));
        ImGui::TextColored(ImColor(kGold), "%s", (goalie ? kGoalie : kSkater)[i]);
        if (up) {
          ImGui::SameLine(Px(88));
          ImGui::TextColored(ImColor(up > 0 ? kGood : kBad), "%+d", up);
        }
      }
      rinkside::Note(("Salary " + Num(c->salary) + ", " + Many(c->uses, "contract") + " left").c_str());
    }
    const bool free = !e.ticket;
    const ImVec2 wide(w, 0);
    const auto act = [&](const char* label, rinkside::Kind kind) { return rinkside::Button(label, kind, wide, free); };
    if (e.armed) {
      rinkside::Note(("Now press where " + c->card.name + " goes.").c_str());
      if (act("Cancel", rinkside::Kind::Line)) e.armed = false;
    } else if (coach) {
      if (lineup.coach == c->card.id) {
        if (act("Remove coach", rinkside::Kind::Line)) Move(lineup, e.picked, {To::kOut, 0});
      } else if (act("Make coach", rinkside::Kind::Solid)) {
        Move(lineup, e.picked, {To::kCoach, 0});
      }
    } else {
      if (act(place >= 0 ? "Move or swap" : "Put in lineup", rinkside::Kind::Solid)) e.armed = true, e.said.clear();
      if (place >= 0) {
        if (act("Replace", rinkside::Kind::Line)) {
          To to{To::kPlace, place};
          if (place < 20) {
            to = {};
            for (int s = 0; s < int(lineup.lines.size()); ++s)
              if (OnLines(s) && lineup.lines[size_t(s)] == place) {
                to = {To::kSlot, s};
                break;
              }
          }
          if (to.where != To::kNone) Aim(lineup, to);
        }
        const auto empty = std::find(lineup.places.begin() + 20, lineup.places.end(), 0);
        if (place < 20 && empty != lineup.places.end() && act("To reserves", rinkside::Kind::Line))
          Move(lineup, e.picked, {To::kPlace, int(empty - lineup.places.begin())});
        if (act("Remove", rinkside::Kind::Line)) Move(lineup, e.picked, {To::kOut, 0});
      }
    }
    if (act("See or sell", rinkside::Kind::Line)) see = c->card.id;
    return see;
  }

  void Reserves() {
    ImGui::PushFont(rinkside::GetFonts().semibold, Px(17));
    ImGui::TextUnformatted("Reserves");
    ImGui::PopFont();
    const int columns = ImGui::GetContentRegionAvail().x > Px(760) ? 10 : 5;
    const float gap = Px(7), w = (ImGui::GetContentRegionAvail().x - gap * float(columns - 1)) / float(columns), h = w / kCardShape + gap;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    for (int i = 0; i < 10; ++i) {
      ImGui::PushID(i);
      Box("##reserve", {To::kPlace, 20 + i}, -1, lineup.places[size_t(20 + i)], ("Reserve " + std::to_string(i + 1)).c_str(),
          ImVec2(at.x + float(i % columns) * (w + gap), at.y + float(i / columns) * h), w, false);
      ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, h * float((9 / columns) + 1)));
  }

  void Tray(bool coach) {
    Edit& e = g_edit;
    ImGui::PushFont(rinkside::GetFonts().semibold, Px(17));
    ImGui::TextUnformatted(coach ? "Your coaches" : "Not in your lineup");
    ImGui::PopFont();
    if (e.show_tray) {
      ImGui::SetScrollHereY(0.45f);
      e.show_tray = false;
    }
    if (!coach) {
      static const char* const kNames[] = {"All positions", "Forwards", "C", "LW", "RW", "Defense", "LD", "RD", "Goalies"};
      static constexpr int kValues[] = {kAll, kForwards, 0, 1, 2, kDefense, 3, 4, 5};
      int at = int(std::find(std::begin(kValues), std::end(kValues), e.filter) - std::begin(kValues));
      if (at >= int(std::size(kValues))) at = 0;
      ImGui::SetNextItemWidth(Px(170));
      if (rinkside::Combo("##position", &at, kNames, int(std::size(kNames)))) e.filter = kValues[at], e.shown = 32;
      ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(std::min(Px(260), ImGui::GetContentRegionAvail().x));
    if (ImGui::InputTextWithHint("##find", "Find a player or team", e.find, sizeof(e.find))) e.shown = 32;
    const std::string q = hut_site::Fold(e.find);
    std::vector<const LineupCard*> all;
    for (const auto& [id, c] : lineup.cards) {
      const int pos = c.card.sub_type;
      if (coach ? c.card.kind != Kind::kCoaches || id == lineup.coach : c.card.kind != Kind::kPlayers || lineup.PlaceOf(id) >= 0) continue;
      if (!q.empty() && c.card.text.find(q) == std::string::npos) continue;
      if (!coach && e.filter != kAll && (e.filter == kForwards ? pos > 2 : e.filter == kDefense ? pos != 3 && pos != 4 : pos != e.filter)) continue;
      all.push_back(&c);
    }
    std::sort(all.begin(), all.end(), [](const LineupCard* a, const LineupCard* b) { return hut_site::Better(a->card, b->card); });
    if (all.empty()) {
      rinkside::Note(!q.empty() || e.filter != kAll ? "No card matches." : coach ? "You have no other coach." : "Everybody you have is in the lineup.");
      return;
    }
    const float room = ImGui::GetContentRegionAvail().x, gap = Px(9);
    const int columns = std::max(3, int((room + gap) / (Px(118) + gap))), count = std::min(int(all.size()), e.shown);
    const float w = (room - gap * float(columns - 1)) / float(columns), name = Px(13), h = w / kCardShape + name * 1.5f + gap;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    for (int i = 0; i < count; ++i) {
      const LineupCard& c = *all[size_t(i)];
      const ImVec2 p(at.x + float(i % columns) * (w + gap), at.y + float(i / columns) * h);
      ImGui::PushID(c.card.id);
      Box("##card", {}, -1, c.card.id, "", p, w, false);
      ImGui::PopID();
      DrawFitted(ImGui::GetWindowDrawList(), rinkside::GetFonts().regular, name, ImVec2(p.x, p.y + w / kCardShape + 2), w, 0, ImGui::GetColorU32(kInk), c.card.last.empty() ? c.card.name : c.card.last);
    }
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(room, h * float((count + columns - 1) / columns)));
    if (int(all.size()) > count && rinkside::Button(("Show more (" + Num(int(all.size()) - count) + ")").c_str(), rinkside::Kind::Line)) e.shown += 48;
  }

  // The card under the pointer, and where it is let go.
  void Dragging(const ImRect& out) {
    Edit& e = g_edit;
    if (!e.drag.card) return;
    const ImGuiIO& io = ImGui::GetIO();
    const LineupCard* c = Find(lineup, e.drag.card);
    if (!c || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      e.drag = {};
      ImGui::ClearActiveID();
      return;
    }
    // Near the top or bottom the page scrolls along.
    const ImGuiWindow* window = rinkside::CurrentWindow();
    const float edge = Px(50), over = std::max(0.0f, edge - (io.MousePos.y - window->InnerRect.Min.y)), under = std::max(0.0f, edge - (window->InnerRect.Max.y - io.MousePos.y));
    if (over || under) ImGui::SetScrollY(ImGui::GetScrollY() + (under - over) * 10 * io.DeltaTime);
    if (io.MouseDown[0]) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      DrawWide(ImGui::GetForegroundDrawList(), drawer, c->card, TypeOf(*c), ImVec2(io.MousePos.x - e.grab.x, io.MousePos.y - e.grab.y), e.drag_size.x, 0.93f);
      return;
    }
    const From from = e.drag;
    e.drag = {};
    for (const Drop& d : drops)
      if (d.box.Contains(io.MousePos)) return Move(lineup, from, d.to);
    if (out.Contains(io.MousePos)) Move(lineup, from, {To::kOut, 0});
  }
};
}  // namespace

int DrawLineup(rex::ui::ImGuiDrawer* drawer, const hut_site::Site& site) {
  Edit& e = g_edit;
  if (const std::string player = account::Username(); player != e.player) e = {}, e.player = player;
  const Lineup& l = site.lineup;
  if (hut_site::Result r; e.ticket && hut_site::Take(e.ticket, &r)) {
    e.ticket = 0;
    e.good = r.ok;
    e.said = r.ok ? e.done : r.error;
  }
  if (!Find(l, e.picked.card)) e.picked = {}, e.armed = false;

  // The game's lineup screen is dark in both of the menu's themes.
  const bool dark = rinkside::DarkFlag();
  rinkside::SetDark(true);
  const rinkside::Palette& pal = rinkside::P();
  ImGui::PushStyleColor(ImGuiCol_Text, kInk);
  ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.paper);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.106f, 0.125f, 0.145f, 1));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, pal.ground3);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, pal.ground3);
  ImGui::PushStyleColor(ImGuiCol_Header, pal.ground3);
  ImGui::PushStyleColor(ImGuiCol_NavCursor, pal.ink);

  ImDrawList* d = ImGui::GetWindowDrawList();
  ImDrawListSplitter behind;
  behind.Split(d, 2);
  behind.SetCurrentChannel(d, 1);
  const ImVec2 top = ImGui::GetCursorScreenPos();
  const float width = ImGui::GetContentRegionAvail().x, pad = Px(14);
  ImGui::SetCursorScreenPos(ImVec2(top.x + pad, top.y + pad));
  ImGui::BeginGroup();
  const float inner = width - 2 * pad;
  ImGui::PushItemWidth(inner);
  // Everything below lays itself out by the room left in the window: keep the margin on the right.
  ImGuiWindow* window = rinkside::CurrentWindow();
  const ImRect work = window->WorkRect, content = window->ContentRegionRect;
  window->WorkRect.Max.x = window->ContentRegionRect.Max.x = top.x + width - pad;

  Draw draw{drawer, l, {}};
  const auto& pages = Pages();
  const Page& page = pages[size_t(e.page)];
  int see = 0;

  // Line 1 to the coach.
  const auto turn = [&](int n) {
    e.page = (n + int(pages.size())) % int(pages.size());
    e.target = {};
    const LineupCard* c = Find(l, e.picked.card);
    if (c && (c->card.kind == Kind::kCoaches) != pages[size_t(e.page)].coach) e.picked = {}, e.armed = false;
  };
  const float bar = Px(210) + 2 * Px(48) + 2 * ImGui::GetStyle().ItemSpacing.x;
  ImGui::SetCursorScreenPos(ImVec2(top.x + (width - bar) / 2, ImGui::GetCursorScreenPos().y));
  if (rinkside::Button("<##line", rinkside::Kind::Line, ImVec2(Px(48), ImGui::GetFrameHeight()))) turn(e.page - 1);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(Px(210));
  std::vector<const char*> names;
  for (const Page& p : pages) names.push_back(p.name);
  int chosen = e.page;
  if (rinkside::Combo("##page", &chosen, names.data(), int(names.size()))) turn(chosen);
  ImGui::SameLine();
  if (rinkside::Button(">##line", rinkside::Kind::Line, ImVec2(Px(48), ImGui::GetFrameHeight()))) turn(e.page + 1);

  // The team, the ice, the player; in a narrow menu the ice comes first.
  const float gap = Px(14), side = Px(172);
  const bool narrow = inner < Px(700);
  const float room = narrow ? inner - Px(12) : inner - 2 * side - 2 * gap - Px(12);
  // A whole line is in sight at once.
  const float ice_w = std::min(room, std::max(Px(400), (window->InnerRect.GetHeight() - Px(80)) / 0.86f));
  const ImVec2 at(top.x + pad, ImGui::GetCursorScreenPos().y + Px(8));
  const ImVec2 ice(at.x + (narrow ? 0 : side + gap) + Px(6) + (room - ice_w) / 2, at.y + Px(6)), ice_size(ice_w, ice_w * 0.86f);
  draw.Ice(page, ice, ice_size);
  float bottom = ice.y + ice_size.y + Px(6);
  const float sides_y = narrow ? bottom + gap : at.y, side_w = narrow ? (inner - gap) / 2 : side;
  const auto panel = [&](const char* id, float x, auto&& body) {
    ImGui::SetCursorScreenPos(ImVec2(x, sides_y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(58, 67, 77, 150));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(11), Px(12)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(5));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(6), Px(6)));
    ImGui::BeginChild(id, ImVec2(side_w, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    body();
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    bottom = std::max(bottom, ImGui::GetItemRectMax().y);
  };
  panel("##team", at.x, [&] {
    const float w = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* mine = ImGui::GetWindowDrawList();
    DrawFitted(mine, rinkside::GetFonts().semibold, Px(20), p, w, 0.5f, ImGui::GetColorU32(kInk), site.me.team);
    ImGui::Dummy(ImVec2(w, Px(24)));
    p = ImGui::GetCursorScreenPos();
    const float mark = Px(74);
    DrawMark(mine, drawer, site.me.logo >= 0 ? "/hut-picture/teams/" + std::to_string(site.me.logo) + ".png" : "", site.me.abbr, 0x3A3A37,
             ImVec2(p.x + (w - mark) / 2, p.y), ImVec2(p.x + (w + mark) / 2, p.y + mark));
    ImGui::Dummy(ImVec2(w, mark));
    draw.Stars(l.star);
    ImGui::Text("Salary %s", Num(l.salary).c_str());
    draw.Bar("Team Chemistry", l.chemistry);
    if (page.line >= 0) {
      draw.Bar("Line Chemistry", l.line_chemistry[size_t(page.line)]);
      draw.Bar("Pair Chemistry", l.line_chemistry[size_t(4 + page.pair)]);
    }
    rinkside::Note(("Offence " + std::to_string(l.offence) + "\nDefence " + std::to_string(l.defence) + "\nGoalies " + std::to_string(l.goalies)).c_str());
    if (rinkside::Button(e.sure ? "Yes, change it" : "Equip Best Team", e.sure ? rinkside::Kind::Solid : rinkside::Kind::Line, ImVec2(w, 0), !e.ticket)) {
      e.said.clear();
      if (e.sure) Change("best", 0, 0, "Your best players are in the lineup, on lines the game's Line Assistant would make.");
      e.sure = !e.sure;
    }
  });
  panel("##info", narrow ? at.x + side_w + gap : at.x + inner - side, [&] { see = draw.Info(); });
  ImGui::SetCursorScreenPos(ImVec2(at.x, bottom + Px(8)));

  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + inner);
  ImGui::TextColored(ImColor(e.good ? kGood : kBad), "%s", e.ticket ? "Saving..." : e.said.empty() ? " " : e.said.c_str());
  const auto holes = std::count(l.places.begin(), l.places.begin() + 20, 0), gaps = std::count(l.lines.begin(), l.lines.end(), -1);
  if (holes) {
    ImGui::TextColored(ImColor(kBad), "Your lineup is %s short. The game won't start a match until it's full.", Many(int(holes), "player").c_str());
  } else if (gaps) {
    ImGui::TextColored(ImColor(kBad), "%s on your lines %s empty. The game won't start a match until they're filled.", Many(int(gaps), "place").c_str(), gaps == 1 ? "is" : "are");
  }
  if (l.live == "playing") rinkside::Note("You're in a game or a search right now. Changes count from the next one.");
  ImGui::PopTextWrapPos();

  draw.Reserves();
  const float out_top = ImGui::GetCursorScreenPos().y;
  draw.Tray(page.coach);
  const float end = ImGui::GetCursorScreenPos().y + pad;
  if (e.drag.card) d->AddRect(ImVec2(top.x + Px(4), out_top - Px(4)), ImVec2(top.x + width - Px(4), end - Px(4)), ImGui::GetColorU32(kLine), Px(8), 0, Px(2));
  draw.Dragging(ImRect(ImVec2(top.x, out_top), ImVec2(top.x + width, end)));

  window->WorkRect = work, window->ContentRegionRect = content;
  ImGui::PopItemWidth();
  ImGui::EndGroup();
  behind.SetCurrentChannel(d, 0);
  d->AddRectFilled(top, ImVec2(top.x + width, end), ImGui::GetColorU32(IM_COL32(20, 23, 26, 255)), Px(16));
  behind.Merge(d);
  ImGui::SetCursorScreenPos(ImVec2(top.x, end));
  ImGui::Dummy(ImVec2(width, Px(8)));
  ImGui::PopStyleColor(7);
  rinkside::SetDark(dark);
  return see;
}

}  // namespace nhl::ui::hut
