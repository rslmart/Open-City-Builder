// The terrain in the city view on the native Metal application: the recovered terrain view (cSTETerrainView3D) drawn through the
// recovered draw context (SC4DrawContext) onto the Metal driver, its textures decoded from the game's FSH resources.
#pragma once

#include <cstdint>

#include "render/scene/GroundArrays.h"

class SC4DrawContext;
class cIGZMessageTarget2;
namespace gd { class cIGZGDriver; }
namespace sc4 { class cSC43DRender; class cSTETerrain; class cSTETerrainView3D; class ITerrainViewHost; }

namespace scene { struct TerrainState; }

namespace native {

// Creates the terrain view for `terrain` and registers its terrain and water passes with the renderer.
bool AttachTerrainView(sc4::cSC43DRender& render, sc4::cSTETerrain& terrain, gd::cIGZGDriver* driver);
// The terrain view's host (lighting, terrain and water textures): the one AttachTerrainView's view uses, and the host of a view the
// GZCOM creator makes (gzcom::GetSimHosts().terrainView, the view a city file holds).
sc4::ITerrainViewHost* NativeTerrainViewHost();
// Takes the current terrain view out of reach (picks, culling) when its city goes; released once the next city links its own.
void DetachTerrainView();
cIGZMessageTarget2* TerrainViewListener();   // the listener that hands its messages to the terrain view
// The view a city file holds (cSTETerrain::Read, CLSID 0xc9b84e10): kept with its reference for AttachTerrainView, which draws with it
// as the original's DoPostCityInit does with the view it read (a city without one gets a new view). A view kept before is released.
void KeepLoadedTerrainView(sc4::cSTETerrainView3D* view);
// The kit's `terraingrid [toggle]`: the grid switch (message 0x277a9364 to the view, as its key does) and the view's flag.
void NativeTerrainGridCommand(bool toggle);
// The kit's `levelcells [X Z]`: how many cells the terrain view draws level under lots, or one cell's level height.
void NativeLevelCellsCommand(bool one, int x, int z);
// The terrain view's draw-frustum culling of the last frame (cSTETerrainView3D::GetCullingInfo: rows are z cells, colStart[z]..colEnd[z]
// the x cells drawn in that row); false before the view exists.
bool TerrainCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd);
// A cell of the terrain drawn with the texture and state `dc` has now (cSTETerrainView3D::DrawTexturedTerrainQuad): the lot base
// textures that lie on the ground. Nothing without a terrain view.
void DrawTerrainViewTexturedQuad(SC4DrawContext& dc, std::uint32_t x, std::uint32_t z, const float* uvs, float alpha, bool force);
// How the terrain view draws a cell of the live city.
scene::MeshCell TerrainViewCellMesh(int x, int z);
// The same for the whole viewport (the view frustum): for passes drawn every frame outside the terrain draw.
bool TerrainViewCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd);
// The same tables as the next picture will have them: a camera move is worked into them only when the terrain is drawn.
scene::ViewRows NextTerrainViewRows(sc4::cSC43DRender& render, SC4DrawContext* context);
// Built-in mod "simthread": the city's half of the terrain view for the next picture (cSTETerrainView3D::CityState), with the city lock;
// a plain one: there is no view of the ground scene's terrain.
scene::TerrainState TerrainViewCityState(sc4::cSC43DRender& render);
// ... the drawing's half: what came into its copy goes into the view's arrays. No lock.
void PrepareTerrainView();
// ... with the lock, before a picture that draws the terrain without the city; false: it has to be drawn with it.
bool ReadyTerrainView(sc4::cSC43DRender& render);
// ... with the lock, at a load's end or after a picture that found no whole copy: from now on it draws from the copy, which the next step fills.
void FollowStepGround();
// ... without it, for a picture out of the copies: the rows that the drawing's own view sees by now; then the shadows and decals within them.
void FollowDrawnView(sc4::cSC43DRender& render);
void BuildDrawnGround();
// A texture of the terrain view, told to the drawing's table (app/NativeSceneTextures.h).
void LoadTerrainSceneTexture(std::uint32_t instance);

}  // namespace native
