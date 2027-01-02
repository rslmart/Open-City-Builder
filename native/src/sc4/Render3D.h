// cSC43DRender — the city view's 3D renderer (0x10075f3a8..0x10076a1e1): the object cSC4App::Init creates through the
// GZCOM factory (class id 0xe9c622d8), which owns the 3D camera, the orthographic UI camera, the view utilities
// (SC4ViewUtilities), the draw context (SC4DrawContext), the quad grid that indexes visible models, four view-object
// lists (static / dynamic / overlay / foreground), the render-property set, the dirty-rectangle queue, the model change
// queue and the screen-shake list. It is a cISC43DRender (primary vtable, vslots 3..74), a cIGZMessageTarget2 (the
// camera / city / property notifications, +8) and a cIGZSerializable (viewport size, draw frustum, camera control,
// projection state, +0x10), like every GZCOM service.
//
// Original layout (0x428 bytes, the size GZCOM_CreatecSC43DRender allocates; all writes from the constructor at
// 0x10075f4fe):
//   +0x000 primary vptr (cISC43DRender)          +0x008 message-target vptr (cIGZMessageTarget2)
//   +0x010 serializable vptr (cIGZSerializable)  +0x018 bool initialised
//   +0x01c refcount (primary)                    +0x014 refcount (message target)
//   +0x00c refcount (serializable)               +0x020 graphic-system object (QI 0x73283c of +0x28)
//   +0x028 cIGZGraphicSystem2*                   +0x030/+0x058 embedded graphic-port interfaces
//   +0x038 std::string graphic-system name A (data +0x048)
//   +0x060 std::string graphic-system name B (data +0x070)
//   +0x088 cSC4RenderProperties* (referenced)    +0x090 bool render system borrowed
//   +0x091 bool background picture enabled       +0x098 cIGZBuffer* background picture (referenced)
//   +0x0a0 background texture id                 +0x0a4 / +0x0a8 its width / height
//   +0x0ac bool background picture visible       +0x0ad unused
//   +0x0ae bool transparent background           +0x0af bool driver has the buffer-region extension
//   +0x0b0 bool partial region writes allowed    +0x0b1 bool backing store valid
//   +0x0b4 / +0x0b8 viewport width / height      +0x0bc..+0x0cb draw-frustum rectangle (4 ints)
//   +0x0cc / +0x0d0 subpixel image bias X / Y    +0x0d8 cS3DCamera* 3D camera (referenced)
//   +0x0e0 cSC4CameraControl* (referenced)       +0x0e8 / +0x0ec projection / view state stamps
//   +0x0f0 projection matrix (4x4 floats)        +0x130 cS3DCamera* orthographic UI camera (referenced)
//   +0x138 camera view (0 none, 1 2D, 2 3D, 3 UI) +0x13c / +0x140 view offsets
//   +0x144 bool lighting enabled                 +0x145 bool fog enabled
//   +0x148..+0x15b float[5] light levels (1, 1, 1, 10000, 15000)
//   +0x160 float (15000)                         +0x164 bool, +0x165 bool (dirty-rect capture suppressed)
//   +0x168 / +0x16c city size X / Z              +0x170 SC4ViewUtilities* (owned)
//   +0x178 cSC4LightingManager* (owned)          +0x180 SC4DrawContext* (owned)
//   +0x188 SC4QuadGrid* (owned)                  +0x1f8 int, +0x1fc int change counter
//   +0x200 bool dirty-rect capture enabled       +0x214 bool
//   +0x228 / +0x240 / +0x258 / +0x270 std::list<ViewObjectInfo> (priority ordered)
//   +0x288 cISC4ViewObject3D* background view object (referenced)
//   +0x290 terrain view (referenced; see the seam)   +0x298 bool clear colour valid
//   +0x2a0 float[4] viewport clear colour        +0x2b0 float, +0x2b4 bool, +0x2b8 int
//   +0x2c0 std::vector<ModelChangeQueueItem> (stride 0x38)   +0x2d8 bool walking the queue
//   +0x2e0 std::list<DirtyRectangleQueueItem>    +0x2f0 its count
//   +0x2f8 int item count, +0x300 / +0x304 accumulated / maximum area
//   +0x308 std::vector<...> scratch              +0x328 / +0x329 bools
//   +0x32c..+0x33c ints                          +0x340 cRZTimer (units 4) +0x358 int (10000)
//   +0x360 std::list<cSC4Shake>                  +0x378 int shake serial
//   +0x380 cRZTimer (units 5)                    +0x398 / +0x39c screen-shake X / Y
//   +0x3a0 float                                 +0x3a4 int map scale factor
//   +0x3a8 / +0x3b8 float[4] fixed-view -> container offsets
//   +0x3c8..+0x41c performance counters (16 ints, only the two stats strings read them)
//
// What is in this file: the object's lifecycle, its driver / property / camera / view-object plumbing, the small
// services the window layer, the camera control and the terrain view call every frame, the per-frame draw pass
// (Draw / Draw*View / the partial / translated updates) and — since RENDER3D-2 — the model change queue
// (InsertModel / RemoveModel / MoveModel / ChangeModel / ProcessModelChangeQueue) and the quad-grid rebuild. DoMessage
// is ported but for the backing-store switch and the lighting-manager swap; picking and the visible terrain metrics are ported.
//
// The model change queue in one paragraph, because it is what feeds DrawStaticView: InsertModel builds an
// SC43DGridElement, stores it as the model's custom data (cIS3DModelInstance vslot 0x28), inserts it into the quad grid
// and, when the model belongs in the backing store, appends a change-0 item. RemoveModel / MoveModel / ChangeModel only
// queue an item for an element that is in the backing store (flag 0x8); a dynamic element is changed in place. Draw
// drains the queue before the static view pass (0x100765a93), and the drain sets the 0x8 / 0x10 flags and queues the
// dirty rectangles the redraw needs. The element flags the queue maintains: 0x1 drawn in the third dynamic list, 0x4 set by
// InsertModel once the element is in the grid, 0x8 static (backing store), 0x10 in the change queue, 0x20 / 0x40 / 0x80
// the model-property and draw-attribute bits, 0x100 draw behind the dynamic models, 0x200 the dirty rectangle is a
// partial update, 0x400 / 0x800 / 0x1000 / 0x2000 the zoom-threshold groups.
//
// Quirks kept (with their addresses):
//  * Release() tears the object down when the primary count is below 2: it calls Shutdown (vslot 0x20) and then the
//    deleting destructor (vslot 0x260, 0x10075fe36), so the last release frees the object. Heap-allocate a renderer
//    before releasing it to zero. The three sub-object refcounts are independent, so a Release through the
//    message-target or serializable vtable only decrements its own count.
//  * QueryInterface answers 1 (the primary), 0xe9c622d8 (the class id, primary), 0x681bd529 and 0x452294aa
//    (cIGZMessageTarget2) and 0xe4fda3d4 (cIGZSerializable); a failed query returns 0 and writes nothing.
//  * Init is idempotent: the second call returns 1 without touching anything (0x10076002a).
//  * SetBackingStoreEnabled cannot enable the store when the driver has no buffer-region extension
//    (0x1007699b0); the flag is therefore read-only in practice until StaticSetGDriver found the extension.
//  * GetProjectionMatrixEntries / GetViewMatrixEntries return null in this build (0x10076a1ba, 0x10076a1c2), even
//    though the projection matrix is kept in +0x0f0.
//  * SetViewportClearColor also clears the "clear colour valid" byte +0x298 (0x1007693a0).
//  * The constructor always allocates the view utilities, the draw context and the quad grid, even when no driver has
//    been set yet, so a renderer can be inspected before StaticSetGDriver (0x10075f4fe).
//  * Init calls ViewUtilities::UpdateCameraPosition with a possibly null camera control; that path dereferences it in
//    the original. The port only updates when a control is attached (documented deviation, same visible behaviour for
//    every caller that sets the control first).
//  * Screen shake (render3d.md 6.3 and 10): the first StartScreenShake restarts the clock and clears +0x3a0; every shake
//    gets a handle from +0x378 and goes to the FRONT of the list. StopScreenShake removes a shake without a fade-out at
//    once, else pulls its start back so it plays its last fade-out seconds. The view's terrain centre the positioned
//    shakes measure against is only ever zeroed (SC4ViewUtilities ctor, Mac i386 0x001149fc): the map origin.
//  * GetStatsString1 reads a counter set the draw path normally fills; the format strings are kept verbatim.
//  * InsertModel on a model that already has an element with the 0x10 (queued) flag sets: if the queue holds an item
//    for it, InsertModel drains the queue and then builds a *second* element anyway, overwriting the model's custom
//    data and leaking the element the drain left in the grid (0x100761ecd jumps straight into the create path). The
//    port keeps the jump; the second element is what the model then points at.
//  * A full model change queue (0x2bc0 bytes = 200 items) forces a full static-view redraw, reason 4
//    (0x100762049 / 0x10076203e).
//  * ChangeModel(4) forwards to MoveModel, and ChangeModel(1) only toggles the 0x80 draw-attribute bit (plus the
//    quadrant flag) without any dirty rectangle (0x100762968).
//  * ClearModelChangeQueue calls the virtual RemoveModel for every queued model (0x10076113a), and IsModelInserted
//    drains the queue once it grows past eight items and an element is queued (0x10076180e).
//  * RebuildQuadGrid sets the new elements' grid cells with the *old* grid's cell size, because SetGridRectForElement
//    still runs on +0x188 before the new grid is stored; if AddElement then fails it retries the cell rectangle
//    (0,0)-(1,1) and, if that fails too, leaves the model with no element without releasing its reference
//    (0x100765592).
//  * MoveModel / MoveGridElement drop the model's element when the grid rejects the move (SetCustomData(null)) while
//    the model keeps the reference the grid took (0x1007628d6 / 0x100762458).
//  * WorldToContainerRect always widens the projected box by 2 units per side, clamps it into [0.5, gridSize-0.5],
//    then pulls a degenerate corner back by 0.1 and caps a box wider / taller than half the grid at one unit
//    (0x1007620c4). The four rotations pick the two corners and swap in the isometric diagonal offsets
//    (0.35355339 = 1/(2*sqrt(2)) and 0.14644661 = (1-1/sqrt(2))/2).
//
// Seams (unrecovered neighbours; original slot / address in the comment):
//  * IRender3DHost        — SL::spMS2 (message server), SL::spRM property group 0x4a639ef2, SL::spSC4 static-shutdown
//                           registration (+0x218), the cSC4LightingManager factory, SL::spTerrain / SL::spCity.
//  * IRender3DSettings    — cSC4RenderProperties: the threshold and capability fields the renderer reads at +0x2c0,
//                           +0x308, +0x350 (zoom thresholds), +0x278, +0x7b8 (partial writes), +0x638 (clip),
//                           +0xb8 (static-view pass) of its inner cProperties object.
//  * IRender3DGraphicSystem — cIGZGraphicSystem2, the GZ engine graphics system (+0x20 / +0x28); only the port query and
//                           the two graphics ports at vslot 0xe8 are needed.
//  * IBackingStore / cIGZGDriver — the Metal driver services (see render/gd/).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "gz/StreamOps.h"
#include "gz/cIGZMessage2.h"
#include "platform/HandOver.h"
#include "platform/MainSide.h"
#include "platform/PerfLog.h"
#include "platform/PictureCount.h"
#include "gz/cIGZSerializable.h"
#include "gz/cIGZString.h"
#include "render/gd/IBackingStore.h"
#include "render/gd/IGZGDriver.h"
#include "rz/cRZTimer.h"
#include "s3d/Camera.h"
#include "s3d/S3DMath.h"
#include "sc4/CameraControl.h"
#include "sc4/MoverScene.h"
#include "sc4/DrawContext.h"
#include "sc4/EffectDescriptions.h"
#include "sc4/ModernCamera.h"
#include "sc4/QuadGrid.h"
#include "sc4/SCProperty.h"
#include "sc4/ViewUtilities.h"

namespace gd { class IViewEffects; }

namespace sc4 { class cISC4OccupantFilter; }   // sc4/OccupantManager.h
namespace sc4 { struct PictureOutline; }        // sc4/ModelBackgroundLoader.h
// SC4_PERFLOG (port): what a step's publish is made of (platform::PerfParts).
namespace sc4 { enum class PublishPart { Lists, Pages, Draws, Ground, Cars, Free, Queue, Anew, Count }; }
class cISC4ViewObject3D;
class cIGZBuffer;
class SC43DGridElement;
class cStaticScene;
namespace scene { struct GroundCell; struct StaticReach; class CityBase; }
namespace sc4 { class cSC4CameraControl; class cSC4RenderProperties; }
namespace s3d { class cIS3DModelInstance; }

// ---------------------------------------------------------------------------------------------
// Seams
// ---------------------------------------------------------------------------------------------

// The cSC4RenderProperties values the renderer reads, named after what the renderer does with them. The original reads
// SL::spRenderProperties at each use, so a Graphics Rules or Graphic Options change takes effect where the comments say.
class IRender3DSettings {
public:
    virtual ~IRender3DSettings() = default;
    // kNoPartialBackingStoreCopies: buffer-region writes stay off (read by SetGDriver 0x007c3be0 and on the
    // properties-changed message, DoMessage 0x007cb0b0). Graphics Rules set it for some Radeons.
    virtual bool DisablePartialRegionWrites() const = 0;
    // kUseUpdateRectClipping: SetClipRect (0x007c3c60) does nothing without it.
    virtual bool ClipRectSupported() const = 0;
    // kBackingStoreMaxZoomAll: the backing store is on while the zoom is under it (read at a zoom change, 0x007caa60).
    virtual int BackingStoreMaxZoom() const = 0;
    // kBackingStoreMaxZoomTerrain / BuildingsProps / Flora: the zoom under which a static model of that group goes into
    // the backing store (ModelShouldGoIntoBackingStore 0x007c5540; element flags 0x400 / 0x1800 / 0x2000).
    virtual int BackingStoreMaxZoomTerrain() const = 0;
    virtual int BackingStoreMaxZoomBuildingsProps() const = 0;
    virtual int BackingStoreMaxZoomFlora() const = 0;
    // +0xb8: redraw the static view inside UpdateViewportRect / Draw (0x100764096, 0x1007659f6).
    virtual bool StaticViewRedrawOnViewportChange() const = 0;
    // +0x78: Draw runs the dynamic view pass and the two view-object lists around it (0x100765ec5, 0x100763ac6).
    virtual bool DrawDynamicViewEnabled() const = 0;
    // +0x938: Draw calls DoViewCleanup while a translated update is still pending (0x1007659f6, 0x1007660ee).
    virtual bool ViewCleanupEnabled() const = 0;
    // +0x738: ClearViewport disables lighting for the background pass and restores it afterwards (0x100766d5e).
    virtual bool ClearViewportPreservesLighting() const = 0;
    // +0x438: DoTranslatedViewUpdate rebuilds the draw frustum from the viewport rectangle (0x100763ac6).
    virtual bool TranslatedUpdateRebuildsDrawFrustum() const = 0;
    // +0x5b8: Draw applies the screen-shake offsets (0x1007659f6).
    virtual bool ScreenShakeEnabled() const = 0;
    // The shake drift per frame, read from the inner +0x30 property block at +0x80 / +0x38 (0x1007659f6).
    virtual int ScreenShakeOffsetX() const = 0;
    virtual int ScreenShakeOffsetY() const = 0;
    // +0x548 of the inner +0x30 block: how many frames a queued dirty rectangle keeps the queue alive (0x1007659f6).
    virtual int DirtyRectangleMaxAgeFrames() const = 0;
};
// Everything cSC43DRender reaches outside itself. One host for the whole renderer (the game keeps these as engine
// globals; a fresh port which has not recovered the city / terrain / property system yet supplies them).
namespace sc4 { class cSC43DRender; }
class IRender3DHost {
public:
    virtual ~IRender3DHost() = default;
    // SL::spSC4 vslot 0x218: called by StaticInit to register StaticShutdown (0x10075ff58).
    virtual void RegisterStaticShutdown(bool (*function)(void*), void* context) = 0;
    // SL::spMS2 (cIGZMessageServer2): the camera and city notifications (0x1007602xx, 0x100760dbc).
    virtual cIGZMessageServer2* MessageServer() = 0;
    // SL::spRM property group 0x4a639ef2 -> cISCPropertyHolder (0x100760546).
    virtual sc4::cISCPropertyHolder* RenderPropertyHolder() = 0;
    // new cSC4LightingManager (0x240 bytes) for Init / +0x178 (0x1007602f6). The renderer takes ownership:
    // Shutdown deletes it (the original Releases it and its own Shutdown runs first).
    virtual IS4LightingManager* CreateLightingManager() = 0;
    // The render-property thresholds / capabilities (see IRender3DSettings).
    virtual IRender3DSettings* Settings() = 0;
    // SL::spRenderProperties (+0x88 of the renderer): the tunable set Init copies in (0x1007601e2).
    virtual sc4::cSC4RenderProperties* RenderProperties() = 0;
    // The terrain view's pick (i386 +0x198: QI 0x6771477d vslot 0xc, else the terrain's vslot 0x10): where the ray meets the
    // terrain (with the water surface when `includeWater`). False without a terrain view.
    virtual bool PickTerrainView(const float* origin, const float* direction, float* out, bool includeWater) {
        (void)origin; (void)direction; (void)out; (void)includeWater;
        return false;
    }
    // Port (built-in mods "moderncamera" and "simthread"): the terrain's lowest and highest point. False without a terrain.
    virtual bool TerrainHeights(float& low, float& high) { (void)low; (void)high; return false; }
    // The city's cell counts (i386 +0x19c vslots 0x1c / 0x20, PickTerrainAlways's clip box). False without a city.
    virtual bool CityCellCounts(int& x, int& z) { (void)x; (void)z; return false; }
    // SL::spCity vslots 0x164 / 0x168 (the city's size in metres; DoMessage 0x26d31ec1). False without a city.
    virtual bool CitySize(float& x, float& z) { (void)x; (void)z; return false; }
    // The renderer's terrain (i386 +0x19c, SL::spTerrain taken at 0x26d31ec1): whether there is one, and its vslot 0x38
    // GetAltitudeAtVertex(x, z) (UpdateVisibleTerrainMetrics' boundary walk).
    virtual bool HasTerrain() { return false; }
    virtual float TerrainAltitudeAtVertex(int x, int z) { (void)x; (void)z; return 0.0f; }
    // Port (built-in mod "simthread"), with the city: makes the terrain view ready to be drawn without it. False: it cannot be.
    virtual bool ReadyTerrainForPicture(sc4::cSC43DRender&) { return true; }
    // ... and after a picture drawn with it, while the steps go on: from here on the terrain view goes by the copy, however old, as no picture
    // without the city may read the terrain itself.
    virtual void FollowGroundCopy() {}
    // Before the main thread draws, with the city, a view that no step has brought: a new load's first models, where they are still coming in pieces.
    virtual void FinishViewModels() {}
    // ... and before any picture that it draws with the city: what the model maker has left to walk (sc4/ModelMaker.h, FinishFilterWalk).
    virtual void FinishModelWalks() {}
    // With the city: the old models of a turn are still being taken away in pieces; whether this is one of them.
    virtual bool TurnWaits() { return false; }
    virtual bool ViewModelsIn() { return true; }   // ... whether all models that its picture may show are made
    virtual bool IsOldModel(s3d::cIS3DModelInstance*) { return false; }
    // Without the city, before every picture: what is drawn in it within the rows in view goes by the drawing's own view as it is now.
    virtual void FollowDrawnView(sc4::cSC43DRender&) {}
    // ... and after it, where what lies on the ground (shadows, decals) is to be drawn for that view: 35 ms at the farthest one, if any of it changed.
    virtual void BuildDrawnGround() {}
    // Without the city: the drawing has taken another zoom or rotation from a step, or shows a zoom ahead of it. What shows the view reads it again now.
    virtual void DrawnViewChanged() {}
    // Mod "modernbase", with a terrain view that is ready to be drawn: tells the base the points of the ground that are others than it has.
    virtual void GroundChanges(scene::CityBase&) {}
};
namespace sc4 {
IRender3DHost* Render3DHost();
void SetRender3DHost(IRender3DHost* host);
}

// cIGZGraphicSystem2 (GZ engine, unrecovered). Only the port query and the two graphic ports are used.
class IRender3DGraphicSystem {
public:
    virtual ~IRender3DGraphicSystem() = default;
    virtual bool QueryInterface(std::uint32_t iid, void** out) = 0;          // [0]
    virtual std::uint32_t AddRef() = 0;                                       // [1]
    virtual std::uint32_t Release() = 0;                                      // [2]
    // vslot 0xe8: the two embedded graphic ports (+0x30 / +0x58 of the renderer in the original).
    virtual bool GetGraphicPorts(void** primary, void** secondary) = 0;
    // The screen's buffer (GOG Windows: vslot 0x20 of SL::spGS and of its 0x0073283c view, which the renderer hands its draw
    // context at +0x28): what cSC4TiledScrollingCanvas draws its tiles into. Borrowed.
    virtual cIGZBuffer* GetPrimaryBuffer() { return nullptr; }
    // A new, uninitialized buffer with one reference for the caller (SL::spGS vslot 0xc, Mac i386 0x10).
    virtual bool CreateBuffer(cIGZBuffer** out) { if (out) *out = nullptr; return false; }
};
// SL::spGS as the renderer's classes reach it (null before the application window made its graphics).
IRender3DGraphicSystem* GraphicSystemService();
void SetGraphicSystemService(IRender3DGraphicSystem* system);

// cISC4ViewObject3D (unrecovered): the background / terrain redraw hooks the renderer keeps in its four lists. Only the
// reference protocol and the draw call the viewport update makes are needed (vslot 0x18 of the original object).
class cISC4ViewObject3D : public cIGZUnknown {
public:
    virtual void DrawViewObject(SC4DrawContext& context) = 0;   // [3] +0x18, called at 0x100764096 / 0x100764c54
};

// SC43DGridElement: the SC4GridElement the renderer inserts into the quad grid for one model. The original derives it
// from SC4GridElement (src/sc4/QuadGrid.h) and stores the model at +0x20, the per-model screen bounds at +0x28..+0x3c
// (three 1.0 scale floats, then zeros) and the object flags in the inherited +0xa word (0x8 = static/backing store,
// 0x40 = static, 0x100 = always dynamic, 0x400/0x1800/0x2000 = the zoom-threshold groups).
class SC43DGridElement : public SC4GridElement {
public:
    ~SC43DGridElement() override = default;
    s3d::cIS3DModelInstance* model = nullptr;   // +0x20
    // The element's bounds in the container space the sort keys project (the constructor writes 1, 1, 1, 0, 0, 0, i.e.
    // an empty box until InsertModel fills it). The three pairs are (min, max) of x, y and z.
    float boundsMinX = 1.0f;                    // +0x28
    float boundsMinY = 1.0f;                    // +0x2c
    float boundsMinZ = 1.0f;                    // +0x30
    float boundsMaxX = 0.0f;                    // +0x34
    float boundsMaxY = 0.0f;                    // +0x38
    float boundsMaxZ = 0.0f;                    // +0x3c
    // Port (built-in mod "moderncamera"): the element's place in the order of the last grid built at a table pitch
    // (ReplaceQuadGrid), where elements put in or moved since come after; a grid rebuilt from a tilted one takes it up again.
    std::uint32_t order = 0;
    std::uint32_t mover = 0;   // port (built-in mod "simthread"): the model's place in the renderer's cMoverScene, plus one
    std::uint32_t thing = 0;   // port (the same mod): its number in the renderer's cStaticScene, plus one
    cS3DBoundingBox Box() const { return {{boundsMinX, boundsMinY, boundsMinZ}, {boundsMaxX, boundsMaxY, boundsMaxZ}}; }
};

// cSC4ModelSortElement: the 16-byte record the static / dynamic passes sort (0x10076a60c is its vector's slow path).
// The key is a 32-bit fixed-point depth built by the viewport Z projection plus the model's own sort value; the passes
// sort it with their own quicksort (front-to-back for the first list, back-to-front for the other two).
struct cSC4ModelSortElement {
    s3d::cIS3DModelInstance* model = nullptr;   // +0
    std::uint32_t key = 0;                      // +8
};
static_assert(sizeof(cSC4ModelSortElement) == 16, "the original record is 16 bytes");
// The draw lists' sort (Render3D.cpp): front to back by greater key, else back to front by smaller key.
namespace sc4 { void SortModelList(cSC4ModelSortElement* list, int count, bool frontToBack); }

// ---------------------------------------------------------------------------------------------
// cISC43DRender: the base interface, vtable slots 3..74 of the binary (slots 0..2 are cIGZUnknown).
// ---------------------------------------------------------------------------------------------
class cISC43DRender : public cIGZUnknown {
public:
    // Which update the renderer is asked to do. Only the values this port uses are named; the rest are plain ints in
    // the binary (the enumeration was not exported).
    enum ViewUpdateReason : std::uint32_t {
        kViewUpdateNone = 0,                // Draw clears the reason before it returns
        kViewUpdateTranslated = 3,          // AttemptTranslatedViewUpdate's fallback (0x1007658be)
        kViewUpdateDirtyRectOverflow = 4,   // AddDirtyRectangleInternal falls back to a full update
        kViewUpdateDirtyRectMerged = 6,     // a dirty rectangle absorbed another one
        kViewUpdateDirtyRectPartial = 7,    // ProcessDirtyRectangleQueue, kind >= 2
        kViewUpdateDirtyRectModel = 8,      // ProcessDirtyRectangleQueue kind 1 / DoSingleModelStaticDrawAddition
        kViewUpdateViewCleanup = 9,         // DoViewCleanup's trickle band
        kViewUpdateForceFullRedraw = 10,    // ForceFullRedraw (0x1007658ae)
    };
    // The frustum IsModelVisible tests against: 2 = the view frustum, anything else = the draw frustum.
    enum FrustumType : int { kFrustumDraw = 0, kFrustumView = 2 };

    virtual bool Init() = 0;                                                          // [3]  +0x18
    virtual bool Shutdown() = 0;                                                      // [4]  +0x20
    virtual void SetMapScaleFactor(int factor) = 0;                                   // [5]  +0x28
    virtual void SetGraphicSystem(IRender3DGraphicSystem* system) = 0;                // [6]  +0x30
    virtual void SetGDriver(gd::cIGZGDriver* driver) = 0;                             // [7]  +0x38
    virtual SC4ViewUtilities* GetViewUtilities() const = 0;                           // [8]  +0x40
    virtual IS4LightingManager* GetLightingManager() const = 0;                       // [9]  +0x48
    virtual SC4DrawContext* GetDrawContext() const = 0;                               // [10] +0x50
    virtual void GetViewportSize(std::uint32_t& width, std::uint32_t& height) const = 0;   // [11] +0x58
    virtual void SetViewportSize(std::uint32_t width, std::uint32_t height) = 0;      // [12] +0x60
    virtual void SetSubpixelImageBias(float x, float y) = 0;                          // [13] +0x68
    virtual s3d::cS3DCamera* GetCamera() = 0;                                         // [14] +0x70
    virtual void SetCamera(s3d::cS3DCamera* camera) = 0;                              // [15] +0x78
    virtual sc4::cSC4CameraControl* GetCameraControl() = 0;                           // [16] +0x80
    virtual void SetCameraControl(sc4::cSC4CameraControl* control) = 0;               // [17] +0x88
    virtual const float* GetProjectionMatrixEntries() const = 0;                      // [18] +0x90
    virtual const float* GetViewMatrixEntries() const = 0;                            // [19] +0x98
    virtual void ForceFullRedraw() = 0;                                               // [20] +0xa0
    virtual void Draw() = 0;                                                          // [21] +0xa8
    virtual bool TakeSnapshot(cIGZBuffer** out, bool a) = 0;                          // [22] +0xb0
    virtual bool TakeSnapshot(cIGZString& path, bool a) = 0;                          // [23] +0xb8
    virtual void Set3DCameraView() = 0;                                               // [24] +0xc0
    virtual void Set2DCameraView() = 0;                                               // [25] +0xc8
    virtual void SetUICameraView() = 0;                                               // [26] +0xd0
    virtual bool IsModelInserted(s3d::cIS3DModelInstance* model) = 0;                 // [27] +0xd8
    virtual bool InsertModel(s3d::cIS3DModelInstance* model) = 0;                     // [28] +0xe0
    virtual bool RemoveModel(s3d::cIS3DModelInstance* model) = 0;                     // [29] +0xe8
    virtual bool MoveModel(s3d::cIS3DModelInstance* model) = 0;                       // [30] +0xf0
    virtual bool ChangeModel(s3d::cIS3DModelInstance* model, int change) = 0;         // [31] +0xf8
    virtual bool AddViewObject(cISC4ViewObject3D* object, int list, std::uint32_t priority) = 0;   // [32] +0x100
    virtual bool RemoveViewObject(cISC4ViewObject3D* object) = 0;                     // [33] +0x108
    virtual bool FindViewObject(cISC4ViewObject3D* object) const = 0;                 // [34] +0x110
    virtual void SetZoom(int zoom) = 0;                                               // [35] +0x118
    virtual void ZoomIn() = 0;                                                        // [36] +0x120
    virtual void ZoomOut() = 0;                                                       // [37] +0x128
    virtual void SetRotation(int rotation) = 0;                                       // [38] +0x130
    virtual void RotateLeft() = 0;                                                    // [39] +0x138
    virtual void RotateRight() = 0;                                                   // [40] +0x140
    virtual void SetZoomAndRotation(int zoom, int rotation) = 0;                      // [41] +0x148
    virtual std::uint32_t StartScreenShake(float amplitude, float duration) = 0;      // [42] +0x150
    virtual std::uint32_t StartScreenShake(const cSC4ShakeDescription& description,
                                  const cS3DVector2* position) = 0;                     // [43] +0x158
    virtual void StopScreenShake(std::uint32_t serial) = 0;                           // [44] +0x160
    virtual void GetShakeOffsets(float& x, float& y) = 0;                             // [45] +0x168
    virtual void SetViewportClearColor(const float* color) = 0;                       // [46] +0x170
    virtual void ClearViewport(bool clearDepth) = 0;                                  // [47] +0x178
    virtual void ClearViewportWithSolidColor(const float* color, bool a, bool b) = 0; // [48] +0x180
    virtual void DrawViewportRectangle(const cRZRect& rect, const float* color, bool a, bool b) = 0;   // [49] +0x188
    virtual void DrawTexturedViewportRectangle(const cRZRect& rect, std::uint32_t texture, float alpha,
                                               bool a, bool b) = 0;                   // [50] +0x190
    virtual void EnableBackgroundPicture(bool enable) = 0;                            // [51] +0x198
    virtual cIGZBuffer* GetBackgroundPicture(bool* visible) const = 0;                // [52] +0x1a0
    virtual bool SetBackgroundPicture(cIGZBuffer* buffer, bool visible) = 0;          // [53] +0x1a8
    virtual bool SetBackgroundPicture(std::uint32_t texture, int width, int height, bool visible) = 0;   // [54] +0x1b0
    virtual void EnableTransparentBackground(bool enable) = 0;                        // [55] +0x1b8
    virtual bool GetBackingStoreEnabled() = 0;                                        // [56] +0x1c0
    virtual void SetBackingStoreEnabled(bool enable) = 0;                             // [57] +0x1c8
    virtual bool BorrowRenderSystem() = 0;                                            // [58] +0x1d0
    virtual bool ReturnRenderSystem() = 0;                                            // [59] +0x1d8
    virtual bool PickTerrain(const float* origin, const float* direction, float* out, bool a, bool b) = 0;  // [60]
    virtual bool PickTerrain(int x, int y, float* out, bool a, bool b) = 0;           // [61] +0x1e8
    virtual bool PickTerrainAlways(const float* origin, const float* direction, float* out, bool a) = 0;    // [62]
    virtual bool PickTerrainAlways(int x, int y, float* out, bool a) = 0;             // [63] +0x1f8
    virtual bool Pick(int x, int y, sc4::cISC4OccupantFilter* filter, s3d::cIS3DModelInstance*& out) = 0;       // [64]
    virtual bool Pick(int x, int y, const float* origin, const float* direction,
                      sc4::cISC4OccupantFilter* filter, s3d::cIS3DModelInstance*& out) = 0;   // [65] +0x208
    virtual bool GetModelsInVolume(const cS3DBoundingBox& box, s3d::cIS3DModelInstance** out,
                                   std::uint32_t& capacity) = 0;                      // [66] +0x210
    virtual bool IsModelVisible(s3d::cIS3DModelInstance* model, FrustumType frustum) = 0;   // [67] +0x218
    virtual bool IsModelVisible(SC43DGridElement* element, FrustumType frustum) = 0;  // [68] +0x220
    virtual bool GetViewFogEnabled() const = 0;                                       // [69] +0x228
    virtual bool SetViewFogEnabled(bool enable) = 0;                                  // [70] +0x230
    virtual bool GetLightingEnabled() const = 0;                                      // [71] +0x238
    virtual bool SetLightingEnabled(bool enable) = 0;                                 // [72] +0x240
    virtual void GetStatsString1(cIGZString& out) = 0;                                // [73] +0x248
    virtual void GetStatsString2(cIGZString& out) = 0;                                // [74] +0x250
};

// ---------------------------------------------------------------------------------------------
// cSC43DRender
// ---------------------------------------------------------------------------------------------
namespace sc4 {

class cSC43DRender final : public cISC43DRender,
                           public cIGZMessageTarget2,
                           public cIGZSerializable,
                           public platform::MainSide,
                           public platform::ListenerNeeds {
public:
    // Port (built-in mod "simthread"): a zoom and a rotation that a step makes are heard in it, and a terrain redraw, which is only a
    // place for the next picture that the city's side keeps (redraws_), while the statics have a scene. The rest moves or rebuilds the view.
    Need Needs(cIGZMessage2* message) const override;

    // The view utilities reach the camera through their host pointer (+8); the original stores the renderer itself
    // and calls its vslot 0x70. The port keeps the renderer's three base vtables (primary / message target /
    // serializable) exactly as the binary has them, so the one-method host is a small adapter instead.
    struct ViewUtilitiesCameraHost final : IViewUtilitiesHost {
        cSC43DRender* owner = nullptr;
        bool pictures = false;                    // port: the camera of a picture whose static view is drawn without the city
        bool Drawing() const override { return pictures; }
        s3d::cS3DCamera* GetCamera() override { return !owner ? nullptr : pictures ? &owner->pictureCamera_ : owner->camera_; }
    };

    // What one entry of a view-object list holds: the object (referenced) and its priority.
    struct ViewObjectInfo {
        cISC4ViewObject3D* object = nullptr;   // +8
        std::uint32_t priority = 0;            // +0x10
    };
    // One queued model change (+0x2c0, stride 0x38 in the original). `change` is the original byte: 0 insert,
    // 1 remove, 2 move, 3/4 change, 5 flags. The box at +0x1c is the element's box when the change was queued (an
    // empty box 1,1,1,0,0,0 for the changes that do not carry one); the move drain unions it with the new box.
    struct ModelChangeQueueItem {
        s3d::cIS3DModelInstance* model = nullptr;   // +0x00
        std::uint8_t change = 0;                    // +0x08
        // +0x09..+0x1b: never read. The original writes the stale stack words at +0x10 / +0x18 here (see the
        // disassembly of 0x100761ff6); the port keeps them zero.
        std::uint8_t reserved[0x13] = {};
        float boundsMin[3] = {1.0f, 1.0f, 1.0f};    // +0x1c
        float boundsMax[3] = {0.0f, 0.0f, 0.0f};    // +0x28
    };
    static_assert(sizeof(ModelChangeQueueItem) == 0x38, "the original queue item is 0x38 bytes");
    // One queued dirty rectangle (+0x2e0). `kind` is the original's +0x14 word.
    struct DirtyRectangleQueueItem {
        int kind = 0;                 // +0x14
        cRZRect rect;                 // +0x18
        s3d::cIS3DModelInstance* model = nullptr;   // +0x28 (referenced)
        std::uint32_t thing = 0;      // port: in its place once a picture is drawn without the city, its number plus one
        std::uint32_t stamp = 0;      // +0x10
    };
    // One running screen shake (+0x360 list node, 0x70 bytes in the original).
    // One running screen shake (render3d.md 10.1; PC node 0x48 bytes).
    struct cSC4Shake {
        float startTime = 0;                 // +0x08 the shake clock when it started
        float phase = 0;                     // +0x0c how far the pattern has been walked
        bool positioned = false;             // +0x10
        float positionX = 0;                 // +0x14 world x
        float positionZ = 0;                 // +0x18 world z
        cSC4ShakeDescription description;    // +0x1c
        std::uint32_t handle = 0;            // +0x44
    };

    cSC43DRender();     // @ 0x10075f4fe (C1 alias @ 0x10075f3a8)
    ~cSC43DRender();    // @ 0x10075faec (deleting @ 0x10075fdde)

    // cIGZUnknown (three independent reference counts, as in the original)
    bool QueryInterface(std::uint32_t iid, void** out) override;   // @ 0x10075feee
    std::uint32_t AddRef() override;                                // @ 0x10075fe0c
    std::uint32_t Release() override;                               // @ 0x10075fe36

    // Static driver / class plumbing
    static bool StaticInit(void* context);                          // @ 0x10075ff58
    static bool StaticShutdown(void* context);                      // @ 0x10075ff8c
    static void StaticSetGDriver(gd::cIGZGDriver* driver);          // @ 0x1007614c6

    // cISC43DRender
    bool Init() override;                                           // @ 0x10076002a
    bool Shutdown() override;                                       // @ 0x100760dbc
    void SetMapScaleFactor(int factor) override;                    // @ 0x10076a176
    void SetGraphicSystem(IRender3DGraphicSystem* system) override;  // @ 0x100761392 (partial)
    void SetGDriver(gd::cIGZGDriver* driver) override;              // @ 0x10076143c
    SC4ViewUtilities* GetViewUtilities() const override;            // @ 0x10076a182
    IS4LightingManager* GetLightingManager() const override;        // @ 0x1007615b6
    SC4DrawContext* GetDrawContext() const override;                // @ 0x10076a190
    void GetViewportSize(std::uint32_t& width, std::uint32_t& height) const override;   // @ 0x1007615c4
    void SetViewportSize(std::uint32_t width, std::uint32_t height) override;           // @ 0x1007615da
    void SetSubpixelImageBias(float x, float y) override;           // @ 0x1007615f8
    s3d::cS3DCamera* GetCamera() override;                          // @ 0x10076a19e
    void SetCamera(s3d::cS3DCamera* camera) override;               // @ 0x100761720
    cSC4CameraControl* GetCameraControl() override;                 // @ 0x10076a1ac
    void SetCameraControl(cSC4CameraControl* control) override;     // @ 0x1007617b0
    const float* GetProjectionMatrixEntries() const override;       // @ 0x10076a1ba
    const float* GetViewMatrixEntries() const override;             // @ 0x10076a1c2
    void ForceFullRedraw() override;                                // @ 0x1007658ae
    void Draw() override;                                           // @ 0x1007659f6
    bool TakeSnapshot(cIGZBuffer** out, bool a) override;           // @ 0x100769718 (PARTIAL)
    bool TakeSnapshot(cIGZString& path, bool a) override;           // @ 0x100769760 (PARTIAL)
    void Set3DCameraView() override;                                // @ 0x100766a22
    void Set2DCameraView() override;                                // @ 0x100766a6a
    void SetUICameraView() override;                                // @ 0x100766aa0
    bool IsModelInserted(s3d::cIS3DModelInstance* model) override;  // @ 0x10076180e
    bool InsertModel(s3d::cIS3DModelInstance* model) override;      // @ 0x100761e58
    bool RemoveModel(s3d::cIS3DModelInstance* model) override;      // @ 0x100762628
    bool MoveModel(s3d::cIS3DModelInstance* model) override;        // @ 0x10076279c
    bool ChangeModel(s3d::cIS3DModelInstance* model, int change) override;   // @ 0x100762968
    bool AddViewObject(cISC4ViewObject3D* object, int list, std::uint32_t priority) override;   // @ 0x1007693d0
    bool RemoveViewObject(cISC4ViewObject3D* object) override;      // @ 0x100769450
    bool FindViewObject(cISC4ViewObject3D* object) const override;  // @ 0x100769508
    void SetZoom(int zoom) override;                                // @ 0x100768e2e
    void ZoomIn() override;                                         // @ 0x100768e44
    void ZoomOut() override;                                        // @ 0x100768e56
    void SetRotation(int rotation) override;                        // @ 0x100768e68
    void RotateLeft() override;                                     // @ 0x100768e7a
    void RotateRight() override;                                    // @ 0x100768e8c
    void SetZoomAndRotation(int zoom, int rotation) override;       // @ 0x100768e9e
    std::uint32_t StartScreenShake(float amplitude, float duration) override;              // @ 0x100768eb0 (PC 0x007C6BC0)
    std::uint32_t StartScreenShake(const cSC4ShakeDescription& description, const cS3DVector2* position) override;  // @ 0x100769064
    void StopScreenShake(std::uint32_t serial) override;            // @ 0x10076929a
    void GetShakeOffsets(float& x, float& y) override;              // @ 0x10076937e
    void SetViewportClearColor(const float* color) override;        // @ 0x1007693a0
    void ClearViewport(bool clearDepth) override;                   // @ 0x100766d5e
    void ClearViewportWithSolidColor(const float* color, bool a, bool b) override;   // @ 0x100767716
    void DrawViewportRectangle(const cRZRect& rect, const float* color, bool a, bool b) override;   // @ 0x1007677da
    void DrawTexturedViewportRectangle(const cRZRect& rect, std::uint32_t texture, float alpha,
                                       bool a, bool b) override;    // @ 0x1007695a2
    void EnableBackgroundPicture(bool enable) override;             // @ 0x1007697f6
    cIGZBuffer* GetBackgroundPicture(bool* visible) const override;  // @ 0x100769804
    bool SetBackgroundPicture(cIGZBuffer* buffer, bool visible) override;   // @ 0x10076981e (PARTIAL)
    bool SetBackgroundPicture(std::uint32_t texture, int width, int height, bool visible) override;   // @ 0x10076990a
    void EnableTransparentBackground(bool enable) override;         // @ 0x100769996
    bool GetBackingStoreEnabled() override;                         // @ 0x1007699a4
    void SetBackingStoreEnabled(bool enable) override;              // @ 0x1007699b0
    void UpdateBackingStoreForZoom(int zoom);                       // the store is on under kBackingStoreMaxZoomAll
    bool BorrowRenderSystem() override;                             // @ 0x100769ff6
    bool ReturnRenderSystem() override;                             // @ 0x10076a006
    bool PickTerrain(const float* origin, const float* direction, float* out, bool a, bool b) override;   // [60] @ 0x0050498a (i386)
    bool PickTerrain(int x, int y, float* out, bool a, bool b) override;    // [61] @ 0x00504360 (i386)
    bool PickTerrainAlways(const float* origin, const float* direction, float* out, bool a) override;     // [62] @ 0x0050679c (i386)
    bool PickTerrainAlways(int x, int y, float* out, bool a) override;      // [63] @ 0x005042b6 (i386)
    bool Pick(int x, int y, cISC4OccupantFilter* filter, s3d::cIS3DModelInstance*& out) override;        // [64] PARTIAL
    bool Pick(int x, int y, const float* origin, const float* direction, cISC4OccupantFilter* filter,
              s3d::cIS3DModelInstance*& out) override;              // [65] PARTIAL
    bool GetModelsInVolume(const cS3DBoundingBox& box, s3d::cIS3DModelInstance** out,
                           std::uint32_t& capacity) override;       // @ 0x100768d5c
    bool IsModelVisible(s3d::cIS3DModelInstance* model, FrustumType frustum) override;   // @ 0x100768d64
    bool IsModelVisible(SC43DGridElement* element, FrustumType frustum) override;        // @ 0x100768dca
    bool GetViewFogEnabled() const override;                        // @ 0x100769bce
    bool SetViewFogEnabled(bool enable) override;                   // @ 0x100769bda
    bool GetLightingEnabled() const override;                       // @ 0x100769c02
    bool SetLightingEnabled(bool enable) override;                  // @ 0x100769c0e
    void GetStatsString1(cIGZString& out) override;                 // @ 0x10076a084
    void GetStatsString2(cIGZString& out) override;                 // @ 0x10076a0f2

    // cIGZMessageTarget2
    bool DoMessage(cIGZMessage2* message) override;                 // @ 0x100762b36 (PARTIAL)

    // cIGZSerializable
    bool Write(cIGZOStream& stream) const override;                 // @ 0x1007611e2
    bool Read(cIGZIStream& stream) override;                        // @ 0x1007612a2
    std::uint32_t GetGZCLSID() const override;                      // @ 0x10076a1ca


    // ---- non-virtual services -------------------------------------------------------------------
    static bool HasBackingStore();                                  // @ 0x1007699d8
    static bool CreateBackingStore();                               // @ 0x1007699ee
    // The original's file-scope _g_MacJustZoomed: the zoom path sets it, Draw's first SaveBackingStore consumes it
    // (0x1007641b4). Nothing in the recovered code writes it yet.
    static void SetMacJustZoomed(bool zoomed) { mbMacJustZoomed = zoomed; }
    static bool MacJustZoomed() { return mbMacJustZoomed; }
    void ClearViewObjectList(std::list<ViewObjectInfo>& list);      // @ 0x10075f4ce
    void InsertIntoViewObjectList(std::list<ViewObjectInfo>& list, cISC4ViewObject3D* object,
                                  std::uint32_t priority);          // @ 0x10075f3e6
    bool RemoveFromViewObjectList(std::list<ViewObjectInfo>& list, cISC4ViewObject3D* object);   // @ 0x10075f474
    void ClearModelChangeQueue();                                   // @ 0x10076113a
    void ClearDirtyRectangleQueue();                                // @ 0x100763a56
    void DoFullViewUpdate(ViewUpdateReason reason);                 // @ 0x1007625c0
    void ReadProperties();                                          // @ 0x100760546
    SC4QuadGrid* CreateQuadGrid();                                  // @ 0x1007604c2
    void UpdateViewportRect(const cRZRect& rect);                   // @ 0x100764096
    void TurnOnLighting(bool enable);                               // @ 0x100764062
    // port: at once, in the frame that hears of it: as if it had waited for longer than any place does (DirtyIsDue)
    void RedrawPlace(const cS3DBoundingBox& box) { QueueDirtyRectangleForBox(kViewUpdateDirtyRectPartial, box.min, box.max, nullptr, 1000); }
    void AddDirtyRectangle(int kind, const cRZRect& rect, s3d::cIS3DModelInstance* model, int extra, std::uint32_t thing = 0);   // @ 0x100769c44
    void DoViewTranslationChange3();                                // @ i386 0x00504c0c
    // The view's centre on the terrain, its reach and the visible terrain rectangle, kept in the view utilities.
    void UpdateVisibleTerrainMetrics();                             // @ i386 0x00504d28
    void AddDirtyRectangleInternal(int kind, const cRZRect& rect, s3d::cIS3DModelInstance* model, int extra, std::uint32_t thing = 0);   // @ 0x100769cca
    bool AttemptTranslatedViewUpdate(int dx, int dy);               // @ 0x1007658be
    void SetClipRect(const cRZRect& rect);                          // @ 0x10076160e
    void UnsetClipRect();                                           // @ 0x1007616de

    // ---- the per-frame draw pass (the 13 functions of RENDER3D-1) --------------------------------
    void DrawStaticView();                                          // @ 0x100764c54
    void DrawDynamicView();                                         // @ 0x100764240
    bool DrawMovingView(bool settlesShake = false);                 // port: it and the view objects before and after it
    bool DrawKept();                                                // port: the last picture again, without the city
    // Port (built-in mod "simthread"), with the city. StepContext: the view as the last picture with the city drew it, for a picture
    // that the simulation thread makes; null: none is wanted. It makes the ground's packet first, then PublishPicture the static view's
    // and the moving view's: once that last one is there, all are. A part that is not whole makes no picture: it is told again with a next step.
    SC4DrawContext* StepContext();
    void PublishPicture();
    void SetStepCameraView(SC4DrawContext& context, bool flat);   // Set2DCameraView (flat) and Set3DCameraView for a view object in that picture
    // A picture with the city writes the moving view down: what an object sets goes on the tape, with a copy of the camera. The renderer's cameras and
    // cameraView_ and viewState_, which tell what the driver has, stay.
    bool RecordsView() const { return recordContext_ && drawContext_ == recordContext_.get(); }
    // The main thread, with or without the city: DrawKept will do for the next picture.
    bool PictureKept() const;
    bool WantsCity() const;   // ... a debugging switch: every picture is drawn from the city itself
    // ... without the city, before it draws: a whole picture is asked for while PictureKept is false. True: there is none to draw: what is on the
    // screen stays, under the windows, until a step's comes.
    bool AsksWhole();
    // Main thread, no picture under way: the driver has made the store anew (cHostGDriver::ApplyAntiAliasing), and it is empty. Every kept picture is given up, the
    // second and the far ones with it.
    void StoreIsNew();
    static void FollowStore();
    // ... without the city, before it draws: true: a step's picture is there, and the next DrawKept takes it. The ground's packet is
    // taken by the caller, before, and only then.
    bool TakesStep();
    void SettleShake();                                             // port: Draw's tail, the next picture's shake
    void DoSingleModelStaticDrawAddition(s3d::cIS3DModelInstance* model, const cRZRect& rect, std::uint32_t thing = 0);   // @ 0x1007650d0
    void DoTranslatedViewUpdate(int dx, int dy);                    // @ 0x100763ac6
    void DoPartialViewUpdate(const cRZRect& rect, ViewUpdateReason reason);   // @ 0x100764a6c
    void DoViewCleanup() { if (ViewCleanupDue()) CleanViewBand(); }   // @ 0x1007660ee, in two parts
    bool ViewCleanupDue();
    void CleanViewBand();
    gd::IViewEffects* ViewEffects();                                // Port: the driver's, or none
    void BeginScene();
    void ApplyViewEffects();                                        // Port (phase 21): the built-in visual effects over the view
    void ProcessDirtyRectangleQueue();                              // @ 0x1007661ba
    void GetVisibleContainerRect(SC4RectFloat& out, FrustumType frustum);        // @ 0x100765194
    void GetViewFrustumContainerRect(SC4RectFloat& out);            // @ 0x100766b22
    void ContainerRectOf(const SC4ViewUtilities& view, const float* containerY, float x, float y, SC4RectFloat& out) const;
    void GetDrawFrustumContainerRect(SC4RectFloat& out);            // @ 0x100766c30
    void GetViewportRayContainerRect(int x, int y, SC4RectFloat& out);   // @ 0x1007679b4
    bool SaveBackingStore();                                        // @ 0x1007641b4
    bool SaveBackingStore(int x, int y, int width, int height);     // @ 0x100764aec
    bool RestoreBackingStore() { return RestoreShaken(shakeX_, shakeY_); }   // @ 0x10076605c
    bool RestoreShaken(int shakeX, int shakeY);   // port: also for a picture that is drawn again
    bool RestoreBackingStore(int dstX, int dstY, int width, int height, int srcX, int srcY);   // @ 0x100769b1c
    void RestoreUnmovedBackingStore();                              // port: the stored view where it was
    void SetShakeOffsets();                                         // @ 0x1007663a8
    // SetShakeOffsets' work at the shake clock reading `now` (the tests drive it with fixed readings).
    void SetShakeOffsetsAt(float now);

    // ---- the model change queue and the quad grid (RENDER3D-2) ----------------------------------
    void ProcessModelChangeQueue();                                 // @ 0x100761896
    // Port (built-in mod "simthread"): works the queue off now, on the city's owner, where the steps keep the picture: what it takes out is in
    // no pick from here on. Else it stays, for the next picture with the city.
    void RemoveBeforePick() {
        if (StepsStatics() && !modelChanges_.empty()) ProcessModelChangeQueue();
    }
    // (float const*, float const*, SC4Rect<float>&, int): the world box -> container-space rectangle of one element,
    // for the camera rotation (the original's 4th argument is the rotation, read from the view utilities).
    void WorldToContainerRect(const float* boxMin, const float* boxMax, SC4RectFloat& out, int rotation);   // @ 0x1007620c4
    void UpdateGridElementObjectFlags(s3d::cIS3DModelInstance* model, SC43DGridElement* element);   // @ 0x100762458
    bool ModelShouldGoIntoBackingStore(const SC43DGridElement* element);   // @ 0x100762538
    bool MoveGridElement(SC43DGridElement* element, s3d::cIS3DModelInstance* model);   // @ 0x1007628d6
    // (int oldZoom, int oldRotation, int newZoom, int newRotation): rebuilds the grid when either changed. The
    // original's 4th argument is the new rotation, not a city coordinate (0x1007657c6 passes it to
    // WorldToContainerRect).
    // staticFlags: ReevaluateBackingStoreObjectFlags follows. True: a refill in place has set the elements' static flags on its way, so
    // that one is left its quadrants' marks only (flagsSet).
    bool RebuildQuadGrid(int oldZoom, int oldRotation, int newZoom, int newRotation, bool staticFlags = false);   // @ 0x100765592
    void ReplaceQuadGrid(int rotation);   // RebuildQuadGrid's body: every element placed again in a fresh grid
    void ReorderQuadGrid(int rotation, bool staticFlags);   // port (built-in mods "simthread", "moderncamera"): the same, made in place: the elements stay
    // Port (built-in mod "moderncamera"): fits a status icon's rotation to the pitch; true when it was written.
    bool OrientIcon(s3d::cIS3DModelInstance* model, int rotation);
    // port (512x512 tiles): a city larger than 4096 m gets a container (grid and fixed-view offsets) that many times
    // larger, with the same 32-unit cells; retail cities keep the original's 8192-unit container
    void FitContainerToCity(float sizeX, float sizeZ);
    void SetFixedViewToContainerOffsets();
    void ReevaluateBackingStoreObjectFlags(bool flagsSet = false);   // @ 0x1007657c6
    void ReevaluateStaticFlag(SC43DGridElement* element);            // its body for one element,
    void SetStaticFlag(SC43DGridElement* element, bool goesIn);      // and what it does with the answer
    // The two camera-change notifications the zoom / rotation message handler calls (DoMessage is still PARTIAL):
    // (oldZoom, oldRotation, newZoom, newRotation), each ignoring the axis that did not change.
    void DoViewRotationChange2(int oldZoom, int oldRotation, int newZoom, int newRotation);   // @ 0x10076385e
    void DoViewZoomChange3(int oldZoom, int oldRotation, int newZoom, int newRotation);       // @ 0x100763936
    // Port (built-in mod "moderncamera"): the camera's pitch differs from the one the grid's cells were projected with.
    void DoViewPitchChange();
    bool PitchTurned() const;   // ... it does, or the mod went off over a grid in a tilted one's order. With the city

    // ---- inspection for the tests / the host ----------------------------------------------------
    bool IsInitialized() const { return initialized_; }
    bool RenderSystemBorrowed() const { return renderSystemBorrowed_; }
    bool PartialWritesAllowed() const { return partialWritesAllowed_; }
    bool BackingStoreValid() const { return backingStoreValid_; }
    bool BackgroundPictureEnabled() const { return backgroundPictureEnabled_; }
    bool BackgroundPictureVisible() const { return backgroundPictureVisible_; }
    bool TransparentBackground() const { return transparentBackground_; }
    std::uint32_t BackgroundTexture() const { return backgroundTexture_; }
    int BackgroundTextureWidth() const { return backgroundTextureWidth_; }
    int BackgroundTextureHeight() const { return backgroundTextureHeight_; }
    int MapScaleFactor() const { return mapScaleFactor_; }
    int CameraView() const { return cameraView_; }
    const float* ViewportClearColor() const { return viewportClearColor_; }
    bool ViewportClearColorValid() const { return viewportClearColorValid_; }
    const std::list<ViewObjectInfo>& ViewObjects(int list) const { return viewObjectLists_[list]; }
    const std::vector<ModelChangeQueueItem>& ModelChanges() const { return modelChanges_; }
    const std::list<DirtyRectangleQueueItem>& DirtyRectangles() const { return dirtyRectangles_; }
    std::size_t DirtyRectangleCount() const { return dirtyRectangles_.size(); }
    int DirtyRectangleAccumulatedArea() const { return dirtyAccumulatedArea_; }
    int DirtyRectangleMaxArea() const { return dirtyMaxArea_; }
    std::size_t ShakeCount() const { return shakes_.size(); }
    SC4QuadGrid* QuadGrid() const { return quadGrid_; }
    // Port (built-in mod "simthread", sc4/MoverScene.h): the dynamic view and the view objects around it are drawn from a copy,
    // without the city lock where the picture allows it. Null (the mod off): every model draws itself.
    void EnableMovers(IMoverModels& models);
    cMoverScene* Movers() const { return movers_.get(); }
    cStaticScene* Statics() const { return statics_.get(); }   // the static view's, with it
    // Port (built-in mod "modernbase", render/scene/CityBase.h): the two farthest zooms' static view stays on the card. After EnableMovers, if
    // that is called at all. It stays off where the driver has nothing of the kind.
    void EnableBase(IMoverModels& models);
    scene::CityBase* Base();
    static inline bool baseRests = false;               // dev, the script's word g2base: the static view is drawn as ever, while the base hears all changes
    struct BaseWork { unsigned draws = 0; std::size_t written = 0; double updateMs = 0.0, drawMs = 0.0; } baseWork;   // for it: since it was last emptied
    static inline void (*pictureMark)(const char* part) = nullptr;   // for it: up to here a picture has been drawn
    static void MarkPicture(const char* part) { if (pictureMark) pictureMark(part); }
    static inline bool sceneCheck = std::getenv("SC4_SCENECHECK") != nullptr;   // =1: the scenes' lists against the original walks'
    void SetSceneLight(scene::GroundDrawing* ground) {   // null: the manager is asked, and no picture that needs that light is drawn again
        if (drawContext_) drawContext_->SetSceneLight(ground);
        ground_ = ground;
        if (ground) return;
        turnView_ = kept_ = stepsStatics_ = takesStep_ = asksWhole_ = false;
        platform::PictureTaken(false);
    }
    // A model whose look changed without a change for the renderer: today's picture shows it when something else redraws the place.
    void SceneModelChanged(s3d::cIS3DModelInstance* model);
    SC4ViewUtilities* DrawnView() { return GetViewUtilities(); }   // for the static view's draw
    // The drawing has a view of its own (built-in mod "simthread"), and GetViewUtilities, GetCamera and GetCameraControl give it to the main
    // thread while that has not the city: the picture and the windows over it go by it. It scrolls without the city. A zoom or a rotation
    // is asked for and made by the next step; the view that it had stays, with its picture, until that step's whole picture of the new
    // one is taken. Every other move is made with the city, and comes to it from there.
    void LeaveView();                                   // with the city: the main thread is about to give it back
    bool KeepsPictures() const;                         // that can be drawn again without the city; else (a debugging switch) each one has it
    // The end of a load, with the city: the next step makes the first picture, whole, as it does one of a view that was asked for, and until the
    // drawing takes that there is nothing to draw (AwaitsStep). False: no step can (a debugging switch, no lighting yet).
    bool AwaitStep(scene::GroundDrawing& ground);
    int PictureReach() const;   // how far from the view's middle its next picture may look, in cells, wherever it has scrolled to when it is shown (not what StepReach adds for a tilt)
    PictureOutline Outline() const;   // which cells a picture of the view as it is shows (sc4/ModelBackgroundLoader.h)
    bool RestWaits() const;     // the city's side: a part of the static view that the first picture of a view does not look at is not sent yet
    void SendRest(double ms, std::size_t most = ~std::size_t{0});   // a piece of it: so long, and so many things and lists, at most
    bool AwaitsStep() const { return awaitsStep_ && stepsStatics_ && turnView_; }   // (a picture with the city, or the city's end, ends it)
    bool ScrollsFreely() const;                         // main thread, for the next
    bool ScrollView(float angle, float distance);       // ScrollByViewportAngle
    void LookFreely(const cS3DVector3& target);         // SetViewTargetPosition, the same way (a test script's `look`)
    bool ViewWaits(bool scroll = true);                 // what was asked of the view is not the city's yet, or not the picture's
    bool ViewIsAsked() { return mail_.See().Asked() || cityView_ != shownView_; }   // another view than the picture's
    bool ShowsCityView() const { return cityView_ == shownView_ && !held_; }   // the picture's zoom and rotation are the city's, and it is where the view is
    SC4ViewUtilities* ViewUtilitiesOf(const cSC4CameraControl* control) { return control && control == drawnControl_.get() ? &drawnView_ : viewUtilities_; }
    void TakeCameraMail();                              // the city's side: before what goes by the camera
    // Where the caller's view is on the screen (cSC4CameraControl::LevelOffset), and which one it is.
    // A zoom that is shown before it is made is none that the city has ever had: what is noted on it is on no place there.
    std::pair<cS3DVector2, std::uint32_t> ViewPlace() const { return {ViewAt(), !Drawing() ? cityView_.load() : preview_ || storeStale_ || ShowsOldView() || farShown_ ? ~0u : shownView_.load()}; }
    bool ShowsTiltAhead() const { return preview_ && !farShown_ && !ShowsOldView() && preview_->from.OnlyTilts(preview_->look); }   // (the verb indrag)
    // The pitch of the picture that was drawn last; 0 while a new view's parts are drawn and the old one's stays.
    float ShownPitch() const {
        const cSC4CameraControl* const drawn = drawnControl_ ? drawnControl_.get() : cameraControl_;
        return farShown_ ? far_[farShown_].look.pitch : ShowsOldView() || !drawn ? 0.0f : drawn->PitchAngle();
    }
    static inline double zoomAheadMs = 150.0;           // how long a zoom that was asked for may take before it is shown so (ShowAskedZoom)
    static inline double zoomAheadCostMs = 50.0;        // ... and what its picture may cost at most: the main thread draws all of the view for it
    static inline float wholeCopyMetres = 8192.0f;      // in a city of this size at most a picture has all that moves, however far that is (CopyReach)
    static constexpr float kTiltAhead = 0.15f;          // a tilt is shown at once, so far from the kept scene's pitch at most: a step sends that much (StepReach)
    void RedrawForLight();                              // the city's side: ForceFullRedraw for the daylight alone, which the drawing may take in parts
    bool RedrawSwept();                                 // the drawing's: the next picture draws all of the view, if parts of it were drawn for a new light
    bool DrawsInParts() const { return sweep_ || keepsPicture_ || pictured_ || farShown_; }   // some of the view is still to come; a picture with the city ends it
    static inline double partsFromMs = 50.0;            // what takes longer is drawn in parts, and the old picture stays until they are whole (BeginParts)
    static inline double partsPictureMs = 20.0;         // ... so much of it by a picture,
    static inline double sweepPictureMs = 4.0;          // ... or for a new light so much at least
    static inline double sweepFromMs = 20.0;            // ... where the whole view takes so long; else it is drawn at once
    static inline double sweepBusyMs = 20.0;            // ... but nothing where the picture has drawn for so long already
    static inline double sweepSoonMs = 1000.0;          // after so long twice that, and also in busier pictures
    static inline double sweepLateMs = 3000.0;          // all that is left at once after so long
    static inline double sweepRoomMs = 10000.0;         // the second store goes so long after the last one
    static inline double farLateMs = 3000.0;            // a new view is there so long after the click, its models or not: until then a kept picture is shown (FarPicture)
    static inline double latePictureMs = 150.0;         // ... or soon after: from then on a picture draws so much of a new view, not all at once, which may take a second
    static inline double farLatePictureMs = 30.0;       // ... and of the two farthest zooms
    void NoteLook() { ++looks_; }                       // the city's side: all of it looks different from now on (a data view, the snow)
    double wholeMs[5] = {};                             // per zoom, at magnification 1: what the last picture took that drew all of the view; 0: none yet
    std::vector<scene::MovingPlace> DrawnNear(int x, int y);   // the main thread's, for platform::ToolEvent::drawn
    // For the next three. Also where no picture is kept or no step brings the static view (a load, a save's region pictures): what is asked waits
    // for the next step all the same, and the picture that is due anyway shows it. With the city and no kept picture it is made at once.
    // (drawnControl_: the city is never let go before it is there, LeaveView.)
    bool AsksFreely() const {
        if (!platform::OnMainThread()) return platform::CitySimThreadMode() == platform::SimThreadMode::Normal;
        return platform::OwnsCityLock() ? ScrollsFreely() : drawnControl_ != nullptr;
    }
    sc4::CameraZoomRotation AskedView();                // the newest view asked for, else the one there is; the zoom is the virtual one
    void AskView(const sc4::CameraZoomRotation& view);
    void AskCamera(const sc4::moderncamera::Ask& ask);  // the same for the tilt and the wheel of the mod "moderncamera"
    void TakeViewMail();                                // the simulation thread's: at the start of a step
    // With the city, before its picture: a step has made a view that was not shown yet. whole: the same view is not shown half loaded
    // either. The picture stays, and nothing else may load the rest: where a dialog stops the animation the model maker does not tick.
    void TakeCityView(bool whole = false);
    void SetFreeDraw(bool allowed) { freeDraw_ = allowed; }   // Frame()'s own picture: the simulation thread may tick while it is drawn
    struct MovingStats {   // of the last dynamic view
        std::uint32_t models = 0, recorded = 0;   // drawn from their records; draws of calls written down for this picture
        std::uint32_t kept = 0, written = 0;      // draws of calls the drawing keeps; models whose calls were written down again
        std::uint32_t lit = 0;                    // models whose light the drawing worked out, the manager not asked
        std::uint32_t differences = 0;            // SC4_SCENECHECK's, over all pictures
        double extractMs = 0, drawMs = 0;
        std::size_t tapeBytes = 0, count = 0, statics = 0;   // count: all moving models; statics: all things of the static view
        std::uint64_t resets = 0, skipped = 0;    // of the link to the drawing, so far
        std::uint64_t again = 0;                  // pictures drawn again (DrawKept), so far
        std::uint64_t beyond = 0;                 // ... whose view reached beyond what the step had looked at: something that moves may be missing at the edge
        bool open = false;                        // drawn with the city lock released
    } movingStats;
    float FixedViewToContainerY(int rotation) const { return fixedViewToContainerY_[rotation]; }   // port: for the tests
    std::size_t ModelSortCount(int list) const {
        const std::vector<cSC4ModelSortElement>& v =
            list == 0 ? modelSortFront_ : (list == 1 ? modelSortBack_ : modelSortLast_);
        return v.size();
    }
    const std::vector<SC43DGridElement*>& HighlightElements() const { return highlightElements_; }
    bool ViewCleanupPending() const { return viewCleanupPending_; }
    const std::int32_t* CleanupRect() const { return cleanupRect_; }
    ViewObjectInfo* FindViewObjectInfo(cISC4ViewObject3D* object);
    static IRender3DHost* Host() { return host_; }
    static void SetHost(IRender3DHost* host) { host_ = host; }
    static gd::cIGZGDriver* Driver() { return mpGDriver; }
    static bool StaticInitialized() { return mbStaticInitialized; }
    static gd::IBackingStore* BackingStoreService() { return mpBackingStoreExtension; }

private:
    // graphic ports (the original's embedded +0x30 / +0x58 objects)
    struct GraphicPort {
        IRender3DGraphicSystem* owner = nullptr;
        int slot = 0;
    };
    // +0x00..+0x1c
    [[maybe_unused]] std::uint32_t refCountMessageTarget_ = 0;    // +0x0c
    [[maybe_unused]] std::uint32_t refCountSerializable_ = 0;     // +0x10
    [[maybe_unused]] std::uint32_t refCount_ = 0;                 // +0x14
    std::atomic<std::uint32_t> refCountPrimary_{0};   // +0x1c; port: both threads send it messages (Needs: Free and City)
    bool initialized_ = false;                   // +0x18
    [[maybe_unused]] std::uint8_t pad19_[3] = {};

    // +0x20..+0x87 graphic system
    IRender3DGraphicSystem* graphicSystem_ = nullptr;   // +0x28
    GraphicPort graphicPortA_;                          // +0x30
    GraphicPort graphicPortB_;                          // +0x58
    std::string graphicSystemNameA_;                    // +0x38
    std::string graphicSystemNameB_;                    // +0x60

    // +0x88..+0x147 render state
    sc4::cSC4RenderProperties* renderProperties_ = nullptr;   // +0x88
    bool renderSystemBorrowed_ = false;          // +0x90
    bool backgroundPictureEnabled_ = true;       // +0x91
    cIGZBuffer* backgroundPicture_ = nullptr;    // +0x98
    std::uint32_t backgroundTexture_ = 0;        // +0xa0
    int backgroundTextureWidth_ = 0;             // +0xa4
    int backgroundTextureHeight_ = 0;            // +0xa8
    bool backgroundPictureVisible_ = true;       // +0xac
    [[maybe_unused]] bool unusedAd_ = false;                      // +0xad
    bool transparentBackground_ = false;         // +0xae
    bool partialWritesSupported_ = true;         // +0xaf
    bool partialWritesAllowed_ = true;           // +0xb0
    bool backingStoreValid_ = false;             // +0xb1
    int viewportWidth_ = 0;                      // +0xb4
    int viewportHeight_ = 0;                     // +0xb8
    std::int32_t drawFrustumRect_[4] = {};       // +0xbc..+0xcb
    float subpixelImageBiasX_ = 0;               // +0xcc
    float subpixelImageBiasY_ = 0;               // +0xd0
    s3d::cS3DCamera* camera_ = nullptr;          // +0xd8
    sc4::cSC4CameraControl* cameraControl_ = nullptr;   // +0xe0
    int projectionState_ = -1;                   // +0xe8
    std::atomic<int> viewState_{-1};             // +0xec; port: this and cameraView_ are the drawing's, and a save on the simulation thread writes them
    float projectionMatrix_[16] = {};            // +0xf0
    s3d::cS3DCamera* uiCamera_ = nullptr;        // +0x130
    std::atomic<int> cameraView_{0};             // +0x138
    int viewOffsetX_ = 0;                        // +0x13c (DoViewTranslationChange3: the pixels the view moved since the last frame)
    int viewOffsetY_ = 0;                        // +0x140
    // Port: the same movement in frame pixels (the logical offset times the camera's device pixel scale; the camera is snapped to
    // whole frame pixels, so this is exact). Used instead of the logical offset when the store moves by frame pixels.
    int viewPixelOffsetX_ = 0, viewPixelOffsetY_ = 0;
    int translationPixelX_ = 0, translationPixelY_ = 0;   // the pixel movement of the translated update being drawn
    bool translationByPixels_ = false;
    bool lightingEnabled_ = true;                // +0x144
    bool fogEnabled_ = false;                    // +0x145
    // +0x148..+0x15b: the five floats the constructor writes (1, 1, 1, 1, 1); the first three are the fog colour
    // Draw passes to SetFog. +0x15c / +0x160 are the fog start / end distances.
    float lightLevels_[5] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f};   // +0x148
    float fogStart_ = 10000.0f;                  // +0x15c (0x461c4000 in the constructor)
    float fogEnd_ = 15000.0f;                    // +0x160 (0x466a6000)
    bool inDraw_ = false;                        // +0x164 (Draw is re-entrant only through the host)
    bool captureDirtyRectangles_ = false;        // +0x165 (suppresses AddDirtyRectangle when set)
    float citySizeX_ = 4096.0f;                   // +0x168 (the city's size, set at 0x26d31ec1)
    float citySizeZ_ = 4096.0f;                   // +0x16c

    // +0x170..+0x227 owned subsystems
    SC4ViewUtilities* viewUtilities_ = nullptr;   // +0x170
    IS4LightingManager* lightingManager_ = nullptr;   // +0x178
    SC4DrawContext* drawContext_ = nullptr;       // +0x180
    SC4QuadGrid* quadGrid_ = nullptr;             // +0x188
    float unknown190_ = 0.0f;                     // +0x190 (the quad-grid size cached by CreateQuadGrid)
    std::vector<SC43DGridElement*> highlightElements_;    // +0x198 (the 0x80-flagged models, drawn last with an offset)
    std::vector<SC43DGridElement*> pickCandidates_;      // i386 +0x118: the elements one Pick collects from the quad grid
    std::vector<cSC4ModelSortElement> modelSortFront_;    // +0x1b0 (sorted front-to-back, drawn first)
    std::vector<cSC4ModelSortElement> modelSortBack_;     // +0x1c8 (sorted back-to-front, drawn second)
    std::vector<cSC4ModelSortElement> modelSortLast_;     // +0x1e0 (draw-attribute flag 4: back to front, drawn after the two others)
    int drawCounter_ = 0;                         // +0x1f8 (frames drawn; the age of the dirty rectangles is counted in these)
    int changeCounter_ = 0;                       // +0x1fc (camera moves, turns and zooms; stamped on every dirty rectangle)
    bool viewContainerRectValid_ = false;         // +0x200 (the cached view-frustum container rect is valid)
    float viewContainerRect_[4] = {};             // +0x204..+0x213
    bool drawContainerRectValid_ = false;         // +0x214 (the cached draw-frustum container rect is valid)
    float drawContainerRect_[4] = {};             // +0x218..+0x227
    std::list<ViewObjectInfo> viewObjectLists_[4];   // +0x228, +0x240, +0x258, +0x270
    cISC4ViewObject3D* backgroundViewObject_ = nullptr;   // +0x288
    cIGZUnknown* terrainView_ = nullptr;          // +0x290
    bool viewportClearColorValid_ = false;        // +0x298
    float viewportClearColor_[4] = {0, 0, 0, 0};  // +0x2a0
    [[maybe_unused]] float unknown2b0_ = 1.0f;                     // +0x2b0
    [[maybe_unused]] bool unknown2b4_ = false;                     // +0x2b4
    [[maybe_unused]] int unknown2b8_ = 0;                          // +0x2b8

    // +0x2c0..+0x3a7 queues and timers
    std::vector<ModelChangeQueueItem> modelChanges_;   // +0x2c0
    bool walkingModelChanges_ = false;            // +0x2d8
    std::list<DirtyRectangleQueueItem> dirtyRectangles_;   // +0x2e0
    int dirtyCount_ = 0;                          // +0x2f8
    int dirtyAccumulatedArea_ = 0;                // +0x300
    int dirtyMaxArea_ = 0x7fffffff;               // +0x304
    std::vector<std::uint8_t> dirtyScratch_;      // +0x308
    bool processingDirtyRectangles_ = false;      // +0x2fc (set while ProcessDirtyRectangleQueue walks the list)
    bool unknown328_ = true;                      // +0x328 (the cleanup trickle is enabled)
    bool viewCleanupPending_ = false;             // +0x329 (a translated update left a band to re-render)
    [[maybe_unused]] std::uint8_t pad32a_[2] = {};
    int unknown320_ = 0;                          // +0x320 (40,000 after Init)
    int dirtyAgeBase_ = 0;                        // +0x324 (the frame the queued rectangles' age counts from)
    std::int32_t cleanupRect_[4] = {};            // +0x32c left, +0x330 top, +0x334 right, +0x338 bottom
    std::int32_t cleanupStep_ = 0x40;             // +0x33c (the band width DoViewCleanup re-renders per call)
    cRZTimer frameTimer_{cRZTimer::kMilliseconds};   // +0x340 (units 4)
    int unknown358_ = 10000;                      // +0x358 (the cleanup trickle interval, ms)
    std::list<cSC4Shake> shakes_;                 // +0x360
    int shakeSerial_ = 0;                         // +0x378
    cRZTimer shakeTimer_{cRZTimer::kSeconds};        // +0x380 (units 5)
    int shakeX_ = 0;                              // +0x398
    int shakeY_ = 0;                              // +0x39c
    float unknown3a0_ = 0;                        // +0x3a0 (the shake clock reading of the previous frame)
    int mapScaleFactor_ = 1;                      // +0x3a4
    int cityContainerScale_ = 1;                  // port: FitContainerToCity's multiple of the container (1 up to 4096 m)
    std::unique_ptr<IS4ViewUtilities> viewUtilitiesSeam_;   // the draw context's +0x28 view utilities seam
    ViewUtilitiesCameraHost viewUtilitiesCameraHost_;      // the +8 host the view utilities project through

    // +0x3a8..+0x425 fixed-view offsets and performance counters
    float fixedViewToContainerX_[4] = {};         // +0x3a8
    float fixedViewToContainerY_[4] = {};         // +0x3b8
    float drawnContainerY_[4] = {};               // port: the same for the drawing's own view (a tilted grid's differ)
    const float* ContainerY() const { return Drawing() ? drawnContainerY_ : fixedViewToContainerY_; }
    float gridPitch_ = 0.0f;                      // port: the pitch of the last grid rebuild (the mod "moderncamera")
    bool gridTilted_ = false;                     // port: the grid lists its elements in a tilted grid's order (ReplaceQuadGrid)
    std::uint32_t nextGridOrder_ = 0;             // port: the next SC43DGridElement::order
    std::int32_t statsSps_ = 0;                   // +0x3c4 (the original reads the engine global 0x100b73800)
    std::int32_t stats_[16] = {};                 // +0x3c8..+0x404 (only the two stats strings read them)
    std::int32_t stats2_[6] = {};                 // +0x408..+0x41c

    std::unique_ptr<cMoverScene> movers_;         // port: null while the mod "simthread" is off
    IMoverModels* moverModels_ = nullptr;         // port: with movers_
    std::unique_ptr<cStaticScene> statics_;       // port: with movers_ or base_
    struct BaseView;
    std::unique_ptr<BaseView> base_;              // port: null while the mod "modernbase" is off
    bool BaseDraws() const;                       // the static view, as things are now
    bool BaseTakes(int zoom) const;               // ... and that of a new view of such a zoom, once it is there
    bool DrawBase(int x0, int z0, int x1, int z1);
    void EndBase(const char* by);                 // what it holds goes back
    std::uint32_t StaticSortValue(std::uint32_t thing) const;
    // Port (built-in mod "simthread"): what is reported between two pictures while the simulation has a thread of its own, with the
    // city lock: places in the world, or everything. Draw makes rectangles of them with its own camera (TakeRedraws), so the queue
    // and the view that the rectangles are for belong to the drawing alone. The model is counted, not numbered: it stays the one
    // that was reported until its redraw.
    struct Redraw {
        int kind = 0, extra = 0;
        cS3DBoundingBox box;
        s3d::cIS3DModelInstance* model = nullptr;
    };
    std::vector<Redraw> redraws_;
    bool redrawAll_ = false, redrawLight_ = false;   // the second: all of it for the daylight alone
    // Without the city the main thread draws: what it finds is its own.
    bool HoldsRedraws() const { return statics_ && platform::OwnsCityLock() && !inDraw_ && platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }
    void TakeRedraws();
    void TakeStepRedraws();   // those that came with steps' pictures
    void DropRedraws();
    void RedrawWholeView(ViewUpdateReason reason);   // DoFullViewUpdate's work
    void ForgetMover(std::uint32_t mover);        // the model at that place leaves the scene
    void ForgetThing(std::uint32_t thing);        // the element with that number leaves the grid
    // The static view from copies (port, built-in mod "simthread"): everything that needs the city is done first (TakeCopies): the drawing's
    // copies are brought up to date and the moving view is copied out. Then the redraws are made as ever, with a view of their own, since the
    // simulation asks the renderer's. From then on the steps bring what changes (PublishPicture, TakeStep).
    bool DrawsFromCopies() const;
    void TakeCopies(std::optional<platform::CityFreePart>& part, const std::vector<cRZRect>& places, bool settlesShake);
    void LoadCells(const std::vector<cRZRect>& places);
    std::uint32_t StaticNumber(s3d::cIS3DModelInstance* model);   // plus one; 0: it is not in the static view
    void TakeStep(double now);
    bool DrawKeptStatics(bool takes);
    void DrawOverStore(double begin, bool shown);
    void DrawStaticPart(bool cleanup, bool dirty, bool inParts = false);
    bool CleanupIsDue();
    bool DirtyIsDue() const;
    bool NeedsCity(std::uint32_t thing);          // it is not drawn from a record
    bool drawsFree_ = false;                        // the static view is drawn without the city
    bool Drawing() const;                           // the caller is the drawing side and has not the city; then the view is:
    s3d::cS3DCamera pictureCamera_;                 // (a depth offset and a clip are written to it)
    std::unique_ptr<cSC4CameraControl> drawnControl_;   // null until the first picture
    SC4ViewUtilities drawnView_;
    ViewUtilitiesCameraHost pictureCameraHost_;
    s3d::cS3DCamera* DrawnCamera() { return GetCamera(); }
    void MirrorView();
    struct CityMove {
        cS3DVector3 target, velocity;
        std::uint32_t heard = 0;                    // of scrolls_
        std::uint32_t number = 0;                   // of moves_
        bool Follows() const;                       // else it is a jump
    };
    // What the main thread and the simulation's tell each other of the view, but for the scrolling: neither waits for the other (platform/HandOver.h).
    // A picture for which it cannot be had just now stays as it is, and a step leaves what was asked to the next.
    struct CameraMail {
        std::optional<sc4::CameraZoomRotation> view;    // asked for, and not taken by a step yet; so are:
        std::vector<sc4::moderncamera::Ask> camera;     // in their order: a step does all that wait
        int turns = 0;                                  // the sum of theirs
        std::optional<sc4::moderncamera::Ask> onOff;    // the mod goes on or off, before all of them
        std::uint32_t switched = 0;                     // moderncamera::g_switched when they were asked
        double askedAt = 0.0;                           // when the first zoom of them was asked for; 0: none
        double takenAt = 0.0;                           // ... and the first of those that a step has taken
        sc4::CameraZoomRotation takenView;              // (its last)
        CameraLook takenLook;                           // the city's look after those
        std::uint32_t cityView = 0;                     // cityView_ after them
        std::optional<CityMove> move;                   // the newest: with the step's picture that waits
        bool Asked() const { return view || !camera.empty() || onOff; }
        bool StepAsked() const;                         // a zoom or a turn waits
        void DropOld();
    };
    platform::TwoSided<CameraMail> mail_;
    friend struct HoldsMail;                        // the test of that (scripts/tests/sc4_3drender_test.cpp)
    // The scrolls on their way, by themselves: the city's side always gets them. The last is the one that counts.
    struct Scroll {
        cS3DVector3 target;
        std::uint32_t number = 0, moves = 0;            // scrolls_, movesSeen_
    };
    platform::HandOver<Scroll> scrolled_;
    std::uint32_t scrolls_ = 0;                     // the main thread's: counts them
    std::uint32_t movesSeen_ = 0;                   // ... and the last of the city's moves that the drawing knows of
    std::uint32_t heardScroll_ = 0;                 // the city's: the last that it knows of
    std::uint32_t moves_ = 0, jump_ = 0;            // the city's: counts its moves; the newest, if it was a jump
    // A zoom whose step takes long, and any tilt, is shown ahead of it: the kept scene, seen as the zoom will see it. That is the main thread's alone.
    // The simulation thread sees it in held_, and nothing of the city's goes by it.
    struct Preview {
        CameraLook from, look;                      // the kept scene's own, and the one shown
        cS3DVector3 at, target;                     // the view's target before its bounds moved it, and after
        float low = 0.0f, high = 0.0f;              // the terrain's heights
        double begun = 0.0, afterMs = 0.0, firstMs = 0.0;   // for the log: when, how long after the click, what its first picture took
    };
    std::optional<Preview> preview_;
    bool hurries_ = false;                          // one was shown since a zoom was asked for: the next is shown at once
    bool storeStale_ = false;                       // the store, or the screen, has another camera's picture of the same scene
    std::optional<CameraLook> leftOut_;             // the zoom that waits and is not shown ahead for its cost
    bool drewWhole_ = false;                        // DrawStaticPart drew all of the view
    double ExpectedMs(const CameraLook& look) const;
    CameraLook AskedLook(const CameraLook& from, double& first, double& last);
    static float TiltAhead(float from, float asked);
    bool ShowAhead(const CameraLook& from, const CameraLook& look, double now, double afterMs);
    // What takes too long for one picture is drawn in parts, one or more by each kept picture, into a second store; then the two change places.
    // Light: the daylight changes every 2 to 3 seconds at dusk and dawn. The kept pictures go on with the shown store and its light, and what is drawn
    // into that one is drawn into the other too. Places: the same, for what has changed. View: a zoom, a turn or a far jump. The picture that is shown
    // stands still, all that is drawn goes into the other store, and the view counts as asked for until that is shown (held_).
    enum class PartsFor : std::uint8_t { Light, Places, View };
    struct Sweep {
        PartsFor what = PartsFor::Light;
        CameraLook look;
        scene::Daylight to;                         // the new light; the shown store has storeLight_
        double begun = 0.0, since = 0.0;            // the second: since when the old view stands still
        int far = 0;                                // a new view's: the far picture that stands for it meanwhile; 0: the second store's
        bool old = true;                            // that one has the old view's picture
        bool bare = false;                          // it was begun at the limit (farLateMs), before all models were in: for the log
        double expected = 0.0, most = 0.0;          // what all of the view would take at once; what one picture may take
        double pace = 0.0;                          // pixels in a ms, for the size of the next part
        std::vector<cRZRect> todo;                  // of the view, for the second store
        std::vector<cRZRect> again;                 // what was drawn into the shown one since the last picture, or came into view
        std::vector<cRZRect> later;                 // large places that changed meanwhile: in parts of their own after these
        int pictures = 0, parts = 0;                // for the log, as these
        double ms = 0.0, longest = 0.0;
        cRZRect Next(int width, double pixels);
        void Move(int dx, int dy, int width, int height, bool part);
    };
    std::optional<Sweep> sweep_;
    bool ShowsOldView() const { return sweep_ && sweep_->what == PartsFor::View; }
    void AlsoInSecond(const cRZRect& rect) {
        if (sweep_ && !sweeping_ && !ShowsOldView()) sweep_->again.push_back(rect);
    }
    scene::Daylight storeLight_;                    // that all of the shown store was last drawn with
    bool storeLit_ = false;                         // there was one
    bool sweeping_ = false;                         // the second store is being drawn
    bool swept_ = false;                            // the shown store was
    bool atOnce_ = false;                           // the next whole view is not to be
    bool keepsPicture_ = false, pictured_ = false;  // the second store is to get the next picture as it is on the screen; it has the last one
    double clickedAt_ = -1.0;                       // when the view was asked for that is not shown yet, for the log; 0: not by a click; -1: none
    bool second_ = false;                           // it is there, and was last needed then:
    double sweptAt_ = 0.0;
    bool BeginParts(PartsFor what);
    bool PutOff(bool all);
    bool DrawParts(double since);
    void EndParts(double now);
    bool DropParts(const char* by);
    // At the two farthest zooms what lies on the ground is built for a view that comes in parts by the second picture of it alone, and stays so until the view is there.
    std::optional<CameraLook> groundLook_, partsLook_;   // the view it was last built for; the one that the last picture drew parts of
    void BuildGround();
    bool DrawsFar() const { return drawnControl_ && drawnControl_->Look().zoom <= 1; }   // the view that is drawn, or comes in parts: one of the two farthest zooms
    bool KeepsPictureFirst();
    void KeepPicture();
    // The two farthest zooms: when such a view is left its store changes places with one of these, the oldest. When it is asked for again and still
    // looks about the same, that is shown at once, moved to where the view is now, until the view itself was drawn in parts behind it, once its models
    // are in. Meanwhile it counts as asked for (held_). What moves is drawn over it as over any store, but not before the step's first picture.
    struct FarPicture {
        CameraLook look;
        cS3DVector2 at{0.0f, 0.0f};                 // the store's own: storeAt_, storeLight_, storeLooks_
        scene::Daylight light;
        std::uint32_t looks = 0;
        double since = 0.0;                         // 0: there is none, nor has the driver one
    };
    FarPicture far_[gd::IBackingStore::kSeconds];   // by the driver's numbers: the first is not used
    int farShown_ = 0;                              // the one that is on the screen, or 0
    cS3DVector2 farMove_{0.0f, 0.0f};               // ... and how far the view has gone since, in window pixels
    bool farMade_ = false;                          // the driver has some
    double farAfterMs_ = 0.0;                       // for the log: how long after the click it was shown,
    const char* farWhy_ = "not asked";              // ... or why none was
    std::uint32_t looks_ = 0, storeLooks_ = 0;      // the city's; those that all of the shown store has
    bool ShowsFar(const CameraLook& look) const { return farShown_ != 0 && far_[farShown_].look == look; }
    void KeepFar(const CameraLook& look);
    const char* Unfit(const FarPicture& far, const cS3DVector2& moved) const;
    void ShowFar(const CameraLook& asked, double clickedAt);
    void DrawFar();
    void FreeFar();
    void LoseStore();   // all that was kept in it or beside it
    bool MakeSecondStore();
    std::string FarNote(int zoom) const;
    void ShowAskedZoom(double now);
    static void NotePreview(const Preview& p, const char* by);   // the log's line (SC4_PERFLOG)
    void EndPreview(const char* by);
    void LeavePreview(const char* by);
    bool InReach(bool moving = false) const;
    void SeeScene(const SC4ViewUtilities& view, SC4RectFloat& rect) const;
    void SeeTilted(const SC4ViewUtilities& view, float middle, std::initializer_list<float> pitches, float low, float high, SC4RectFloat& rect) const;
    void AskStep(CameraMail& mail, double now, bool made);
    void NoteAsk();
    // The views that were asked for, counted: the city's camera has the first of these, the drawing shows the second.
    std::atomic<std::uint32_t> cityView_{0}, shownView_{0};
    std::uint32_t sentView_ = 0;                    // the city's: the static view was sent for it
    std::uint32_t madeView_ = 0;                    // the step's picture that waits is of it; read once that is there (made_), as the next
    struct StepView;
    std::unique_ptr<StepView> stepView_;            // the city's camera as that picture has it
    std::optional<cS3DVector3> scrolledTo_;         // the drawing's: since a view was asked for
    cS3DVector3 toldTarget_{};                      // the city's: where the drawing knows its camera to be, or is told
    bool CityJumped() const;                        // ... and no picture is made of that yet
    std::optional<CityMove> glide_;                 // the drawing's, between two pictures while the player drives
    double glideSince_ = 0.0;
    bool along_ = false;                            // the drawing's: its view goes the way of the packet's view row, as the followed one its own (GoAlong)
    void WriteViewRow(scene::MoverPicture& picture);
    void GoAlong(double now);
    void TakeCityMove();
    void Glide();
    bool ReachesScroll();
    bool KeepsTilt();
    SC4RectFloat StepRect() const;
    std::optional<cS3DVector3> StaysInReach();
    scene::StaticReach StepReach(bool asked);
    scene::StaticReach CopyReach(const scene::StaticReach& looked);
    bool CopiesWhole() const { return std::max(citySizeX_, citySizeZ_) <= wholeCopyMetres; }
    bool tilts_ = false;                            // the city's: the view that a step sends has another pitch than the last one, the player's
    cS3DVector3 shownAt_{};                         // the drawing's: where a picture was last that was shown in its place
    std::atomic<bool> held_{false};                 // ... and the view has gone further than this one may, or shows a zoom that is not made yet
    void ShowStepView();
    void MailTarget();                              // the drawing's camera has moved
    void TurnTo(int zoom, int rotation);            // the drawing's part of a zoom or a rotation
    // It is there. Written with the city, by the main thread, or by a step that was asked for a whole picture; the drawing reads it without.
    std::atomic<bool> stepsStatics_{false};
    std::atomic<bool> asksWhole_{false};            // the main thread's, for the next step
    bool StepsStatics() const;                      // the city's side
    bool takesStep_ = false;
    bool awaitsStep_ = false;                       // the main thread's
    bool inStep_ = false;                           // the city's: a step's picture is written down
    bool DrawsLevel() const;
    bool DrawsRegionPicture() const;
    void ShakeCamera(int shakeX, int shakeY);
    void ShowShake();
    void ShakeDrawnView();
    bool Shakes() const { return !shakes_.empty() || shakeX_ != 0 || shakeY_ != 0; }
    void SyncStatics();                           // the drawing's copy of the static view is brought up to date
    bool AcquireStatics();
    SC4DrawContext* StaticRecorder();
    void DrawStaticThings(int x0, int z0, int x1, int z1, const float* projection);
    bool DrawStaticThing(std::uint32_t thing);    // true: again in the next pass
    void CheckStaticCell(std::uint32_t thing, scene::GroundCell cell);   // SC4_SCENECHECK
    void NoteStaticCheck(std::uint32_t thing, bool same);
    void CollectStaticView(int x0, int z0, int x1, int z1, const float* projection);   // DrawStaticView's list
    void EndMoverEpoch();
    struct RecordedModel {
        s3d::cIS3DModelInstance* model;
        std::uint32_t place, last;   // in the picture's models; its newest pass there, plus one
    };
    void ExtractMovingView(const SC4DrawContext& view, const s3d::cS3DCamera& camera, bool again, std::vector<cSC4ModelSortElement> (*serial)[3]);
    void CopyMovingView(std::vector<cSC4ModelSortElement> (*serial)[3]);   // it, on the main thread, with its figures
    void KeepTurnView();                                                               // ... and the view that the steps go on from
    void DrawCopiedView();
    SC4DrawContext& Recorder(const SC4DrawContext& view, const s3d::cS3DCamera& camera);
    int RecordPasses(std::vector<RecordedModel>& models, int pass, scene::MoverPicture& picture);
    void DrawFromPacket();
    void ShiftToStore(const scene::MoverPicture& picture);
    cS3DVector2 ViewAt() const;                       // LevelOffset of the caller's view
    bool ViewMoved() const;                           // against storeAt_
    bool FindsTranslation() const;
    bool TranslateView();
    static cS3DVector2 Pixels(const cS3DVector2& from, const cS3DVector2& to);
    cS3DVector2 storeAt_{0.0f, 0.0f}, turnAt_{0.0f, 0.0f};   // the view that the static view was last drawn for; that of turnCamera_
    int turnShakeX_ = 0, turnShakeY_ = 0;             // ... and its shake
    template <bool kLogs> void DrawMovingModels(scene::MoverPicture& picture);   // kLogs: the motion log is told (sc4/MotionLog.h)
    template <bool kLogs> bool DrawMovingModel(scene::MoverDrawing::Entry& entry, scene::MoverPicture& picture);
    void CheckMovingView(const std::vector<cSC4ModelSortElement> (&serial)[3]);
    std::unique_ptr<SC4DrawContext> recordContext_;   // stands in for drawContext_ while a picture is copied out
    s3d::cS3DCamera recordCamera_;                    // ... with a camera of its own: a depth offset is written to it, not to the city's
    std::unique_ptr<SC4DrawContext> stepContext_;     // drawContext_ as the last picture drawn with the city had it, for the steps' pictures, with a camera of its own
    s3d::cS3DCamera turnCamera_, turnFlatCamera_;     // the flat one: uiCamera_
    std::atomic<bool> turnView_{false};               // they are there; as stepsStatics_
    bool stepMoves_ = false;                          // the city's: the camera moves from step to step
    std::vector<std::vector<SC43DGridElement*>> dynamicElements_;   // by quadrant: at least those of the dynamic view, in its order
    std::vector<RecordedModel> recordedModels_[3];    // scratch
    bool freeDraw_ = false;
    // The kept picture: the last one that was drawn, whole. Its parts are what the drawing's sides of the ground, the static view and the
    // moving view (movers_, statics_) have taken, with the drawing's own view. It is drawn again, without the city, until the next
    // one is taken: all three packets of a step together, or the main thread's own, with the city.
    bool kept_ = false;
    bool keptStored_ = false;               // the backing store holds its static view; else that is drawn from its records each time
    scene::ViewKey keptKey_;                // the view it was made for: never drawn with another one
    int keptShakeX_ = 0, keptShakeY_ = 0;   // the store is shown with this shake
    scene::ViewKey KeyOf(const SC4DrawContext& view) const;
    // One picture at a time is on its way: the city's side counts those it has published, the drawing those it is through with. While
    // they differ the simulation thread publishes none, so nothing of the one that waits is replaced while it is taken.
    std::atomic<std::uint64_t> made_{0}, taken_{0};
    bool drains_ = false;          // the one that was made last is none: its parts are only read on, for those a link needs to be whole again
    double deferredSince_ = 0.0;   // the city's: the first step in a row that made none
    bool PublishStatics();
    void LeaveOut();
    void PictureWaits(bool made);  // one more is made, or it is taken
    scene::GroundDrawing* ground_ = nullptr;   // SetSceneLight's

    // ---- port-only helpers (the original inlines these at every call site) -----------------------
    void DrawViewObjects(int list, int pass, SC4DrawContext& context);
    void CollectDynamicView();   // DrawDynamicView's lists,
    void DrawHighlights(SC4DrawContext& context, scene::MoverPicture* picture = nullptr);   // and its last part; picture: it notes them
    // malloc(0x40) + the empty bounds box + reference count 1 (0x100761edf / 0x100765700 are the same seven
    // instructions).
    static SC43DGridElement* CreateGridElement();
    // model->GetWorldBounds into the eight floats at +0x28 of the element's block (the original passes the element
    // itself as the out box).
    static cS3DBoundingBox ElementBox(const SC43DGridElement* element);
    static void SetElementBox(SC43DGridElement* element, const cS3DBoundingBox& box);
    // The project + AddDirtyRectangle tail every ProcessModelChangeQueue case jumps to (0x100761a4e / 0x100761a63).
    void QueueDirtyRectangleForBox(int kind, const float* boxMin, const float* boxMax,
                                   s3d::cIS3DModelInstance* model, int extra, std::uint32_t thing = 0);
    // The push_back + "queue full" check InsertModel / RemoveModel / MoveModel / ChangeModel repeat
    // (0x100761fdb..0x1007620a3 and its three copies).
    void QueueModelChange(SC43DGridElement* element, s3d::cIS3DModelInstance* model, std::uint8_t change,
                          const float* boxMin, const float* boxMax);

    // ---- statics (the original's file-scope globals) --------------------------------------------
public:
    static constexpr std::uint32_t kCLSID = 0xe9c622d8;   // kCLSID_cSC43DRender

private:
    static inline gd::cIGZGDriver* mpGDriver = nullptr;
    static inline gd::IBackingStore* mpBackingStoreExtension = nullptr;
    static inline void* mpDriverSnapshotExtension = nullptr;
    static inline bool mbStaticInitialized = false;
    static inline std::atomic<bool> mbBackingStoreEnabled = true;   // port: atomic, the simulation thread asks while the kept picture is drawn (DrawKept)
    static inline std::atomic<bool> storeWanted_ = true, storeMade_ = true;   // port: the switch as it was asked for, and whether there is a store (FollowStore)
    static inline bool mbMacJustZoomed = false;   // the original's _g_MacJustZoomed
    static inline IRender3DHost* host_ = nullptr;
    static inline cSC43DRender* spInstance = nullptr;   // the original's single render object (its FBO is static)
};

}  // namespace sc4
