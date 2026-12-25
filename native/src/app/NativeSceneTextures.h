// The textures the drawing asks for by key (built-in mod "simthread"; render/scene/TextureRequests.h). The city's caches in
// app/NativeModelMaker.cpp fill the table: the lot textures (group 0x0986135e, every frame), the terrain view's (every frame,
// app/NativeTerrainView.cpp); everything else has its texture in its record. A terrain texture stays for the process; a lot texture goes when no
// cell uses it, and is forgotten here before it is deleted (app/TextureRelease.h). Without the mod nothing is told and nobody asks.
#pragma once

#include "render/scene/TextureRequests.h"

namespace native {

constexpr std::uint32_t kTerrainTextureGroup = 0x891b0e1a;

inline scene::TextureRequests g_sceneTextures;

// The drawing thread, with or without the city lock: TextureRequests::Ask. With the lock (lockstep, a modal loop, a draw that still
// holds it) a missing texture is loaded at once.
const scene::Texture* SceneTexture(const scene::TextureKey& wanted, scene::TextureKey& drawn, const scene::Handle& asker);
// The city side, with the lock: loads what was asked for in vain.
void LoadWantedTextures();

}  // namespace native
