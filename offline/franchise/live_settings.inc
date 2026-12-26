// Included in nhl::branding after the shared Apt assembler. Wrap the settings
// list on the installed movie so the roster pack's own settings still work.
namespace {
Bytes WithLiveStart(const Bytes &original, bool available) {
  AptFile file(original);
  Require(file, {"m_carrSettingID", "__GetCurrentSettingValue", "__SetCurrentSettingValue",
                 "__GetDefaultSettingValue", "mcGameSetting"}, "Quick Settings");
  const auto &d = file.data();
  // The game settings list is character 20 in both the stock and roster movies.
  const uint32_t sprite = Word(d, Word(d, file.Movie() + 32) + 20 * 4);
  if (Word(d, sprite) != 5) throw std::runtime_error("Missing settings sprite");
  const size_t at = file.Aligned();
  Script a(file, at);
  constexpr int live = -11;  // local to this list, never sent to ION_Settings
  constexpr uint8_t trace = 0x26;
  const auto done = a.Label();
  a.Op({K::kGlobal}).Mem("_gGameSettingContext");
  a.Op({K::kGlobal}).Mem("Settings").Mem("eContext").Mem("FROM_DYNASTY_FLOW");
  a.Op({K::kEquals, K::kNot});
  a.Branch(K::kIf, done);
  // Preserve the movie's handlers, including any installed by the roster pack.
  auto wrap = [&](const std::string &name) {
    a.Op({K::kThis}).S("rs" + name).Op({K::kThis}).Mem(name).Op({K::kSetMember});
    a.Op({K::kThis}).S(name);
  };
  auto end = [&](size_t fn) {
    a.End(fn);
    a.Op({K::kSetMember});
  };
  wrap("init");
  const auto init = a.Begin({"screen", "data", "category", "sub"}, 7);
  a.Reg(2).S("rsLive").Int(0).Op({K::kSetMember});
  // Restore Defaults recreates the entire settings dictionary. Install the
  // same definition after that rebuild as on the first visit to the menu.
  a.Reg(4).S("rsInstallLive");
  const auto install = a.Begin({}, 9);
  // The first category is Quick Settings.
  a.Reg(1).Mem("context").Reg(2).Mem("_gGameSettingContext").Op({K::kGetMember});
  a.Int(0).Op({K::kGetMember}).Set(7);
  a.Int(0).Op({K::kInitObject}).Set(8);
  a.Reg(8).S("title").S("Live Start").Op({K::kSetMember});
  a.Reg(8).S("controlType").S("toggle").Op({K::kSetMember});
  auto method = [&](const char *key, auto body) {
    a.Reg(8).S(key);
    const auto fn = a.Begin({}, 3);
    body();
    a.Op({K::kReturn});
    a.End(fn);
    a.Op({K::kSetMember});
  };
  method("values", [&] { a.Int(1).Int(0).Int(2).Op({K::kInitArray}); });
  method("labels", [&] { a.S("On").S("Off").Int(2).Op({K::kInitArray}); });

  // These dynasty settings must have their standard zero values for a
  // live season. Use native enableDependencies to update both directions.
  constexpr int startingRosters = 67, startingDate = 123, fantasyDraft = 153;
  const int conflicts[] = {startingRosters, startingDate, fantasyDraft};
  auto compatible = [&] {
    a.Op({available ? K::kTrue : K::kFalse});
    for (int id : conflicts) {
      a.Int(id).Int(0).Int(2).Var("ION_Settings").S("GetCurrentSettingValue").Op({K::kCallMethod});
      a.Int(0).Op({K::kEquals, 0x10});  // logical AND
    }
  };
  method("isEnabled", compatible);
  method("description", [&] {
    if (!available) {
      a.S("Live Start requires the online roster. Load the original roster to enable it.");
      return;
    }
    const auto ready = a.Label();
    compatible();
    a.Branch(K::kIf, ready);
    a.S("Use Current rosters, Regular Season and Fantasy Draft Off to enable Live Start.").Op({K::kReturn});
    a.Bind(ready);
    a.S("Start today with live NHL and AHL results, stats and rosters. Internet required.");
  });
  a.Reg(8).S("enableDependencies");
  for (int id : conflicts) a.Int(id);
  a.Int(3).Op({K::kInitArray, K::kSetMember});
  for (int id : conflicts) {
    a.Reg(1).Mem("settings").Int(id).Op({K::kGetMember}).Set(3);
    a.Reg(3).S("rsEnabled").Reg(3).Mem("isEnabled").Op({K::kSetMember});
    a.Reg(3).S("isEnabled");
    const auto enabled = a.Begin({}, 3);
    a.Reg(1).Mem("rsEnabled").Reg(2).Mem("rsLive").Op({K::kNot, 0x10, K::kReturn});
    a.End(enabled);
    a.Op({K::kSetMember});
    const auto exists = a.Label();
    a.Reg(3).Mem("enableDependencies").Op({K::kUndefined, K::kEquals, K::kNot});
    a.Branch(K::kIf, exists);
    a.Reg(3).S("enableDependencies").Int(0).Op({K::kInitArray, K::kSetMember});
    a.Bind(exists);
    a.Int(live).Int(1).Reg(3).Mem("enableDependencies").CallPop("push");
  }
  a.Reg(1).Mem("settings").Int(live).Reg(8).Op({K::kSetMember});
  a.Int(live).Int(1).Reg(1).Mem("categories").Reg(7).Op({K::kGetMember}).Mem("settings").CallPop("unshift");
  end(install);
  a.Reg(4).S("rsInitSettings").Reg(4).Mem("initSettings").Op({K::kSetMember});
  a.Reg(4).S("initSettings");
  const auto reset = a.Begin({}, 3);
  a.Int(0).Reg(1).CallPop("rsInitSettings");
  a.Int(0).Reg(1).CallPop("rsInstallLive");
  end(reset);
  a.Int(0).Reg(4).CallPop("rsInstallLive");
  a.Reg(6).Reg(5).Reg(4).Reg(3).Int(4).Reg(1).CallPop("rsinit");
  end(init);

  // The standard toggle reads, writes and restores its value via these three
  // methods. Keep the live flag out of the game's persisted settings.
  for (std::string name : {"__GetCurrentSettingValue", "__GetDefaultSettingValue", "__SetCurrentSettingValue"}) {
    const bool write = name.starts_with("__Set");
    wrap(name);
    const auto fn = a.Begin({"category", "setting", "value"}, 6);
    const auto stock = a.Label();
    a.Reg(4).Int(live).Op({K::kEquals, K::kNot});
    a.Branch(K::kIf, stock);
    if (write) {
      a.Reg(2).S("rsLive").Reg(5).Op({K::kSetMember});
      a.S("LiveStart:value=").Reg(5).Op({K::kAdd, trace});
    }
    if (name == "__GetDefaultSettingValue") a.Int(0);
    else a.Reg(2).Mem("rsLive");
    a.Op({K::kReturn});
    a.Bind(stock);
    if (write) a.Reg(5);
    a.Reg(4).Reg(3).Int(write ? 3 : 2).CallFn("rs" + name).Op({K::kReturn});
    end(fn);
  }
  a.Bind(done);
  file.AddAction(0, at, a.Build(), false, sprite);
  return file.Finish();
}

// Mac's read overlay accepts a replacement only if it matches the exact
// length of the mounted file. Pad both variants outside their BIG entries.
void PrepareQuickSettings(const std::filesystem::path &root, const std::filesystem::path &cache) {
  const std::filesystem::path path = "fe/ion/external/ion_sports07/screens/misc/gamesettings.big";
  const auto source = Source(root, path);
  auto off = WithLiveStart(source, false);
  auto on = WithLiveStart(source, true);
  const auto size = std::max(on.size(), off.size());
  on.resize(size);
  off.resize(size);
  Write(cache / path.parent_path() / "rslivesettings.big", on);
  Write(cache / path, off);
}
}  // namespace

std::shared_ptr<const std::vector<uint8_t>> QuickSettings(std::string_view path,
                                                         const std::filesystem::path &host) {
  if (!path.ends_with("gamesettings.big") || !nhl::live::OnlineRosterActive()) return {};
  try {
    return std::make_shared<const Bytes>(Read(host.parent_path() / "rslivesettings.big"));
  } catch (const std::exception &e) {
    REXLOG_WARN("[live-start] Quick Settings unavailable: {}", e.what());
    return {};
  }
}
