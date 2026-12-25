// The game writes a save in place through plain host writes, which Windows keeps in memory for a while.
// When the PC goes down (a blue or green screen, a power cut) the file can come back with its full size
// and zeros inside; the game then finds no profile and starts over: skill questions, favourite team,
// and the EASHL pro's attributes, which are in the profile, all gone (issue #529).
//
// - As the game closes a save (sub_830685D0, XamContentClose) the changed files are flushed to the disk,
//   and a worker keeps a copy in <user data>/last-good-saves/<xuid>/<save>.save and .header.
// - At boot a save that no longer holds its own checksum gets that copy back. The damaged file is kept
//   as <save>.damaged there. A missing save is put back only when it is the profile and the player has
//   no other intact one: the player can delete the rest in the game.
//
// Every save starts with a 0x2C header: 0x10 is the CRC-32 (zlib's) of [0x1C, end), big endian. A file
// that does not hold it is never copied over a good backup.

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <unistd.h>
#endif

#include <rex/hook.h>
#include <rex/logging.h>

#include "generated/default/nhllegacy_init.h"
#include "shared/profile/save_guard.h"

namespace fs = std::filesystem;

namespace {

constexpr const char* kTitle = "454109EC";
constexpr const char* kType = "00000001";
constexpr uintmax_t kMaxSave = 64u << 20;
constexpr size_t kProfileCopies = 3;  // besides the live profile's own
using Bytes = std::vector<uint8_t>;

std::string Utf8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return {reinterpret_cast<const char*>(s.data()), s.size()};
}

uint32_t Crc32(const uint8_t* data, size_t n) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

bool Intact(const Bytes& f) {
  if (f.size() <= 0x2C || !f[0]) return false;
  const uint32_t stored = uint32_t(f[0x10]) << 24 | uint32_t(f[0x11]) << 16 | uint32_t(f[0x12]) << 8 | f[0x13];
  return Crc32(&f[0x1C], f.size() - 0x1C) == stored;
}

std::optional<Bytes> Read(const fs::path& path) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || size > kMaxSave) return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  Bytes data(static_cast<size_t>(size));
  if (!in || !in.read(reinterpret_cast<char*>(data.data()), std::streamsize(size))) return std::nullopt;
  return data;
}

// Shares everything, so the game can open, rewrite or delete the file meanwhile.
bool Flush(const fs::path& path) {
#ifdef _WIN32
  const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  const bool ok = FlushFileBuffers(h) != 0;
  CloseHandle(h);
  return ok;
#elif defined(__APPLE__)
  const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  // Request a drive flush where supported, with a fallback for other volumes.
  const bool ok = ::fcntl(fd, F_FULLFSYNC) == 0 || ::fsync(fd) == 0;
  ::close(fd);
  return ok;
#else
  return true;
#endif
}

// Whole or not at all: a new file, on the disk before it takes the name.
bool Write(const fs::path& path, const Bytes& data) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  const fs::path temp = fs::path(path).concat(".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    out.close();
    if (!out) {
      fs::remove(temp, ec);
      return false;
    }
  }
  Flush(temp);
#ifdef _WIN32
  if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    fs::remove(temp, ec);
    return false;
  }
  return true;
#else
  fs::rename(temp, path, ec);
  return !ec;
#endif
}

struct Paths {
  fs::path root;
  fs::path Saves(const fs::path& xuid) const { return root / xuid / kTitle / kType; }
  fs::path Save(const fs::path& xuid, const fs::path& name) const { return Saves(xuid) / name / name; }
  fs::path Header(const fs::path& xuid, const fs::path& name) const {
    return root / xuid / kTitle / "Headers" / kType / fs::path(name).concat(".header");
  }
  fs::path Backups() const { return root / "last-good-saves"; }
  fs::path Backup(const fs::path& xuid, const fs::path& name, const char* extension) const {
    return Backups() / xuid / fs::path(name).concat(extension);
  }
};

std::vector<fs::path> Folders(const fs::path& parent) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (fs::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec))
    if (std::error_code type; it->is_directory(type)) out.push_back(it->path().filename());
  return out;
}

bool IsProfile(const fs::path& name) { return name.wstring().starts_with(L"PROFILE "); }

bool PutBack(const Paths& p, const fs::path& xuid, const fs::path& name, const char* why) {
  const auto good = Read(p.Backup(xuid, name, ".save"));
  if (!good || !Intact(*good)) return false;
  const auto save = p.Save(xuid, name);
  std::error_code ec;
  if (fs::exists(save, ec)) {
    fs::copy_file(save, p.Backup(xuid, name, ".damaged"), fs::copy_options::overwrite_existing, ec);
    if (ec) {
      REXLOG_WARN("[save-guard] {} is damaged and could not be kept aside ({}), left as it is", Utf8(name),
                  ec.message());
      return false;
    }
  }
  const auto header = Read(p.Backup(xuid, name, ".header"));
  if (!Write(save, *good) || (header && !Write(p.Header(xuid, name), *header))) {
    REXLOG_WARN("[save-guard] {} {} and its backup could not be put back", Utf8(name), why);
    return false;
  }
  REXLOG_WARN("[save-guard] {} {}: its last good copy is back ({} bytes)", Utf8(name), why, good->size());
  return true;
}

// The header is written after its save, so it can be the only one lost: gone, cut short or all zeros.
void PutBackHeader(const Paths& p, const fs::path& xuid, const fs::path& name) {
  const auto good = Read(p.Backup(xuid, name, ".header"));
  const auto live = Read(p.Header(xuid, name));
  if (!good || (live && live->size() == good->size() && std::ranges::any_of(*live, [](uint8_t b) { return b != 0; })))
    return;
  if (Write(p.Header(xuid, name), *good)) REXLOG_WARN("[save-guard] {}: its lost header is back", Utf8(name));
}

void Restore(const Paths& p) {
  for (const auto& xuid : Folders(p.Backups())) {
    fs::path newest;  // the profile to put back when none is left
    fs::file_time_type newest_time{};
    std::vector<fs::path> names;
    std::error_code ec;
    for (fs::directory_iterator it(p.Backups() / xuid, ec), end; !ec && it != end; it.increment(ec))
      if (it->path().extension() == ".save") names.push_back(it->path().stem());
    for (const auto& name : names) {
      std::error_code found;
      if (fs::exists(p.Save(xuid, name), found)) {
        const auto live = Read(p.Save(xuid, name));
        if (live && !Intact(*live)) PutBack(p, xuid, name, "was damaged");
        if (live && Intact(*live)) PutBackHeader(p, xuid, name);
      } else if (IsProfile(name)) {
        const auto time = fs::last_write_time(p.Backup(xuid, name, ".save"), found);
        if (newest.empty() || time > newest_time) newest = name, newest_time = time;
      }
    }
    if (newest.empty()) continue;
    bool have = false;
    for (const auto& name : Folders(p.Saves(xuid))) {
      if (!IsProfile(name)) continue;
      const auto live = Read(p.Save(xuid, name));
      have |= live && Intact(*live);
    }
    if (have) continue;
    // Each profile save gets a new name and the old one is deleted, so the damaged one may have no copy
    // of its own. It goes aside: the game would find it beside the good one and call it damaged.
    for (const auto& name : Folders(p.Saves(xuid))) {
      if (!IsProfile(name)) continue;
      std::error_code moved;
      fs::copy_file(p.Save(xuid, name), p.Backup(xuid, name, ".damaged"), fs::copy_options::overwrite_existing, moved);
      if (moved) continue;
      fs::remove_all(p.Saves(xuid) / name, moved);
      fs::remove(p.Header(xuid, name), moved);
      REXLOG_WARN("[save-guard] {} was damaged and has no copy: moved aside", Utf8(name));
    }
    PutBack(p, xuid, newest, "was missing");
  }
}

// Flushes and reads the saves that changed on the caller's thread, and backs them up on its own.
// The game deletes and rewrites a save's folder between closes, which fails while another thread has
// one of its files open (the game then says the profile is damaged), so only the thread that just
// closed a save, or the boot before the guest runs, opens them.
class Keeper {
 public:
  explicit Keeper(Paths paths) : paths_(std::move(paths)), worker_([this](std::stop_token stop) { Run(stop); }) {}

  void Collect() {
    std::vector<Copy> copies;
    {
      std::lock_guard lock(collect_);
      for (const auto& xuid : Folders(paths_.root))
        if (xuid.wstring().size() == 16) Collect(xuid, copies);
    }
    {
      std::lock_guard lock(mutex_);
      for (auto& copy : copies) queue_.push_back(std::move(copy));
    }
    wake_.notify_one();
  }

 private:
  struct Seen {
    fs::file_time_type time{};
    uintmax_t size = 0;
    bool operator==(const Seen&) const = default;
  };
  struct Copy {
    fs::path xuid, name;
    Bytes save;
    std::optional<Bytes> header;
    long long ms = 0;  // the flush and the read, on the game's thread
  };

  void Collect(const fs::path& xuid, std::vector<Copy>& out) {
    for (const auto& name : Folders(paths_.Saves(xuid))) {
      const auto save = paths_.Save(xuid, name);
      std::error_code ec;
      Seen now;
      now.time = fs::last_write_time(save, ec);
      if (!ec) now.size = fs::file_size(save, ec);
      if (ec || now.size > kMaxSave) continue;
      auto& seen = seen_[save];
      if (seen == now) continue;
      const auto start = std::chrono::steady_clock::now();
      Flush(save);
      Flush(paths_.Header(xuid, name));
      auto data = Read(save);
      if (!data) continue;
      seen = now;
      auto header = Read(paths_.Header(xuid, name));
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
      out.push_back({xuid, name, std::move(*data), std::move(header), ms.count()});
    }
  }

  void Run(std::stop_token stop) {
    while (true) {
      std::vector<Copy> work;
      {
        std::unique_lock lock(mutex_);
        if (!wake_.wait(lock, stop, [this] { return !queue_.empty(); })) return;
        work.swap(queue_);
      }
      for (const auto& copy : work) Keep(copy);
      for (const auto& xuid : Folders(paths_.Backups())) Forget(xuid);
    }
  }

  void Keep(const Copy& copy) {
    if (!Intact(copy.save)) return;  // still being written (its last close brings it again), or damaged
    const auto kept = Read(paths_.Backup(copy.xuid, copy.name, ".save"));
    if (kept && *kept == copy.save) return;
    if ((copy.header && !Write(paths_.Backup(copy.xuid, copy.name, ".header"), *copy.header)) ||
        !Write(paths_.Backup(copy.xuid, copy.name, ".save"), copy.save)) {
      REXLOG_WARN("[save-guard] {} could not be backed up", Utf8(copy.name));
      return;
    }
    REXLOG_INFO("[save-guard] {} is on the disk ({} ms) and backed up ({} bytes)", Utf8(copy.name), copy.ms,
                copy.save.size());
  }

  // The player deleted a save: its copy goes too. Of the profile, which the game saves under a new name
  // every time, the last kProfileCopies stay.
  void Forget(const fs::path& xuid) {
    std::vector<fs::path> gone;
    std::vector<std::pair<fs::file_time_type, fs::path>> profiles;
    std::error_code ec;
    for (fs::directory_iterator it(paths_.Backups() / xuid, ec), end; !ec && it != end; it.increment(ec)) {
      const auto name = it->path().stem();
      std::error_code found;
      if (it->path().extension() != ".save" || fs::exists(paths_.Saves(xuid) / name, found) || found) continue;
      if (IsProfile(name))
        profiles.emplace_back(fs::last_write_time(it->path(), found), name);
      else
        gone.push_back(name);
    }
    std::ranges::sort(profiles, std::greater{});
    for (size_t i = kProfileCopies; i < profiles.size(); ++i) gone.push_back(profiles[i].second);
    for (const auto& name : gone)
      for (const char* extension : {".save", ".header", ".damaged"})
        fs::remove(paths_.Backup(xuid, name, extension), ec);
  }

  Paths paths_;
  std::mutex collect_;
  std::map<fs::path, Seen> seen_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::vector<Copy> queue_;
  std::jthread worker_;
};

Keeper* g_keeper = nullptr;  // never destroyed: guest threads outlive static destructors

}  // namespace

void nhl::save_guard::Initialize(const fs::path& user_root) {
  if (g_keeper || user_root.empty()) return;
  const Paths paths{user_root};
  try {
    Restore(paths);
  } catch (const std::exception& e) {
    REXLOG_WARN("[save-guard] saves not checked: {}", e.what());
  }
  g_keeper = new Keeper(paths);
  g_keeper->Collect();
}

// The game's XamContentClose: a save it wrote is complete.
REX_HOOK_RAW(sub_830685D0) {
  __imp__sub_830685D0(ctx, base);
  if (g_keeper) g_keeper->Collect();
}
