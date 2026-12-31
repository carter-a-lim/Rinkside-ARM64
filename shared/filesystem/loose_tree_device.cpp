// nhllegacy - read-only _compiled tree with per-file .dds -> .rx2 synth.
// See loose_tree_device.h.

#include "shared/filesystem/loose_tree_device.h"
#include "offline/mods/mods.h"
#include "online/client/gm-connected/gmc32.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <rex/filesystem.h>
#include <rex/filesystem/file.h>
#include <rex/logging.h>
#include <rex/system/xtypes.h>

#if NHLLEGACY_HAVE_RX2FFI
#include "shared/filesystem/rx2_ffi.h"
#endif

#include "shared/frontend/branding.h"
#include "shared/gameplay/arcade_threes.h"
#include "shared/app/fast_boot.h"
#include "shared/input/ps_buttons.h"
#include "shared/renderer/core/injection_registry.h"
#include "shared/diagnostics/stick_caller_trace.h"
#include "shared/input/menu_kbm.h"
#include "shared/diagnostics/menu_probe.h"
#include "online/client/spectating/observer.h"
#include "online/client/social/chat.h"
#include "online/client/social/discord_presence.h"
#include "online/client/network/online.h"
#include "online/client/match/match_rules.h"
#include "online/client/spectating/spectate_ui.h"

namespace nhllegacy {

namespace fs = rex::filesystem;
using rex::X_STATUS;  // so X_STATUS_* macros resolve outside namespace rex

namespace {

// The ice decals the 3 on 3 outdoor rink serves opaque: the blank ad (the ad slots it uses,
// online/client/match/three_on_three.cpp) and its centre-ice logo.
constexpr const char *kOutdoorIceDecals[] = {"ice_hotspot_0_0_cm.rx2", "ice_hotspot_1_0_cm.rx2",
                                             "centerlogo_510_cm.rx2"};

bool EndsWithCi(std::string_view s, std::string_view suffix) {
  if (s.size() < suffix.size()) return false;
  return std::equal(suffix.rbegin(), suffix.rend(), s.rbegin(), [](char a, char b) {
    return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
  });
}

// ice_hotspot_0_<id>_cm.rx2 / ice_hotspot_1_<id>_cm.rx2 of the ad that holds GM Connected's logo (or its
// French version, id + 1)
bool IsGmcIceLogo(std::string_view name) {
  const unsigned id = nhl::online::GmcIceLogoId();
  for (unsigned piece : {0u, 1u})
    for (unsigned ad : {id, id + 1}) {
      const std::string n = "ice_hotspot_" + std::to_string(piece) + "_" + std::to_string(ad) + "_cm.rx2";
      if (name.size() == n.size() && EndsWithCi(name, n)) return true;
    }
  return false;
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower((unsigned char)c));
  return s;
}

// League 18 requests a nonexistent official ID. League 19 reuses ID 1, so
// only substitute it during the referee load immediately after a women's puck.
struct OfficialLayer {
  const char* part;
  const char* map;
  std::string Name(unsigned id) const {
    return std::string("referee") + part + "_0_" + std::to_string(id) + "_" + map + ".rx2";
  }
};
constexpr OfficialLayer kOfficialLayers[] = {
    {"helmet", "cm"}, {"jersey", "cm"}, {"jersey", "nm"}, {"jersey", "sm"}};

bool IsNcaaWomenPuck(std::string_view name) {
  if (name.size() != 15 || !name.starts_with("puck_") || !name.ends_with("_cm.rx2")) return false;
  // Team art IDs in tools/content/data/ncaa.json.
  unsigned id = 0;
  const auto end = name.data() + 8;
  return std::from_chars(name.data() + 5, end, id).ptr == end && id >= 792 && id <= 836;
}

// What the _mods overlay did while the tree was built (logged once).
size_t g_mods_replaced = 0, g_mods_added = 0;

bool StartsWithCi(std::string_view s, std::string_view prefix) {
  if (s.size() < prefix.size()) return false;
  return std::equal(prefix.begin(), prefix.end(), s.begin(), [](char a, char b) {
    return std::tolower((unsigned char)a) == std::tolower((unsigned char)b);
  });
}

std::vector<uint8_t> ReadFile(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  const std::streamoff size = f ? std::streamoff(f.tellg()) : -1;
  if (size <= 0) return {};
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  f.seekg(0);
  if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
  return bytes;
}

// A name as the guest sees it, in UTF-8. path::string() converts to the ANSI code page and
// throws on a character it lacks, which ended the game at start for such a file in _mods.
std::string Utf8(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// Guards an entry's branded_ / outdoor_ / unbranded_. Entries share these in stripes: a
// mutex in each of the ~45,000 entries cost ~3.5 MB for the few arena files that lock one.
std::mutex& BrandingMutex(const void* entry) {
  static std::mutex stripes[64];
  return stripes[std::hash<const void*>{}(entry) % std::size(stripes)];
}

// File backed by an in-memory buffer (synthesized .rx2).
class MemFile final : public fs::File {
 public:
  MemFile(uint32_t access, fs::Entry* entry,
          std::shared_ptr<const std::vector<uint8_t>> data)
      : fs::File(access, entry), data_(std::move(data)) {}
  void Destroy() override { delete this; }
  X_STATUS ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                    size_t* out) override {
    const std::vector<uint8_t>& d = *data_;
    if (byte_offset >= d.size()) {
      if (out) *out = 0;
      return X_STATUS_END_OF_FILE;
    }
    const size_t n = std::min(buffer.size(), d.size() - byte_offset);
    std::memcpy(buffer.data(), d.data() + byte_offset, n);
    if (out) *out = n;
    return X_STATUS_SUCCESS;
  }
  X_STATUS WriteSync(std::span<const uint8_t>, size_t, size_t* out) override {
    if (out) *out = 0;
    return X_STATUS_UNSUCCESSFUL;
  }

 private:
  std::shared_ptr<const std::vector<uint8_t>> data_;
};

// File backed by a host file on disk (streamed). Directory handles use this
// too (reads return EOF, which is fine — a dir handle is used for relative
// opens / enumeration, not reads).
class HostFile final : public fs::File {
 public:
  HostFile(uint32_t access, fs::Entry* entry, const std::filesystem::path& path)
      : fs::File(access, entry), stream_(path, std::ios::binary) {}
  void Destroy() override {
    nhl::menu_probe::Log("close {}", entry()->path());
    delete this;
  }
  X_STATUS ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                    size_t* out) override {
    if (out) *out = 0;
    // The seek+read pair mutates the shared stream_, so serialize per handle: if the
    // SDK ever dispatches concurrent ReadSync on one File, an unlocked seek/read race
    // would return torn data (audit M6). Cheap insurance; reads are otherwise serial.
    std::lock_guard<std::mutex> guard(read_mu_);
    if (!stream_) return X_STATUS_END_OF_FILE;
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(byte_offset), std::ios::beg);
    if (!stream_) return X_STATUS_END_OF_FILE;
    stream_.read(reinterpret_cast<char*>(buffer.data()),
                 static_cast<std::streamsize>(buffer.size()));
    const size_t n = static_cast<size_t>(stream_.gcount());
    if (out) *out = n;
    return n == 0 ? X_STATUS_END_OF_FILE : X_STATUS_SUCCESS;
  }
  X_STATUS WriteSync(std::span<const uint8_t>, size_t, size_t* out) override {
    if (out) *out = 0;
    return X_STATUS_UNSUCCESSFUL;
  }

 private:
  std::ifstream stream_;
  std::mutex read_mu_;  // serializes seek+read on stream_ (see ReadSync)
};

// One node of the mirrored _compiled tree. Directories carry populated
// children (so the base Entry's GetChild/ResolvePath/IterateChildren work);
// a .rx2 file with a loose .dds override is synthesized on Open.
class LooseTreeEntry final : public fs::Entry {
 public:
  LooseTreeEntry(fs::Device* device, fs::Entry* parent, std::string_view path,
                 std::filesystem::path host, bool is_dir, size_t size)
      : fs::Entry(device, parent, path),
        host_(std::move(host)),
        is_dir_(is_dir) {
    size_ = size;
    allocation_size_ = size;
    attributes_ = is_dir_ ? fs::kFileAttributeDirectory
                          : (fs::kFileAttributeNormal | fs::kFileAttributeReadOnly);
    const size_t slash = path.find_last_of("\\/");
    name_ = std::string(slash == std::string_view::npos ? path
                                                        : path.substr(slash + 1));
  }

  void Populate() {
    std::error_code ec;
    std::unordered_set<std::string> names;  // lower case, to find what only _mods has
    // Each overlay's copy of this folder, listed once: a stat per game file and
    // overlay cost ~1 s at startup over the ~45,000 files of _compiled. Keys are
    // lower case, as Windows matches names. No listing for the folder itself.
    const auto roots = static_cast<LooseTreeDevice*>(device_)->overlay_roots();
    std::vector<std::optional<std::unordered_map<std::string, std::filesystem::directory_entry>>>
        overlays(roots.size());
    for (size_t i = 0; i < roots.size(); ++i) {
      const auto dir = roots[i] / std::filesystem::path(path()).make_preferred();
      if (dir == host_) continue;
      auto& files = overlays[i].emplace();
      std::error_code lec;
      for (const auto& oe : std::filesystem::directory_iterator(dir, lec)) {
        std::error_code rec;
        if (oe.is_regular_file(rec)) files.emplace(Lower(Utf8(oe.path().filename())), oe);
      }
    }
    for (const auto& de : std::filesystem::directory_iterator(host_, ec)) {
      if (ec) break;
      const bool dir = de.is_directory(ec);
      const std::string leaf = Utf8(de.path().filename());
      const std::string child_rel = path().empty() ? leaf : path() + "\\" + leaf;
      // Use a dedicated error_code so a stat failure here doesn't pollute the
      // iterator's ec; on failure file_size() returns (uintmax_t)-1, so clamp to 0
      // rather than wrapping to SIZE_MAX (size_ is cosmetic, but should not be wrong).
      size_t sz = 0;
      if (!dir) {
        std::error_code sec;
        const auto fsz = de.file_size(sec);
        if (!sec) sz = static_cast<size_t>(fsz);
      }
      std::filesystem::path host = de.path();
      if (!dir) {
        const std::string key = Lower(leaf);
        for (const auto& files : overlays) {
          if (!files) break;  // this entry is already an overlay's
          const auto it = files->find(key);
          if (it == files->end()) continue;
          std::error_code mec;
          const auto msz = it->second.file_size(mec);
          if (mec) continue;
          // An empty replacement is a failed write (a full disk: crash reports 2026-11-08,
          // a 0-byte _mods\db\nhlng.db crashed the game at every start): the game's own
          // file is served instead.
          if (msz == 0 && sz != 0) {
            REXLOG_WARN("[mods] {} is empty (a failed write? disk full?): the game's own file is used",
                        Utf8(it->second.path()));
            continue;
          }
          ++g_mods_replaced;
          host = it->second.path();
          sz = static_cast<size_t>(msz);
          break;
        }
      }
      names.insert(Lower(leaf));
      auto child = std::make_unique<LooseTreeEntry>(device_, this, child_rel,
                                                    host, dir, sz);
      if (dir) child->Populate();
      children_.push_back(std::move(child));
    }
    // Files and folders only an overlay has (a new player's photo): added to the tree.
    for (const auto& root : static_cast<LooseTreeDevice*>(device_)->overlay_roots()) {
      const auto mods_dir = root / std::filesystem::path(path()).make_preferred();
      if (mods_dir != host_) AddOverlayOnly(mods_dir, names);
    }
    if (Lower(path()) == "rendering\\referee") {
      // Aliases must exist before Open: the guest looks up the child first.
      for (auto layer : kOfficialLayers) {
        const auto alias = layer.Name(16777216);
        auto* src = static_cast<LooseTreeEntry*>(GetChild(layer.Name(18)));
        if (!src || !src->size() || GetChild(alias)) continue;
        children_.push_back(std::make_unique<LooseTreeEntry>(
            device_, this, path() + "\\" + alias, src->host_, false, src->size()));
      }
    }
  }

  void AddOverlayOnly(const std::filesystem::path& mods_dir, std::unordered_set<std::string>& names) {
    std::error_code mec;
    for (const auto& de : std::filesystem::directory_iterator(mods_dir, mec)) {
      if (mec) break;
      const std::string leaf = Utf8(de.path().filename());
      if (names.count(Lower(leaf))) continue;
      const bool dir = de.is_directory(mec);
      size_t sz = 0;
      if (!dir) {
        std::error_code sec;
        const auto fsz = de.file_size(sec);
        if (sec) continue;
        sz = static_cast<size_t>(fsz);
        ++g_mods_added;
      }
      names.insert(Lower(leaf));
      const std::string child_rel = path().empty() ? leaf : path() + "\\" + leaf;
      auto child = std::make_unique<LooseTreeEntry>(device_, this, child_rel, de.path(), dir, sz);
      if (dir) child->Populate();
      children_.push_back(std::move(child));
    }
  }

  X_STATUS Open(uint32_t desired_access, fs::File** out_file) override {
    if (is_dir_) {
      *out_file = new HostFile(desired_access, this, host_);
      return X_STATUS_SUCCESS;
    }
    // The same loader thread opens the home puck, then the four official
    // layers. End the substitution on any other asset (including a new puck).
    static thread_local unsigned women_layers = 0;
    if (women_layers && StartsWithCi(path(), "rendering\\referee\\")) {
      const auto name = Lower(name_);
      for (auto layer : kOfficialLayers) {
        if (name != layer.Name(1)) continue;
        --women_layers;
        auto* src = static_cast<LooseTreeEntry*>(parent()->GetChild(layer.Name(19)));
        return (src && src->size() ? src : this)->OpenAsset(desired_access, out_file);
      }
    }
    women_layers = 0;
    if (name_.size() == 15 && StartsWithCi(path(), "rendering\\puck\\") && IsNcaaWomenPuck(Lower(name_)))
      women_layers = std::size(kOfficialLayers);
    return OpenAsset(desired_access, out_file);
  }

  X_STATUS OpenAsset(uint32_t desired_access, fs::File** out_file) {
    // Diagnostic (NHL_LOG_ASSET_OPENS): log every loose asset the guest opens by
    // its logical cache: path + size. Used to observe which assets a frontend
    // picker actually enumerates -- e.g. walking the Create/Edit Player stick
    // picker emits one open per requested fe\ion\artassets\createplayer\sticks\
    // stickN.big, so the set of N logged == the selectable catalog. Grep the log
    // for the asset family of interest (createplayer\sticks, \brands, ...).
    nhl::observer::OnAssetOpen(path());  // the observer's menu walk
#ifdef NHL_HAVE_VULKAN_BACKEND
    if (auto data = nhl::branding::ThreesPortrait(path(), host_)) {
      *out_file = new MemFile(desired_access, this, std::move(data));
      return X_STATUS_SUCCESS;
    }
    if (auto data = nhl::branding::QuickSettings(path(), host_)) {
      *out_file = new MemFile(desired_access, this, std::move(data));
      return X_STATUS_SUCCESS;
    }
#endif
    // Spectating front end: the state movie, and the spectator menu's commands.
    if (auto data = nhl::spectate_ui::ServeAsset(path())) {
      *out_file = new MemFile(desired_access, this, std::move(data));
      return X_STATUS_SUCCESS;
    }
    // Env-gated (checked once); the default path logs nothing.
    nhl::fast_boot::OnAssetOpen(path());
    nhl::menu_kbm::OnAssetOpen(path().data(), path().size());  // PRESS START takes any button
    nhl::online::OnAssetOpen(path());  // the main menu: the player's own roster again
    nhl::discord_presence::OnAssetOpen(path());  // the mode menus, for Discord
    nhl::chat::OnAssetOpen(path());  // matches starting and ending: the global chat room closes in a match
    static const bool log_asset_opens =
        std::getenv("NHL_LOG_ASSET_OPENS") != nullptr;
    if (log_asset_opens) {
      REXLOG_INFO("[asset-open] {} ({} bytes)", path(), size_);
    }
    nhl::menu_probe::Log("open {} {}", nhl::menu_probe::SinceWaitUs(), path());
    // NHL_TRACE_STICK_OPEN: when a create-player stick thumbnail is opened, walk
    // the host call stack (== guest call chain in the recomp) and log RVAs so the
    // recomp function that enumerates the stick picker can be symbolized offline.
    // See shared/diagnostics/stick_caller_trace.h and the editplayer-equipment-enumeration doc.
    static const bool trace_stick_open =
        std::getenv("NHL_TRACE_STICK_OPEN") != nullptr;
    if (trace_stick_open && StartsWithCi(name_, "stick") &&
        EndsWithCi(name_, ".big") && path().find("sticks") != std::string::npos) {
      static const std::string trace_out =
          (rex::filesystem::GetExecutableFolder() / "stick_caller_trace.txt").string();
      nhllegacy::CaptureStickCaller(path().c_str(), trace_out.c_str());
    }
    // NHL_TRACE_TEXLIB_OPEN: capture the guest call chain when a player-stick
    // RENDER texture (rendering\playerstick\texlib_<N>.rx2) is opened. The
    // caller read the stick index out of the per-player equipment struct and
    // formatted this path -> symbolizing the RVAs identifies the equipment-read
    // function, the entry point for the 7->8-bit stick-field widening RE.
    static const bool trace_texlib_open =
        std::getenv("NHL_TRACE_TEXLIB_OPEN") != nullptr;
    if (trace_texlib_open && StartsWithCi(name_, "texlib_") &&
        path().find("playerstick") != std::string::npos) {
      static const std::string trace_out =
          (rex::filesystem::GetExecutableFolder() / "texlib_caller_trace.txt").string();
      nhllegacy::CaptureStickCaller(path().c_str(), trace_out.c_str());
    }
    // VP6 host-decode bridge: export the HOST path of every .vp6 the guest
    // opens so the bridge (shared/media/vp6_bridge.cpp) can decode the same movie with
    // a host decoder. See documentation/archive/vp6-fork-investigation.md.
    if (EndsWithCi(name_, ".vp6")) {
      SetEnvironmentVariableW(L"NHL_VP6_LAST_OPEN_HOST",
                              host_.c_str());
    }
    // TEMP diagnostic: log .db opens so we can see which databases the game
    // loads (and when) and confirm a grown DB is served. Remove after testing.
    if (EndsWithCi(name_, ".db")) {
      REXLOG_INFO("[db-open] {} ({} bytes)", path(), size_);
    }
#if NHLLEGACY_HAVE_RX2FFI
    if (EndsWithCi(name_, ".rx2")) {
      auto* dev = static_cast<LooseTreeDevice*>(device_);
      std::shared_ptr<const std::vector<uint8_t>> data;
      {
        std::lock_guard<std::mutex> guard(dev->synth_mutex());
        if (!synth_resolved_) {
          synth_ = dev->BuildSynth(path(), host_);
          synth_resolved_ = true;
        }
        data = synth_;
      }
      // Stage-1 capture seam (NHL_INJECT_CAPTURE): hash the served slot payloads so a
      // live trace capture can correlate guest-RAM texture bases back to this asset.
      // Hash exactly what the game will read into guest RAM: the synthesized buffer if
      // a .dds override is active, else the raw .rx2 on disk. Env-gated; the default
      // path never reads/decodes here. Done once per entry (registry dedupes by hash).
      static const bool capture = std::getenv("NHL_INJECT_CAPTURE") != nullptr;
      if (!registered_ && capture) {
        if (data) {
          InjectionRegistry::Get().RegisterRx2(path(), data->data(), data->size());
          registered_ = true;
        } else {
          const std::vector<uint8_t> raw = ReadFile(host_);
          if (!raw.empty()) {
            InjectionRegistry::Get().RegisterRx2(path(), raw.data(), raw.size());
            registered_ = true;
          }
          // else: transient empty/locked read -> leave registered_ false so a later
          // Open retries instead of permanently dropping this asset.
        }
      }
      if (data) {
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
#endif
    if (nhl::online::ArcadeThrees() && StartsWithCi(path(), "rendering\\icesurface\\") &&
        EndsWithCi(name_, ".rx2")) {
      const auto layer = nhl::branding::ThreesIceLayer(name_);
      if (layer != nhl::branding::ThreesLayer::None) {
        if (auto data = nhl::branding::ThreesIce(ReadFile(host_), layer)) {
          *out_file = new MemFile(desired_access, this, data);
          return X_STATUS_SUCCESS;
        }
      }
    }
    // GM Connected's ice (online/client/gm-connected/gmc_ice.cpp): while GM Connected is open, the Stanley Cup
    // Playoffs ice ad (ice_hotspot_<0|1>_5, and its French version 6) holds the GM Connected logo.
    if (nhl::online::GmcIce() && StartsWithCi(path(), "rendering\\icesurface\\") && IsGmcIceLogo(name_)) {
      std::lock_guard<std::mutex> guard(BrandingMutex(this));
      auto data = gmc_.lock();
      if (!data) {
        data = nhl::branding::GmcIceLogo(ReadFile(host_));
        gmc_ = data;
        if (data) REXLOG_INFO("[gmc] {}: the GM Connected ice logo", path());
      }
      if (data) {
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
    // The centre-zone partner logos (shared/frontend/ice_partners.cpp): two Swiss arena ads hold the
    // Zamboni.gg and RinkSide logos, on every ice; on the 3 on 3 outdoor rink laid onto the ice white
    // too (see below).
    if (const auto partner = nhl::online::IcePartnerFile(name_);
        partner != nhl::branding::IcePartner::kNone && StartsWithCi(path(), "rendering\\icesurface\\")) {
      const bool outdoor = nhl::online::ThreeOnThreeOutdoorIce();
      std::lock_guard<std::mutex> guard(BrandingMutex(this));
      auto data = partner_[outdoor].lock();
      if (!data) {
        data = nhl::branding::IcePartnerLogo(ReadFile(host_), partner);
        if (data && outdoor) data = nhl::branding::OntoOutdoorIce(*data);
        partner_[outdoor] = data;
        if (data) REXLOG_INFO("[ice] {}: the {} logo", path(),
                              partner == nhl::branding::IcePartner::kZamboni ? "Zamboni.gg" : "RinkSide");
      }
      if (data) {
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
    // EASHL 3 on 3's outdoor rink (online/client/match/three_on_three.cpp): its frost is drawn only
    // where an ice piece's decal is opaque, so the ad panels' see-through blank ads and the
    // centre-ice logo's corners showed as clean white rectangles. While a 3 on 3 game is on,
    // those decals are served opaque, laid onto the ice white; any other game reads them as
    // they are.
    if (nhl::online::ThreeOnThreeOutdoorIce() && StartsWithCi(path(), "rendering\\icesurface\\") &&
        std::any_of(std::begin(kOutdoorIceDecals), std::end(kOutdoorIceDecals),
                    [&](const char *n) { return name_.size() == std::strlen(n) && EndsWithCi(name_, n); })) {
      std::lock_guard<std::mutex> guard(BrandingMutex(this));
      auto data = outdoor_.lock();
      if (!data) {
        const auto raw = ReadFile(host_);
        const auto branded = nhl::branding::PatchArenaTextures(raw);
        data = nhl::branding::OntoOutdoorIce(branded ? *branded : raw);
        outdoor_ = data;
        if (data) REXLOG_INFO("[3v3] {}: laid onto the outdoor ice", path());
      }
      if (data) {
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
    // A redrawn icon or logo is larger than the file on disk, and the game
    // reads as many bytes as the entry's size says (with the disk's size it read a cut
    // archive and the front end stopped loading), so the entry takes the served size, and
    // the disk's again when the game's own icon is served.
    auto art = nhl::ps_buttons::Serve(path(), host_);
    if (!art && EndsWithCi(name_, ".big") &&
        (StartsWithCi(path(), "fe\\ion\\artassets\\teamlogos") ||
         StartsWithCi(path(), "fe\\ion\\artassets\\leaguelogos") ||
         StartsWithCi(path(), "fe\\ion\\artassets\\divisionlogos")))
      art = nhl::branding::MenuLogo(path(), host_);
    if (art) {
      if (!disk_size_) disk_size_ = size_;
      size_ = allocation_size_ = art->size();
      *out_file = new MemFile(desired_access, this, art);
      return X_STATUS_SUCCESS;
    }
    if (disk_size_) size_ = allocation_size_ = *disk_size_;
    if (EndsWithCi(path(), "gamedata\\anim\\anim.cba") && nhl::arcade::UsePlayerBoards()) {
      auto raw = ReadFile(host_);
      if (nhl::arcade::ResizePlayerBoards(raw)) {
        *out_file = new MemFile(desired_access, this,
                                std::make_shared<const std::vector<uint8_t>>(std::move(raw)));
        return X_STATUS_SUCCESS;
      }
    }
    // The ordinary branding cache is shared across matches. Keep the
    // narrowed arena local to the arcade file handle.
    if (nhl::online::ArcadeThrees() && StartsWithCi(path(), "rendering\\stadium\\") &&
        EndsWithCi(name_, ".rx2") && (StartsWithCi(name_, "ice_") || StartsWithCi(name_, "stadium_"))) {
      auto raw = ReadFile(host_);
      if (nhl::arcade::ResizeVenue(raw, StartsWithCi(name_, "ice_"))) {
        auto data = nhl::branding::PatchArenaTextures(raw, nullptr, true);
        if (!data) data = std::make_shared<const std::vector<uint8_t>>(std::move(raw));
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
    // RinkSide branding: arena textures with EA logos are served with the logos
    // redrawn (shared/frontend/branding_assets.cpp). The patched copy lives while a handle
    // holds it and is rebuilt on a later open; files without EA art are
    // remembered and streamed from disk.
    if (EndsWithCi(name_, ".rx2") && (StartsWithCi(path(), "rendering\\stadium\\") ||
                                      StartsWithCi(path(), "rendering\\jumbotron\\") ||
                                      StartsWithCi(path(), "rendering\\icesurface\\") ||
                                      StartsWithCi(path(), "rendering\\puck\\") ||
                                      StartsWithCi(path(), "rendering\\banner\\"))) {
      std::lock_guard<std::mutex> guard(BrandingMutex(this));
      auto data = branded_.lock();
      if (!data && !unbranded_) {
        unsigned redrawn = 0;
        data = nhl::branding::PatchArenaTextures(ReadFile(host_), &redrawn);
        unbranded_ = !data;
        branded_ = data;
        if (data) REXLOG_INFO("[branding] {}: {} EA logo(s) redrawn", path(), redrawn);
      }
      if (data) {
        *out_file = new MemFile(desired_access, this, data);
        return X_STATUS_SUCCESS;
      }
    }
    *out_file = new HostFile(desired_access, this, host_);
    return X_STATUS_SUCCESS;
  }

  bool can_map() const override { return false; }

 private:
  std::filesystem::path host_;
  bool is_dir_;
  std::shared_ptr<const std::vector<uint8_t>> synth_;
  bool synth_resolved_ = false;
  std::optional<size_t> disk_size_;  // the file's own size, once a redrawn icon was served
  bool registered_ = false;  // Stage-1: registered served bytes with the registry once
  std::weak_ptr<const std::vector<uint8_t>> branded_;  // guarded by BrandingMutex(this)
  std::weak_ptr<const std::vector<uint8_t>> outdoor_;  // the 3 on 3 rink's copy (guarded too)
  std::weak_ptr<const std::vector<uint8_t>> gmc_;      // GM Connected's ice logo (guarded too)
  std::weak_ptr<const std::vector<uint8_t>> partner_[2];  // a partner ice logo, [1] the outdoor rink's (guarded too)
  bool unbranded_ = false;   // arena file checked: no EA logos in it
};

}  // namespace

LooseTreeDevice::LooseTreeDevice(std::string_view mount_path,
                                 const std::filesystem::path& compiled_root,
                                 const std::filesystem::path& override_root)
    : fs::Device(mount_path),
      name_("\\Device\\LooseTree"),
      compiled_root_(compiled_root),
      override_root_(override_root) {}

LooseTreeDevice::~LooseTreeDevice() = default;

namespace {
std::filesystem::path g_generated_root;
}  // namespace

void LooseTreeDevice::SetGeneratedRoot(std::filesystem::path root) { g_generated_root = std::move(root); }

std::vector<std::filesystem::path> LooseTreeDevice::overlay_roots() const {
  std::vector<std::filesystem::path> roots;
  if (!g_generated_root.empty()) roots.push_back(g_generated_root);
  // Player mods (<game>/mods, offline/mods/mods.h) over the launcher's packs in _mods.
  for (const auto& mod : nhl::mods::FileRoots()) roots.push_back(mod);
  roots.push_back(mods_root());
  return roots;
}

bool LooseTreeDevice::Initialize() {
  std::error_code ec;
  if (!std::filesystem::is_directory(compiled_root_, ec)) return false;
  // No override folder: BuildSynth then skips its three probes on every .rx2's first open.
  if (!override_root_.empty() && !std::filesystem::is_directory(override_root_, ec)) override_root_.clear();
  auto root = std::make_unique<LooseTreeEntry>(this, /*parent=*/nullptr,
                                               /*path=*/"", compiled_root_,
                                               /*is_dir=*/true, /*size=*/0);
  root->Populate();
  root_ = std::move(root);
  if (g_mods_replaced || g_mods_added)
    REXLOG_INFO("[mods] {}: {} files replace the game's, {} added", Utf8(mods_root()), g_mods_replaced,
                g_mods_added);
  // The 32-team roster (tools/content/bagm32_roster.py) marks itself: offline leagues then get 32 NHL teams.
  nhl_gmc32_roster(std::filesystem::is_regular_file(mods_root() / "db" / "teams32.txt", ec));
  return true;
}

void LooseTreeDevice::Dump(rex::string::StringBuffer*) {}

fs::Entry* LooseTreeDevice::ResolvePath(std::string_view path) {
  if (!root_) return nullptr;
  size_t i = 0;
  while (i < path.size() && (path[i] == '\\' || path[i] == '/')) ++i;
  return root_->ResolvePath(path.substr(i));
}

std::shared_ptr<const std::vector<uint8_t>> LooseTreeDevice::BuildSynth(
    const std::string& rel, const std::filesystem::path& original) {
#if NHLLEGACY_HAVE_RX2FFI
  if (override_root_.empty()) return nullptr;
  std::error_code ec;
  // Resolve the override location, accepting two layouts:
  //   A) a folder named exactly as the .rx2 INCLUDING the extension —
  //      "<rel>/<NN>.dds" (the original hand-authored loose-override convention);
  //   B) the bulk texture exporter's layout (tdb-gui-api export_all_textures):
  //      a folder named after the .rx2 STEM (no extension) holding
  //      "<NN>_<name>.dds" slot files, or — for a single-texture .rx2 — a flat
  //      sibling file "<stem>.dds" (treated as slot 0).
  // Slot index is the LEADING digits of the .dds stem, so stoul("07_diffuse")
  // yields 7 and the exporter's "<NN>_<name>.dds" naming works unchanged.
  const std::filesystem::path rel_path(rel);
  std::filesystem::path rel_noext = rel_path;
  rel_noext.replace_extension();  // drop ".rx2"

  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> dds;
  auto scan_dir = [&](const std::filesystem::path& dir) {
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (const auto& de : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) break;
      if (!de.is_regular_file(ec)) continue;
      const std::filesystem::path& p = de.path();
      if (!EndsWithCi(Utf8(p.extension()), ".dds")) continue;
      uint32_t slot = 0;
      try {
        // On MSVC `unsigned long` is 32-bit, so stoul's range == uint32_t's and an
        // overflow throws std::out_of_range (caught below); the cast is lossless here.
        slot = static_cast<uint32_t>(std::stoul(p.stem().string()));
      } catch (...) {
        continue;  // no leading digits or out-of-range -> skip this slot file
      }
      std::vector<uint8_t> bytes = ReadFile(p);
      if (!bytes.empty()) dds.emplace_back(slot, std::move(bytes));
    }
  };

  // Folder A (with extension) wins; fall back to the exporter's stem folder (B).
  scan_dir(override_root_ / rel_path);
  if (dds.empty()) scan_dir(override_root_ / rel_noext);
  // Single-texture exporter output: a flat sibling "<stem>.dds" == slot 0.
  if (dds.empty()) {
    std::filesystem::path flat = override_root_ / rel_noext;
    flat += ".dds";
    if (std::filesystem::is_regular_file(flat, ec)) {
      std::vector<uint8_t> bytes = ReadFile(flat);
      if (!bytes.empty()) dds.emplace_back(0u, std::move(bytes));
    }
  }
  if (dds.empty()) return nullptr;

  const std::vector<uint8_t> orig = ReadFile(original);
  if (orig.empty()) return nullptr;

  std::vector<Rx2Override> overrides;
  overrides.reserve(dds.size());
  for (const auto& d : dds) {
    overrides.push_back(Rx2Override{d.first, d.second.data(), d.second.size()});
  }

  uint8_t* out = nullptr;
  size_t out_len = 0;
  const int32_t rc = rx2ffi_replace_textures(orig.data(), orig.size(),
                                             overrides.data(), overrides.size(),
                                             &out, &out_len);
  if (rc != kRx2FfiOk || out == nullptr) {
    REXLOG_WARN("[rx2-override] {} -> conversion failed (rc={})", rel, rc);
    rx2ffi_free(out, out_len);
    return nullptr;
  }
  auto data = std::make_shared<std::vector<uint8_t>>(out, out + out_len);
  rx2ffi_free(out, out_len);
  REXLOG_INFO("[rx2-override] {} <- {} loose .dds ({} -> {} bytes)", rel,
              dds.size(), orig.size(), data->size());
  return data;
#else
  (void)rel;
  (void)original;
  return nullptr;
#endif
}

}  // namespace nhllegacy
