// Included by shared/frontend/branding_assets.cpp with the private asset helpers in scope.

// The base of the state movies; also on launches that reuse the generated files.
static void LoadSpectateStateBase(const std::filesystem::path &root) {
  try {
    auto base = std::make_shared<const Bytes>(Source(root, "fe/ion/game/menus/onlinepauselimited.big"));
    std::lock_guard lock(g_state_mutex);
    g_state_base = std::move(base);
  } catch (const std::exception &e) {
    REXLOG_WARN("[spectate-ui] state movies unavailable: {}", e.what());
  }
}

void PrepareSpectateAssets(const std::filesystem::path &root, const std::filesystem::path &cache) {
  // Dev: NHL_SPECTATE_UI=0 serves the stock movies (a run's leftovers are removed).
  const char *off = std::getenv("NHL_SPECTATE_UI");
  const bool enabled = !(off && std::string_view(off) == "0");
  // The scorebugs' cached copies are the logo pass's output (RedrawMenuLogos), so they are
  // patched in place; the others come from the game files each launch.
  struct Patch {
    const char *rel;
    Bytes (*apply)(const Bytes &);
    bool from_cache;
  };
  static const Patch kPatches[] = {
      {"fe/ion/online/screens/matchmaking/gamebrowser.big", WithLiveGames, false},
      {"fe/ion/game/overlays/overlay_0.big", [](const Bytes &b) { return WithSpectatingTag(b, true); }, true},
      // The shootout scorebug has no drop-down message: the overlay card shows notices there.
      {"fe/ion/game/overlays/overlay_27.big", [](const Bytes &b) { return WithSpectatingTag(b, false); }, true},
      {"fe/ion/game/menus/onlinepauselimited.big",
       [](const Bytes &b) { return WithSpectatorMenu(b, "objOnlineLimitedPauseMenu"); }, false},
      {"fe/ion/game/menus/offlinepause.big",
       [](const Bytes &b) { return WithSpectatorMenu(b, "objOfflinePauseMenu"); }, false},
      {"fe/ion/external/ion_online/main/zoneonlinemain.big", WithWatchRequests, false},
  };
  for (const auto &p : kPatches) {
    const auto out = cache / p.rel;
    try {
      std::error_code ec;
      if (!enabled) {
        if (!p.from_cache) std::filesystem::remove(out, ec);
        continue;
      }
      const bool cached = p.from_cache && std::filesystem::exists(out, ec);
      const Bytes input = cached ? Read(out) : Source(root, p.rel);
      // A cached scorebug may still be the last run's patched copy (the logo pass failed).
      if (cached && std::search(input.begin(), input.end(), kMarker, kMarker + std::strlen(kMarker)) !=
                        input.end())
        continue;
      Write(out, p.apply(input));
      REXLOG_INFO("[spectate-ui] {} patched", p.rel);
    } catch (const std::exception &e) {
      std::error_code ec;
      if (!p.from_cache) std::filesystem::remove(out, ec);
      REXLOG_WARN("[spectate-ui] {} left stock: {}", p.rel, e.what());
    }
  }
  try {
    const Bytes base = Source(root, "fe/ion/game/menus/onlinepauselimited.big");
    const auto dir = cache / "fe/ion/game/rinkside";
    const SpectateState none;
    Write(dir / "rsstate.big", StateMovie(base, &none));
    Write(dir / "rshud.big", StateMovie(base, &none));
    for (const char *cmd : {"cam0", "cam1", "cam2", "cam3", "next", "prev", "leave", "notice", "forfeit", "seatx"})
      Write(dir / (std::string("rscmd_") + cmd + ".big"), StateMovie(base, nullptr));
    for (int i = 0; i < 12; ++i)  // a spectator asks for position i (seat_request.cpp)
      Write(dir / ("rscmd_seat" + std::to_string(i) + ".big"), StateMovie(base, nullptr));
  } catch (const std::exception &e) {
    REXLOG_WARN("[spectate-ui] state movies unavailable: {}", e.what());
  }
}

std::shared_ptr<const std::vector<uint8_t>> SpectateStateMovie(const SpectateState &state) {
  std::shared_ptr<const Bytes> base;
  {
    std::lock_guard lock(g_state_mutex);
    base = g_state_base;
  }
  if (!base) return nullptr;
  try {
    return std::make_shared<const Bytes>(StateMovie(*base, &state));
  } catch (const std::exception &e) {
    REXLOG_WARN("[spectate-ui] state movie failed: {}", e.what());
    return nullptr;
  }
}
