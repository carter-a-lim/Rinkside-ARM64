// iOS stand-in for the PC SDK's <rex/ui/immediate_drawer.h>: the pieces the
// RinkSide front end uses (a texture made from RGBA pixels and drawn as an
// ImTextureRef), backed by ImGui 1.92's ImTextureData and the SDK's overlay
// upload path (RegisterUserTexture, as the SDK's AchievementIconCache does).
// Included by shared/app/ios/frontend.cpp and online/client/ui/nhl_lobby_pictures.cpp
// when RINKSIDE_IOS_FRONTEND is built; the PC SDK header is used everywhere else.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>

#include <imgui.h>
#include <imgui_internal.h>

namespace rex::ui {

enum class ImmediateTextureFilter { kLinear, kNearest };

class ImmediateTexture {
 public:
  ImmediateTexture(ImTextureData* data, uint32_t width, uint32_t height)
      : data_(data), width_(width), height_(height) {}
  ~ImmediateTexture() {
    if (!data_) return;
    if (ImGui::GetCurrentContext()) ImGui::UnregisterUserTexture(data_);
    delete data_;
  }
  ImmediateTexture(const ImmediateTexture&) = delete;
  ImmediateTexture& operator=(const ImmediateTexture&) = delete;

  ImTextureRef GetTexRef() const { return data_ ? data_->GetTexRef() : ImTextureRef(); }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

 private:
  ImTextureData* data_ = nullptr;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
};

class ImmediateDrawer {
 public:
  std::unique_ptr<ImmediateTexture> CreateTexture(uint32_t width, uint32_t height,
                                                  ImmediateTextureFilter filter, bool, const void* rgba) {
    if (!rgba || width == 0 || height == 0) return nullptr;
    auto data = std::make_unique<ImTextureData>();
    data->Create(ImTextureFormat_RGBA32, int(width), int(height));
    std::memcpy(data->GetPixels(), rgba, size_t(width) * size_t(height) * 4);
    data->UseColors = true;
    ImGui::RegisterUserTexture(data.get());
    return std::make_unique<ImmediateTexture>(data.release(), width, height);
  }
};

}  // namespace rex::ui
