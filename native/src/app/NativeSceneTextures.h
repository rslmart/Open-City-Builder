// The textures the drawing asks for by key (built-in mod "simthread"; render/scene/TextureRequests.h). The city's caches in
// app/NativeModelMaker.cpp fill the table: the lot textures (group 0x0986135e, every frame), the terrain view's (every frame,
// app/NativeTerrainView.cpp) and the first frame of every other FSH,
// which is where models, network pieces, foundations, walls, pylons, signposts and underground pieces get theirs. None of the caches
// ever deletes or replaces a texture, and the driver stays the same for the life of the process, so an id stays good over zooms
// and cities. Without the mod nothing is told and nobody asks.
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
