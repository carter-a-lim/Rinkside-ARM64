// Texture references for the front end's draw lists (shared/renderer/core/nhl_frontend.inc,
// online/client/ui/nhl_lobby_pictures.cpp). PC's SDK ImGui takes the drawer's texture pointer
// cast to ImTextureID; the iOS SDK's ImGui 1.92 takes an ImTextureRef made from the ImTextureData
// the iOS ImmediateTexture registered (shared/app/ios/frontend_compat/rex/ui/immediate_drawer.h).
#pragma once

#include <imgui.h>

#ifdef __APPLE__
#define NHL_TEXREF(texture) ((texture) ? (texture)->GetTexRef() : ImTextureRef())
#else
#define NHL_TEXREF(texture) (reinterpret_cast<ImTextureID>(texture))
#endif
