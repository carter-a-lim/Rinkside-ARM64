// Player mods: see offline/mods/mods.h and documentation/game/mods.md.
#include "offline/mods/mods.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include "shared/app/macos/guest_pages.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

#include <rex/logging.h>

#include "online/client/gm-connected/gmc32.h"
#include "offline/rosters/roster_upgrade.h"

namespace nhl::mods {
namespace {

std::filesystem::path g_game;
std::vector<std::filesystem::path> g_roots;  // highest priority first
std::vector<std::string> g_names;           // mods that are on, in order (last wins)
std::set<std::string> g_laid;               // _mods/modfiles.txt, lower case '/'-separated
std::string g_summary;
bool g_scanned = false;
int g_patches = 0;  // patch writes taken (known code sites + data)

// Known instruction patches: the original instruction at the base disc's and TU1's address (the Xenia
// patches people share are TU1's). The value's upper half must keep the instruction and its registers;
// the lower half is the new number.
enum class Site { kCrowd, kSort };
struct Known {
  uint32_t base, tu1, original;
  Site site;
};
constexpr Known kKnown[] = {
    // sub_836962E0 (home / away crowd) and sub_836A0958 (crowd props): cmpwi crN,rX,30 -> 998 above.
    {0x83696344, 0x83697264, 0x2F0B001E, Site::kCrowd},
    {0x8369635C, 0x8369727C, 0x2F0B001E, Site::kCrowd},
    {0x836A0A94, 0x836A197C, 0x2F1F001E, Site::kCrowd},
    // sub_82AE9CD0 (team lists' order): cmplwi crN,rX,30.
    {0x82AE9D30, 0x82AE9F40, 0x2B0B001E, Site::kSort},
    {0x82AE9D3C, 0x82AE9F4C, 0x2B0A001E, Site::kSort},
    {0x82AE9D44, 0x82AE9F54, 0x2B0B001E, Site::kSort},
    {0x82AE9D50, 0x82AE9F60, 0x2B0B001E, Site::kSort},
};
// The recompiled code's range (documentation/re/hooking-guide.md section 7): a write there cannot
// change what runs.
constexpr uint32_t kCodeStart = 0x82450000, kCodeEnd = 0x8398E530;
constexpr uint32_t kImageStart = 0x82000000, kImageEnd = 0x82000000 + 0x1EA0000;

int32_t g_crowd_limit = 0x7FFF;  // a patch's crowd limit; without one, any team with its textures
uint32_t g_sort_limit = 0;       // a patch's sort limit; 0 = none
std::array<bool, 1000> g_crowd{};  // teams with all four crowd textures

struct DataWrite {
  uint32_t address;
  std::vector<uint8_t> bytes;  // big endian, as written to guest memory
  std::optional<std::vector<uint8_t>> expect;
  std::string from;
};
std::vector<DataWrite> g_data;

std::string Lower(std::string s) {
  for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string Key(std::string_view rel) {
  std::string s = Lower(std::string(rel));
  std::replace(s.begin(), s.end(), '\\', '/');
  while (!s.empty() && s.front() == '/') s.erase(s.begin());
  return s;
}
std::string Utf8(const std::filesystem::path& p) {
  const auto u = p.u8string();
  return std::string(u.begin(), u.end());
}
std::filesystem::path RelPath(std::string_view rel) {
  std::string s(rel);
  std::replace(s.begin(), s.end(), '\\', '/');
  return std::filesystem::path(std::u8string(s.begin(), s.end())).make_preferred();
}
std::string ReadText(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
std::vector<uint8_t> ReadBytes(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f || f.tellg() <= 0) return {};
  std::vector<uint8_t> b(size_t(f.tellg()));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(b.data()), b.size());
  return f ? b : std::vector<uint8_t>{};
}
bool Off(const std::string& name) { return name.empty() || name[0] == '.' || name[0] == '_'; }

// A mod folder's files: <mod>/files when it has one, else the mod folder itself.
std::filesystem::path FilesOf(const std::filesystem::path& mod) {
  std::error_code ec;
  return std::filesystem::is_directory(mod / "files", ec) ? mod / "files" : mod;
}

// --- patches -------------------------------------------------------------------------------------

std::optional<uint64_t> Number(std::string s) {
  s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '_' || std::isspace((unsigned char)c); }),
          s.end());
  if (s.empty()) return std::nullopt;
  try {
    size_t used = 0;
    const uint64_t v = std::stoull(s, &used, 0);
    if (used != s.size()) return std::nullopt;
    return v;
  } catch (...) {
    return std::nullopt;
  }
}

// Takes one write from a patch file. `size` in bytes (1, 2, 4, 8).
void Take(uint32_t address, uint64_t value, unsigned size, std::optional<uint64_t> expect, const std::string& from) {
  for (const auto& k : kKnown) {
    if (address != k.base && address != k.tu1) continue;
    const auto v = uint32_t(value);
    if (size != 4 || (v & 0xFFFF0000u) != (k.original & 0xFFFF0000u) ||
        (expect && uint32_t(*expect) != k.original)) {
      REXLOG_WARN("[mods] {}: {:08X} = {:08X} is not the known {} patch (expected {:04X}xxxx): skipped", from,
                  address, v, k.site == Site::kCrowd ? "crowd" : "team order", k.original >> 16);
      return;
    }
    const uint32_t number = v & 0xFFFF;
    if (k.site == Site::kCrowd)
      g_crowd_limit = int32_t(number);
    else
      g_sort_limit = std::max(g_sort_limit, number);
    ++g_patches;
    REXLOG_INFO("[mods] {}: {:08X} {} limit -> {}", from, address,
                k.site == Site::kCrowd ? "crowd" : "team order", number);
    return;
  }
  if (address >= kCodeStart && address < kCodeEnd) {
    REXLOG_WARN("[mods] {}: {:08X} is in the game's code, which RinkSide runs recompiled: this patch "
                "cannot apply (only the known crowd and team-order patches can)",
                from, address);
    return;
  }
  if (address < kImageStart || address + size > kImageEnd) {
    REXLOG_WARN("[mods] {}: {:08X} is outside the game's image: skipped", from, address);
    return;
  }
  DataWrite w{address, {}, std::nullopt, from};
  for (unsigned i = 0; i < size; ++i) w.bytes.push_back(uint8_t(value >> (8 * (size - 1 - i))));
  if (expect) {
    w.expect.emplace();
    for (unsigned i = 0; i < size; ++i) w.expect->push_back(uint8_t(*expect >> (8 * (size - 1 - i))));
  }
  g_data.push_back(std::move(w));
  ++g_patches;
}

// Xenia's patch format (patches/<title id> - <name>.patch.toml):
//   [[patch]]  name = "...", is_enabled = true
//     [[patch.be32]]  address = 0x83697264, value = 0x2F0B00D7      (be8 / be16 / be32 / be64 / f32)
void ReadToml(const std::filesystem::path& file) {
  const std::string from = Utf8(file.filename());
  std::istringstream in(ReadText(file));
  std::string line, kind, name;
  bool enabled = false, in_patch = false;
  std::optional<uint64_t> address, value;
  auto flush = [&]() {
    if (in_patch && enabled && !kind.empty() && address && value) {
      const unsigned size = kind == "be8" ? 1 : kind == "be16" ? 2 : kind == "be64" ? 8 : 4;
      Take(uint32_t(*address), *value, size, std::nullopt, from + " (" + name + ")");
    } else if (in_patch && enabled && !kind.empty()) {
      REXLOG_WARN("[mods] {} ({}): a {} write without a readable address and value: skipped", from, name, kind);
    }
    address.reset();
    value.reset();
  };
  // The writes of a patch come before or after is_enabled: they are kept until the patch ends.
  struct Pending {
    std::string kind;
    std::optional<uint64_t> address, value;
  };
  std::vector<Pending> pending;
  auto end_patch = [&]() {
    for (auto& p : pending) {
      kind = p.kind;
      address = p.address;
      value = p.value;
      flush();
    }
    pending.clear();
    kind.clear();
  };
  while (std::getline(in, line)) {
    if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
    const auto first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos) continue;
    line = line.substr(first);
    while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
    if (line == "[[patch]]") {
      end_patch();
      in_patch = true;
      enabled = false;
      name.clear();
      continue;
    }
    if (line.rfind("[[patch.", 0) == 0) {
      pending.push_back({Lower(line.substr(8, line.size() - 10)), std::nullopt, std::nullopt});
      continue;
    }
    if (line[0] == '[') {  // another table: the patch ends
      end_patch();
      in_patch = false;
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string key = line.substr(0, eq), val = line.substr(eq + 1);
    key.erase(std::remove_if(key.begin(), key.end(), [](char c) { return std::isspace((unsigned char)c); }),
              key.end());
    const auto vfirst = val.find_first_not_of(" \t");
    val = vfirst == std::string::npos ? "" : val.substr(vfirst);
    if (!in_patch) continue;
    if (pending.empty()) {
      if (key == "name") name = val.size() >= 2 && val.front() == '"' ? val.substr(1, val.size() - 2) : val;
      if (key == "is_enabled") enabled = Lower(val) == "true";
      continue;
    }
    auto& p = pending.back();
    if (key == "address") p.address = Number(val);
    if (key == "value") {
      if (p.kind == "f32") {
        try {
          const float f = std::stof(val);
          uint32_t bits;
          std::memcpy(&bits, &f, 4);
          p.value = bits;
        } catch (...) {
        }
      } else {
        p.value = Number(val);
      }
    }
    if (key == "is_enabled") enabled = Lower(val) == "true";  // written after the first write
  }
  end_patch();
}

// patches.txt: one write a line, as people post them: "0x83697264: 2F0B001E -> 2F0B00D7" (old value
// checked), or "0x83697264 = 2F0B00D7". '#' starts a comment.
void ReadPatchList(const std::filesystem::path& file) {
  const std::string from = Utf8(file.filename());
  static const std::regex kLine(
      R"(^\s*(0x[0-9A-Fa-f]+|[0-9A-Fa-f]{8})\s*[:=]\s*(?:(?:0x)?([0-9A-Fa-f]+)\s*->\s*)?(?:0x)?([0-9A-Fa-f]+)\s*$)");
  std::istringstream in(ReadText(file));
  std::string line;
  while (std::getline(in, line)) {
    if (const size_t hash = line.find('#'); hash != std::string::npos) line.resize(hash);
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;
    if (!std::regex_match(line, m, kLine)) {
      REXLOG_WARN("[mods] {}: unreadable line '{}'", from, line);
      continue;
    }
    std::string a = m[1].str();
    if (a.rfind("0x", 0) != 0) a = "0x" + a;
    const auto address = Number(a), value = Number("0x" + m[3].str());
    if (!address || !value) continue;
    const unsigned size = std::max<unsigned>(1, unsigned(m[3].length() + 1) / 2);
    std::optional<uint64_t> expect;
    if (m[2].matched) expect = Number("0x" + m[2].str());
    Take(uint32_t(*address), *value, size > 4 ? 8 : size > 2 ? 4 : size, expect, from);
  }
}

void ReadPatches(const std::filesystem::path& mod) {
  std::vector<std::filesystem::path> files;
  std::error_code ec;
  for (const auto& dir : {mod, mod / "patches"}) {
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
      if (!e.is_regular_file(ec)) continue;
      const std::string leaf = Lower(Utf8(e.path().filename()));
      if (leaf.ends_with(".patch.toml") || leaf == "patches.txt" || (dir != mod && leaf.ends_with(".txt")))
        files.push_back(e.path());
    }
  }
  std::sort(files.begin(), files.end());
  for (const auto& f : files) {
    if (Lower(Utf8(f.filename())).ends_with(".toml"))
      ReadToml(f);
    else
      ReadPatchList(f);
  }
}

// --- crowds --------------------------------------------------------------------------------------

void ScanCrowds() {
  std::map<int, unsigned> parts;  // bit 0-1 team_<t>_{0,1}, 2-3 prop_team_{0,1}_<t>
  static const std::regex kTeam(R"(team_(\d{1,3})_([01])_cm\.rx2)"), kProp(R"(prop_team_([01])_(\d{1,3})_cm\.rx2)");
  std::vector<std::filesystem::path> roots = g_roots;
  roots.push_back(g_game / "_mods");
  roots.push_back(g_game / "_compiled");
  for (const auto& root : roots) {
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(root / "rendering" / "crowd", ec)) {
      const std::string leaf = Lower(Utf8(e.path().filename()));
      std::smatch m;
      if (std::regex_match(leaf, m, kProp))
        parts[std::stoi(m[2].str())] |= 4u << std::stoi(m[1].str());
      else if (std::regex_match(leaf, m, kTeam))
        parts[std::stoi(m[1].str())] |= 1u << std::stoi(m[2].str());
    }
  }
  std::string extra;
  for (const auto& [team, bits] : parts) {
    if (team < 0 || team >= int(g_crowd.size())) continue;
    g_crowd[team] = bits == 15;
    if (team >= 30 && team != 998 && bits == 15) extra += (extra.empty() ? "" : ", ") + std::to_string(team);
  }
  if (!extra.empty()) REXLOG_INFO("[mods] crowd textures for teams {} (their own crowd in their arena)", extra);
}

void ScanFolders(const std::filesystem::path& game_root) {
  const auto library = game_root / "mods";
  std::error_code ec;
  // Which mods are on, in order (the last wins a file).
  std::vector<std::string> names;
  if (const auto list = library / "enabled.txt"; std::filesystem::is_regular_file(list, ec)) {
    std::istringstream in(ReadText(list));
    for (std::string line; std::getline(in, line);) {
      while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
      const auto first = line.find_first_not_of(" \t");
      if (first == std::string::npos || line[first] == '#') continue;
      names.push_back(line.substr(first));
    }
  } else {
    for (const auto& e : std::filesystem::directory_iterator(library, ec))
      if (e.is_directory(ec) && !Off(Utf8(e.path().filename()))) names.push_back(Utf8(e.path().filename()));
    std::sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return Lower(a) < Lower(b); });
  }
  for (const auto& name : names) {
    const auto dir = library / RelPath(name);
    if (name.find("..") != std::string::npos || !std::filesystem::is_directory(dir, ec)) {
      REXLOG_WARN("[mods] {}: no such mod folder in {}", name, Utf8(library));
      continue;
    }
    g_names.push_back(name);
    const int before = g_patches;
    ReadPatches(dir);
    // Any subfolder means game files (top-level files are the mod's own: mod.json, readme, patches).
    bool has_files = false;
    const auto files = FilesOf(dir);
    for (const auto& e : std::filesystem::directory_iterator(files, ec))
      if (e.is_directory(ec) && Lower(Utf8(e.path().filename())) != "patches") has_files = true;
    if (has_files) g_roots.insert(g_roots.begin(), files);  // later mods first
    REXLOG_INFO("[mods] mod '{}' on: {}{}", name, has_files ? "files" : "no files",
                g_patches > before ? ", " + std::to_string(g_patches - before) + " patch writes" : "");
  }
}

}  // namespace

void Scan(const std::filesystem::path& game_root, bool launcher_only) {
  if (g_scanned) return;
  g_scanned = true;
  g_game = game_root;
  if (!launcher_only) ScanFolders(game_root);
  std::error_code ec;
  // The launcher's mods menu lays mod files into _mods and lists them here.
  if (const auto laid = game_root / "_mods" / "modfiles.txt"; std::filesystem::is_regular_file(laid, ec)) {
    std::istringstream in(ReadText(laid));
    for (std::string line; std::getline(in, line);) {
      while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
      if (!line.empty()) g_laid.insert(Key(line));
    }
  }
  if (!launcher_only) ScanCrowds();
  if (!g_names.empty() || !g_laid.empty()) {
    g_summary = std::to_string(g_names.size()) + " mod folder(s)";
    for (size_t i = 0; i < g_names.size(); ++i) g_summary += (i ? ", " : " (") + g_names[i];
    if (!g_names.empty()) g_summary += ")";
    if (!g_laid.empty()) g_summary += ", " + std::to_string(g_laid.size()) + " file(s) the launcher's mods laid in _mods";
    if (g_patches) g_summary += ", " + std::to_string(g_patches) + " patch write(s)";
    REXLOG_INFO("[mods] on: {}; {}", g_summary, BlocksOnline() ? "online play is off" : "local music only");
  }
}

const std::vector<std::filesystem::path>& FileRoots() { return g_roots; }

std::optional<std::filesystem::path> Find(std::string_view rel) {
  std::error_code ec;
  const auto p = RelPath(rel);
  for (const auto& root : g_roots)
    if (std::filesystem::is_regular_file(root / p, ec)) return root / p;
  return std::nullopt;
}

bool Provides(std::string_view rel) { return Find(rel).has_value() || g_laid.count(Key(rel)) > 0; }

bool BlocksOnline() {
  // Match the launcher's actual overlay, never a mod name or the whole audio tree.
  if (!g_names.empty()) return true;
  return std::any_of(g_laid.begin(), g_laid.end(), [](const std::string& path) {
    return path != "audio/music/music_samples.sbs" && path != "audio/music/music_samples.sbr" &&
           path != "audio/music/music_musicboxdata.bin";
  });
}

const std::string& Summary() { return g_summary; }

std::string OnlineNotice() {
  const char* online = std::getenv("NHL_ONLINE");
  if (!BlocksOnline() || !online || !*online || std::strcmp(online, "0") == 0) return "";
  return "Turn off other mods to play online. You can leave My music on.";
}

std::string StampKey() {
  std::string key;
  for (const auto& root : g_roots) key += Utf8(root) + "|";
  std::error_code ec;
  const auto laid = g_game / "_mods" / "modfiles.txt";
  if (const auto size = std::filesystem::file_size(laid, ec); !ec)
    key += "modfiles " + std::to_string(size) + " " +
           std::to_string(int64_t(std::filesystem::last_write_time(laid, ec).time_since_epoch().count()));
  return key;
}

void ApplyDataPatches(uint8_t* base) {
#if defined(_WIN32) || defined(__APPLE__)
  for (const auto& w : g_data) {
    uint8_t* at = base + w.address;
#ifdef __APPLE__
    uintptr_t lo, hi;
    const auto start = reinterpret_cast<uintptr_t>(at);
    if (!nhl::mac::ReadableRegion(start, lo, hi) || w.bytes.size() > hi - start ||
        (w.expect && w.expect->size() > hi - start)) {
#else
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(at, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) {
#endif
      REXLOG_WARN("[mods] {}: {:08X} is not in the game's memory: skipped", w.from, w.address);
      continue;
    }
    if (w.expect && std::memcmp(at, w.expect->data(), w.expect->size()) != 0) {
      REXLOG_WARN("[mods] {}: {:08X} does not hold the value the patch expects (another game version?): skipped",
                  w.from, w.address);
      continue;
    }
    // The image's read-only sections (constants, strings) are read-only pages here too: opened for the write, as
    // Xenia writes its patches into the image before the game runs.
#ifdef __APPLE__
    if (!nhl::mac::WriteData(at, w.bytes.data(), w.bytes.size())) {
      REXLOG_WARN("[mods] {}: {:08X} could not be updated", w.from, w.address);
      continue;
    }
#else
    DWORD old = 0;
    if (!VirtualProtect(at, w.bytes.size(), PAGE_READWRITE, &old)) {
      REXLOG_WARN("[mods] {}: {:08X} cannot be written: skipped", w.from, w.address);
      continue;
    }
    std::memcpy(at, w.bytes.data(), w.bytes.size());
    VirtualProtect(at, w.bytes.size(), old, &old);
#endif
    REXLOG_INFO("[mods] {}: wrote {} byte(s) at {:08X}", w.from, w.bytes.size(), w.address);
  }
#else
  if (!g_data.empty()) REXLOG_WARN("[mods] Guest memory patches are unsupported on this platform");
#endif
}

bool RosterHasOwnColours(uint32_t team) {
  static const bool own = [team] {
    std::optional<std::filesystem::path> installed = Find("db/nhlng.db");
    std::error_code ec;
    if (!installed && std::filesystem::is_regular_file(g_game / "_mods" / "db" / "nhlng.db", ec))
      installed = g_game / "_mods" / "db" / "nhlng.db";
    if (!installed) return false;
    const auto mine = roster_upgrade::RowsWhere(ReadBytes(*installed), "sozv", "BSXd", team);
    const auto game = roster_upgrade::RowsWhere(ReadBytes(g_game / "_compiled" / "db" / "nhlng.db"), "sozv", "BSXd",
                                                team);
    const bool differ = !mine.empty() && !game.empty() && mine != game;
    if (differ) REXLOG_INFO("[mods] the installed roster has its own colours for team {}", team);
    return differ;
  }();
  return own;
}

}  // namespace nhl::mods

extern "C" int32_t nhl_crowd_cap(int32_t team) {
  using namespace nhl::mods;
  if (team < 30) return 30;
  const bool own = team < g_crowd_limit && team < int32_t(g_crowd.size()) && g_crowd[size_t(team)];
  static std::array<std::atomic<bool>, 1000> said{};
  if (team < int32_t(said.size()) && !said[size_t(team)].exchange(true))
    REXLOG_INFO("[mods] crowd for team {}: {}", team, own ? "its own textures" : "the generic crowd (998)");
  return own ? team + 1 : 30;
}

extern "C" uint32_t nhl_team_sort_limit(uint32_t game_limit) {
  uint32_t limit = std::max(game_limit, nhl_gmc32_roster_ready() ? 32u : 30u);
  return std::max(limit, nhl::mods::g_sort_limit);
}
