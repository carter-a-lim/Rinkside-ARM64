#include "online/client/ui/nhl_rating_card.h"
#include "online/client/profile/account.h"
#include "online/client/profile/level_card.h"
#include "online/client/ui/nhl_rank_card.h"

#include <imgui.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/logging.h>

#include "online/client/social/chat.h"
#include "shared/performance/frame_pacing.h"

namespace nhl::ui {
namespace {

using Microsoft::WRL::ComPtr;

// The ranks' icons, Rookie .. Hall of Fame (shared/assets/branding/branding.rc.in).
constexpr int kIconResources[] = {10206, 10207, 10208, 10209, 10210};
constexpr int kRankCount = int(std::size(kIconResources));
constexpr int kIconPixels = 192;

struct Icon {
  ImVec2 uv0, uv1;
  bool ready = false;
};
Icon g_icons[kRankCount];

// The icon PNG from the exe's resources, scaled to size x size straight RGBA.
std::vector<uint8_t> DecodeIcon(int resource, int size) {
  HMODULE module = GetModuleHandleW(nullptr);
  HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(resource), MAKEINTRESOURCEW(10));
  if (!found) return {};
  const DWORD length = SizeofResource(module, found);
  auto* data = static_cast<BYTE*>(LockResource(LoadResource(module, found)));
  if (!data || !length) return {};
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
    return {};
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICBitmapScaler> scaler;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(data, length)) ||
      FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateBitmapScaler(&scaler)) ||
      FAILED(scaler->Initialize(frame.Get(), size, size, WICBitmapInterpolationModeHighQualityCubic)) ||
      FAILED(factory->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr,
                                   0, WICBitmapPaletteTypeCustom)))
    return {};
  std::vector<uint8_t> pixels(size_t(size) * size * 4);
  if (FAILED(converter->CopyPixels(nullptr, size * 4, UINT(pixels.size()), pixels.data()))) return {};
  return pixels;
}

void DrawIcon(ImDrawList* draw, int rank, ImVec2 center, float size, float alpha) {
  if (rank < 0 || rank >= kRankCount || !g_icons[rank].ready) return;
  const ImVec2 a(center.x - size / 2, center.y - size / 2), b(center.x + size / 2, center.y + size / 2);
  draw->AddImage(ImGui::GetIO().Fonts->TexRef, a, b, g_icons[rank].uv0, g_icons[rank].uv1,
                 IM_COL32(255, 255, 255, int(std::clamp(alpha, 0.0f, 1.0f) * 255)));
}

// Play has to have stopped this long: the game's own cuts between play and its menus don't bring a card up.
constexpr double kPlayOver = 1.5;

bool Playing() { return nhl::chat::Connected() && nhl::frame_pacing::InGameplay(); }

}  // namespace

std::vector<uint8_t> DecodePngResource(int resource, int size) { return DecodeIcon(resource, size); }

void DrawRankIcon(ImDrawList* draw, int rank, ImVec2 center, float size, float alpha) {
  DrawIcon(draw, rank, center, size, alpha);
}

void NhlRatingCard::AddIcons(ImFontAtlas* atlas) {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  std::vector<uint8_t> decoded[kRankCount];
  ImFontAtlasRectId ids[kRankCount];
  for (int i = 0; i < kRankCount; ++i) {
    decoded[i] = DecodeIcon(kIconResources[i], kIconPixels);
    ids[i] = decoded[i].empty() ? ImFontAtlasRectId_Invalid : atlas->AddCustomRect(kIconPixels, kIconPixels);
  }
  // Build now so the icon pixels can be written before the drawer uploads the
  // atlas (it asks for the same RGBA32 data).
  unsigned char* pixels = nullptr;
  int width = 0, height = 0;
  atlas->GetTexDataAsRGBA32(&pixels, &width, &height);
  int loaded = 0;
  for (int i = 0; i < kRankCount; ++i) {
    ImFontAtlasRect rect;
    if (ids[i] == ImFontAtlasRectId_Invalid || !pixels || !atlas->GetCustomRect(ids[i], &rect)) continue;
    for (int y = 0; y < kIconPixels; ++y)
      std::memcpy(pixels + (size_t(rect.y + y) * width + rect.x) * 4, decoded[i].data() + size_t(y) * kIconPixels * 4,
                  size_t(kIconPixels) * 4);
    g_icons[i] = {rect.uv0, rect.uv1, true};
    ++loaded;
  }
  REXLOG_INFO("[rating-card] {} rank icons in the UI atlas", loaded);
  if (SUCCEEDED(com)) CoUninitialize();
}

NhlRatingCard::NhlRatingCard(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {
  std::thread(Poll, shared_).detach();
}

NhlRatingCard::~NhlRatingCard() { shared_->stop = true; }

// NHL_RATING_CARD_TEST_LINE: a card for each made-up result in turn, for ever.
void NhlRatingCard::PlayTestLines(std::shared_ptr<Shared> shared, std::string lines) {
  const char* every = std::getenv("NHL_RATING_CARD_TEST");
  const int seconds = std::max(10, every ? std::atoi(every) : 0);
  for (size_t at = 0; !shared->stop;) {
    for (int i = 0; i < seconds * 4 && !shared->stop; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (shared->stop) return;
    const size_t end = std::min(lines.find(';', at), lines.size());
    const std::string line = lines.substr(at, end - at);
    at = end + 1 >= lines.size() ? 0 : end + 1;
    const auto result = TestRankedResult(line.c_str());
    REXLOG_INFO("[rating-card] test result {}: {:+} to {}", line, result.change, result.rating);
    std::lock_guard lock(shared->mutex);
    shared->pending = result;
  }
}

void NhlRatingCard::Poll(std::shared_ptr<Shared> shared) {
  if (const char* lines = std::getenv("NHL_RATING_CARD_TEST_LINE"); lines && *lines) return PlayTestLines(std::move(shared), lines);
  if (nhl::account::Username().empty()) return;
  const bool preview = std::getenv("NHL_RATING_CARD_TEST") != nullptr;
  std::optional<std::string> seen;  // the latest counted game when we started
  auto last_played = std::chrono::steady_clock::time_point{};
  auto next = std::chrono::steady_clock::now();
  bool was_playing = false;
  while (!shared->stop) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const auto now = std::chrono::steady_clock::now();
    const bool playing = Playing();
    if (playing) last_played = now;
    // Play just stopped: drop the minute-long wait scheduled during the match, so the
    // 4 s polling starts now (the result is counted ~2 s after the final whistle).
    if (was_playing && !playing) next = now;
    was_playing = playing;
    if (now < next) continue;
    // Every 4 s for 3 minutes after an online match's play stops (the result is
    // counted once both sides report, so none can come while it's on); otherwise
    // once a minute.
    const bool active = !playing && last_played.time_since_epoch().count() &&
                        now - last_played < std::chrono::minutes(3);
    next = now + (active || preview ? std::chrono::seconds(4) : std::chrono::seconds(60));
    // The account name, read each time: a rename while the game runs is followed (online/client/profile/account.h).
    const auto result = nhl::name_tags::LastRanked(nhl::account::Username(), 3000);
    if (shared->stop) return;
    if (!result) continue;
    if (!seen) {
      seen = result->match_id;
      if (!preview) continue;
    } else if (*seen == result->match_id) {
      continue;
    }
    seen = result->match_id;
    REXLOG_INFO("[rating-card] ranked result {}: {:+} to {}", result->match_id, result->change, result->rating);
    std::lock_guard lock(shared->mutex);
    shared->pending = result;
  }
}

void NhlRatingCard::OnDraw(ImGuiIO& io) {
  const double now = ImGui::GetTime();
  const bool playing = Playing(), covered = nhl::level_card::Showing();
  if (playing) played_at_ = now;
  // The level card has the screen: this one steps back, and comes again after it unless it was on its way out.
  if (shown_ && covered) {
    const bool again = now - shown_at_ < RankCardSeconds(*shown_) - kRankCardExit;
    REXLOG_INFO("[rating-card] the level card is up: {}", again ? "waiting for it" : "done");
    std::lock_guard lock(shared_->mutex);
    if (again && !shared_->pending) shared_->pending = std::move(shown_);
    shown_.reset();
  }
  if (!shown_) {
    // A result waits here for the end of play and of the level card.
    std::lock_guard lock(shared_->mutex);
    if (!shared_->pending) return;
    if (covered || now - played_at_ < kPlayOver) {
      if (!held_) REXLOG_INFO("[rating-card] held until {}", covered ? "the level card is gone" : "play is over");
      held_ = true;
      return;
    }
    shown_ = std::move(shared_->pending);
    shared_->pending.reset();
    held_ = false;
    shown_at_ = now;
    REXLOG_INFO("[rating-card] drawn: {}, {:+} to {}, {} -> {}{} ({}x{})", RankCardKind(*shown_), shown_->change, shown_->rating, shown_->rank_before,
                shown_->rank, shown_->forfeit ? ", forfeit" : "", int(io.DisplaySize.x), int(io.DisplaySize.y));
  }
  const float total = RankCardSeconds(*shown_);
  // Play started under it: straight to its way out.
  if (playing && now - shown_at_ < total - kRankCardExit) {
    REXLOG_INFO("[rating-card] play started: leaving after {:.1f} s", now - shown_at_);
    shown_at_ = now - (total - kRankCardExit);
  }
  const float t = float(now - shown_at_);
  if (t >= total) {
    REXLOG_INFO("[rating-card] done: {} {}", RankCardKind(*shown_), shown_->rating);
    shown_.reset();
    return;
  }
  DrawRankCard(ImGui::GetForegroundDrawList(), *shown_, t, io.DisplaySize);
}

}  // namespace nhl::ui
