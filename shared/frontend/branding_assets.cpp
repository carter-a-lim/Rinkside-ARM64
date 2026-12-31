#include "online/client/network/online.h"
#include "shared/frontend/branding.h"
#include "shared/gameplay/arcade_threes.h"
#include "offline/rosters/roster_upgrade.h"
#include "offline/mods/mods.h"
#ifndef NHL_OFFLINE_ONLY
#include "online/client/profile/name_tags.h"
#endif
#include "online/client/spectating/spectate_ui_assets.h"
#include "offline/threes/lineup.h"
#include "offline/franchise/live_start.h"
#include <cstdlib>
#include <algorithm>
#include <array>
#include <bit>
#include <list>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#ifdef __APPLE__
#include <rex/xenos/texture.h>
#else
#include <rex/graphics/pipeline/texture/util.h>
#include <rex/graphics/xenos.h>
#endif
#include <rex/logging.h>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#include <mach-o/dyld.h>
#include <sys/file.h>
#include <unistd.h>
#else
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif
#ifndef NHL_OFFLINE_ONLY
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>
#undef STB_TRUETYPE_IMPLEMENTATION
#undef STBTT_STATIC
#endif
namespace nhl::branding {
namespace {
using Bytes = std::vector<uint8_t>;
#ifndef __APPLE__
using Microsoft::WRL::ComPtr;
#endif

uint32_t Word(std::span<const uint8_t> b, size_t p) {
  if (p > b.size() || b.size() - p < 4)
    throw std::runtime_error("truncated BIG word");
  return (uint32_t(b[p]) << 24) | (uint32_t(b[p + 1]) << 16) |
         (uint32_t(b[p + 2]) << 8) | b[p + 3];
}
void Store(Bytes &b, size_t p, uint32_t value) {
  for (int i = 3; i >= 0; --i) {
    b.at(p + i) = uint8_t(value);
    value >>= 8;
  }
}
// Files read while the generated files are made (see InputsStamp), else null.
thread_local std::vector<std::filesystem::path> *g_inputs = nullptr;
std::filesystem::path g_menu_root;
// The menu notification's ranked line (StartWelcomeFetch), when one was asked for.
std::future<std::optional<std::string>> g_ranked_message;
Bytes Read(const std::filesystem::path &path) {
  if (g_inputs)
    g_inputs->push_back(path);
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() < 0 || file.tellg() > 64 * 1024 * 1024)
    throw std::runtime_error("missing or oversized logo template");
  Bytes bytes(size_t(file.tellg()));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char *>(bytes.data()), bytes.size()))
    throw std::runtime_error("logo template read failed");
  return bytes;
}
// A game file as the loose tree serves it: <game>/_mods/<rel> when the menu or
// roster tools replaced it (the team logo archives), else _compiled/<rel>.
std::string RelText(const std::filesystem::path &rel) {
  const auto u8 = rel.generic_u8string();
  return std::string(u8.begin(), u8.end());
}
Bytes Source(const std::filesystem::path &root, const std::filesystem::path &rel) {
  // A player mod (<game>/mods, offline/mods/mods.h) first: RinkSide's patches then go on top of its file.
  if (g_inputs)
    for (const auto &mod_root : nhl::mods::FileRoots())
      g_inputs->push_back(mod_root / rel);
  if (const auto mod = nhl::mods::Find(RelText(rel)))
    return Read(*mod);
#ifdef __APPLE__
  if (const auto* roster = std::getenv("RINKSIDE_ROSTER_ROOT"); roster && *roster) {
    const auto file = std::filesystem::path(roster) / rel;
    if (g_inputs) g_inputs->push_back(file);
    if (std::filesystem::is_regular_file(file)) return Read(file);
  }
#endif
  const auto mod = root.parent_path() / "_mods" / rel;
  if (g_inputs)
    g_inputs->push_back(mod); // a mod added later changes the source too
  std::error_code ec;
  return Read(std::filesystem::is_regular_file(mod, ec) ? mod : root / rel);
}
Bytes Unpack(std::span<const uint8_t> input) {
  if (input.size() < 5 || input[0] != 0x10 || input[1] != 0xFB)
    return Bytes(input.begin(), input.end());
  const size_t expected =
      (size_t(input[2]) << 16) | (size_t(input[3]) << 8) | input[4];
  if (expected > 4 * 1024 * 1024)
    throw std::runtime_error("oversized RefPack logo");
  Bytes out;
  out.reserve(expected);
  size_t p = 5;
  auto byte = [&]() {
    if (p == input.size())
      throw std::runtime_error("truncated RefPack logo");
    return unsigned(input[p++]);
  };
  while (p < input.size()) {
    unsigned c = byte(), literals, count = 0, distance = 0;
    bool stop = false;
    if (c >= 0xFC) {
      literals = c & 3;
      stop = true;
    } else if (c >= 0xE0)
      literals = ((c & 31) << 2) + 4;
    else if (c >= 0xC0) {
      unsigned a = byte(), b = byte(), d = byte();
      literals = c & 3;
      count = ((c & 12) << 6) + d + 5;
      distance = ((c & 16) << 12) + (a << 8) + b + 1;
    } else if (c >= 0x80) {
      unsigned a = byte(), b = byte();
      literals = a >> 6;
      count = (c & 63) + 4;
      distance = ((a & 63) << 8) + b + 1;
    } else {
      unsigned a = byte();
      literals = c & 3;
      count = ((c & 28) >> 2) + 3;
      distance = ((c & 96) << 3) + a + 1;
    }
    if (literals > input.size() - p || out.size() + literals + count > expected)
      throw std::runtime_error("invalid RefPack logo lengths");
    for (unsigned i = 0; i < literals; ++i)
      out.push_back(input[p++]);
    if (count && distance > out.size())
      throw std::runtime_error("invalid RefPack back reference");
    for (unsigned i = 0; i < count; ++i)
      out.push_back(out[out.size() - distance]);
    if (stop) {
      if (out.size() != expected)
        throw std::runtime_error("short RefPack logo");
      return out;
    }
  }
  throw std::runtime_error("unterminated RefPack logo");
}
Bytes Pack(std::span<const uint8_t> input) {
  Bytes out = {0x10, 0xFB, uint8_t(input.size() >> 16),
               uint8_t(input.size() >> 8), uint8_t(input.size())};
  size_t pos = 0;
  while (input.size() - pos >= 4) {
    const auto count = std::min(size_t(112), (input.size() - pos) & ~size_t(3));
    out.push_back(uint8_t(0xE0 | ((count - 4) >> 2)));
    out.insert(out.end(), input.begin() + pos, input.begin() + pos + count);
    pos += count;
  }
  out.push_back(uint8_t(0xFC | (input.size() - pos)));
  out.insert(out.end(), input.begin() + pos, input.end());
  return out;
}
struct Entry {
  std::string name;
  Bytes bytes;
  size_t directory;
  bool marker;
};
std::vector<Entry> Parse(const Bytes &input) {
  if (input.size() < 16 || Word(input, 0) != 0x42494746 || Word(input, 8) > 256)
    throw std::runtime_error("unsupported BIG logo template");
  std::vector<Entry> entries;
  size_t p = 16;
  for (unsigned i = 0; i < Word(input, 8); ++i) {
    const size_t off = Word(input, p), size = Word(input, p + 4), directory = p;
    p += 8;
    std::string name;
    while (p < input.size() && input[p] && name.size() < 32)
      name += char(input[p++]);
    if (p == input.size() || input[p++])
      throw std::runtime_error("invalid BIG name");
    if (off > input.size() || size > input.size() - off)
      throw std::runtime_error("invalid BIG bounds");
    entries.push_back({name,
                       Bytes(input.begin() + off, input.begin() + off + size),
                       directory, size == 0});
  }
  if (p > Word(input, 12))
    throw std::runtime_error("unexpected BIG directory size");
  return entries;
}
Bytes Resource(unsigned id) {
#ifdef __APPLE__
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size))
    throw std::runtime_error("Cannot locate RinkSide resources");
  auto dir = std::filesystem::path(path.data()).parent_path().parent_path() / "Resources/branding";
  return Read(dir / std::to_string(id));
#else
  auto module = GetModuleHandleW(nullptr);
  auto resource =
      FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
  if (!resource)
    throw std::runtime_error("Rinkside texture resource missing");
  const auto size = SizeofResource(module, resource);
  const auto data = static_cast<const uint8_t *>(
      LockResource(LoadResource(module, resource)));
  if (!data || (id != 10218 && size != 512 * 512 && size != 512 * 256))
    throw std::runtime_error("Rinkside BC3 resource size invalid");
  return Bytes(data, data + size);
#endif
}
// Byte offset of element (x, y) in an Xbox 360 tiled 2D texture: pitch in
// elements (blocks for DXT), 2^log2_bytes bytes per element. Same equation as
// the SDK's texture_util::GetTiledOffset2D.
size_t Tiled(unsigned x, unsigned y, unsigned pitch, unsigned log2_bytes) {
  const auto macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (log2_bytes + 7);
  const auto micro = ((x & 7) + ((y & 6) << 2)) << log2_bytes;
  const auto o = macro + ((micro & ~15u) << 1) + (micro & 15) +
                 ((y & 8) << (3 + log2_bytes)) + ((y & 1) << 4);
  return ((o & ~511u) << 3) + ((o & 448) << 2) + (o & 63) + ((y & 16) << 7) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6);
}
Bytes Repack(const Bytes &original, const std::vector<Entry> &entries) {
  const auto first = Word(original, 16);
  if (first < Word(original, 12) || first > 4096 || first > original.size())
    throw std::runtime_error("invalid title directory");
  Bytes out(original.begin(), original.begin() + first);
  for (const auto &entry : entries) {
    out.resize((out.size() + 63) & ~size_t(63), 0);
    Store(out, entry.directory, uint32_t(out.size()));
    Store(out, entry.directory + 4, uint32_t(entry.bytes.size()));
    out.insert(out.end(), entry.bytes.begin(), entry.bytes.end());
  }
  const uint32_t size = uint32_t(out.size() - 16);
  for (unsigned i = 0; i < 4; ++i)
    out[4 + i] = uint8_t(size >> (8 * i));
  return out;
}
Bytes Replace(const Bytes &original, const Bytes &blocks, const char *key,
              unsigned height) {
  auto entries = Parse(original);
  bool replaced = false;
  for (auto &entry : entries)
    if (entry.name == key && !entry.marker) {
      auto texture = Unpack(entry.bytes);
      if (texture.size() != 96 + 512 * height ||
          Word(texture, 0) != 0x58505232 || texture[79] != 0x54 ||
          Word(texture, 80) != ((height - 1) << 13 | 511))
        throw std::runtime_error("unsupported title XPR2 layout");
      for (unsigned y = 0; y < height / 4; ++y)
        for (unsigned x = 0; x < 128; ++x) {
          const size_t src = (y * 128 + x) * 16,
                       dst = 96 + Tiled(x, y, 128, 4);
          for (unsigned i = 0; i < 16; i += 2) {
            texture.at(dst + i) = blocks.at(src + i + 1);
            texture.at(dst + i + 1) = blocks.at(src + i);
          }
        }
      entry.bytes = std::move(texture);
      replaced = true;
    }
  if (!replaced)
    throw std::runtime_error("title texture entry missing");
  return Repack(original, entries);
}
// PRESS START's EA copyright line: its binding is blanked. Leave the copyright
// field and logo bindings independent. An empty localization key resolves to
// empty text.
void WithoutCopyright(std::vector<Entry> &entries) {
  for (auto &entry : entries)
    if (entry.name == "1") {
      auto constants = Unpack(entry.bytes);
      const std::string field = "TitleScreen_Copyright";
      auto found = std::search(constants.begin(), constants.end(),
                               field.begin(), field.end());
      if (found == constants.end())
        throw std::runtime_error("title copyright binding not found");
      std::fill(found, found + field.size(), 0);
      entry.bytes = Pack(constants);
    }
}
// The menus' music only starts once a movie has played (the EA SPORTS logo movie
// between LEGAL and PRESS START, else a game's matchup intro), so that movie step
// stays but shows nothing: the logo movie file is replaced by the 1.7 s replay
// wipe (no sound) and the bootflow plays it at _alpha 0. An unbound movie (the
// "no bootflow movies" path) left the title and menus silent until a game; a
// hidden (_visible false) player never starts its movie; a missing movie file or
// one cut to a few frames hangs the bootflow before PRESS START.
//
// bootflowEventHandler's Handle_AdvanceBootflowScreen, after
// mcMoviePlayer.playVideo(...):  m_bootflowLevel.mcMoviePlayer._visible = true;
// becomes                        m_bootflowLevel.mcMoviePlayer._alpha = 0;
Bytes WithInvisibleBootMovie(const Bytes &original) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(),
                          [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(),
                               [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end())
    throw std::runtime_error("bootflow framework scripts missing");
  auto actions = Unpack(apt->bytes);
  const auto pool = Unpack(constants->bytes);
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x8A, "_alpha"}, {0xE2, "_visible"}, {0x2A0, "m_bootflowLevel"},
           {0x2B1, "mcMoviePlayer"}, {0x2C6, "playVideo"}}) {
    const size_t record = 32 + index * 8;
    if (record + 8 > pool.size())
      throw std::runtime_error("unexpected bootflow dictionary");
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() ||
        length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected bootflow dictionary");
  }
  // PushConstW playVideo, CallMethodPop, PushConstW m_bootflowLevel, GetVariable,
  // PushConstW mcMoviePlayer, GetMember, PushConst _visible, PushTrue, SetMember, Jump
  const Bytes visible = {0xA3, 0x02, 0xC6, 0x5D, 0xA3, 0x02, 0xA0, 0x1C, 0xA3,
                         0x02, 0xB1, 0x4E, 0xA2, 0xE2, 0x73, 0x4F, 0x99};
  const auto found = std::search(actions.begin(), actions.end(), visible.begin(), visible.end());
  if (found == actions.end() ||
      std::search(found + 1, actions.end(), visible.begin(), visible.end()) != actions.end())
    throw std::runtime_error("bootflow movie visibility not found");
  // PushConst _alpha, PushZero (same length as PushConst _visible, PushTrue)
  found[13] = 0x8A;
  found[14] = 0x59;
  apt->bytes = Pack(actions);
  return Repack(original, entries);
}

// Main-menu notification copy is supplied by tips and online dynamic messages.
// Normalize it at UpdateBanner, before either source can display a promotion.
Bytes WithWelcomeMessage(const Bytes &original, const std::string &text) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(),
                          [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(),
                               [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end())
    throw std::runtime_error("menu notification scripts missing");
  auto actions = Unpack(apt->bytes), pool = Unpack(constants->bytes);
  // Reuse UpdateBanner's diagnostic-only string slot for the welcome literal.
  // Validate the dictionary indices used below against the supported template.
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x03, "mBIsBeAPro"}, {0x0F, ""}, {0x8B, "UpdateBanner"}, {0x8C, "TITLE"},
           {0x8D, "MESSAGE"}, {0x9B, "objMessage.MESSAGE "},
           {0xD4, "BUTTON"}, {0xA2, "BUTTON_MC"}}) {
    const size_t record = 32 + index * 8;
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() ||
        length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected menu notification dictionary");
  }
  const Bytes trace = {0xAE, 0x00, 0xA2, 0x8B, 0x47, 0x26,
                       0xA2, 0x99, 0xAE, 0x0D, 0x47, 0x26,
                       0xA2, 0x9A, 0xB9, 0x02, 0xAF, 0x8C, 0x47, 0x26,
                       0xA2, 0x9B, 0xB9, 0x02, 0xAF, 0x8D, 0x47, 0x26};
  const Bytes welcome = {
      0xAE, 0x03, 0x9D, 0x00, 0x00, 0x00, 0x00, 0x14, // Be a Pro: skip this patch
      0xB9, 0x02, 0x4C, 0xA2, 0x8D, 0xA2, 0x9B, 0x4F, // MESSAGE = welcome
      0x4C, 0xA2, 0xA2, 0x75, 0x4F,                   // BUTTON_MC = null (no link)
      0xA2, 0xD4, 0x75, 0x4F,                         // BUTTON = null: no hidden tuner action on Y
      0xB9, 0x02, 0x17};                              // balanced padding
  const auto found = std::search(actions.begin(), actions.end(), trace.begin(), trace.end());
  if (found == actions.end() || (found - actions.begin()) % 4 != 0 ||
      welcome.size() != trace.size() ||
      std::search(found + 1, actions.end(), trace.begin(), trace.end()) != actions.end())
    throw std::runtime_error("menu notification UpdateBanner not found");
  std::copy(welcome.begin(), welcome.end(), found);
  Store(pool, 32 + 0x9B * 8 + 4, uint32_t(pool.size()));
  pool.insert(pool.end(), text.begin(), text.end());
  pool.push_back(0);
  apt->bytes = Pack(actions);
  constants->bytes = Pack(pool);
  return Repack(original, entries);
}

// Small APT assembler: labels and aligned branch / StoreRegister encodings,
// positioned at `base` in the action stream (alignment is absolute).
class Asm {
public:
  explicit Asm(size_t base) : base_(base) {}
  Asm &operator()(std::initializer_list<uint8_t> ops) {
    code_.insert(code_.end(), ops);
    return *this;
  }
  unsigned Label() {
    labels_.push_back(SIZE_MAX);
    return unsigned(labels_.size() - 1);
  }
  void Bind(unsigned label) { labels_.at(label) = code_.size(); }
  void BindAt(unsigned label, size_t offset) { labels_.at(label) = offset; }
  void Branch(uint8_t op, unsigned label) {  // 0x99 jump, 0x9D if (pops)
    code_.push_back(op);
    Align();
    fixups_.push_back({code_.size(), label});
    code_.insert(code_.end(), 4, 0);
  }
  void Store(unsigned reg) {  // StoreRegister then Pop
    code_.push_back(0x87);
    Align();
    for (int shift = 24; shift >= 0; shift -= 8) code_.push_back(uint8_t(reg >> shift));
    code_.push_back(0x17);
  }
  void Raw(std::span<const uint8_t> bytes) { code_.insert(code_.end(), bytes.begin(), bytes.end()); }
  void Align() {
    while ((base_ + code_.size()) % 4) code_.push_back(0);
  }
  Bytes Finish(size_t size) {
    if (code_.size() > size)
      throw std::runtime_error("team-select user display does not fit");
    for (const auto &[at, label] : fixups_) {
      if (labels_.at(label) == SIZE_MAX)
        throw std::runtime_error("unbound team-select label");
      const auto delta = uint32_t(int32_t(labels_[label]) - int32_t(at + 4));
      for (int i = 0; i < 4; ++i) code_[at + i] = uint8_t(delta >> (24 - 8 * i));
    }
    code_.resize(size, 0x17);  // unreachable padding
    return code_;
  }
  size_t size() const { return code_.size(); }

private:
  size_t base_;
  Bytes code_;
  std::vector<size_t> labels_;
  std::vector<std::pair<size_t, unsigned>> fixups_;
};

// The save system's boot flow shows the Xbox 360 autosave notice (localized
// SL_AutoSaveAlwaysOn, one "Okay" button) through Handle_DialogBox. Answer it as
// its Okay button does (saveload's own boot callbacks do the same), without
// showing it; every other dialog is shown as before. Room comes from the
// handler's entry traces and from building its popup object in one InitObject.
Bytes WithoutAutosaveNotice(const Bytes &original) {
  auto entries = Parse(original);
  auto apt = std::find_if(entries.begin(), entries.end(),
                          [](const Entry &e) { return e.name == "0"; });
  auto constants = std::find_if(entries.begin(), entries.end(),
                               [](const Entry &e) { return e.name == "1"; });
  if (apt == entries.end() || constants == entries.end())
    throw std::runtime_error("save-load scripts missing");
  auto actions = Unpack(apt->bytes), pool = Unpack(constants->bytes);
  for (const auto &[index, name] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x00, "msgID"}, {0x01, "gGetLastUILevel"}, {0x05, "gSLM"}, {0x0E, "IsActive"},
           {0x0F, "WARNING! NOT EXPECTING DIALOG FOR SAVE/LOAD OPERATIONS"},
           {0x14, "strId"}, {0x15, "message"}, {0x16, "isMessageLocalize"},
           {0x18, "localizeButtons"}, {0x19, "nButtons"}, {0x1A, "defaultBtn"},
           {0x1D, "Handle_DialogBox::[text, options, defaultBtn] = "}, {0x1E, "options"},
           {0x1F, "Object"}, {0x20, "length"}, {0x24, "ION_SaveLoad"},
           {0x25, "NotifyUserSelection"}, {0x99, "GetActiveControllerID"}}) {
    const size_t record = 32 + index * 8;
    const size_t offset = Word(pool, record + 4), length = std::strlen(name);
    if (Word(pool, record) != 1 || offset >= pool.size() ||
        length >= pool.size() - offset ||
        !std::equal(name, name + length + 1, pool.begin() + offset))
      throw std::runtime_error("unexpected save-load dictionary");
  }
  // Handle_DialogBox(text: r7, arrOptions: r5, defaultBtn: r8), _global in r1:
  //   trace("Handle_DialogBox::..." + [defaultBtn, options, text]);
  //   if (!gSLM.IsActive()) trace("WARNING! ...");
  //   r6 = gGetLastUILevel(); r3 = new Object(); r4 = arrOptions.length;
  //   r3.strId = msgID; r3.isMessageLocalize = true; r3.localizeButtons = false;
  //   r3.message = text; r3.nButtons = r4; r3.defaultBtn = defaultBtn;
  const Bytes entry = {
      0xA2, 0x1D, 0xB9, 0x08, 0xAE, 0x1E, 0xB9, 0x07, 0xB5, 0x03, 0x42, 0x47, 0x26,
      0x59, 0xB9, 0x01, 0xAF, 0x05, 0xA2, 0x0E, 0x52, 0x12, 0x12, 0x9D, 0, 0, 0, 3,
      0xA2, 0x0F, 0x26, 0x59, 0xB9, 0x01, 0xA2, 0x01, 0x52, 0x87, 0, 0, 0, 0, 0, 6,
      0x17, 0x59, 0xA2, 0x1F, 0x40, 0x87, 0, 0, 0, 0, 0, 3, 0x17, 0xB9, 0x05, 0xAF,
      0x20, 0x87, 0, 0, 0, 0, 0, 4, 0x17, 0xB9, 0x03, 0xA2, 0x14, 0xAE, 0x00, 0x4F,
      0xB9, 0x03, 0xA2, 0x16, 0x73, 0x4F, 0xB9, 0x03, 0xA2, 0x18, 0x74, 0x4F, 0xB9, 0x03,
      0xA2, 0x15, 0xB9, 0x07, 0x4F, 0xB9, 0x03, 0xA2, 0x19, 0xB9, 0x04, 0x4F, 0xB9, 0x03,
      0xA2, 0x1A, 0xB9, 0x08, 0x4F};
  const auto found = std::search(actions.begin(), actions.end(), entry.begin(), entry.end());
  if (found == actions.end() || (found - actions.begin()) % 4 != 0 ||
      std::search(found + 1, actions.end(), entry.begin(), entry.end()) != actions.end())
    throw std::runtime_error("save-load dialog handler not found");
  Asm a(found - actions.begin());
  const unsigned shown = a.Label();
  // if (text == ltxt("SL_AutoSaveAlwaysOn")) {
  //   ION_SaveLoad.NotifyUserSelection(0, gSLM.GetActiveControllerID()); return 0; }
  a({0xB9, 0x07, 0xA2, 0x1D, 0x5A, 0xB9, 0x01, 0xA2, 0x0F, 0x52, 0x49, 0x12});
  a.Branch(0x9D, shown);
  a({0x59, 0xB9, 0x01, 0xAF, 0x05, 0xA2, 0x99, 0x52,
     0x59, 0xB5, 0x02, 0xB9, 0x01, 0xAF, 0x24, 0xB2, 0x25, 0x59, 0x3E});
  a.Bind(shown);
  a({0x59, 0xB9, 0x01, 0xA2, 0x01, 0x52});  // r6 = gGetLastUILevel()
  a.Store(6);
  a({0xB9, 0x05, 0xAF, 0x20});  // r4 = arrOptions.length
  a.Store(4);
  // r3 = {strId: msgID, isMessageLocalize: true, localizeButtons: false,
  //       message: text, nButtons: r4, defaultBtn: defaultBtn}
  a({0xA2, 0x14, 0xAE, 0x00, 0xA2, 0x16, 0x73, 0xA2, 0x18, 0x74, 0xA2, 0x15, 0xB9, 0x07,
     0xA2, 0x19, 0xB9, 0x04, 0xA2, 0x1A, 0xB9, 0x08, 0xB5, 0x06, 0x43});
  a.Store(3);
  while (a.size() + 2 <= entry.size()) a({0x59, 0x17});  // executed: balanced no-ops
  if (a.size() != entry.size())
    throw std::runtime_error("save-load dialog patch does not fit");
  const Bytes code = a.Finish(entry.size());
  std::copy(code.begin(), code.end(), found);
  // The trace-only strings become the notice's key and the localizer's name.
  for (const auto &[index, text] : std::initializer_list<std::pair<unsigned, const char *>>{
           {0x1D, "SL_AutoSaveAlwaysOn"}, {0x0F, "ltxt"}}) {
    Store(pool, 32 + index * 8 + 4, uint32_t(pool.size()));
    pool.insert(pool.end(), text, text + std::strlen(text) + 1);
  }
  apt->bytes = Pack(actions);
  constants->bytes = Pack(pool);
  return Repack(original, entries);
}

// "Apt Data:1:8" archives (team select) take no EA dictionary opcodes: values
// come only from Push (0x96), whose operands are records of the constant file
// that the loader hands out in stream order. A record is (kind, value): 3
// undefined, 4 register, 5 boolean, 6 zero, 7 integer, 8 the string record of
// that index.
struct Literal {
  uint32_t kind, value;
};
constexpr Literal Undef() { return {3, 0}; }
constexpr Literal Reg(uint32_t n) { return {4, n}; }
constexpr Literal Bool(bool b) { return {5, b}; }
constexpr Literal Int(uint32_t n) { return {n ? 7u : 6u, n}; }
constexpr Literal Str(uint32_t record) { return {8, record}; }

class PushAsm : public Asm {
public:
  using Asm::Asm;
  void Push(std::initializer_list<Literal> items) {
    (*this)({0x96});
    Align();
    sites_.push_back({size(), unsigned(literals_.size()), unsigned(items.size())});
    (*this)({0, 0, 0, 0, 0, 0, 0, 0});  // count, array: filled by Link
    literals_.insert(literals_.end(), items.begin(), items.end());
  }
  // Points each Push at consecutive records from `first`, its array words at
  // `arrays` (+4 per literal), and writes those arrays into `actions`.
  void Link(Bytes &code, Bytes &actions, uint32_t first, size_t arrays) const {
    for (const auto &[at, offset, count] : sites_) {
      nhl::branding::Store(code, at, count);  // the free Store, not Asm::Store
      nhl::branding::Store(code, at + 4, uint32_t(arrays + 4 * offset));
      for (unsigned i = 0; i < count; ++i)
        nhl::branding::Store(actions, arrays + 4 * (offset + i), first + offset + i);
    }
  }
  const std::vector<Literal> &literals() const { return literals_; }

private:
  struct Site {
    size_t at;
    unsigned offset, count;
  };
  std::vector<Site> sites_;
  std::vector<Literal> literals_;
};

#ifndef NHL_OFFLINE_ONLY
#include "online/client/profile/ranked_names.inc"
#endif

void Write(const std::filesystem::path &output, const Bytes &bytes);

#include "shared/frontend/texture_codec.inc"

#include "shared/frontend/title_assets.inc"

#include "shared/frontend/arena_branding.inc"

#ifndef NHL_OFFLINE_ONLY
#include "online/client/profile/player_card_assets.inc"
#endif

// The team logo template movie (teamlogos/t0.big, entry "2": 256x256 ARGB) with the
// RinkSide art `resource` centred in it as its picture.
Bytes LogoMovie(const Bytes &logo, unsigned resource) {
  const Art art(resource);
  auto entries = Parse(logo);
  auto entry = std::find_if(entries.begin(), entries.end(),
                            [](const Entry &e) { return e.name == "2" && !e.marker; });
  if (entry == entries.end())
    throw std::runtime_error("team logo template texture missing");
  auto texture = Unpack(entry->bytes);
  const auto layout = Describe(texture);
  Image img{layout.w, layout.h, Bytes(size_t(layout.w) * layout.h * 4)};
  unsigned w = layout.w, h = layout.h;
  if (w > h * art.aspect())
    w = std::max(1u, unsigned(h * art.aspect() + 0.5));
  else
    h = std::max(1u, unsigned(w / art.aspect() + 0.5));
  Over(img, art.Draw(w, h, false), (layout.w - w) / 2, (layout.h - h) / 2);
  Encode(texture, layout, img, 0, 0, layout.w, layout.h);
  EncodeMips(texture, layout, img, 0, 0, layout.w, layout.h);
  entry->bytes = std::move(texture);
  return Repack(logo, entries);
}

#ifndef NHL_OFFLINE_ONLY
// The rank badges the player card loads: fe/ion/artassets/ranks/<rank>.big, a
// team logo's art movie (256 x 256 ARGB) with the badge as its picture; the
// RinkSide emblem for players still in placement.
void WriteRankIcons(const std::filesystem::path &root, const std::filesystem::path &cache) {
#ifndef __APPLE__
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE)
    throw std::runtime_error("COM unavailable");
#endif
  const Bytes logo = Source(root, "fe/ion/artassets/teamlogos/t0.big");
  for (const auto &[resource, rank] : std::initializer_list<std::pair<unsigned, const char *>>{
           {10206, "rookie"}, {10207, "prospect"}, {10208, "starter"}, {10209, "all-star"},
           {10210, "hall of fame"}, {10203, "unranked"}})
    Write(cache / "fe/ion/artassets/ranks" / (std::string(rank) + ".big"), LogoMovie(logo, resource));
}

// The RinkSide mark alone (fe/ion/artassets/rinkside/mark.big, loadMovie
// "artAssets/rinkside/mark.swf"): the login welcome screen's logo.
void WriteMarkMovie(const std::filesystem::path &root, const std::filesystem::path &cache) {
#ifndef __APPLE__
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE)
    throw std::runtime_error("COM unavailable");
#endif
  Write(cache / "fe/ion/artassets/rinkside/mark.big",
        LogoMovie(Source(root, "fe/ion/artassets/teamlogos/t0.big"), 10211));
}
#endif

void Write(const std::filesystem::path &output, const Bytes &bytes) {
  if (g_inputs)
    g_inputs->push_back(output); // stamped too: a deleted or changed one is remade
  std::filesystem::create_directories(output.parent_path());
  auto temp = output;
#ifdef __APPLE__
  temp += "." + std::to_string(getpid()) + ".tmp";
#else
  temp += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
#endif
  std::ofstream file(temp, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  file.close();
#ifdef __APPLE__
  if (!file || std::rename(temp.c_str(), output.c_str()) != 0) {
#else
  if (!file || !MoveFileExW(temp.c_str(), output.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
#endif
    std::error_code ec;
    std::filesystem::remove(temp, ec);
    throw std::runtime_error("title overlay write failed");
  }
}

// Broadcast artwork also uses the AptFile and Script helpers.
#include "online/client/spectating/spectate_ui_assets.inc"
#include "shared/frontend/menu_speed_assets.inc"
#include "shared/frontend/native_menu_theme.inc"
#include "online/client/lobby/coop_versus_assets.inc"
#include "online/client/hut/hut_collection_assets.inc"
#include "online/client/hut/hut_lineup_assets.inc"
#include "shared/frontend/broadcast_art.inc"
#ifndef NHL_OFFLINE_ONLY
#include "shared/frontend/welcome_screen_assets.inc"

#include "shared/frontend/offline_threes.inc"
#include "shared/frontend/threes_art.inc"
#include "shared/frontend/threes_hud.inc"
#include "online/client/lobby/lobby_menu_assets.inc"
#endif


} // namespace

#ifndef NHL_OFFLINE_ONLY
// Build the replay title from the same condensed face as the Threes scores.
// Movie playback also runs on launches that reuse the on-disk menu cache.
std::vector<uint8_t> ThreesReplayTitle() {
  const auto bytes = Resource(10218);
  stbtt_fontinfo font{};
  if (!stbtt_InitFont(&font, bytes.data(), 0)) return {};
  Bytes title(768 * 192);
  int column = 0;
  for (char letter : std::string_view("THREES")) {
    int w, h;
    auto mask =
        stbtt_GetCodepointBitmap(&font, 0, stbtt_ScaleForPixelHeight(&font, 215), letter, &w, &h, nullptr, nullptr);
    if (!mask || w < 1 || h < 1) return {};
    for (int j = 0; j < 192; ++j)
      for (int i = 0; i < 120; ++i) title[j * 768 + column + i] = mask[(j * h / 192) * w + i * w / 120];
    stbtt_FreeBitmap(mask, nullptr);
    column += 128;
  }
  return title;
}

#include "online/client/spectating/spectate_state_assets.inc"
#endif

#if defined(__APPLE__) || defined(NHL_HAVE_VULKAN_BACKEND)
#include "offline/franchise/live_settings.inc"
#endif

bool NativeMenuThemeEnabled() { return native_menu::Enabled(); }

// Keep recently viewed logos in RAM. Prebuilding every team in every format
// would create hundreds of megabytes of extra files on every install.
std::shared_ptr<const Bytes> MenuLogo(std::string_view path, const std::filesystem::path &host) {
  if (!NativeMenuThemeEnabled() || nhl::mods::Provides(path)) return {};
  using Cached = std::pair<std::filesystem::path, std::shared_ptr<const Bytes>>;
  static std::list<Cached> recent;
  static std::mutex mutex;
  {
    std::lock_guard lock(mutex);
    for (auto it = recent.begin(); it != recent.end(); ++it) {
      if (it->first != host) continue;
      recent.splice(recent.begin(), recent, it);
      return recent.front().second;
    }
  }
  std::shared_ptr<const Bytes> logo;
  try {
    logo = std::make_shared<Bytes>(native_menu::LogoArt(Read(host)));
  } catch (const std::exception &e) {
    REXLOG_WARN("[native-menu] {} kept: {}", path, e.what());
  }
  std::lock_guard lock(mutex);
  recent.emplace_front(host, logo);
  if (recent.size() > 40) recent.pop_back();
  return logo;
}

namespace {
// What the generated files were made from and what was made: this exe (its code
// and art), the dev switches below, every game file read and every file written,
// by size and write time. A launch whose stamp matches the stored one reuses the
// files instead of redrawing them (~2 s).
std::string InputsStamp(const std::vector<std::filesystem::path> &inputs) {
  const auto line = [](const std::filesystem::path &p) {
    const auto u8 = p.u8string();
    std::string name(reinterpret_cast<const char *>(u8.data()), u8.size());
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec)
      return name + "\t-\n";
    const auto time = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
    return name + "\t" + std::to_string(size) + "\t" + std::to_string(int64_t(time)) + "\n";
  };
#ifdef __APPLE__
  uint32_t length = 0;
  _NSGetExecutablePath(nullptr, &length);
  std::vector<char> path(length);
  _NSGetExecutablePath(path.data(), &length);
  const std::filesystem::path exe(path.data());
#else
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
#endif
  const char *skip = std::getenv("NHL_BRANDING_SKIP");
  const char *spectate = std::getenv("NHL_SPECTATE_UI");
  const char *menu_speed = std::getenv("NHL_MENU_SPEED");
  const char *theme = std::getenv("NHL_NATIVE_MENU_THEME");
  std::string stamp = "skip\t" + std::string(skip ? skip : "") + "\tspectate_ui\t" +
                      std::string(spectate ? spectate : "") + "\tmenu_speed\t" +
                      std::string(menu_speed ? menu_speed : "") + "\tnative_menu\t" +
                      std::string(theme ? theme : "") + "\tmods\t" + nhl::mods::StampKey() +
                      "\n" + line(exe);
  for (const auto &p : inputs)
    stamp += line(p);
  return stamp;
}
// The input list of a stored stamp (its lines after the first two).
std::vector<std::filesystem::path> StampInputs(const std::string &stamp) {
  std::vector<std::filesystem::path> inputs;
  size_t at = 0;
  for (int skipped = 0; at < stamp.size(); ++skipped) {
    const size_t end = stamp.find('\n', at);
    if (end == std::string::npos)
      break;
    if (skipped >= 2) {
      const auto *name = reinterpret_cast<const char8_t *>(stamp.data() + at);
      inputs.emplace_back(std::u8string(name, stamp.find('\t', at) - at));
    }
    at = end + 1;
  }
  return inputs;
}
// Every generated file but the menu notification, which follows the last
// ranked game. True when all of them were made.
bool Generate(const std::filesystem::path &root, const std::filesystem::path &cache) {
  bool complete = true;
  try {
    const std::filesystem::path title =
        "fe/ion/game/screens/bootflow/03_pressstart.big";
    const std::filesystem::path secondary =
        "fe/ion/artassets/pressstart/pressstartlogo.big";
#ifndef __APPLE__
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE)
      throw std::runtime_error("COM unavailable");
#endif
    // PRESS START's title and logo: a mod's own are served as the mod made them.
    if (nhl::mods::Provides(RelText(title)))
      REXLOG_INFO("[branding] {} left to a mod", RelText(title));
    else
      Write(cache / title, WithTitle(Source(root, title), Art(NativeMenuThemeEnabled() ? kWhiteStacked : 10205)));
    if (nhl::mods::Provides(RelText(secondary)))
      REXLOG_INFO("[branding] {} left to a mod", RelText(secondary));
    else
      Write(cache / secondary, Replace(Source(root, secondary), Resource(10202), "2", 256));
    REXLOG_INFO("[branding] Rinkside title overlays ready");
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] title overlay unavailable: {}", e.what());
  }
  {
    const std::filesystem::path framework = "fe/ion/external/ion_sports07/fw/main.big";
    const std::filesystem::path intro = "fe/movies/ntsc/ealogo.vp6";
    try {
      // The script first: the replay wipe shows the EA SPORTS logo if played visibly.
      Write(cache / framework, WithInvisibleBootMovie(Source(root, framework)));
      Write(cache / intro, Source(root, "fe/movies/ntsc/replaywipe.vp6"));
      REXLOG_INFO("[branding] EA intro movie hidden (menus' music starts at launch)");
    } catch (const std::exception &e) {
      complete = false;
      std::error_code ec;
      std::filesystem::remove(cache / framework, ec);
      std::filesystem::remove(cache / intro, ec);
      REXLOG_WARN("[branding] EA intro movie kept: {}", e.what());
    }
  }
  try {
    const unsigned redrawn = RedrawMenuLogos(root, cache);
    complete = complete && redrawn == std::size(kSlots);
    REXLOG_INFO("[branding] {} of {} menu EA logos redrawn", redrawn, std::size(kSlots));
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] menu EA logos kept: {}", e.what());
  }
  if (!native_menu::Prepare(root, cache)) complete = false;
  if (!broadcast::Prepare(root, cache)) complete = false;
  // After the menu logos: the scorebugs' logos were redrawn into the generated copies.
#ifndef NHL_OFFLINE_ONLY
  PrepareSpectateAssets(root, cache);
  try {
    const auto path = "fe/ion/game/overlays/overlay_0.big";
    const auto out = cache / path;
    ThreesHudArt(root, cache);
    Write(out, WithThreesHud(std::filesystem::exists(out) ? Read(out) : Source(root, path)));
  } catch (const std::exception& e) {
    complete = false;
    REXLOG_WARN("[threes] scorebug unavailable: {}", e.what());
  }
#endif
  PrepareMenuSpeedAssets(root, cache);
#if defined(__APPLE__) || defined(NHL_HAVE_VULKAN_BACKEND)
  try {
    PrepareQuickSettings(root, cache);
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[live-start] Quick Settings not patched: {}", e.what());
  }
#endif
#ifndef NHL_OFFLINE_ONLY
  PrepareCoopVersusAssets(root, cache);
  PrepareHutGearAssets(root, cache);
  try {
    // MudLegacyDraftOrder.MAX_TEAMS_PER_PANEL sets both panels' row counts and the
    // right panel's rank offset. GetDraftTeamIDsByRound already returns all 32 owners.
    const std::filesystem::path order = "fe/ion/game/screens/mud/mudlegacydraftorder.big";
    Write(cache / order, WithScriptEdits(Source(root, order),
        {{{0xB9, 0x01, 0xA2, 0x3A, 0xB5, 15, 0x4F},
          {0xB9, 0x01, 0xA2, 0x3A, 0xB5, 16, 0x4F}}}));
    REXLOG_INFO("[branding] GM Connected draft order shows 16 picks per panel");
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] GM Connected draft order unchanged: {}", e.what());
  }
  try {
    // After the menu logos: the card's emblem was redrawn into the generated copy.
    const std::filesystem::path card =
        "fe/ion/game/custom/leaderboardsummarycard/leaderboardplayercard.big";
    WriteRankIcons(root, cache);
    Write(cache / card, WithRankCard(std::filesystem::exists(cache / card) ? Read(cache / card)
                                                                            : Source(root, card)));
    REXLOG_INFO("[branding] leaderboard player card shows record, rank and badge");
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] leaderboard player card unchanged: {}", e.what());
  }
  try {
    const std::filesystem::path card = "fe/ion/game/custom/playermodule/playermodulecomponent.big";
    Write(cache / card, WithOtpPlayerCard(std::filesystem::exists(cache / card) ? Read(cache / card)
                                                                                : Source(root, card)));
    REXLOG_INFO("[branding] online player card labels PTS and LVL");
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] online player card unchanged: {}", e.what());
  }
  {
    const std::filesystem::path report = "fe/ion/game/screens/online/proprogressreportscreen.big";
    try {
      Write(cache / report, WithoutSeasonProgress(Source(root, report)));
      REXLOG_INFO("[branding] EASHL progress report goes to the post-game menu (no season data pop-up)");
    } catch (const std::exception &e) {
      complete = false;
      std::error_code ec;
      std::filesystem::remove(cache / report, ec);
      REXLOG_WARN("[branding] EASHL progress report unchanged: {}", e.what());
    }
  }
  {
    const std::filesystem::path room = "fe/ion/external/ion_online/screens/online/lobby/room.big";
    try {
      Write(cache / room, WithSessionGrid(Source(root, room)));
      const auto create = room.parent_path() / "createroom.big";
      const std::filesystem::path list = "fe/ion/online/screens/rooms/roomlistscreen.big";
      Write(cache / create, WithLobbyForm(Source(root, create),true));
      Write(cache / list, WithLobbyForm(Source(root, list),false));
    } catch (const std::exception &e) {
      complete = false;
      std::error_code ec;
      std::filesystem::remove(cache / room, ec);
      REXLOG_WARN("[branding] room unchanged: {}", e.what());
    }
  }
  {
    for (bool popup : {true,false}) {
      const std::filesystem::path path = popup ? "fe/ion/external/ion_sports07/components/stdpopup.big" :
                                                "fe/ion/online/screens/matchmaking/createsessionscreen.big";
      try {
        Write(cache / path, WithPointerRows(Source(root,path),popup));
      } catch (const std::exception& e) {
        complete = false;
        REXLOG_WARN("[branding] pointer selection unavailable for {}: {}",path.string(),e.what());
      }
    }
    try {
      const std::filesystem::path path = "fe/ion/online/screens/matchmaking/matchmakingscreen.big";
      Write(cache / path, WithRosterRow(Source(root,path)));
    } catch (const std::exception& e) {
      complete = false;
      REXLOG_WARN("[branding] match settings left unchanged: {}",e.what());
    }
    const std::filesystem::path menu = "fe/ion/game/menus/mainmenuitems.big";
    try {
      const std::filesystem::path pick = "fe/ion/game/screens/playnow/01_selectteams08.big";
      ThreesArtwork(root,cache);
      Write(cache / pick, WithThreesPicker(Source(root, pick)));
      Write(cache / menu, WithDirectLobby(Source(root, menu)));
      REXLOG_INFO("[branding] direct Lobby action installed");
    } catch (const std::exception &e) {
      complete = false;
      REXLOG_WARN("[branding] main menu left unchanged: {}", e.what());
    }
    try {
      const std::filesystem::path save = "fe/ion/external/fesaveload/screens/saveload/save.big";
      Write(cache / save, WithRosterName(Source(root,save)));
    } catch (const std::exception &e) {
      complete = false;
      REXLOG_WARN("[branding] save list left unchanged: {}", e.what());
    }
  }
  {
    const std::filesystem::path welcome = "fe/ion/online/screens/login/welcomebackscreen.big";
    try {
      WriteMarkMovie(root, cache);
      Write(cache / welcome, WithWelcomeScreen(Source(root, welcome)));
      REXLOG_INFO("[branding] login welcome screen auto-continues");
    } catch (const std::exception &e) {
      complete = false;
      std::error_code ec;
      std::filesystem::remove(cache / welcome, ec);
      REXLOG_WARN("[branding] login welcome screen unchanged: {}", e.what());
    }
  }
#endif
  // Dev: NHL_BRANDING_SKIP=teamselect,autosave leaves those archives unpatched.
  const auto skipped = [](std::string_view name) {
    const char *skip = std::getenv("NHL_BRANDING_SKIP");
    return skip && std::string_view(skip).find(name) != std::string_view::npos;
  };
#ifndef NHL_OFFLINE_ONLY
  try {
    const std::filesystem::path team_select =
        "fe/ion/game/screens/online/gamesetup/versus/nhlteamselectscreen.big";
    if (skipped("teamselect")) {
      std::filesystem::remove(cache / team_select);
      REXLOG_INFO("[branding] ranked team-select display skipped (NHL_BRANDING_SKIP)");
    } else {
      Write(cache / team_select, WithRankedPlayerNames(Source(root, team_select)));
      REXLOG_INFO("[branding] ranked team-select display binding ready");
    }
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] ranked team-select display unavailable: {}", e.what());
  }
#endif
  try {
    const std::filesystem::path save_load =
        "fe/ion/external/fesaveload/main/saveloadmain.big";
    if (skipped("autosave")) {
      std::filesystem::remove(cache / save_load);
    } else {
      Write(cache / save_load, WithoutAutosaveNotice(Read(root / save_load)));
      REXLOG_INFO("[branding] autosave notice skipped");
    }
  } catch (const std::exception &e) {
    complete = false;
    REXLOG_WARN("[branding] autosave notice kept: {}", e.what());
  }
  return complete;
}
void WriteNotification(const std::filesystem::path &root, const std::filesystem::path &cache) {
  try {
    const std::filesystem::path notification =
        "fe/ion/game/components/nhl_proshopnotification.big";
    // A recent ranked game replaces the welcome: a promotion, or the rating change.
    // Only an answer already in: the loose tree records every file's size when it
    // mounts, right after this, so the file must not change later.
    std::string text = "Welcome to RinkSide!";
    if (g_ranked_message.valid() &&
        g_ranked_message.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      if (auto ranked = g_ranked_message.get()) text = *ranked;
    } else if (g_ranked_message.valid()) {
      REXLOG_INFO("[branding] last ranked game not fetched yet: the welcome is shown");
    }
    auto message = WithWelcomeMessage(Source(root, notification), text);
    if (native_menu::Enabled() && !nhl::mods::Provides(RelText(notification))) {
      try {
        message = native_menu::StyleNotification(message);
      } catch (const std::exception &e) {
        REXLOG_WARN("[native-menu] message center kept: {}", e.what());
      }
    }
    Write(cache / notification, message);
    REXLOG_INFO("[branding] menu notification: {}", text);
  } catch (const std::exception &e) {
    REXLOG_WARN("[branding] menu welcome message unavailable: {}", e.what());
  }
}

} // namespace
void StartWelcomeFetch() {
#ifndef NHL_OFFLINE_ONLY
  const char *name = std::getenv("NHL_PROFILE_NAME");
  if (!name || !*name)
    return;
  std::packaged_task<std::optional<std::string>()> task(
      [user = std::string(name)] { return nhl::name_tags::LastRankedMessage(user); });
  g_ranked_message = task.get_future();
  std::thread(std::move(task)).detach();
#endif
}
void PrepareAssets(const std::filesystem::path &root,
                   const std::filesystem::path &cache) {
  g_menu_root = root;
  auto stamp_path = cache;
  stamp_path += ".inputs";
  std::string stored;
  {
    std::ifstream f(stamp_path, std::ios::binary);
    stored.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  std::error_code ec;
  // A copy of the game already running on this install mounted these files with their
  // sizes, so they are left as they are. The mutex lives as long as the process (its
  // handle is never closed) and is owned while the files are made: a copy started
  // meanwhile waits for them.
#ifdef __APPLE__
  std::filesystem::create_directories(cache.parent_path(), ec);
  const int instance = open((cache.string() + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (instance < 0) {
    REXLOG_WARN("[branding] could not open cache lock");
    return;
  }
  // Keep a shared lock until exit so mounted files cannot change underneath the guest.
  const bool other_copy = flock(instance, LOCK_EX | LOCK_NB) != 0;
  if (other_copy) {
    if (flock(instance, LOCK_SH) != 0) {
      close(instance);
      return;
    }
#else
  const auto key = std::hash<std::wstring>{}(std::filesystem::absolute(cache, ec).wstring());
  const HANDLE instance =
      CreateMutexW(nullptr, TRUE, (L"Local\\RinkSide-generated-" + std::to_wstring(key)).c_str());
  const bool other_copy = instance && GetLastError() == ERROR_ALREADY_EXISTS;
  if (other_copy) {
    WaitForSingleObject(instance, 60000);
#endif
    REXLOG_INFO("[branding] another copy of the game is running: its generated files are used");
  } else if (!stored.empty() && std::filesystem::is_directory(cache, ec) &&
             InputsStamp(StampInputs(stored)) == stored) {
    REXLOG_INFO("[branding] generated files reused (inputs unchanged)");
    // Freshly generated files are already hot. On subsequent launches warm the
    // OS file cache without opening guest handles or firing menu navigation hooks.
    // Keep this speculative work bounded even for large replacement archives.
    if (NativeMenuThemeEnabled()) {
      try {
        static std::jthread warm([cache](std::stop_token stop) {
          try {
            std::array<char, 64 * 1024> block;
            size_t bytes = 0;
            for (auto rel : {"screens/bootflow/03_pressstart.big", "components/menu.big",
                             "background/nhlmainmenubackground.big", "components/nhlbackgroundmovieplayer.big",
                             "menus/mainmenuitems.big", "components/nhl_proshopnotification.big"}) {
              std::ifstream file(cache / "fe/ion/game" / rel, std::ios::binary);
              while (file && !stop.stop_requested() && bytes < 48 * 1024 * 1024) {
                file.read(block.data(), block.size());
                bytes += size_t(file.gcount());
              }
            }
            REXLOG_INFO("[branding] preloaded {} bytes of native menu assets", bytes);
          } catch (const std::exception &) {
            // The normal loader still resolves every file on demand.
          }
        });
      } catch (const std::system_error &e) {
        REXLOG_WARN("[branding] menu prefetch unavailable: {}", e.what());
      }
    }
  } else {
    std::filesystem::remove(stamp_path, ec);
    std::filesystem::remove_all(cache, ec);
    std::vector<std::filesystem::path> inputs;
    g_inputs = &inputs;
    const bool complete = Generate(root, cache);
    g_inputs = nullptr;
    std::sort(inputs.begin(), inputs.end());
    inputs.erase(std::unique(inputs.begin(), inputs.end()), inputs.end());
    // Stamped even when a patch failed: the failing archive was read, so it is in the
    // inputs and is tried again once it (or the exe) changes, not at every launch.
    if (!complete)
      REXLOG_INFO("[branding] some files left stock: retried when their inputs change");
    try {
      Write(stamp_path, [&] {
        const auto stamp = InputsStamp(inputs);
        return Bytes(stamp.begin(), stamp.end());
      }());
    } catch (const std::exception &e) {
      REXLOG_WARN("[branding] input stamp not saved: {}", e.what());
    }
  }
  if (!other_copy)
    WriteNotification(root, cache);
#ifdef __APPLE__
  if (!other_copy) flock(instance, LOCK_SH);
#else
  if (instance)
    ReleaseMutex(instance); // fails harmlessly when the wait above timed out
#endif
#ifndef NHL_OFFLINE_ONLY
  // The live menu state needs its in-memory template even on a cache hit.
  LoadSpectateStateBase(root);
#endif
  // Dev: NHL_BRANDING_DUMP=<dir> writes every arena file the game would serve
  // redrawn (see PatchArenaTextures) under <dir>, for inspection.
  if (const char *dump = std::getenv("NHL_BRANDING_DUMP"); dump && *dump) {
    unsigned files = 0, logos = 0;
    for (const char *dir : {"rendering/stadium", "rendering/jumbotron", "rendering/icesurface",
                            "rendering/puck", "rendering/banner"}) {
      std::error_code ec;
      for (const auto &entry : std::filesystem::directory_iterator(root / dir, ec)) {
        if (entry.path().extension() != ".rx2")
          continue;
        unsigned redrawn = 0;
        try {
          if (const auto data = PatchArenaTextures(Read(entry.path()), &redrawn)) {
            Write(std::filesystem::path(dump) / dir / entry.path().filename(), *data);
            ++files, logos += redrawn;
          }
        } catch (const std::exception &e) {
          REXLOG_WARN("[branding] dump of {} failed: {}", entry.path().string(), e.what());
        }
      }
    }
    REXLOG_INFO("[branding] dumped {} arena files ({} EA logos) to {}", files, logos, dump);
  }
}
std::shared_ptr<const std::vector<uint8_t>> PatchArenaTextures(const std::vector<uint8_t> &rx2,
                                                               unsigned *redrawn, bool plain_boards) {
  if (redrawn)
    *redrawn = 0;
  try {
    const auto rasters = Rx2Rasters(rx2);
    std::shared_ptr<std::vector<uint8_t>> out;
    for (const auto &layout : rasters) {
      if (!layout.size)
        continue;
      const uint64_t hash = Fnv1a(rx2.data() + layout.data, layout.size);
      Image img;
      unsigned x0 = layout.w, y0 = layout.h, x1 = 0, y1 = 0;
      std::vector<ArenaSlot> slots;
      for (const auto &entry : kArenaSlots)
        if (entry.hash == hash)
          slots.push_back(entry);
      if (std::find(std::begin(kBoardStrips), std::end(kBoardStrips), hash) !=
          std::end(kBoardStrips)) {
        auto &art = SharedArt();
        std::lock_guard<std::mutex> guard(art.draw);
        if (!out)
          out = std::make_shared<std::vector<uint8_t>>(rx2);
        img = Decode(*out, layout);
        if (plain_boards) {
          CleanBoardStrip(img);
          REXLOG_INFO("[arcade] plain boards");
        } else {
          PaintBoardStrip(img, art);
        }
        Encode(*out, layout, img, 0, 0, layout.w, layout.h);
        EncodeMips(*out, layout, img, 0, 0, layout.w, layout.h);
        if (redrawn)
          *redrawn += plain_boards ? 1u : unsigned(1 + std::size(kBoardLogoTiles) + std::size(kBoardPartnerTiles));
        continue;
      }
      if (std::find(std::begin(kBoardTrims), std::end(kBoardTrims), hash) !=
          std::end(kBoardTrims)) {
        if (!out)
          out = std::make_shared<std::vector<uint8_t>>(rx2);
        img = Decode(*out, layout);
        WarmBoardTrim(img);
        Encode(*out, layout, img, 0, 0, layout.w, layout.h);
        EncodeMips(*out, layout, img, 0, 0, layout.w, layout.h);
        if (redrawn)
          ++*redrawn;
        continue;
      }
      for (const auto &entry : slots) {
        auto &art = SharedArt();
        std::lock_guard<std::mutex> guard(art.draw);
        if (!out)
          out = std::make_shared<std::vector<uint8_t>>(rx2);
        if (img.rgba.empty())
          img = Decode(*out, layout);
        const auto r = Paint(img, entry.slot, *art.art[entry.slot.art]);
        Encode(*out, layout, img, r[0], r[1], r[2], r[3]);
        x0 = std::min(x0, r[0]), y0 = std::min(y0, r[1]);
        x1 = std::max(x1, r[2]), y1 = std::max(y1, r[3]);
        if (redrawn)
          ++*redrawn;
      }
      if (x1 > x0)
        EncodeMips(*out, layout, img, x0, y0, x1, y1);
    }
    return out;
  } catch (const std::exception &e) {
    REXLOG_WARN("[branding] arena textures kept: {}", e.what());
    if (redrawn)
      *redrawn = 0;
    return nullptr;
  }
}
#ifndef NHL_OFFLINE_ONLY
#include "shared/input/ps_button_art.inc"

namespace {
void WriteThreesButtons(const Bytes& logo, const std::filesystem::path& cache) {
  Write(cache / "rsoptions.big", LogoMovie(logo, kPsArtResource + kOptions));
  for (const auto& b : kPsButtons) {
    if (b.w != 22 || b.h != 22) continue;
    Write(cache / (std::string("rsps") + b.stem + ".big"), LogoMovie(logo, kPsArtResource + b.art));
    auto entries = Parse(logo);
    for (auto& entry : entries) {
      if (entry.marker || entry.name != "2") continue;
      auto texture = Unpack(entry.bytes);
      const auto layout = Describe(texture);
      auto img = XboxFace(*b.stem, layout.w);
      Encode(texture, layout, img, 0, 0, layout.w, layout.h);
      EncodeMips(texture, layout, img, 0, 0, layout.w, layout.h);
      entry.bytes = std::move(texture);
    }
    Write(cache / (std::string("rsxb") + b.stem + ".big"), Repack(logo, entries));
  }
}
} // namespace

#include "shared/frontend/menu_images.inc"

#ifndef NHL_OFFLINE_ONLY
std::shared_ptr<const Bytes> ThreesPortrait(std::string_view path, const std::filesystem::path &host) {
  const auto file = path.substr(path.find_last_of("/\\") + 1);
  if (!file.starts_with("rshead") || !file.ends_with(".big") || file.size() < 11) return {};
  unsigned slot;
  const auto end = file.data() + file.size() - 4;
  const auto parsed = std::from_chars(file.data() + 6, end, slot);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  const auto source = nhl::threes::PortraitSource(slot);
  if (source.empty()) return {};
  try {
    auto photo = LoadMenuImage(source, false);
    if (photo.rgba.empty()) photo = LoadMenuImage("artassets/playerheads/silhouettes/p60003.big", false);
    if (photo.rgba.empty()) return {};

    // The roster movies fade the jersey into the page. Use the solid part
    // of the shoulders, compensating for the fade but retaining edge alpha.
    Image cutout{photo.width, photo.height, std::move(photo.rgba)};
    for (unsigned y = cutout.h * 3 / 4; y < cutout.h; ++y) {
      unsigned peak = 0;
      for (unsigned x = 0; x < cutout.w; ++x) peak = std::max<unsigned>(peak, cutout.at(x, y)[3]);
      if (peak < 64) {
        cutout.h = y;
        break;
      }
      for (unsigned x = 0; x < cutout.w; ++x) {
        auto& a = cutout.at(x, y)[3];
        a = uint8_t(255 * a / peak);
      }
    }
    const auto original = Read(host);
    auto entries = Parse(original);
    for (auto& entry : entries) {
      if (entry.marker || entry.name != "2") continue;
      auto texture = Unpack(entry.bytes);
      const auto layout = Describe(texture);
      if (layout.w != 256 || layout.h != 256 || layout.format != kArgb) return {};
      auto frame = Decode(texture, layout);
      // Leave a small gap above the hair. The shoulders run all the way
      // to the inside of the rim, on both the active and reserve cards.
      const float scale = 227.f / cutout.h;
      for (unsigned y = 20; y < 247; ++y) {
        const auto sy = std::min(cutout.h - 1, unsigned((y - 19.5f) / scale));
        for (unsigned x = 9; x < 247; ++x) {
          const float dx = x - 127.5f, dy = y - 127.5f;
          if (dx * dx + dy * dy > 119 * 119) continue;
          const float sx = dx / scale + cutout.w * .5f;
          if (sx < 0 || sx >= cutout.w) continue;
          auto* src = cutout.at(unsigned(sx), sy);
          auto* dst = frame.at(x, y);
          for (int i = 0; i < 3; ++i) dst[i] = uint8_t(255 - (255 - src[i]) * src[3] / 255);
        }
      }
      Encode(texture, layout, frame, 0, 0, 256, 256);
      entry.bytes = std::move(texture);
      return std::make_shared<const Bytes>(Repack(original, entries));
    }
  } catch (const std::exception& e) {
    REXLOG_WARN("[threes] portrait {} unavailable: {}", source, e.what());
  }
  return {};
}
#endif

std::shared_ptr<const std::vector<uint8_t>> ControllerButton(const std::vector<uint8_t> &big,
                                                            std::string_view stem, bool sony) {
  const PsButton *button = nullptr;
  for (const auto &b : kPsButtons)
    if (stem.size() == std::strlen(b.stem) &&
        std::equal(stem.begin(), stem.end(), b.stem,
                   [](char x, char y) { return char(std::tolower(uint8_t(x))) == y; }))
      button = &b;
  if (!button)
    return nullptr;
  try {
    auto entries = Parse(Bytes(big.begin(), big.end()));
    if (button->w && native_menu::Enabled()) {
      const bool face = button->w == 22;
      const bool guide = button->w == 29;
      const unsigned size = (button->h - 2) * native_menu::kArtScale;
      Image art;
      if (sony) {
        auto &arts = PsArts();
        std::lock_guard<std::mutex> guard(arts.draw);
        const auto &picture = *arts.art[button->art];
        const unsigned available = (button->w - 2) * native_menu::kArtScale;
        const auto height = std::min(size, unsigned(std::lround(available / picture.aspect())));
        const auto width = std::min(available, unsigned(std::lround(size * picture.aspect())));
        art = picture.Draw(width, height, false);
      } else if (face) {
        art = XboxFace(button->stem[0], size);
      } else {
        return nullptr;
      }
      auto &tex = native_menu::Find(entries, "2");
      tex.bytes = native_menu::RedrawQuad(entries, "2", "3", 32, face ? 10.f : guide ? 14.f : 13.f,
                                          face ? 10.f : guide ? 15.f : 11.f, art, button->w, button->h);
      return std::make_shared<Bytes>(Repack(big, entries));
    }
    if (!sony) return nullptr;
    unsigned textures = 0;
    for (auto &entry : entries) {
      if (entry.marker || entry.bytes.size() < 2 || entry.bytes[0] != 0x10 || entry.bytes[1] != 0xFB)
        continue;
      Bytes texture = Unpack(entry.bytes);
      if (texture.size() < 4 || Word(texture, 0) != 0x58505232)
        continue;
      const Layout layout = Describe(texture);
      Image img = Decode(texture, layout);
      auto &arts = PsArts();
      {
        std::lock_guard<std::mutex> guard(arts.draw);
        const PsArt which = textures && button->second != kPsArtCount ? button->second : button->art;
        const Art &art = *arts.art[which];
        if (button->w) {
          // A new picture: everything else cleared, the picture inside the visible
          // rectangle less a texel all round, its proportions kept, centred.
          std::fill(img.rgba.begin(), img.rgba.end(), uint8_t(0));
          const unsigned bw = std::min(button->w, layout.w) - 2, bh = std::min(button->h, layout.h) - 2;
          unsigned dw = bw, dh = unsigned(std::lround(bw / art.aspect()));
          if (dh > bh)
            dh = bh, dw = unsigned(std::lround(bh * art.aspect()));
          Over(img, art.Draw(dw, dh, false), 1 + (bw - dw) / 2, 1 + (bh - dh) / 2);
        } else if (!Reletter(img, art)) {
          REXLOG_WARN("[ps-buttons] {}: no lettering found, kept", stem);
          return nullptr;
        }
      }
      // Lossless: re-encoding as DXT5 left block noise on the coloured glyphs' edges and
      // on the relettered shapes. An icon with mips keeps DXT5.
      if (layout.blocks() && !layout.mips) {
        StoreLossless(texture, layout, std::move(img));
      } else {
        Encode(texture, layout, img, 0, 0, layout.w, layout.h);
        EncodeMips(texture, layout, img, 0, 0, layout.w, layout.h);
      }
      entry.bytes = std::move(texture);  // stored as it is, as WithTitle does
      ++textures;
    }
    if (!textures)
      throw std::runtime_error("no texture");
    return std::make_shared<std::vector<uint8_t>>(Repack(Bytes(big.begin(), big.end()), entries));
  } catch (const std::exception &e) {
    REXLOG_WARN("[ps-buttons] {}: kept ({})", stem, e.what());
    return nullptr;
  }
}

#endif
ThreesLayer ThreesIceLayer(std::string_view filename) {
  const auto starts = [&](std::string_view prefix) {
    return filename.size() >= prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), filename.begin(),
                      [](char a, unsigned char b) { return a == std::tolower(b); });
  };
  if (starts("ice_lines_")) return ThreesLayer::Sheet;
  if (starts("centerlogo_")) return ThreesLayer::Center;
  if (starts("ice_cline_")) return ThreesLayer::Stripe;
  return ThreesLayer::None;
}

namespace {
// One colour ramp for the centre stripe on the sheet and over the badge.
std::array<uint8_t, 3> StripeColor(float t) {
  const float blend = std::clamp(6*t - 2.5f, 0.f, 1.f);
  return {uint8_t(40 + 215 * blend), uint8_t(220 - 115 * std::max(0.f, 2*t - 1)),
          uint8_t(245 - 215 * blend)};
}

// Filter the badge before block compression. A small separable tent
// suppresses ringing on the lettering without softening the rink or HUD.
void SmoothBadge(Image &image) {
  const size_t row = size_t(image.w) * 4;
  const auto filter = [&](size_t step) {
    const Bytes source = image.rgba;
    for (size_t y = 1; y + 1 < image.h; ++y) {
      for (size_t i = y * row + 4; i + 4 < (y + 1) * row; ++i)
        image.rgba[i] = uint8_t((source[i-step] + 2 * source[i] + source[i+step] + 2) / 4);
    }
  };
  filter(4);
  filter(row);
}
}  // namespace

std::shared_ptr<const std::vector<uint8_t>> ThreesIce(const std::vector<uint8_t> &rx2, ThreesLayer layer) {
  if (layer == ThreesLayer::None) return nullptr;
  try {
#ifndef __APPLE__
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) throw std::runtime_error("COM unavailable");
    struct Release { HRESULT hr; ~Release() { if (SUCCEEDED(hr)) CoUninitialize(); } } release{com};
#endif
    auto out = std::make_shared<Bytes>(rx2);
    for (const auto &layout : Rx2Rasters(rx2)) {
      if (!layout.size) continue;
      const unsigned w = layout.w, h = layout.h;
      Image img;
      if (layer == ThreesLayer::Center) {
        img = Art(10248).Draw(w, h, false);
        // This material blends transparent pixels with plain white. Fill
        // only the badge's uncovered area with the matching patch of ice.
        Image sheet = Art(10247).Draw(2048, 1024, false);
        const auto sample = [](unsigned i, unsigned size, unsigned pixels, float metres) {
          return unsigned((0.5f + ((i + 0.5f) / size - 0.5f) * arcade::kLogoSize / metres) * pixels);
        };
        for (unsigned y = 0; y < h; ++y) {
          const unsigned sy = sample(y, h, sheet.h, arcade::kWidth);
          for (unsigned x = 0; x < w; ++x) {
            auto *dst = img.at(x, y);
            const auto *ice = sheet.at(sample(x, w, sheet.w, arcade::kLength), sy);
            for (unsigned c = 0; c < 3; ++c) {
              // Lift dark ink for puck visibility.
              const float ink = std::max(float(dst[c]), 40 + dst[c] * 0.70f);
              dst[c] = uint8_t((ink * dst[3] + ice[c] * (255 - dst[3])) / 255);
            }
            dst[3] = 255;
          }
        }
        SmoothBadge(img);
      } else if (layer == ThreesLayer::Sheet) {
        // The outer stripe panels sample the portrait sheet directly.
        Image print = Art(10247).Draw(h, w, false);
        img = Image{w, h, Bytes(size_t(w) * h * 4)};
        for (unsigned y = 0; y < h; ++y) {
          for (unsigned x = 0; x < w; ++x) {
            auto *dst = img.at(x, y);
            std::memcpy(dst, print.at(y, x), 4);
            if (std::abs((y + 0.5f) / h - 0.5f) * arcade::kLength < 0.10f) {
              const auto color = StripeColor((x + 0.5f) / w);
              for (unsigned c = 0; c < 3; ++c) dst[c] = (dst[c] + 3 * color[c]) / 4;
            }
          }
        }
      } else {
        // Only the crossing over the badge supports the stripe overlay.
        img = Image{w, h, Bytes(size_t(w) * h * 4)};
        for (unsigned y = 0; y < h; ++y) {
          const auto color = StripeColor((y + 0.5f) / h);
          for (unsigned x = 0; x < w; ++x) {
            auto *dst = img.at(x, y);
            std::copy(color.begin(), color.end(), dst);
            dst[3] = std::abs((x + 0.5f) / w - 0.5f) < 0.22f ? 191 : 0;
          }
        }
      }
      Encode(*out, layout, img, 0, 0, w, h, ColorFit::Projected);
      EncodeMips(*out, layout, img, 0, 0, w, h, ColorFit::Projected);
      REXLOG_INFO("[arcade] Threes {} {}x{}", layer == ThreesLayer::Center ? "badge" :
                  layer == ThreesLayer::Sheet ? "ice" : "stripe", w, h);
    }
    return out;
  } catch (const std::exception &e) {
    REXLOG_WARN("[arcade] ice texture kept: {}", e.what());
    return nullptr;
  }
}

std::shared_ptr<const std::vector<uint8_t>> OntoOutdoorIce(const std::vector<uint8_t> &rx2) {
  // The ice white of the ice decals' see-through texels (ice_hotspot_*, centerlogo_*).
  constexpr uint8_t kIce[3] = {231, 233, 231};
  try {
    auto out = std::make_shared<std::vector<uint8_t>>(rx2);
    for (const auto &layout : Rx2Rasters(rx2)) {
      if (!layout.size)
        continue;
      Image img = Decode(*out, layout);
      for (size_t i = 0; i < img.rgba.size(); i += 4) {
        const unsigned a = img.rgba[i + 3];
        for (unsigned c = 0; c < 3; ++c)
          img.rgba[i + c] = uint8_t((img.rgba[i + c] * a + kIce[c] * (255 - a) + 127) / 255);
        img.rgba[i + 3] = 255;
      }
      Encode(*out, layout, img, 0, 0, layout.w, layout.h);
      EncodeMips(*out, layout, img, 0, 0, layout.w, layout.h);
    }
    return out;
  } catch (const std::exception &e) {
    REXLOG_WARN("[branding] outdoor ice decal kept: {}", e.what());
    return nullptr;
  }
}

std::shared_ptr<const std::vector<uint8_t>> GmcIceLogo(const std::vector<uint8_t> &rx2) {
  try {
    auto out = std::make_shared<std::vector<uint8_t>>(rx2);
    auto &arts = SharedArt();
    std::lock_guard<std::mutex> guard(arts.draw);
    const Art &art = *arts.art[kGmConnected];
    for (const auto &layout : Rx2Rasters(rx2)) {
      if (!layout.size)
        continue;
      Image img = Decode(*out, layout);
      std::fill(img.rgba.begin(), img.rgba.end(), uint8_t(0));
      // as wide as the playoffs logo it replaces (a margin of 1/16 a side), in proportion
      const unsigned w = layout.w - layout.w / 8, h = std::max(1u, unsigned(w / art.aspect() + 0.5));
      Over(img, art.Draw(w, std::min(h, layout.h), false), (layout.w - w) / 2, (layout.h - std::min(h, layout.h)) / 2);
      Encode(*out, layout, img, 0, 0, layout.w, layout.h);
      EncodeMips(*out, layout, img, 0, 0, layout.w, layout.h);
    }
    return out;
  } catch (const std::exception &e) {
    REXLOG_WARN("[branding] GM Connected ice logo not drawn: {}", e.what());
    return nullptr;
  }
}
std::shared_ptr<const std::vector<uint8_t>> IcePartnerLogo(const std::vector<uint8_t> &rx2, IcePartner partner) {
  try {
    auto out = std::make_shared<std::vector<uint8_t>>(rx2);
    auto &arts = SharedArt();
    std::lock_guard<std::mutex> guard(arts.draw);
    const Art &art = *arts.art[partner == IcePartner::kZamboni ? kZamboniIcon : kTitle];
    for (const auto &layout : Rx2Rasters(rx2)) {
      if (!layout.size)
        continue;
      Image img = Decode(*out, layout);
      std::fill(img.rgba.begin(), img.rgba.end(), uint8_t(0));
      // about the size of the sponsor logos these ads held (Honda's: 3/4 of the decal's width)
      const unsigned box_w = layout.w * 3 / 4, box_h = layout.h * 3 / 4;
      unsigned w = box_w, h = std::max(1u, unsigned(w / art.aspect() + 0.5));
      if (h > box_h)
        h = box_h, w = std::max(1u, unsigned(h * art.aspect() + 0.5));
      Over(img, art.Draw(w, h, false), (layout.w - w) / 2, (layout.h - h) / 2);
      Encode(*out, layout, img, 0, 0, layout.w, layout.h);
      EncodeMips(*out, layout, img, 0, 0, layout.w, layout.h);
    }
    return out;
  } catch (const std::exception &e) {
    REXLOG_WARN("[branding] centre-ice partner logo not drawn: {}", e.what());
    return nullptr;
  }
}
} // namespace nhl::branding

// Roster and portrait packs are independently installable. An uninstalled
// movie would otherwise leave a completely empty card in the Apt player.
bool nhl::threes::HasCardArt(const std::string& stem) {
  const std::string path = "fe/ion/artassets/" + stem + ".big";
  if (nhl::mods::Find(path)) return true;
  std::error_code ec;
#ifdef __APPLE__
  if (const auto* roster = std::getenv("RINKSIDE_ROSTER_ROOT"); roster && *roster &&
      std::filesystem::is_regular_file(std::filesystem::path(roster) / path, ec)) return true;
#endif
  const auto& root = nhl::branding::g_menu_root;
  return std::filesystem::is_regular_file(root.parent_path() / "_mods" / path, ec) ||
         std::filesystem::is_regular_file(root / path, ec);
}
