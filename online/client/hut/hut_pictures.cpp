#include "online/client/hut/hut_pictures.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rex/logging.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>

#include "online/client/profile/account.h"

#ifdef __APPLE__
#include "shared/app/macos/community.h"
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace nhl::hut_pictures {
namespace {
using Clock = std::chrono::steady_clock;

// Past this many the least recently drawn one is released: a big collection has more players than that.
constexpr size_t kMost = 300;
constexpr int kLoaders = 3;
constexpr unsigned kMostSide = 512;
constexpr auto kRetry = std::chrono::seconds(60);

struct Pixels {
  std::vector<uint8_t> rgba;
  uint32_t width = 0, height = 0;  // of the pixels
  float shape = 1;                 // width / height, as it is drawn
};
struct Picture {
  std::unique_ptr<rex::ui::ImmediateTexture> texture;
  float shape = 1;
  int drawn = 0;  // ImGui frame it was last asked for in
  bool asked = false;
  Clock::time_point failed{};
};

std::unordered_map<std::string, Picture> g_pictures;  // UI thread

std::mutex g_mutex;  // the two below
std::condition_variable g_wake;
std::deque<std::string> g_wanted;
std::unordered_map<std::string, Pixels> g_loaded;  // no pixels: it didn't come

#ifdef __APPLE__
Pixels Decode(const std::string& file) {
  Pixels out;
  // A PNG says its size in its first chunk; the decoder makes a square of it.
  if (file.size() < 24) return out;
  const auto big = [&](size_t at) {
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) v = v << 8 | uint8_t(file[at + i]);
    return v;
  };
  const uint32_t w = big(16), h = big(20), side = std::max(w, h);
  if (!w || !h || side > kMostSide) return out;
  out.rgba = nhl::mac::DecodeImage({file.begin(), file.end()}, side);
  if (!out.rgba.empty()) out.width = out.height = side, out.shape = float(w) / float(h);
  return out;
}
#else
Pixels Decode(const std::string& file) {
  using Microsoft::WRL::ComPtr;
  Pixels out;
  ComPtr<IWICImagingFactory> wic;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> rgba;
  UINT w = 0, h = 0;
  if (file.empty() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
      FAILED(wic->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(file.data())), DWORD(file.size()))) ||
      FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h || w > kMostSide || h > kMostSide ||
      FAILED(wic->CreateFormatConverter(&rgba)) ||
      FAILED(rgba->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
    return out;
  out.rgba.resize(size_t(w) * h * 4);
  if (FAILED(rgba->CopyPixels(nullptr, w * 4, UINT(out.rgba.size()), out.rgba.data()))) return {};
  out.width = w, out.height = h, out.shape = float(w) / float(h);
  return out;
}
#endif

void Load() {
#ifndef __APPLE__
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
  for (;;) {
    std::string path;
    {
      std::unique_lock lock(g_mutex);
      g_wake.wait(lock, [] { return !g_wanted.empty(); });
      path = std::move(g_wanted.back());  // the newest: what is on the screen now
      g_wanted.pop_back();
    }
    const account::Answer a = account::Ask(path);
    Pixels p = a.status == 200 ? Decode(a.text) : Pixels{};
    if (p.rgba.empty()) REXLOG_WARN("[hut] no picture {} ({})", path, a.status);
    std::lock_guard lock(g_mutex);
    g_loaded[path] = std::move(p);
  }
}

void Want(const std::string& path) {
  static std::once_flag once;
  std::call_once(once, [] {
    for (int i = 0; i < kLoaders; ++i) std::thread(Load).detach();
  });
  std::lock_guard lock(g_mutex);
  g_wanted.push_back(path);
  g_wake.notify_one();
}

// The pictures that came, as textures.
void TakeLoaded(rex::ui::ImmediateDrawer* immediate, int frame) {
  static int taken = -1;
  if (taken == frame) return;
  taken = frame;
  std::unordered_map<std::string, Pixels> loaded;
  {
    std::lock_guard lock(g_mutex);
    loaded.swap(g_loaded);
  }
  for (auto& [path, pixels] : loaded) {
    Picture& p = g_pictures[path];
    p.asked = false;
    if (!pixels.rgba.empty())
      p.texture = immediate->CreateTexture(pixels.width, pixels.height, rex::ui::ImmediateTextureFilter::kLinear, false, pixels.rgba.data());
    if (p.texture) {
      p.shape = pixels.shape;
    } else {
      p.failed = Clock::now();
    }
  }
}
}  // namespace

bool Draw(ImDrawList* draw, rex::ui::ImGuiDrawer* drawer, const std::string& path, ImVec2 min, ImVec2 max, Fit fit, float alpha) {
  rex::ui::ImmediateDrawer* immediate = drawer ? drawer->immediate_drawer() : nullptr;
  if (path.empty() || !immediate || max.x <= min.x || max.y <= min.y) return false;
  const int frame = ImGui::GetFrameCount();
  TakeLoaded(immediate, frame);
  auto it = g_pictures.find(path);
  if (it == g_pictures.end()) {
    if (g_pictures.size() >= kMost) {
      // This frame's draw lists hold pointers to the textures drawn in it: only an older one may go.
      auto oldest = g_pictures.end();
      for (auto i = g_pictures.begin(); i != g_pictures.end(); ++i)
        if (!i->second.asked && i->second.drawn < frame - 1 && (oldest == g_pictures.end() || i->second.drawn < oldest->second.drawn)) oldest = i;
      if (oldest == g_pictures.end()) return false;
      g_pictures.erase(oldest);
    }
    it = g_pictures.emplace(path, Picture{}).first;
  }
  Picture& p = it->second;
  p.drawn = frame;
  if (!p.texture) {
    if (!p.asked && (p.failed == Clock::time_point{} || Clock::now() - p.failed > kRetry)) p.asked = true, Want(path);
    return false;
  }
  const float w = max.x - min.x, h = max.y - min.y, width = std::min(w, h * p.shape), height = width / p.shape;
  const float x = min.x + (w - width) / 2, y = fit == Fit::kBottom ? max.y - height : min.y + (h - height) / 2;
  draw->AddImage(reinterpret_cast<ImTextureID>(p.texture.get()), ImVec2(x, y), ImVec2(x + width, y + height), ImVec2(0, 0), ImVec2(1, 1),
                 IM_COL32(255, 255, 255, int(255 * alpha * ImGui::GetStyle().Alpha)));
  return true;
}

}  // namespace nhl::hut_pictures
