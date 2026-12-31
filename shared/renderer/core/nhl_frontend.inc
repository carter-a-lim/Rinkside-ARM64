// Included by nhl_overlay.cpp alongside its fonts and branding. The guest owns
// navigation: use the enlarged row it actually drew, including repeat, wrapping,
// controller remaps and changes to the installed menu pack.
// The render thread owns GPU objects. Decode on demand off-thread, retaining
// a small LRU so switching uniforms never invalidates this frame's draw list.
struct FrontArt {
  struct Entry {
    std::future<branding::MenuImage> pending;
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    float aspect = 1;
    int frame = 0;
  };
  std::unordered_map<std::string, Entry> images;
  struct Rail {
    std::vector<std::string> items;
    std::string section;
    float scroll = 0;
    float lift[12]{};
    float lobbyLift = 0;
    float mouseScroll = 0;  // the strip's place while the mouse is the input
    bool mouse = false;
    double last = -1;
  } rail;
  rex::ui::ImGuiDrawer* drawer = nullptr;

  // The installed menu pack decides which branch contains the lobby.
  static int lobbyBranch(const std::string& section, const std::vector<std::string>& items) {
    if (section == "MAIN MENU") {
      for (int i = 0; i < int(items.size()); ++i)
        if (items[i] == "COMMUNITY" || items[i] == "EA SPORTS HOCKEY LEAGUE" || items[i] == "EASHL")
          return i;
    }
    return -1;
  }
  Entry* get(const std::string& path, int club = -1, unsigned index = 0) {
    if (path.empty() || !drawer || !drawer->immediate_drawer()) return nullptr;
    const int frame = ImGui::GetFrameCount();
    const bool ps = path.starts_with("external/ion_sports07/platform/proxy/art/") &&
                    ps_buttons::ActiveIcons() == ps_buttons::Icons::PlayStation;
    const auto key = ps ? "ps/" + path : path;
    auto it = images.find(key);
    if (it == images.end()) {
      if (images.size() >= 48) {
        auto oldest = images.end();
        for (auto i = images.begin(); i != images.end(); ++i) {
          if (i->second.frame >= frame) continue;
          auto& task = i->second.pending;
          if (task.valid() && task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
          if (oldest == images.end() || i->second.frame < oldest->second.frame) oldest = i;
        }
        if (oldest == images.end()) return nullptr;
        images.erase(oldest);
      }
      it = images.try_emplace(key).first;
      try {
        if (club >= 0)
          it->second.pending = std::async(std::launch::async, branding::LoadClubPortrait, club, index);
        else
          it->second.pending = std::async(std::launch::async, branding::LoadMenuImage, path, ps);
      } catch (const std::system_error&) {
        images.erase(it);
        return nullptr;
      }
    }
    Entry& entry = it->second;
    entry.frame = frame;
    if (entry.pending.valid() &&
        entry.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      auto image = entry.pending.get();
      if (!image.rgba.empty()) {
        entry.aspect = float(image.width) / image.height;
        entry.texture = drawer->immediate_drawer()->CreateTexture(
            image.width, image.height, rex::ui::ImmediateTextureFilter::kLinear, false, image.rgba.data());
      }
    }
    return entry.texture ? &entry : nullptr;
  }
};

// Only complete, successfully recognized frames can replace this snapshot.
// Keep data, never draw-list pointers or a copy of the game framebuffer.
struct FrontPage {
  std::string screen, user;
  std::vector<lobby_pictures::MenuField> fields;
};

namespace {
// The button prompt's proxy art under the active controller's icon set
// (shared/input/ps_buttons.cpp): the same files the game serves its own prompt movies, so
// Xbox keeps the icon, PlayStation redraws it and Switch swaps the face buttons' labels.
std::string PromptArt(const char* icon) {
  return std::string("external/ion_sports07/platform/proxy/art/") +
         std::string(ps_buttons::ArtStem(ps_buttons::ActiveIcons(), icon)) + ".big";
}

constexpr std::string_view kClubNames[] = {
  "Ducks", "Jets", "Bruins", "Sabres", "Flames", "Hurricanes", "Blackhawks", "Avalanche",
  "Blue Jackets", "Stars", "Red Wings", "Oilers", "Panthers", "Kings", "Wild", "Canadiens",
  "Predators", "Devils", "Islanders", "Rangers", "Senators", "Flyers", "Mammoth", "Penguins",
  "Sharks", "Blues", "Lightning", "Maple Leafs", "Canucks", "Capitals", "Kraken", "Golden Knights"
};
static_assert(std::size(kClubNames) == schedule::kClubs.size());

// Play Now's Select Teams writes nicknames in capitals ("MAPLE LEAFS").
int ClubIndexAnyCase(std::string_view name) {
  auto upper = [](std::string_view text) {
    std::string out(text);
    for (auto& ch : out) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return out;
  };
  const std::string wanted = upper(name);
  for (int i = 0; i < int(std::size(kClubNames)); ++i)
    if (wanted.ends_with(upper(kClubNames[i]))) return i;
  if (wanted == "COYOTES" || wanted == "UTAH HOCKEY CLUB") return 22;
  return -1;
}

// The teams last shown on Play Now's Select Teams, for the match intro (render thread only).
std::string g_play_now_away, g_play_now_home;

int ClubIndex(std::string_view name) {
  for (int i = 0; i < int(std::size(kClubNames)); ++i)
    if (name.ends_with(kClubNames[i]) || name == schedule::kClubs[i]) return i;
  if (name == "Coyotes" || name == "Utah Hockey Club") return 22;
  return -1;
}

// The jersey picker's preview. menu_kbm::Jersey is the team's last opened jersey file, but
// the game opens a file only the first time it shows that kit: going back to a kit already
// seen opens nothing and left the previous kit's picture up. Each kit name is bound to the
// file that opened after it was chosen (or, when none opens within 0.6 s, to the file then
// current), and a name seen before shows its own file.
std::string KitFor(int team, const std::string& kit, double now) {
  static std::map<std::string, std::string> bound;
  static std::string last_key, file_at_change;
  static double changed_at = 0;
  const std::string key = std::to_string(team) + "|" + kit;
  const std::string current = menu_kbm::Jersey(team);
  if (key != last_key) {
    last_key = key;
    file_at_change = current;
    changed_at = now;
  } else if (!bound.count(key)) {
    if (current != file_at_change) bound[key] = current;
    else if (now - changed_at > 0.6 && !current.empty() &&
             std::none_of(bound.begin(), bound.end(), [&](const auto& b) { return b.second == current; }))
      bound[key] = current;
  }
  const auto it = bound.find(key);
  return it != bound.end() ? it->second : current;
}

std::string ClubLogo(int i) {
  if (unsigned(i) >= schedule::kClubs.size()) return {};
  const int id = i == 30 ? modern::kSeattle : i == 31 ? modern::kVegas : i;
  const auto* modern_team = modern::Find(id);
  // The game's logo art numbers St. Louis 24 and San Jose 25, the reverse of this list.
  const int legacy = i == 24 ? 25 : i == 25 ? 24 : i;
  const int art = modern_team && modern::ArtReady(id) ? modern_team->art : legacy;
  return "artassets/teamlogos/t" + std::to_string(art) + ".big";
}

// Darkened club colors keep white type readable over the crest panels.
ImU32 ClubTint(int team) {
  constexpr unsigned palette[] = {
    0xAC4314, 0x185484, 0x805419, 0x124495, 0xB02032, 0xA51136, 0xA0152D, 0x772D50,
    0x17457C, 0x006349, 0xBF1239, 0x17417D, 0x9F2539, 0x394859, 0x165346, 0xA81E39,
    0x896125, 0xAF1730, 0x005D97, 0x1A489E, 0x941936, 0xAD411C, 0x386378, 0x76541A,
    0x006776, 0x164B96, 0x173E96, 0x164889, 0x005684, 0xB1143B, 0x146273, 0x75603E
  };
  static_assert(std::size(palette) == std::size(kClubNames));
  const auto rgb = unsigned(team) < std::size(palette) ? palette[team] : 0x264F79u;
  return IM_COL32(rgb >> 16, (rgb >> 8) & 255, rgb & 255, 255);
}

constexpr int kLeftTrigger = 1<<16, kRightTrigger = 1<<17;
struct PointerAction {
  int button = 0;
  const char* query = nullptr;
  int index = -1;
  uint64_t session = 0;
};
thread_local PointerAction pointer;
// The tile the mouse rests on while it is the input (FeedKeys, last frame; -1 none). The strip
// draws it as selected at once: the game's own selection steps there one item at a time behind it.
inline int g_mouse_tile = -1;
// The mouse is the input (moved or wheeled since the last key or controller press). Then the strip
// stops following the game's selection, which hover moves, so tiles stay put under the pointer;
// only the wheel scrolls it, one tile per notch (g_rail_wheel, + left, taken by the next strip).
inline bool g_mouse_mode = false;
inline float g_rail_wheel = 0;

struct FrontCanvas {
  FrontArt& art;
  ImDrawList* d = ImGui::GetBackgroundDrawList();
  ImVec2 ds = ImGui::GetIO().DisplaySize;
  float s = std::min(ds.x / 1280, ds.y / 720);
  ImVec2 at(float x, float y) const {
    return {(ds.x - 1280 * s) / 2 + x * s, (ds.y - 720 * s) / 2 + y * s};
  }
  // Light or dark, as the F1 menu (Settings > Menu theme, rinkside::SetDark). `white` stays white
  // (type on red, club colors and pictures); `paper` and `paper2` are the surfaces, `ice` the pale
  // type on dark accents, `ink` and `muted` the type on paper.
  bool dark = rinkside::DarkFlag();
  static constexpr ImU32 red = IM_COL32(200, 16, 46, 255), white = IM_COL32_WHITE,
                         ice = IM_COL32(242, 242, 240, 255), night = IM_COL32(21, 21, 23, 255);
  ImU32 ink = dark ? IM_COL32(236, 236, 240, 255) : night;
  ImU32 muted = dark ? IM_COL32(152, 153, 162, 255) : IM_COL32(94, 93, 91, 255);
  ImU32 paper = dark ? IM_COL32(25, 26, 31, 255) : white;
  ImU32 paper2 = dark ? IM_COL32(34, 35, 41, 255) : ice;
  ImU32 divider = dark ? IM_COL32(58, 59, 68, 220) : IM_COL32(198, 198, 204, 200);
  void box(float x, float y, float w, float h, ImU32 color) const {
    d->AddRectFilled(at(x, y), at(x + w, y + h), color);
  }
  void gradient(float x, float y, float w, float h, ImU32 left, ImU32 right) const {
    d->AddRectFilledMultiColor(at(x, y), at(x + w, y + h), left, right, right, left);
  }
  void picture(const std::string& path, float x, float y, float size, int alpha = 255) const {
    if (auto* image = art.get(path)) {
      const float w = size * std::min(1.f, image->aspect) / 2;
      const float h = size * std::min(1.f, 1.f / image->aspect) / 2;
      d->AddImage(reinterpret_cast<ImTextureID>(image->texture.get()), at(x - w, y - h), at(x + w, y + h),
                  {0, 0}, {1, 1}, IM_COL32(255, 255, 255, alpha));
    }
  }
  void label(float x, float y, float size, ImU32 color, const std::string& text,
             float limit, bool center = false, ImFont* face = nullptr, bool right = false) const {
    if (text.empty()) return;
    const float pixels = size * s;
    if (face == g_menu_bold && pixels < 34) face = g_front_bold;
    if (face == g_front_display) {
      if (pixels < 31) face = g_front_caption;
      else if (pixels >= 62) face = g_front_matchup;
    }
    ImGui::PushFont(face ? face : g_menu_semibold, pixels);
    const float w = ImGui::CalcTextSize(text.c_str()).x;
    const float fit = w > limit * s ? limit * s / w : 1;
    ImVec2 pos = at(x, y);
    if (right) pos.x -= w * fit;
    else if (center) pos.x -= w * fit / 2;
    pos.y -= ImGui::GetFontSize() * fit / 2;
    d->AddText(ImGui::GetFont(), ImGui::GetFontSize() * fit, pos, color, text.c_str());
    ImGui::PopFont();
  }
  // Whether the pointer is over these painted bounds. Nothing is drawn, and a resting
  // pointer never pulls focus back from a stick or keyboard selection.
  bool hover(float x,float y,float w,float h) const {
    return ImGui::IsMouseHoveringRect(at(x,y),at(x+w,y+h),false);
  }
  void target(float x,float y,float w,float h,int button,const char* query=nullptr,int index=-1) const {
    if (hover(x,y,w,h)) pointer = {button,query,index};
  }
  void command(float x, float y, const char* icon, const std::string& caption, float width) const {
    const std::string stem(ps_buttons::ArtStem(ps_buttons::ActiveIcons(), icon));
    const std::string file = std::string("external/ion_sports07/platform/proxy/art/") + stem + ".big";
    if (art.get(file)) picture(file, x + 15, y, 30);
    else label(x + 15, y, 18, ink, stem, 30, true);
    label(x + 39, y, 19, ink, caption, width - 44);
    const std::string_view key(icon);
    const int button = key=="a" ? kPadA : key=="b" ? kPadB : key=="x" ? kPadX : key=="y" ? kPadY :
        key=="lb" ? kPadLShoulder : key=="rb" ? kPadRShoulder : key=="l3" ? 0x40 :
        key=="select" ? kPadBack : key=="lt" ? kLeftTrigger : key=="rt" ? kRightTrigger :
        key=="start" ? kPadStart : 0;
    if (button) target(x,y-25,width,50,button);
    else if (key=="dpad_lr" || key=="dpad_all") {
      const bool vertical = caption == "Change Selection";
      target(x,y-25,width/2,50,vertical ? kPadDpadUp : kPadDpadLeft);
      target(x+width/2,y-25,width/2,50,vertical ? kPadDpadDown : kPadDpadRight);
    }

  }
  void setup(int choice, int players, float slide) const {
    d->AddRectFilled({}, ds, IM_COL32(8,11,18,145));
    raised(293,211,694,298);
    card(283,202,714,316,paper,17);
    box(317,233,5,31,red);
    label(336,248,29,ink,"Lobby setup",355,false,g_menu_bold);
    label(962,248,19,muted,std::to_string(players) + (players == 1 ? " player" : " players"),
          200,false,g_menu_semibold,true);

    // The same focused row as Create Session, with the value sliding
    // between stationary chevrons. The server stays unchanged until Apply.
    card(315,288,650,62,red,11);
    label(340,319,23,white,"Format",310,false,g_menu_bold);
    for (int dir : {-1,1}) {
      const float x = 844 + dir*83;
      for (int sign : {-1,1})
        d->AddLine(at(x,319+sign*8),at(x+dir*8,319),white,3*s);
    }
    hover(734,288,110,62);
    hover(844,288,121,62);
    d->PushClipRect(at(776,288),at(912,350),true);
    auto value = [&](int n, float offset) {
      label(844+offset,319,26,white,n == 3 ? "3v3" : "5v5",112,true,g_menu_bold);
    };
    value(choice,slide*145);
    if (slide != 0) value(8-choice,slide*145-(slide > 0 ? 145 : -145));
    d->PopClipRect();
    const bool full = choice == 3 && players > 8;
    const bool changed = online::ThreeOnThree() != (choice == 3);
    label(319,381,20,full ? red : ink,full ? "3v3 allows up to eight players." :
          !changed ? "Current lobby format" : choice == 3 ? "Everyone will return to the middle to pick sides again." :
          "Players will keep their teams and positions.",640,false,g_menu_semibold);
    label(319,411,18,muted,choice == 3 ? "Each side gets a center, one wing, one defenseman and a goalie." :
          "Each side gets a center, two wings, two defensemen and a goalie.",640);
    box(316,442,648,1,rule);
    command(320,478,"dpad_lr","Change",178);
    if (!full && changed) command(508,478,"a","Apply",176);
    command(824,478,"b","Back",139);
  }
  void guide(float right, float y, ImU32 accent) const {
    command(right - 156, y, "start", "Settings", 156);
  }
  void panel(float x, float y, float w, float h, int team, bool mirror) const {
    const ImU32 tint = ClubTint(team);
    gradient(x, y, w, h, mirror ? ink : tint, mirror ? tint : ink);
    d->PushClipRect(at(x, y), at(x + w, y + h), true);
    const float center = x + w * (mirror ? 0.76f : 0.24f);
    picture(ClubLogo(team), center, y + h * 0.52f, h * 2.6f, 34);
    for (int i = 0; i < 3; ++i) {
      const float u = x + w * (mirror ? 0.93f : 0.07f) + (mirror ? -i : i) * 13;
      d->AddLine(at(u, y + h), at(u + h * 0.35f, y), IM_COL32(255, 255, 255, 18), 6 * s);
    }
    d->PopClipRect();
  }
  ImU32 rule = dark ? IM_COL32(255, 255, 255, 30) : IM_COL32(34, 34, 38, 30);
  // color 0: the surface (paper).
  void card(float x, float y, float w, float h, ImU32 color = 0, float radius = 19) const {
    if (!color) color = paper;
    d->AddRectFilled(at(x, y+4), at(x+w, y+h+4), IM_COL32(25, 20, 26, 10), radius*s);
    d->AddRectFilled(at(x, y), at(x+w, y+h), color, radius*s);
    d->AddRect(at(x, y), at(x+w, y+h), IM_COL32(30, 24, 29, 17), radius*s);
  }
  static std::string display(std::string name) {
    size_t start = 0;
    while (start < name.size()) {
      auto end = name.find(' ', start);
      if (end == name.npos) end = name.size();
      const auto word = std::string_view(name).substr(start, end-start);
      if (word == "THE" && start > 0) name[start] = 't';
      if (word != "NHL" && word != "GM" && word != "EA" && word != "EASHL" && word != "AHL")
        for (size_t i = start+1; i < end; ++i)
          if (name[i] >= 'A' && name[i] <= 'Z' && name[i-1] != '-') name[i] += 'a'-'A';
      start = end+1;
    }
    return name;
  }
  // A player's name in their rank / role color from the match server (name_tags, as the in-game
  // tags), or `fallback` until it is fetched or when it would not read on this background.
  ImU32 nameColor(const std::string& name, ImU32 fallback, bool onLight) const {
    const auto tag = name_tags::ForGamertag(name);
    if (!tag) return fallback;
    const int r = (tag->color >> 16) & 255, g = (tag->color >> 8) & 255, b = tag->color & 255;
    // A grey tag is the server's default (no rank or role color): the plain name color.
    if (std::max({r, g, b}) - std::min({r, g, b}) < 40) return fallback;
    const float luma = .299f*r + .587f*g + .114f*b;
    if (onLight ? luma > 170 : luma < 80) return fallback;
    return IM_COL32(r, g, b, 255);
  }
  void header(const std::string& heading, const std::string& user) const {
    arena();
    label(60, 51, 27, ink, display(heading), 840, false, g_menu_bold);
    if (!user.empty()) {
      label(1156, 51, 21, nameColor(user, dark ? white : ink, !dark), user, 220, false, nullptr, true);
      DrawPerson(d, art.drawer, user, at(1195, 51), 47 * s, 1, ink, paper, g_menu_bold);
    }
    box(60, 98, 1160, 1, rule);
    box(60, 614, 1160, 1, rule);
  }
  void focus(float x, float y, float w, float h) const {
    card(x, y, w, h, red, std::min(15.f, h*.25f));
    const float mid = y + h / 2;
    for (int dir : {-1, 1})
      d->AddLine(at(x + w - 30, mid + dir * 7), at(x + w - 23, mid), white, 3 * s);
  }
  void banner(const std::string& name, float x, float y, float w, float h, bool focused) const {
    namespace bg = nhl::ui::scorer_backgrounds;
    const auto tag = name_tags::ForGamertag(name);
    const auto id = bg::ForGamertag(name);
    const auto a = at(x,y), b = at(x+w,y+h);
    bg::SetDrawer(art.drawer);
    d->PushClipRect(a, b, true);
    d->AddRectFilled(a, b, ink);
    // Leave room on 16-bit draw lists for names, badges and commands in
    // full rooms, even if every player wears a complex animated banner.
    const bool budget = d->VtxBuffer.Size < 54000 || (d->Flags & ImDrawListFlags_AllowVtxOffset);
    bg::Canvas canvas{d, a, b, s*0.67f, 1.f, ImGui::GetTime(),
                      tag ? tag->color : 0xC8102Eu, g_menu_bold, bg::PictureColorOf(name)};
    const float focus = x + w*.78f;
    canvas.focus_min = at(focus-h*.5f, y);
    canvas.focus_max = at(focus+h*.5f, y+h);
    bg::Find(budget ? id : "classic").draw(canvas);
    gradient(x,y,w*.72f,h,IM_COL32(8,8,13,145),IM_COL32(8,8,13,0));
    if (focused) {
      box(x,y,6,h,red);
      d->AddRect(a,b,IM_COL32(245,28,69,255),0,0,2*s);
    }
    d->PopClipRect();
  }
  void body(float x, float y, float width, float size, const std::string& text) const {
    ImGui::PushFont(g_menu_font, size * s);
    d->AddText(ImGui::GetFont(), ImGui::GetFontSize(), at(x, y), ink, text.c_str(), nullptr, width * s);
    ImGui::PopFont();
  }
  void boot(menu_kbm::BootScreen phase) const {
    using enum menu_kbm::BootScreen;
    arena();
    const ImU32 blue = dark ? IM_COL32(44, 46, 54, 255) : IM_COL32(224, 223, 221, 255);
    for (float x : {155.f, 1125.f}) {
      box(x < 640 ? 312 : 965, 0, 3, 720, blue);
      for (float y : {157.f, 563.f}) {
        d->AddCircle(at(x, y), 102 * s, blue, 80, 4 * s);
        d->AddCircleFilled(at(x, y), 12 * s, blue);
      }
    }
    picture("rinkside/ice-logo", 640, 287, 428);
    if (phase == Title) {
      const float pulse = .5f + .5f * std::sin(float(ImGui::GetTime()) * 2.6f);
      raised(419, 550, 442, 81);
      box(419, 554, 442, 81, burgundy);
      crimson(419, 550, 442, 81);
      box(419, 550, 442, 2, IM_COL32(255, 255, 255, int(100 + 112*pulse)));
      headline(640, 589, 35, white, "PRESS ANY BUTTON", 336);
      for (int dir : {-1,1}) {
        const float tx = 640 + dir*(180 - pulse*4);
        for (int dy : {-1,1})
          d->AddLine(at(tx,591+dy*9),at(tx-dir*9,591),white,2.5f*s);
      }
    } else {
      headline(640, 576, 25, muted, "LOADING", 250);
      box(500, 611, 280, 5, blue);
      box(610 + 110 * std::sin(float(ImGui::GetTime()) * 3), 611, 60, 5, red);
    }
  }
  void headline(float x, float y, float size, ImU32 color, std::string text, float width) const {
    for (auto& ch : text)
      if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    label(x, y, size, color, text, width, true, g_front_display);
  }

  // Feathered arena lights and focus bloom share a low-resolution mesh.
  void glow(float x, float y, float w, float h, ImU32 color, int strength) const {
    constexpr int steps = 14;
    auto light = [&](int i, int j) {
      const float u = i * (2.f / steps) - 1, v = j * (2.f / steps) - 1;
      const float a = std::max(0.f, 1 - u*u - v*v);
      return (color & ~IM_COL32_A_MASK) | (ImU32(strength * a*a) << IM_COL32_A_SHIFT);
    };
    for (int j = 0; j < steps; ++j)
      for (int i = 0; i < steps; ++i)
        d->AddRectFilledMultiColor(at(x+w*i/steps, y+h*j/steps), at(x+w*(i+1)/steps, y+h*(j+1)/steps),
            light(i,j), light(i+1,j), light(i+1,j+1), light(i,j+1));
  }
  void arena() const {
    const auto haze = dark ? IM_COL32(11, 12, 16, 255) : IM_COL32(199, 201, 209, 255);
    d->AddRectFilledMultiColor({}, ds, haze, dark ? IM_COL32(20, 21, 26, 255) : IM_COL32(224, 224, 230, 255),
                               haze, dark ? IM_COL32(28, 29, 35, 255) : white);
    glow(48, -236, 1190, 722, paper, 237);
    glow(-506, -117, 957, 313, dark ? IM_COL32(150, 16, 46, 255) : ink, 36);
    glow(855, -49, 865, 320, dark ? IM_COL32(40, 70, 120, 255) : ink, 43);
    glow(-240, 414, 1805, 412, paper, 224);
    for (float x : {204.f, 1017.f})
      glow(x-150, 91, 300, 127, dark ? paper2 : white, 175);
  }
  void raised(float x, float y, float w, float h) const {
    for (int i = 1; i <= 10; ++i) {
      const float edge = 1.65f*i;
      box(x-edge, y+7-edge, w+2*edge, h+2*edge, IM_COL32(30, 11, 28, 15-i));
    }
  }
  static constexpr ImU32 burgundy = IM_COL32(151, 4, 43, 255);
  ImU32 stripe = dark ? IM_COL32(96, 146, 214, 255) : IM_COL32(15, 52, 95, 255);
  // Unselected tile names: burgundy on light paper, light type on dark.
  ImU32 tileType = dark ? IM_COL32(236, 236, 240, 255) : burgundy;
  void crimson(float x, float y, float w, float h) const {
    gradient(x, y, w, h, IM_COL32(141, 2, 39, 255), IM_COL32(165, 1, 43, 255));
    d->PushClipRect(at(x, y), at(x+w, y+h), true);
    glow(x-w*.18f, y-h*.35f, w*1.36f, h*1.7f, IM_COL32(255, 63, 116, 255), 255);
    d->AddEllipse(at(x+w*.5f, y+h*1.02f), {w*.69f*s, h*.76f*s},
                  IM_COL32(255, 105, 146, 68), 0, 96, h*.145f*s);
    d->PopClipRect();
  }
  // Launcher Play artwork: the red line draws down in .9 s and the
  // faceoff circle traces over 1.4 s. Keep motion after the opening with
  // a puck around the circle, independent of the game's simulation clock.
  void matchRink(const std::string& away, const std::string& homeTeam, float elapsed) const {
    arena();
    constexpr float pi = 3.14159265f;
    constexpr float cy = 341, radius = 134;
    const auto ease = [](float n) {
      n = std::clamp(n, 0.f, 1.f);
      return n*n*(3-2*n);
    };
    const float lines = ease((elapsed-.1f)/.9f);
    const float circle = ease((elapsed-.2f)/1.4f);
    const float reveal = ease((elapsed-.24f)/.68f);
    const auto blue = IM_COL32(38, 90, 149, 125);
    const auto paint = IM_COL32(188, 26, 52, 70);
    const auto boards = IM_COL32(89, 99, 110, 78);
    for (int i = 1; i <= 7; ++i)
      d->AddRectFilled(at(70-i, 108-i+6), at(1210+i,574+i+6), IM_COL32(25,30,44,9), (182+i)*s);
    d->AddRectFilled(at(70,108), at(1210,574), dark ? IM_COL32(22,24,30,255) : IM_COL32(249,250,252,255), 182*s);
    d->AddRect(at(70,108), at(1210,574), boards, 182*s, 0, 4*s);
    for (int dir : {-1,1}) {
      const float x = 640+dir*206;
      box(x-3,109,6,464*lines,blue);
      const float goal = 640+dir*505;
      box(goal-1,153,2,376,paint);
      for (int end : {-1,1}) {
        const float y = cy+end*117;
        d->AddCircle(at(640+dir*394,y), 77*s, paint, 60, 2*s);
        d->AddCircleFilled(at(640+dir*394,y), 6*s, paint);
        d->AddCircleFilled(at(640+dir*169,y), 5*s, paint);
      }
    }
    box(636,109,8,464*lines,red);
    const ImVec2 center = at(640,cy);
    if (circle > .001f) {
      d->PathArcTo(center, radius*s, -pi/2, -pi/2+2*pi*circle, 100);
      d->PathStroke(ink, ImDrawFlags_None, 5*s);
    }
    const float angle = -pi/2 + circle*2*pi + std::max(0.f,elapsed-1.6f)*2.2f;
    const float px = 640+radius*std::cos(angle), py = cy+radius*std::sin(angle);
    d->AddCircleFilled(at(px,py+4), 10*s, IM_COL32(12,17,26,54));
    d->AddCircleFilled(at(px,py), 10*s, ink);
    d->AddCircleFilled(center, 47*s, ink, 60);
    headline(640,cy-1,45,white,"VS",70);
    for (int dir : {-1,1}) {
      const auto& name = dir < 0 ? away : homeTeam;
      const int team = ClubIndex(name);
      const float x = 640+dir*(344+44*(1-reveal));
      glow(x-149,cy-151,298,298,white,242);
      picture(ClubLogo(team),x,cy-15,218, int(255*reveal));
      headline(x,cy+106,37,ink,name,257);
      box(x-35,cy+136,70,4,ClubTint(team));
    }
    headline(640,60,31,ink,"LOADING MATCH",470);
    headline(640,638,26,muted,"PREPARING THE ICE",385);
    box(503,669,274,4,rule);
    box(607+104*std::sin(elapsed*2.6f),669,66,4,red);
  }

  // The stock walkout starts with a short white flash. Travel across it
  // with the same diagonal cut used between teams, without any team art.
  void walkoutWipe(float t) const {
    const float width = ds.x + .32f*ds.y;
    const float x = (t+.18f)/.18f * width;
    auto stripe = [&](float a, float b, ImU32 color) {
      const float l = x + a*width, r = x + b*width, skew = .32f*ds.y;
      d->AddQuadFilled({l,0},{r,0},{r-skew,ds.y},{l-skew,ds.y},color);
    };
    stripe(-2.55f,0,burgundy);
    stripe(-2.48f,-.04f,red);
    stripe(-2.41f,-.10f,IM_COL32(28,30,38,255));
    for (int i=0; i<5; ++i) {
      const float offset = -.17f-i*.5f;
      stripe(offset-.19f,offset,IM_COL32(43,45,53,255));
      stripe(offset-.04f,offset,red);
      stripe(offset-.06f,offset-.05f,white);
    }
  }

  // Broadcast graphics over the game's own pregame camera.
  void matchIntro(const std::string& away, const std::string& home, float t) const {
    const auto smooth = [](float v) {
      v = std::clamp(v,0.f,1.f);
      return v*v*(3-2*v);
    };
    const auto alpha = [](ImU32 color, int a) {
      return (color & ~IM_COL32_A_MASK) | (ImU32(std::clamp(a,0,255)) << IM_COL32_A_SHIFT);
    };
    const float edge = std::max(640.f, ds.x/(2*s));
    const float halfH = std::max(360.f, ds.y/(2*s));
    const float top = 360-halfH, bottom = 360+halfH;
    const float left = 640-edge, right = 640+edge;
    auto blade = [&](float x, float width, ImU32 color) {
      d->AddQuadFilled(at(x+.32f*halfH,top), at(x+width+.32f*halfH,top),
                       at(x+width-.32f*halfH,bottom), at(x-.32f*halfH,bottom),color);
    };
    const int clubs[] = {ClubIndex(away),ClubIndex(home)};
    const auto dark = IM_COL32(9,11,17,255);
    d->AddRectFilledMultiColor(at(left,450),at(right,bottom),0,0,alpha(dark,178),alpha(dark,178));
    const float total = edge*2+halfH*.64f+320;
    const bool duel = t >= 5.6f;
    const int shot = t < 2.8f ? 0 : 1;
    const float age = duel ? t-5.6f : t-shot*2.8f;
    const float enter = smooth(age/.55f);
    const float drift = 1-std::exp(-age*.58f);
    // Light the sides like a jersey under a spotlight. Leave the opposite
    // end of the rink clear during each solo presentation.
    constexpr const char* markets[] = {
      "ANAHEIM","WINNIPEG","BOSTON","BUFFALO","CALGARY","CAROLINA","CHICAGO","COLORADO",
      "COLUMBUS","DALLAS","DETROIT","EDMONTON","FLORIDA","LOS ANGELES","MINNESOTA","MONTREAL",
      "NASHVILLE","NEW JERSEY","NEW YORK","NEW YORK","OTTAWA","PHILADELPHIA","UTAH","PITTSBURGH",
      "SAN JOSE","ST. LOUIS","TAMPA BAY","TORONTO","VANCOUVER","WASHINGTON","SEATTLE","VEGAS"
    };
    static_assert(std::size(markets) == std::size(kClubNames));
    for (int i : {0,1}) {
      if (!duel && i != shot) continue;
      const int team = clubs[i];
      const auto tint = ClubTint(team);
      const float dir = i ? 1.f : -1.f;
      const float span = edge + (duel ? 0.f : 155.f);
      const float start = i ? right-span : left;
      const auto wash = [&](ImU32 color, int opacity) {
        const auto outer = alpha(color,opacity), inner = alpha(color,0);
        gradient(start,top,span,bottom-top,i ? inner : outer,i ? outer : inner);
      };
      wash(dark,255);
      wash(tint,190);
      const float x = 640+dir*((duel ? 307 : 294)+185*(1-enter)-12*drift);
      const float y = 302-9*drift;
      const float r = (duel ? 149.f : 173.f)*(.76f+.24f*enter+.045f*drift);
      glow(x-416,y-422,832,912,dark,249);
      glow(x-357,y-345,714,697,tint,225);
      const bool known = unsigned(team) < std::size(markets);
      if (known)
        headline(x+dir*(30-45*drift),y,422,alpha(white,27),
                 std::string(schedule::kClubs[team]),duel ? 578 : 685);

      // Draw the crest inside a faceoff circle. The two illuminated arcs
      // travel independently of the stationary hash marks and team artwork.
      const auto center = at(x,y);
      auto polar = [&](float angle, float radius) {
        return at(x+radius*std::cos(angle),y+radius*std::sin(angle));
      };
      d->AddCircleFilled(center,r*s,alpha(dark,102),96);
      d->AddCircle(center,r*s,alpha(white,112),96,2*s);
      d->AddCircle(center,(r-9)*s,alpha(white,55),96,s);
      for (float side : {-1.f,1.f}) {
        for (float offset : {-1.f,1.f})
          d->AddLine(at(x+side*(r-1),y+offset*13),at(x+side*(r+21),y+offset*13),
                     alpha(white,170),3*s);
        const float a = (side > 0 ? 0.f : IM_PI)+dir*(.32f+enter*.58f+age*.36f);
        for (int j=0; j<40; ++j) {
          const float b = a-dir*j*.032f;
          d->AddLine(polar(b,r),polar(b-dir*.033f,r),alpha(white,255-6*j),4*s);
        }
        const float lx = x+r*std::cos(a), ly = y+r*std::sin(a);
        glow(lx-85,ly-4,170,8,white,220);
        glow(lx-22,ly-22,44,44,white,238);
      }
      glow(x-r,y+r*.59f,2*r,r*.5f,dark,210);
      if (known) picture(ClubLogo(team),x,y,r*1.67f);
      const float ty = 568+67*(1-smooth((age-.12f)/.48f));
      glow(x-380,ty-150,760,317,dark,248);
      const std::string name = known ? std::string(kClubNames[team]) : (i ? home : away);
      const std::string city = known ? markets[team] : "";
      label(x,ty-59,21,white,city,385,true,g_menu_bold);
      const float size = duel ? 86.f : 98.f;
      headline(x+2,ty+4,size,alpha(dark,200),name,517);
      headline(x,ty,size,white,name,517);
      const float w = 167*smooth((age-.18f)/.55f);
      for (float side : {-1.f,1.f}) {
        const float l = side < 0 ? x-47-w : x+47;
        gradient(l,ty+65,w,4,alpha(white,side<0 ? 0 : 219),alpha(white,side<0 ? 219 : 0));
        gradient(l,ty+72,w,8,alpha(tint,side<0 ? 0 : 255),alpha(tint,side<0 ? 255 : 0));
      }
      headline(x,ty+70,24,white,i ? "HOME" : "AWAY",84);
    }
    if (duel) {
      const float y = 298;
      glow(484,y-145,312,290,dark,215);
      for (float side : {-1.f,1.f}) {
        const float l = side < 0 ? 492 : 696;
        gradient(l,y-1,92,2,alpha(white,side<0 ? 0 : 255),alpha(white,side<0 ? 255 : 0));
      }
      d->AddCircleFilled(at(640,y+5),50*s,dark,64);
      d->AddCircleFilled(at(640,y),49*s,burgundy,64);
      d->AddCircleFilled(at(640,y-3),46*s,red,64);
      d->AddCircle(at(640,y-3),44*s,white,64,2*s);
      headline(640,y-3,51,white,"VS",74);
    }
    // A moving bank of ice crystals catches the lights in the foreground.
    for (int i=1;i<=105;++i) {
      const float f = std::fmod(i*.618034f+t*(.06f+(i%7)*.014f),1.f);
      const float x = 640+std::sin(73.f*i)*edge*(.5f+f);
      const float y = bottom-(bottom-top)*f;
      d->AddLine(at(x,y),at(x+2+i%6,y-3-i%8),alpha(white,25+(i%5)*18),s*(.6f+.3f*(i%4)));
    }
    // Cover each camera cut with an angled red and white sweep.
    for (float cut : {0.f,2.8f,5.6f}) {
      const float u = (t-cut)/.33f;
      if (std::abs(u) >= 1) continue;
      const float x = 640+smooth((u+1)*.5f)*2*total-total;
      blade(x-total*.52f,total*1.04f,red);
      blade(x-total*.46f,total*.96f,white);
      blade(x-total*.46f,total*.87f,dark);
      blade(x+total*.34f,8,red);
    }
  }

  void caption(float cx, float cy, const std::string& text, float width, bool selected) const {
    const auto type = selected ? white : tileType;
    const auto split = text.size() > 11 ? text.find(' ', text.size()/3) : text.npos;
    if (split == text.npos) {
      headline(cx, cy, 32, type, text, width);
    } else {
      headline(cx, cy-15, 31, type, text.substr(0,split), width);
      headline(cx, cy+15, 31, type, text.substr(split+1), width);
    }
    box(cx-21, cy+(split == text.npos ? 24 : 39), 42, 3, selected ? white : stripe);
  }

  void home(const std::string& section, const std::string& user, const std::vector<std::string>& items,
            int picked, const std::string& news) const {
    strip(section, user, items, picked, news);
  }
  void strip(const std::string& section, const std::string& user, const std::vector<std::string>& items,
             int picked, const std::string& news) const {
    arena();
    if (section != "MAIN MENU") label(107, 66, 33, ink, section, 618, false, g_front_display);
    if (!user.empty()) {
      label(1108, 62, 20, nameColor(user, dark ? white : ink, !dark), user, 216, false, nullptr, true);
      DrawPerson(d, art.drawer, user, at(1148,62), 48*s, 1, ink, paper, g_menu_bold);
    }
    const auto game = schedule::Selected();
    const int club = game ? game->favorite : schedule::SelectedClub();
    const bool known = unsigned(club) < schedule::kClubs.size();
    const auto logo = ClubLogo(club);
    const bool lobby = FrontArt::lobbyBranch(section, items) >= 0;
    // The LOBBY tile is the overlay's own (menu_kbm::LobbyFocus): while it has focus, nothing
    // of the game's list is drawn as selected.
    const bool lobbyFocus = lobby && menu_kbm::LobbyFocus();
    const int count = int(items.size());
    const int nav = menu_kbm::NavTarget();
    const int shown = lobbyFocus ? -1 : g_mouse_tile >= 0 && g_mouse_tile < count ? g_mouse_tile :
                      nav >= 0 && nav < count ? nav : picked;
    const int paired = lobby ? 2 : std::min(3, count);
    constexpr float width = 270, pitch = 276, top = 166, height = 422;
    const float span = 546 + std::max(0, count-paired) * pitch;
    const float maxScroll = std::max(0.f, span-1098);
    float scrollTarget = picked < paired + 2 ? 0 :
        std::clamp((picked-paired)*pitch - 276, 0.f, maxScroll);
    auto& rail = art.rail;
    const double now = ImGui::GetTime();
    const bool reset = rail.section != section || rail.items != items || now - rail.last > .4;
    const float dt = float(std::clamp(now - rail.last, 0., .08));
    if (reset) {
      rail.section = section;
      rail.items = items;
      rail.mouse = false;
    }
    if (g_mouse_mode) {
      if (!rail.mouse) rail.mouseScroll = reset ? scrollTarget : rail.scroll;
      rail.mouse = true;
      rail.mouseScroll = std::clamp(rail.mouseScroll - g_rail_wheel*pitch, 0.f, maxScroll);
      scrollTarget = rail.mouseScroll;
    } else rail.mouse = false;
    g_rail_wheel = 0;
    rail.last = now;
    rail.scroll += (scrollTarget - rail.scroll) * (reset || std::abs(scrollTarget - rail.scroll) > 850 ? 1.f : 1.f - std::exp(-20.f * dt));
    for (int i = 0; i < count; ++i)
      rail.lift[i] += ((i == shown ? 1.f : 0.f) - rail.lift[i]) * (reset ? 1.f : 1.f - std::exp(-27.f * dt));
    const float left = 107 - rail.scroll;
    const float bottom = top+height;
    d->PushClipRect(at(0, 109), at(1280, 628), true);
    // Adjacent panels peek into view at either end of the strip.
    if (left > 0) {
      gradient(left-309, top, 275, height, paper, paper2);
      const auto jersey = menu_kbm::Jersey(club);
      picture(jersey.empty() ? logo : jersey, left-112, 340, 242, 155);
      box(left-309, 471, 275, 117, burgundy);
    }
    const bool matchup = game && unsigned(game->away) < schedule::kClubs.size() &&
        unsigned(game->home) < schedule::kClubs.size() &&
        (items[0] == "PLAY" || items[0] == "PLAY NOW" || items[0] == "QUICK PLAY");
    label(left+2, 147, 17, muted, matchup ? "QUICK PLAY" : items[0], 510, false, g_front_display);
    gradient(left, top, 546, height, paper, paper2);
    d->PushClipRect(at(left, top), at(left+546, bottom), true);
    picture(logo, left+273, top+220, 846, 22);
    d->PopClipRect();
    box(left, 448, 546, 6, divider);
    box(left+270, 454, 6, 134, divider);
    if (lobby) {
      rail.lobbyLift += ((lobbyFocus ? 1.f : 0.f) - rail.lobbyLift) * (reset ? 1.f : 1.f - std::exp(-27.f * dt));
      const float lift = rail.lobbyLift, x = left-11*lift, y = 454-9*lift, w = width+22*lift, h = 134+18*lift;
      if (lobbyFocus) {
        raised(x,y,w,h);
        crimson(x,y,w,h);
      }
      picture(PromptArt("y"), x+26, y+24, 24);
      caption(x+w/2, y+h*.46f, "LOBBY", w-40, lobbyFocus);
    }
    for (int i = 1; i < paired; ++i) {
      const float x = left + (lobby ? 1 : i-1) * pitch;
      if (shown != i) caption(x+135, 514, items[i], 228, false);
    }
    if (count == 1) picture(logo,left+135,521,112);
    if (!lobby && count < 3) {
      const auto jersey = menu_kbm::Jersey(club);
      picture(jersey.empty() ? logo : jersey, left+411, 521, 122);
    }
    // Later modes come in plain white pairs, each name centered in its panel.
    for (int i = paired; i < std::max(count, paired+1); i += 2) {
      const float x = left+552+(i-paired)*pitch;
      if (x > 1280 || x+546 < 0) continue;
      const float cx = x+273;
      gradient(x, top, 546, height, paper2, paper);
      d->PushClipRect(at(x,top), at(x+546,bottom), true);
      if (i+1 < count) box(cx-3, top, 6, height, divider);
      d->PopClipRect();
      for (int j = i; j < std::min(count, i+2); ++j) {
        const float u = x+(j-i)*pitch;
        label(u+3, 147, 17, muted, items[j], 258, false, g_front_display);
        if (shown != j) caption(u+135, top+height*.54f, items[j], 228, false);
      }
      if (i+1 >= count) picture(logo,x+461,357,118);
    }
    // Last pass gives the selected panel a real overlap and a soft shadow.
    if (matchup || shown == 0) {
      const bool active = shown == 0;
      const auto type = active ? white : tileType;
      const float lift = rail.lift[0], x = left-22*lift, y = top-10*lift;
      const float w = 546+44*lift, h = 282+20*lift, cx = left+273;
      if (active) {
        raised(x,y,w,h);
        crimson(x,y,w,h);
        d->PushClipRect(at(x,y),at(x+w,y+h),true);
        picture(logo, cx, y+h*.75f, w*1.1f, 28);
        d->PopClipRect();
      }
      picture(logo, cx, 208, 86);
      box(cx-17, 247, 34, 3, stripe);
      if (matchup) {
        for (int team : {0,1}) {
          const float tx = cx+(team ? 149 : -149);
          headline(tx, 301, 109, type, std::string(schedule::kClubs[team ? game->home : game->away]), 202);
          box(tx-35, 354, 70, 5, stripe);
        }
        d->AddCircle(at(cx,305), 22*s, type, 48, 1.5f*s);
        headline(cx,305,20,type,"VS",35);
        for (int dir : {-1,1}) box(cx+(dir == -1 ? -51 : 22),305,29,1,type);
        label(cx, 422, 20, type, game->date.data(), 470, true);
      } else {
        headline(cx,311,68,white,items[0],494);
        box(cx-35, 366, 70, 5, stripe);
      }
    } else caption(left+273, 303, items[0], 468, false);
    if (shown > 0) {
      const bool lower = shown < paired;
      const float lift = rail.lift[shown];
      const float x = left + (lower ? (lobby ? 1 : shown-1)*pitch : 552+(shown-paired)*pitch) - 11*lift;
      const float y = (lower ? 454 : top) - 9*lift;
      const float w = width+22*lift, h = (lower ? 134 : height)+18*lift;
      raised(x,y,w,h);
      crimson(x,y,w,h);
      if (!lower) {
        d->PushClipRect(at(x,y), at(x+w,y+h), true);
        picture(logo, x+w/2, y+h*.57f, 510, 45);
        d->PopClipRect();
        picture(logo, x+w/2, y+99, 111);
      }
      caption(x+w/2, y+h*(lower ? .46f : .54f), items[shown], w-40, true);
    }
    target(left,top,546,282,kPadY,"?tile",0);
    if (lobby) target(left,454,width,134,kPadY);
    for (int i=1; i<count; ++i) {
      const bool lower = i < paired;
      const float x = left + (lower ? (lobby ? 1 : i-1)*pitch : 552+(i-paired)*pitch);
      target(x,lower ? 454 : top,width,lower ? 134 : height,kPadY,"?tile",i);
    }
    d->PopClipRect();
    command(105, 663, "dpad_all", "Navigate", 162);
    command(267, 663, "a", "Advance", 153);
    command(420, 663, "b", "Back", 130);
    if (!news.empty()) label(756, 663, 16, muted, news, 182);
    guide(1210, 663, burgundy);
  }
};

// The board is a window so the stock player-picture layer stays underneath it.
using FrontFields = std::vector<lobby_pictures::MenuField>;
bool DrawSideBoard(FrontArt& art, const FrontFields& fields, const std::string& user, bool paint) {
  struct Slot {
    std::string name, position;
    bool ready = false;
  } slots[2][6];
  std::string teams[2], clock;
  std::vector<std::string> waiting;
  int localCount = 0, extras = 0;
  for (const auto& f : fields) {
    if (f.text.empty()) continue;
    const int side = f.x > 640;
    if (std::abs(f.y - 119) < 6 && f.text != "HOME" && f.text != "AWAY" && f.text != "SIDE SELECT")
      teams[side] = f.text;
    if (std::abs(f.x - 534) < 8 && std::abs(f.y - 180) < 6) clock = f.text;
    if (f.y < 190 || f.y >= 600) continue;
    if (f.text == user) ++localCount;
    if (std::abs(f.x - 563) < 8) {
      if (std::find(waiting.begin(), waiting.end(), f.text) == waiting.end())
        waiting.push_back(f.text);
      continue;
    }
    const int row = int(std::floor((f.y - 195) / 65));
    if (row < 0 || row >= 6) {
      ++extras;
      continue;
    }
    Slot& slot = slots[side][row];
    const float ry = f.y - (195 + row * 65);
    if (std::abs(ry - 37) < 7 && std::abs(f.x - (side ? 843 : 394)) < 8) {
      slot.position = f.text;
    } else if (f.text == "Ready") {
      slot.ready = true;
    } else if (std::abs(ry - 6) < 8) {
      slot.name = f.text;
    } else {
      ++extras;  // an animating or unrelated field; ignore while the board is stable
    }
  }
  if (localCount != 1 || user.empty() || extras > 6) return false;
  for (int side : {0, 1}) {
    if (teams[side].empty()) return false;
    for (const auto& slot : slots[side])
      if (slot.position.empty()) return false;
  }
  if (waiting.size() > 12) {
    auto mine = std::find(waiting.begin(), waiting.end(), user);
    if (mine != waiting.end()) std::swap(*mine, waiting[11]);
    waiting.resize(12);
  }
  // Commit the players and the command strip together. Extra fields
  // from a fade can otherwise draw an empty or duplicated row of buttons.
  std::vector<std::pair<const char*, std::string>> actions;
  for (const auto& f : fields) {
    if (f.y <= 600 || f.y >= 630 || f.x >= 1100) continue;
    const char* icon = nullptr;
    if (f.text == "Back" || f.text == "Unready") icon = "b";
    if (f.text == "Set Ready" || f.text == "Ready Team") icon = "a";
    if (f.text == "Change Team") icon = "y";
    if (f.text == "Change Jersey") icon = "x";
    if (f.text == "List members") icon = "l3";
    if (!icon) continue;
    if (std::any_of(actions.begin(), actions.end(), [&](const auto& action) {
          return std::string_view(action.first) == icon;
        })) return false;
    const bool invite = f.text == "List members" && online::LeftStickInvites();
    actions.emplace_back(icon, invite ? "Invite friends" : f.text);
  }
  if (actions.empty()) return false;
  int players = int(waiting.size());
  for (const auto& side : slots)
    for (const auto& slot : side) {
      players += !slot.name.empty();
    }
  nhl::online::SetFormatBoard(players);
  if (!paint) return true;
  FrontCanvas c{art};
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize(c.ds);
  ImGui::Begin("##side_board", nullptr, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
  c.d = ImGui::GetWindowDrawList();
  c.d->PushClipRectFullScreen();
  // Reserve room for all twelve unassigned skaters before sizing the art.
  const float start = std::clamp(595.f - 27.f * waiting.size(), 271.f, 452.f);
  const float jerseySize = std::max(0.f,std::min(196.f, start - 188.f));
  const float jerseyY = waiting.empty() ? 320.f : (155.f + start - 32.f) / 2;
  c.header("SIDE SELECT", user);
  const bool three = nhl::online::ThreeOnThree();
  if (nhl::online::OnlineTeamPlay()) {
    const bool arcade = nhl::online::ArcadeThrees();
    if (arcade) {
      c.gradient(241,30,190,42,IM_COL32(7,62,147,255),IM_COL32(0,120,184,255));
      c.headline(336,51,27,c.white,"THREES ARCADE",172);
    } else {
      c.crimson(241, 30, 89, 42);
      c.headline(285, 51, 29, c.white, three ? "3v3" : "5v5", 74);
    }
    c.label(arcade ? 451 : 351, 51, 19, c.muted, std::to_string(players) + (players == 1 ? " player" : " players"), 148);
    if (nhl::online::FormatHost()) {
      c.card(529, 22, 222, 58, c.paper, 8);
      c.command(560, 51, "select", "Lobby setup", 184);
    }
    c.command(766, 51, "start", "Settings", 160);
  }
  c.raised(475, 116, 330, 483);
  c.gradient(475, 116, 330, 483, c.paper2, c.paper);
  for (int side : {0, 1}) {
    const float x = side ? 820 : 60;
    const int team = ClubIndex(teams[side]);
    const ImU32 accent = ClubTint(team);
    c.raised(x, 116, 400, 483);
    c.panel(x, 116, 400, 171, team, side != 0);
    c.d->PushClipRect(c.at(x,116), c.at(x+400,287), true);
    c.glow(x+(side ? 75 : -165), 25, 490, 325, c.white, 78);
    c.d->AddEllipse(c.at(x+200,302), {294*c.s,149*c.s}, IM_COL32(255,255,255,23), 0, 80, 22*c.s);
    c.d->PopClipRect();
    const float logoX = x + (side ? 319 : 81);
    const float nameX = x + (side ? 125 : 275);
    c.picture(ClubLogo(team), logoX, 201, 163);
    c.label(nameX, 166, 17, c.ice, side ? "HOME" : "AWAY", 203, true);
    c.label(nameX, 212, 36, c.white, teams[side], 215, true, g_menu_bold);
    c.box(nameX - 24, 250, 48, 3, c.white);
    const auto jersey = menu_kbm::Jersey(team);
    c.picture(jersey.empty() ? ClubLogo(team) : jersey, side ? 720 : 560, jerseyY,
              jersey.empty() ? std::min(143.f, jerseySize) : jerseySize);
    for (int i = 0; i < 6; ++i) {
      const auto& slot = slots[side][i];
      const float y = 287 + i * 52;
      const bool mine = slot.name == user;
      const bool empty = slot.name.empty();
      const auto bg = i % 2 ? (c.dark ? IM_COL32(31, 32, 38, 255) : IM_COL32(238, 238, 235, 255)) : c.paper;
      if (empty) {
        c.gradient(x, y, 400, 52, bg, c.paper);
        c.box(x, y, 5, 52, accent);
        c.headline(x+39, y+26, 25, accent, slot.position, 51);
        const int other = i == 1 || i == 3 ? i + 1 : i - 1;
        if (three && i >= 1 && i <= 4 && !slots[side][other].name.empty())
          c.label(x+79, y+26, 18, c.muted, i <= 2 ? "Wing taken" : "Defense taken", 300);
        else
          c.box(x+77, y+25, 19, 2, IM_COL32(166, 169, 174, 255));
        continue;
      }
      c.banner(slot.name, x, y, 400, 52, mine);
      c.box(x, y, 62, 52, mine ? c.red : accent);
      c.headline(x+31, y+26, 25, c.white, slot.position, 49);
      DrawPerson(c.d, art.drawer, slot.name, c.at(x+90, y+26), 35*c.s, 1, accent, c.white, g_menu_bold);
      c.label(x+117, y+26, 21, c.nameColor(slot.name, c.white, false), slot.name, slot.ready ? 184 : 266, false, g_menu_bold);
      if (slot.ready) {
        c.d->AddRectFilled(c.at(x+313,y+11), c.at(x+390,y+41), IM_COL32(0,92,62,245), 4*c.s);
        c.headline(x+351, y+26, 21, c.white, "READY", 67);
      }
    }
  }
  c.crimson(475, 116, 330, 39);
  c.headline(640, 135, 27, c.white, clock.empty() ? "TEAM PLAY" : clock, 290);
  if (waiting.empty()) {
    c.box(475, 535, 330, 3, c.rule);
    c.d->AddCircle(c.at(640, 536), 51 * c.s, c.rule, 80, 3 * c.s);
    c.d->AddCircleFilled(c.at(640, 539), 39*c.s, c.burgundy, 80);
    c.d->AddCircleFilled(c.at(640, 536), 39*c.s, c.red, 80);
    c.glow(601, 497, 78, 61, c.white, 55);
    c.label(640, 536, 32, c.white, "VS", 72, true, g_front_display);
  } else {
    c.headline(640, start-16, 21, c.muted, "CHOOSE A SIDE", 293);
    const float step = std::min(51.f, (595-start) / waiting.size());
    for (int i = 0; i < int(waiting.size()); ++i) {
      const bool mine = waiting[i] == user;
      const float y = start + i * step;
      c.banner(waiting[i], 480, y, 320, step-2, mine);
      if (mine) {
        const float mid = y + (step - 2) / 2;
        for (int dir : {-1, 1})
          c.d->AddTriangleFilled(c.at(640 + dir * 149, mid), c.at(640 + dir * 140, mid - 6),
                                 c.at(640 + dir * 140, mid + 6), c.white);
      }
      c.label(640, y + (step - 2) / 2, std::min(21.f, step - 6), c.nameColor(waiting[i], c.white, false), waiting[i], 255, true, g_menu_bold);
    }
  }
  int localSide = -1;
  bool ready = false;
  for (int side : {0,1}) for (const auto& slot : slots[side])
    if (slot.name == user) { localSide = side; ready = slot.ready; }
  auto available = [&](std::string_view key) {
    return std::any_of(actions.begin(),actions.end(),[&](const auto& a) { return key == a.first; });
  };
  for (int side : {0,1}) {
    const float x = side ? 820 : 60;
    const int direction = side ? kPadDpadRight : kPadDpadLeft;
    if (localSide == side && available("y")) c.target(x,116,400,171,kPadY);
    if (localSide == side && available("x"))
      c.target(side ? 640 : 475,jerseyY-jerseySize/2,165,jerseySize,kPadX);
    if (ready) {
      for (int i=0;i<6;++i) if (slots[side][i].name == user && available("b"))
        c.target(x,287+i*52,400,52,kPadB);
      continue;
    }
    if (localSide < 0) c.target(x,116,400,171,direction);
    if (localSide >= 0 && localSide != side) continue;
    for (int i=0;i<6;++i) {
      const auto& slot = slots[side][i];
      if (slot.name == user && available("a")) c.target(x,287+i*52,400,52,kPadA);
      if (!slot.name.empty()) continue;
      const int other = i==1 || i==3 ? i+1 : i-1;
      if (three && i>=1 && i<=4 && !slots[side][other].name.empty() && slots[side][other].name != user) continue;
      if (localSide<0) c.target(x,287+i*52,400,52,direction,"?enter",i);
      else c.target(x,287+i*52,400,52,kPadDpadDown,"?position",i);
    }
  }
  if (localSide>=0 && !ready)
    c.target(475,jerseyY+jerseySize/2,330,599-jerseyY-jerseySize/2,localSide ? kPadDpadLeft : kPadDpadRight);
  c.label(640, 635, 19, c.muted, "Left / Right   Team       Up / Down   Position", 1100, true);
  float left = 640 - 112 * float(actions.size());
  for (auto& [icon, caption] : actions) {
    c.command(left, 677, icon, caption, 220);
    left += 224;
  }
  c.d->PopClipRect();
  ImGui::End();
  return true;
}

// A single editor for the physical keyboard, pointer and pad. Text never
// becomes a guest navigation key or part of the front-end field snapshot.
void DrawLobbyForm(FrontCanvas& c, online::RoomForm form, uint16_t pressed, const std::string& user, bool covered) {
  using online::RoomForm;
  struct Editor {
    RoomForm form{};
    std::string name, password, warning;
    int field = 0, key = 0;
    bool caps = false, pending = false;
  };
  static Editor e;
  static double transition = 0;
  if (e.form != form) {
    if (form == RoomForm::None) transition = ImGui::GetTime()+1.25;
    e = {};
    e.form = form;
    e.field = form == RoomForm::Password;
  }
  if (form == RoomForm::None) {
    if (covered) transition = 0;
    if (ImGui::GetTime()<transition) c.boot(menu_kbm::BootScreen::Loading);
    return;
  }
  auto& io = ImGui::GetIO();
  ImGui::SetNextFrameWantCaptureKeyboard(true);

  const bool create = form == RoomForm::Create;
  auto hit = [&](float x,float y,float w,float h) {
    return ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(c.at(x,y),c.at(x+w,y+h),false);
  };
  auto key = [](ImGuiKey k) { return ImGui::IsKeyPressed(k,false); };
  const bool back = (pressed & kPadB) || key(ImGuiKey_Escape) || ImGui::IsMouseClicked(1) || hit(60,631,145,68);
  if (create && (key(ImGuiKey_Tab) || hit(227,638,225,50) || (pressed & kPadLShoulder))) e.field ^= 1;
  if (create && hit(93,221,455,76)) e.field = 0;
  if (hit(93,340,455,76)) e.field = 1;
  if (pressed & kPadDpadLeft) e.key = (e.key+35)%36;
  if (pressed & kPadDpadRight) e.key = (e.key+1)%36;
  if (pressed & kPadDpadUp) e.key = (e.key+27)%36;
  if (pressed & kPadDpadDown) e.key = (e.key+9)%36;
  if ((pressed & kPadY) || hit(635,493,160,60)) e.caps = !e.caps;
  std::string& value = e.field ? e.password : e.name;
  auto append = [&](unsigned ch) {
    if (value.size() < 12 && ch <= 126 && (ch >= 33 || (!e.field && ch == 32 && !value.empty()))) {
      value += char(ch);
      e.warning.clear();
    }
  };
  for (auto ch : io.InputQueueCharacters) append(ch);
  if (((pressed & kPadX) || ImGui::IsKeyPressed(ImGuiKey_Backspace) || hit(1000,493,168,60)) && !value.empty())
    value.pop_back();
  if (!e.field && hit(810,493,174,60)) append(' ');
  c.d = ImGui::GetForegroundDrawList();
  c.header(create ? "CUSTOM LOBBY" : "JOIN LOBBY",user);
  c.raised(60,139,1160,452);
  c.gradient(60,139,1160,452,c.paper,c.paper2);
  c.box(60,139,1160,5,c.red);
  c.label(94,190,21,c.muted,"LOBBY NAME",455,false,g_menu_bold);
  c.label(94,317,21,c.muted,create ? "PASSWORD   /   OPTIONAL" : "PASSWORD",455,false,g_menu_bold);
  c.label(635,190,21,c.muted,"TYPE OR SELECT A KEY",538,false,g_menu_bold);
  const char* chars = e.caps ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" : "abcdefghijklmnopqrstuvwxyz0123456789";
  for (int i=0;i<36;++i) {
    const float x = 635+i%9*60, y = 221+i/9*66;
    if (hit(x,y,55,60)) { e.key = i; append(chars[i]); }
    c.box(x,y,55,60,i == e.key ? c.red : c.paper2);
    c.hover(x,y,55,60);
    c.label(x+27,y+29,25,i == e.key ? c.white : c.ink,std::string(1,chars[i]),50,true,g_menu_bold);
  }
  if (pressed & kPadA) append(chars[e.key]);
  c.command(635,523,"y","Shift",160);
  c.command(1000,523,"x","Delete",173);
  if (!e.field) c.label(895,523,21,c.ink,"Space",155,true);
  for (int i=0;i<2;++i) {
    const float y = 221+i*119;
    c.box(93,y,455,76,c.paper2);
    c.box(93,y+73,455,3,i == e.field ? c.red : IM_COL32(205,205,205,255));
    std::string text = i ? std::string(e.password.size(), '*') : create ? e.name : online::LobbyInfo("").name;
    if (i == e.field && int(ImGui::GetTime()*2)%2 == 0) text += "|";
    c.label(113,y+38,29,c.ink,text,415,false,g_menu_bold);
  }
  const bool next = hit(485,638,205,50) || (pressed & kPadStart) || key(ImGuiKey_Enter) || key(ImGuiKey_KeypadEnter);
  if (!e.pending && (back || next || hit(93,493,455,64))) {
    if (!back && create && e.name.size()<3) { e.field = 0; e.warning = "Use at least 3 characters for the name"; }
    else if (!back && next && !e.field) e.field = 1;
    else if (!back && (!create || !e.password.empty()) && e.password.size()<3) {
      e.field = 1;
      e.warning = "Use at least 3 characters for the password";
    } else {
      online::SubmitRoomForm(back,e.name,back ? "" : e.password);
      e.password.clear();
      e.pending = true;
    }
  }
  c.label(94,452,19,e.warning.empty() ? c.muted : c.red,e.warning.empty() ? "3 to 12 characters per entry" : e.warning,456);
  c.crimson(93,493,455,64);
  c.headline(320,525,34,c.white,create ? "Create lobby" : "Join lobby",405);
  c.hover(93,493,455,64);
  if (create) c.hover(93,221,455,76);
  c.hover(93,340,455,76);
  if (!e.field) c.hover(810,493,174,60);
  c.command(60,663,"b","Back",142);
  if (create) c.command(227,663,"lb","Switch field",225);
  c.command(485,663,"start",e.field ? "Submit" : "Next",205);
}

bool SessionRoom(const std::string& screen) {
  return screen == "TEAM PLAY LOBBY" || screen == "DROP-IN LOBBY" ||
         (!screen.empty() && screen != "SIDE SELECT" && screen != "CREATE GAME SESSION" &&
          screen != "LOBBY" && online::RoomSessions().open);
}

void DrawSessions(FrontCanvas& c, const std::string& screen, const std::string& user) {
  const auto grid = online::RoomSessions();
  const int count = int(grid.games.size());
  constexpr int columns = online::kRoomColumns;
  const bool split = grid.split();
  c.header(screen,user);
  if (!count) {
    c.label(60,136,21,c.muted,"OPEN SESSIONS",325,false,g_menu_bold);
    c.card(60,168,1160,410,c.paper,12);
    c.d->PushClipRect(c.at(60,168),c.at(1220,578),true);
    c.d->AddCircle(c.at(640,365),285*c.s,IM_COL32(150,24,48,12),128,8*c.s);
    c.box(60,364,1160,4,IM_COL32(150,24,48,10));
    c.headline(640,324,57,c.ink,grid.loaded ? "No open sessions" : "Finding sessions",960);
    if (grid.loaded) {
      c.label(640,394,23,c.muted,"Create a 3v3, 5v5 or Threes Arcade session. Invite friends from Side Select.",955,true);
    }
    c.d->PopClipRect();
  }
  const ImU32 blue = IM_COL32(7,76,155,255), orange = IM_COL32(255,125,34,255);
  auto session = [&](int i, int slot, float top) {
    const auto& game = grid.games[i];
    const bool selected = grid.selected == i;
    const float w = 376, h = split ? 186 : 201;
    const float x = 60 + slot%columns*(w+16);
    const float y = top + slot/columns*218;
    const ImU32 fg = selected ? c.white : c.ink, sub = selected ? c.ice : c.muted;
    const ImU32 accent = game.arcade ? blue : c.red;
    if (selected) c.raised(x,y,w,h);
    if (game.arcade) {
      if (selected) c.gradient(x,y,w,h,blue,IM_COL32(0,116,175,255));
      else c.gradient(x,y,w,h,c.paper,IM_COL32(209,238,255,255));
      c.box(x,y,6,h,orange);
    } else if (selected) c.crimson(x,y,w,h);
    else c.gradient(x,y,w,h,c.paper,c.paper2);
    c.d->PushClipRect(c.at(x,y),c.at(x+w,y+h),true);
    const ImU32 rink = selected ? IM_COL32(255,255,255,45) : IM_COL32(86,64,73,27);
    const float mid = y+h*.43f, r = h*.35f, cx = x+w-r*.53f;
    c.d->AddCircle(c.at(cx,mid),r*c.s,rink,72,4*c.s);
    c.d->AddCircleFilled(c.at(cx,mid),r*.14f*c.s,rink,32);
    for (int sign : {-1,1}) c.box(cx-r-17,mid-1+sign*r*.14f,18,3,rink);
    const float pad = 24;
    c.label(x+pad,y+pad+7,18,sub,game.live ? "IN PROGRESS  "+game.state : "SESSION  "+std::to_string(game.id),
            w-2*pad,false,g_menu_bold);
    c.label(x+pad,mid,game.arcade ? 48 : 72,selected ? fg : accent,
            game.arcade ? "THREES ARCADE" : game.three ? "3v3" : "5v5",w-2*pad,false,g_front_display);
    const float textY = y+h-pad-29;
    c.label(x+pad,textY,20,fg,std::to_string(game.players)+" / "+std::to_string(game.capacity)+" players",
            w*.48f,false,g_menu_bold);
    c.label(x+w-pad,textY,18,sub,std::to_string(game.open)+" open",w*.4f,false,nullptr,true);
    const float step = (w-2*pad)/game.capacity;
    for (int j=0;j<game.capacity;++j)
      c.box(x+pad+step*j,y+h-pad-5,step-4,6,j<game.players ? (selected ? fg : accent) :
            selected ? IM_COL32(255,255,255,82) : c.divider);
    c.d->PopClipRect();
    if (c.hover(x,y,w,h)) pointer = {kPadA,nullptr,-1,game.id};
  };
  auto section = [&](int begin, int end, float y, bool arcade) {
    if (begin == end) return;
    const int size = end-begin, pageSize = columns*(split ? 1 : 2);
    const int page = grid.selected >= begin && grid.selected < end ? (grid.selected-begin)/pageSize : 0;
    const int first = begin + page*pageSize;
    const std::string pages = size > pageSize ? "Page " + std::to_string(page+1) + "   /   " +
          std::to_string((size+pageSize-1)/pageSize) : std::to_string(size) + (size == 1 ? " session" : " sessions");
    c.label(60,y,21,arcade ? blue : c.muted,arcade ? "THREES ARCADE" : split ? "EASHL DROP-IN" : "OPEN SESSIONS",325,false,g_menu_bold);
    c.label(1220,y,19,c.muted,pages,330,false,g_menu_bold,true);
    for (int i=first; i<std::min(end,first+pageSize); ++i) session(i,i-first,y+(split ? 22 : 32));
  };
  section(0,grid.regular,136,false);
  section(grid.regular,count,split ? 380 : 136,true);
  if (count) c.command(60,663,"a","Join session",194);
  c.command(count ? 267 : 60,663,"x","Create session",208);
  c.command(490,663,"b","Back",120);
  c.command(627,663,"lb","Chat",138);
  c.command(779,663,"rb","Invite to room",233);
  c.guide(1210,663,c.red);
}

bool DrawOnlineMenu(FrontCanvas& c, const FrontFields& fields, const std::string& screen,
                    const std::string& user, bool paint) {
  const bool list = screen == "LOBBY";
  if (SessionRoom(screen)) {
    if (paint) {
      ImGui::SetNextWindowPos({0,0});
      ImGui::SetNextWindowSize(c.ds);
      ImGui::Begin("##sessions",nullptr,ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
      c.d = ImGui::GetWindowDrawList();
      c.d->PushClipRectFullScreen();
      DrawSessions(c,screen,user);
      c.d->PopClipRect();
      ImGui::End();
    }
    return true;
  }
  const bool create = screen == "CREATE GAME SESSION";
  if (!create && !list) return false;
  std::vector<std::string> rows, values;
  struct Detail { std::string label, value; } details[5];
  std::string selected, sort;
  for (const auto& f : fields) {
    if (list) {
      if (std::abs(f.x - 223) < 3 && f.y > 150 && f.y < 570) rows.push_back(f.text);
      if (std::abs(f.x - 523) < 3 && f.y > 150 && f.y < 570) values.push_back(f.text);
      if (f.y >= 357 && f.y <= 457) {
        auto& detail = details[int(std::round((f.y - 359) / 24))];
        if (std::abs(f.x - 663) < 3) detail.label = f.text;
        if (std::abs(f.x - 849) < 3) detail.value = f.text;
      }
    } else {
      if (std::abs(f.x - 707) < 3 && std::abs(f.y - 216) < 3) selected = f.text;
      if (f.y >= 269 && f.y < 510) {
        if (std::abs(f.x - 193) < 3) rows.push_back(f.text);
        else if (std::abs(f.x - 659) < 3) {
          values.resize(1 + size_t(std::round((f.y - 272) / 28)));
          values.back() = f.text;
        } else return false;
      }
    }
  }
  if (list) {
    if (rows.empty()) return false;
    selected = rows.size()==1 ? rows.front() : online::LobbyInfo("").name;
    sort = "LOBBIES";
  }
  if (rows.empty() || rows.size() > 14 || std::find(rows.begin(), rows.end(), selected) == rows.end()) return false;
  if (!paint) return true;
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize(c.ds);
  ImGui::Begin("##online_board", nullptr, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
  c.d = ImGui::GetWindowDrawList();
  c.d->PushClipRectFullScreen();
  c.header(screen, user);
  if (list && rows.size() == 1 && (selected == "Team Play Lobby" || selected == "Drop-In Lobby")) {
    // Two cards: Left/Right focus one (menu_kbm::MarkChoicePair), A opens it; hover focuses too.
    menu_kbm::MarkChoicePair();
    if (c.hover(60,175,661,352)) menu_kbm::SetChoicePairFocus(0);
    else if (c.hover(738,175,482,352)) menu_kbm::SetChoicePairFocus(1);
    const bool second = menu_kbm::ChoicePairFocus() == 1;
    const auto card = [&](float x, float w, bool on) {
      if (on) { c.raised(x,175,w,352); c.crimson(x,175,w,352); }
      else c.gradient(x,175,w,352,c.paper,c.paper2);
    };
    card(60,661,!second);
    card(738,482,second);
    c.headline(390,289,76,second ? c.red : c.white,selected,574);
    c.label(390,365,22,second ? c.ink : c.white,"Browse 3v3, 5v5 and Threes Arcade sessions",570,true);
    c.box(346,413,88,4,second ? c.red : c.white);
    c.headline(979,289,58,second ? c.white : c.red,"Custom lobby",430);
    c.label(979,365,22,second ? c.white : c.ink,"Create a separate room for your group",432,true);
    c.box(941,413,76,4,second ? c.white : c.red);
    c.target(60,175,661,352,kPadA);
    c.target(738,175,482,352,kPadY);
    c.command(60,663,"a","Select",170);
    c.command(245,663,"y","Create custom lobby",250);
    c.command(505,663,"dpad_lr","Change",190);
    c.command(710,663,"b","Back",130);
    c.command(855,663,"select","Help",150);
    c.guide(1210,663,c.red);
    c.d->PopClipRect();
    ImGui::End();
    return true;
  }
  c.label(72, 146, 20, c.muted, create ? "SETTINGS" : sort, 660);
  const float step = std::min(58.f, 432.f / rows.size());
  for (size_t i = 0; i < rows.size(); ++i) {
    const bool active = rows[i] == selected;
    const float y = 174 + i * step;
    if (active) c.focus(58, y, 687, step - 4);
    else c.card(58, y, 687, step - 4, c.paper, 12);
    c.label(96, y + step / 2 - 2, 21, active ? c.white : c.ink, rows[i], list ? 318 : 425);
    if (list && online::LobbyInfo(rows[i]).locked)
      c.label(423,y+step/2-2,16,active ? c.white : c.red,"LOCKED",112,false,g_menu_bold);
    if (i < values.size()) c.label(550, y + step / 2 - 2, 21, active ? c.white : c.ink, values[i], 144);
    if (list) {
      const auto room = online::LobbyInfo(rows[i]);
      if (room.index>=0) c.target(58,y,687,step-4,kPadA,"?mouse",room.index);
    } else {
      c.label(486,y+step/2-2,23,active ? c.white : c.red,"<",35,true);
      if (!active) c.label(716,y+step/2-2,23,c.red,">",35,true);
      c.target(58,y,453,step-4,kPadDpadLeft,"?setting",int(i));
      c.target(511,y,234,step-4,kPadDpadRight,"?setting",int(i));
    }
  }
  c.raised(758, 174, 452, 426);
  c.gradient(758, 174, 452, 426, c.night, IM_COL32(47, 47, 53, 255));
  c.box(948, 175, 72, 5, c.red);
  c.box(790, 269, 388, 1, IM_COL32(255, 255, 255, 70));
  c.label(984, 230, 30, c.white, selected, 398, true, g_menu_bold);
  if (list) {
    for (int i = 0; i < 5; ++i) {
      c.label(790, 304 + i * 49, 19, c.ice, details[i].label, 167);
      c.label(965, 304 + i * 49, 21, c.white, details[i].value, 220);
    }
    c.label(984,560,20,c.white,online::LobbyInfo(selected).locked ? "Password required" : "Open lobby",398,true);
  } else
    c.picture(ps_buttons::ActiveIcons() == ps_buttons::Icons::PlayStation ?
              "artassets/controllerbig/controller_ps3.big" :
              "artassets/controllerbig/controller_360.big", 984, 392, 288);
  const float footer = create ? 656 : 680;
  c.command(72, footer, "a", list ? "Join room" : "Create session", 255);
  if (list) c.command(327, footer, "y", "Create custom lobby", 255);
  else c.command(327, 656, "dpad_lr", "Change", 230);
  c.command(582, footer, "b", "Back", 190);
  c.guide(1210, footer, c.red);
  c.d->PopClipRect();
  ImGui::End();
  return true;
}

// Play Now / Select Teams. The native page: away team at x 191, home at x 640 (city y 363,
// nickname y 385), league names at y 97, help strip at y 608. The controller's side comes from
// the screen's trace (online::ControllerSide). Left / Right moves the controller between away,
// neutral and home; Up / Down changes the team it sits on.
// Select Jerseys (after Advance) has the same layout without cities; it shows each team's
// jersey (menu_kbm::Jersey) and Up / Down changes the kit.
bool DrawPlayNowTeams(FrontArt& art, const FrontFields& fields, const std::string& user, bool paint,
                      bool jerseys = false) {
  std::string city[2], name[2], league[2];
  std::vector<std::pair<const char*, std::string>> actions;
  for (const auto& f : fields) {
    if (f.text.empty()) continue;
    const int side = f.x >= 600 ? 1 : 0;  // 0 away, 1 home
    if (std::abs(f.y - 363) < 4) city[side] = f.text;
    else if (std::abs(f.y - 385) < 4) name[side] = f.text;
    else if (std::abs(f.y - 97) < 4) league[side] = f.text;
    else if (std::abs(f.y - 608) < 6 && f.x < 1100) {
      const char* icon = f.text == "Advance" ? "a" : f.text == "Random Team" ? "x" :
                         f.text == "Random League" ? "y" : f.text == "Enable Custom AI" ||
                         f.text == "Disable Custom AI" ? "rb" : nullptr;
      if (icon && std::none_of(actions.begin(), actions.end(),
                               [&](const auto& a) { return std::string_view(a.first) == icon; }))
        actions.emplace_back(icon, f.text);
    }
  }
  if (name[0].empty() || name[1].empty()) return false;
  const int teams[2] = {ClubIndexAnyCase(name[0]), ClubIndexAnyCase(name[1])};
  // Select Jerseys shows no cities: keep each side's from Select Teams while its team is unchanged.
  static std::string kept_city[2], kept_name[2];
  for (int side : {0, 1}) {
    if (!city[side].empty()) kept_city[side] = city[side], kept_name[side] = name[side];
    else if (kept_name[side] == name[side]) city[side] = kept_city[side];
  }
  g_play_now_away = teams[0] >= 0 ? std::string(kClubNames[teams[0]]) : name[0];
  g_play_now_home = teams[1] >= 0 ? std::string(kClubNames[teams[1]]) : name[1];
  if (!paint) return true;
  // ControllerSide: 0 home, 1 away, 2 neutral. Drawn side: 0 away, 1 home, -1 neutral.
  const int pad = online::ControllerSide(0);
  const int on = pad == 1 ? 0 : pad == 0 ? 1 : -1;
  FrontCanvas c{art};
  ImGui::SetNextWindowPos({0, 0});
  ImGui::SetNextWindowSize(c.ds);
  ImGui::Begin("##play_now_teams", nullptr, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
  c.d = ImGui::GetWindowDrawList();
  c.d->PushClipRectFullScreen();
  // The Drop-In Side Select board (DrawSideBoard), one to one: team headers, six position rows
  // a side, the jerseys facing off in the middle column and the player waiting there until a
  // side is picked. The local player stands in the C row of the side the controller is on.
  // Jerseys: Drop-In's kit picker (the "##kit_picker" page), one panel a side; the side the
  // controller is on is the active one.
  if (jerseys) {
    c.header("SELECT JERSEY", user);
    for (int side : {0, 1}) {
      const bool active = on == side;
      const int team = teams[side];
      const float x = side ? 648 : 60;
      c.raised(x, 116, 572, 482);
      c.gradient(x, 116, 572, 482, c.paper, c.paper2);
      c.panel(x, 116, 253, 482, team, side != 0);
      auto jersey = menu_kbm::Jersey(team);
      std::string kit = "Home";
      if (const auto at = jersey.find("jersey_1_"); at != std::string::npos) {
        auto shirt = jersey;
        shirt[at + 7] = '0';
        if (art.get(shirt)) jersey = shirt;
        const auto dot = jersey.rfind('.'), cut = jersey.rfind('_', dot);
        const int index = std::atoi(jersey.substr(cut + 1, dot - cut - 1).c_str());
        kit = index == 0 ? "Home" : index == 1 ? "Away" : "Alternate " + std::to_string(index - 1);
      }
      c.picture(ClubLogo(team), x + 126, 300, 214);
      c.label(x + 126, 424, 20, c.ice, side ? "HOME" : "AWAY", 220, true);
      c.headline(x + 126, 462, 42, c.white, team >= 0 ? std::string(kClubNames[team]) : name[side], 222);
      if (jersey.empty()) c.picture(ClubLogo(team), x + 412, 331, 245);
      else c.picture(jersey, x + 412, 332, 354);
      if (active) c.crimson(x + 253, 548, 319, 50);
      c.label(x + 412, 573, 23, active ? c.white : c.muted, kit, 246, true, g_menu_bold);
      if (active) {
        for (int dir : {-1, 1}) {
          const float y = dir < 0 ? 200 : 480;
          c.target(x + 253, y - 48, 319, 96, dir < 0 ? kPadDpadUp : kPadDpadDown);
          c.d->AddTriangleFilled(c.at(x + 279, y + dir * 6), c.at(x + 271, y - dir * 4), c.at(x + 287, y - dir * 4), c.red);
        }
      } else {
        c.target(x, 116, 572, 482, side ? kPadDpadRight : kPadDpadLeft);
      }
    }
    c.command(60, 663, "a", "Advance", 160);
    c.command(220, 663, "b", "Back", 160);
    c.command(380, 663, "dpad_all", "Change Jersey / Side", 280);
    c.d->PopClipRect();
    ImGui::End();
    return true;
  }
  c.header("PLAY NOW", user);
  const bool waiting = on < 0;
  const float start = waiting ? 595.f - 27.f : 452.f;
  const float jerseySize = std::max(0.f, std::min(196.f, start - 188.f));
  const float jerseyY = waiting ? (155.f + start - 32.f) / 2 : 320.f;
  c.raised(475, 116, 330, 483);
  c.gradient(475, 116, 330, 483, c.paper2, c.paper);
  for (int side : {0, 1}) {
    const float x = side ? 820 : 60;
    const int team = teams[side];
    const ImU32 accent = ClubTint(team);
    c.raised(x, 116, 400, 483);
    c.panel(x, 116, 400, 171, team, side != 0);
    c.d->PushClipRect(c.at(x, 116), c.at(x + 400, 287), true);
    c.glow(x + (side ? 75 : -165), 25, 490, 325, c.white, 78);
    c.d->AddEllipse(c.at(x + 200, 302), {294 * c.s, 149 * c.s}, IM_COL32(255, 255, 255, 23), 0, 80, 22 * c.s);
    c.d->PopClipRect();
    const float logoX = x + (side ? 319 : 81);
    const float nameX = x + (side ? 125 : 275);
    c.picture(ClubLogo(team), logoX, 201, 163);
    c.label(nameX, 166, 17, c.ice, side ? "HOME" : "AWAY", 203, true);
    c.label(nameX, 212, 36, c.white, team >= 0 ? std::string(kClubNames[team]) : name[side], 215, true,
            g_menu_bold);
    c.box(nameX - 24, 250, 48, 3, c.white);
    // Play Now's page loads the kit's full-player picture (jersey_1_<team>_<kit>); the game also
    // ships the shirt alone (jersey_0_...), the picture Drop-In's Side Select shows. Draw that one.
    auto jersey = menu_kbm::Jersey(team);
    if (const auto at = jersey.find("jersey_1_"); at != std::string::npos) {
      auto shirt = jersey;
      shirt[at + 7] = '0';
      if (art.get(shirt)) jersey = shirt;
    }
    c.picture(jersey.empty() ? ClubLogo(team) : jersey, side ? 720 : 560, jerseyY,
              jersey.empty() ? std::min(143.f, jerseySize) : jerseySize);
    // One unlabeled slot a side: the player stands in it on the side the controller is on.
    const float y = 287;
    c.gradient(x, y, 400, 312, c.paper, c.paper2);
    c.box(x, y, 5, 52, accent);
    if (on == side) {
      c.banner(user, x, y, 400, 52, true);
      c.box(x, y, 6, 52, c.red);
      DrawPerson(c.d, art.drawer, user, c.at(x + 40, y + 26), 35 * c.s, 1, accent, c.white, g_menu_bold);
      c.label(x + 67, y + 26, 21, c.nameColor(user, c.white, false), user, 316, false, g_menu_bold);
    } else {
      c.box(x + 27, y + 25, 19, 2, IM_COL32(166, 169, 174, 255));
    }
    if (on == side) {
      c.target(x, 116, 400, 171, kPadDpadUp);
      c.target(x, 287, 400, 312, kPadDpadDown);
    } else {
      c.target(x, 116, 400, 483, side ? kPadDpadRight : kPadDpadLeft);
    }
  }
  c.crimson(475, 116, 330, 39);
  c.headline(640, 135, 27, c.white, jerseys ? "JERSEYS" : "PLAY NOW", 290);
  if (!waiting) {
    c.box(475, 535, 330, 3, c.rule);
    c.d->AddCircle(c.at(640, 536), 51 * c.s, c.rule, 80, 3 * c.s);
    c.d->AddCircleFilled(c.at(640, 539), 39 * c.s, c.burgundy, 80);
    c.d->AddCircleFilled(c.at(640, 536), 39 * c.s, c.red, 80);
    c.glow(601, 497, 78, 61, c.white, 55);
    c.label(640, 536, 32, c.white, "VS", 72, true, g_front_display);
    c.target(475, jerseyY + jerseySize / 2, 330, 599 - jerseyY - jerseySize / 2,
             on ? kPadDpadLeft : kPadDpadRight);
  } else {
    c.headline(640, start - 16, 21, c.muted, "CHOOSE A SIDE", 293);
    const float step = 51.f;
    c.banner(user, 480, start, 320, step - 2, true);
    const float mid = start + (step - 2) / 2;
    for (int dir : {-1, 1})
      c.d->AddTriangleFilled(c.at(640 + dir * 149, mid), c.at(640 + dir * 140, mid - 6),
                             c.at(640 + dir * 140, mid + 6), c.white);
    c.label(640, mid, 21, c.nameColor(user, c.white, false), user, 255, true, g_menu_bold);
  }
  c.label(640, 635, 19, c.muted, jerseys ? "Left / Right   Side       Up / Down   Jersey"
                                         : "Left / Right   Side       Up / Down   Team", 1100, true);
  actions.emplace_back("b", "Back");
  float left = 640 - 112 * float(actions.size());
  for (auto& [icon, caption] : actions) {
    c.command(left, 677, icon, caption, 220);
    left += 224;
  }
  c.d->PopClipRect();
  ImGui::End();
  return true;
}

bool DrawOnlinePage(FrontCanvas& canvas, const FrontFields& fields, const std::string& screen,
                    const std::string& user, bool paint) {
  if (screen == "SIDE SELECT") return DrawSideBoard(canvas.art, fields, user, paint);
  if (screen == "SELECT TEAMS") return DrawPlayNowTeams(canvas.art, fields, user, paint);
  if (screen == "SELECT JERSEYS") return DrawPlayNowTeams(canvas.art, fields, user, paint, true);
  return DrawOnlineMenu(canvas, fields, screen, user, paint);
}

}  // namespace

// NHL_FRONT_TRACE: logs, on change, which branch of DrawFrontEnd owns the frame and the
// native text under it.
// The last main menu drawn, kept across pages (render thread only): drawn again while the
// native main menu fades back in.
static std::string g_home_section;
static std::vector<std::string> g_home_items;
static int g_home_picked = 0;

template <class Fields>
static void FrontWhy(const char* why, const std::string& screen, const std::string& parent, const Fields& fields) {
  static const bool trace = std::getenv("NHL_FRONT_TRACE") != nullptr;
  if (!trace) return;
  static std::string last;
  std::string key = std::string(why) + "|" + screen + "|" + parent;
  if (key == last) return;
  last = key;
  std::string seen;
  for (const auto& f : fields)
    if (seen.size() < 700) seen += fmt::format("|{}@{:.0f},{:.0f},a{:.2f},s{:.2f}", f.text, f.x, f.y, f.alpha, f.scale);
  REXLOG_INFO("[front-why] {} screen='{}' parent='{}' n={} {}", why, screen, parent, fields.size(), seen);
}

bool NhlEnhancementsDialog::DrawFrontEnd(ImGuiIO& io, bool paint) {
  if (io.DisplaySize.x < 320 || io.DisplaySize.y < 180) return false;
  if (!front_art_) front_art_ = std::make_shared<FrontArt>();
  front_art_->drawer = imgui_drawer();
  FrontCanvas canvas{*front_art_};
  const double now = ImGui::GetTime();
  auto shown = [&] {
    front_.last_draw = now;
    front_.online.reset();
    front_.picked = -1;
    return true;
  };
  auto replay = [&] {
    if (!paint) return true;
    if (const auto& page = front_.online) {
      if (DrawOnlinePage(canvas, page->fields, page->screen, page->user, true)) return true;
      canvas.boot(menu_kbm::BootScreen::Loading);
      return true;
    }
    if (front_.picked >= 0)
      canvas.home(front_.section, front_.user, front_.items, front_.picked, front_.news);
    else
      canvas.boot(menu_kbm::BootScreen::Loading);
    return true;
  };
  const auto phase = menu_kbm::Boot();
  // Title preload: the game loads the main menu behind the title until the first press.
  if (menu_kbm::AwaitingPress()) {
    if (paint) canvas.boot(menu_kbm::BootScreen::Title);
    return shown();
  }
  if (phase != menu_kbm::BootScreen::Finished) {
    if (phase == menu_kbm::BootScreen::Title) front_.title_until = now + 6;
    if (phase == menu_kbm::BootScreen::Language) return false;
    if (paint) canvas.boot(menu_kbm::StartQueued() ? menu_kbm::BootScreen::Loading : menu_kbm::BootScreen::Title);
    return shown();
  }
  // A game transition or loading screen can present at the gameplay interval
  // for a moment. Keep the last menu page through a short blip; once the match
  // is really loading or playing, clear the front end and expose the game.
  const bool gameplay = nhl::frame_pacing::InGameplay();
  const auto match = menu_kbm::MatchLoading();
  // Play Now has no Side Select: its intro takes the teams from Select Teams.
  if (match != menu_kbm::MatchPhase::None && match != menu_kbm::MatchPhase::Scoreboard &&
      front_.away_team.empty() && !g_play_now_away.empty() && !g_play_now_home.empty()) {
    front_.away_team = std::exchange(g_play_now_away, {});
    front_.home_team = std::exchange(g_play_now_home, {});
  }
  if (match != menu_kbm::MatchPhase::None && match != menu_kbm::MatchPhase::Scoreboard &&
      !front_.away_team.empty() && !front_.home_team.empty()) {
    if (front_.rink_started < 0) front_.rink_started = now;
    if (gameplay && front_.first_present < 0) front_.first_present = now;
    // Do not cover a real controller prompt, disconnect dialog or return
    // to the lobby. Also release if an alternate pack lacks the scoreboard.
    bool interrupted = false;
    if (!gameplay) {
      for (const auto& f : lobby_pictures::MenuFrame()) {
        if ((std::abs(f.x-193) < 1.1f && std::abs(f.y-450) < 1.1f) ||
            f.text == "Game Manual" || f.text == "TEAM PLAY LOBBY" || f.text == "DROP-IN LOBBY")
          interrupted = true;
      }
    }
    if (!interrupted && (front_.first_present < 0 || now-front_.first_present < 75)) {
      // The movie is opened and paused during loading. Start the team
      // graphics with the first decoded movie frame, when the music starts.
      // Offline matches (Play Now) have no matchup movie: once the loading hub hands over to
      // the game, play the same intro over the game's own (EA SPORTS) opener, then wipe in.
      const bool offlineIntro = menu_kbm::LoadingHubLeft() && !menu_kbm::ArenaVisible() &&
                                (front_.intro_at < 0 || now - front_.intro_at < 8.45);
      if (menu_kbm::ArenaVisible() || offlineIntro) {
        if (front_.intro_at < 0) front_.intro_at = now;
        if (paint) {
          const float elapsed = float(now-front_.intro_at);
          canvas.matchIntro(front_.away_team, front_.home_team, elapsed);
          if (elapsed > 8.27f) canvas.walkoutWipe(std::min(0.f, elapsed-8.45f));
        }
      } else if (front_.intro_at >= 0) {
        if (front_.wipe_at < 0) front_.wipe_at = now;
        if (now-front_.wipe_at < .46) {
          if (paint) canvas.walkoutWipe(float(now-front_.wipe_at));
          return true;
        }
        front_ = {};
        return false;
      } else if (paint) {
        canvas.matchRink(front_.away_team, front_.home_team, float(now-front_.rink_started));
      }
      return true;
    }
    front_ = {};
  } else if (front_.rink_started >= 0) {
    front_ = {};
  }
  if (gameplay) {
    if (front_.last_draw >= 0 && now - front_.last_draw < 0.30) return replay();
    front_ = {};
    return false;
  }
  auto fields = lobby_pictures::MenuFrame();
  std::string section, user, news;
  std::vector<std::string> items;
  int picked = -1, marked = -1;
  bool ambiguous = false;
  float largest = 0;
  bool manual = false, manualAny = false;
  std::string screen, parent;
  bool help = false, setup = false, prompt = false;
  for (const auto& f : fields) {
    if (f.y > 90 && f.y < 600 && f.x > 150 && f.x < 720) prompt = true;
    if (f.y < 165 && (f.text == "What do you consider yourself?" ||
        f.text == "What type of gameplay do you prefer?" ||
        f.text == "What type of controller settings would you like to use?" ||
        f.text.starts_with("Choose Your Favorite Team") || f.text == "TUTORIAL")) setup = true;
    if (f.y > 600 && f.y < 630 && f.x > 1100) user = f.text;
    if (f.y > 600 && f.y < 630 && f.text == "Game Manual") manualAny = true;
    if (f.y > 600 && f.y < 630 && f.alpha > 0.7f) {
      if (f.text == "Game Manual") manual = true;
      if (f.text == "Help") help = true;
    }
    if (f.y >= 48 && f.y <= 59 && f.alpha > 0.8f) {
      if (f.text.ends_with(" / ")) parent = f.text;
      else if (f.x > 250) screen = f.text;
    }
    if (f.x > 720 && f.y > 535 && f.y < 580) news = f.text;
    if (f.x > 119 && f.x < 125 && f.y > 180 && f.y < 580 && !f.text.empty()) {
      if (f.text == "FEATURED") {
        section = "MAIN MENU";
        continue;
      }
      if (items.empty() && f.alpha < 0.48f && f.scale > 0.98f) {
        section = f.text;
        continue;
      }
      // The focused label has a second text pass. Its scale can be smaller
      // than the previous label for several frames during a single step.
      if (items.empty() || items.back() != f.text) {
        items.push_back(f.text);
      } else {
        const int row = int(items.size()) - 1;
        if (marked >= 0 && marked != row) ambiguous = true;
        marked = row;
      }
      if (f.scale > largest) {
        largest = f.scale;
        picked = int(items.size()) - 1;
      }
    }
  }
  const bool hasMarker = marked >= 0 && !ambiguous;
  if (hasMarker) picked = marked;
  if (manual || help || setup || !parent.empty()) front_.title_until = 0;
  const bool online = parent == "ONLINE / " || parent == "ONLINE TEAM PLAY / " ||
                      parent.starts_with("EA SPORTS HOCKEY LEAGUE") || parent.starts_with("EASHL") ||
                      parent.starts_with("DROP-IN") || parent.starts_with("DROP IN");
  if (setup || parent.starts_with("GM CONNECTED") || screen == "GM CONNECTED") {
    front_ = {};
    return false;
  }
  // The game can spend several seconds between menus with only a spinner,
  // a tuner check or the loading hub on screen. None is an interactive page.
  bool loading = false;
  std::string message, player;
  std::vector<std::string> choices, actions;
  std::vector<float> choice_scale;
  bool anchor = false;  // the dialog's message slot, also when its text is blank
  for (const auto& f : fields) {
    if (std::abs(f.x-193) < 1.1f && std::abs(f.y-450) < 1.1f) anchor = true;
    if (f.text.empty()) continue;
    if ((f.text == "WHAT'S NEW!" && f.y < 80) ||
        (f.text == "Loading" && f.y > 630)) loading = true;
    // The welcome page also has a label at (191,449), next to the
    // normal dialog anchor. Only a real dialog can suppress Continue.
    if (std::abs(f.x-193) < 1.1f && std::abs(f.y-450) < 1.1f) message = f.text;
    if (std::abs(f.x-218) < 3 && f.y >= 470 && f.y < 610) {
      choices.push_back(f.text);
      choice_scale.push_back(f.scale);
    }
    if (std::abs(f.x-197) < 3 && f.y > 200 && f.y < 560) {
      if (f.y < 360 && f.text != "Join Game Session") player = f.text;
      else actions.push_back(f.text);
    }
  }
  // A popup of options alone (Play Now's pre-game menu: Advance to Gameplay, Starting Lineups,
  // ...) has no message slot; its first option sits at (218,450).
  bool optionList = false;
  if (!anchor && screen.empty()) {
    std::vector<std::string> rows;
    std::vector<float> scales;
    for (const auto& f : fields)
      if (!f.text.empty() && std::abs(f.x-218) < 3 && f.y >= 440 && f.y < 610) {
        rows.push_back(f.text);
        scales.push_back(f.scale);
      }
    if (rows.size() >= 2 && rows.size() > choices.size()) {
      choices = std::move(rows);
      choice_scale = std::move(scales);
      optionList = true;
    }
  }
  const int step = menu_kbm::TakeMenuSteps();
  const bool welcome = screen == "WELCOME TO RINKSIDE";
  if (message.empty() && !player.empty() && !actions.empty() &&
      (screen == "TEAM PLAY LOBBY" || screen == "DROP-IN LOBBY" || screen.empty())) {
    message = player;
    choices = std::move(actions);
  }
  // A guest dialog whose message did not reach the text hook still has its buttons: show
  // them, never a loading page over a prompt that waits for an answer.
  if ((!message.empty() || anchor || optionList) && !choices.empty() && choices.size() <= 12) {
    // Join confirmation and the member action list are separate guest popups.
    // Never auto-confirm either one, even if the welcome screen is fading out.
    FrontWhy("dialog", screen, parent, fields);
    const bool actionList = !player.empty() && message == player;
    const std::string key = message.empty() ? (optionList ? choices.front() : std::string("\x01")) : message;
    if (front_.dialog != key) {
      front_.dialog = key;
      front_.dialog_row = 0;
    } else {
      const int count = int(choices.size());
      front_.dialog_row = ((front_.dialog_row+step)%count + count)%count;
    }
    // Follow the guest's own highlight when it draws one row larger than the others: its
    // default row is not always the first (Play Now's exit prompt), and A acts on its row.
    if (choice_scale.size() == choices.size() && choices.size() > 1) {
      const auto most = std::max_element(choice_scale.begin(), choice_scale.end());
      const auto least = std::min_element(choice_scale.begin(), choice_scale.end());
      if (*most - *least > 0.01f && std::count(choice_scale.begin(), choice_scale.end(), *most) == 1)
        front_.dialog_row = int(most - choice_scale.begin());
    }
    // The popup's key handler (WithPointerRows, RSgrid:?dialog) moves the guest's row to the
    // one reported here before it acts, so A and the d-pad work on the row drawn: the guest's
    // default is not always the first (Play Now's quit prompt starts on No).
    if (paint && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) online::PointAt("?dialog", front_.dialog_row);
    if (paint) {
      canvas.header(actionList ? "PLAYER ACTIONS" : optionList ? "OPTIONS" : message.empty() ? "NOTICE" : "CONFIRM", user);
      const float pitch = std::min(54.f, 345.f/choices.size());
      const float y = 348 - (92 + pitch*choices.size())/2;
      canvas.raised(240, y, 800, 112+pitch*choices.size());
      canvas.box(240, y, 800, 112+pitch*choices.size(), canvas.paper);
      if (actionList) canvas.banner(player, 240, y, 800, 79, false);
      if (!message.empty())
        canvas.label(270, y+39, 26, actionList ? canvas.white : canvas.ink, message, 730, false, g_menu_bold);
      for (int i = 0; i < int(choices.size()); ++i) {
        const bool active = i == front_.dialog_row;
        const float row = y+92+i*pitch;
        if (active) canvas.focus(260, row, 760, pitch-3);
        canvas.label(283, row+(pitch-3)/2, std::min(22.f,pitch-5), active ? canvas.white : canvas.ink, choices[i], 670);
        canvas.target(260,row,760,pitch-3,kPadA,"?dialog",i);
      }
      canvas.command(72,665,"a","Select",195);
      canvas.command(267,665,"b","Back",180);
    }
    front_.last_draw = now;
    return true;
  }
  front_.dialog.clear();
  if (welcome || loading || !message.empty()) {
    FrontWhy("loading-page", screen, parent, fields);
    if (paint) canvas.boot(menu_kbm::BootScreen::Loading);
    return shown();
  }
  // The selector has its own text layer, without a breadcrumb. Retain
  // the last board for the local side and the opponent's selected kit.
  if (front_.online && front_.online->screen == "SIDE SELECT") {
    std::string selector, league, city, choice;
    for (const auto& f : fields) {
      if (std::abs(f.x-170)<4 && std::abs(f.y-181)<4) selector = f.text;
      if (std::abs(f.x-275)<4 && std::abs(f.y-218)<4) league = f.text;
      if (std::abs(f.x-202)<4 && std::abs(f.y-461)<4) city = f.text;
      if (std::abs(f.x-202)<4 && std::abs(f.y-489)<4) choice = f.text;
    }
    if (selector == "Select Team" || selector == "Select Jersey") {
      if (choice.empty()) return replay();
      int local = 0;
      for (const auto& f : front_.online->fields)
        if (f.text == front_.online->user && f.y > 190 && f.y < 600) local = f.x > 640;
      if (paint) {
        auto& c = canvas;
        ImGui::SetNextWindowPos({0,0});
        ImGui::SetNextWindowSize(c.ds);
        ImGui::Begin("##kit_picker", nullptr, ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing);
        c.d = ImGui::GetWindowDrawList();
        c.d->PushClipRectFullScreen();
        c.header(selector == "Select Team" ? "SELECT TEAM" : "SELECT JERSEY", front_.online->user);
        c.command(766,51,"start","Settings",160);
        for (int side : {0,1}) {
          const bool active = side == local;
          const bool clubPick = active && selector == "Select Team";
          const auto& name = clubPick ? choice : side ? front_.home_team : front_.away_team;
          const int team = ClubIndex(name);
          const float x = side ? 648 : 60;
          c.raised(x,116,572,482);
          c.gradient(x,116,572,482,c.paper,c.paper2);
          c.panel(x,116,253,482,team,side!=0);
          const auto jersey = active && selector == "Select Jersey" ? KitFor(team, choice, now)
                                                                     : menu_kbm::Jersey(team);
          if (!jersey.empty()) c.picture(ClubLogo(team),x+126,300,214);
          c.label(x+126,424,20,c.ice,clubPick ? city : side ? "HOME" : "AWAY",220,true);
          c.headline(x+126,462,42,c.white,name,222);
          if (jersey.empty()) {
            c.picture(ClubLogo(team),x+412,331,245);
          } else {
            c.picture(jersey,x+412,332,354);
          }
          if (active) c.crimson(x+253,548,319,50);
          c.label(x+412,573,23,active ? c.white : c.muted,
                  active ? (clubPick ? league : choice) : "Opponent",246,true,g_menu_bold);
          if (active) {
            // Arrow bands take precedence over selecting the displayed kit.
            if (!ImGui::IsMouseHoveringRect(c.at(x+253,152),c.at(x+572,248),false) &&
                !ImGui::IsMouseHoveringRect(c.at(x+253,432),c.at(x+572,528),false))
              c.target(x,116,572,482,kPadA);
            for (int dir : {-1,1}) {
              const float y = dir < 0 ? 200 : 480;
              c.target(x+253,y-48,319,96,dir<0 ? kPadDpadUp : kPadDpadDown);
              c.d->AddTriangleFilled(c.at(x+279,y+dir*6),c.at(x+271,y-dir*4),c.at(x+287,y-dir*4),c.red);
            }
          }
        }
        c.command(60,663,"a","Select",160);
        c.command(220,663,"b","Back",160);
        c.command(380,663,"dpad_all","Change Selection",245);
        if (selector == "Select Team") {
          c.command(650,663,"lt","Previous league",225);
          c.command(880,663,"rt","Next league",225);
        }
        c.d->PopClipRect();
        ImGui::End();
      }
      front_.last_draw = now;
      return true;
    }
  }
  if ((screen == "SELECT TEAMS" || screen == "SELECT JERSEYS") && parent.starts_with("PLAY NOW") &&
      DrawPlayNowTeams(canvas.art, fields, user, paint, screen == "SELECT JERSEYS")) {
    FrontWhy("play-now-teams", screen, parent, fields);
    if (!front_.online) front_.online = std::make_shared<FrontPage>();
    *front_.online = FrontPage{std::move(screen), std::move(user), std::move(fields)};
    front_.last_draw = now;
    front_.picked = -1;
    return true;
  }
  // Known online pages update from their own complete fields, even while the
  // Help button or parent heading is fading out during a transition.
  if ((online || parent.empty()) && DrawOnlinePage(canvas, fields, screen, user, paint)) {
    if (screen == "SIDE SELECT") {
      for (const auto& f : fields) {
        if (std::abs(f.y-119) < 6 && !f.text.empty() && f.text != "HOME" && f.text != "AWAY" &&
            f.text != "SIDE SELECT")
          (f.x > 640 ? front_.home_team : front_.away_team) = f.text;
      }
    } else {
      front_.away_team.clear();
      front_.home_team.clear();
    }
    FrontWhy("online-page", screen, parent, fields);
    if (!front_.online) front_.online = std::make_shared<FrontPage>();
    *front_.online = FrontPage{std::move(screen), std::move(user), std::move(fields)};
    front_.last_draw = now;
    front_.picked = -1;
    return true;
  }
  if (now < front_.title_until && !prompt) {
    FrontWhy("title-hold", screen, parent, fields);
    if (paint) canvas.boot(menu_kbm::BootScreen::Loading);
    return shown();
  }
  if (!prompt && parent.empty() && screen.empty() && manual &&
      !items.empty() && items.size() <= 12 && (hasMarker || largest >= 0.87f)) {
    static const bool trace = std::getenv("NHL_TILE_TRACE") != nullptr;
    if (trace && (front_.picked != picked || front_.items != items))
      REXLOG_INFO("[tile-focus] {} {} marker={}", picked, items[picked], hasMarker);
    front_.online.reset();
    front_.away_team.clear();
    front_.home_team.clear();
    g_play_now_away.clear();
    g_play_now_home.clear();
    FrontWhy("home", screen, parent, fields);
    tile_navigation_ = paint;
    front_.section = section.empty() ? "MAIN MENU" : section;
    front_.user = std::move(user);
    front_.news = std::move(news);
    front_.items = std::move(items);
    front_.picked = picked;
    front_.last_draw = now;
    if (front_.section == "MAIN MENU") {
      g_home_section = front_.section;
      g_home_items = front_.items;
      g_home_picked = picked;
    }
    if (paint) canvas.home(front_.section, front_.user, front_.items, front_.picked, front_.news);
    return true;
  }
  // The main menu fading back in (from Leaderboards, a dialog, an online page): its rows
  // and Game Manual are there but still faint, so the page above is not yet recognized.
  // Draw the last main menu over it instead of the native frame or a loading page.
  if (!prompt && parent.empty() && screen.empty() && manualAny && !items.empty() && !g_home_items.empty() &&
      std::all_of(items.begin(), items.end(), [](const std::string& it) {
        return std::find(g_home_items.begin(), g_home_items.end(), it) != g_home_items.end();
      })) {
    FrontWhy("home-fade-in", screen, parent, fields);
    front_.online.reset();
    front_.last_draw = now;
    if (paint) canvas.home(g_home_section, user.empty() ? front_.user : user, g_home_items, g_home_picked, news);
    return true;
  }
  // Recognized pages retain ownership through incomplete field sets. A
  // deadline can change the visual to loading, never reveal the underlying
  // frame. Leave ownership only for a distinct, unsupported destination.
  const bool recognized = screen == "SIDE SELECT" || screen == "SELECT TEAMS" ||
      screen == "SELECT JERSEYS" || screen == "LOBBY" ||
      screen == "TEAM PLAY LOBBY" || screen == "DROP-IN LOBBY" || screen == "CREATE GAME SESSION";
  const bool between = screen.empty() && (parent.empty() || online) &&
                       (!prompt || fields.empty() || !help);
  const double age = now - front_.last_draw;
  if (age < .35 || ((recognized || between) && age < 1.25)) {
    FrontWhy("replay", screen, parent, fields);
    return replay();
  }
  if ((recognized || between) && front_.last_draw >= 0) {
    FrontWhy(recognized ? "hold-recognized" : "hold-between", screen, parent, fields);
    if (paint) canvas.boot(menu_kbm::BootScreen::Loading);
    return true;
  }
  FrontWhy("release", screen, parent, fields);
  front_ = {};
  return false;
}
