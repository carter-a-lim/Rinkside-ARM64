// In-game voice chat (online/client/social/voice.h).
#include "online/client/social/voice.h"

#ifdef __APPLE__
#include "shared/app/macos/social.h"
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include <fmt/format.h>
#include <rex/logging.h>

#ifndef __APPLE__
#include "shared/renderer/core/nhl_input_gate.h"
#endif
#include "shared/renderer/core/nhl_settings.h"
#include "online/client/network/online.h"
#include "online/client/social/voice_device.h"

namespace nhl::voice {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kFrame = kRate / 50;  // 20 ms
constexpr int kBitrate = 24000;
constexpr size_t kMaxPayload = 400;
constexpr auto kJoinEvery = std::chrono::seconds(2);
constexpr auto kJoinAnswerFor = std::chrono::seconds(6);  // joined while the server last said so within this
constexpr auto kTalkingFor = std::chrono::milliseconds(300);
constexpr auto kReopenEvery = std::chrono::seconds(3);
constexpr int kStartFrames = 3;    // a talker starts playing with 60 ms buffered
constexpr int kMaxQueued = 10;     // more than 200 ms waiting: drop the oldest to catch up
constexpr int kMaxConcealed = 5;   // frames made up for lost ones before a talker is taken as stopped
constexpr int kHangoverFrames = 20;  // open mic stays on the air 400 ms after the voice drops
// Open mic sensitivity: the level (dBFS, 20 ms RMS) a voice must pass. High sensitivity = quieter voices pass.
constexpr float kThresholdDb[] = {-30.0f, -38.0f, -46.0f};

// Kinds on the game tunnel (online/matchserver Tunnel).
constexpr uint8_t kVoiceOut = 10, kVoiceIn = 11, kJoin = 12, kRoster = 13;

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(uint8_t(c)));
  return s;
}

// ---- settings ---------------------------------------------------------------------------

struct Settings {
  std::atomic<bool> enabled{true};
  std::atomic<int> mode{int(Mode::kOpenMic)};
  std::atomic<int> ptt_key{0x56};  // V
  std::atomic<int> sensitivity{1};
  std::atomic<int> volume{100};
  std::atomic<int> mic_volume{100};
  std::atomic<bool> mic_muted{false};
  std::mutex muted_mutex;
  std::vector<std::string> muted;  // lower-case names
};

Settings& S() {
  static Settings* s = [] {
    auto* s = new Settings;
#ifdef __APPLE__
    s->enabled = nhl::LoadBool("voice", false);
#else
    s->enabled = nhl::LoadBool("voice", true);
#endif
    s->mode = nhl::LoadInt("voice_mode", int(Mode::kOpenMic), 0, 1);
    s->ptt_key = nhl::LoadInt("voice_ptt_key", 0x56, 1, 254);
    s->sensitivity = nhl::LoadInt("voice_sensitivity", 1, 0, 2);
    s->volume = nhl::LoadInt("voice_volume", 100, 0, 200);
    s->mic_volume = nhl::LoadInt("voice_mic_volume", 100, 0, 200);
    s->mic_muted = nhl::LoadBool("voice_mic_muted", false);  // F7 survives a restart
    const std::string muted = nhl::LoadString("voice_muted", "");
    for (size_t at = 0; at < muted.size();) {
      size_t comma = muted.find(',', at);
      if (comma == std::string::npos) comma = muted.size();
      if (comma > at) s->muted.push_back(Lower(muted.substr(at, comma - at)));
      at = comma + 1;
    }
    // Testing: NHL_VOICE_MIC_MUTED=1 (or this copy's profile name) starts with the mic muted
    // (not saved: only F7 / the F1 toggle write voice_mic_muted).
    if (const char* v = std::getenv("NHL_VOICE_MIC_MUTED"); v && *v) {
      const char* profile = std::getenv("NHL_PROFILE_NAME");
      if (std::strcmp(v, "1") == 0 || (profile && Lower(v) == Lower(profile))) s->mic_muted = true;
    }
    if (s->mic_muted) REXLOG_INFO("[voice] microphone starts muted (F7 to unmute)");
    return s;
  }();
  return *s;
}

bool IsMutedName(const std::string& name) {
  Settings& s = S();
  std::lock_guard lock(s.muted_mutex);
  return std::find(s.muted.begin(), s.muted.end(), Lower(name)) != s.muted.end();
}

// ---- env (testing) ------------------------------------------------------------------------

bool EnvOff() {
  const char* v = std::getenv("NHL_VOICE");
  return v && std::strcmp(v, "0") == 0;
}
float ToneHz() {
  const char* v = std::getenv("NHL_VOICE_TONE");
  return v && *v ? float(std::atof(v)) : 0.0f;
}
bool Loopback() {
  const char* v = std::getenv("NHL_VOICE_LOOPBACK");
  return v && std::strcmp(v, "1") == 0;
}
bool StatsOn() {
  const char* v = std::getenv("NHL_VOICE_STATS");
  return v && std::strcmp(v, "1") == 0;
}

// A .wav of what is played (NHL_VOICE_DUMP): 16-bit mono 48 kHz, header fixed up on each write.
class WavDump {
 public:
  explicit WavDump(const char* path) : f_(std::fopen(path, "wb")) {
    if (f_) WriteHeader();
  }
  ~WavDump() {
    if (f_) std::fclose(f_);
  }
  void Write(const float* s, size_t n) {
    if (!f_) return;
    std::vector<int16_t> pcm(n);
    for (size_t i = 0; i < n; ++i) pcm[i] = int16_t(std::lround(std::clamp(s[i], -1.0f, 1.0f) * 32767.0f));
    std::fwrite(pcm.data(), 2, n, f_);
    bytes_ += uint32_t(n * 2);
    if ((bytes_ & 0xFFFF) < n * 2) {  // every ~0.7 s
      WriteHeader();
      std::fseek(f_, 0, SEEK_END);
      std::fflush(f_);
    }
  }

 private:
  void WriteHeader() {
    std::fseek(f_, 0, SEEK_SET);
    auto u32 = [this](uint32_t v) { std::fwrite(&v, 4, 1, f_); };
    auto u16 = [this](uint16_t v) { std::fwrite(&v, 2, 1, f_); };
    std::fwrite("RIFF", 1, 4, f_);
    u32(36 + bytes_);
    std::fwrite("WAVEfmt ", 1, 8, f_);
    u32(16);
    u16(1);
    u16(1);
    u32(kRate);
    u32(kRate * 2);
    u16(2);
    u16(16);
    std::fwrite("data", 1, 4, f_);
    u32(bytes_);
  }
  std::FILE* f_;
  uint32_t bytes_ = 0;
};

// ---- receive side -------------------------------------------------------------------------

struct Packet {
  std::vector<uint8_t> data;
  uint8_t flags = 0;
  Clock::time_point at;
};

// One player heard: a jitter buffer and a decoder.
struct Talker {
  std::string name;
  uint64_t xuid = 0;
  OpusDecoder* decoder = nullptr;
  // By sequence number unwrapped to 64 bits (relative to the newest one seen), so the
  // ordering stays valid across the 16-bit wrap.
  std::map<int64_t, Packet> queue;
  int64_t newest = -1;
  bool playing = false;
  int64_t next = 0;
  int concealed = 0;
  std::vector<float> out;  // decoded, not yet mixed
  Clock::time_point heard{};

  Talker() {
    int err = 0;
    decoder = opus_decoder_create(kRate, 1, &err);
  }
  ~Talker() {
    if (decoder) opus_decoder_destroy(decoder);
  }
  Talker(const Talker&) = delete;
  Talker& operator=(const Talker&) = delete;

  void Add(uint16_t seq16, Packet p) {
    const int64_t seq = newest < 0 ? int64_t(seq16) + 65536 : newest + int16_t(uint16_t(seq16 - uint16_t(newest)));
    newest = std::max(newest, seq);
    if (playing && seq < next) return;  // too late
    if (queue.size() >= 64) return;
    queue.emplace(seq, std::move(p));
  }

  // Decodes one 20 ms frame into `out`, or nothing when not playing.
  void Step() {
    if (!playing) {
      if (queue.empty()) return;
      const auto waited = Clock::now() - queue.begin()->second.at;
      if (int(queue.size()) < kStartFrames && waited < std::chrono::milliseconds(100)) return;
      playing = true;
      next = queue.begin()->first;
      concealed = 0;
    }
    while (int(queue.size()) > kMaxQueued) {  // fell behind (a burst after a stall): catch up
      queue.erase(queue.begin());
      next = queue.begin()->first;
    }
    float pcm[kFrame];
    int n = 0;
    auto it = queue.find(next);
    bool ended = false;
    if (it != queue.end()) {
      n = opus_decode_float(decoder, it->second.data.data(), int(it->second.data.size()), pcm, kFrame, 0);
      ended = (it->second.flags & 1) != 0;
      queue.erase(it);
      concealed = 0;
    } else if (auto after = queue.find(next + 1); after != queue.end()) {
      // The next one is here: its forward error correction carries this one.
      n = opus_decode_float(decoder, after->second.data.data(), int(after->second.data.size()), pcm, kFrame, 1);
      ++concealed;
    } else if (concealed < kMaxConcealed) {
      n = opus_decode_float(decoder, nullptr, 0, pcm, kFrame, 0);  // made up from what came before
      ++concealed;
    } else {
      Stop();
      return;
    }
    ++next;
    if (n > 0) out.insert(out.end(), pcm, pcm + n);
    if (ended && queue.empty()) Stop();
  }

  void Stop() {
    playing = false;
    concealed = 0;
    opus_decoder_ctl(decoder, OPUS_RESET_STATE);
  }
};

// ---- the engine ---------------------------------------------------------------------------

struct Stats {
  std::atomic<uint32_t> sent{0}, received{0}, lost{0};
};

class Engine {
 public:
  Engine() {
    if (const char* dump = std::getenv("NHL_VOICE_DUMP"); dump && *dump) dump_ = std::make_unique<WavDump>(dump);
    std::thread([this] { Service(); }).detach();
  }

  void SetGame(uint64_t id) {
    if (game_.exchange(id, std::memory_order_relaxed) != id) side_.store(-1);  // a new game: side unknown
  }
  void SetSide(int side) { side_.store(side == 0 || side == 1 ? side : -1); }
  std::vector<std::string> InputDevices() {
    devices_wanted_.store(true);
    std::lock_guard lock(mutex_);
    return devices_;
  }
  void ReopenCapture() { reopen_capture_.store(true); }

  void OnTunnelPacket(const char* p, int n) {
    const uint8_t kind = uint8_t(p[4]);
    if (kind == kRoster && n >= 18) OnRoster(p, n);
    else if (kind == kVoiceIn && n >= 45) {
      uint64_t game, xuid;
      std::memcpy(&game, p + 8, 8);
      std::memcpy(&xuid, p + 16, 8);
      const std::string name(p + 24, strnlen(p + 24, 16));
      uint16_t seq;
      std::memcpy(&seq, p + 40, 2);
      const uint8_t flags = uint8_t(p[42]);
      if (game != voice_game_.load() || !joined_.load()) return;
      Receive(xuid, name, seq, flags, reinterpret_cast<const uint8_t*>(p + 44), size_t(n - 44));
    }
  }

  Status GetStatus() {
    Status s;
    s.enabled = S().enabled.load() && !EnvOff();
    s.active = active_.load();
    s.in_match = in_match_.load();
    s.side = side_.load();
    s.team_only = TeamOnly();
    s.mic_muted = S().mic_muted.load();
    s.transmitting = on_air_.load();
    s.level = level_.load();
    std::lock_guard lock(mutex_);
    s.mic_ok = capture_ != nullptr;
    s.problem = problem_;
    const auto now = Clock::now();
    for (const auto& m : roster_) {
      Member member = m;
      member.muted = IsMutedName(m.name);
      auto it = talkers_.find(m.xuid);
      member.talking = !member.muted && it != talkers_.end() && now - it->second->heard < kTalkingFor;
      s.members.push_back(std::move(member));
    }
    // Loopback / players heard but not (yet) in the roster.
    for (const auto& [xuid, t] : talkers_)
      if (std::none_of(roster_.begin(), roster_.end(), [&](const Member& m) { return m.xuid == xuid; }))
        s.members.push_back({t->name, xuid, now - t->heard < kTalkingFor && !IsMutedName(t->name), IsMutedName(t->name)});
    return s;
  }

  void Forget(const std::string& name) {
    std::lock_guard lock(mutex_);
    for (auto& [xuid, t] : talkers_)
      if (Lower(t->name) == Lower(name)) {
        t->queue.clear();
        t->out.clear();
        t->Stop();
      }
  }

 private:
  // ---- service thread: joins the game's voice, opens and closes the devices -------------
  void Service() {
#ifndef __APPLE__
    SetThreadDescription(GetCurrentThread(), L"Voice");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // for listing the microphones
#endif
    Clock::time_point last_devices{};
    Clock::time_point last_join{}, last_open{}, last_stats = Clock::now();
    uint64_t joined_game = 0;
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      const auto now = Clock::now();
      const bool loopback = Loopback();
      // Loopback works offline too: any game, or a stand-in.
      const uint64_t game = game_.load() ? game_.load() : loopback ? 1 : 0;
      const bool tunnel = !loopback && nhl::online::VoiceTunnel();
      // In a match the game joins whether voice is on or not: the Match page lists its players.
      const bool want = !EnvOff() && game != 0 && (tunnel || loopback)
                        && (!TeamOnly() || side_.load() >= 0);
      // Joined: the server took us within the last few seconds (loopback: always).
      bool joined = loopback ? want : want && joined_game == game && now - joined_at_.load() < kJoinAnswerFor;
      if (!want && joined_game && tunnel) {
        SendJoin(joined_game, true);
        joined_game = 0;
      }
      if (want && !loopback && now - last_join >= kJoinEvery) {
        if (joined_game != game) {
          if (joined_game) SendJoin(joined_game, true);  // straight from one game to another
          ResetSession();
          joined_game = game;
          asked_at_ = now;
        }
        SendJoin(game, false);
        last_join = now;
      }
      if (!want) joined_game = 0;
      joined_.store(joined);
      {
        std::lock_guard lock(mutex_);
        if (want && !joined && !loopback && problem_.empty() && now - asked_at_ > kJoinAnswerFor)
          problem_ = "The server doesn't answer voice chat";
      }
      in_match_.store(joined);
      static bool sent_voice_on = VoiceOn();
      if (VoiceOn() != sent_voice_on) {  // switched on or off: tell the server at once
        sent_voice_on = VoiceOn();
        last_join = {};
      }
      const bool open = joined && VoiceOn();
      if (open != active_.load()) {
        active_.store(open);
        REXLOG_INFO("[voice] {}", open ? "on: joined the game's voice chat" : "off");
        if (!open) CloseDevices();
      }
      // The microphones, while the F1 menu asks for them (InputDevices).
      if (devices_wanted_.exchange(false) && now - last_devices > std::chrono::seconds(3)) {
        auto names = ListCaptureDevices();
        std::lock_guard lock(mutex_);
        devices_ = std::move(names);
        last_devices = now;
      }
      // Another microphone picked: close this one; the check below opens the new one.
      if (reopen_capture_.exchange(false)) {
        std::unique_ptr<Device> old;
        {
          std::lock_guard lock(mutex_);
          old = std::move(capture_);
        }
        old.reset();
        last_open = {};
      }
      if (open) {
        bool need = false;
        {
          std::lock_guard lock(mutex_);
          need = !capture_ || capture_->Failed() || !playback_ || playback_->Failed();
        }
        if (need && now - last_open >= kReopenEvery) {
          OpenDevices();
          last_open = now;
        }
      }
      if (StatsOn() && now - last_stats > std::chrono::seconds(10)) {
        REXLOG_INFO("[voice] stats: sent {} received {} concealed {}", stats_.sent.load(), stats_.received.load(),
                    stats_.lost.load());
        last_stats = now;
      }
    }
  }

  // JOIN: the game, leaving, and the side voice is limited to (255: everyone; EASHL is team only).
  void SendJoin(uint64_t game, bool leave) {
    uint8_t body[10];
    std::memcpy(body, &game, 8);
    // Flags: 1 leaving, 2 voice off (in the match for the players list only), 4 voice with
    // teammates only (EASHL). The side is sent whenever it is known (the Match page groups by it).
    body[8] = uint8_t((leave ? 1 : 0) | (VoiceOn() ? 0 : 2) | (TeamOnly() ? 4 : 0));
    body[9] = side_.load() >= 0 ? uint8_t(side_.load()) : 255;
    nhl::online::VoiceSend(kJoin, body, sizeof(body));
  }

  void ResetSession() {
    std::lock_guard lock(mutex_);
    roster_.clear();
    talkers_.clear();
    problem_.clear();
    joined_at_.store({});
    voice_game_.store(0);
  }

  void OnRoster(const char* p, int n) {
    uint64_t game;
    std::memcpy(&game, p + 8, 8);
    if (!game_.load()) return;  // left meanwhile
    const uint8_t status = uint8_t(p[16]);
    std::lock_guard lock(mutex_);
    if (status == 0) {
      if (game != voice_game_.exchange(game) && game != game_.load())
        REXLOG_INFO("[voice] the server put us in game {} (the game listed {} first)", game, game_.load());
      joined_at_.store(Clock::now());
      problem_.clear();
      std::vector<Member> roster;
      const int count = uint8_t(p[17]);
      for (int i = 0; i < count && 18 + (i + 1) * 26 <= n; ++i) {
        const char* e = p + 18 + i * 26;
        Member m;
        std::memcpy(&m.xuid, e, 8);
        m.name.assign(e + 8, strnlen(e + 8, 16));
        m.side = uint8_t(e[24]) < 2 ? int(uint8_t(e[24])) : -1;
        m.voice = e[25] != 0;
        roster.push_back(std::move(m));
      }
      // Who is in the match, by side (counts only), each time it changes.
      int same = 0, other = 0, unknown = 0, voice = 0;
      const int mine = side_.load();
      for (const auto& m : roster) {
        if (mine < 0 || m.side < 0) ++unknown;
        else (m.side == mine ? same : other)++;
        voice += m.voice;
      }
      const std::string summary = fmt::format("{} teammates, {} on the other team, {} side unknown, {} with voice on",
                                              same, other, unknown, voice);
      if (summary != roster_summary_) {
        REXLOG_INFO("[voice] match players: {}", summary);
        roster_summary_ = summary;
      }
      roster_ = std::move(roster);
    } else if (status == 1) {
      problem_ = "Start the game from the RinkSide launcher to use voice chat";
    } else if (status == 2) {
      problem_ = "Connecting...";
    } else if (status == 4) {
      problem_ = "Voice chat turns on when the match starts";
      joined_at_.store({});  // out at once (a game back in its lobby)
      roster_.clear();
    }
  }

  // ---- devices ---------------------------------------------------------------------------
  void OpenDevices() {
    std::string capture_error, playback_error;
    std::unique_ptr<Device> capture, playback, dead_capture, dead_playback;
    bool need_capture = false, need_playback = false;
    {
      // A working device stays in its member: incoming voice keeps playing while a missing
      // microphone is retried every few seconds.
      std::lock_guard lock(mutex_);
      if (capture_ && capture_->Failed()) dead_capture = std::move(capture_);
      if (playback_ && playback_->Failed()) dead_playback = std::move(playback_);
      need_capture = !capture_;
      need_playback = !playback_;
    }
    // Their threads are joined here, outside the lock (their callbacks take it).
    dead_capture.reset();
    dead_playback.reset();
    if (need_capture) {
      ResetEncoder();
      if (ToneHz() > 0) capture = OpenToneSource();
      else capture = OpenCapture(nhl::voice::InputDevice(),
                                 [this](const float* s, size_t n) { OnCaptured(s, n); }, &capture_error);
    }
    if (need_playback) playback = OpenPlayback([this](float* s, size_t n) { Mix(s, n); }, &playback_error);
    std::lock_guard lock(mutex_);
    if (need_capture) capture_ = std::move(capture);
    if (need_playback) playback_ = std::move(playback);
    if (!capture_error.empty()) problem_ = capture_error;
    else if (!playback_error.empty()) problem_ = playback_error;
    else if (problem_.find("micro") != std::string::npos || problem_.find("output") != std::string::npos) problem_.clear();
  }

  void CloseDevices() {
    std::unique_ptr<Device> capture, playback;
    {
      std::lock_guard lock(mutex_);
      capture = std::move(capture_);
      playback = std::move(playback_);
      talkers_.clear();
    }
    capture.reset();  // joins its thread: outside the lock (the callbacks take it)
    playback.reset();
    on_air_.store(false);
    level_.store(0.0f);
  }

  // NHL_VOICE_TONE: a sine wave instead of the microphone, on its own thread.
  class ToneSource : public Device {
   public:
    ToneSource(float hz, std::function<void(const float*, size_t)> sink) : hz_(hz), sink_(std::move(sink)) {
      thread_ = std::thread([this] {
        std::vector<float> block(kRate / 100);
        double phase = 0.0;
        auto next = Clock::now();
        while (!stop_.load()) {
          for (float& s : block) {
            s = float(0.25 * std::sin(phase));
            phase += 2.0 * 3.14159265358979 * hz_ / kRate;
          }
          sink_(block.data(), block.size());
          next += std::chrono::milliseconds(10);
          std::this_thread::sleep_until(next);
        }
      });
    }
    ~ToneSource() override {
      stop_.store(true);
      thread_.join();
    }
    bool Failed() const override { return false; }

   private:
    float hz_;
    std::function<void(const float*, size_t)> sink_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
  };

  std::unique_ptr<Device> OpenToneSource() {
    return std::make_unique<ToneSource>(ToneHz(), [this](const float* s, size_t n) { OnCaptured(s, n); });
  }

  // ---- send side (capture thread) --------------------------------------------------------
  void ResetEncoder() {
    if (encoder_) opus_encoder_destroy(encoder_);
    int err = 0;
    encoder_ = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
    if (encoder_) {
      opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(kBitrate));
      opus_encoder_ctl(encoder_, OPUS_SET_INBAND_FEC(1));
      opus_encoder_ctl(encoder_, OPUS_SET_PACKET_LOSS_PERC(10));
      opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
      opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(5));
    }
    frame_.clear();
    hangover_ = 0;
  }

  static bool PushToTalkHeld() {
    // Only while the game window has the keyboard, and not while typing in the chat box.
#ifdef __APPLE__
    return nhl::social::PushToTalkHeld();
#else
    const HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId() || nhl::g_chat_typing.load(std::memory_order_relaxed)) return false;
    return (GetAsyncKeyState(S().ptt_key.load()) & 0x8000) != 0;
#endif
  }

  void OnCaptured(const float* s, size_t n) {
    const float gain = float(S().mic_volume.load()) / 100.0f;
    for (size_t i = 0; i < n; ++i) {
      frame_.push_back(s[i] * gain);
      if (frame_.size() == kFrame) {
        SendFrame();
        frame_.clear();
      }
    }
  }

  void SendFrame() {
    double sum = 0.0;
    for (float v : frame_) sum += double(v) * v;
    const float rms = float(std::sqrt(sum / kFrame));
    const float db = 20.0f * std::log10(std::max(rms, 1e-6f));
    level_.store(std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f));
    bool air = false;
    if (S().mic_muted.load()) air = false;
    else if (ToneHz() > 0) air = true;
    else if (Mode(S().mode.load()) == Mode::kPushToTalk) air = PushToTalkHeld();
    else {
      if (db > kThresholdDb[std::clamp(S().sensitivity.load(), 0, 2)]) hangover_ = kHangoverFrames;
      air = hangover_ > 0;
      if (hangover_ > 0) --hangover_;
    }
    const bool was = on_air_.exchange(air);
    if (!air && !was) return;
    if (!encoder_) return;
    uint8_t packet[16 + kMaxPayload];
    const int bytes = opus_encode_float(encoder_, frame_.data(), kFrame, packet + 12, int(kMaxPayload));
    if (bytes <= 0) return;
    const uint64_t game = voice_game_.load();
    const uint16_t seq = seq_++;
    std::memcpy(packet, &game, 8);
    std::memcpy(packet + 8, &seq, 2);
    packet[10] = air ? 0 : 1;  // the last frame of a spurt
    packet[11] = 0;
    stats_.sent.fetch_add(1, std::memory_order_relaxed);
    if (Loopback()) {
      Receive(1, "Echo", seq, packet[10], packet + 12, size_t(bytes));
      return;
    }
    nhl::online::VoiceSend(kVoiceOut, packet, size_t(12 + bytes));
  }

  // ---- receive and mix -------------------------------------------------------------------
  void Receive(uint64_t xuid, const std::string& name, uint16_t seq, uint8_t flags, const uint8_t* data,
               size_t size) {
    if (size == 0 || size > kMaxPayload || IsMutedName(name)) return;
    stats_.received.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    if (!playback_) return;  // not listening (devices closed)
    auto& talker = talkers_[xuid];
    if (!talker) {
      talker = std::make_unique<Talker>();
      talker->xuid = xuid;
    }
    talker->name = name;
    talker->heard = Clock::now();
    talker->Add(seq, Packet{std::vector<uint8_t>(data, data + size), flags, talker->heard});
  }

  void Mix(float* out, size_t n) {
    std::fill(out, out + n, 0.0f);
    const float volume = float(S().volume.load()) / 100.0f;
    {
      std::lock_guard lock(mutex_);
      for (auto& [xuid, t] : talkers_) {
        if (!t->decoder) continue;
        while (t->out.size() < n) {
          const size_t before = t->out.size();
          const int concealed = t->concealed;
          t->Step();
          if (t->concealed > concealed) stats_.lost.fetch_add(1, std::memory_order_relaxed);
          if (t->out.size() == before) break;  // nothing to play
        }
        const size_t take = std::min(n, t->out.size());
        for (size_t i = 0; i < take; ++i) out[i] += t->out[i] * volume;
        t->out.erase(t->out.begin(), t->out.begin() + take);
      }
    }
    for (size_t i = 0; i < n; ++i) out[i] = std::tanh(out[i]);  // several talkers at once never clip hard
    if (dump_) dump_->Write(out, n);
    static const bool silent = [] {
      const char* v = std::getenv("NHL_VOICE_SILENT");
      return v && std::strcmp(v, "1") == 0;
    }();
    if (silent) std::fill(out, out + n, 0.0f);  // tests: heard (and dumped), not played
  }

  std::atomic<uint64_t> game_{0};
  // The game voice is joined to, as the server named it (it can differ from game_ when the
  // GameManager listed another game first); frames go out and are taken under this id.
  std::atomic<uint64_t> voice_game_{0};
  std::atomic<int> side_{-1};
  std::atomic<bool> in_match_{false};
  static bool VoiceOn() { return S().enabled.load(); }
  std::atomic<bool> devices_wanted_{true}, reopen_capture_{false};
  // EASHL: voice is between teammates only.
  static bool TeamOnly() { return nhl::online::EashlRules(); }
  std::atomic<bool> joined_{false}, active_{false}, on_air_{false};
  std::atomic<float> level_{0.0f};
  std::atomic<Clock::time_point> joined_at_{};
  Clock::time_point asked_at_{};
  Stats stats_;

  std::mutex mutex_;  // everything below
  std::unique_ptr<Device> capture_, playback_;
  std::vector<Member> roster_;
  std::map<uint64_t, std::unique_ptr<Talker>> talkers_;
  std::string problem_;
  std::vector<std::string> devices_;  // the microphones (service thread lists them)
  std::string roster_summary_;
  std::unique_ptr<WavDump> dump_;

  // Capture thread only.
  OpusEncoder* encoder_ = nullptr;
  std::vector<float> frame_;
  int hangover_ = 0;
  uint16_t seq_ = 0;
};

Engine& E() {
  static Engine* e = new Engine;  // never destroyed: its threads run until the process ends
  return *e;
}

}  // namespace

void SetGame(uint64_t game_id) {
  static std::atomic<uint64_t> last{~0ull};
  if (last.exchange(game_id) == game_id) return;
  E().SetGame(game_id);
}

void SetSide(int side) { E().SetSide(side); }

std::vector<std::string> InputDevices() { return E().InputDevices(); }
namespace {
std::mutex g_input_mutex;
std::string& InputName() {
  static std::string name = nhl::LoadString("voice_input_device", "");
  return name;
}
}  // namespace
std::string InputDevice() {
  std::lock_guard lock(g_input_mutex);
  return InputName();
}
void SetInputDevice(const std::string& name) {
  {
    std::lock_guard lock(g_input_mutex);
    InputName() = name;
  }
  nhl::SaveSetting("voice_input_device", name);
#ifdef __APPLE__
  REXLOG_INFO("[voice] microphone: {}", name.empty() ? "the system default" : name);
#else
  REXLOG_INFO("[voice] microphone: {}", name.empty() ? "the Windows default" : name);
#endif
  E().ReopenCapture();
}

void OnTunnelPacket(const char* data, int size) { E().OnTunnelPacket(data, size); }

Status GetStatus() { return E().GetStatus(); }

bool Enabled() { return S().enabled.load(); }
void SetEnabled(bool on) {
  S().enabled.store(on);
  nhl::SaveSetting("voice", on ? "1" : "0");
}
Mode GetMode() { return Mode(S().mode.load()); }
void SetMode(Mode mode) {
  S().mode.store(int(mode));
  nhl::SaveSetting("voice_mode", std::to_string(int(mode)));
}
int PushToTalkKey() { return S().ptt_key.load(); }
void SetPushToTalkKey(int vk) {
  S().ptt_key.store(vk);
  nhl::SaveSetting("voice_ptt_key", std::to_string(vk));
}
int Sensitivity() { return S().sensitivity.load(); }
void SetSensitivity(int level) {
  S().sensitivity.store(std::clamp(level, 0, 2));
  nhl::SaveSetting("voice_sensitivity", std::to_string(std::clamp(level, 0, 2)));
}
int Volume() { return S().volume.load(); }
void SetVolume(int percent, bool save) {
  S().volume.store(std::clamp(percent, 0, 200));
  if (save) nhl::SaveSetting("voice_volume", std::to_string(std::clamp(percent, 0, 200)));
}
int MicVolume() { return S().mic_volume.load(); }
void SetMicVolume(int percent, bool save) {
  S().mic_volume.store(std::clamp(percent, 0, 200));
  if (save) nhl::SaveSetting("voice_mic_volume", std::to_string(std::clamp(percent, 0, 200)));
}
bool MicMuted() { return S().mic_muted.load(); }
void SetMicMuted(bool muted) {
  S().mic_muted.store(muted);
  nhl::SaveSetting("voice_mic_muted", muted ? "1" : "0");
  REXLOG_INFO("[voice] microphone {}", muted ? "muted" : "on");
}

bool IsMuted(const std::string& name) { return IsMutedName(name); }

void SetMuted(const std::string& name, bool muted) {
  Settings& s = S();
  std::string list;
  {
    std::lock_guard lock(s.muted_mutex);
    const std::string key = Lower(name);
    auto it = std::find(s.muted.begin(), s.muted.end(), key);
    if (muted && it == s.muted.end()) s.muted.push_back(key);
    if (!muted && it != s.muted.end()) s.muted.erase(it);
    for (const auto& n : s.muted) list += (list.empty() ? "" : ",") + n;
  }
  nhl::SaveSetting("voice_muted", list);
  if (muted) E().Forget(name);
}

std::string KeyName(int vk) {
#ifndef __APPLE__
  switch (vk) {
    case VK_CAPITAL: return "Caps Lock";
    case VK_LMENU: return "Left Alt";
    case VK_LCONTROL: return "Left Ctrl";
    case VK_LSHIFT: return "Left Shift";
    case VK_XBUTTON1: return "Mouse 4";
    case VK_XBUTTON2: return "Mouse 5";
    case VK_MBUTTON: return "Middle mouse";
    default: break;
  }
#endif
  if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, char(vk));
#ifndef __APPLE__
  if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
#endif
  char buf[16];
  std::snprintf(buf, sizeof(buf), "Key %d", vk);
  return buf;
}

}  // namespace nhl::voice
