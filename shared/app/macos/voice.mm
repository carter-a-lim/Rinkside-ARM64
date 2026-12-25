// SDL converts between the system devices and the shared Opus mixer.
#import <AVFoundation/AVFoundation.h>
#include <SDL3/SDL.h>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include "online/client/social/voice_device.h"

namespace nhl::voice {
namespace {
bool AudioReady() {
  static const bool ready = SDL_InitSubSystem(SDL_INIT_AUDIO);
  return ready;
}

class Stream final : public Device {
 public:
  Stream(SDL_AudioStream* stream, std::function<void(const float*, size_t)> capture,
         std::function<void(float*, size_t)> playback)
      : stream_(stream), worker_([this, capture, playback] {
          // Keep 10–20 ms queued. Never block SDL's game mixer on a network lock.
          std::array<float, kRate / 100> samples{};
          constexpr int bytes = sizeof(samples);
          while (!stop_.load()) {
            const int n = capture ? SDL_GetAudioStreamAvailable(stream_) : SDL_GetAudioStreamQueued(stream_);
            if (n < 0) break;
            if (capture && n >= bytes) {
              const int got = SDL_GetAudioStreamData(stream_, samples.data(), bytes);
              if (got < 0) break;
              if (got > 0) capture(samples.data(), got / sizeof(float));
            } else if (playback && n < 2 * bytes) {
              playback(samples.data(), samples.size());
              if (!SDL_PutAudioStreamData(stream_, samples.data(), bytes)) break;
            } else {
              std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
          }
          failed_.store(true);
        }) {}
  ~Stream() override {
    stop_.store(true);
    worker_.join();
    SDL_DestroyAudioStream(stream_);
  }
  bool Failed() const override { return failed_.load(); }

 private:
  SDL_AudioStream* stream_;
  std::atomic<bool> failed_{false}, stop_{false};
  std::thread worker_;
};

SDL_AudioStream* Open(SDL_AudioDeviceID id, std::string* error) {
  const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, kRate};
  auto* stream = AudioReady() ? SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr) : nullptr;
  if (stream && SDL_ResumeAudioStreamDevice(stream)) return stream;
  if (error) *error = SDL_GetError();
  if (stream) SDL_DestroyAudioStream(stream);
  return nullptr;
}

std::vector<std::pair<SDL_AudioDeviceID, std::string>> Microphones() {
  std::vector<std::pair<SDL_AudioDeviceID, std::string>> result;
  int count = 0;
  if (AudioReady()) {
    auto* ids = SDL_GetAudioRecordingDevices(&count);
    for (int i = 0; i < count; ++i) {
      if (const char* name = SDL_GetAudioDeviceName(ids[i])) result.emplace_back(ids[i], name);
    }
    SDL_free(ids);
  }
  return result;
}
}  // namespace

std::vector<std::string> ListCaptureDevices() {
  std::vector<std::string> names;
  for (const auto& device : Microphones()) names.push_back(device.second);
  return names;
}

std::unique_ptr<Device> OpenCapture(const std::string& name, std::function<void(const float*, size_t)> capture,
                                    std::string* error) {
  @autoreleasepool {
    auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (status != AVAuthorizationStatusAuthorized) {
      // Only reached after the player enables voice and joins a match. The
      // shared service retries device opening after the prompt is answered.
      if (status == AVAuthorizationStatusNotDetermined) {
        static dispatch_once_t once;
        dispatch_once(&once, ^{
          [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) {}];
        });
      }
      if (error) *error = "Allow microphone access in System Settings";
      return nullptr;
    }
  }
  SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_RECORDING;
  if (!name.empty()) {
    for (const auto& device : Microphones()) if (device.second == name) id = device.first;
  }
  auto* stream = Open(id, error);
  if (!stream) return nullptr;
  return std::make_unique<Stream>(stream, std::move(capture), nullptr);
}

std::unique_ptr<Device> OpenPlayback(std::function<void(float*, size_t)> fill, std::string* error) {
  auto* stream = Open(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, error);
  if (!stream) return nullptr;
  return std::make_unique<Stream>(stream, nullptr, std::move(fill));
}
}  // namespace nhl::voice
