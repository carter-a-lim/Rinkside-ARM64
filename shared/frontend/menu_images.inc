// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

MenuImage LoadClubPortrait(int club, unsigned index) {
  if (g_menu_root.empty() || unsigned(club) >= 32) return {};
  // Built once on the image worker. A 30-team database can have farm
  // teams in slots 30 and 31, so require the expanded league for those.
  static const auto portraits = [] {
    try {
      return roster_upgrade::ClubPortraits(Source(g_menu_root, "db/nhlng.db"));
    } catch (const std::exception& e) {
      REXLOG_WARN("[menu-art] roster: {}", e.what());
      return roster_upgrade::MenuPortraits{};
    }
  }();
  const auto& ids = portraits[club];
  for (size_t i = index; i < ids.size(); ++i) {
    const auto id = ids[i];
    const auto low = ((id - 1) / 4000) * 4000;
    const std::string file = "artassets/playerheads/p" + std::to_string(low ? low + 1 : 0) +
        "_" + std::to_string(low + 4000) + "/p" + std::to_string(id) + ".big";
    std::error_code ec;
    const auto path = std::filesystem::path("fe/ion") / file;
    if (!nhl::mods::Find(RelText(path)) &&
        !std::filesystem::is_regular_file(g_menu_root.parent_path() / "_mods" / path, ec) &&
        !std::filesystem::is_regular_file(g_menu_root / path, ec)) continue;
    auto photo = LoadMenuImage(file, false);
    if (!photo.rgba.empty()) return photo;
  }
  return {};
}

MenuImage LoadMenuImage(const std::string &relative, bool playstation) {
  try {
    if (relative == "rinkside/player" || relative == "rinkside/ice-logo") {
#ifndef __APPLE__
      const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      if (FAILED(com) && com != RPC_E_CHANGED_MODE) return {};
      struct Apartment {
        bool owns;
        ~Apartment() { if (owns) CoUninitialize(); }
      } apartment{SUCCEEDED(com)};
#endif
      const Art artwork(relative == "rinkside/player" ? 10235 : 10236);
      constexpr unsigned width = 1100;
      auto photo = artwork.Draw(width, unsigned(width / artwork.aspect()), false);
      return {photo.w, photo.h, std::move(photo.rgba)};
    }
    if (g_menu_root.empty()) return {};
    const auto big = Source(g_menu_root, "fe/ion/" + relative);
    const bool button = relative.starts_with("external/ion_sports07/platform/proxy/art/");
    // Texture entry IDs differ across jerseys. Identify the XPR2, not its ID.
    for (const auto &entry : Parse(big)) {
      if (entry.marker) continue;
      auto bytes = Unpack(entry.bytes);
      if (bytes.size() < 96 || Word(bytes, 0) != 0x58505232) continue;
      const auto layout = Describe(bytes);
      if (layout.w > 1024 || layout.h > 1024) continue;
      auto image = Decode(bytes, layout);
      // Both controller atlases and player headshots have transparent padding.
      if (button || relative.starts_with("artassets/playerheads/")) {
        unsigned visibleW = image.w, visibleH = image.h;
        if (button) {
          // Draw straight to RGBA. StoreLossless swaps red and blue for the
          // guest texture fetch, which ImGui never performs.
          const auto stem = std::filesystem::path(relative).stem().string();
          for (const auto &b : kPsButtons) {
            if (stem != b.stem) continue;
            // Atlas edge padding can be opaque. Restrict Xbox glyphs to
            // the same visible rectangle the original movie samples.
            if (b.w && b.h) {
              visibleW = std::min(visibleW, b.w);
              visibleH = std::min(visibleH, b.h);
            }
            if (!playstation) break;
            auto &arts = PsArts();
            std::lock_guard<std::mutex> guard(arts.draw);
            const auto &art = *arts.art[b.art];
            if (b.w) {
              auto icon = art.Draw(unsigned(std::lround(96 * art.aspect())), 96, false);
              return {icon.w, icon.h, std::move(icon.rgba)};
            }
            Reletter(image, art);
            break;
          }
        }
        // DXT edge extrusion can extend a translucent row down to the
        // end of the atlas. Bound controller art by its solid pixels first.
        const unsigned threshold = button ? 64 : 16;
        unsigned left = image.w, top = image.h, right = 0, bottom = 0;
        for (unsigned y = 0; y < visibleH; ++y)
          for (unsigned x = 0; x < visibleW; ++x)
            if (image.at(x, y)[3] >= threshold) {
              left = std::min(left, x);
              top = std::min(top, y);
              right = std::max(right, x + 1);
              bottom = std::max(bottom, y + 1);
            }
        if (right <= left || bottom <= top) return {};
        if (button) {
          if (left) --left;
          if (top) --top;
          right = std::min(right + 1, visibleW);
          bottom = std::min(bottom + 1, visibleH);
        }
        MenuImage out{right - left, bottom - top, {}};
        for (unsigned y = top; y < bottom; ++y) {
          const auto *row = image.at(left, y);
          out.rgba.insert(out.rgba.end(), row, row + 4 * out.width);
        }
        return out;
      }
      return {image.w, image.h, std::move(image.rgba)};
    }
  } catch (const std::exception &e) {
    REXLOG_WARN("[menu-art] {}: {}", relative, e.what());
  }
  return {};
}

bool MenuImageProvided(const std::string &relative) {
  if (g_menu_root.empty()) return false;
  const std::filesystem::path rel = std::filesystem::path("fe/ion") / relative;
  if (nhl::mods::Find(RelText(rel))) return true;
#ifdef __APPLE__
  if (const auto* roster = std::getenv("RINKSIDE_ROSTER_ROOT"); roster && *roster &&
      std::filesystem::is_regular_file(std::filesystem::path(roster) / rel)) return true;
#endif
  std::error_code ec;
  return std::filesystem::is_regular_file(g_menu_root.parent_path() / "_mods" / rel, ec);
}
