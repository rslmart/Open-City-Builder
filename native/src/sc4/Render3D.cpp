// cSC43DRender — see src/sc4/Render3D.h for the layout and the quirks. This file holds the object's lifecycle
// (0x10075f3a8..0x100760dbc), the render-property read (0x100760546), the view-object lists (0x10075f3e6..0x10075f4ce,
// 0x1007693d0..0x100769508), the camera / clip / driver / backing-store wiring, the screen-shake list, the two
// stats strings, the per-frame draw pass (0x100763ac6..0x1007663a8) and — since RENDER3D-2 — the model change queue
// and the quad-grid rebuild (0x10076113a..0x1007657c6). DoMessage (0x100762b36) is ported but for the backing-store
// switch; UpdateVisibleTerrainMetrics (0x1007630ca) and picking are ported too.
#include "render/gd/CityCards.h"
#include "render/gd/ViewEffects.h"
#include "sc4/WinAnimationRecorder.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "platform/LiveCount.h"
#if defined(__GLIBC__)
#include "platform/Backtrace.h"
static inline int RenderRefBacktrace(void** f, int n) { return backtrace(f, n); }
#else
static inline int RenderRefBacktrace(void**, int) { return 0; }
#endif
#include "gz/GimexFactory.h"
#include "sc4/TexUtil.h"
#include "sc4/Render3D.h"
#include "platform/HeliTrace.h"
#include "platform/Unwired.h"

#include <algorithm>
#include <array>
#include <optional>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <typeinfo>
#include <utility>
#include <vector>

#include "gz/Buffer.h"
#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "gz/cIGZVariant.h"
#include "render/gd/VideoModes.h"
#include "s3d/ModelInstance.h"
#include "rz/cRZRandom.h"

#include "sc4/CameraControl.h"
#include "sc4/GeometryUtilities.h"
#include "sc4/ModelBackgroundLoader.h"
#include "sc4/ModernCamera.h"
#include "sc4/Occupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/DBSegment.h"
#include "sc4/QuadGrid.h"
#include "sc4/RenderProperties.h"
#include "sc4/ServiceLocator.h"
#include "sc4/SimStreamOps.h"
#include "sc4/StepCopy.h"
#include "render/scene/CityBase.h"
#include "render/scene/GroundDrawing.h"
#include "sc4/MotionLog.h"
#include "sc4/StaticScene.h"

namespace sc4 {

namespace {
// Defined with the draw pass further down; declared here so the small services above can read the same seam.
IRender3DSettings& RendererSettings();

// The binary's file-scope tables (0x100a2a170 / 0x100a2a180), indexed by camera rotation.
constexpr float kFVToCXBase[4] = {3000.0f, 1400.0f, 5200.0f, 6800.0f};
constexpr float kFVToCYBase[4] = {4500.0f, 6400.0f, 7200.0f, 5300.0f};
// City size Init stores into the view utilities (+0x28 / +0x2c of SC4ViewUtilities, 0x45800000).
constexpr float kDefaultCitySize = 4096.0f;

// Driver extension ids StaticSetGDriver queries (0x1007614c6): the buffer-region extension (the backing store in this
// port) and the colour-buffer extension (snapshots, unused here).
constexpr std::uint32_t kIIDBufferRegionExtension = 0x669565fe;
constexpr std::uint32_t kIIDSnapshotExtension = 0xe69bfe2a;
// cSC4CameraControl's class id, used by Read for the serialized sub-object (0x1007612a2).
constexpr std::uint32_t kCLSIDCameraControl = 0xc9c628ec;
// The message types Init subscribes to and Shutdown unsubscribes (0x1007602xx / 0x100760dbc).
constexpr std::uint32_t kRender3DMessages[] = {
    0xa6b79601, 0xa6b79602, 0xa6b79612, 0x870bc918, 0xa6b79621, 0x26d31ec1,
    0xc9f775bb, 0xc53d10aa, 0x4a9f2ffe, 0x8acaa95f, 0x6acb92a9,
};
constexpr std::uint32_t kCityShutdownMessage = 0x26d31ec2;   // port: heard only while the moving models' scene is on
// The highlight-colour properties ReadProperties reads: 0xea639fb1..0xea639fbb -> draw-context slots 0..10.
constexpr std::uint32_t kHighlightPropertyBase = 0xea639fb1;
constexpr int kHighlightPropertyCount = 11;

// SC4DrawContext wants the view utilities through its one-field seam; SC4ViewUtilities keeps +0x15c private, so the
// adapter inverts ViewportUnitsToWorldUnits(1). UpdateCameraPosition writes +0x15c = PixelPerWorld.
class ViewUtilitiesSeam final : public IS4ViewUtilities {
public:
    explicit ViewUtilitiesSeam(const cSC43DRender& render) : render_(render) {}
    float ViewportUnitsPerWorld() const override {
        const float worldPerUnit = Utilities() ? Utilities()->ViewportUnitsToWorldUnits(1.0f) : 0.0f;
        return worldPerUnit != 0.0f ? 1.0f / worldPerUnit : 0.0f;
    }
    float WorldUnitsPerViewportUnit() const override { return Utilities() ? Utilities()->ViewportUnitsToWorldUnits(1.0f) : 0.0f; }
    void GetViewportTerrainCenter(float* out) const override {
        if (Utilities()) Utilities()->GetViewportTerrainCenter(out);
        else out[0] = out[1] = out[2] = 0.0f;
    }
    bool GetCameraFrame(cS3DVector3& eye, cS3DVector3& direction, cS3DVector3& right, cS3DVector3& up) const override {
        if (!Utilities()) return false;
        eye = Utilities()->EyePosition();
        direction = Utilities()->ViewDirection();
        right = Utilities()->RightVector();
        up = Utilities()->UpVector();
        return true;
    }

private:
    const SC4ViewUtilities* Utilities() const { return render_.GetViewUtilities(); }   // port: the drawing's own, or the city's
    const cSC43DRender& render_;
};

// The settings seam over the port's cSC4RenderProperties. The original reads fields of the inner cProperties object
// (SL::spRenderProperties +0x18); the port has the generated default table, so the values below are the ones the
// decompilation compares against, and the tests supply their own IRender3DSettings fake. The bool offsets map to the
// property table as (offset - 0x38) / 0x40 and the int ones in the +0x30 block as (offset - 0x38) / 0x48
// (RenderPropertyDefaults.inc gives the names and defaults).
class DefaultSettings final : public IRender3DSettings {
    // A property the Graphic Options / Graphics Rules change, read live as the original reads SL::spRenderProperties at
    // each use (the table's default before the properties exist).
    static bool Live(std::uint32_t index, bool fallback) {
        auto* properties = dynamic_cast<cSC4RenderProperties*>(SL::spRenderProperties);
        return properties && properties->NumBoolProperties() > index ? properties->BoolValue(index) : fallback;
    }
    static int LiveInt(std::uint32_t index, int fallback) {
        auto* properties = dynamic_cast<cSC4RenderProperties*>(SL::spRenderProperties);
        return properties && static_cast<std::uint32_t>(properties->NumIntProperties()) > index ? properties->IntValue(index) : fallback;
    }

public:
    // The numbers are the property indexes (RenderPropertyDefaults.inc); the Windows readers are named at the interface.
    bool DisablePartialRegionWrites() const override { return Live(30, false); }      // kNoPartialBackingStoreCopies
    bool ClipRectSupported() const override { return Live(24, true); }                // kUseUpdateRectClipping
    int BackingStoreMaxZoom() const override { return LiveInt(8, 5); }                // kBackingStoreMaxZoomAll
    int BackingStoreMaxZoomTerrain() const override { return LiveInt(10, 5); }        // kBackingStoreMaxZoomTerrain
    int BackingStoreMaxZoomBuildingsProps() const override { return LiveInt(9, 5); }  // kBackingStoreMaxZoomBuildingsProps
    int BackingStoreMaxZoomFlora() const override { return LiveInt(11, 5); }          // kBackingStoreMaxZoomFlora
    bool StaticViewRedrawOnViewportChange() const override { return Live(2, true); }  // kRenderStaticView
    bool DrawDynamicViewEnabled() const override { return Live(1, true); }            // kRenderDynamicView
    bool ViewCleanupEnabled() const override { return Live(36, false); }              // kUseViewCleanup
    // kRenderSnapshot (Windows 0x007c3f80): the region view thumbnail sets it, and the background picture is then laid
    // with lighting off
    bool ClearViewportPreservesLighting() const override { return Live(28, false); }
    bool TranslatedUpdateRebuildsDrawFrustum() const override { return Live(16, false); }   // kShowUpdateRegions
    bool ScreenShakeEnabled() const override { return Live(22, true); }               // kUseScreenShake
    int ScreenShakeOffsetX() const override { return LiveInt(1, 0); }                 // kViewOffsetX
    int ScreenShakeOffsetY() const override { return LiveInt(0, 0); }                 // kViewOffsetY
    int DirtyRectangleMaxAgeFrames() const override { return LiveInt(18, 4); }        // kDirtyRectMergeFrames
};

struct StreamReader {
    cIGZIStream* stream;
    bool ok = true;
    std::int32_t Int() {
        std::int32_t value = 0;
        ok = stream->GetSint32(value) && ok;
        return value;
    }
    std::uint32_t Uint() {
        std::uint32_t value = 0;
        ok = stream->GetUint32(value) && ok;
        return value;
    }
};

struct StreamWriter {
    cIGZOStream* stream;
    bool ok = true;
    void Int(std::int32_t value) { ok = stream->SetSint32(value) && ok; }
    void Uint(std::uint32_t value) { ok = stream->SetUint32(value) && ok; }
};

}  // namespace

IRender3DHost* Render3DHost() { return cSC43DRender::Host(); }
void SetRender3DHost(IRender3DHost* host) { cSC43DRender::SetHost(host); }

// ---------------------------------------------------------------------------------------------
// cSC43DRender: construction / destruction / COM
// ---------------------------------------------------------------------------------------------
cSC43DRender::cSC43DRender() {
    OCB_LIVE_INC("cSC43DRender");
    if (std::getenv("SC4_LEAKDEBUG")) std::printf("leak: renderer %p made from %p\n", static_cast<void*>(this), __builtin_return_address(0));
    // The constructor always allocates the view utilities and the draw context (0x1007603a2 / 0x1007603b6); the quad
    // grid comes from Init.
    viewUtilities_ = new SC4ViewUtilities();
    viewUtilitiesCameraHost_.owner = this;
    drawContext_ = new SC4DrawContext();
    frameTimer_.SetUnits(cRZTimer::kMilliseconds);   // cRZTimer::ConstructWithUnits(this + 0x340, 4)
    shakeTimer_.SetUnits(cRZTimer::kSeconds);        // cRZTimer::ConstructWithUnits(this + 0x380, 5)
    lightLevels_[3] = 10000.0f;
    lightLevels_[4] = 15000.0f;
    fogEnd_ = 15000.0f;
    unknown358_ = 10000;
    spInstance = this;
}

cSC43DRender::~cSC43DRender() {
    OCB_LIVE_DEC("cSC43DRender");
    if (std::getenv("SC4_LEAKDEBUG")) std::printf("leak: renderer %p deleted\n", static_cast<void*>(this));
    Shutdown();
    delete viewUtilities_;
    viewUtilities_ = nullptr;
    delete drawContext_;
    drawContext_ = nullptr;
    // The shake list holds plain records; the dirty-rectangle list and the model queue hold referenced models.
    for (DirtyRectangleQueueItem& item : dirtyRectangles_) {
        if (item.model) item.model->Release();
    }
    dirtyRectangles_.clear();
    DropRedraws();
    for (ModelChangeQueueItem& item : modelChanges_) {
        if (item.model) item.model->Release();
    }
    modelChanges_.clear();
    shakes_.clear();
    for (std::list<ViewObjectInfo>& list : viewObjectLists_) ClearViewObjectList(list);
    if (backgroundPicture_) backgroundPicture_->Release();
    backgroundPicture_ = nullptr;
    if (terrainView_) terrainView_->Release();
    terrainView_ = nullptr;
    if (backgroundViewObject_) backgroundViewObject_->Release();
    backgroundViewObject_ = nullptr;
    if (cameraControl_) cameraControl_->Release();
    cameraControl_ = nullptr;
    if (camera_ && camera_->Release() == 0) delete camera_;
    camera_ = nullptr;
    if (uiCamera_ && uiCamera_->Release() == 0) delete uiCamera_;
    uiCamera_ = nullptr;
    if (lightingManager_) delete lightingManager_;
    lightingManager_ = nullptr;
    if (renderProperties_) renderProperties_->Release();
    renderProperties_ = nullptr;
    if (graphicSystem_) graphicSystem_->Release();
    graphicSystem_ = nullptr;
    if (spInstance == this) spInstance = nullptr;
}

bool cSC43DRender::QueryInterface(std::uint32_t iid, void** out) {
    // 0x10075feee: an unknown id returns false and writes nothing; a hit is AddRef'd.
    if (out == nullptr) return false;
    if (iid == 1 || iid == kCLSID) {
        *out = static_cast<cISC43DRender*>(this);
    } else if (iid == 0x681bd529 || iid == 0x452294aa) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else if (iid == 0xe4fda3d4) {
        *out = static_cast<cIGZSerializable*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

namespace {
// SC4_RENDERREFS: every AddRef / Release with the count after it and the calling frames (symbolized afterwards; SC4_NOASLR).
bool RenderRefTrace() { static const bool on = std::getenv("SC4_RENDERREFS") != nullptr; return on; }
void TraceRenderRef(const void* self, const char* op, std::uint32_t after) {
    void* frames[5] = {};
    const int n = RenderRefBacktrace(frames, 5);
    std::printf("renderref %p %s -> %u from %p %p %p %p\n", self, op, after, n > 1 ? frames[1] : nullptr, n > 2 ? frames[2] : nullptr,
                n > 3 ? frames[3] : nullptr, n > 4 ? frames[4] : nullptr);
}
}  // namespace

std::uint32_t cSC43DRender::AddRef() {
    if (RenderRefTrace()) TraceRenderRef(this, "+1", refCountPrimary_ + 1);
    return ++refCountPrimary_;
}

std::uint32_t cSC43DRender::Release() {
    if (RenderRefTrace()) TraceRenderRef(this, "-1", refCountPrimary_ < 2 ? 0u : refCountPrimary_ - 1);
    // 0x10075fe36: below 2 the original calls Shutdown (vslot 0x20) and then the deleting destructor (vslot 0x260),
    // so the last release frees the object. Heap-allocate a renderer before releasing it to zero (AGENT_RULES: COM
    // objects must not be stack-allocated when a test releases them for real).
    if (refCountPrimary_ < 2) {
        Shutdown();
        delete this;
        return 0;
    }
    return --refCountPrimary_;
}

// ---------------------------------------------------------------------------------------------
// Statics
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::StaticInit(void* context) {
    (void)context;
    if (!mbStaticInitialized) {
        mbStaticInitialized = true;
        if (host_) host_->RegisterStaticShutdown(&cSC43DRender::StaticShutdown, nullptr);
    }
    return true;
}

bool cSC43DRender::StaticShutdown(void* context) {
    (void)context;
    if (mbStaticInitialized) {
        mbStaticInitialized = false;
        if (mpGDriver) {
            if (mpBackingStoreExtension) {
                mpBackingStoreExtension->Destroy();
                mpBackingStoreExtension = nullptr;
            }
            mpGDriver->Release();
            mpGDriver = nullptr;
        }
        mpDriverSnapshotExtension = nullptr;
    }
    return true;
}

void cSC43DRender::StaticSetGDriver(gd::cIGZGDriver* driver) {
    // 0x1007614c6
    if (mpGDriver == driver) return FollowStore();   // port: the next city's renderer
    if (mpGDriver && mpBackingStoreExtension) {
        mpBackingStoreExtension->Destroy();   // _glDeleteFramebuffersEXT
        mpBackingStoreExtension = nullptr;
    }
    if (driver) driver->AddRef();
    if (mpGDriver) mpGDriver->Release();
    mpGDriver = driver;
    mpDriverSnapshotExtension = nullptr;
    if (driver) {
        void* extension = nullptr;
        if (driver->Punt(kIIDBufferRegionExtension, &extension))
            mpBackingStoreExtension = static_cast<gd::IBackingStore*>(extension);
        void* snapshot = nullptr;
        if (driver->Punt(kIIDSnapshotExtension, &snapshot)) mpDriverSnapshotExtension = snapshot;
    }
    FollowStore();
}

bool cSC43DRender::CreateBackingStore() {
    // 0x1007699ee: the size is the driver viewport (GetViewport returns x, y, x + w, y + h). The GL renderbuffers are
    // the driver's IBackingStore service in this port (the recovered logic lives in cSC43DBackingStore).
    if (!mpBackingStoreExtension || !mpGDriver) return false;
    std::uint32_t viewport[4] = {0, 0, 0, 0};
    mpGDriver->GetViewport(viewport);
    const bool ok = mpBackingStoreExtension->Create(viewport[2] - viewport[0], viewport[3] - viewport[1]);
    if (spInstance) {
        spInstance->LoseStore();
        spInstance->backingStoreValid_ = ok;
    }
    return ok;
}

void cSC43DRender::LoseStore() {
    if (DropParts("another store")) storeStale_ = true;   // nor was the shown one of this view
    second_ = keepsPicture_ = pictured_ = false;
    kept_ = false;
    FreeFar();
}

// Port: for who takes the driver or hears that its store is another. One that is missing is made, if there is room for it by now. Where there is none it is as if
// it were switched off: every picture draws all of the view, also those without the city.
void cSC43DRender::FollowStore() {
    if (mpBackingStoreExtension && !mpBackingStoreExtension->Exists()) {
        mpGDriver->SetViewport();   // it is made of that size, and a window may have left its own
        CreateBackingStore();
    }
    storeMade_ = mpBackingStoreExtension && mpBackingStoreExtension->Exists();
    mbBackingStoreEnabled = storeWanted_ && storeMade_;
}

void cSC43DRender::StoreIsNew() {
    LoseStore();
    FollowStore();
    backingStoreValid_ = false;
    if (!movers_ || platform::OwnsCityLock()) ForceFullRedraw();   // else the next step is asked for a whole picture (AsksWhole), and what is on the screen stays until then
}

bool cSC43DRender::HasBackingStore() { return mpBackingStoreExtension != nullptr; }

// ---------------------------------------------------------------------------------------------
// Init / Shutdown
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::Init() {
    // 0x10076002a
    if (initialized_) return true;
    if (!mbStaticInitialized) StaticInit(nullptr);

    quadGrid_ = CreateQuadGrid();
    SetFixedViewToContainerOffsets();

    // SL::spRenderProperties: the port host supplies the set; Init takes its own reference (0x1007601e2).
    if (host_) {
        cSC4RenderProperties* properties = host_->RenderProperties();
        if (properties != renderProperties_) {
            if (renderProperties_) renderProperties_->Release();
            renderProperties_ = properties;
            if (renderProperties_) renderProperties_->AddRef();
        }
    }

    IRender3DSettings* settings = host_ ? host_->Settings() : nullptr;
    DefaultSettings defaults;
    if (!settings) settings = &defaults;
    // +0xaf / +0xb0: the buffer-region extension answers "can do partial region writes" at vslot 0x48.
    partialWritesSupported_ = mpBackingStoreExtension != nullptr;
    partialWritesAllowed_ = partialWritesSupported_ && !settings->DisablePartialRegionWrites();

    // The camera / city / property notifications (0x10076025a).
    if (host_) {
        if (cIGZMessageServer2* server = host_->MessageServer()) {
            for (std::uint32_t type : kRender3DMessages) server->AddNotification(this, type);
        }
    }

    // Lighting manager (+0x178, 0x240 bytes in the original, 0x1007602f6).
    if (!lightingManager_ && host_) lightingManager_ = host_->CreateLightingManager();

    // The orthographic camera is +0x130; the 3D camera +0xd8 comes from SetCamera (the camera control owns it), so
    // Init only creates the ortho one (0x1007602f6).
    if (!uiCamera_) {
        uiCamera_ = new s3d::cS3DCamera();
        uiCamera_->AddRef();
        uiCamera_->Init();
        uiCamera_->SetViewport(static_cast<float>(viewportWidth_), static_cast<float>(viewportHeight_));
        uiCamera_->SetOrtho(0.0f, static_cast<float>(viewportWidth_), static_cast<float>(viewportHeight_), 0.0f,
                            0.0f, 32767.0f);
        uiCamera_->MakeIdentity();
        std::memcpy(projectionMatrix_, uiCamera_->ProjectionMatrix(), sizeof(projectionMatrix_));
    }

    pictureCameraHost_.owner = this;
    pictureCameraHost_.pictures = true;
    viewUtilities_->SetHost(&viewUtilitiesCameraHost_);   // the original stores the renderer itself at +8
    viewUtilities_->SetCitySize(kDefaultCitySize, kDefaultCitySize);
    if (cameraControl_) viewUtilities_->UpdateCameraPosition(cameraControl_);
    viewUtilities_->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);

    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    drawContext_->SetRenderPass(0);
    drawContext_->SetDriver(mpGDriver);
    drawContext_->SetRenderProperties(renderProperties_);
    drawContext_->SetCameraControl(cameraControl_);
    drawContext_->SetRenderer(this);
    drawContext_->SetLightingManager(lightingManager_);
    drawContext_->SetViewportSize(viewportWidth_, viewportHeight_);
    viewUtilitiesSeam_ = std::make_unique<ViewUtilitiesSeam>(*this);
    drawContext_->SetViewUtilities(viewUtilitiesSeam_.get());
    drawContext_->SetGraphicSystem(graphicSystem_);   // +0x28 (GOG Windows 0x007c6410)
    drawContext_->SetZoomAndRotation(viewUtilities_->Zoom(), viewUtilities_->Rotation());
    drawContext_->Init();

    ReadProperties();
    dirtyMaxArea_ = 0x7fffffff;   // +0x304
    unknown320_ = 40000;          // +0x320
    initialized_ = true;
    return true;
}

SC4QuadGrid* cSC43DRender::CreateQuadGrid() {
    // 0x1007604c2 (cityContainerScale_ is the port's, 1 for every retail city)
    const float size = static_cast<float>(mapScaleFactor_ * cityContainerScale_) * 8192.0f;
    // +0x190, the same value the original caches. Port (built-in mod "simthread"): a step makes a grid of the same size anew while a picture
    // reads it, so only another size is written.
    if (unknown190_ != size) unknown190_ = size;
    SC4QuadGrid* grid = new SC4QuadGrid(1.0f, 1.0f);
    grid->SetSize(size, static_cast<float>(mapScaleFactor_) * 32.0f);
    return grid;
}

void cSC43DRender::SetFixedViewToContainerOffsets() {
    // 0x10076002a's loop; cityContainerScale_ is the port's, 1 for every retail city
    const float scale = static_cast<float>(mapScaleFactor_ * cityContainerScale_);
    for (int i = 0; i < 4; ++i) {
        fixedViewToContainerX_[i] = scale * kFVToCXBase[i];
        fixedViewToContainerY_[i] = scale * kFVToCYBase[i];
    }
}

void cSC43DRender::FitContainerToCity(float sizeX, float sizeZ) {
    // The original's container holds a city of up to 4096 m (256 cells) at map scale 1; a model of a larger city
    // (the 512x512 tiles mod) past its sides was clamped into the last cells or not inserted at all, depending on
    // the view rotation. A larger city gets a container scaled by the smallest whole multiple that holds it.
    const float side = std::max(sizeX, sizeZ);
    const int scale = side > 4096.0f ? static_cast<int>(std::ceil(side / 4096.0f)) : 1;
    if (scale == cityContainerScale_) return;
    cityContainerScale_ = scale;
    SetFixedViewToContainerOffsets();
    // Port (built-in mod "moderncamera"; never while the mod has not been on): the classic offsets just set undo the ones a
    // tilted rebuild fitted to the pitch (RebuildQuadGrid), which Draw would find current. 0 is the "no grid pitch yet" of
    // the initial value, so Draw's pitch check takes the tilt up again on the next frame.
    if (moderncamera::PitchGeneration() != 0) gridPitch_ = 0.0f;
    if (!quadGrid_) return;
    if (quadGrid_->ElementCount() > 0) {
        ReplaceQuadGrid(viewUtilities_ ? viewUtilities_->Rotation() : 0);
    } else {
        if (statics_) statics_->AllLists();
        delete quadGrid_;
        quadGrid_ = CreateQuadGrid();
    }
}

bool cSC43DRender::Shutdown() {
    // 0x100760dbc
    if (!initialized_) return true;
    EndBase("the view's end");   // port
    base_.reset();
    if (statics_) {     // port: the references it holds go before the models do
        movers_.reset();
        statics_.reset();
        drawnControl_.reset();
        if (cIGZMessageServer2* server = host_ ? host_->MessageServer() : nullptr) server->RemoveNotification(this, kCityShutdownMessage);
    }
    ClearModelChangeQueue();
    if (quadGrid_) {
        // Every element gives up its model (the reference InsertModel took for the grid) before the grid lets go of the
        // elements. The port also clears the model's link to its element: an occupant's placeable object that is hidden
        // after this renderer is gone (an old city's queued removal reaching the next city's model maker) then finds no
        // element instead of a freed one.
        int count = quadGrid_->ElementCount();
        std::vector<SC4GridElement*> elements(static_cast<std::size_t>(count));
        if (count > 0) quadGrid_->GetAllElements(elements.data(), count);
        for (int i = 0; i < count; ++i) {
            auto* element = static_cast<SC43DGridElement*>(elements[static_cast<std::size_t>(i)]);
            if (s3d::cIS3DModelInstance* model = element->model) {
                if (model->GetCustomData() == element) model->SetCustomData(nullptr);
                model->Release();
            }
            element->model = nullptr;
        }
        quadGrid_->RemoveAllElements();
        delete quadGrid_;
        quadGrid_ = nullptr;
    }
    for (std::list<ViewObjectInfo>& list : viewObjectLists_) ClearViewObjectList(list);
    if (drawContext_) drawContext_->Shutdown();
    if (host_) {
        if (cIGZMessageServer2* server = host_->MessageServer()) {
            for (std::uint32_t type : kRender3DMessages) server->RemoveNotification(this, type);
        }
    }
    if (lightingManager_) {
        delete lightingManager_;
        lightingManager_ = nullptr;
    }
    if (backgroundPicture_) {
        backgroundPicture_->Release();
        backgroundPicture_ = nullptr;
    }
    if (backgroundTexture_ != 0 && mpGDriver) {
        mpGDriver->DeleteTextures(1, &backgroundTexture_);
        backgroundTexture_ = 0;
    }
    if (terrainView_) {
        terrainView_->Release();
        terrainView_ = nullptr;
    }
    if (backgroundViewObject_) {
        backgroundViewObject_->Release();
        backgroundViewObject_ = nullptr;
    }
    if (cameraControl_) {
        cameraControl_->Release();
        cameraControl_ = nullptr;
    }
    if (camera_) {
        camera_->Shutdown();
        if (camera_->Release() == 0) delete camera_;
        camera_ = nullptr;
    }
    if (uiCamera_) {
        if (uiCamera_->Release() == 0) delete uiCamera_;
        uiCamera_ = nullptr;
    }
    if (renderProperties_) {
        renderProperties_->Release();
        renderProperties_ = nullptr;
    }
    viewUtilitiesSeam_.reset();
    initialized_ = false;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------------------------
void cSC43DRender::ReadProperties() {
    // 0x100760546: the render-property group 0x4a639ef2 holds one float[4] per highlight colour.
    if (!host_ || !drawContext_) return;
    cISCPropertyHolder* holder = host_->RenderPropertyHolder();
    if (!holder) return;
    for (int index = 0; index < kHighlightPropertyCount; ++index) {
        cISCProperty* property = holder->GetProperty(kHighlightPropertyBase + index);
        if (!property) continue;
        const cIGZVariant* value = property->GetPropertyValue();
        if (!value) continue;
        const std::uint16_t type = value->GetType();
        if (type != (cIGZVariant::kTypeFloat32 | cIGZVariant::kTypeArrayFlag)) continue;
        if (value->GetCount() != 4) continue;   // the original requires exactly four floats
        const float* data = value->RefFloat32();
        if (!data) continue;
        drawContext_->SetHighlightColor(index, cS3DVector4{data[0], data[1], data[2], data[3]});
    }
}

// ---------------------------------------------------------------------------------------------
// Graphic system / driver
// ---------------------------------------------------------------------------------------------
void cSC43DRender::SetGraphicSystem(IRender3DGraphicSystem* system) {
    // 0x100761392 (PARTIAL: the original also wires the two embedded graphic-port sub-objects and the two name strings
    // the GZ graphic system fills; the port keeps the reference protocol and asks the seam for the two ports).
    if (system) system->AddRef();
    if (graphicSystem_) graphicSystem_->Release();
    graphicSystem_ = system;
    if (system) {
        void* primary = nullptr;
        void* secondary = nullptr;
        system->GetGraphicPorts(&primary, &secondary);
        graphicPortA_ = GraphicPort{system, 0};
        graphicPortB_ = GraphicPort{system, 1};
    } else {
        graphicSystemNameA_.clear();
        graphicSystemNameB_.clear();
        graphicPortA_ = GraphicPort{};
        graphicPortB_ = GraphicPort{};
    }
}

void cSC43DRender::SetGDriver(gd::cIGZGDriver* driver) {
    // 0x10076143c
    StaticSetGDriver(driver);
    DefaultSettings defaults;
    IRender3DSettings* settings = host_ ? host_->Settings() : nullptr;
    if (!settings) settings = &defaults;
    partialWritesSupported_ = mpBackingStoreExtension != nullptr;
    partialWritesAllowed_ = partialWritesSupported_ && !settings->DisablePartialRegionWrites();
    if (camera_) {
        gd::sGDMode mode{};
        if (mpGDriver) mpGDriver->GetVideoModeInfo(mode);   // vslot 0x208, the depth size source
        camera_->SetDepthSize(65536.0f);
    }
    if (drawContext_) drawContext_->SetDriver(mpGDriver);
}

// ---------------------------------------------------------------------------------------------
// Camera / viewport / clip
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::Drawing() const { return drawnControl_ && platform::OnMainThread() && (drawsFree_ || !platform::OwnsCityLock()); }
SC4ViewUtilities* cSC43DRender::GetViewUtilities() const { return Drawing() ? const_cast<SC4ViewUtilities*>(&drawnView_) : viewUtilities_; }
IS4LightingManager* cSC43DRender::GetLightingManager() const { return lightingManager_; }
SC4DrawContext* cSC43DRender::GetDrawContext() const { return drawContext_; }

void cSC43DRender::GetViewportSize(std::uint32_t& width, std::uint32_t& height) const {
    width = static_cast<std::uint32_t>(viewportWidth_);
    height = static_cast<std::uint32_t>(viewportHeight_);
}

void cSC43DRender::SetViewportSize(std::uint32_t width, std::uint32_t height) {
    viewportWidth_ = static_cast<int>(width);
    viewportHeight_ = static_cast<int>(height);
    drawFrustumRect_[2] = viewportWidth_;
    drawFrustumRect_[3] = viewportHeight_;
}

void cSC43DRender::SetSubpixelImageBias(float x, float y) {
    subpixelImageBiasX_ = x;
    subpixelImageBiasY_ = y;
}

s3d::cS3DCamera* cSC43DRender::GetCamera() { return Drawing() ? &pictureCamera_ : camera_; }

void cSC43DRender::SetCamera(s3d::cS3DCamera* camera) {
    // 0x100761720
    if (camera_ == camera) return;
    if (camera) camera->AddRef();
    if (camera_ && camera_->Release() == 0) delete camera_;
    camera_ = camera;
    if (camera_) {
        gd::sGDMode mode{};
        if (mpGDriver) mpGDriver->GetVideoModeInfo(mode);
        camera_->SetDepthSize(65536.0f);
        projectionState_ = static_cast<int>(camera_->GetProjectionState()) - 1;
    }
}

cSC4CameraControl* cSC43DRender::GetCameraControl() { return Drawing() ? drawnControl_.get() : cameraControl_; }

// The drawing's own view becomes the city's: whoever has the city may change that one, and the main thread is about to give it up. What the
// main thread moved is in the city's by then (TakeCameraMail).
void cSC43DRender::MirrorView() {
    if (!movers_ || !camera_ || !cameraControl_ || !viewUtilities_) return;
    if (!drawnControl_) drawnControl_ = std::make_unique<cSC4CameraControl>();
    EndPreview("given up");
    drawnControl_->Mirror(*cameraControl_, pictureCamera_);
    drawnView_ = *viewUtilities_;
    drawnView_.SetHost(&pictureCameraHost_);
    std::copy_n(fixedViewToContainerY_, 4, drawnContainerY_);
    glide_.reset();
    const std::optional<CityMove> move = mail_.See().move;   // (with the city: nobody else is at it)
    if (CityJumped() || (move && !move->Follows())) along_ = false;
    if (!along_) {
        movesSeen_ = moves_;
        jump_ = 0;
        mail_.Do([](CameraMail& mail, bool) { mail.move.reset(); });
    }
    if (along_) return GoAlong(movers_->drawing.at);   // it stays where the last picture has it, and goes on from there
    toldTarget_ = cameraControl_->ViewTarget();
}

// A named take ends without a picture. After a zoom or a rotation in it the kept picture stays, with the view it was made for.
void cSC43DRender::LeaveView() {
    if (cityView_ != shownView_) return;   // the same after a step's
    if (kept_ && !(keptKey_ == KeyOf(*drawContext_))) return;
    MirrorView();
    if (drawnControl_) ShakeDrawnView();   // the city's goes on to the shake of the next picture
}

// Without a store the kept picture's static view is drawn anew, by a camera that shakes with it; else what is stored is shown shaken.
void cSC43DRender::ShakeDrawnView() {
    const bool level = !kept_ || keptStored_;
    drawnControl_->SetCameraPositionTweakAdd(static_cast<float>(level ? 0 : -keptShakeX_) + subpixelImageBiasX_, static_cast<float>(level ? 0 : keptShakeY_) + subpixelImageBiasY_);
    drawnView_.UpdateCameraPosition(drawnControl_.get());
}

// The view scrolls without the city (ScrollsFreely), and the city's camera follows by mail: the newest target, with the next step or named take.
static bool Differ(const cS3DVector3& a, const cS3DVector3& b) { return a.x != b.x || a.y != b.y || a.z != b.z; }
bool cSC43DRender::ScrollView(float angle, float distance) {
    const cS3DVector3 before = drawnControl_->ViewTarget();
    const bool scrolled = drawnControl_->ScrollByViewportAngle(angle, distance);
    if (Differ(drawnControl_->ViewTarget(), before)) MailTarget();
    return scrolled;
}
void cSC43DRender::LookFreely(const cS3DVector3& target) {
    drawnControl_->SetViewTargetPosition(target);
    MailTarget();
}
void cSC43DRender::MailTarget() {
    glide_.reset();
    along_ = false;
    const cS3DVector3 target = drawnControl_->ViewTarget();
    scrolled_.Push({target, ++scrolls_, movesSeen_});
    bool waits = true;   // also where a step is just taking what was asked
    mail_.Try([&](const CameraMail& mail) { waits = mail.Asked() || mail.cityView != shownView_; });
    if (waits) scrolledTo_ = target;
    else scrolledTo_.reset();
}
bool cSC43DRender::ViewWaits(bool scroll) { return (scroll && !scrolled_.Empty()) || ViewIsAsked() || held_; }
bool cSC43DRender::ScrollsFreely() const { return drawnControl_ && kept_ && stepsStatics_ && platform::CityRunsAlone(); }

void cSC43DRender::TakeCameraMail() {
    platform::AssertCityOwner("cSC43DRender::TakeCameraMail");
    const std::vector<Scroll> scrolls = scrolled_.Take();
    if (scrolls.empty()) return;
    const cS3DVector3* target = &scrolls.back().target;
    heardScroll_ = scrolls.back().number;
    if (jump_ > scrolls.back().moves) target = nullptr;   // scrolled before the drawing has seen the jump: it goes on from there
    if (!target || !cameraControl_ || CityJumped()) return;   // (the drawing comes to where that went, and scrolls on from there)
    cameraControl_->SetViewTargetPosition(*target);
    toldTarget_ = *target;
}
bool cSC43DRender::CityJumped() const {
    return cameraControl_ && Differ(cameraControl_->ViewTarget(), toldTarget_) && !Differ(cameraControl_->ViewTargetVelocity(), {});
}

// The city moves its camera itself: it follows a car, or jumps to a disaster, a Sim, what an advice is about. The drawing goes along with
// the step's picture of it: in a follow on the line to the new place, with what is followed (GoAlong), or, while the player drives that, at
// once and on at its speed until the next. A scroll that the city had not heard of then ends a follow (its message
// does that in the city), and goes on from where a jump came to: the original scrolls from the target there is (Windows 0x7cd330).
void cSC43DRender::TakeCityMove() {
    const std::optional<CityMove> move = mail_.Last().move;   // (TakesStep has just looked)
    const bool scrolled = move && move->heard != scrolls_;
    if (move) {
        movesSeen_ = move->number;
        mail_.Do([](CameraMail& mail, bool) { mail.move.reset(); });
    }
    if (move ? scrolled && move->Follows() : !glide_) return;
    along_ = move && move->Follows() && movers_->drawing.link.Next().body.ViewRow();
    if (along_) return glide_.reset();
    drawnControl_->SetViewTargetPosition(move ? move->target : glide_->target);   // (a follow that ended rests where the city's camera does)
    glide_.reset();
    if (scrolled) return MailTarget();
    if (move && move->Follows()) glide_ = move, glideSince_ = platform::PerfNowMs();
}
void cSC43DRender::Glide() {
    if (!glide_) return;
    const float seconds = static_cast<float>(std::min(platform::PerfNowMs() - glideSince_, platform::kStepMaxMs)) * 0.001f;
    const cS3DVector3 &at = glide_->target, &by = glide_->velocity;
    drawnControl_->SetViewTargetPosition({at.x + by.x * seconds, at.y + by.y * seconds, at.z + by.z * seconds});
}
// The view's row is written while the city's camera has a speed: in a follow, and after one until something else moves it. So the view arrives.
void cSC43DRender::WriteViewRow(scene::MoverPicture& picture) {
    if (!platform::CitySimBeside() || !cameraControl_ || !Differ(cameraControl_->ViewTargetVelocity(), {}) || movers_->Drives()) return;
    const cS3DVector3& at = cameraControl_->ViewTarget();
    scene::MovingPlace& row = picture.places.emplace_back();
    row.number = scene::kTheView;
    row.place[0] = at.x, row.place[1] = at.y, row.place[2] = at.z;
    row.flags = scene::MovingPlace::kFollowed;
    row.relocations = static_cast<std::uint8_t>(heardScroll_);   // a follow that comes after a scroll starts anew
}
// The same part of the way as of the automata of the picture, or the followed one would not stand still in it.
void cSC43DRender::GoAlong(double now) {
    const scene::MoverDrawing& drawing = movers_->drawing;
    const scene::MoverPicture& picture = drawing.link.Current().body;
    if (!picture.ViewRow()) return;
    const auto pose = drawing.places.At(picture.places.size() - 1, drawing.places.Fraction(now));
    const cS3DVector3 at{pose.place[0], pose.place[1], pose.place[2]};
    if (Differ(drawnControl_->ViewTarget(), at)) drawnControl_->SetViewTargetPosition(at);
}
bool cSC43DRender::CityMove::Follows() const { return Differ(velocity, {}); }

CameraZoomRotation cSC43DRender::AskedView() {
    const CameraMail* mail = &mail_.See();
    const bool city = platform::OwnsCityLock();
    const cSC4CameraControl* control = city ? cameraControl_ : drawnControl_.get();
    const CameraLook look = !city && preview_ ? preview_->from : control ? control->Look() : CameraLook{};
    CameraZoomRotation view = mail->view ? *mail->view : !control || (!city && mail->cityView != shownView_) ? mail->takenView : CameraZoomRotation{look.VirtualZoom(), look.rotation};
    // (the zoom that the mod's asks end at is known when they are done: a key's step waits with them, and is made from there)
    if (mail->switched != moderncamera::g_switched) {
        mail_.Do([](CameraMail& changed, bool) { changed.DropOld(); });
        mail = &mail_.Last();
    }
    view.rotation = (view.rotation + mail->turns) & 3;
    return view;
}
// What was asked of the mod "moderncamera" before it went off counts no more, nor when it is on again by now.
void cSC43DRender::CameraMail::DropOld() {
    const std::uint32_t now = moderncamera::g_switched;
    if (std::exchange(switched, now) == now) return;
    camera.clear();
    turns = 0;
    if (!view) askedAt = 0.0;
}
// scrolledTo_ is still of an ask that came to nothing (the drawing's own: the simulation thread leaves it).
void cSC43DRender::NoteAsk() {
    if (!platform::OnMainThread()) return;
    mail_.Try([this](const CameraMail& mail) {
        if (!mail.Asked() && mail.cityView == shownView_) scrolledTo_.reset();
    });
}
// A zoom or a turn that waits gets its step at once, not one that only tilts: a drag does that in every picture. While the last step's picture is not
// taken no step could make it (TakeViewMail), so this is also called when one is made and when it is taken. In a change of the mail (TwoSided::Do).
void cSC43DRender::AskStep(CameraMail& mail, double now, bool made) {
    if (mail.askedAt == 0.0 && mail.StepAsked()) mail.askedAt = now;
    if (made) platform::AskCityStep(made_ == taken_ && mail.StepAsked());
}
bool cSC43DRender::CameraMail::StepAsked() const {
    return view || std::ranges::any_of(camera, [](const moderncamera::Ask& ask) {
        return ask.zoomBy != 0 || ask.turnBy != 0 || ask.level >= 0 || ask.notches != 0.0f;
    });
}
void cSC43DRender::AskView(const CameraZoomRotation& view) {
    NoteAsk();
    mail_.Do([this, view, now = platform::PerfNowMs()](CameraMail& mail, bool made) {
        mail.view = view;
        AskStep(mail, now, made);
    });
}
void cSC43DRender::AskCamera(const moderncamera::Ask& ask) {
    NoteAsk();
    mail_.Do([this, ask, now = platform::PerfNowMs(), switched = moderncamera::g_switched.load()](CameraMail& mail, bool made) {
        mail.DropOld();
        if (ask.on) {
            mail.onOff = ask;
            return;
        }
        if (switched != mail.switched) return;
        mail.camera.push_back(ask);
        mail.turns += ask.turnBy;
        AskStep(mail, now, made);
    });
}

// The drawing has taken the last step's picture: nothing of its view's is read while this one becomes another (DoMessage).
void cSC43DRender::TakeViewMail() {
    platform::AssertCityOwner("cSC43DRender::TakeViewMail");
    if (!movers_ || !cameraControl_) return;
    // What stays for a later step is asked for again when that can take it: at once here, or when the picture is taken.
    const auto leave = [this] {
        bool left = true;   // also where the main thread is just asking
        mail_.Try([&](const CameraMail& mail) { left = mail.StepAsked(); });
        platform::CityLockData().pace.left = left;
        mail_.Do([this, now = platform::PerfNowMs()](CameraMail& mail, bool made) { AskStep(mail, now, made); });
    };
    if (made_ != taken_) return leave();
    const bool told = !Differ(cameraControl_->ViewTarget(), toldTarget_);   // else a tick has moved it
    const int zoom = cameraControl_->GetVirtualZoom(), rotation = cameraControl_->Rotation();
    CameraZoomRotation view{zoom, rotation};
    std::vector<moderncamera::Ask> asks;
    std::optional<moderncamera::Ask> switched;
    const bool whole = asksWhole_ && ground_;
    bool another = false, waits = true;
    platform::ToolEventQueue().WhileNoMouseWaits([&] {   // else the mail stays for a later step, as where the main thread is at it
        waits = !mail_.Try([&](CameraMail& mail) {
            switched = std::exchange(mail.onOff, std::nullopt);
            if (switched && switched->on == moderncamera::On()) switched.reset();   // a named take has done it, or it was changed back
            if (switched) moderncamera::SetOn(*switched->on);
            mail.DropOld();
            view = std::exchange(mail.view, std::nullopt).value_or(view);
            asks = std::exchange(mail.camera, {});
            mail.turns = 0;
            const double askedAt = std::exchange(mail.askedAt, 0.0);
            const auto idle = [zoom](const moderncamera::Ask& ask) {   // a key's step at the end of the range, while nothing came before it
                return ask.zoomBy != 0 && !ask.ZoomFrom(zoom);
            };
            if (view.zoom == zoom) asks.erase(asks.begin(), std::find_if_not(asks.begin(), asks.end(), idle));
            another = whole || view.zoom != zoom || view.rotation != rotation || !asks.empty() || switched;
            if (!another) return;
            mail.takenLook = LookAfter(cameraControl_->Look(), view, asks);
            if (mail.takenAt == 0.0) mail.takenAt = askedAt;
            mail.takenView = view;
            mail.cityView = ++cityView_;
        });
    });
    if (waits) leave();
    if (whole && another) stepsStatics_ = turnView_ = true;   // the view that is there, as another one: all of it is sent (PublishStatics)
    if (view.zoom != zoom && view.rotation != rotation) cameraControl_->SetZoomAndRotation(view.zoom, view.rotation);
    else if (view.zoom != zoom) cameraControl_->SetZoom(static_cast<float>(view.zoom));
    else if (view.rotation != rotation) cameraControl_->SetRotation(view.rotation);
    if (switched && !*switched->on) {   // cSC4View3DWin::SwitchModernCamera: back to the nearest shipped zoom level
        const float seen = moderncamera::OnScreenZoomLevel(cameraControl_->Zoom(), cameraControl_->GetCustomMagnification(), kViewportCellPixelWidth);
        cameraControl_->SetZoom(static_cast<float>(std::max(switched->zoomMin, std::min(moderncamera::NearestClassicZoomLevel(seen, kViewportCellPixelWidth), switched->zoomMax))));
    }
    for (const moderncamera::Ask& ask : asks) {   // one by one, as cSC4View3DWin's commands, ModernCameraZoom and UpdateModernCamera do with the city
        if (ask.turnBy != 0) {
            cameraControl_->SetRotation((cameraControl_->Rotation() + ask.turnBy) & 3);
            continue;
        }
        if (ask.level >= 0 || ask.zoomBy != 0) {
            if (const auto to = ask.ZoomFrom(cameraControl_->GetVirtualZoom())) cameraControl_->SetZoom(static_cast<float>(*to));   // a level puts the magnification back to 1
            continue;
        }
        if (ask.settle || !moderncamera::On()) continue;
        moderncamera::AddPitch(cameraControl_->PitchAngle(), ask.tilt);
        if (ask.notches != 0.0f) {
            const moderncamera::ZoomTarget target = moderncamera::ZoomInView(cameraControl_->Zoom(), cameraControl_->GetCustomMagnification(), ask.notches, ask.zoomMin, ask.zoomMax);
            if (target.zoom != cameraControl_->Zoom()) cameraControl_->SetZoom(static_cast<float>(target.zoom));
            cameraControl_->SetCustomMagnification(target.magnification);
        }
    }
    const bool settles = !asks.empty() || switched;
    if (settles) {
        float low = 0.0f, high = 0.0f;
        if (Render3DHost()->TerrainHeights(low, high)) moderncamera::SetTerrainHeights(low, high);
        cameraControl_->SettleModernCamera();
    }
    if (told) toldTarget_ = cameraControl_->ViewTarget();   // what a zoom moves comes with its picture (ShowStepView)
    if (another) TakeCameraMail();   // where the view has scrolled to while this was made: the step's picture is of that place
    const bool turnedPitch = PitchTurned();
    if (!settles && !turnedPitch) return;
    // a pitch or a magnification is another view, as a zoom is
    mail_.Do([taken = CameraZoomRotation{cameraControl_->GetVirtualZoom(), cameraControl_->Rotation()}, look = cameraControl_->Look(), number = ++cityView_](CameraMail& mail, bool) {
        mail.takenView = taken;
        mail.takenLook = look;
        mail.cityView = number;
    });
    if (!turnedPitch) return;   // else DoViewPitchChange's part that is the city's; the drawing's is ShowStepView's
    if (!modelChanges_.empty()) ProcessModelChangeQueue();
    const int stage = viewUtilities_->Zoom(), turned = viewUtilities_->Rotation();
    RebuildQuadGrid(stage, (turned + 1) & 3, stage, turned);
    viewUtilities_->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
}

bool cSC43DRender::PitchTurned() const {
    return moderncamera::PitchGeneration() != 0 && viewUtilities_ &&
           (viewUtilities_->PitchAngle() != gridPitch_ || (gridTilted_ && !moderncamera::On()));
}

struct cSC43DRender::StepView {
    s3d::cS3DCamera camera;
    cSC4CameraControl control;   // its camera is that one
    SC4ViewUtilities utilities;
    float containerY[4] = {};    // the grid's offsets, which go with its pitch
    std::uint32_t number = 0;
    scene::StaticReach reach;    // what was sent of its static view
    int refused = 0;             // pictures of it since one was shown (ReachesScroll, KeepsTilt)
};

void cSC43DRender::TurnTo(int zoom, int rotation) {
    UpdateBackingStoreForZoom(zoom);
    captureDirtyRectangles_ = true;
    backingStoreValid_ = viewContainerRectValid_ = drawContainerRectValid_ = storeStale_ = false;
    viewOffsetX_ = viewOffsetY_ = viewPixelOffsetX_ = viewPixelOffsetY_ = 0;
    drawContext_->SetZoomAndRotation(zoom, rotation);
    ++changeCounter_;
    ClearDirtyRectangleQueue();
}

void cSC43DRender::TakeCityView(bool whole) {
    platform::AssertCityOwner("cSC43DRender::TakeCityView");
    Render3DHost()->FinishModelWalks();
    if (whole || cityView_ != shownView_) Render3DHost()->FinishViewModels();   // a new view is not shown half loaded
    if (cityView_ == shownView_) return;
    EndPreview("real view");
    TurnTo(viewUtilities_->Zoom(), viewUtilities_->Rotation());
    stepsStatics_ = turnView_ = false;
    sentView_ = cityView_;
    shownView_ = sentView_;
    mail_.Do([](CameraMail& mail, bool) { mail.takenAt = 0.0; });
    if (stepView_) stepView_->refused = 0;
    scrolledTo_.reset();
    if (platform::CitySimThreadMode() == platform::SimThreadMode::Normal) Render3DHost()->DrawnViewChanged();   // as in ShowStepView
}

static constexpr float kScrollMargin = 0.125f;   // of the view, on each of its sides: what a picture looks at beyond it, for a scroll (ExtractMovingView)

// With the city. The margin that ExtractMovingView looks at on every side of the view, and the rest of a quadrant. Ground above or below that
// in the view's middle is seen from further away: as far as the city's highest and lowest point allow, wherever they are.
int cSC43DRender::PictureReach() const {
    const SC4ViewUtilities* view = GetViewUtilities();
    float low = 0.0f, high = 0.0f;
    if (!view || !quadGrid_ || !Render3DHost()->TerrainHeights(low, high)) return 0;
    const float middle = view->ViewportTerrainCenter()[1], relief = std::max(high - middle, middle - low), pitch = view->PitchAngle();
    const float metres = view->WorldPerViewportUnit() * (0.5f + kScrollMargin), c = std::cos(kSC4YViewAngle[0]), s = std::fabs(std::sin(kSC4YViewAngle[0]));
    const float across = static_cast<float>(viewportWidth_) * metres + quadGrid_->CellSize();
    const float down = (static_cast<float>(viewportHeight_) * metres + quadGrid_->CellSize() + relief * std::cos(pitch)) / std::max(std::sin(pitch), 0.01f);
    return static_cast<int>(std::ceil(std::max(across * c + down * s, across * s + down * c) / 16.0f));
}

// With the city, too. By the camera itself: near the city's edge the view's terrain centre is not in the window's middle. The margin is for what the
// view may move before the model maker's load begins anew (UpdateFocusOfBackgroundLoad). Ground is seen further down the lower it lies: so it reaches
// from the city's lowest point at the window's top to a tall building on the highest at its bottom.
PictureOutline cSC43DRender::Outline() const {
    constexpr float kMargin = 5.0f, kTower = 256.0f;   // cells; metres
    const SC4ViewUtilities* view = GetViewUtilities();
    float low = 0.0f, high = 0.0f;
    if (!view || !Render3DHost()->TerrainHeights(low, high)) return {};
    const scene::ViewProjection at = view->Projection();
    const float half = view->WorldPerViewportUnit() * 0.5f, sine = std::max(at.sinPitch, 0.01f), down = static_cast<float>(viewportHeight_) * half;
    const float from = (at.cosPitch * (low - at.eye[1]) - down) / sine, to = (at.cosPitch * (high + kTower - at.eye[1]) + down) / sine, middle = (from + to) * 0.5f;
    return {static_cast<float>(viewportWidth_) * half / 16.0f + kMargin, (to - from) / 32.0f + kMargin, (at.eye[0] + at.sinYaw * middle) / 16.0f,
            (at.eye[2] + at.cosYaw * middle) / 16.0f, at.cosYaw, at.sinYaw};
}

// The first picture of a view is shown where the old one has scrolled to meanwhile: the step looked at all of that place. If not, the old
// view stays, and scrolls on, for the next step's, which is made there: a step later, as the slow part of the view is done. The margin
// is more than a step's scroll, but for one that runs on while the view zooms in from the farthest stage to the nearest; for that the
// fourth picture is shown where it was made, and what was scrolled since is given up, for the city's camera too.
bool cSC43DRender::ReachesScroll() {
    if (const std::optional<CityMove>& move = mail_.Last().move; move && !move->Follows()) scrolledTo_.reset();   // (TakeCityMove)
    if (!scrolledTo_ || !quadGrid_) return true;
    const scene::MoverPicture& picture = movers_->drawing.link.Next().body;
    const SC4RectFloat visible = StepRect();
    int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
    if (x0 >= picture.madeX0 && z0 >= picture.madeZ0 && x1 <= picture.madeX1 && z1 <= picture.madeZ1) return true;
    if (++stepView_->refused <= 3) return false;
    scrolledTo_ = stepView_->control.ViewTarget();
    return true;
}
SC4RectFloat cSC43DRender::StepRect() const {   // of the step's view, where the old one has scrolled to
    const cS3DVector3 &made = stepView_->control.ViewTarget(), &at = scrolledTo_ ? *scrolledTo_ : made;
    float from[3] = {made.x, made.y, made.z}, to[3] = {at.x, at.y, at.z};
    stepView_->utilities.ProjectPointToViewportCoordinates2D(from);
    stepView_->utilities.ProjectPointToViewportCoordinates2D(to);
    SC4RectFloat visible;
    ContainerRectOf(stepView_->utilities, stepView_->containerY, to[0] - from[0], to[1] - from[1], visible);
    return visible;
}

// A step may come with an older angle than the one shown ahead. If ShowAskedZoom cannot show that one or a later one over it at once, the old view stays
// with its angle for the next step's, which has taken what was asked for until then: no newer angle is shown meanwhile. The fourth is shown as it is.
bool cSC43DRender::KeepsTilt() {
    if (!preview_ || !quadGrid_ || ShowsOldView()) return true;
    double first = 0.0, last = 0.0;
    const float asked = AskedLook(preview_->from, first, last).pitch, made = stepView_->control.Look().pitch, shown = ShownPitch();
    const auto older = [&](float pitch) { return std::fabs(asked - pitch) > std::fabs(asked - shown); };
    if (!older(made)) return true;
    float low = 0.0f, high = 0.0f;
    if (const float ahead = TiltAhead(made, asked); !older(ahead) && ExpectedMs(stepView_->control.Look()) <= zoomAheadCostMs && Render3DHost()->TerrainHeights(low, high)) {
        SC4RectFloat visible = StepRect();
        SeeTilted(stepView_->utilities, stepView_->control.ViewTarget().y, {ahead}, low, high, visible);
        int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
        if (stepView_->reach.Holds(x0, z0, x1, z1)) return true;
    }
    return ++stepView_->refused > 3;
}

// The static view further out than the first picture of a view may look comes with the next one (PublishStatics). Until that is taken a view
// that goes there, by a fast scroll or a jump, is shown where it was last, as before a view's first picture. The place that it was moved
// back from, if it was: its own again once this picture is drawn.
std::optional<cS3DVector3> cSC43DRender::StaysInReach() {
    if (!drawnControl_ || !quadGrid_) return held_ = false, std::nullopt;
    const cS3DVector3 at = drawnControl_->ViewTarget();
    const bool reached = InReach();
    held_ = !reached || preview_ || pictured_ || ShowsOldView() || farShown_;   // (also in the picture that ends that: until it is on the screen)
    if (reached) return shownAt_ = at, std::nullopt;
    ++statics_->stayed;
    drawnControl_->SetViewTargetPosition(shownAt_);
    if (InReach(true)) return at;   // always where the packet has all that moves (CopyReach)
    // The packet is of a place far from the last one, which has nothing that moves there: a zoom shown ahead ends, and a view that looks too far all
    // the same comes to the packet's place first.
    drawnControl_->SetViewTargetPosition(at);
    if (preview_) LeavePreview("a jump");
    const cS3DVector3 further = drawnControl_->ViewTarget();
    if (!InReach()) drawnControl_->SetViewTargetPosition(movers_->drawing.link.Current().body.target);
    shownAt_ = drawnControl_->ViewTarget();
    return further;
}

// All that the drawing's view may look at was sent: of the static view, and of what moves (or of that alone).
bool cSC43DRender::InReach(bool moving) const {
    SC4RectFloat visible;
    ContainerRectOf(drawnView_, drawnContainerY_, 0.0f, 0.0f, visible);
    int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
    return (moving || statics_->drawing.link.Current().body.reach.Holds(x0, z0, x1, z1)) && movers_->drawing.link.Current().body.copied.Holds(x0, z0, x1, z1);
}

// What a picture that draws all of this view will take, by the last such one of the nearest zoom: one step further out sees four times as much. (More
// than it is where the city ends in the view; the zoom's own picture sets that right.) Without any: too long.
double cSC43DRender::ExpectedMs(const CameraLook& look) const {
    for (int away = 0; away < 5; ++away)
        for (const int zoom : {look.zoom - away, look.zoom + away})
            if (zoom >= 0 && zoom < 5 && wholeMs[zoom] > 0.0) return std::ldexp(wholeMs[zoom], 2 * (zoom - look.zoom)) / (look.magnification * look.magnification);
    return std::numeric_limits<double>::infinity();
}

// Before a picture without the city. A zoom that was asked for and is not made after zoomAheadMs is shown all the same, until its step's picture
// is there (ShowStepView): the scene that is kept, with nothing but the drawing's camera as that will be. The city hears nothing of it, and the
// tools nothing of the pointer (held_, ViewPlace). A newer one takes its place at once. The old picture stays while a turn is asked for too, while
// the mod "moderncamera" goes on or off, where the static view was not sent as far as this one would look, and where its picture would take too long:
// the main thread would stand still for it, and then for the real one. (Unless the way back from the one shown takes longer.)
// The tilt in what is asked for does not wait, whatever else is asked for: until that is shown the kept scene is tilted alone. If the angle may not be
// shown (its cost, its reach) the picture stays with the last one: it never goes back to an older one (KeepsTilt, too).
void cSC43DRender::ShowAskedZoom(double now) {
    if (!mail_.Try([](const CameraMail&) {}) && made_ == taken_) return;   // a step is just taking what was asked (none does while a picture waits)
    const CameraLook from = preview_ ? preview_->from : drawnControl_->Look();
    double first = 0.0, last = 0.0;
    const CameraLook asked = AskedLook(from, first, last);
    if (first == 0.0) hurries_ = false;
    ShowFar(asked, last);
    if (ShowsFar(asked) && asked != from) return;   // until the step's picture is there
    const bool free = ScrollsFreely(), turns = asked.rotation != from.rotation, zoomed = preview_ && !from.OnlyTilts(preview_->look), more = zoomed || hurries_;
    const auto sameZoom = [&asked](const CameraLook& look) { return look.zoom == asked.zoom && look.magnification == asked.magnification; };
    CameraLook tilt = from;
    if (free && asked.tilted && asked.pitch != from.pitch) {
        tilt.pitch = preview_ && stepView_->refused != 0 ? preview_->look.pitch : TiltAhead(from.pitch, asked.pitch);
        tilt.tilted = true;
    }
    if (!free || first == 0.0 || turns || sameZoom(from)) {
        leftOut_.reset();
    } else if (more || now - first >= zoomAheadMs) {
        CameraLook look = asked;
        if (asked.tilted) look.pitch = tilt.pitch;   // (else each zoom has its own)
        if (preview_ && preview_->look == look) return;
        const bool stands = zoomed && sameZoom(preview_->look);   // all but the angle
        if (leftOut_ != asked) {   // for good: the way back to the kept scene may have noted another cost since
            leftOut_.reset();
            if (const double expected = ExpectedMs(asked); expected <= std::max(zoomAheadCostMs, zoomed && !stands ? ExpectedMs(from) : 0.0)) {
                if (ShowAhead(from, look, now, first == 0.0 ? 0.0 : now - (more ? last : first))) return;
            } else {
                if (platform::PerfLogOn())
                    platform::PerfNote("zoom not shown ahead: from zoom %d to zoom %d x%.2f, expected %.0f ms", from.zoom, asked.zoom, static_cast<double>(asked.magnification), expected);
                leftOut_ = asked;
            }
        }
        if (stands) return;
    }
    if (tilt == from) {
        if (preview_) LeavePreview(turns ? "turn" : "given up");
    } else if ((!farShown_ || (sameZoom(from) && !turns)) && !(preview_ && preview_->look == tilt) && ExpectedMs(from) <= zoomAheadCostMs) {
        ShowAhead(from, tilt, now, 0.0);
    }
}
// What the city's view will be with all that was asked for, seen from the kept scene's own; and the clicks: of all that is not shown, and of what waits yet.
CameraLook cSC43DRender::AskedLook(const CameraLook& from, double& first, double& last) {
    CameraLook asked = from;
    const CameraMail& mail = mail_.Last();
    if (mail.cityView != shownView_) asked = mail.takenLook, first = last = mail.takenAt;
    if (mail.Asked()) asked = mail.onOff ? from : LookAfter(asked, mail.view, mail.camera);
    if (mail.askedAt != 0.0) last = mail.askedAt, first = first == 0.0 ? last : first;
    return asked;
}
float cSC43DRender::TiltAhead(float from, float asked) { return std::clamp(asked, from - kTiltAhead, from + kTiltAhead); }

// False: the static view was not sent as far, and what is shown stays.
bool cSC43DRender::ShowAhead(const CameraLook& from, const CameraLook& look, double now, double afterMs) {
    float low = 0.0f, high = 0.0f;
    if (!quadGrid_ || !Render3DHost()->TerrainHeights(low, high)) return false;
    const cS3DVector3 was = drawnControl_->ViewTarget();
    const CameraLook shown = drawnControl_->Look();
    const cS3DVector3 at = preview_ && !Differ(was, preview_->target) ? preview_->at : was;
    const std::optional<Preview> before = std::exchange(preview_, Preview{from, look, at, at, low, high, now, afterMs, 0.0});
    drawnControl_->SetViewTargetPosition(at);
    drawnControl_->ShowLook(look, low, high);
    preview_->target = drawnControl_->ViewTarget();
    if (!InReach()) {
        preview_ = before;
        drawnControl_->ShowLook(shown, low, high);
        drawnControl_->SetViewTargetPosition(was);
        return false;
    }
    if (before) NotePreview(*before, "new zoom"), hurries_ = hurries_ || !from.OnlyTilts(before->look);
    else KeepFar(from);
    farShown_ = 0;
    storeStale_ = true;
    Render3DHost()->DrawnViewChanged();
    return true;
}

void cSC43DRender::NotePreview(const Preview& p, const char* by) {
    if (!platform::PerfLogOn()) return;
    if (p.from.OnlyTilts(p.look))
        platform::PerfNote("tilt shown ahead: zoom %d, pitch %.6f to %.6f, first picture %.1f ms, shown for %.0f ms, ended by %s", p.look.zoom, static_cast<double>(p.from.pitch),
                           static_cast<double>(p.look.pitch), p.firstMs, platform::PerfNowMs() - p.begun, by);
    else
        platform::PerfNote("zoom shown ahead: from zoom %d x%.2f to zoom %d x%.2f, begun %.0f ms after the click, first picture %.1f ms, shown for %.0f ms, ended by %s", p.from.zoom,
                           static_cast<double>(p.from.magnification), p.look.zoom, static_cast<double>(p.look.magnification), p.afterMs, p.firstMs, platform::PerfNowMs() - p.begun, by);
}
// It is over, by what: the drawing gets another view, or (LeavePreview) goes back to the kept scene's.
void cSC43DRender::EndPreview(const char* by) {
    if (!preview_) return;
    NotePreview(*preview_, by);
    hurries_ = hurries_ || !preview_->from.OnlyTilts(preview_->look);
    preview_.reset();
    storeStale_ = true;
}
void cSC43DRender::LeavePreview(const char* by) {
    const Preview p = *preview_;
    const cS3DVector3 at = drawnControl_->ViewTarget();
    EndPreview(by);
    drawnControl_->ShowLook(p.from, p.low, p.high);
    drawnControl_->SetViewTargetPosition(Differ(at, p.target) ? at : p.at);
    Render3DHost()->DrawnViewChanged();
}

// The step's picture that waits is the first one of a view that was asked for, and whole: from here on the drawing has that view.
void cSC43DRender::ShowStepView() {
    if (!kept_ || !keptStored_ || !backingStoreValid_) storeLit_ = false;   // no picture that could stay meanwhile (BeginParts)
    if (pictured_ || ShowsOldView()) held_ = true;
    keepsPicture_ = false;
    clickedAt_ = mail_.Last().takenAt;
    if (ShowsFar(stepView_->control.Look()) && !ShowsOldView()) {   // the old view's picture, should the kept one not fit any more (ShowFar)
        const bool whole = kept_ && keptStored_ && backingStoreValid_ && !storeStale_;
        DropParts("a new view");
        if (whole && MakeSecondStore()) pictured_ = second_ = true;
    }
    if (!preview_) KeepFar(drawnControl_->Look());
    if (farShown_ && !ShowsFar(stepView_->control.Look())) {
        if (!pictured_ && DropParts("a new view")) storeLit_ = false;   // neither store has a whole picture
        farShown_ = 0;
    }
    EndPreview("real view");
    stepView_->refused = 0;
    shownAt_ = stepView_->control.ViewTarget();
    drawnControl_->Mirror(stepView_->control, pictureCamera_);
    drawnView_ = stepView_->utilities;
    std::copy_n(stepView_->containerY, 4, drawnContainerY_);
    drawnView_.SetHost(&pictureCameraHost_);
    TurnTo(drawnView_.Zoom(), drawnView_.Rotation());
    if (DrawsLevel()) drawnControl_->SetCameraPositionTweakAdd(subpixelImageBiasX_, subpixelImageBiasY_);
    if (scrolledTo_) {
        drawnControl_->SetViewTargetPosition(*scrolledTo_);
        scrolled_.Push({drawnControl_->ViewTarget(), scrolls_, movesSeen_});
        if (!mail_.Last().Asked()) scrolledTo_.reset();   // (TakesStep has just looked)
    }
    storeAt_ = ViewAt();
    keptStored_ = mbBackingStoreEnabled;
    keptKey_ = KeyOf(*drawContext_);
    mail_.Do([](CameraMail& mail, bool) { mail.takenAt = 0.0; });   // (no step takes another ask before this one's picture is taken)
    shownView_ = madeView_;
    kept_ = true;   // after a load it is the first
    awaitsStep_ = false;
    Render3DHost()->DrawnViewChanged();   // its message came before: it was answered with the old view (app/NativeRender3DHost.cpp)
}

void cSC43DRender::SetCameraControl(cSC4CameraControl* control) {
    // 0x1007617b0
    if (cameraControl_ == control) return;
    if (control) control->AddRef();
    if (cameraControl_) cameraControl_->Release();
    cameraControl_ = control;
    if (cameraControl_ && viewUtilities_) viewUtilities_->UpdateCameraPosition(cameraControl_);
}

const float* cSC43DRender::GetProjectionMatrixEntries() const { return nullptr; }   // 0x10076a1ba returns 0
const float* cSC43DRender::GetViewMatrixEntries() const { return nullptr; }        // 0x10076a1c2 returns 0

void cSC43DRender::SetClipRect(const cRZRect& rect) {
    // 0x10076160e
    DefaultSettings defaults;
    IRender3DSettings* settings = host_ ? host_->Settings() : nullptr;
    if (!settings) settings = &defaults;
    if (!settings->ClipRectSupported()) return;
    const int left = rect.left;
    const int right = rect.right;
    const int x = left;
    const int y = viewportHeight_ - rect.bottom;
    const int width = right - left;
    const int height = rect.bottom - rect.top;
    if (mpGDriver) mpGDriver->SetViewport(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y),
                                          static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fw = static_cast<float>(width);
    const float fh = static_cast<float>(height);
    if (camera_) DrawnCamera()->SetSubview(fx, fy, fw, fh);
    if (uiCamera_) uiCamera_->SetSubview(fx, fy, fw, fh);
    cameraView_ = 0;
}

void cSC43DRender::UnsetClipRect() {
    // 0x1007616de
    if (mpGDriver) mpGDriver->SetViewport();   // vslot 0x250
    if (camera_) DrawnCamera()->ClearSubview();
    if (uiCamera_) uiCamera_->ClearSubview();
    cameraView_ = 0;
}

void cSC43DRender::Set3DCameraView() {
    // 0x100766a22
    if (RecordsView()) return SetStepCameraView(*drawContext_, false);   // port
    if (cameraView_ == 2) return;
    if (drawContext_) drawContext_->SetCamera(DrawnCamera());
    cameraView_ = 2;
    if (camera_) viewState_ = DrawnCamera()->GetViewState();
}

void cSC43DRender::Set2DCameraView() {
    // 0x100766a6a
    if (RecordsView()) return SetStepCameraView(*drawContext_, true);   // port
    if (cameraView_ == 1) return;
    if (drawContext_) drawContext_->SetCamera(uiCamera_);
    cameraView_ = 1;
}

void cSC43DRender::SetUICameraView() {
    // 0x100766aa0
    if (cameraView_ == 3) return;
    if (mpGDriver) {
        mpGDriver->MatrixMode(1);
        mpGDriver->LoadMatrix(projectionMatrix_);
        mpGDriver->MatrixMode(0);
        mpGDriver->LoadIdentity();
    }
    if (drawContext_) drawContext_->SetModelViewTransformChanged();
    cameraView_ = 3;
}

// ---------------------------------------------------------------------------------------------
// Zoom / rotation (all forwarded to the camera control; 0x100768e2e..0x100768e9e)
// ---------------------------------------------------------------------------------------------
void cSC43DRender::SetZoom(int zoom) {
    if (cameraControl_) cameraControl_->SetZoom(static_cast<float>(zoom));
}
void cSC43DRender::ZoomIn() {
    if (cameraControl_) cameraControl_->ZoomIn();
}
void cSC43DRender::ZoomOut() {
    if (cameraControl_) cameraControl_->ZoomOut();
}
void cSC43DRender::SetRotation(int rotation) {
    if (cameraControl_) cameraControl_->SetRotation(rotation);
}
void cSC43DRender::RotateLeft() {
    if (cameraControl_) cameraControl_->RotateLeft();
}
void cSC43DRender::RotateRight() {
    if (cameraControl_) cameraControl_->RotateRight();
}
void cSC43DRender::SetZoomAndRotation(int zoom, int rotation) {
    if (cameraControl_) cameraControl_->SetZoomAndRotation(zoom, rotation);
}

// ---------------------------------------------------------------------------------------------
// View-object lists
// ---------------------------------------------------------------------------------------------
void cSC43DRender::InsertIntoViewObjectList(std::list<ViewObjectInfo>& list, cISC4ViewObject3D* object,
                                           std::uint32_t priority) {
    // 0x10075f3e6: the list stays sorted by priority, so the lowest priority is the first node; equal priorities keep
    // insertion order (the new node goes before the first entry with a strictly higher priority).
    object->AddRef();
    auto position = list.begin();
    while (position != list.end() && position->priority <= priority) ++position;
    list.insert(position, ViewObjectInfo{object, priority});
}

bool cSC43DRender::RemoveFromViewObjectList(std::list<ViewObjectInfo>& list, cISC4ViewObject3D* object) {
    // 0x10075f474
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->object == object) {
            list.erase(it);
            object->Release();
            return true;
        }
    }
    return false;
}

void cSC43DRender::ClearViewObjectList(std::list<ViewObjectInfo>& list) {
    // 0x10075f4ce: Release every object, then clear.
    for (ViewObjectInfo& info : list) {
        if (info.object) info.object->Release();
    }
    list.clear();
}

bool cSC43DRender::AddViewObject(cISC4ViewObject3D* object, int list, std::uint32_t priority) {
    // 0x1007693d0: 0 = foreground (+0x258), 2 = overlays (+0x270), 3 = dynamic (+0x228), 5 = static (+0x240), any
    // other value adds nothing and returns false. The two "static" lists also invalidate the backing store.
    switch (list) {
        case 0:
            InsertIntoViewObjectList(viewObjectLists_[2], object, priority);
            backingStoreValid_ = false;
            return true;
        case 2:
            InsertIntoViewObjectList(viewObjectLists_[3], object, priority);
            backingStoreValid_ = false;
            return true;
        case 3:
            InsertIntoViewObjectList(viewObjectLists_[0], object, priority);
            return true;
        case 5:
            InsertIntoViewObjectList(viewObjectLists_[1], object, priority);
            return true;
        default:
            return false;
    }
}

bool cSC43DRender::RemoveViewObject(cISC4ViewObject3D* object) {
    // 0x100769450
    bool found = false;
    if (backgroundViewObject_ == object) {
        if (object) {
            object->Release();
            backgroundViewObject_ = nullptr;
        }
        found = true;
    }
    if (RemoveFromViewObjectList(viewObjectLists_[1], object)) found = true;
    if (RemoveFromViewObjectList(viewObjectLists_[0], object)) found = true;
    if (RemoveFromViewObjectList(viewObjectLists_[3], object)) {
        backingStoreValid_ = false;
        found = true;
    }
    if (RemoveFromViewObjectList(viewObjectLists_[2], object)) {
        backingStoreValid_ = false;
        found = true;
    }
    return found;
}

bool cSC43DRender::FindViewObject(cISC4ViewObject3D* object) const {
    // 0x100769508
    if (backgroundViewObject_ == object) return true;
    for (const std::list<ViewObjectInfo>* list :
         {&viewObjectLists_[1], &viewObjectLists_[0], &viewObjectLists_[3], &viewObjectLists_[2]}) {
        for (const ViewObjectInfo& info : *list) {
            if (info.object == object) return true;
        }
    }
    return false;
}

cSC43DRender::ViewObjectInfo* cSC43DRender::FindViewObjectInfo(cISC4ViewObject3D* object) {
    for (std::list<ViewObjectInfo>& list : viewObjectLists_) {
        for (ViewObjectInfo& info : list) {
            if (info.object == object) return &info;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------------------------
// View updates / dirty rectangles
// ---------------------------------------------------------------------------------------------
void cSC43DRender::DoFullViewUpdate(ViewUpdateReason reason) {
    if (!HoldsRedraws()) return RedrawWholeView(reason);
    DropRedraws();   // port: at the next Draw
    redrawAll_ = true;
}

// ---- port (built-in mod "simthread"): what was reported since the last picture ----
void cSC43DRender::DropRedraws() {
    for (const Redraw& redraw : redraws_)
        if (redraw.model) redraw.model->Release();
    redraws_.clear();
    redrawAll_ = redrawLight_ = false;
}

// After the view was moved (AttemptTranslatedViewUpdate shifts the rectangles of the pictures before) and with the camera that moved
// it: a place that was reported before the move is found where it is now, and only what is queued is shifted.
void cSC43DRender::TakeRedraws() {
    TakeStepRedraws();   // they are older
    for (const Redraw& redraw : redraws_) QueueDirtyRectangleForBox(redraw.kind, redraw.box.min, redraw.box.max, redraw.model, redraw.extra);
    DropRedraws();
}
void cSC43DRender::TakeStepRedraws() {
    if (!statics_) return;
    scene::StaticDrawing& drawing = statics_->drawing;
    for (const scene::StaticRedraw& redraw : drawing.redraws)
        QueueDirtyRectangleForBox(redraw.thing == 0 && redraw.kind == 0 ? kViewUpdateDirtyRectPartial : redraw.kind, redraw.box.min, redraw.box.max, nullptr, redraw.extra, redraw.thing);
    for (const cS3DBoundingBox& box : std::exchange(statics_->late, {})) QueueDirtyRectangleForBox(kViewUpdateDirtyRectPartial, box.min, box.max, nullptr, 0);
    drawing.redraws.clear();
    drawing.redrawAll = drawing.redrawLight = false;
}

void cSC43DRender::RedrawWholeView(ViewUpdateReason reason) {
    // 0x1007625c0. The original also stores the reason in draw-context +0x20, a field nothing in the port reads yet.
    if (platform::HeliTraceOpen() || platform::HeliTraceEveryTick()) std::fprintf(stderr, "render: full view update, reason %d%s\n", int(reason), captureDirtyRectangles_ ? " (already full)" : "");
    if (captureDirtyRectangles_) return;
    if (moderncamera::LogOn() && platform::OwnsCityLock()) {   // SC4_CAMLOG: why the whole view is drawn again, and the light it will be drawn with
        cS3DVector3 light{0.0f, 0.0f, 0.0f};
        if (lightingManager_) lightingManager_->GetGlobalLight(light);
        std::fprintf(stderr, "render: full view update, reason %d, frame %d, light %.4f %.4f %.4f\n", int(reason), changeCounter_,
                     static_cast<double>(light.x), static_cast<double>(light.y), static_cast<double>(light.z));
    }
    captureDirtyRectangles_ = true;
    backingStoreValid_ = false;
    if (viewUtilities_) DrawnView()->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    ClearDirtyRectangleQueue();
}

void cSC43DRender::ForceFullRedraw() {   // 0x1007658ae
    NoteLook();
    DoFullViewUpdate(kViewUpdateForceFullRedraw);
}

// ---- port (built-in mod "simthread"): the daylight changed (Render3D.h, LightSweep) ----
void cSC43DRender::RedrawForLight() {
    if (!HoldsRedraws() || !StepsStatics()) return DoFullViewUpdate(kViewUpdateForceFullRedraw);
    redrawLight_ = true;
}

bool cSC43DRender::RedrawSwept() {
    if (!sweep_ && !swept_) return false;
    return atOnce_ = storeStale_ = true;
}

// The next part: so many pixels of the view, but at least half of its width and 32 rows.
cRZRect cSC43DRender::Sweep::Next(int width, double pixels) {
    cRZRect part = todo.back();
    const int half = (width + 1) / 2, area = static_cast<int>(std::clamp(pixels, width * 16.0, 1.0e9)), wide = part.right - part.left;
    const int across = area / 32 >= wide ? wide : std::min(wide, half), rows = std::max(32, area / across);
    if (part.bottom - part.top > rows) {   // the rows below wait behind these
        todo.back().top = part.bottom = part.top + rows;
        todo.push_back(part);
    }
    if (wide > across) todo.back().left = part.right = part.left + across;
    else todo.pop_back();
    return part;
}
static bool Covers(const std::vector<cRZRect>& rects, const cRZRect& r) {
    return std::ranges::any_of(rects, [&](const cRZRect& t) { return t.left <= r.left && t.top <= r.top && t.right >= r.right && t.bottom >= r.bottom; });
}
// What is still to be drawn, after the view has moved. part: the store may have moved by a part of a pixel less (TranslateView), so it reaches back to there.
static cRZRect Moved(const cRZRect& rect, int dx, int dy, bool part) {
    return {rect.left - dx - (part && dx < 0), rect.top + dy - (part && dy > 0), rect.right - dx + (part && dx > 0), rect.bottom + dy + (part && dy < 0)};
}
void cSC43DRender::Sweep::Move(int dx, int dy, int width, int height, bool part) {
    for (std::vector<cRZRect>* rects : {&todo, &again, &later}) {
        for (cRZRect& rect : *rects) {
            rect = Moved(rect, dx, dy, part);
            rect = {std::max(0, rect.left), std::max(0, rect.top), std::min(width, rect.right), std::min(height, rect.bottom)};
        }
        std::erase_if(*rects, [](const cRZRect& rect) { return rect.left >= rect.right || rect.top >= rect.bottom; });
    }
}

// False: it is drawn at once, as ever. For a new view what is shown stays in the second store from here on, and everything that is drawn goes into
// the first. Else before anything is drawn into the shown store.
bool cSC43DRender::BeginParts(PartsFor what) {
    const bool view = what == PartsFor::View, light = what == PartsFor::Light, stands = ShowsOldView();
    if (light && sweep_) return true;   // the light that is newer than its own is taken up when it ends
    if (BaseDraws() && !(view && ShowsFar(drawnControl_->Look()))) return false;
    if (!mpBackingStoreExtension || !mpBackingStoreExtension->CanMakeSecond()) return false;   // (Vulkan and Metal have none)
    const CameraLook look = drawnControl_->Look();
    const double expected = ExpectedMs(look), now = platform::PerfNowMs();
    const int far = view && ShowsFar(look) ? farShown_ : 0;   // that is what is shown: no other picture is needed
    if (preview_ || !partialWritesAllowed_ || !DrawsLevel() || (light && expected < sweepFromMs) || (view && !far && expected <= partsFromMs)) return false;
    if (view ? !far && !stands && !pictured_ && !storeLit_ : !storeLit_ || !backingStoreValid_) return false;
    const double since = view && stands ? sweep_->since : now;
    // While the player tilts or magnifies on and on, each step's view is another one: after a while one is shown.
    if (view && stands && !far && look.zoom == sweep_->look.zoom && look.rotation == sweep_->look.rotation && now - since > sweepSoonMs) return false;
    if (!far && !(view && (stands || pictured_)) && !MakeSecondStore()) return false;
    const bool old = !far || pictured_ || (stands && sweep_->old);
    DropParts("another view");
    second_ |= !far;
    ground_->HoldDaylight(nullptr);
    sweep_.emplace();
    sweep_->what = what;
    sweep_->look = look;
    sweep_->far = far;
    sweep_->old = old;
    sweep_->to = what == PartsFor::Places ? storeLight_ : ground_->Day();
    sweep_->begun = now, sweep_->since = since;
    sweep_->expected = expected;
    sweep_->most = light ? sweepPictureMs : partsPictureMs;
    sweep_->pace = viewportWidth_ * viewportHeight_ / expected;
    if (what != PartsFor::Places) sweep_->todo.push_back({0, 0, viewportWidth_, viewportHeight_});
    if (light && platform::PerfLogOn())
        platform::PerfNote("light sweep: begun, light %.4f %.4f %.4f to %.4f %.4f %.4f, all at once would take %.0f ms", static_cast<double>(storeLight_.global.x), static_cast<double>(storeLight_.global.y),
                           static_cast<double>(storeLight_.global.z), static_cast<double>(sweep_->to.global.x), static_cast<double>(sweep_->to.global.y), static_cast<double>(sweep_->to.global.z), expected);
    if (!view) ground_->HoldDaylight(&storeLight_);
    drawContext_->KeepDrawnLight();
    return true;
}

// The places that wait to be drawn anew, or all of the view, would take too long for one picture: they go in parts, and the shown picture stays as it
// is there. What the parts under way have drawn already comes after them, or they would not end while the models of a view arrive.
bool cSC43DRender::PutOff(bool all) {
    if (!backingStoreValid_ || !mpBackingStoreExtension->CanMakeSecond() || BaseDraws()) return false;
    std::vector<cRZRect> places;
    if (all) places.push_back({0, 0, viewportWidth_, viewportHeight_});
    else for (const DirtyRectangleQueueItem& item : dirtyRectangles_) places.push_back(item.rect);
    double pixels = 0.0;
    for (const cRZRect& r : places) pixels += static_cast<double>(r.right - r.left) * (r.bottom - r.top);
    const double ms = pixels / (viewportWidth_ * viewportHeight_) * ExpectedMs(drawnControl_->Look());
    const bool begins = !sweep_;
    if (!(ms > (DrawsFar() && (ShowsOldView() || ViewIsAsked()) ? 0.25 : 1.0) * partsFromMs) || (begins && !BeginParts(PartsFor::Places))) return false;   // (a picture of a new view has its part to draw, too)
    std::vector<cRZRect>& to = begins ? sweep_->todo : sweep_->later;
    for (const cRZRect& r : places)
        if (!Covers(sweep_->todo, r) && !Covers(sweep_->later, r)) to.push_back(r);
    if (to.size() > 64) to.assign(1, {0, 0, viewportWidth_, viewportHeight_});
    ClearDirtyRectangleQueue();
    return true;
}

// Behind a kept picture's static view. True: the frame no longer shows that.
bool cSC43DRender::DrawParts(double since) {
    const double begin = platform::PerfNowMs();
    if (!ground_) return false;
    ground_->HoldDaylight(nullptr);
    if (!sweep_ || !stepsStatics_ || storeStale_ || !backingStoreValid_) return false;
    Sweep& sweep = *sweep_;
    const bool view = ShowsOldView(), light = sweep.what == PartsFor::Light, far = DrawsFar();
    const double waited = begin - (clickedAt_ > 0.0 ? clickedAt_ : sweep.since);
    if (sweep.far && sweep.parts == 0 && (sweep.bare = !movers_->drawing.link.Current().body.modelsIn) && waited < farLateMs - 3.0 * sweep.expected) return false;   // else it would be drawn again and again as they come
    if (BaseDraws()) return atOnce_ = storeStale_ = true, false;   // the models are in, and the next picture draws all of it
    const bool late = view && waited > farLateMs;
    const bool soon = !view && begin - sweep.begun > sweepSoonMs;   // it is to be over before the next light
    if (far && sweep.what == PartsFor::Places && ViewIsAsked()) return false;   // that view is about to go, and they with it
    if (!(far ? late : view) && begin - since > (soon ? 2.5 : 1.0) * sweepBusyMs) return false;   // a long picture gets no longer
    ground_->HoldDaylight(&sweep.to);
    if (!drawContext_->KeepDrawnLight()) return ground_->HoldDaylight(nullptr), false;
    drawsFree_ = sweeping_ = true;
    if (!view) mpBackingStoreExtension->ExchangeSecond();
    RestoreUnmovedBackingStore();   // what a part leaves as it is stays the second store's own
    drawContext_->SetDefaultRenderStateUnilaterally();
    drawContext_->SetLighting(false);
    Set3DCameraView();
    if (fogEnabled_) drawContext_->SetFog(true, lightLevels_, fogStart_, fogEnd_);
    TurnOnLighting(true);
    double now = begin;
    const auto draw = [&](const cRZRect& part) {
        DoPartialViewUpdate(part, kViewUpdateViewCleanup);
        ++sweep.parts;
        const double before = std::exchange(now, platform::PerfNowMs()), took = now - before;
        sweep.longest = std::max(sweep.longest, took);
        return took;
    };
    int room = viewportWidth_ * viewportHeight_ / 8;
    for (const cRZRect& rect : std::exchange(sweep.again, {})) {   // the strips of a view that scrolls at once; what is large waits, to go in parts
        const int area = (rect.right - rect.left) * (rect.bottom - rect.top);
        if (area <= 0 || Covers(sweep.todo, rect)) continue;
        if (area <= room) room -= area, draw(rect);
        else sweep.todo.insert(sweep.todo.begin(), rect);   // behind what is older, which is taken from the end: a scroll that goes on holds nothing up
    }
    // As much as the time allows, by what the part before took for its pixels, or all of the view: the city's middle takes longer than its edge.
    const double most = late ? (far ? farLatePictureMs : latePictureMs) : light && soon ? 2.0 * sweep.most : sweep.most, from = view && !late ? since : begin, fair = viewportWidth_ * viewportHeight_ / sweep.expected;
    for (bool more = true; more && !sweep.todo.empty(); more = now - from < 0.75 * most) {
        const cRZRect part = sweep.Next(viewportWidth_, (most - (now - from)) * sweep.pace);
        const double took = draw(part);
        sweep.pace = std::min(fair, (part.right - part.left) * (part.bottom - part.top) / std::max(took, 0.001));
    }
    if (sweep.todo.empty() && !PutOff(false)) {   // what still waits (DirtyIsDue) may have changed after its part was drawn; all of its place, it may be there already
        for (DirtyRectangleQueueItem& item : dirtyRectangles_) item.kind = kViewUpdateDirtyRectPartial;
        ProcessDirtyRectangleQueue();
    }
    Set3DCameraView();
    drawsFree_ = sweeping_ = false;
    ++sweep.pictures;
    sweep.ms += now - begin;
    if (sweep.todo.empty()) EndParts(now);
    else if (!view) mpBackingStoreExtension->ExchangeSecond();
    drawContext_->KeepLight(false);
    ground_->HoldDaylight(nullptr);
    return true;
}

static const char* PartsName(bool view, bool light) { return view ? "new view" : light ? "light sweep" : "changed places"; }
void cSC43DRender::EndParts(double now) {
    const Sweep sweep = std::move(*sweep_);
    const bool view = sweep.what == PartsFor::View;
    sweep_.reset();
    if (platform::PerfLogOn())
        platform::PerfNote("%s: shown after %.0f ms, %d pictures, %d parts of %.1f ms together, longest part %.1f ms, all at once expected %.0f ms, zoom %d turn %d, %.0f ms after the click%s%s",
                           PartsName(view, sweep.what == PartsFor::Light), now - sweep.begun, sweep.pictures, sweep.parts, sweep.ms, sweep.longest, sweep.expected, sweep.look.zoom, sweep.look.rotation,
                           view && clickedAt_ > 0.0 ? now - clickedAt_ : 0.0, view ? FarNote(sweep.look.zoom).c_str() : "", sweep.far && sweep.bare ? ", not whole: some models are still to come" : "");
    if (view) wholeMs[sweep.look.zoom] = sweep.ms * sweep.look.magnification * sweep.look.magnification, clickedAt_ = -1.0;
    storeLight_ = sweep.to;
    storeLit_ = swept_ = true;
    sweptAt_ = now;
    ground_->HoldDaylight(nullptr);
    statics_->drawing.redrawLight |= !scene::SameVector(storeLight_.global, ground_->GlobalLight());   // a newer one came meanwhile
    if (sweep.later.empty()) return;
    if (BeginParts(PartsFor::Places)) sweep_->todo = sweep.later;
    else storeStale_ = true;
}

bool cSC43DRender::DropParts(const char* by) {
    if (!sweep_) return false;
    sweptAt_ = platform::PerfNowMs();
    if (platform::PerfLogOn())
        platform::PerfNote("%s: dropped after %.0f ms, %d parts, by %s", PartsName(ShowsOldView(), sweep_->what == PartsFor::Light), sweptAt_ - sweep_->begun, sweep_->parts, by);
    sweep_.reset();
    return true;
}

// Where a new view will be drawn in parts the old one's last picture stays, with what moves in it: the next one is written down (KeepPicture), and the
// step's waits for that. Not where the card draws the new view at once ("modernbase"): that picture would not be shown.
bool cSC43DRender::KeepsPictureFirst() {
    if (keepsPicture_ || pictured_ || (farShown_ ? ShowsFar(stepView_->control.Look()) : ShowsOldView()) || !kept_ || !partialWritesAllowed_ || !mpBackingStoreExtension || !platform::CityRunsAlone()) return false;
    if (!mpBackingStoreExtension->CanMakeSecond() || ExpectedMs(stepView_->control.Look()) <= partsFromMs || BaseTakes(stepView_->control.Look().zoom)) return false;
    if (!second_) second_ = MakeSecondStore();
    return keepsPicture_ = second_;
}
bool cSC43DRender::MakeSecondStore() {
    if (mpBackingStoreExtension->MakeSecond()) return true;
    if (!farMade_ || farShown_) return false;
    FreeFar();   // there is no room for both
    return mpBackingStoreExtension->MakeSecond();
}
void cSC43DRender::KeepPicture() {
    if (DropParts("a new view")) storeStale_ = true;   // (should that not come after all)
    sweptAt_ = platform::PerfNowMs();
    mpBackingStoreExtension->ExchangeSecond();
    mpBackingStoreExtension->SaveFromFrame(0, 0, viewportWidth_, viewportHeight_, 0, 0);
    mpBackingStoreExtension->ExchangeSecond();
}

// The drawing leaves the view that the shown store is of. (After KeepPicture storeStale_ says no more than that the store misses its last changes.)
void cSC43DRender::KeepFar(const CameraLook& look) {
    if (look.zoom > 1 || !kept_ || !keptStored_ || !backingStoreValid_ || !storeLit_ || (storeStale_ && !pictured_) || ShowsOldView()) return;
    if (!mpBackingStoreExtension || !mpBackingStoreExtension->CanMakeSecond()) return;
    int to = 0;
    for (int i = 1; i < gd::IBackingStore::kSeconds; ++i) {
        if (i == farShown_) continue;
        if (far_[i].since != 0.0 && far_[i].look == look) { to = i; break; }
        if (to == 0 || far_[i].since < far_[to].since) to = i;
    }
    if (!mpBackingStoreExtension->MakeSecond(to, false)) return;
    farMade_ = true;
    mpBackingStoreExtension->ExchangeSecond(to);
    far_[to] = {look, storeAt_, storeLight_, storeLooks_, platform::PerfNowMs()};
    backingStoreValid_ = storeLit_ = false;
}

// Why it is not to be shown for its view, which has gone so far since; null: it is.
const char* cSC43DRender::Unfit(const FarPicture& far, const cS3DVector2& moved) const {
    constexpr float kLightStep = 0.06f, kCovers = 0.6f;   // the daylight's steps are 0.03 to 0.06; of the window
    const cS3DVector3 &was = far.light.global, &is = ground_->Day().global;
    const float scale = cSC4CameraControl::DevicePixelScale(), width = static_cast<float>(viewportWidth_) * scale, height = static_cast<float>(viewportHeight_) * scale;
    if (far.looks != movers_->drawing.link.Current().body.looks) return "another data view or snow";
    if (std::max({std::fabs(was.x - is.x), std::fabs(was.y - is.y), std::fabs(was.z - is.z)}) > kLightStep) return "another light";
    return std::max(0.0f, width - std::fabs(moved.x)) * std::max(0.0f, height - std::fabs(moved.y)) < kCovers * width * height ? "too far away" : nullptr;
}

// Before a picture without the city: the far picture for the view that is asked for, if that is not on the screen itself, and as long as it fits. Where
// none does and another view is asked for, one that is shown stays, too. Else it is as if there were none: the old view's picture, or if that was not
// kept (BeginParts) all of the view at once.
void cSC43DRender::ShowFar(const CameraLook& asked, double clickedAt) {
    const CameraLook drawn = drawnControl_->Look();
    if (!ground_ || (asked == drawn && (preview_ || !(ShowsOldView() || clickedAt_ >= 0.0 || farShown_)))) return void(farShown_ = 0);   // (it is)
    float low = 0.0f, high = 0.0f;
    if (asked == drawn || (asked.zoom <= 1 && farMade_ && Render3DHost()->TerrainHeights(low, high))) {
        cS3DVector2 at = ViewAt();
        if (asked != drawn) {   // where it will be: the camera goes there and back
            const cS3DVector3 was = drawnControl_->ViewTarget();
            if (preview_ && !Differ(was, preview_->target)) drawnControl_->SetViewTargetPosition(preview_->at);
            drawnControl_->ShowLook(asked, low, high);
            at = ViewAt();
            drawnControl_->ShowLook(drawn, low, high);
            drawnControl_->SetViewTargetPosition(was);
        } else if (!ShowsFar(asked)) {
            farShown_ = 0;
        }
        farWhy_ = "none of this view";
        for (int i = 1; i < gd::IBackingStore::kSeconds; ++i) {
            if (far_[i].since == 0.0 || far_[i].look != asked) continue;
            const cS3DVector2 moved = Pixels(far_[i].at, at);
            farWhy_ = Unfit(far_[i], moved);
            if (farWhy_) {
                if (farShown_ == i) farShown_ = 0;
                break;
            }
            farMove_ = moved;
            if (std::exchange(farShown_, i) == i) break;
            keepsPicture_ = false;   // (of the old view; ShowStepView has it)
            if (clickedAt <= 0.0) clickedAt = clickedAt_;
            farAfterMs_ = clickedAt > 0.0 ? platform::PerfNowMs() - clickedAt : 0.0;
        }
    }
    if (farShown_ && !ShowsFar(asked) && Unfit(far_[farShown_], farMove_)) farShown_ = 0;
    if (farShown_ || !ShowsOldView() || !std::exchange(sweep_->far, 0) || sweep_->old) return;
    atOnce_ = storeStale_ = true;
}

void cSC43DRender::DrawFar() {
    const float scale = cSC4CameraControl::DevicePixelScale();
    if (ShowsFar(drawnControl_->Look())) farMove_ = Pixels(far_[farShown_].at, storeAt_);   // as what moves over it
    ClearViewportWithSolidColor(viewportClearColor_, false, true);
    mpBackingStoreExtension->ExchangeSecond(farShown_);
    mpBackingStoreExtension->RestoreMovedByFramePixels(static_cast<int>(-farMove_.x + static_cast<float>(keptShakeX_) * scale), static_cast<int>(farMove_.y + static_cast<float>(keptShakeY_) * scale));
    mpBackingStoreExtension->ExchangeSecond(farShown_);
}

void cSC43DRender::FreeFar() {
    farShown_ = 0;
    for (FarPicture& far : far_) far = {};
    if (!farMade_ || !platform::OnMainThread()) return;   // the next Draw
    for (int i = 1; i < gd::IBackingStore::kSeconds; ++i) mpBackingStoreExtension->DropSecond(i);
    farMade_ = false;
}

std::string cSC43DRender::FarNote(int zoom) const {
    const auto kept = std::ranges::count_if(far_, [](const FarPicture& far) { return far.since != 0.0; });
    const double scale = cSC4CameraControl::DevicePixelScale(), each = viewportWidth_ * scale * viewportHeight_ * scale * 8.0 / 1048576.0;   // colour and depth
    char text[160] = "";
    if (zoom > 1) return text;
    if (farWhy_) std::snprintf(text, sizeof text, ", no kept picture shown (%s), %d kept, these alone %.0f MB", farWhy_, static_cast<int>(kept), static_cast<double>(kept) * each);
    else std::snprintf(text, sizeof text, ", kept picture shown %.0f ms after the click, %d kept, these alone %.0f MB", farAfterMs_, static_cast<int>(kept), static_cast<double>(kept) * each);
    return text;
}

// i386 0x00504c0c: the camera control's screen offset moved since its last update; Draw blits the backing store by that many
// pixels (AttemptTranslatedViewUpdate) and redraws only the uncovered strips. The original rounds with the 1.5 * 2^23 trick
// (round to nearest, ties to even).
void cSC43DRender::DoViewTranslationChange3() {
    if (!cameraControl_ || FindsTranslation()) return;
    const cS3DVector2 now = cameraControl_->ScreenOffset(), before = cameraControl_->PreviousScreenOffset();
    viewOffsetX_ += static_cast<int>(std::nearbyint(now.x - before.x));
    viewOffsetY_ += static_cast<int>(std::nearbyint(now.y - before.y));
    const float scale = cSC4CameraControl::DevicePixelScale();
    viewPixelOffsetX_ += static_cast<int>(std::nearbyint((now.x - before.x) * scale));
    viewPixelOffsetY_ += static_cast<int>(std::nearbyint((now.y - before.y) * scale));
    ++changeCounter_;   // Windows 0x007c3294
}

void cSC43DRender::ClearDirtyRectangleQueue() {
    // 0x100763a56
    if (dirtyRectangles_.empty() && dirtyCount_ == 0 && dirtyAccumulatedArea_ == 0) return;
    for (DirtyRectangleQueueItem& item : dirtyRectangles_) {
        if (item.model) item.model->Release();
    }
    dirtyRectangles_.clear();
    dirtyScratch_.clear();
    dirtyScratch_.shrink_to_fit();
    dirtyCount_ = 0;
    dirtyAccumulatedArea_ = 0;
}

void cSC43DRender::AddDirtyRectangle(int kind, const cRZRect& rect, s3d::cIS3DModelInstance* model, int extra, std::uint32_t thing) {
    // 0x100769c44
    if (platform::HeliTraceOpen())
        std::fprintf(stderr, "render: dirty kind %d (%d,%d)-(%d,%d) model %p%s\n", kind, rect.left, rect.top, rect.right, rect.bottom,
                     static_cast<void*>(model), captureDirtyRectangles_ ? " (full update pending: dropped)" : "");
    if (captureDirtyRectangles_) return;
    // Windows 0x007c2c70: a rectangle off any of the four sides of the view is not queued.
    if (rect.right <= 0 || rect.left >= viewportWidth_ || rect.bottom <= 0 || rect.top >= viewportHeight_) return;
    cRZRect clipped = rect;
    if (clipped.left < 0) clipped.left = 0;
    if (clipped.top < 0) clipped.top = 0;
    if (clipped.right > viewportWidth_) clipped.right = viewportWidth_;
    if (clipped.bottom > viewportHeight_) clipped.bottom = viewportHeight_;
    if (ShowsOldView() && Covers(sweep_->todo, clipped)) return;   // port: it is still to be drawn there
    AddDirtyRectangleInternal(kind, clipped, model, extra, thing);
}

void cSC43DRender::AddDirtyRectangleInternal(int kind, const cRZRect& rect, s3d::cIS3DModelInstance* model,
                                             int extra, std::uint32_t thing) {
    // 0x100769cca. The merge heuristic is kept as decompiled: among the queued rectangles pick the one with the best
    // (negative) cost of merging, merge when the cost is above -2501 or when the queue is already 16 long, and fall
    // back to a full update once the accumulated area passes +0x304.
    if (kind != 0) model = nullptr;
    const int area = (rect.bottom - rect.top) * (rect.right - rect.left);
    const int maxArea = dirtyMaxArea_;

    if (dirtyRectangles_.empty()) {
        dirtyAgeBase_ = drawCounter_ - extra;   // the frame of the first rectangle since the queue was last empty
    } else {
        int best = -maxArea;
        DirtyRectangleQueueItem* mergeItem = nullptr;
        int bestSaving = 0;
        dirtyAgeBase_ -= extra;
        for (DirtyRectangleQueueItem& item : dirtyRectangles_) {
            cRZRect merged;
            merged.left = std::min(rect.left, item.rect.left);
            merged.top = std::min(rect.top, item.rect.top);
            merged.right = std::max(rect.right, item.rect.right);
            merged.bottom = std::max(rect.bottom, item.rect.bottom);
            const int itemArea = (item.rect.bottom - item.rect.top) * (item.rect.right - item.rect.left);
            const int intersection = (merged.bottom - merged.top) * (merged.right - merged.left);
            int cost = (itemArea + area) - intersection;
            if (kind == 0 || item.kind == 0) cost -= std::min(area, itemArea);
            if (best < cost) {
                bestSaving = intersection - itemArea;
                mergeItem = &item;
            }
            if (best <= cost) best = cost;
        }
        if (-2501 < best || dirtyCount_ > 15) {
            const int accumulated = dirtyAccumulatedArea_;
            dirtyAccumulatedArea_ = accumulated + bestSaving;
            if (accumulated + bestSaving < maxArea) {
                cRZRect merged;
                merged.left = std::min(rect.left, mergeItem->rect.left);
                merged.top = std::min(rect.top, mergeItem->rect.top);
                merged.right = std::max(rect.right, mergeItem->rect.right);
                merged.bottom = std::max(rect.bottom, mergeItem->rect.bottom);
                if (mergeItem->model) mergeItem->model->Release();
                mergeItem->model = nullptr;
                if (bestSaving > 0 && dirtyCount_ > 1) {
                    // The merge frees a slot: drop this item and requeue the union as a merged rectangle.
                    const cRZRect mergedCopy = merged;
                    dirtyRectangles_.remove_if([mergeItem](const DirtyRectangleQueueItem& item) {
                        return &item == mergeItem;
                    });
                    --dirtyCount_;
                    AddDirtyRectangleInternal(kViewUpdateDirtyRectMerged, mergedCopy, nullptr, 0);
                    return;
                }
                mergeItem->kind = kViewUpdateDirtyRectMerged;
                mergeItem->rect = merged;
                return;
            }
            DoFullViewUpdate(kViewUpdateDirtyRectOverflow);
            return;
        }
    }

    const int accumulated = dirtyAccumulatedArea_;
    dirtyAccumulatedArea_ = area + accumulated;
    if (area + accumulated < maxArea) {
        if (model) model->AddRef();
        DirtyRectangleQueueItem item;
        item.kind = kind;
        item.rect = rect;
        item.model = model;
        item.thing = thing;
        item.stamp = static_cast<std::uint32_t>(changeCounter_);
        dirtyRectangles_.push_back(item);   // Windows 0x007c8f30 links it at the tail: merges and the drain go oldest first
        ++dirtyCount_;
        return;
    }
    DoFullViewUpdate(kViewUpdateDirtyRectOverflow);
}

bool cSC43DRender::AttemptTranslatedViewUpdate(int dx, int dy) {
    // 0x1007658be: a translation is cheap enough to blit when both offsets stay below 14/16 of the viewport and the
    // backing store can be written partially; the queued dirty rectangles move with the view, then the store is
    // restored shifted and only the two uncovered strips are redrawn. Otherwise the whole view is redrawn.
    const int limitX = (viewportWidth_ * 14) / 16;
    const int limitY = (viewportHeight_ * 14) / 16;
    const int distanceX = dx < 0 ? -dx : dx;
    const int distanceY = dy < 0 ? -dy : dy;
    // The original tests sMacBackingStoreFBO (the GL frame buffer object) here; the port's equivalent is the store.
    if (distanceX < limitX && distanceY < limitY && partialWritesAllowed_ && mbBackingStoreEnabled &&
        backingStoreValid_ && mpBackingStoreExtension) {
        for (DirtyRectangleQueueItem& item : dirtyRectangles_) {
            // The original blends the shifted and the unshifted rectangle (pblendw 0x33): x moves by -dx, y by +dy.
            item.rect = Moved(item.rect, dx, dy, translationByPixels_);
        }
        DoTranslatedViewUpdate(dx, dy);
        return true;
    }
    drawContext_->SetViewUpdateReason(kViewUpdateTranslated);
    captureDirtyRectangles_ = true;
    backingStoreValid_ = false;
    DrawnView()->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    ClearDirtyRectangleQueue();
    return false;
}

void cSC43DRender::UpdateViewportRect(const cRZRect& rect) {
    // 0x100764096: rebuild the draw frustum for a sub-rectangle, clip to it, clear it and redraw the static view
    // plus the two view-object lists around it.
    IRender3DSettings& settings = RendererSettings();
    if (rect.left >= rect.right || rect.top >= rect.bottom) return;
    DrawnView()->BuildDrawFrustumDataFromViewportRect(&rect.left, &rect.right);
    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    SetClipRect(rect);
    ClearViewport(false);
    Set3DCameraView();
    if (settings.StaticViewRedrawOnViewportChange()) {
        drawContext_->SetViewPass(0);
        for (const ViewObjectInfo& info : viewObjectLists_[3]) {
            if (info.object) info.object->DrawViewObject(*drawContext_);
        }
        DrawStaticView();
        drawContext_->SetViewPass(2);
        for (const ViewObjectInfo& info : viewObjectLists_[2]) {
            if (info.object) info.object->DrawViewObject(*drawContext_);
        }
    }
}

void cSC43DRender::TurnOnLighting(bool enable) {
    // 0x100764062
    if (drawContext_) drawContext_->SetLighting(enable && lightingEnabled_);
}

// ---------------------------------------------------------------------------------------------
// Screen shake
// ---------------------------------------------------------------------------------------------
// Slot 43 (PC 0x007C6BC0): a shake of `duration` seconds whose amplitude falls from `amplitude` to 0, walked at rate 60 at its
// middle, aspect 1, the random pattern. The original never writes the fade-out field (stack contents, render3d.md 10.1);
// 0 here, so StopScreenShake removes such a shake at once.
std::uint32_t cSC43DRender::StartScreenShake(float amplitude, float duration) {
    cSC4ShakeDescription description;
    description.duration = duration;
    description.fadeOut = 0.0f;
    description.amplitudeCurve = {amplitude, 0.0f};
    description.rateCurve = {0.0f, 60.0f, 0.0f};
    description.aspect = 1.0f;
    description.pattern = 0;
    return cSC43DRender::StartScreenShake(description, nullptr);
}

// Slot 42 (PC 0x007CACD0): the clock restarts when no shake runs; the new shake goes to the front of the list and its handle is
// returned. `position` (world x, z) makes it fade with the distance from the view's terrain centre.
std::uint32_t cSC43DRender::StartScreenShake(const cSC4ShakeDescription& description, const cS3DVector2* position) {
    if (shakes_.empty()) {
        shakeTimer_.Restart();
        unknown3a0_ = 0;
    }
    cSC4Shake shake;
    shake.description = description;
    if (position) {
        shake.positionX = position->x;
        shake.positionZ = position->y;
    }
    shake.positioned = position != nullptr;
    shakeTimer_.GetElapsedTimeFloat(shake.startTime);
    shake.phase = 0.0f;
    shake.handle = static_cast<std::uint32_t>(shakeSerial_++);
    shakes_.push_front(shake);
    return shake.handle;
}

// Slot 44 (PC 0x007C8630): a shake without a fade-out goes at once; otherwise its start is pulled back so that it plays the last
// fade-out seconds of its curves (only when that makes it older).
void cSC43DRender::StopScreenShake(std::uint32_t handle) {
    for (auto it = shakes_.begin(); it != shakes_.end(); ++it) {
        if (it->handle != handle) continue;
        if (it->description.fadeOut == 0.0f) {
            shakes_.erase(it);
            return;
        }
        float now = 0.0f;
        shakeTimer_.GetElapsedTimeFloat(now);
        const float start = now + (it->description.fadeOut - it->description.duration);
        if (start < it->startTime) it->startTime = start;
        return;
    }
}

void cSC43DRender::GetShakeOffsets(float& x, float& y) {
    x = static_cast<float>(shakeX_);
    y = static_cast<float>(shakeY_);
}

// ---------------------------------------------------------------------------------------------
// Background picture / backing store
// ---------------------------------------------------------------------------------------------
void cSC43DRender::SetViewportClearColor(const float* color) {
    // 0x1007693a0
    if (!color) return;
    viewportClearColorValid_ = false;
    viewportClearColor_[0] = color[0];
    viewportClearColor_[1] = color[1];
    viewportClearColor_[2] = color[2];
    viewportClearColor_[3] = color[3];
}

void cSC43DRender::EnableBackgroundPicture(bool enable) { backgroundPictureEnabled_ = enable; }   // 0x1007697f6

cIGZBuffer* cSC43DRender::GetBackgroundPicture(bool* visible) const {
    // 0x100769804
    if (visible) *visible = backgroundPictureVisible_;
    return backgroundPicture_;
}

bool cSC43DRender::SetBackgroundPicture(cIGZBuffer* buffer, bool visible) {
    // 0x10076981e (i386 0x005037a0): the picture uploaded as an opaque texture (nsTexUtil::SetupTexture) and kept with its
    // size; without a driver or when the upload fails the answer is false. Quirk kept: that failure keeps the new
    // picture's reference (the original AddRefs it before the upload and never stores or releases it).
    // Port: the picture is the drawing's: only the main thread sets and draws it (no tape and no step names it), so it changes between two
    // pictures, without the city, as a window's own textures do in a paint: the texture queue's lock covers the table.
    platform::AssertMainSide("the background picture");
    const platform::PaintScope drawing(true);
    backgroundPictureVisible_ = visible;
    if (backgroundPicture_ == buffer) return true;
    if (backgroundPicture_) {
        backgroundPicture_->Release();
        backgroundPicture_ = nullptr;
    }
    if (buffer) buffer->AddRef();
    if (backgroundTexture_ != 0) {
        if (mpGDriver) nsTexUtil::ReleaseTexture(mpGDriver, backgroundTexture_);
        backgroundTexture_ = 0;
    }
    if (buffer) {
        if (!mpGDriver || !nsTexUtil::SetupTexture(buffer, mpGDriver, backgroundTexture_, false, nullptr, nullptr, nullptr))
            return false;
        backgroundPicture_ = buffer;
        backgroundTextureWidth_ = static_cast<int>(buffer->Width());
        backgroundTextureHeight_ = static_cast<int>(buffer->Height());
    }
    return true;
}

bool cSC43DRender::SetBackgroundPicture(std::uint32_t texture, int width, int height, bool visible) {
    // 0x10076990a
    backgroundPictureVisible_ = visible;
    if (backgroundTexture_ == texture) return true;
    if (backgroundPicture_) {
        backgroundPicture_->Release();
        backgroundPicture_ = nullptr;
    }
    if (backgroundTexture_ != 0 && mpGDriver) {
        mpGDriver->DeleteTextures(1, &backgroundTexture_);
        backgroundTexture_ = 0;
    }
    backgroundTexture_ = texture;
    backgroundTextureWidth_ = width;
    backgroundTextureHeight_ = height;
    return true;
}

void cSC43DRender::EnableTransparentBackground(bool enable) { transparentBackground_ = enable; }   // 0x100769996

bool cSC43DRender::GetBackingStoreEnabled() { return mbBackingStoreEnabled; }   // 0x1007699a4

// The backing store is on while the zoom is under kBackingStoreMaxZoomAll (Windows 0x007caa60 at a zoom change,
// 0x007cb0b0 when the render properties change).
void cSC43DRender::UpdateBackingStoreForZoom(int zoom) {
    IRender3DSettings& settings = RendererSettings();
    SetBackingStoreEnabled(zoom < settings.BackingStoreMaxZoom());
    static const bool trace = std::getenv("SC4_RENDERSETTINGS") != nullptr;   // dev: what the renderer reads from the properties
    if (trace)
        std::fprintf(stderr, "render settings: zoom %d store %d, max zoom all %d terrain %d buildings %d flora %d, merge frames %d, partial copies %d "
                             "(supported %d forbidden %d), clip %d, static %d, dynamic %d, cleanup %d, update regions %d, offset %d %d\n",
                     zoom, GetBackingStoreEnabled() ? 1 : 0, settings.BackingStoreMaxZoom(), settings.BackingStoreMaxZoomTerrain(),
                     settings.BackingStoreMaxZoomBuildingsProps(), settings.BackingStoreMaxZoomFlora(), settings.DirtyRectangleMaxAgeFrames(),
                     partialWritesAllowed_ ? 1 : 0, partialWritesSupported_ ? 1 : 0, settings.DisablePartialRegionWrites() ? 1 : 0,
                     settings.ClipRectSupported() ? 1 : 0, settings.StaticViewRedrawOnViewportChange() ? 1 : 0,
                     settings.DrawDynamicViewEnabled() ? 1 : 0, settings.ViewCleanupEnabled() ? 1 : 0,
                     settings.TranslatedUpdateRebuildsDrawFrustum() ? 1 : 0, settings.ScreenShakeOffsetX(), settings.ScreenShakeOffsetY());
}

void cSC43DRender::SetBackingStoreEnabled(bool enable) {
    // 0x1007699b0: only meaningful when the driver supplied the buffer-region extension.
    storeWanted_ = HasBackingStore() && enable;
    mbBackingStoreEnabled = storeWanted_ && storeMade_;
}

// ---------------------------------------------------------------------------------------------
// Render system borrow / return
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::BorrowRenderSystem() {
    renderSystemBorrowed_ = true;   // 0x100769ff6
    return true;
}

bool cSC43DRender::ReturnRenderSystem() {
    // 0x10076a006
    renderSystemBorrowed_ = false;
    // The original dereferences the control without a check; the port skips the update when none is attached,
    // and where a head is painted without the city: the camera is the city's (the drawing keeps its own).
    if (cameraControl_ && platform::OwnsCityLock()) cameraControl_->UpdateCameraPosition(5);
    const int view = cameraView_;
    cameraView_ = 0;
    if (view == 3)
        SetUICameraView();
    else if (view == 2)
        Set3DCameraView();
    else if (view == 1)
        Set2DCameraView();
    if (drawContext_) drawContext_->SetDefaultRenderStateUnilaterally();
    return true;
}

// ---------------------------------------------------------------------------------------------
// Visibility / query
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::GetModelsInVolume(const cS3DBoundingBox&, s3d::cIS3DModelInstance**, std::uint32_t&) {
    return false;   // 0x100768d5c: the original returns 0 as well
}

bool cSC43DRender::IsModelVisible(s3d::cIS3DModelInstance* model, FrustumType frustum) {
    // 0x100768d64: GetWorldBounds then the matching frustum test (the third argument is the frustum type; 2 = view).
    const SC4ViewUtilities* view = GetViewUtilities();
    if (!model || !view) return false;
    cS3DBoundingBox box;
    model->GetWorldBounds(box);
    if (frustum == kFrustumView) return view->IsBoundingBoxInViewFrustum(box.min, box.max);
    return view->IsBoundingBoxInDrawFrustum(box.min, box.max);
}

bool cSC43DRender::IsModelVisible(SC43DGridElement* element, FrustumType frustum) {
    // 0x100768dca: the element wraps the model at +0x20.
    if (!element || !element->model) return false;
    return IsModelVisible(element->model, frustum);
}

// ---------------------------------------------------------------------------------------------
// Fog / lighting switches
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::GetViewFogEnabled() const { return fogEnabled_; }   // 0x100769bce
bool cSC43DRender::SetViewFogEnabled(bool enable) {                   // 0x100769bda
    if (fogEnabled_ != enable) {
        fogEnabled_ = enable;
        ForceFullRedraw();   // vslot +0xa0
    }
    return true;
}
bool cSC43DRender::GetLightingEnabled() const { return lightingEnabled_; }   // 0x100769c02
bool cSC43DRender::SetLightingEnabled(bool enable) {                         // 0x100769c0e
    if (lightingEnabled_ != enable) {
        ForceFullRedraw();   // vslot +0xa0
        lightingEnabled_ = enable;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Stats / map scale / serialization
// ---------------------------------------------------------------------------------------------
void cSC43DRender::GetStatsString1(cIGZString& out) {
    // 0x10076a084; the counters are +0x3c8 / +0x3cc / +0x3d0 / +0x3d4 / +0x3ec / +0x3d8 / +0x3fc of the original.
    out.Sprintf("SPS:%.1f BST:%u BRT:%u VCT:%u PrVDT:%u TeDT:%u PoVDT:%u ToDT:%u", static_cast<double>(statsSps_),
                stats_[0], stats_[1], stats_[2], stats_[3], stats_[9], stats_[4], stats_[13]);
}

void cSC43DRender::GetStatsString2(cIGZString& out) {
    // 0x10076a0f2.
    out.Sprintf("QGT:%u MST:%u MTC:%u, MC1:%u MDC:%u AIT:%u AMT:%u ART:%u TPT%u MPT:%u", stats_[7], stats_[8],
                stats_[10], stats_[11], stats_[12], stats_[14], stats_[15], stats2_[0], stats2_[1], stats2_[2]);
}

void cSC43DRender::SetMapScaleFactor(int factor) { mapScaleFactor_ = factor; }   // 0x10076a176

std::uint32_t cSC43DRender::GetGZCLSID() const { return kCLSID; }   // 0x10076a1ca

bool cSC43DRender::Write(cIGZOStream& stream) const {
    // 0x1007611e2
    StreamWriter out{&stream};
    out.ok = stream.SetSint16(2) && out.ok;
    out.Int(viewportWidth_);
    out.Int(viewportHeight_);
    for (int i = 0; i < 4; ++i) out.Int(drawFrustumRect_[i]);
    SC4WriteGZSerializable(stream, cameraControl_);
    out.Uint(static_cast<std::uint32_t>(projectionState_));
    out.Uint(static_cast<std::uint32_t>(viewState_));
    out.Int(cameraView_);
    return !stream.GetError() && out.ok;
}

bool cSC43DRender::Read(cIGZIStream& stream) {
    // 0x1007612a2
    std::int16_t version = 0;
    if (!stream.GetSint16(version) || version != 2) return false;
    StreamReader in{&stream};
    viewportWidth_ = in.Int();
    viewportHeight_ = in.Int();
    for (int i = 0; i < 4; ++i) drawFrustumRect_[i] = in.Int();
    // The camera control is a nested serializable (class id 0xc9c628ec); a non-DB stream skips it, as in the original.
    void* object = nullptr;
    if (SC4ReadGZSerializable(stream, kCLSIDCameraControl, &object, false) && object) {
        auto* control = static_cast<cSC4CameraControl*>(static_cast<cIGZSerializable*>(object));
        SetCameraControl(control);
        static_cast<cIGZSerializable*>(object)->Release();
    }
    projectionState_ = static_cast<int>(in.Uint());
    viewState_ = static_cast<int>(in.Uint());
    cameraView_ = in.Int();
    return !stream.GetError() && in.ok;
}

// ---------------------------------------------------------------------------------------------
// The model change queue (RENDER3D-2)
//
// The queue is what puts models into the recovered draw pass: InsertModel builds the grid element that DrawStaticView
// and DrawDynamicView collect, and every static (backing-store) change is deferred into +0x2c0 until Draw drains it.
// The four entry points take their own reference on the model twice — once for the duration of the call and once on
// behalf of the grid or the queue — and release the call's reference before returning.
// ---------------------------------------------------------------------------------------------
namespace {
// 0x2bc0 in the original: the queue's byte size, i.e. 200 items of 0x38. Reaching it forces a full redraw.
constexpr std::size_t kMaxQueuedModelChanges = 0x2bc0 / sizeof(cSC43DRender::ModelChangeQueueItem);
// The tolerance ProcessModelChangeQueue's box intersection uses (the original compares |a - b| against 0.0001).
constexpr float kBoxEpsilon = 0.0001f;
// The isometric corner offsets WorldToContainerRect adds per rotation (0x1007620c4).
constexpr float kBoxDiagonal = 0.35355339f;   // 1 / (2 * sqrt(2))
constexpr float kBoxEdge = 0.14644661f;       // (1 - 1 / sqrt(2)) / 2

// The box the queue item stores (its +0x1c / +0x28 words).
cS3DBoundingBox ItemBox(const cSC43DRender::ModelChangeQueueItem& item) {
    cS3DBoundingBox box;
    std::memcpy(box.min, item.boundsMin, sizeof(box.min));
    std::memcpy(box.max, item.boundsMax, sizeof(box.max));
    return box;
}

// The drain's "do the old and the new box meet" test: every axis pair is compared with a 0.0001 tolerance so that
// boxes that merely touch still count as intersecting.
bool BoxesIntersect(const cS3DBoundingBox& a, const cS3DBoundingBox& b) {
    for (int axis = 0; axis < 3; ++axis) {
        if (!(a.min[axis] < b.max[axis] || std::fabs(a.min[axis] - b.max[axis]) < kBoxEpsilon)) return false;
        if (!(a.max[axis] > b.min[axis] || std::fabs(a.max[axis] - b.min[axis]) < kBoxEpsilon)) return false;
    }
    return true;
}

// The original's inlined box union (0x100762e6a..0x1007631ce): an empty first box leaves the second alone, an empty
// second box takes the first, otherwise the six min/max merges.
cS3DBoundingBox UnionBox(const cS3DBoundingBox& oldBox, const cS3DBoundingBox& newBox) {
    if (!(oldBox.min[0] <= oldBox.max[0])) return newBox;
    if (!(newBox.min[0] <= newBox.max[0])) return oldBox;
    cS3DBoundingBox merged = newBox;
    for (int axis = 0; axis < 3; ++axis) {
        merged.min[axis] = std::min(newBox.min[axis], oldBox.min[axis]);
        merged.max[axis] = std::max(newBox.max[axis], oldBox.max[axis]);
    }
    return merged;
}

// The quadrant flag is 1 unless the element is both not-highlighted and static.
std::uint32_t GridFlags(const SC4GridElement& element) { return ((element.flags >> 7) | ~(element.flags >> 3)) & 1u; }

// SC4_PERFLOG (port): what a view change's grid is made of. Made where the change is handled; no line when the grid was not rebuilt.
enum class GridPart { Queue, Listing, Boxes, Cells, Refill, Replace, StaticListing, StaticFlags, Count };
using GridParts = platform::PerfParts<GridPart>;
struct GridLine : GridParts {
    explicit GridLine(std::size_t queued) { count[1] = queued; }
    ~GridLine() {
        if (open != this || count[0] == 0) return;
        const double total = platform::PerfNowMs() - began;
        platform::PerfNote("grid parts: queue %.1f, listing %.1f, boxes %.1f, cells %.1f, refill %.1f, replace %.1f, static listing %.1f, "
                           "static flags %.1f, rest %.1f ms, elements %zu, models in the queue %zu",
                           ms[0], ms[1], ms[2], ms[3], ms[4], ms[5], ms[6], ms[7], Rest(total), count[0], count[1]);
    }
};
}  // namespace

SC43DGridElement* cSC43DRender::CreateGridElement() {
    // 0x100761edf..0x100761f08 (and the identical block in RebuildQuadGrid, 0x100765700): the element is 0x40 bytes,
    // its bounds start as the empty box 1,1,1,0,0,0 and its reference count at 1.
    auto* element = new SC43DGridElement();
    element->refCount = 1;
    return element;
}

cS3DBoundingBox cSC43DRender::ElementBox(const SC43DGridElement* element) {
    cS3DBoundingBox box;
    std::memcpy(box.min, &element->boundsMinX, sizeof(box.min));
    std::memcpy(box.max, &element->boundsMaxX, sizeof(box.max));
    return box;
}

void cSC43DRender::SetElementBox(SC43DGridElement* element, const cS3DBoundingBox& box) {
    std::memcpy(&element->boundsMinX, box.min, sizeof(box.min));
    std::memcpy(&element->boundsMaxX, box.max, sizeof(box.max));
}

void cSC43DRender::QueueDirtyRectangleForBox(int kind, const float* boxMin, const float* boxMax,
                                             s3d::cIS3DModelInstance* model, int extra, std::uint32_t thing) {
    // 0x100761a4e: ProjectBoundingBoxToViewportRectangle writes the rectangle's top-left and bottom-right corners into
    // two adjacent pairs, which is exactly a cRZRect.
    if (HoldsRedraws()) {   // port
        // Nothing is drawn for long. Until then every place goes, also one that the step's view does not show: the drawing's may by then. The loader brings
        // thousands in a step, at the farthest view mostly outside it: the drawing drops those (AddDirtyRectangle).
        constexpr std::size_t kMost = 65536;
        if (redrawAll_) return;
        if (redraws_.size() == kMost) return DoFullViewUpdate(kViewUpdateDirtyRectOverflow);
        Redraw redraw{kind, extra, {}, model};
        std::memcpy(redraw.box.min, boxMin, sizeof redraw.box.min);
        std::memcpy(redraw.box.max, boxMax, sizeof redraw.box.max);
        if (model) model->AddRef();
        redraws_.push_back(redraw);
        return;
    }
    int rectMin[2] = {0, 0};
    int rectMax[2] = {0, 0};
    DrawnView()->ProjectBoundingBoxToViewportRectangle(boxMin, boxMax, rectMin, rectMax);
    AddDirtyRectangle(kind, cRZRect{rectMin[0], rectMin[1], rectMax[0], rectMax[1]}, model, extra, thing);
}

void cSC43DRender::QueueModelChange(SC43DGridElement* element, s3d::cIS3DModelInstance* model, std::uint8_t change,
                                    const float* boxMin, const float* boxMax) {
    // The tail of InsertModel / RemoveModel / MoveModel / ChangeModel: reference the model for the queue, mark the
    // element queued and append the item (with the caller's box, or the empty box for the changes that carry none).
    model->AddRef();
    if (statics_) statics_->Changed(*element);   // port
    element->flags = static_cast<std::uint16_t>(element->flags | 0x10);
    ModelChangeQueueItem item;
    item.model = model;
    item.change = change;
    if (boxMin) {
        std::memcpy(item.boundsMin, boxMin, sizeof(item.boundsMin));
        std::memcpy(item.boundsMax, boxMax, sizeof(item.boundsMax));
    }
    modelChanges_.push_back(item);
    // The original compares the vector's byte size against 0x2bc0 (200 items).
    if (modelChanges_.size() != kMaxQueuedModelChanges) return;
    // OCB-only departure, for cities the original cannot load (over 4096 m on a side): drain the queue into dirty
    // rectangles instead of redrawing the whole view. Never while a queue walk or a Draw is running. (Built-in mod "simthread": in all cities on the
    // simulation thread, where a turn's old models go in pieces behind the picture.)
    if ((citySizeX_ > 4096.0f || citySizeZ_ > 4096.0f || platform::OnSimThread()) && !walkingModelChanges_ && !inDraw_ && !inStep_) {
        if (platform::HeliTraceOpen() || platform::HeliTraceEveryTick()) std::fprintf(stderr, "render: model-change queue drained at cap\n");
        ProcessModelChangeQueue();
        return;
    }
    DoFullViewUpdate(kViewUpdateDirtyRectOverflow);
}

void cSC43DRender::ClearModelChangeQueue() {
    // 0x10076113a: for each queued model clear the queued (0x10) and static (0x8) flags, then let RemoveModel do the
    // grid work while the queue slot's model pointer is temporarily cleared, and release the queue's reference.
    if (walkingModelChanges_) return;
    walkingModelChanges_ = true;
    for (ModelChangeQueueItem& item : modelChanges_) {
        if (!item.model) continue;
        auto* element = static_cast<SC43DGridElement*>(item.model->GetCustomData());
        s3d::cIS3DModelInstance* model = item.model;
        if (element) {
            element->flags = static_cast<std::uint16_t>(element->flags & ~0x18);
            item.model = nullptr;
            RemoveModel(model);
            item.model = model;
        }
        model->Release();
    }
    modelChanges_.clear();
    walkingModelChanges_ = false;
}

bool cSC43DRender::IsModelInserted(s3d::cIS3DModelInstance* model) {
    // 0x10076180e: the model's grid element (model custom data, vslot 0x28) carries the flags.
    if (!model) return false;
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    if (!element) return false;
    if ((element->flags & 0x10) != 0) {
        for (const ModelChangeQueueItem& item : modelChanges_) {
            if (item.model == model && item.change == 1) return false;
        }
        // An element that has been queued for more than eight changes is drained right here.
        if (modelChanges_.size() > 8) ProcessModelChangeQueue();
    }
    return true;
}

bool cSC43DRender::OrientIcon(s3d::cIS3DModelInstance* model, int rotation) {
    // Port (built-in mod "moderncamera"): a status icon shows its classic shape at every pitch (moderncamera::IconRotation).
    // Nothing is written while the view has the table's pitch and the icon is upright, so never while the mod has not been on;
    // an icon that is still tilted then (the mod was turned off, also while the icon was hidden) is put upright again.
    if ((model->GetProperties() & moderncamera::kStatusIconModel) == 0) return false;
    const int zoom = viewUtilities_->Zoom();
    const float tilt = moderncamera::PitchGeneration() != 0 ? kSC4PitchViewAngle[zoom] - viewUtilities_->PitchAngle() : 0.0f;
    cS3DTransform transform;
    model->GetTransform(transform);
    if (tilt == 0.0f && moderncamera::Upright(transform.rotation)) return false;
    moderncamera::IconRotation(-(static_cast<float>(rotation) * 1.5707964f), tilt, kSC4YViewAngle[zoom], transform.rotation);
    model->SetTransform(transform);
    return true;
}

bool cSC43DRender::InsertModel(s3d::cIS3DModelInstance* model) {
    // 0x100761e58
    if (!model) return false;
    // The original dereferences +0x188 without a check; the port's grid is created by Init, so guard it.
    if (!quadGrid_) return false;
    model->AddRef();
    bool result = false;
    bool create = false;
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    if (!element) {
        create = true;
    } else if ((element->flags & 0x10) != 0) {
        // The element has changes waiting: drain them, then build the element anyway (the original's jump to the
        // create path, see the header quirk).
        for (const ModelChangeQueueItem& item : modelChanges_) {
            if (item.model == model) {
                ProcessModelChangeQueue();
                create = true;
                break;
            }
        }
    }
    if (create) {
        element = static_cast<SC43DGridElement*>(model->GetCustomData());   // port: the drained queue may have freed the old one
        if (element) ForgetMover(element->mover);
        element = CreateGridElement();
        model->SetCustomData(element);
        OrientIcon(model, viewUtilities_->Rotation());   // port
        cS3DBoundingBox box;
        model->GetWorldBounds(box);
        SetElementBox(element, box);
        SC4RectFloat cellRect;
        WorldToContainerRect(&element->boundsMinX, &element->boundsMaxX, cellRect, viewUtilities_->Rotation());
        quadGrid_->SetGridRectForElement(cellRect, element);
        element->model = model;
        element->order = nextGridOrder_++;   // port: appended to its quadrants (ReplaceQuadGrid)
        element->flags = 0;
        UpdateGridElementObjectFlags(model, element);
        result = quadGrid_->AddElement(element, 1);
        if (!result) {
            model->SetCustomData(nullptr);
        } else {
            model->AddRef();   // the reference the grid holds while the element is in it
            element->flags = static_cast<std::uint16_t>(element->flags | 0x4);
            if (ModelShouldGoIntoBackingStore(element)) {
                // Insert: change 0, empty box (the item's defaults).
                QueueModelChange(element, model, 0, nullptr, nullptr);
            }
        }
        // Drop the local reference taken by CreateGridElement; the quadrants hold the element from here on.
        if (--element->refCount == 0) delete element;
    }
    model->Release();
    return result;
}

bool cSC43DRender::RemoveModel(s3d::cIS3DModelInstance* model) {
    // 0x100762628
    if (!model) return false;
    model->AddRef();
    bool result = false;
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    if (!element) {
        result = false;
    } else if ((element->flags & 0x8) == 0) {
        // A dynamic element leaves the grid immediately; RemoveElement deletes it when the last quadrant lets go.
        if ((element->flags & 0x10) != 0) ProcessModelChangeQueue();
        ForgetMover(element->mover);   // port
        ForgetThing(std::exchange(element->thing, 0));
        if (quadGrid_ && quadGrid_->RemoveElement(element)) {
            model->Release();   // the reference InsertModel took for the grid
            result = true;
        }
        model->SetCustomData(nullptr);
    } else {
        // A static element has to leave the backing store through the queue (change 1, its current box so the drain
        // can repaint where it was).
        if ((element->flags & 0x10) != 0) {
            ProcessModelChangeQueue();
            element = static_cast<SC43DGridElement*>(model->GetCustomData());
            if (!element) {
                model->Release();
                return false;
            }
        }
        const cS3DBoundingBox box = ElementBox(element);
        QueueModelChange(element, model, 1, box.min, box.max);
        result = true;
    }
    model->Release();
    return result;
}

bool cSC43DRender::MoveModel(s3d::cIS3DModelInstance* model) {
    // 0x10076279c: a model without an element is inserted; a dynamic one moves in place; a static one is queued with
    // the box it is leaving.
    if (!model) return false;
    model->AddRef();
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    if (!element) {
        InsertModel(model);
    } else if ((element->flags & 0x8) == 0) {
        MoveGridElement(element, model);
    } else {
        const cS3DBoundingBox box = ElementBox(element);
        QueueModelChange(element, model, 2, box.min, box.max);
    }
    model->Release();
    return true;
}

bool cSC43DRender::ChangeModel(s3d::cIS3DModelInstance* model, int change) {
    // 0x100762968. The change code is the queue item's byte: 1 toggles the 0x80 draw-attribute bit, 2 / 3 / 4 / 5 map
    // to the queue's 3 / 4 / 5 / 5 (4 never reaches the lookup: it forwards to MoveModel).
    if (!model) return false;
    if (change == 4) return MoveModel(model);
    model->AddRef();
    bool result = false;
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    if (element) {
        result = true;
        if (change == 1) {
            if (statics_) statics_->Changed(*element);   // port
            const s3d::SC4DrawAttributes attributes = model->GetDrawAttributes();
            // The original tests the byte after the flags word (local_7f at +1 of the returned struct).
            if (((attributes.flags >> 8) & 0xff) == 0) {
                element->flags = static_cast<std::uint16_t>(element->flags & ~0x80);
            } else {
                element->flags = static_cast<std::uint16_t>(element->flags | 0x80);
                if (quadGrid_) quadGrid_->SetQuadrantFlagsForElement(element, 1);
            }
        } else if (change == 5 || (element->flags & 0x8) != 0) {
            // 0x05050403 >> (8 * ((change - 2) & 3)), and 5 for anything past the table.
            static constexpr std::uint8_t kChangeCodes[4] = {3, 4, 5, 5};
            const std::uint32_t index = static_cast<std::uint32_t>(change - 2) & 3u;
            const std::uint8_t queued = (change - 2u) > 3u ? 5 : kChangeCodes[index];
            QueueModelChange(element, model, queued, nullptr, nullptr);
        }
    }
    model->Release();
    return result;
}

// ---------------------------------------------------------------------------------------------
// The drain Draw calls before the static view pass
// ---------------------------------------------------------------------------------------------
void cSC43DRender::ProcessModelChangeQueue() {
    // 0x100761896. For every queued item: clear the queued flag, apply the change to the element's flags, and (when
    // the backing store is live) queue the dirty rectangles the redraw needs. The queue is emptied at the end and the
    // walking guard keeps the entry points from re-entering it through RemoveModel.
    if (walkingModelChanges_) return;
    walkingModelChanges_ = true;
    const bool addDirty = mbBackingStoreEnabled && (HoldsRedraws() || !captureDirtyRectangles_);   // port: held ones are sorted out by Draw
    for (ModelChangeQueueItem& item : modelChanges_) {
        s3d::cIS3DModelInstance* model = item.model;
        if (!model) continue;
        auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
        static const bool queueTrace = std::getenv("SC4_RENDERQDEBUG") != nullptr;
        if (queueTrace) {
            const cS3DBoundingBox oldBox = ItemBox(item);
            int lo[2] = {0, 0}, hi[2] = {0, 0};
            if (viewUtilities_) viewUtilities_->ProjectBoundingBoxToViewportRectangle(oldBox.min, oldBox.max, lo, hi);
            std::fprintf(stderr, "render queue: model %p change %d element %p flags %04x dirty %d item rect %d,%d..%d,%d\n", static_cast<void*>(model),
                         item.change, static_cast<void*>(element), element ? element->flags : 0, addDirty, lo[0], lo[1], hi[0], hi[1]);
        }
        if (element) {
            const std::uint16_t flags = element->flags;
            element->flags = static_cast<std::uint16_t>(flags & ~0x10);
            switch (item.change) {
                case 0: {   // insert: from here on the element belongs in the static view
                    element->flags = static_cast<std::uint16_t>((flags & ~0x10) | 0x8);
                    if (statics_) quadGrid_->SetQuadrantFlagsForElement(element, 0);   // port: its quadrants' lists changed
                    if (addDirty) {
                        const int kind = (flags >> 9) & 1;   // the 0x200 property picks a partial update
                        cS3DBoundingBox box;
                        model->GetWorldBounds(box);
                        QueueDirtyRectangleForBox(kind, box.min, box.max, model, 0);
                    }
                    break;
                }
                case 1: {   // remove: repaint where it was, then take it out of the grid
                    element->flags = static_cast<std::uint16_t>(flags & ~0x18);
                    if (addDirty) {
                        const cS3DBoundingBox oldBox = ItemBox(item);
                        QueueDirtyRectangleForBox(2, oldBox.min, oldBox.max, model, 0);
                    }
                    s3d::cIS3DModelInstance* saved = item.model;
                    item.model = nullptr;
                    RemoveModel(saved);
                    item.model = saved;
                    break;
                }
                case 2: {   // move
                    if (!MoveGridElement(element, model) || !addDirty) break;
                    const int kind = (element->flags >> 9) & 1;
                    const cS3DBoundingBox oldBox = ItemBox(item);
                    cS3DBoundingBox box;
                    model->GetWorldBounds(box);
                    // The original repaints the union of the old and the new box when they meet, and both boxes
                    // separately when the move jumped over a gap.
                    if (BoxesIntersect(oldBox, box)) {
                        box = UnionBox(oldBox, box);
                        QueueDirtyRectangleForBox(kind, box.min, box.max, model, 0);
                    } else {
                        QueueDirtyRectangleForBox(kind, oldBox.min, oldBox.max, model, 0);
                        QueueDirtyRectangleForBox(kind, box.min, box.max, model, 0);
                    }
                    break;
                }
                case 3:
                case 4: {   // redraw a changed model (3 is an ordinary change, 4 a partial-update one)
                    if (!addDirty) break;
                    const int kind = item.change != 3 ? 3 : 0;
                    cS3DBoundingBox box;
                    model->GetWorldBounds(box);
                    QueueDirtyRectangleForBox(kind, box.min, box.max, model, 0);
                    break;
                }
                case 5: {   // the model's draw properties changed
                    UpdateGridElementObjectFlags(model, element);
                    const std::uint16_t updated = element->flags;
                    const bool staticNow = ModelShouldGoIntoBackingStore(element);
                    const std::uint16_t after = static_cast<std::uint16_t>(staticNow ? (updated | 0x8)
                                                                                    : (updated & ~0x8u));
                    element->flags = after;
                    // It stopped being static: the dynamic pass has to walk its quadrants. The original flags them only
                    // when it also repaints (0x100761d38), so a model that changed while a full redraw was pending could
                    // stay invisible until something else marked its quadrant.
                    if ((after & 0x8) == 0 && (updated & 0x8) != 0 && quadGrid_)
                        quadGrid_->SetQuadrantFlagsForElement(element, 1);
                    if (statics_ && (after & 0x8) != 0 && (updated & 0x8) == 0) quadGrid_->SetQuadrantFlagsForElement(element, 0);   // port
                    if (!addDirty) break;
                    if ((updated & 0x8) == 0 && (after & 0x8) != 0) {
                        // It became static: draw it into the backing store (the 8 marks the model draw).
                        const int kind = (after >> 9) & 1;
                        cS3DBoundingBox box;
                        model->GetWorldBounds(box);
                        QueueDirtyRectangleForBox(kind, box.min, box.max, model, 8);
                    } else if ((after & 0x8) == 0 && (updated & 0x8) != 0) {
                        // It stopped being static: repaint the area.
                        cS3DBoundingBox box;
                        model->GetWorldBounds(box);
                        QueueDirtyRectangleForBox(2, box.min, box.max, model, 0);
                    }
                    break;
                }
                default: break;
            }
            if (queueTrace) std::fprintf(stderr, "render queue: model %p now flags %04x\n", static_cast<void*>(model),
                                         static_cast<SC43DGridElement*>(model->GetCustomData()) ? static_cast<SC43DGridElement*>(model->GetCustomData())->flags : 0);
        }
        model->Release();   // the queue's reference
    }
    modelChanges_.clear();
    walkingModelChanges_ = false;
}

// ---------------------------------------------------------------------------------------------
// The world -> container mapping and the object flags (the queue's two helpers)
// ---------------------------------------------------------------------------------------------
void cSC43DRender::WorldToContainerRect(const float* boxMin, const float* boxMax, SC4RectFloat& out,
                                        int rotation) {
    // 0x1007620c4: two corners of the world box, chosen by the camera rotation, projected into fixed-view space and
    // shifted into container space; then widened by 2 units, clamped into the grid and repaired if degenerate. The
    // four rotations only differ in which two corners they pick and in the isometric offsets they apply to them.
    float first[3] = {0.0f, 0.0f, 0.0f};
    float second[3] = {0.0f, 0.0f, 0.0f};
    switch (rotation) {
        case 1: {
            const float size = boxMax[0] - boxMin[0];
            const float diagonal = size * kBoxDiagonal;
            const float edge = size * kBoxEdge;
            first[0] = boxMax[0] - edge;
            first[1] = boxMax[1];
            first[2] = boxMin[2] - diagonal;
            second[0] = boxMin[0] + edge;
            second[1] = boxMin[1];
            second[2] = boxMax[2] + diagonal;
            break;
        }
        case 2: {
            const float size = boxMax[2] - boxMin[2];
            const float diagonal = size * kBoxDiagonal;
            const float edge = size * kBoxEdge;
            first[0] = boxMax[0] + diagonal;
            first[1] = boxMax[1];
            first[2] = boxMax[2] - edge;
            second[0] = boxMin[0] - diagonal;
            second[1] = boxMin[1];
            second[2] = boxMin[2] + edge;
            break;
        }
        case 3: {
            const float size = boxMax[0] - boxMin[0];
            const float diagonal = size * kBoxDiagonal;
            const float edge = size * kBoxEdge;
            first[0] = boxMin[0] + edge;
            first[1] = boxMax[1];
            first[2] = boxMax[2] + diagonal;
            second[0] = boxMax[0] - edge;
            second[1] = boxMin[1];
            second[2] = boxMin[2] - diagonal;
            break;
        }
        default: {   // rotation 0
            const float size = boxMax[2] - boxMin[2];
            const float diagonal = size * kBoxDiagonal;
            const float edge = size * kBoxEdge;
            first[0] = boxMin[0] - diagonal;
            first[1] = boxMax[1];
            first[2] = boxMin[2] + edge;
            second[0] = boxMax[0] + diagonal;
            second[1] = boxMin[1];
            second[2] = boxMax[2] - edge;
            break;
        }
    }
    // The two fixed-view -> container offset tables (+0x3a8 / +0x3b8). The original indexes them with the rotation
    // unchecked; the port masks it so a caller cannot read past the arrays (every original caller passes 0..3).
    const int index = rotation & 3;
    viewUtilities_->ProjectPointToFixedViewCoordinates(first);
    first[0] = fixedViewToContainerX_[index] + first[0];
    first[1] = fixedViewToContainerY_[index] - first[1];
    viewUtilities_->ProjectPointToFixedViewCoordinates(second);
    second[0] = fixedViewToContainerX_[index] + second[0];
    second[1] = fixedViewToContainerY_[index] - second[1];
    float minX = first[0] - 2.0f;
    float minY = first[1] - 2.0f;
    float maxX = second[0] + 2.0f;
    float maxY = second[1] + 2.0f;
    out.x0 = minX;
    out.z0 = minY;
    out.x1 = maxX;
    out.z1 = maxY;
    if (minX <= 0.5f) {
        minX = 0.5f;
        out.x0 = minX;
    }
    if (minY <= 0.5f) {
        minY = 0.5f;
        out.z0 = minY;
    }
    const float gridSize = unknown190_;
    if (gridSize - 0.5f <= maxX) {
        maxX = gridSize - 0.5f;
        out.x1 = maxX;
    }
    if (gridSize - 0.5f <= maxY) {
        maxY = gridSize - 0.5f;
        out.z1 = maxY;
    }
    if (maxX <= minX) {
        minX = maxX - 0.1f;
        out.x0 = minX;
    }
    if (maxY <= minY) {
        minY = maxY - 0.1f;
        out.z0 = minY;
    }
    if (gridSize * 0.5f < maxX - minX) out.x1 = minX + 1.0f;
    if (gridSize * 0.5f < maxY - minY) out.z1 = minY + 1.0f;
}

void cSC43DRender::UpdateGridElementObjectFlags(s3d::cIS3DModelInstance* model, SC43DGridElement* element) {
    // 0x100762458: fold the model's properties and draw attributes into the element's flag word. 0xc01f is cleared
    // first, so every flag here is recomputed.
    const int properties = model->GetProperties();
    element->flags = static_cast<std::uint16_t>(((properties & 1) << 5) | (element->flags & 0xc01f));
    std::uint16_t bits = 0x101;
    const s3d::SC4DrawAttributes attributes = model->GetDrawAttributes();
    if ((attributes.flags & 4) == 0) {
        const s3d::SC4DrawAttributes other = model->GetDrawAttributes();   // the original asks twice
        bits = 0x100;
        if ((other.flags & 2) == 0) {
            if ((properties & 2) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x40);
            if ((properties & 4) == 0) goto propertyBits;
        }
    }
    element->flags = static_cast<std::uint16_t>(element->flags | bits);
propertyBits:
    if ((properties & 8) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x200);
    if ((properties & 0xf0) == 0) {
        element->flags = static_cast<std::uint16_t>(element->flags | 0x800);
        return;
    }
    if ((properties & 0x10) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x400);
    if ((properties & 0x20) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x800);
    if ((properties & 0x40) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x1000);
    if ((properties & 0x80) != 0) element->flags = static_cast<std::uint16_t>(element->flags | 0x2000);
}

bool cSC43DRender::ModelShouldGoIntoBackingStore(const SC43DGridElement* element) {
    // Windows 0x007c5540: an always-dynamic (0x100) or not-plainly-static element stays out; a static one goes in when
    // the zoom is under the limit of one of its groups: terrain (0x400), buildings and props (0x1800), flora (0x2000).
    // The zoom is the draw context's +0x14.
    const std::uint16_t flags = element->flags;
    // Port (built-in mod "simthread"): the city's, which may be ahead of the drawing's.
    const int zoom = movers_ && viewUtilities_ ? viewUtilities_->Zoom() : drawContext_ ? drawContext_->Zoom() : 0;
    IRender3DSettings& settings = RendererSettings();
    if ((flags & 0x100) != 0) return false;
    if ((flags & 0x60) != 0x40) return false;
    // Port (built-in mod "simthread"): the green copy of a hidden automaton (cSC4Automaton::InitGhostModel) moves like the automaton, but by its
    // properties it is static, in the original too. A single move of such a thing is drawn over the static view and clears nothing. With the mod
    // off it moves in every frame, and moves that wait together are merged into a rectangle that is cleared; a step's comes alone, and the copies
    // before it stayed. So here it is drawn anew over the static view in each picture, as the automaton is.
    if (statics_ && platform::CitySimBeside() && element->model && (element->model->GetDrawAttributes().flags & 0x20) != 0) return false;
    if ((flags & 0x400) != 0 && zoom < settings.BackingStoreMaxZoomTerrain()) return true;
    if ((flags & 0x1800) != 0 && zoom < settings.BackingStoreMaxZoomBuildingsProps()) return true;
    return (flags & 0x2000) != 0 && zoom < settings.BackingStoreMaxZoomFlora();
}

bool cSC43DRender::MoveGridElement(SC43DGridElement* element, s3d::cIS3DModelInstance* model) {
    // 0x1007628d6: refresh the element's box, remap it to cells and move it; a rejected move drops the element.
    if (!element || !model || !quadGrid_) return false;
    cS3DBoundingBox box;
    model->GetWorldBounds(box);
    SetElementBox(element, box);
    SC4RectFloat cellRect;
    WorldToContainerRect(&element->boundsMinX, &element->boundsMaxX, cellRect, viewUtilities_->Rotation());
    const std::uint32_t gridFlags = GridFlags(*element);
    const std::int32_t cells[4] = {element->x0, element->z0, element->x1, element->z1};
    if (statics_) statics_->Moved(*element);
    ++element->refCount;   // port: until its numbers are given back
    const bool moved = quadGrid_->MoveElement(element, cellRect, gridFlags);
    if (!moved) {
        model->SetCustomData(nullptr);
        ForgetMover(element->mover);
        ForgetThing(std::exchange(element->thing, 0));
    }
    // port: other cells append the element to its new quadrants (ReplaceQuadGrid). A failed move may free the element.
    // Known limit: the quad grid's removal swaps the last entry into the removed slot, so one saved rank per element cannot
    // reproduce every classic-grid order after removals or moves while tilted (demolition, simulation updates with the mod
    // on). Turning the mod off restores the order of the last table-pitch grid, later elements appended.
    if (moved && (cells[0] != element->x0 || cells[1] != element->z0 || cells[2] != element->x1 || cells[3] != element->z1))
        element->order = nextGridOrder_++;
    if (--element->refCount == 0) delete element;
    return moved;
}

// ---------------------------------------------------------------------------------------------
// The quad grid rebuild (zoom / rotation changes)
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::RebuildQuadGrid(int oldZoom, int oldRotation, int newZoom, int newRotation, bool staticFlags) {
    // 0x100765592: only a zoom or rotation change matters; every element is re-created and re-inserted into a fresh
    // grid (the old grid's cell metrics are still used for the cell rectangle, see the header quirk).
    if (newZoom == oldZoom && newRotation == oldRotation) return false;
    if (GridParts::open && quadGrid_) GridParts::open->count[0] = static_cast<std::size_t>(std::max(quadGrid_->ElementCount(), 0));
    const bool classic = moderncamera::PitchGeneration() == 0;   // port: asked before the block below ends a wait for it
    if (viewUtilities_) {
        gridPitch_ = viewUtilities_->PitchAngle();   // port: what Draw compares the camera's pitch with
        if (moderncamera::PitchGeneration() != 0) {
            // Port (built-in mod "moderncamera"; never while the mod is off): the grid's Y offsets (+0x3b8) place the
            // city's depth for the table's pitches, 45 degrees at most. A steeper view spreads that depth further down the
            // grid, past its end in a large city, where the cell rectangles are clamped together; the offsets move up by the
            // excess. Every element is put into the new grid with them below. At a table pitch they are Init's values.
            const float scale = static_cast<float>(mapScaleFactor_ * cityContainerScale_);   // as SetFixedViewToContainerOffsets
            const float excess = std::max(0.0f, std::sin(gridPitch_) - std::sin(kSC4PitchViewAngle[4]));
            for (int i = 0; i < 4; ++i) {
                const float yaw = kSC4YViewAngle[0] + static_cast<float>(i) * 1.5707964f;
                // the largest view depth of a city corner (ProjectPointToFixedViewCoordinates: z * cos(yaw) + x * sin(-yaw))
                const float depth = citySizeZ_ * std::max(std::cos(yaw), 0.0f) + citySizeX_ * std::max(std::sin(-yaw), 0.0f);
                fixedViewToContainerY_[i] = scale * kFVToCYBase[i] - excess * depth;
            }
            // The mod is off and this grid is at the table's pitch, with the Init offsets just set: from here the renderer
            // runs as if the mod had never been on (no pitch check in Draw, no offsets above).
            if (!moderncamera::On() && gridPitch_ == kSC4PitchViewAngle[viewUtilities_->Zoom()]) moderncamera::ResetPitchGeneration();
        }
    }
    // Port (built-in mods "simthread" and "moderncamera"): a fresh grid has the same elements with other cells and lists, so it is made in
    // place, in a fraction of the time: with the simulation thread, and once the camera was tilted (not `classic`) without it too. Lockstep and
    // a hidden thread's tutorial cities rebuild as before, and so does the mod "moderncamera" gone off: ReplaceQuadGrid restores the order.
    const platform::SimThreadMode mode = platform::CitySimThreadMode();
    const bool inPlace = classic ? mode == platform::SimThreadMode::Normal
                                 : moderncamera::On() && mode != platform::SimThreadMode::Lockstep && !platform::CityWorkerHidden();
    if (inPlace)
        ReorderQuadGrid(newRotation, staticFlags);
    else
        ReplaceQuadGrid(newRotation);
    if (moderncamera::LogOn() && quadGrid_) {
        // SC4_CAMLOG: one line per rebuild; the hashes cover the elements' world boxes, in the grid's order and as a set,
        // so two runs can compare the grids the same view was given
        const int count = quadGrid_->ElementCount();
        std::vector<SC4GridElement*> all(static_cast<std::size_t>(count > 0 ? count : 0));
        int found = count;
        if (count > 0) quadGrid_->GetAllElements(all.data(), found);
        std::uint32_t ordered = 2166136261u, set = 0;
        for (int i = 0; i < found; ++i) {
            const auto* element = static_cast<const SC43DGridElement*>(all[static_cast<std::size_t>(i)]);
            const float box[6] = {element->boundsMinX, element->boundsMinY, element->boundsMinZ,
                                  element->boundsMaxX, element->boundsMaxY, element->boundsMaxZ};
            std::uint32_t h = 2166136261u;
            for (const float v : box) {
                std::uint32_t bits = 0;
                std::memcpy(&bits, &v, sizeof(bits));
                h = (h ^ bits) * 16777619u;
            }
            ordered = (ordered ^ h) * 16777619u;
            set += h;
        }
        std::fprintf(stderr, "render: grid rebuild, zoom %d -> %d, rotation %d -> %d, pitch %.6f, elements %d, order %08x, set %08x, frame %d\n",
                     oldZoom, newZoom, oldRotation, newRotation, static_cast<double>(gridPitch_), found, ordered, set, changeCounter_);
    }
    return inPlace && staticFlags;
}

void cSC43DRender::ReplaceQuadGrid(int newRotation) {
    if (!quadGrid_) return;
    int count = quadGrid_->ElementCount();
    if (count <= 0) {
        gridTilted_ = moderncamera::Tilted();   // port: nothing in it to keep an order for; what comes in next is placed at this pitch
        return;
    }
    GridParts::Skip();
    std::vector<SC4GridElement*> elements(static_cast<std::size_t>(count));
    quadGrid_->GetAllElements(elements.data(), count);
    // Port (built-in mod "moderncamera"): a grid lists its elements by their first quadrant, and elements that share it in
    // the order this function put them in; equal draw keys keep that order (SortModelList). A tilted grid's quadrants
    // differ, so once the mod is off the grid built from one takes the order of the last grid at a table pitch back up, and
    // the view drawn then matches one where the mod never was on. While the mod is on, the old grid's order is kept, as the
    // original does: a tilted -> tilted rebuild sorted here broke ties unlike the reference build (far-corner shots).
    const bool restoreOrder = gridTilted_ && !moderncamera::On();
    if (restoreOrder)
        std::stable_sort(elements.begin(), elements.begin() + count, [](SC4GridElement* a, SC4GridElement* b) {
            return static_cast<SC43DGridElement*>(a)->order < static_cast<SC43DGridElement*>(b)->order;
        });
    GridParts::Lap(GridPart::Listing);
    SC4QuadGrid* newGrid = CreateQuadGrid();
    for (int i = 0; i < count; ++i) {
        auto* old = static_cast<SC43DGridElement*>(elements[static_cast<std::size_t>(i)]);
        s3d::cIS3DModelInstance* model = old->model;
        if (!model) continue;
        auto* element = CreateGridElement();
        element->flags = old->flags;
        element->model = model;
        element->order = gridTilted_ ? old->order : static_cast<std::uint32_t>(i);
        element->mover = old->mover;
        element->thing = old->thing;
        const bool turned = OrientIcon(model, newRotation);   // port
        cS3DBoundingBox worldBox;
        model->GetWorldBounds(worldBox);
        SetElementBox(element, turned ? worldBox : ElementBox(old));   // a turned icon's old box has its old shape
        if (statics_) {
            if (movers_) movers_->Replaced(element->mover);
            statics_->Replaced(*element);
            if (turned) statics_->Moved(*element);
        }
        SC4RectFloat cellRect;
        WorldToContainerRect(worldBox.min, worldBox.max, cellRect, newRotation);
        quadGrid_->SetGridRectForElement(cellRect, element);   // quirk: the old grid's cell size
        model->SetCustomData(element);
        const std::uint32_t gridFlags = GridFlags(*element);
        if (!newGrid->AddElement(element, gridFlags)) {
            // The original retries with the cell rectangle (0, 0)-(1, 1) and gives up on the model's element.
            element->x0 = 0;
            element->z0 = 0;
            element->x1 = 1;
            element->z1 = 1;
            if (!newGrid->AddElement(element, gridFlags)) {
                model->SetCustomData(nullptr);
                ForgetMover(element->mover);
                ForgetThing(std::exchange(element->thing, 0));
            }
        }
        if (--element->refCount == 0) delete element;
    }
    if (!gridTilted_) nextGridOrder_ = static_cast<std::uint32_t>(count);
    gridTilted_ = moderncamera::Tilted() || (gridTilted_ && !restoreOrder);   // a grid in a tilted one's order
    if (statics_) {   // the drawing asks this one for its cells, also while a step is here
        statics_->AllLists();
        quadGrid_->Trade(*newGrid);
        delete newGrid;
        GridParts::Lap(GridPart::Replace);
        return;
    }
    delete quadGrid_;
    quadGrid_ = newGrid;
    GridParts::Lap(GridPart::Replace);
}

void cSC43DRender::ReorderQuadGrid(int rotation, bool staticFlags) {
    if (!quadGrid_) return;
    int count = quadGrid_->ElementCount();
    if (count <= 0) {
        gridTilted_ = moderncamera::Tilted();   // as ReplaceQuadGrid
        return;
    }
    // The order a fresh grid is filled in, which is GetAllElements': by first quadrant, then as that one lists them. Without its marks.
    GridParts::Skip();
    const int dimension = quadGrid_->Dimension();
    std::vector<std::vector<SC4GridElement*>> columns(static_cast<std::size_t>(dimension));   // listed by several threads (sc4/StepCopy.h)
    sc4::CopyInParts(columns.size(), [&](std::size_t begin, std::size_t end) {
        for (int x = static_cast<int>(begin); x < static_cast<int>(end); ++x)
            for (int z = 0; z < dimension; ++z)
                for (SC4GridElement* element : quadGrid_->Quadrant(x, z).elements)
                    if (std::max(element->x0, 0) == x && std::max(element->z0, 0) == z) columns[static_cast<std::size_t>(x)].push_back(element);
    }, quadGrid_->PartColumns());
    std::vector<SC4GridElement*> elements;
    elements.reserve(static_cast<std::size_t>(count));
    for (const std::vector<SC4GridElement*>& column : columns) elements.insert(elements.end(), column.begin(), column.end());
    count = static_cast<int>(elements.size());
    GridParts::Lap(GridPart::Listing);
    // Every model is asked, as for a fresh grid: a box may be another one that the renderer was not told of (a turn with
    // SC4_BACKGROUNDLOAD=off). It is mostly waiting for memory, so several threads ask the models whose answer is a read only (sc4/StepCopy.h).
    std::vector<cS3DBoundingBox> boxes(static_cast<std::size_t>(count));
    enum class Left : std::uint8_t { All, Nothing, GoesIn, StaysOut };   // of an element, for the thread that has the city
    std::vector<Left> left(static_cast<std::size_t>(count), Left::All);
    sc4::CopyInParts(boxes.size(), [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            auto* element = static_cast<SC43DGridElement*>(elements[i]);
            if (!gridTilted_) element->order = static_cast<std::uint32_t>(i);   // else the last table-pitch grid's (ReplaceQuadGrid)
            if (!element->model->OnlyReads() || (element->model->GetProperties() & moderncamera::kStatusIconModel) != 0) continue;
            element->model->GetWorldBounds(boxes[i]);
            const bool was = (element->flags & 0x8) != 0, goesIn = staticFlags ? ModelShouldGoIntoBackingStore(element) : was;
            left[i] = goesIn == was ? Left::Nothing : goesIn ? Left::GoesIn : Left::StaysOut;
        }
    });
    // What has an order or is shared (the reports, the quadrants' flags), icons and the other models, in the grid's order.
    for (int i = 0; i < count; ++i) {
        const Left rest = left[static_cast<std::size_t>(i)];
        if (rest == Left::Nothing) continue;
        auto* element = static_cast<SC43DGridElement*>(elements[static_cast<std::size_t>(i)]);
        if (rest != Left::All) {
            SetStaticFlag(element, rest == Left::GoesIn);
            continue;
        }
        cS3DBoundingBox& worldBox = boxes[static_cast<std::size_t>(i)];
        const bool turned = OrientIcon(element->model, rotation);   // port
        element->model->GetWorldBounds(worldBox);
        // At a zoom, while the model is at hand: no second walk for it. Refill's GridFlags reads the new bit; the quadrants' flags it
        // makes of it are all set anyway (ReevaluateBackingStoreObjectFlags).
        if (staticFlags) ReevaluateStaticFlag(element);
        if (!turned) continue;
        SetElementBox(element, worldBox);   // a turned icon's old box has its old shape
        if (statics_) statics_->Moved(*element);
    }
    GridParts::Lap(GridPart::Boxes);
    // The new cells, on several threads (sc4/StepCopy.h). A box with cells on one axis only goes to the first cells too; the fresh
    // grid would keep it in no list (no such place is known). Refill reports the quadrants an element leaves and those it comes to.
    const int last = dimension - 1;
    sc4::CopyInParts(boxes.size(), [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            SC4RectFloat cellRect;
            WorldToContainerRect(boxes[i].min, boxes[i].max, cellRect, rotation);
            SC4GridElement placed;
            quadGrid_->SetGridRectForElement(cellRect, &placed);
            if (std::max(placed.x0, 0) > std::min(placed.x1, last) || std::max(placed.z0, 0) > std::min(placed.z1, last))
                placed.x0 = placed.z0 = 0, placed.x1 = placed.z1 = 1;   // outside the grid: as ReplaceQuadGrid's second try
            SC4GridElement* element = elements[i];
            element->x0 = placed.x0, element->z0 = placed.z0, element->x1 = placed.x1, element->z1 = placed.z1;
        }
    });
    GridParts::Lap(GridPart::Cells);
    if (!gridTilted_) nextGridOrder_ = static_cast<std::uint32_t>(count);
    gridTilted_ = gridTilted_ || moderncamera::Tilted();
    quadGrid_->Refill(elements.data(), count, GridFlags);
    GridParts::Lap(GridPart::Refill);
}

void cSC43DRender::DoViewRotationChange2(int oldZoom, int oldRotation, int newZoom, int newRotation) {
    // 0x10076385e: the camera rotation changed (the caller already compared the two rotations). Everything the old
    // rotation placed in the grid is rebuilt, the backing store goes stale and the dirty rectangles are dropped.
    if (oldRotation == newRotation) return;
    const GridLine line(modelChanges_.size());
    if (!modelChanges_.empty()) ProcessModelChangeQueue();
    GridParts::Lap(GridPart::Queue);
    captureDirtyRectangles_ = true;
    backingStoreValid_ = false;
    drawContext_->SetZoomAndRotation(newZoom, newRotation);
    RebuildQuadGrid(oldZoom, oldRotation, newZoom, newRotation);
    viewUtilities_->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    ++changeCounter_;
    ClearDirtyRectangleQueue();
    stepsStatics_ = turnView_ = false;   // port: the next picture is a whole one of the new view: with the city, or asked for (AsksWhole)
}

void cSC43DRender::DoViewZoomChange3(int oldZoom, int oldRotation, int newZoom, int newRotation) {
    // Windows 0x007caa60: the zoom changed. The backing store is on under kBackingStoreMaxZoomAll, the grid is
    // rebuilt and every element's static flag re-evaluated.
    if (oldZoom == newZoom) return;
    const GridLine line(modelChanges_.size());
    if (!modelChanges_.empty()) ProcessModelChangeQueue();
    GridParts::Lap(GridPart::Queue);
    UpdateBackingStoreForZoom(newZoom);
    captureDirtyRectangles_ = true;
    backingStoreValid_ = false;
    stepsStatics_ = turnView_ = false;   // port
    drawContext_->SetZoomAndRotation(newZoom, newRotation);
    const bool flagsSet = RebuildQuadGrid(oldZoom, oldRotation, newZoom, newRotation, true);
    viewUtilities_->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
    ReevaluateBackingStoreObjectFlags(flagsSet);
    viewContainerRectValid_ = false;
    drawContainerRectValid_ = false;
    ++changeCounter_;
    ClearDirtyRectangleQueue();
}

void cSC43DRender::DoViewPitchChange() {
    // Port (built-in mod "moderncamera", after SC4CameraController::FlushPendingViewUpdates): the pitch changed while the
    // zoom and the rotation stayed. A model's grid cells are its box projected with the pitch (WorldToContainerRect), and
    // the visible cells are found with the camera's pitch of the frame, so a grid of another pitch hides models that are on
    // screen. As the mod does, the rotation handler runs with a previous rotation that differs: every model goes into a
    // fresh grid (RebuildQuadGrid, which also fits the grid's offsets to the pitch), the backing store goes stale and the
    // whole view is drawn again. Draw calls this, so a frame rebuilds once.
    if (!cameraControl_ || !drawContext_) return;
    if (moderncamera::LogOn())   // SC4_CAMLOG
        std::fprintf(stderr, "render: pitch change, grid %.6f -> %.6f, frame %d\n", static_cast<double>(gridPitch_),
                     static_cast<double>(viewUtilities_->PitchAngle()), changeCounter_);
    viewOffsetX_ = 0;   // a pending translated update would slide a picture of the old pitch
    viewOffsetY_ = 0;
    viewPixelOffsetX_ = 0;
    viewPixelOffsetY_ = 0;
    const int zoom = viewUtilities_->Zoom(), rotation = viewUtilities_->Rotation();
    DoViewRotationChange2(zoom, (rotation + 1) & 3, zoom, rotation);
}

void cSC43DRender::ReevaluateStaticFlag(SC43DGridElement* element) { SetStaticFlag(element, ModelShouldGoIntoBackingStore(element)); }

void cSC43DRender::SetStaticFlag(SC43DGridElement* element, bool goesIn) {
    const std::uint16_t flags = element->flags;
    element->flags = static_cast<std::uint16_t>(goesIn ? flags | 0x8u : flags & ~0x8u);
    if (statics_ && ((element->flags ^ flags) & 0x8) != 0) {   // port: its quadrants' lists changed, and it may have drawn itself meanwhile
        quadGrid_->SetQuadrantFlagsForElement(element, 0);
        if ((element->flags & 0x8) != 0) statics_->Changed(*element);
        else if (platform::OnMainThread()) statics_->Left(*element);
    }
}

void cSC43DRender::ReevaluateBackingStoreObjectFlags(bool flagsSet) {
    // 0x1007657c6: after a zoom change every element's static flag is recomputed, and every quadrant is marked as
    // filled so the dynamic pass walks it.
    if (!quadGrid_) return;
    GridParts::Skip();
    int count = flagsSet ? 0 : quadGrid_->ElementCount();
    if (count > 0) {
        std::vector<SC4GridElement*> elements(static_cast<std::size_t>(count));
        quadGrid_->GetAllElements(elements.data(), count);
        GridParts::Lap(GridPart::StaticListing);
        for (int i = 0; i < count; ++i) ReevaluateStaticFlag(static_cast<SC43DGridElement*>(elements[static_cast<std::size_t>(i)]));
    }
    // The original walks the grid's own quadrant vectors; the port walks the axes.
    const int dimension = quadGrid_->Dimension();
    for (int x = 0; x < dimension; ++x)
        for (int z = 0; z < dimension; ++z) {
            SC4QuadGridQuadrant& quadrant = quadGrid_->Quadrant(x, z);
            quadrant.flags = (quadrant.flags & 0xffff0000u) | 1u;
            quadrant.changed |= 1;
        }
    GridParts::Lap(GridPart::StaticFlags);
}


// ---------------------------------------------------------------------------------------------
// The per-frame draw pass (RENDER3D-1)
//
// The decompiler drops the driver arguments of every draw call here (they go through cIGZGDriver's vtable), so the
// slot of each one was read from the disassembly: `call qword ptr [rax + 0x58]` is Clear (slot 11 = 0x58 / 8), +0x60
// is ClearColor (12), +0x68 ClearDepth (13), +0x28 InterleavedArrays (5), and the renderer's own vtable calls are
// +0xc0 Set3DCameraView (24), +0xc8 Set2DCameraView (25), +0xd0 SetUICameraView (26), +0x178 ClearViewport (47) and
// +0x188 DrawViewportRectangle (49). Model draws are cIS3DModelInstance::Draw (vslot 0x60) and its sort value
// (vslot 0x88).
// ---------------------------------------------------------------------------------------------
namespace {

constexpr float kColourMagic = 49152.0f;       // 1.5 * 2^15: one ulp is 1/256, so the bit delta is value * 256
constexpr std::int32_t kColourMagicBits = 0x47400000;
constexpr std::uint32_t kColourBlack = 0xff000000u;   // nS3D::kColorARGB8Black
// (0x100a2a190) the block / background texture size per zoom level. The original indexes it with the draw context's
// zoom unchecked; the port clamps the index (zoom 7+ would read unrelated data in the original).
constexpr int kTextureSizeTable[7] = {1024, 512, 256, 128, 64, 32, 16};
// ClearViewport draws at a fixed depth in front of the whole scene.
constexpr float kViewportClearZ = -32500.0f;
// The driver's vertex formats the viewport rectangles use (eGDVertexFormat).
constexpr std::uint32_t kVertexFormatV3fC4ub = 1;   // 16 bytes: x, y, z, packed r/g/b/a
constexpr std::uint32_t kVertexFormatV3fT2f = 2;    // 20 bytes: x, y, z, u, v

// The original's unit-float -> byte conversion (see gd::QuantizeUnitFloat): the bits of (value + 49152.0f) minus the
// bits of 49152.0f give round(value * 256), and folding the high byte into the low one turns 256 into 255.
std::uint8_t PackViewportColourByte(float value) {
    const float added = value + kColourMagic;
    std::int32_t bits = 0;
    std::memcpy(&bits, &added, sizeof(bits));
    const std::int32_t v = bits - kColourMagicBits;
    return static_cast<std::uint8_t>((v & 0xff) - ((v >> 8) & 0xff));
}

// The four bytes of one V3F_C4UB vertex colour, in memory order r, g, b, a (0x1007677da).
std::uint32_t PackViewportColour(const float* colour) {
    return static_cast<std::uint32_t>(PackViewportColourByte(colour[0])) |
           (static_cast<std::uint32_t>(PackViewportColourByte(colour[1])) << 8) |
           (static_cast<std::uint32_t>(PackViewportColourByte(colour[2])) << 16) |
           (static_cast<std::uint32_t>(PackViewportColourByte(colour[3])) << 24);
}

// SC4ViewUtilities::viewportRect_ (+0x234) and the other int rectangles as a cRZRect.
cRZRect AsRect(const std::int32_t* rect) { return cRZRect{rect[0], rect[1], rect[2], rect[3]}; }

// (anonymous namespace)::SC4ComputeViewportZProjection @ 0x10076529e: the gradient of the viewport Z with respect to
// world x / y / z (out[0..2]) and the Z of the world origin plus one (out[3]). The passes use it to turn an element's
// world bounds into a depth key.
void ComputeViewportZProjection(float* out, const SC4ViewUtilities& utilities) {
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    const float alongX[3] = {1.0f, 0.0f, 0.0f};
    const float alongY[3] = {0.0f, 1.0f, 0.0f};
    const float alongZ[3] = {0.0f, 0.0f, 1.0f};
    const float z0 = utilities.ProjectPointToViewportZ(origin);
    const float zx = utilities.ProjectPointToViewportZ(alongX);
    const float zy = utilities.ProjectPointToViewportZ(alongY);
    const float zz = utilities.ProjectPointToViewportZ(alongZ);
    out[0] = zx - z0;
    out[1] = zy - z0;
    out[2] = zz - z0;
    out[3] = z0 + 1.0f;
}

}  // namespace

// The original's own sort (render/scene/DrawOrder.h).
void SortModelList(cSC4ModelSortElement* list, int count, bool frontToBack) { scene::SortByKey(list, count, frontToBack); }

namespace {

// The depth key the two view draws build for one element (Windows 0x007c2eb0): the element's projected middle plus half of
// its projected size, each axis' share of the size taken as a positive amount, rounded to 1/65535. withSortValue mixes in the
// model's own sort value (vslot 0x88), as the static view and the first dynamic list do (0x007c7510, 0x007c7ac8):
// key = round(value * 65535) + (sortValue & 0xffff0000) + sortValue * 0x10000.
// Port: the arithmetic is scene::DepthKey's (render/scene/DrawOrder.h), which the drawing without the city lock uses too.
std::uint32_t ModelSortKey(const SC43DGridElement& element, const float* projection, bool withSortValue) {
    std::uint32_t sortValue = 0;
    if (withSortValue && element.model) element.model->GetSortValue(sortValue);
    return scene::DepthKey(element.Box(), projection, sortValue);
}

// The static view's passes (0x100764c54): the models that ask for a further one (draw: true) are collected in the other list.
template <class Entry, class Draw>
void DrawInPasses(SC4DrawContext& context, std::vector<Entry>& first, std::vector<Entry>& second, Draw&& draw) {
    context.SetRenderPass(0);
    int source = 0;
    std::vector<Entry>* lists[2] = {&first, &second};
    while (true) {
        std::vector<Entry>& current = *lists[source];
        std::vector<Entry>& next = *lists[1 - source];
        for (const Entry& entry : current)
            if (draw(entry)) next.push_back(entry);
        const std::size_t remaining = next.size();
        current.clear();
        source = 1 - source;
        context.SetRenderPass(context.RenderPass() + 1);
        if (remaining == 0 || context.RenderPass() >= 12) break;
    }
}

// The two shake tables the original keeps at 0x100b73820 / 0x100b73840 (built once, seed 0x58) and its generator.
std::vector<cS3DVector2> sShakeTableRandom;
std::vector<cS3DVector2> sShakeTableSine;
std::unique_ptr<cRZRandom> sShakeRandom;

IRender3DSettings& RendererSettings() {
    static DefaultSettings defaults;
    IRender3DHost* host = cSC43DRender::Host();
    IRender3DSettings* settings = host ? host->Settings() : nullptr;
    return settings ? *settings : defaults;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Backing store copy (the original's raw glBlitFramebufferEXT pairs, now the driver's IBackingStore service)
// ---------------------------------------------------------------------------------------------
bool cSC43DRender::SaveBackingStore() {
    // 0x1007641b4: when the Mac build has just zoomed, the shake offsets are dropped and the store is refilled once
    // before the normal save.
    if (mbMacJustZoomed && !DrawsLevel()) {
        const int shakeX = shakeX_;
        const int shakeY = shakeY_;
        if (shakeX != 0 || shakeY != 0) {
            shakeX_ = 0;
            shakeY_ = 0;
            SaveBackingStore(0, 0, viewportWidth_, viewportHeight_);
            shakeX_ = shakeX;
            shakeY_ = shakeY;
            mbMacJustZoomed = false;
        }
    }
    return SaveBackingStore(0, 0, viewportWidth_, viewportHeight_);
}

bool cSC43DRender::SaveBackingStore(int x, int y, int width, int height) {
    // 0x100764aec: frame -> store. The shake offsets shift the copied block and the block is clipped to the viewport.
    int sourceX = x;
    int sourceY = y;
    int destinationX = x;
    int destinationY = y;
    int copyWidth = width;
    int copyHeight = height;
    const bool level = DrawsLevel();   // port
    const int shakeX = level ? 0 : shakeX_;
    const int shakeY = level ? 0 : shakeY_;
    if (shakeX != 0 || shakeY != 0) {
        const int shiftedX = x - shakeX;
        if (shiftedX < 0) {
            if (width - shakeX == 0 || width < shakeX) return true;
            sourceX = x + shakeX;
            copyWidth = width - shakeX;
            destinationX = 0;
        } else {
            if (viewportWidth_ < shiftedX + width) {
                copyWidth = viewportWidth_ - shiftedX;
                if (copyWidth == 0 || viewportWidth_ < shiftedX) return true;
            }
            destinationX = shiftedX;
        }
        const int shiftedY = y - shakeY;
        if (shiftedY < 0) {
            if (height - shakeY == 0 || height < shakeY) return true;
            sourceY = shakeY + y;
            copyHeight = height - shakeY;
            destinationY = 0;
        } else {
            if (viewportHeight_ < shiftedY + height) {
                copyHeight = viewportHeight_ - shiftedY;
                if (copyHeight == 0 || viewportHeight_ < shiftedY) return true;
            }
            destinationY = shiftedY;
        }
    }
    if (copyHeight < 1) return false;
    if (copyWidth < 1) return false;
    // A full-frame save always works; a partial one needs the buffer-region extension's partial writes.
    if (!partialWritesAllowed_ && (copyWidth != viewportWidth_ || copyHeight != viewportHeight_)) return false;
    if (!mpBackingStoreExtension || !mpBackingStoreExtension->Exists()) return false;   // Windows 0x007c2a3d, 0x007c2a41
    mpBackingStoreExtension->SaveFromFrame(sourceX, sourceY, copyWidth, copyHeight, destinationX, destinationY);
    return true;
}

bool cSC43DRender::RestoreShaken(int shakeX, int shakeY) {
    // Windows 0x007c38d0: store -> frame. The shaken image is the store's block shortened by the shake distance, read from
    // |shake| for a negative shake and written at the shake for a positive one.
    int width = viewportWidth_;
    int height = viewportHeight_;
    int destinationX = 0;
    int destinationY = 0;
    int sourceX = 0;
    int sourceY = 0;
    if (shakeX != 0 || shakeY != 0) {
        const int distanceX = shakeX < 0 ? -shakeX : shakeX;
        const int distanceY = shakeY < 0 ? -shakeY : shakeY;
        sourceX = shakeX < 0 ? distanceX : 0;
        destinationX = shakeX < 0 ? 0 : shakeX;
        sourceY = shakeY < 0 ? distanceY : 0;
        destinationY = shakeY < 0 ? 0 : shakeY;
        width = viewportWidth_ - distanceX;
        height = viewportHeight_ - distanceY;
        RestoreUnmovedBackingStore();   // the edge the shortened block leaves out
    }
    RestoreBackingStore(destinationX, destinationY, width, height, sourceX, sourceY);
    return true;
}

void cSC43DRender::RestoreUnmovedBackingStore() {
    // Port: the original never clears its frame, so a part of the view that a moved copy of the store leaves out, and that
    // nothing draws afterwards, still shows the picture it had. The port's frame starts every picture cleared
    // (NativeCityView::Draw), so the stored view is put there first, where it was.
    if (mpBackingStoreExtension) mpBackingStoreExtension->RestoreToFrame(0, 0, viewportWidth_, viewportHeight_, 0, 0);
}

bool cSC43DRender::RestoreBackingStore(int dstX, int dstY, int width, int height, int srcX, int srcY) {
    // 0x100769b1c: the original's glBlitFramebufferEXT from the backing-store FBO into the frame.
    if (!mpBackingStoreExtension) return false;
    mpBackingStoreExtension->RestoreToFrame(srcX, srcY, width, height, dstX, dstY);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Container rectangles
// ---------------------------------------------------------------------------------------------
void cSC43DRender::GetVisibleContainerRect(SC4RectFloat& out, FrustumType frustum) {
    // 0x100765194: the cached container-space rectangle of the requested frustum. frustum < 2 uses the draw frustum
    // (+0x214 / +0x218), anything else the view frustum (+0x200 / +0x204). The clamping runs on the cached copy, so
    // it only happens once per invalidation.
    float* cached = nullptr;
    SC4RectFloat computed;
    float own[4];
    if (!platform::OnMainThread()) {   // port: a step's picture; the kept ones are the drawing's
        GetViewFrustumContainerRect(computed);
        own[0] = computed.x0, own[1] = computed.z0, own[2] = computed.x1, own[3] = computed.z1;
        cached = own;
    } else if (frustum < kFrustumView) {
        if (!drawContainerRectValid_) {
            GetDrawFrustumContainerRect(computed);
            drawContainerRect_[0] = computed.x0;
            drawContainerRect_[1] = computed.z0;
            drawContainerRect_[2] = computed.x1;
            drawContainerRect_[3] = computed.z1;
            drawContainerRectValid_ = true;
        }
        cached = drawContainerRect_;
    } else {
        if (!viewContainerRectValid_) {
            GetViewFrustumContainerRect(computed);
            viewContainerRect_[0] = computed.x0;
            viewContainerRect_[1] = computed.z0;
            viewContainerRect_[2] = computed.x1;
            viewContainerRect_[3] = computed.z1;
            viewContainerRectValid_ = true;
        }
        cached = viewContainerRect_;
    }
    if (cached[0] <= 0.0f && cached[0] != 0.0f) cached[0] = 0.0f;
    if (cached[1] <= 0.0f && cached[1] != 0.0f) cached[1] = 0.0f;
    const float limit = unknown190_ - 1.0f;
    if (limit < cached[2]) cached[2] = limit;
    if (limit < cached[3]) cached[3] = limit;
    out.x0 = cached[0];
    out.z0 = cached[1];
    out.x1 = cached[2];
    out.z1 = cached[3];
}

void cSC43DRender::GetViewFrustumContainerRect(SC4RectFloat& out) {
    // 0x100766b22: the frustum's viewport rectangle (0, 0) - (viewport width, height) unprojected into fixed-view
    // coordinates and shifted by the rotation's fixed-view -> container offset.
    ContainerRectOf(*DrawnView(), ContainerY(), 0.0f, 0.0f, out);
}

// ... of a view, moved by (x, y) pixels.
void cSC43DRender::ContainerRectOf(const SC4ViewUtilities& view, const float* containerY, float x, float y, SC4RectFloat& out) const {
    const std::int32_t rotation = view.Rotation();
    float origin[3] = {x, y, 0.0f};
    view.ProjectPointFromViewportCoordinatesToFixedViewCoordinates(origin);
    origin[1] = containerY[rotation] - origin[1];
    origin[0] = fixedViewToContainerX_[rotation] + origin[0];
    float farCorner[3] = {static_cast<float>(viewportWidth_) + x, static_cast<float>(viewportHeight_) + y, 0.0f};
    view.ProjectPointFromViewportCoordinatesToFixedViewCoordinates(farCorner);
    farCorner[0] = fixedViewToContainerX_[rotation] + farCorner[0];
    const float offsetY = containerY[rotation];
    out.x0 = origin[0];
    out.z0 = origin[1];
    out.x1 = farCorner[0];
    out.z1 = offsetY - farCorner[1];
    SeeScene(view, out);
}

// Port: the grid is laid out for the scene's own pitch. A preview with another one sees a row of it higher or lower by the height of what stands
// there: this widens its rectangle to all that a row may show, from the lowest ground to a tall building on the highest.
static constexpr float kTallest = 400.0f;
static std::pair<float, float> SceneRows(float scene, float own) {   // the scene's rows to one of its own, and to a metre of height
    const float ratio = std::sin(scene) / std::sin(own);
    return {ratio, std::cos(scene) - ratio * std::cos(own)};
}
void cSC43DRender::SeeScene(const SC4ViewUtilities& view, SC4RectFloat& rect) const {
    if (&view != &drawnView_ || !preview_ || preview_->from.pitch == preview_->look.pitch) return;
    const float edge = drawnContainerY_[view.Rotation()];
    const auto [ratio, rise] = SceneRows(preview_->from.pitch, preview_->look.pitch);
    const float a = rise * preview_->low, b = rise * (preview_->high + kTallest);
    rect.z0 = edge - ((edge - rect.z0) * ratio + std::max(a, b));
    rect.z1 = edge - ((edge - rect.z1) * ratio + std::min(a, b));
}

// The same for a scene's view that is to be seen at these pitches: its rectangle, to all that one of them will show. middle: the target's height.
void cSC43DRender::SeeTilted(const SC4ViewUtilities& view, float middle, std::initializer_list<float> pitches, float low, float high, SC4RectFloat& rect) const {
    const float half = 0.5f * static_cast<float>(viewportHeight_) * view.WorldPerViewportUnit();
    float up = 0.0f, down = 0.0f;
    for (const float own : pitches) {
        const auto [ratio, rise] = SceneRows(view.PitchAngle(), moderncamera::SanitizePitch(own));
        const float a = rise * (low - middle), b = rise * (high + kTallest - middle), wider = (ratio - 1.0f) * half;
        up = std::max(up, wider + std::max(a, b)), down = std::max(down, wider - std::min(a, b));
    }
    rect.z0 -= up, rect.z1 += down;
}

void cSC43DRender::GetDrawFrustumContainerRect(SC4RectFloat& out) {
    // 0x100766c30: the same for the draw frustum, starting from its viewport rectangle (+0x234 of the view
    // utilities) and ending at the rectangle's bottom-right corner.
    const std::int32_t* rect = DrawnView()->DrawFrustumViewportRect();
    float origin[3] = {static_cast<float>(rect[0]), static_cast<float>(rect[1]), 0.0f};
    float farCorner[3] = {static_cast<float>(rect[2]), static_cast<float>(rect[3]), 0.0f};
    DrawnView()->ProjectPointFromViewportCoordinatesToFixedViewCoordinates(origin);
    DrawnView()->ProjectPointFromViewportCoordinatesToFixedViewCoordinates(farCorner);
    const std::int32_t rotation = DrawnView()->Rotation();
    out.x0 = fixedViewToContainerX_[rotation] + origin[0];
    out.z0 = ContainerY()[rotation] - origin[1];
    out.x1 = fixedViewToContainerX_[DrawnView()->Rotation()] + farCorner[0];
    out.z1 = ContainerY()[DrawnView()->Rotation()] - farCorner[1];
    SeeScene(*DrawnView(), out);
}

void cSC43DRender::GetViewportRayContainerRect(int x, int y, SC4RectFloat& out) {
    // 0x1007679b4: the container rectangle the picking path scans the grid with for one viewport point. The point is
    // unprojected to the world, mapped to fixed-view / container space, widened to a 2 x 2 window and clamped into
    // [0, gridSize - 2]; only a window that would end up degenerate is pulled forward by one unit.
    float point[3] = {static_cast<float>(x), static_cast<float>(y), 0.0f};
    viewUtilities_->UnProjectPointFromViewportCoordinatesToWorldCoordinates(point);
    // The original indexes the offset tables with the rotation unclamped; the port masks it (as WorldToContainerRect).
    const int rotation = viewUtilities_->Rotation() & 3;
    viewUtilities_->ProjectPointToFixedViewCoordinates(point);
    const float containerX = fixedViewToContainerX_[rotation] + point[0];
    const float containerY = fixedViewToContainerY_[rotation] - point[1];
    out.x0 = containerX;
    out.z0 = containerY;
    out.x1 = containerX + 2.0f;
    out.z1 = containerY + 2.0f;
    const float limit = unknown190_ - 2.0f;
    float startX = containerX;
    if (containerX < 0.0f) {
        out.x0 = 0.0f;
        startX = 0.0f;
    }
    if (limit < startX) {
        out.x0 = limit;
        startX = limit;
    }
    if (containerX + 2.0f < startX + 1.0f) out.x1 = startX + 1.0f;
    float startY = containerY;
    if (containerY < 0.0f) {
        out.z0 = 0.0f;
        startY = 0.0f;
    }
    if (limit < startY) {
        out.z0 = limit;
        startY = limit;
    }
    if (containerY + 2.0f < startY + 1.0f) out.z1 = startY + 1.0f;
}

// ---------------------------------------------------------------------------------------------
// Viewport rectangles
// ---------------------------------------------------------------------------------------------
void cSC43DRender::DrawViewportRectangle(const cRZRect& rect, const float* color, bool depthMask, bool colorMask) {
    // 0x1007677da (Windows 0x007c3400): a screen-space quad at z = -32500 with a solid vertex colour (V3F_C4UB). The colour
    // is only used when colorMask is set; otherwise the vertices are kColorARGB8Black, opaque black. The shipped driver never
    // masks colour writes, so that black is drawn.
    std::uint32_t packed = kColourBlack;
    std::uint8_t red = 0x00, green = 0x00, blue = 0x00, alpha = 0xff;   // kColorARGB8Black (0xff000000) as r, g, b, a
    if (colorMask) {
        packed = PackViewportColour(color);
        red = static_cast<std::uint8_t>(packed & 0xff);
        green = static_cast<std::uint8_t>((packed >> 8) & 0xff);
        blue = static_cast<std::uint8_t>((packed >> 16) & 0xff);
        alpha = static_cast<std::uint8_t>((packed >> 24) & 0xff);
    }
    struct Vertex {
        float x, y, z;
        std::uint8_t r, g, b, a;
    };
    const Vertex vertices[4] = {
        {static_cast<float>(rect.left), static_cast<float>(rect.top), kViewportClearZ, red, green, blue, alpha},
        {static_cast<float>(rect.left), static_cast<float>(rect.bottom), kViewportClearZ, red, green, blue, alpha},
        {static_cast<float>(rect.right), static_cast<float>(rect.top), kViewportClearZ, red, green, blue, alpha},
        {static_cast<float>(rect.right), static_cast<float>(rect.bottom), kViewportClearZ, red, green, blue, alpha},
    };
    static_assert(sizeof(Vertex) == 16, "V3F_C4UB");
    drawContext_->EnableTextureStateFlag(false, 0);
    drawContext_->EnableDepthTestFlag(true);
    drawContext_->SetDepthFunc(7);
    drawContext_->EnableDepthMaskFlag(depthMask);
    drawContext_->EnableColorMaskFlag(colorMask);
    Set2DCameraView();
    drawContext_->DrawPrims(1, static_cast<int>(kVertexFormatV3fC4ub), 4, vertices);
}

void cSC43DRender::DrawTexturedViewportRectangle(const cRZRect& rect, std::uint32_t texture, float alpha, bool depthMask,
                                                 bool colorMask) {
    // 0x1007695a2: the same quad with texture coordinates (V3F_T2F); the depth is -alpha, so a smaller alpha draws
    // the rectangle nearer (the original quirk).
    struct Vertex {
        float x, y, z;
        float u, v;
    };
    const Vertex vertices[4] = {
        {static_cast<float>(rect.left), static_cast<float>(rect.top), -alpha, 0.0f, 0.0f},
        {static_cast<float>(rect.left), static_cast<float>(rect.bottom), -alpha, 0.0f, 1.0f},
        {static_cast<float>(rect.right), static_cast<float>(rect.top), -alpha, 1.0f, 0.0f},
        {static_cast<float>(rect.right), static_cast<float>(rect.bottom), -alpha, 1.0f, 1.0f},
    };
    static_assert(sizeof(Vertex) == 20, "V3F_T2F");
    drawContext_->EnableTextureStateFlag(colorMask, 0);
    drawContext_->EnableColorMaskFlag(colorMask);
    drawContext_->EnableDepthTestFlag(true);
    drawContext_->SetDepthFunc(3);
    drawContext_->EnableDepthMaskFlag(depthMask);
    drawContext_->SetTexture(static_cast<int>(texture), 0);
    Set2DCameraView();
    drawContext_->DrawPrims(1, static_cast<int>(kVertexFormatV3fT2f), 4, vertices);
}

void cSC43DRender::ClearViewportWithSolidColor(const float* color, bool a, bool b) {
    // 0x100767716: clear the frame with a one-off colour, then restore the viewport clear colour. `a` is unused by
    // the recovered body (the original only reaches it through the stale register the decompiler saw); `b` selects
    // colour + depth instead of colour only. The trailing ClearColor re-reads the viewport clear colour, which the
    // disassembly shows as a reload of +0x2a0.
    mpGDriver->ClearColor(color[0], color[1], color[2], color[3]);
    drawContext_->EnableColorMaskFlag(true);
    std::uint32_t mask = 0x4000;
    if (b) {
        drawContext_->EnableDepthMaskFlag(true);
        mpGDriver->ClearDepth(static_cast<double>(unknown2b0_));
        mask = 0x5000;
    }
    mpGDriver->Clear(mask);
    mpGDriver->ClearColor(viewportClearColor_[0], viewportClearColor_[1], viewportClearColor_[2],
                          viewportClearColor_[3]);
    (void)a;
}

void cSC43DRender::ClearViewport(bool clearDepth) {
    // 0x100766d5e: the viewport clear the frame starts with. With no usable background picture it is a plain
    // driver clear (colour + depth only when the visible ground area is inside the city, depth otherwise); with one
    // it tiles the picture over the screen, or — when the picture is "visible" — lays it on the ground plane in
    // block-sized decals and fills the two screen strips the ground plane does not cover.
    IRender3DSettings& settings = RendererSettings();
    float ground[8] = {};
    float boxMin[2] = {};
    float boxMax[2] = {};
    if (!backgroundPictureEnabled_ || backgroundTexture_ == 0 || !DrawnView()->IsReady()) {
        DrawnView()->GetDrawFrustumGroundPlanePositions(ground, ground + 2, ground + 4, ground + 6);
        SC4GeometryUtilities::GetBoundingBoxOfVertices2D(reinterpret_cast<const float(*)[2]>(ground), 4, boxMin,
                                                        boxMax);
        const bool covers = boxMin[0] < 0.0f || clearDepth || citySizeX_ < boxMax[0] || boxMin[1] < 0.0f ||
                            citySizeZ_ < boxMax[1];
        if (!DrawnView()->DrawFrustumReduced()) {
            if (!covers || transparentBackground_) {
                drawContext_->EnableDepthMaskFlag(true);
                mpGDriver->Clear(0x1000);   // depth
            } else {
                drawContext_->EnableColorMaskFlag(true);
                drawContext_->EnableDepthMaskFlag(true);
                mpGDriver->Clear(0x5000);   // colour + depth
            }
        } else {
            DrawViewportRectangle(AsRect(DrawnView()->DrawFrustumViewportRect()), viewportClearColor_, true,
                                  covers);
        }
        return;
    }

    const bool lightingWasOn = drawContext_->GetLighting();
    if (settings.ClearViewportPreservesLighting()) drawContext_->SetLighting(false);
    drawContext_->SetDepthOffset(0);
    if (!backgroundPictureVisible_) {
        if (!DrawnView()->DrawFrustumReduced()) {
            // The whole screen, tiled with the background texture: countX x countY repeats.
            const int textureWidth = backgroundTextureWidth_;
            const int textureHeight = backgroundTextureHeight_;
            int countX = viewportWidth_ / textureWidth;
            if (textureWidth * countX < viewportWidth_) ++countX;
            int countY = viewportHeight_ / textureHeight;
            if (textureHeight * countY < viewportHeight_) ++countY;
            const float width = static_cast<float>(textureWidth * countX);
            const float height = static_cast<float>(textureHeight * countY);
            struct Vertex {
                float x, y, z;
                float u, v;
            };
            const Vertex vertices[4] = {
                {0.0f, 0.0f, kViewportClearZ, 0.0f, 0.0f},
                {0.0f, height, kViewportClearZ, 0.0f, static_cast<float>(countY)},
                {width, 0.0f, kViewportClearZ, static_cast<float>(countX), 0.0f},
                {width, height, kViewportClearZ, static_cast<float>(countX), static_cast<float>(countY)},
            };
            drawContext_->EnableColorMaskFlag(true);
            drawContext_->EnableDepthMaskFlag(true);
            drawContext_->EnableDepthTestFlag(true);
            drawContext_->SetDepthFunc(7);
            drawContext_->EnableTextureStateFlag(true, 0);
            drawContext_->EnableBlendStateFlag(false);
            drawContext_->EnableAlphaTestFlag(false);
            drawContext_->SetTexEnvMode(1, 0);
            drawContext_->SetTexture(static_cast<int>(backgroundTexture_), 0);
            drawContext_->SetTexFiltering(1, 1, 0);
            drawContext_->SetTexWrapModes(3, 3, 0);
            Set2DCameraView();
            mpGDriver->InterleavedArrays(kVertexFormatV3fT2f, 0x14, vertices);
            drawContext_->DrawPrims(1, 0, 4);
        }
        if (settings.ClearViewportPreservesLighting()) drawContext_->SetLighting(lightingWasOn);
        return;
    }

    // The picture is visible: draw it on the ground plane.
    const int zoom = drawContext_->Zoom();
    const int block = kTextureSizeTable[zoom < 0 ? 0 : (zoom > 6 ? 6 : zoom)];
    drawContext_->EnableAlphaTestFlag(false);
    if (!DrawnView()->DrawFrustumReduced()) {
        drawContext_->EnableDepthMaskFlag(true);
        mpGDriver->Clear(0x1000);
        drawContext_->EnableColorMaskFlag(true);
        drawContext_->EnableDepthTestFlag(false);
    } else {
        DrawViewportRectangle(AsRect(DrawnView()->DrawFrustumViewportRect()), viewportClearColor_, true, false);
        drawContext_->EnableColorMaskFlag(true);
        drawContext_->EnableDepthTestFlag(true);
        drawContext_->SetDepthFunc(3);
    }
    Set3DCameraView();   // i386 0x005086ba vslot 0x60: the blocks are ground-plane (world) positions
    DrawnView()->GetDrawFrustumGroundPlanePositions(ground, ground + 2, ground + 4, ground + 6);
    SC4GeometryUtilities::GetBoundingBoxOfVertices2D(reinterpret_cast<const float(*)[2]>(ground), 4, boxMin, boxMax);
    if (!(boxMin[0] < 0.0f || clearDepth || citySizeX_ < boxMax[0]) &&
        !(boxMin[1] < 0.0f || citySizeZ_ < boxMax[1])) {
        if (settings.ClearViewportPreservesLighting()) drawContext_->SetLighting(lightingWasOn);
        return;
    }
    drawContext_->EnableDepthMaskFlag(false);
    drawContext_->EnableTextureStateFlag(true, 0);
    drawContext_->EnableBlendStateFlag(false);
    drawContext_->SetTexEnvMode(1, 0);
    drawContext_->SetTexture(static_cast<int>(backgroundTexture_), 0);
    drawContext_->SetTexFiltering(1, 1, 0);
    drawContext_->SetTexWrapModes(3, 3, 0);
    struct Vertex {
        float x, y, z;
        float u, v;
    };
    Vertex vertices[4] = {
        {0.0f, 0.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    };
    mpGDriver->InterleavedArrays(kVertexFormatV3fT2f, 0x14, vertices);
    // ground-plane points (x, y, z): the x and z of each are rounded to the block grid (i386 0x005088b9..0x0050891b)
    float blockMin[3] = {};
    float blockMax[3] = {};
    DrawnView()->GetGroundPlaneVisibleAreaRectangle(nullptr, nullptr, blockMin, blockMax);
    blockMin[0] = SC4ViewUtilities::RoundDownToNearestBlockBoundary(blockMin[0], block);
    blockMin[2] = SC4ViewUtilities::RoundDownToNearestBlockBoundary(blockMin[2], block);
    blockMax[0] = SC4ViewUtilities::RoundUpToNearestBlockBoundary(blockMax[0], block);
    blockMax[2] = SC4ViewUtilities::RoundUpToNearestBlockBoundary(blockMax[2], block);
    const int beginX = static_cast<int>(blockMin[0]);
    const int endX = static_cast<int>(blockMax[0]);
    const int beginZ = static_cast<int>(blockMin[2]);
    const int endZ = static_cast<int>(blockMax[2]);
    for (int x = beginX; x < endX; x += block) {
        for (int z = beginZ; z < endZ; z += block) {
            // Only the border blocks are repainted unless the caller forced a depth clear; the interior is already
            // in the backing store (0x1007674d4: the toggled clearDepth flag of the original).
            const bool interior = x > -5 && z >= -4 && static_cast<float>(x) < citySizeX_ - 4.0f &&
                                  static_cast<float>(z) < citySizeZ_ - 4.0f;
            if (!clearDepth && interior) continue;
            vertices[0] = {static_cast<float>(x), 0.0f, static_cast<float>(z), 0.0f, 0.0f};
            vertices[1] = {static_cast<float>(x), 0.0f, static_cast<float>(z + block), 0.0f, 1.0f};
            vertices[2] = {static_cast<float>(x + block), 0.0f, static_cast<float>(z), 1.0f, 0.0f};
            vertices[3] = {static_cast<float>(x + block), 0.0f, static_cast<float>(z + block), 1.0f, 1.0f};
            drawContext_->DrawPrims(1, 0, 4);
        }
    }
    // The two screen strips above / below the ground plane: the original casts the near edge's ray twice, the second
    // time from corner 7 with the first ray's direction (0x100767592).
    const FrustumBounds& frustum = DrawnView()->ViewFrustum();
    float direction[3] = {frustum.corner[2][0] - frustum.corner[3][0], frustum.corner[2][1] - frustum.corner[3][1],
                          frustum.corner[2][2] - frustum.corner[3][2]};
    float point[3] = {};
    SC4ViewUtilities::GetRayIntersectionWithGroundPlane(frustum.corner[3], direction, point);
    DrawnView()->ProjectPointToViewportCoordinates2D(point);
    if (point[1] < static_cast<float>(viewportHeight_)) {
        DrawViewportRectangle(cRZRect{0, static_cast<int>(point[1]), viewportWidth_, viewportHeight_},
                              viewportClearColor_, false, true);
    }
    SC4ViewUtilities::GetRayIntersectionWithGroundPlane(frustum.corner[7], direction, point);
    DrawnView()->ProjectPointToViewportCoordinates2D(point);
    if (point[1] > 0.0f) {
        DrawViewportRectangle(cRZRect{0, 0, viewportWidth_, static_cast<int>(point[1])}, viewportClearColor_, false,
                              true);
    }
    if (settings.ClearViewportPreservesLighting()) drawContext_->SetLighting(lightingWasOn);
}

// ---------------------------------------------------------------------------------------------
// The two quad-grid view passes
// ---------------------------------------------------------------------------------------------
void cSC43DRender::DrawStaticView() {
    // 0x100764c54: collect every element in the visible container rectangle whose 0x8 flag is set, sorted
    // front-to-back, then draw them. Models that return 2 ask for another pass; the pass counter (+0x4 of the draw
    // context) drives the model's trench / piece choice, and the survivors bounce between the two lists.
    drawContext_->SetViewPass(1);
    SC4RectFloat visible;
    GetVisibleContainerRect(visible, static_cast<FrustumType>(1) /* the original passes 1: < 2 selects the draw frustum */);
    float projection[4] = {};
    ComputeViewportZProjection(projection, *DrawnView());
    int x0 = 0, z0 = 0, x1 = -1, z1 = -1;
    if (quadGrid_) quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
    if (statics_ && quadGrid_) return DrawStaticThings(x0, z0, x1, z1, projection);   // port
    CollectStaticView(x0, z0, x1, z1, projection);
    DrawInPasses(*drawContext_, modelSortFront_, modelSortBack_,
                 [this](const cSC4ModelSortElement& entry) { return entry.model && entry.model->Draw(drawContext_, false) == 2; });
}

void cSC43DRender::CollectStaticView(int x0, int z0, int x1, int z1, const float* projection) {
    modelSortFront_.clear();
    modelSortBack_.clear();
    if (quadGrid_) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                SC4QuadGridQuadrant& quadrant = quadGrid_->Quadrant(x, z);
                for (SC4GridElement* base : quadrant.elements) {
                    auto* element = static_cast<SC43DGridElement*>(base);
                    if ((element->flags & 0x8) == 0) continue;
                    // The cell-overlap test the original runs against the element's minimum cell and the query's
                    // minimum cell (0x100764dd5): an element is drawn at its own leading edge or at the query's.
                    const bool overlaps =
                        ((x - 1 - element->x0) | (x - x0 - 1)) < 0 && ((z - 1 - element->z0) | (z - z0 - 1)) < 0;
                    if (!overlaps) continue;
                    modelSortFront_.push_back(cSC4ModelSortElement{element->model, ModelSortKey(*element, projection, true)});
                }
            }
        }
        if (!modelSortFront_.empty())
            SortModelList(modelSortFront_.data(), static_cast<int>(modelSortFront_.size()), true);
    }
}

// ---- the static view's scene (port, built-in mod "simthread": sc4/StaticScene.h) ----
void cSC43DRender::ForgetThing(std::uint32_t thing) {
    if (statics_) statics_->Gone(thing);
}

void cSC43DRender::SceneModelChanged(s3d::cIS3DModelInstance* model) {
    if (statics_) platform::AssertCityOwner("cSC43DRender::SceneModelChanged");
    if (const auto* element = statics_ ? static_cast<SC43DGridElement*>(model->GetCustomData()) : nullptr) statics_->Changed(*element);
}

// ---- the static view that stays on the card (port, built-in mod "modernbase": render/scene/CityBase.h) ----
struct cSC43DRender::BaseView {
    explicit BaseView(gd::ICityCards& cards) : blocks(cards) {}
    scene::CityBase blocks;
    // What they were written down with: the camera of the first picture since all of them were stale,
    s3d::cS3DCamera camera;
    int zoom = -1, rotation = -1;
    bool hills = false;           // ... whether the hills shade the models (a setting),
    scene::ViewProjection view;   // ... its view, as the patterns of materials ask for it,
    float projection[4] = {};     // ... and its depth
    bool missed = false;          // a thing without a record was told
    bool off = false;             // the card has no room, or it would take too much: as ever, until there is another
};

void cSC43DRender::SyncStatics() {
    SC4DrawContext* const recorder = statics_->tells ? &Recorder(*drawContext_, *camera_) : StaticRecorder();
    if (!quadGrid_ || !statics_->Extract(*quadGrid_, drawContext_->LightingManager(), sceneCheck, recorder) || !AcquireStatics()) return;
    // Only here is decided when the replaced ones go. At once is right where the main thread has the city and draws its whole picture itself: no other picture has them.
    statics_->FreeReplaced();
}

// A thing that waits to be drawn alone and is gone: its place is drawn without it. False: there was no new packet.
bool cSC43DRender::AcquireStatics() {
    const bool taken = statics_->drawing.Acquire();
    for (const std::uint32_t thing : std::exchange(statics_->drawing.gone, {}))
        for (DirtyRectangleQueueItem& item : dirtyRectangles_)
            if (item.thing == thing + 1) item.thing = 0, item.kind = kViewUpdateDirtyRectPartial;
    return taken;
}

// Stands in for the renderer's context while calls are written down that are kept; null: they cannot be now.
SC4DrawContext* cSC43DRender::StaticRecorder() {
    if (!camera_ || !drawContext_->SceneLight() || drawContext_->ShowsBoundingBoxes()) return nullptr;
    return &Recorder(*drawContext_, *camera_);
}

// DrawStaticView from the drawing's own lists and boxes, still with the city lock held.
void cSC43DRender::DrawStaticThings(int x0, int z0, int x1, int z1, const float* projection) {
    if (!drawsFree_) SyncStatics();
    else if (x0 <= x1 && z0 <= z1 && !statics_->drawing.link.Current().body.reach.Holds(x0, z0, x1, z1)) {
        ++statics_->unsent;
        platform::ThreadCheckFail("a picture looks at the static view further than it was sent");
    }
    if (DrawBase(x0, z0, x1, z1)) return;
    // SC4_STABLEORDER: a picture that is compared with the base's takes the depths by the same camera, and of two that are equal the same first.
    const bool compared = scene::contentNumbers && base_ && base_->zoom == drawContext_->Zoom() && base_->rotation == drawContext_->ViewRotation();
    if (compared) projection = base_->projection;
    std::vector<scene::StaticDrawing::Entry>& order = statics_->order;
    order.clear();
    statics_->again.clear();
    statics_->drawing.Walk(x0, z0, x1, z1, [&](std::uint32_t thing, const cS3DBoundingBox& box) {
        order.push_back({thing, scene::DepthKey(box, projection, StaticSortValue(thing))});
    });
    if (compared) std::ranges::sort(order, [](const auto& a, const auto& b) { return a.key != b.key ? a.key > b.key : a.thing < b.thing; });
    else scene::SortByKey(order.data(), static_cast<int>(order.size()), true);
    if (sceneCheck) {
        CollectStaticView(x0, z0, x1, z1, projection);
        const bool same = std::equal(order.begin(), order.end(), modelSortFront_.begin(), modelSortFront_.end(),
                                     [this](const auto& a, const cSC4ModelSortElement& b) { return statics_->Model(a.thing) == b.model && a.key == b.key; });
        ++statics_->redrawsChecked;
        if (!same && ++statics_->differences <= 20)
            std::fprintf(stderr, "scenecheck: static view: %zu things, the original walk has %zu, or another order\n", order.size(), modelSortFront_.size());
        modelSortFront_.clear();
    }
    DrawInPasses(*drawContext_, order, statics_->again, [this](const scene::StaticDrawing::Entry& entry) { return DrawStaticThing(entry.thing); });
}

// A texture's number, which most classes change in their draw: the city is asked for a thing without a record.
std::uint32_t cSC43DRender::StaticSortValue(std::uint32_t thing) const {
    if (const scene::StaticModel* model = statics_->drawing.Model(thing)) return model->sortValue;
    if (const scene::GroundCell* cell = statics_->drawing.Cell(thing)) return cell->sortValue;
    if (const scene::StaticCalls* calls = statics_->drawing.Calls(thing)) return calls->sortValue;
    std::uint32_t sortValue = 0;
    if (!drawsFree_) statics_->Model(thing)->GetSortValue(sortValue);
    return sortValue;
}

// A thing that has a record is drawn from it, the others draw themselves. True: it wants another render pass.
bool cSC43DRender::DrawStaticThing(std::uint32_t thing) {
    if (const scene::GroundCell* record = statics_->drawing.Cell(thing)) {
        if (sceneCheck) CheckStaticCell(thing, *record);
        ++statics_->drawn;
        return statics_->drawing.DrawCell(thing, [&](scene::GroundCell& cell) {
            const bool again = moverModels_->DrawCell(*drawContext_, cell) == 2;
            if (std::exchange(cell.late, false)) statics_->late.push_back(statics_->drawing.Box(thing));
            return again;
        });
    }
    const scene::StaticModel* model = statics_->drawing.Model(thing);
    const scene::GroundDrawing* light = drawContext_->SceneLight();
    if (const scene::StaticCalls* calls = statics_->drawing.Calls(thing); calls && light && !drawContext_->ShowsBoundingBoxes()) {
        const auto pass = static_cast<std::size_t>(drawContext_->RenderPass());
        if (sceneCheck && pass == 0) NoteStaticCheck(thing, statics_->SameCalls(thing, *StaticRecorder()));
        ++statics_->drawn;
        if (!gd::cardTape) drawContext_->SetViewProjection(DrawnView()->Projection());   // else DrawBase's
        calls->calls.Play(*drawContext_, calls->passes[pass]);
        return pass + 1 < calls->passes.size();
    }
    if (NeedsCity(thing)) {
        if (drawsFree_) {   // no way back to the city: it is left out
            ++statics_->missing;
            platform::ThreadCheckFail("a thing of the static view without a record");
            return false;
        }
        ++statics_->live;
        statics_->DrewItself(thing);
        return statics_->Model(thing)->Draw(drawContext_, false) == 2;
    }
    if (sceneCheck) {
        bool same = statics_->SameModel(thing, drawContext_->LightingManager());
        if (cS3DVector3 live; same && model->light.from == scene::TakenLight::From::Scene && drawContext_->LightingManager()->GetModelLight(statics_->Model(thing), live)) {
            const cS3DVector3 own = light->ModelLight(model->light.box, model->light.shadow);
            same = std::memcmp(&live, &own, sizeof live) == 0;
        }
        NoteStaticCheck(thing, same);
    }
    ++statics_->drawn;
    const scene::MoverResource& records = *model->shape->records;
    const scene::ModelView view = drawContext_->ModelDrawView();
    scene::PreparedModel prepared;
    scene::PrepareModel(view, model->transform, view.cullSmall ? scene::LargestExtent(model->light.box) : 0.0f, prepared);
    drawContext_->SubmitModel(prepared, model->transform, nullptr, records.meshes.data(), records.materials.data(), static_cast<int>(records.meshes.size()),
                              model->attributes, false, &model->light, records.textures.data());
    return false;
}

bool cSC43DRender::NeedsCity(std::uint32_t thing) {
    if (statics_->drawing.Cell(thing)) return false;
    if (drawContext_->ShowsBoundingBoxes()) return true;
    const scene::StaticModel* model = statics_->drawing.Model(thing);
    const bool lit = model ? model->light.from == scene::TakenLight::From::Scene : statics_->drawing.Calls(thing) != nullptr;   // else none is needed, or nothing is kept
    return lit ? !drawContext_->SceneLight() : !model;
}

bool cSC43DRender::DrawsFromCopies() const {
    return movers_ && camera_ && quadGrid_ && freeDraw_ && !DrawsRegionPicture() && platform::CityRunsAlone() && KeepsPictures();
}
bool cSC43DRender::KeepsPictures() const { return !sceneCheck && RendererSettings().DrawDynamicViewEnabled(); }

// places: at least those that the picture redraws. Nothing happens where a redraw needs the city after all: then all of them are made with it,
// as ever.
void cSC43DRender::TakeCopies(std::optional<platform::CityFreePart>& part, const std::vector<cRZRect>& places, bool settlesShake) {
    // The first brings the drawing's light up to date as well. What is left: no whole copy of the terrain, or no lighting, for a picture.
    const int hold = !Render3DHost()->ReadyTerrainForPicture(*this) ? cStaticScene::kTerrain
                     : !drawContext_->SceneLight() ? cStaticScene::kLight : cStaticScene::kHolds;
    if (hold != cStaticScene::kHolds) {
        if (!places.empty()) ++statics_->held[hold];
        return;
    }
    if (!places.empty()) ++statics_->free;
    MirrorView();   // this picture's: the city's goes on to the shake of the next one
    if (cameraView_ == 2) drawContext_->AdoptCamera(&pictureCamera_);
    for (DirtyRectangleQueueItem& item : dirtyRectangles_) {   // also those that are not due: a picture without the city may draw them
        if (!item.model) continue;
        item.thing = StaticNumber(item.model);
        if (item.thing == 0) item.kind = kViewUpdateDirtyRectPartial;   // it left the static view: the place is redrawn without it
        std::exchange(item.model, nullptr)->Release();
    }
    SyncStatics();   // also where this picture draws none of the static view: the next ones scroll on without the city
    if (!places.empty()) LoadCells(places);
    CopyMovingView(nullptr);
    stepsStatics_ = true;
    if (settlesShake) SettleShake();
    drawContext_->KeepLight(true);
    drawsFree_ = true;
    inDraw_ = false;   // the simulation thread's model changes are those between two pictures
    part.emplace();
}

std::uint32_t cSC43DRender::StaticNumber(s3d::cIS3DModelInstance* model) {
    auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
    return element && (element->flags & 0x8) != 0 ? statics_->Number(*element) : 0;
}

// With the city: a record needs nothing but a ground texture's image at this zoom, which its draw loads: so one is made here, on a
// copy, for a tape that nobody plays.
void cSC43DRender::LoadCells(const std::vector<cRZRect>& places) {
    drawContext_->SetViewProjection(viewUtilities_->Projection());
    scene::DrawTape<SC4DrawContext> unplayed;
    Recorder(*drawContext_, *camera_).RecordOn(&unplayed, false);
    recordContext_->SetCamera(&recordCamera_);
    recordContext_->SetLighting(lightingEnabled_);
    for (const cRZRect& rect : places) {
        DrawnView()->BuildDrawFrustumDataFromViewportRect(&rect.left, &rect.right);
        drawContainerRectValid_ = false;
        SC4RectFloat visible;
        GetVisibleContainerRect(visible, static_cast<FrustumType>(1));
        int x0 = 0, z0 = 0, x1 = -1, z1 = -1;
        quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
        statics_->drawing.Walk(x0, z0, x1, z1, [this](std::uint32_t thing, const cS3DBoundingBox&) {
            const scene::GroundCell* cell = statics_->drawing.Cell(thing);
            if (!cell || cell->zoom == static_cast<std::uint8_t>(drawContext_->Zoom())) return;
            scene::GroundCell copy = *cell;
            moverModels_->DrawCell(*recordContext_, copy);
        });
    }
    recordContext_->RecordOn(nullptr);
    DrawnView()->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
    drawContainerRectValid_ = false;
}

void cSC43DRender::NoteStaticCheck(std::uint32_t thing, bool same) {
    ++statics_->drawsChecked;
    if (same || ++statics_->drawDifferences > 20) return;
    const s3d::cIS3DModelInstance& model = *statics_->Model(thing);
    std::fprintf(stderr, "scenecheck: static view: thing %u of type %s draws something else than its record\n", thing, typeid(model).name());
}

// The calls of the ground texture's own draw against those from its record, both only written down.
void cSC43DRender::CheckStaticCell(std::uint32_t thing, scene::GroundCell cell) {
    std::uint64_t sums[2] = {};
    int results[2] = {};
    scene::DrawTape<SC4DrawContext> tape;
    for (int i = 0; i < 2; ++i) {
        tape.Clear();
        tape.summing = true;
        *recordContext_ = *drawContext_;
        recordContext_->RecordOn(&tape);
        results[i] = i == 0 ? statics_->Model(thing)->Draw(recordContext_.get(), false) : moverModels_->DrawCell(*recordContext_, cell);
        recordContext_->RecordOn(nullptr);
        sums[i] = tape.sum;
    }
    NoteStaticCheck(thing, sums[0] == sums[1] && results[0] == results[1]);
}

// ---- the static view that stays on the card (BaseView) ----
scene::CityBase* cSC43DRender::Base() { return base_ ? &base_->blocks : nullptr; }

void cSC43DRender::EnableBase(IMoverModels& models) {
    if (!initialized_ || base_) return;
    gd::ICityCards* cards = nullptr;
    if (sceneCheck || !mpGDriver || !mpGDriver->Punt(gd::kCityCardsExtension, &cards)) return void(std::printf("modernbase: off (needs OpenGL on a graphics card)\n"));
    std::printf("modernbase: on\n");
    base_ = std::make_unique<BaseView>(*cards);
    if (!statics_) {
        statics_ = std::make_unique<cStaticScene>(models);
        statics_->tells = &base_->blocks;
        recordContext_ = std::make_unique<SC4DrawContext>();
        if (cIGZMessageServer2* server = host_ ? host_->MessageServer() : nullptr) server->AddNotification(this, kCityShutdownMessage);
    }
    statics_->drawing.listener = &base_->blocks;
}

// At any daylight: what the corners have in them is without it. Only where one of its colours is as good as none (a tint) nothing could be told from them.
bool cSC43DRender::BaseDraws() const { return !preview_ && BaseTakes(drawContext_->Zoom()); }
bool cSC43DRender::BaseTakes(int zoom) const {
    if (!base_) return false;
    constexpr float kLeast = 1.0f / 64.0f;
    const cS3DVector3 day = drawContext_->Daylight();
    return !base_->off && !baseRests && zoom <= 1 && lightingEnabled_ && std::min({day.x, day.y, day.z}) >= kLeast && mbBackingStoreEnabled && !DrawsRegionPicture() &&
           !drawContext_->ShowsBoundingBoxes();
}

// DrawStaticThings from the card, within the clip there is. False: it is drawn as ever.
bool cSC43DRender::DrawBase(int x0, int z0, int x1, int z1) {
    gd::ICityCards* cards = nullptr;
    if (!BaseDraws() || !mpGDriver->Punt(gd::kCityCardsExtension, &cards)) return false;
    if (!base_->blocks.Has(*cards)) {   // another driver, or another context of it
        const bool tells = statics_->tells != nullptr;
        statics_->drawing.listener = nullptr;
        base_ = std::make_unique<BaseView>(*cards);
        statics_->drawing.listener = &base_->blocks;
        if (tells) statics_->tells = &base_->blocks;
    }
    BaseView& base = *base_;
    s3d::cS3DCamera now = *drawContext_->Camera();
    now.ClearSubview();
    gd::CardMove moved;
    const int zoom = drawContext_->Zoom(), rotation = drawContext_->ViewRotation();
    const scene::GroundDrawing* const light = drawContext_->SceneLight();
    const bool hills = light ? light->HillShadows() : lightingManager_ && lightingManager_->HillShadows();
    if (zoom != base.zoom || rotation != base.rotation || hills != base.hills || !scene::MoveOf(base.camera, now, moved)) {
        if (now.ViewportWidth() != base.camera.ViewportWidth() || now.ViewportHeight() != base.camera.ViewportHeight()) EndBase("another window");
        base.blocks.AllStale();
        base.camera = now;
        base.zoom = zoom, base.rotation = rotation, base.hills = hills;
        base.view = DrawnView()->Projection();
        ComputeViewportZProjection(base.projection, *DrawnView());
        moved = {};
    }
    const bool perf = platform::PerfLogOn();
    static const bool proof = std::getenv("SC4_G2PROOF") != nullptr;
    const double begin = proof ? platform::PerfNowMs() : 0.0;
    Render3DHost()->GroundChanges(base.blocks);
    const int pass = drawContext_->RenderPass(), reason = drawContext_->ViewUpdateReason();
    s3d::cS3DCamera* const own = drawContext_->Camera();
    const unsigned missing = statics_->missing;
    bool writes = false;
    const auto record = [&](std::uint32_t thing, int renderPass) {
        if (!std::exchange(writes, true)) {
            drawContext_->SetDefaultRenderStateUnilaterally();
            drawContext_->SetCamera(&base.camera);
            drawContext_->SetViewProjection(base.view);
            drawContext_->SetViewUpdateReason(kViewUpdateDirtyRectModel);   // ground textures out of view are drawn too
            TurnOnLighting(true);
            const cS3DVector3 day = drawContext_->Daylight();
            base.blocks.SetDay({day.x, day.y, day.z});
        }
        drawContext_->SetRenderPass(renderPass);
        const std::size_t late = statics_->late.size();
        const bool again = DrawStaticThing(thing);
        return (again ? scene::CityBase::kAgain : 0u) | (statics_->late.size() != late ? scene::CityBase::kLate : 0u);
    };
    const bool room = base.blocks.Update(statics_->drawing, x0, z0, x1, z1, base.projection, record, [this](std::uint32_t thing) { return StaticSortValue(thing); }, perf && proof ? platform::PerfNowMs : nullptr);
    if (writes) {
        drawContext_->SetCamera(own);
        drawContext_->SetViewUpdateReason(reason);
        drawContext_->SetDefaultRenderStateUnilaterally();
        TurnOnLighting(true);
    }
    if (statics_->missing != missing && !std::exchange(base.missed, true)) std::printf("modernbase: a thing without a record is left out\n");
    if (!room) {
        EndBase(base.blocks.Over() ? "more than its limit of memory on the card" : "no memory on the card");
        base.off = true;   // this city is drawn as ever from here on
        drawContext_->SetViewProjection(DrawnView()->Projection());   // not that of what was written down
        drawContext_->SetRenderPass(pass);
        return false;
    }
    if (drewWhole_ && !base.blocks.AllWritten()) drewWhole_ = false;   // what the next new view takes is not seen by this one
    const cS3DVector3 day = drawContext_->Daylight();
    const double updated = proof ? platform::PerfNowMs() : 0.0;
    if (x0 <= x1 && z0 <= z1)
        base.blocks.Draw(moved, {day.x, day.y, day.z}, [this](std::uint32_t thing, int renderPass) {
            drawContext_->SetRenderPass(renderPass);
            DrawStaticThing(thing);
        });
    drawContext_->SetRenderPass(pass);
    ++baseWork.draws, baseWork.written += base.blocks.written;
    if (proof) baseWork.updateMs += updated - begin, baseWork.drawMs += platform::PerfNowMs() - updated;
    return true;
}

void cSC43DRender::EndBase(const char* by) {
    if (!base_) return;
    if (const scene::CityBase::Counts held = base_->blocks.Count(); held.blocks != 0)
        std::printf("modernbase: %zu blocks, %zu things (%zu draws as ever), %zu corners, %zu indices, %zu runs; on the card %.1f MB corners, %.1f MB indices, %.1f MB pictures; %.1f MB in the process; given back: %s\n",
                    held.blocks, held.things, held.olds, held.corners, held.indices, held.runs, static_cast<double>(held.card.corners) / 1048576.0, static_cast<double>(held.card.indices) / 1048576.0,
                    static_cast<double>(held.card.pictures) / 1048576.0, static_cast<double>(held.processBytes) / 1048576.0, by);
    base_->blocks.Forget();
    base_->zoom = -1;
    gd::ICityCards* cards = nullptr;   // the city may end on the simulation's thread: then the card's part goes with the view, or is used by the next city
    if (platform::OnMainThread() && mpGDriver && mpGDriver->Punt(gd::kCityCardsExtension, &cards) && base_->blocks.Has(*cards)) cards->Drop();
}

// ---- the dynamic view's scene (port, built-in mod "simthread": sc4/MoverScene.h) ----
void cSC43DRender::EnableMovers(IMoverModels& models) {
    if (!initialized_ || movers_) return;
    movers_ = std::make_unique<cMoverScene>(models);
    statics_ = std::make_unique<cStaticScene>(models);
    moverModels_ = &models;
    recordContext_ = std::make_unique<SC4DrawContext>();
    stepContext_ = std::make_unique<SC4DrawContext>();
    stepView_ = std::make_unique<StepView>();
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer() : nullptr) server->AddNotification(this, kCityShutdownMessage);
}

// The city goes (every way it can: a close, another city loaded, an obliteration), before its components do: nothing of it is
// drawn again and no reference stays. The models that are still there join again.
void cSC43DRender::EndMoverEpoch() {
    const SC4DrawContext::LightCount light = SC4DrawContext::lightCount;
    if (sceneCheck)
        std::fprintf(stderr, "scenecheck: model light: %u worked out ahead, %u by the manager, %u differences\n", light.ahead, light.asked, light.differences);
    if (sceneCheck) std::fprintf(stderr, "scenecheck: kept draws: %u written down, %u differences\n", movers_->keptWritten, movers_->keptDifferences);
    if (sceneCheck)
        std::fprintf(stderr, "scenecheck: static records: %u draws from them, %u live, %u checked, %u differences; sent %u models, %u shapes, %u ground textures\n",
                     std::exchange(statics_->drawn, 0), std::exchange(statics_->live, 0), std::exchange(statics_->drawsChecked, 0), std::exchange(statics_->drawDifferences, 0),
                     statics_->sent.models, statics_->sent.shapes, statics_->sent.cells);
    if (sceneCheck)
        std::fprintf(stderr, "scenecheck: static view: %u redraws, %u differences; sent %llu bytes, %u pages, %u lists\n", std::exchange(statics_->redrawsChecked, 0),
                     std::exchange(statics_->differences, 0), static_cast<unsigned long long>(statics_->sent.bytes), statics_->sent.pages, statics_->sent.quadrants);
    SC4DrawContext::lightCount = {};
    SetSceneLight(nullptr);
    taken_ = made_.load();   // what waits is of the city that goes
    EndBase("the city's end");
    DropRedraws();
    statics_->BeginEpoch();
    movers_->BeginEpoch();
    statics_->late.clear();
    drawnControl_.reset();
    held_ = false;
    glide_.reset();
    along_ = false;
    preview_.reset();
    hurries_ = storeStale_ = storeLit_ = false;
    keepsPicture_ = pictured_ = false;
    DropParts("the city's end");
    if (second_ && platform::OnMainThread()) mpBackingStoreExtension->DropSecond(), second_ = false;
    FreeFar();
    std::ranges::fill(wholeMs, 0.0);   // another city, other costs
    mail_.Do([](CameraMail& mail, bool) {
        mail.askedAt = mail.takenAt = 0.0;
        mail.move.reset();
        mail.view.reset();
        mail.camera.clear();
        mail.onOff.reset();
        mail.turns = 0;
    });
    movesSeen_ = moves_;
    jump_ = 0;
    scrolled_.Take();
    scrolledTo_.reset();
    sentView_ = cityView_;
    shownView_ = sentView_;
}

void cSC43DRender::ForgetMover(std::uint32_t mover) {
    if (movers_) movers_->Remove(mover);
}

// The two view-object lists and the dynamic view between them. With the mod on (movers_) all of it is copied out first, with the
// city lock held (ExtractMovingView), and then drawn from the copy. True: the picture may be drawn again, and what Draw still does to the
// city's side is done.
bool cSC43DRender::DrawMovingView(bool settlesShake) {
    if (!movers_ || !camera_ || DrawsRegionPicture()) {
        turnView_ = false;   // no step makes a picture for the view before this one, until a whole one is asked for
        DrawViewObjects(0, 3, *drawContext_);
        DrawDynamicView();
        DrawViewObjects(1, 5, *drawContext_);
        return false;
    }
    if (std::exchange(drawsFree_, false)) {   // TakeCopies has done the city's part; the static view is finished
        keptStored_ = mbBackingStoreEnabled && backingStoreValid_;
        kept_ = keptStored_ || (!mbBackingStoreEnabled && stepsStatics_);
        keptKey_ = KeyOf(*drawContext_);
        platform::PictureTaken(kept_);
        ShowShake();
        DrawCopiedView();
        drawContext_->KeepLight(false);
        return true;
    }
    std::vector<cSC4ModelSortElement> serial[3];
    MirrorView();
    CopyMovingView(sceneCheck ? &serial : nullptr);
    kept_ = keptStored_ = turnView_ && mbBackingStoreEnabled && backingStoreValid_;
    if (turnView_ && !WantsCity())
        for (DirtyRectangleQueueItem& item : dirtyRectangles_)   // the city's models: the drawing may drop the queue without it (ShowStepView)
            if (item.model) item.kind = kViewUpdateDirtyRectPartial, std::exchange(item.model, nullptr)->Release();
    keptKey_ = KeyOf(*drawContext_);
    platform::PictureTaken(kept_);
    ShowShake();
    const bool settled = freeDraw_ && !sceneCheck && platform::CityRunsAlone();
    if (settled && settlesShake) SettleShake();
    inDraw_ = false;   // the simulation thread's model changes are those between two pictures
    {
        const platform::CityFreePart part;
        DrawCopiedView();
    }
    if (settled) return true;
    inDraw_ = true;
    if (sceneCheck) CheckMovingView(serial);
    return false;
}

// Stands in for the renderer's context while calls are written down, with a camera of its own.
SC4DrawContext& cSC43DRender::Recorder(const SC4DrawContext& view, const s3d::cS3DCamera& camera) {
    recordCamera_ = camera;
    *recordContext_ = view;
    recordContext_->AdoptCamera(&recordCamera_);
    recordContext_->SetModelViewTransformChanged();   // the view's may be the windows'
    return *recordContext_;
}

// With the mod's thread the static view is drawn and kept as it is without a shake: nothing of it is lost at the edges, and the picture's
// shake is only in how it is shown. What moves over it is drawn by the shaken camera, as ever.
bool cSC43DRender::DrawsLevel() const { return movers_ && platform::CityRunsAlone() && mbBackingStoreEnabled && !DrawsRegionPicture(); }

// A save's region pictures (sc4/RegionViewThumbnail.h) show the whole city eight times in one take of it: they
// are drawn as without the mod. A packet of one holds the shadows of the whole city, hundreds of megabytes, and there are four packets.
bool cSC43DRender::DrawsRegionPicture() const {
    constexpr std::uint32_t kRenderSnapshot = 28;
    return drawContext_->RenderBool(kRenderSnapshot);
}

void cSC43DRender::ShakeCamera(int shakeX, int shakeY) {
    if (!cameraControl_) return;
    cameraControl_->SetCameraPositionTweakAdd(static_cast<float>(-shakeX) + subpixelImageBiasX_, static_cast<float>(shakeY) + subpixelImageBiasY_);
    if (DrawsLevel() && viewUtilities_) viewUtilities_->UpdateCameraPosition(cameraControl_);   // else they follow it once a picture, before Draw
}

void cSC43DRender::ShowShake() {   // the static view is finished, and in the store
    if (DrawsLevel() && (keptShakeX_ != 0 || keptShakeY_ != 0)) RestoreShaken(keptShakeX_, keptShakeY_);
}

void cSC43DRender::CopyMovingView(std::vector<cSC4ModelSortElement> (*serial)[3]) {
    const double begin = platform::PerfNowMs();
    keptShakeX_ = shakeX_;
    keptShakeY_ = shakeY_;
    if (drawnControl_ && !CopiesWhole()) shownAt_ = drawnControl_->ViewTarget();   // a jump that is the next thing to come goes from here (StaysInReach)
    if (DrawsLevel()) ShakeCamera(shakeX_, shakeY_);
    const unsigned lit = SC4DrawContext::lightCount.ahead, written = movers_->keptWritten;
    turnView_ = freeDraw_ && platform::CityRunsAlone();   // it may be drawn again, and the steps go on from its view
    if (turnView_) KeepTurnView();
    SC4DrawContext* const own = std::exchange(drawContext_, recordContext_.get());   // for objects that ask the renderer for it
    ExtractMovingView(*own, *camera_, turnView_, serial);
    drawContext_ = own;
    movingStats.lit = SC4DrawContext::lightCount.ahead - lit;
    movingStats.written = movers_->keptWritten - written;
    movingStats.extractMs = platform::PerfNowMs() - begin;
    movingStats.models = movingStats.recorded = movingStats.kept = 0;
}

void cSC43DRender::KeepTurnView() {
    *stepContext_ = *drawContext_;
    stepContext_->SetRenderer(nullptr);
    turnCamera_ = *camera_;
    turnAt_ = ViewAt();
    turnShakeX_ = shakeX_;
    turnShakeY_ = shakeY_;
    if (uiCamera_) turnFlatCamera_ = *uiCamera_;
    stepContext_->AdoptCamera(&turnCamera_);
}

bool cSC43DRender::AwaitStep(scene::GroundDrawing& ground) {
    platform::AssertCityOwner("cSC43DRender::AwaitStep");
    if (!movers_ || !camera_ || !cameraControl_ || !viewUtilities_ || !quadGrid_ || !drawContext_->LightingManager() || drawContext_->ShowsBoundingBoxes() ||
        DrawsRegionPicture() || !KeepsPictures())
        return false;
    SetSceneLight(&ground);
    ClearDirtyRectangleQueue();   // all is drawn; and what waits holds the city's models
    MirrorView();
    if (cameraView_ == 2) drawContext_->AdoptCamera(&pictureCamera_);
    KeepTurnView();
    turnView_ = stepsStatics_ = awaitsStep_ = true;
    kept_ = false;
    taken_ = made_.load();
    platform::PictureTaken(true);   // the textures that the waiting picture names stay
    // a view of which nothing is sent yet: the step sends all of it (PublishStatics)
    mail_.Do([taken = CameraZoomRotation{cameraControl_->GetVirtualZoom(), cameraControl_->Rotation()}, number = ++cityView_](CameraMail& mail, bool) {
        mail.takenView = taken;
        mail.cityView = number;
    });
    return true;
}

// Vertices are borrowed (SC4DrawContext::LendVertices) only for a picture that is drawn once. One that may be drawn again (turnView_,
// DrawKept) records copies, from RecordStart on: the drawing builds its shadows and decals anew when its view moves.
void cSC43DRender::DrawCopiedView() {
    const double begin = platform::PerfNowMs();
    drawContext_->SetViewPass(5);
    scene::MoverDrawing& drawing = movers_->drawing;
    // The tape plays from the ground's prepared arrays, not from copies: they are rebuilt only once a step's picture is taken
    // (TakesStep), and that one asks for them when it is drawn.
    [[maybe_unused]] const bool fresh = drawing.Acquire(begin, scene::MovingPlace::kNow);
    assert(fresh);   // published just now on this thread, and whole (cMoverScene::Publish)
    sc4::motionLog.Taken(drawing.link.Current().body, begin);
    taken_ = made_.load();
    drawing.Walk(begin);
    DrawFromPacket();
    movingStats.drawMs = platform::PerfNowMs() - begin;
    drawContext_->AdoptCamera(GetCamera());   // it drew with the packet's copies
}

// A step's packets, the ground's being taken (PlotFrame). They name each other: a picture is of one step or is not taken.
void cSC43DRender::TakeStep(double now) {
    AcquireStatics();
    const scene::MoverPicture& next = movers_->drawing.link.Next().body;
    if (next.statics == statics_->drawing.link.Current().mark && (!ground_ || next.ground == ground_->link.Current().body.serial)) {
        movers_->drawing.Acquire(now);
        sc4::motionLog.Taken(movers_->drawing.link.Current().body, now);
    } else {
        ++statics_->broken;
        platform::ThreadCheckFail("the parts of a step's picture are not of one step");
    }
}

// The kept picture's static view where the drawing's view is by now: into the store what a step changed (takes) and what the view has moved,
// as a picture with the city does it, or without a store all of it. True: the frame shows it, without a shake; else the store has it.
bool cSC43DRender::DrawKeptStatics(bool takes) {
    if (sweep_ && keptStored_ && ground_) ground_->HoldDaylight(&storeLight_);   // until DrawParts
    if (sweep_ && !ShowsOldView() && platform::PerfNowMs() - sweep_->begun > sweepLateMs) storeStale_ = true;   // more was drawn anew all the time than its parts are
    if (keptStored_ && !(stepsStatics_ && (takes || storeStale_ || statics_->drawing.redrawLight || ViewMoved()) && drawContext_->KeepDrawnLight())) return false;   // what is to be drawn waits
    drawsFree_ = true;
    cameraView_ = 0;   // whatever was drawn before
    bool drawn = !keptStored_;
    if (drawn) {
        statics_->drawing.redraws.clear();
        statics_->drawing.redrawAll = statics_->drawing.redrawLight = false;
        statics_->late.clear();
        storeAt_ = ViewAt();
        storeStale_ = false;
        statics_->stepped += takes;
        DrawStaticPart(false, false);
    } else {
        const bool stale = std::exchange(storeStale_, false);
        if (stale) storeAt_ = ViewAt();
        const bool light = std::exchange(statics_->drawing.redrawLight, false), all = statics_->drawing.redrawAll;
        if (stale || (all ? !PutOff(true) : light && !BeginParts(PartsFor::Light))) RedrawWholeView(kViewUpdateForceFullRedraw);
        drawn = TranslateView();
        if (drawn) ++statics_->moved;
        if (takes) TakeStepRedraws();
        if (const bool dirty = DirtyIsDue() && !PutOff(false); !drawn || dirty) {   // (a view that scrolls on shows what changes, too)
            const bool cleanup = !drawn && CleanupIsDue();
            if (cleanup || dirty || !backingStoreValid_) {
                drawn = true;
                ++statics_->stepped;
                DrawStaticPart(cleanup, dirty, !backingStoreValid_ && !atOnce_ && BeginParts(PartsFor::View));
            }
        }
        kept_ = backingStoreValid_;
    }
    drawsFree_ = false;
    drawContext_->KeepLight(false);
    return drawn;
}

void cSC43DRender::BuildGround() {
    platform::timingGroundBuild = platform::PerfLogOn();
    {
        const platform::GroundTimer timer{platform::timingGroundBuild ? &platform::groundFrameStats.build : nullptr};
        Render3DHost()->BuildDrawnGround();
    }
    platform::timingGroundBuild = false;
    groundLook_ = drawnControl_->Look();
}

// A picture without the city (built-in mod "simthread"): the kept static view and the last packet over it, both where the drawing's own view
// is by now. It reads nothing that the simulation thread writes. While the packet of the moving view waits that one makes no other; so all
// that is taken here is of one step, and what it reads of the ground's and the static view's drawing stands still up to the last line.
// False: there is no such picture.
bool cSC43DRender::DrawKept() {
    const bool takes = std::exchange(takesStep_, false);
    if (!kept_ || (!takes && !movers_->drawing.link.Current().body.again)) return false;
    if (!keptStored_ && !(drawnControl_ && drawContext_->KeepDrawnLight())) return false;
    const double begin = platform::PerfNowMs();
    const platform::CityFreePart part;
    BeginScene();
    ++drawCounter_;
    if (takes) {
        TakeStep(begin);
        platform::StallPoint(platform::StallAt::Draw);   // before the city may make the next one (below)
        const scene::MoverPicture& taken = movers_->drawing.link.Current().body;
        keptShakeX_ = taken.shake[0];
        keptShakeY_ = taken.shake[1];
        if (!keptStored_) ShakeDrawnView();
    }
    ShowAskedZoom(begin);
    if (along_) GoAlong(begin);
    const std::optional<cS3DVector3> further = StaysInReach();
    // The next view may be asked for already (a zoom): the store's switch and the context's zoom are that one's.
    const bool enabled = mbBackingStoreEnabled;
    const scene::ViewKey asked = KeyOf(*drawContext_);
    if (enabled != keptStored_) mbBackingStoreEnabled = keptStored_;
    if (!(asked == keptKey_)) drawContext_->SetZoomAndRotation(keptKey_.zoom, keptKey_.rotation);
    Render3DHost()->FollowDrawnView(*this);
    const bool far = DrawsFar();
    if (!far) BuildGround();   // little there: by every picture
    drewWhole_ = false;
    const bool level = DrawKeptStatics(takes);
    if (takes) {
        statics_->drawing.Finish();   // what this step's picture replaced: the next Extract frees it (cStaticScene::FreeReplaced)
        platform::PictureTaken(true);
        PictureWaits(false);   // the city may make the next one
    }
    const CameraLook look = drawnControl_->Look();
    const bool inParts = ShowsOldView(), builds = far && inParts && groundLook_ != look && partsLook_ == look;   // not with the first, which takes all of the static view
    if (builds) BuildGround();
    partsLook_ = inParts ? std::optional(look) : std::nullopt;
    const bool swept = DrawParts(begin);
    movingStats.open = true;
    ++movingStats.again;
    if (!sweep_ && !statics_->drawing.redrawAll) storeLooks_ = movers_->drawing.link.Current().body.looks;
    if (ShowsFar(drawnControl_->Look()) && !ShowsOldView() && backingStoreValid_ && !storeStale_) farShown_ = 0;   // the view itself is there
    if (farShown_) held_ = true;
    if (farShown_ && (!ShowsFar(look) || (inParts && (builds || groundLook_ != look)))) {   // before the step's picture of it nothing says what moves there
        DrawFar();
    } else if (ShowsOldView() && !farShown_) {   // that, as it was; what moves waits for the new one
        held_ = true;
        mpBackingStoreExtension->ExchangeSecond();
        RestoreUnmovedBackingStore();
        mpBackingStoreExtension->ExchangeSecond();
    } else {
        // The picture that ends the parts is long enough: the next one, which always comes, brings it up to date. Known limit: after a new light or
        // shadow in mid-parts it shows the old ones, for that one picture.
        if (far && (!inParts || groundLook_ != look)) BuildGround();
        DrawOverStore(begin, level && !swept);
    }
    pictured_ = std::exchange(keepsPicture_, false);
    if (pictured_) KeepPicture();
    if (!(asked == keptKey_)) drawContext_->SetZoomAndRotation(asked.zoom, asked.rotation);
    if (enabled != keptStored_) mbBackingStoreEnabled = enabled;
    drawContext_->AdoptCamera(&pictureCamera_);
    drawContext_->SetLighting(false);
    drawContext_->SetFog(false, nullptr, 3.4028235e38f, 3.4028235e38f);
    cameraView_ = 2;
    SetUICameraView();
    movingStats.drawMs = platform::PerfNowMs() - begin;
    if (const CameraLook look = drawnControl_->Look(); drewWhole_ && level) wholeMs[look.zoom] = movingStats.drawMs * look.magnification * look.magnification;
    if (clickedAt_ >= 0.0 && !ShowsOldView()) {
        if (platform::PerfLogOn())
            platform::PerfNote("new view: at once in %.1f ms, zoom %d turn %d, %.0f ms after the click%s", movingStats.drawMs, drawnControl_->Look().zoom, drawnControl_->Look().rotation,
                               clickedAt_ > 0.0 ? platform::PerfNowMs() - clickedAt_ : 0.0, FarNote(drawnControl_->Look().zoom).c_str());
        clickedAt_ = -1.0;
    }
    MarkPicture("moving");
    ApplyViewEffects();
    if (further) drawnControl_->SetViewTargetPosition(*further);
    return true;
}

// The last packet's moving things over the kept static view. shown: the frame has that already.
void cSC43DRender::DrawOverStore(double begin, bool shown) {
    scene::MoverPicture& picture = movers_->drawing.link.Current().body;
    movingStats.extractMs = 0;
    movingStats.models = movingStats.recorded = movingStats.kept = 0;
    const scene::PictureView made = picture;
    SC4DrawContext::SeenBy seen{made.view.transform, pictureCamera_, {}};
    if (preview_) {   // the packet's things too, over the store and with its shake
        picture.at[0] = storeAt_.x + static_cast<float>(keptStored_ ? keptShakeX_ : 0);
        picture.at[1] = storeAt_.y - static_cast<float>(keptStored_ ? keptShakeY_ : 0);
        picture.view.transform = pictureCamera_.ViewXform();
        picture.view.unitsPerWorld = drawnControl_->PixelPerWorld();
        picture.viewProjection = drawnView_.Projection();
        ComputeViewportZProjection(picture.projection, drawnView_);
        drawContext_->SetSeenBy(&seen);
    }
    ShiftToStore(picture);
    picture.tape.Play(*drawContext_, picture.again);
    if (farShown_) DrawFar();
    else if (keptStored_ && (!shown || keptShakeX_ != 0 || keptShakeY_ != 0)) RestoreShaken(keptShakeX_, keptShakeY_);
    if (SC4RectFloat visible; quadGrid_) {   // the view may have moved since the packet was made
        GetVisibleContainerRect(visible, kFrustumView);
        const cRZRect looked{picture.madeX0, picture.madeZ0, picture.madeX1, picture.madeZ1};
        quadGrid_->GetQuadrantsOfScreenRect(visible, picture.x0, picture.z0, picture.x1, picture.z1);
        if (!preview_ && (picture.x0 < looked.left || picture.z0 < looked.top || picture.x1 > looked.right || picture.z1 > looked.bottom)) ++movingStats.beyond;
    }
    movers_->drawing.Walk(begin);   // every picture moves what is on its way (render/scene/MovingPlaces.h); its frame's work before this is of uneven length
    DrawFromPacket();
    static_cast<scene::PictureView&>(picture) = made;   // it may be drawn again for the view that it was made for
    drawContext_->SetSeenBy(nullptr);
    if (preview_ && preview_->firstMs == 0.0) preview_->firstMs = platform::PerfNowMs() - begin;
}

// Else a debugging switch wants the city (WantsCity), or a whole picture is asked for (AsksWhole). A tile of the ground that is missing is no
// reason: a whole packet has every one (cGroundScene::Begin), and without it the rest is drawn. Nor is a store that is to be filled from a step's
// picture, taken and not drawn yet: that picture answers what was asked for, before the city may go on (taken_).
bool cSC43DRender::PictureKept() const {
    return !WantsCity() && kept_ && stepsStatics_ && keptKey_ == KeyOf(*drawContext_) && keptStored_ == mbBackingStoreEnabled && (!keptStored_ || backingStoreValid_ || takesStep_) && ground_;
}
bool cSC43DRender::WantsCity() const { return !KeepsPictures() || drawContext_->ShowsBoundingBoxes(); }

// The kept picture will not do any longer: its view or the store's switch changed in a take of the city that drew none, or the store is lost. The next
// step makes a whole one of the present view, as it does of a view that was asked for (TakeViewMail, ShowStepView); until then the old one goes on.
bool cSC43DRender::AsksWhole() {
    if (!movers_ || platform::OwnsCityLock() || WantsCity()) return false;
    if (!kept_ && platform::Pictures().taken == platform::PictureCounts::kNone) platform::PictureTaken(true);   // the textures of the one that comes stay
    asksWhole_ = !PictureKept();
    return !kept_;
}

// The steps' pictures bring the static view's changes: the last picture with the city left its copies, and nothing came since that ends them.
bool cSC43DRender::StepsStatics() const {
    return stepsStatics_ && turnView_ && quadGrid_ && platform::CityStepsNow() && !stepContext_->ShowsBoundingBoxes();
}

SC4DrawContext* cSC43DRender::StepContext() {
    if (!turnView_ || !movers_ || made_ != taken_) return nullptr;
    if (Shakes()) SettleShake();   // its last picture stands still again
    // A view that was asked for, and whose static view is not sent yet: all of the step's picture is of it. (A distance between two
    // zooms means nothing.)
    const bool another = sentView_ != cityView_;
    if (another) stepContext_->SetZoomAndRotation(viewUtilities_->Zoom(), viewUtilities_->Rotation());
    const cS3DVector2 at = ViewAt(), moved = another ? cS3DVector2{0.0f, 0.0f} : Pixels(turnAt_, at);
    stepMoves_ = moved.x != 0.0f || moved.y != 0.0f;
    const bool shaken = shakeX_ != turnShakeX_ || shakeY_ != turnShakeY_;
    if (shaken && viewUtilities_ && cameraControl_) viewUtilities_->UpdateCameraPosition(cameraControl_);
    if (another || stepMoves_ || shaken) {   // since the last picture: all of the step's is of the view as it is now
        turnCamera_ = *camera_;
        turnAt_ = at;
        turnShakeX_ = shakeX_;
        turnShakeY_ = shakeY_;
    }
    return stepContext_.get();
}

// After the ground's packet, whose light the calls go by, and before the moving view's: what comes into the static view leaves that one.
// All that has changed goes in one packet, so no picture has a thing gone and its successor missing. False: that packet is not there.
bool cSC43DRender::PublishStatics() {
    if (!StepsStatics()) return modelChanges_.empty() && redraws_.empty() && !redrawAll_ && !redrawLight_;   // else the next picture is a whole one (AsksWhole)
    if (!stepContext_->LightSent() || statics_->Waits()) return false;
    platform::PerfParts<PublishPart>::Skip();
    if (!modelChanges_.empty()) ProcessModelChangeQueue();
    platform::PerfParts<PublishPart>::Lap(PublishPart::Queue);
    const bool another = sentView_ != cityView_;
    if (another) {   // all of it is drawn: a texture that is not there would leave a hole
        const CameraLook before = stepView_->control.Look(), look = cameraControl_->Look();   // (the last such step's, and this one's)
        tilts_ = look.tilted && look.pitch != before.pitch;
        redrawAll_ = true;
        SC4RectFloat visible;
        GetVisibleContainerRect(visible, kFrustumView);
        int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
        for (int x = x0; x <= x1; ++x)
            for (int z = z0; z <= z1; ++z)
                for (const SC4GridElement* element : quadGrid_->Quadrant(x, z).elements) statics_->Anew(static_cast<const SC43DGridElement&>(*element));
        platform::PerfParts<PublishPart>::Lap(PublishPart::Anew);
    }
    std::unique_ptr<scene::StaticRedraws> news;
    if (redrawAll_ || redrawLight_ || !redraws_.empty()) {
        news = std::make_unique<scene::StaticRedraws>();
        news->all = redrawAll_;
        news->light = redrawLight_;
        for (const Redraw& redraw : redraws_) news->places.push_back({redraw.kind, redraw.extra, redraw.model && redraw.kind == 0 ? StaticNumber(redraw.model) : 0, redraw.box});
        DropRedraws();
    }
    inStep_ = true;   // no queue is worked off meanwhile
    // A new view's first picture has of the static view what it may look at, as of the moving one; the rest follows at once (SendRest).
    stepView_->reach = another ? StepReach(true) : scene::StaticReach{};
    if (statics_->Extract(*quadGrid_, stepContext_->LightingManager(), false, &Recorder(*stepContext_, turnCamera_), true, std::move(news),
                          stepView_->reach))
        sentView_ = cityView_;
    inStep_ = false;
    return true;
}

// Behind that picture, between two steps: with its view and light, else the next step sends the rest as ever.
bool cSC43DRender::RestWaits() const { return statics_ && statics_->Rest() != 0 && sentView_ == cityView_ && StepsStatics() && stepContext_->LightSent(); }
void cSC43DRender::SendRest(double ms, std::size_t most) {
    const double begin = platform::PerfNowMs();
    if (!modelChanges_.empty()) ProcessModelChangeQueue();   // as PublishStatics: what was taken out is not drawn
    inStep_ = true;
    statics_->SendRest(stepContext_->LightingManager(), Recorder(*stepContext_, turnCamera_), [&] { return most != 0 && platform::PerfNowMs() - begin < ms && most-- != 0; });
    inStep_ = false;
    if (platform::PerfLogOn()) platform::PerfNote("rest of the view: %.2f ms, %zu left", platform::PerfNowMs() - begin, statics_->Rest());
}

// The quadrants that a step's picture looks at. The drawing's view goes on before the picture is shown: more than the fastest scroll does in
// 100 ms (the first picture of a view that was asked for takes longest, and is shown where the view has scrolled to: ReachesScroll). One that is
// tilted goes on tilting: what ShowAskedZoom may show of it before the next step's picture, by the rows that SeeScene will look at.
scene::StaticReach cSC43DRender::StepReach(bool asked) {
    SC4RectFloat visible;
    GetVisibleContainerRect(visible, kFrustumView);
    if (!platform::OnMainThread()) {
        const float part = stepMoves_ || asked ? kScrollMargin : 0.03125f, x = (visible.x1 - visible.x0) * part, z = (visible.z1 - visible.z0) * part;
        visible = {visible.x0 - x, visible.z0 - z, visible.x1 + x, visible.z1 + z};
    }
    if (float low = 0.0f, high = 0.0f; asked && tilts_ && Render3DHost()->TerrainHeights(low, high)) {
        const float pitch = viewUtilities_->PitchAngle();
        SeeTilted(*viewUtilities_, cameraControl_->ViewTarget().y, {pitch - kTiltAhead, pitch + kTiltAhead}, low, high, visible);
    }
    scene::StaticReach reach;
    quadGrid_->GetQuadrantsOfScreenRect(visible, reach.x0, reach.z0, reach.x1, reach.z1);
    return reach;
}

// The quadrants that a picture may look at for what moves. It is drawn again wherever the view goes until the next one: a scroll takes 2500 m a second at
// most in zoom 0, half of that in each further one (cSC4View3DWin::ScrollStep, a drag at full speed; the keys and the edges a fifth to two fifths),
// so this is room for four seconds of it. (What is drawn on its way from further out is copied besides: MoverDrawing::Walk.) A zoom of two steps outwards that is shown ahead looks
// no further, in a window of up to some 2300 points. What does (a scroll in a longer step, a script's `look`) stays where it was for the next
// picture, by the static view's rule (StaysInReach). The city's own jumps, the small map's too, come with the step's picture of the new place.
scene::StaticReach cSC43DRender::CopyReach(const scene::StaticReach& looked) {
    if (CopiesWhole()) return {};   // that holds every view: there the static view's reach alone decides, as without this
    constexpr float kSeconds = 4.0f, kFastest = 2500.0f;
    const float metres = std::ldexp(kSeconds * kFastest, -viewUtilities_->Zoom()) + quadGrid_->CellSize();
    SC4RectFloat visible;
    GetVisibleContainerRect(visible, kFrustumView);
    visible = {visible.x0 - metres, visible.z0 - metres, visible.x1 + metres, visible.z1 + metres};
    scene::StaticReach reach;
    quadGrid_->GetQuadrantsOfScreenRect(visible, reach.x0, reach.z0, reach.x1, reach.z1);
    return {std::min(reach.x0, looked.x0), std::min(reach.z0, looked.z0), std::max(reach.x1, looked.x1), std::max(reach.z1, looked.z1)};   // (a tilt's rows)
}

void cSC43DRender::PublishPicture() {
    platform::AssertCityOwner("cSC43DRender::PublishPicture");
    if ((!ground_ || !ground_->link.Lost()) && PublishStatics()) {
        madeView_ = cityView_;
        if (madeView_ != shownView_ && sentView_ == madeView_) {   // the city's camera, for the drawing when it takes this one
            stepView_->control.Mirror(*cameraControl_, stepView_->camera);
            stepView_->utilities = *viewUtilities_;
            std::copy_n(fixedViewToContainerY_, 4, stepView_->containerY);
            stepView_->number = madeView_;
        }
        if (cameraControl_ && Differ(cameraControl_->ViewTarget(), toldTarget_)) {
            toldTarget_ = cameraControl_->ViewTarget();
            const CityMove move{toldTarget_, cameraControl_->ViewTargetVelocity(), heardScroll_, ++moves_};
            jump_ = move.Follows() ? 0 : moves_;
            mail_.Do([move](CameraMail& mail, bool) { mail.move = move; });
        }
        inStep_ = true;
        platform::PerfParts<PublishPart>::Skip();
        ExtractMovingView(*stepContext_, turnCamera_, true, nullptr);
        platform::PerfParts<PublishPart>::Lap(PublishPart::Cars);
        inStep_ = false;
    } else {   // nothing is made: a view that was asked for stays asked for, and the old one and its picture stay
        drains_ = true;
        PictureWaits(true);
    }
    if (!drains_) {
        deferredSince_ = 0.0;
        return;
    }
    const double now = platform::PerfNowMs();
    if (deferredSince_ == 0.0) deferredSince_ = now;
    ++statics_->deferred;
    statics_->deferredMs = std::max(statics_->deferredMs.load(), static_cast<unsigned>(now - deferredSince_));
}

scene::ViewKey cSC43DRender::KeyOf(const SC4DrawContext& view) const {
    return {view.Zoom(), view.ViewRotation(), movers_->drawing.link.Epoch()};
}

void cSC43DRender::SetStepCameraView(SC4DrawContext& context, bool flat) {
    if (!RecordsView()) recordCamera_ = flat ? turnFlatCamera_ : turnCamera_;
    else if (const s3d::cS3DCamera* camera = flat ? uiCamera_ : camera_) recordCamera_ = *camera;
    context.SetCamera(&recordCamera_);
}

bool cSC43DRender::TakesStep() {
    takesStep_ = false;
    Glide();
    if (made_ == taken_) return false;
    if (!mail_.Try([](const CameraMail&) {})) return false;   // the simulation's is at it: the next picture takes the step's
    if (drains_) return LeaveOut(), false;
    // One for another view than the kept picture's cannot be drawn over it, nor one for a view that is given up already: it is left out.
    // But a whole one of a view that was asked for takes its place.
    if (madeView_ != shownView_) {
        if (stepsStatics_ && stepView_->number == madeView_ && movers_->drawing.link.Next().complete && ReachesScroll() && KeepsTilt()) {
            if (KeepsPictureFirst()) return false;
            ShowStepView();
            TakeCityMove();
            return takesStep_ = true;
        }
    } else if (kept_ && keptKey_ == KeyOf(*drawContext_) && movers_->drawing.link.Next().body.key == keptKey_) {
        TakeCityMove();
        return takesStep_ = true;
    }
    LeaveOut();
    return false;
}

// What was sent for it is read all the same, and applied when a picture is taken: so the city's side never waits for room in a link, and
// sends one that was over its limit anew.
void cSC43DRender::LeaveOut() {
    sc4::motionLog.Taken(movers_->drawing.link.Next().body, platform::PerfNowMs(), true);
    if (ground_) ground_->link.HoldNext();
    statics_->drawing.link.HoldNext();
    movers_->drawing.link.HoldNext();
    PictureWaits(false);
}

void cSC43DRender::PictureWaits(bool made) {
    if (made) ++made_;
    else taken_ = made_.load();
    mail_.Do([this, now = platform::PerfNowMs()](CameraMail& mail, bool done) { AskStep(mail, now, done); });
}

void cSC43DRender::DrawViewObjects(int list, int pass, SC4DrawContext& context) {
    context.SetViewPass(pass);
    for (const ViewObjectInfo& info : viewObjectLists_[list]) {
        if (info.object) info.object->DrawViewObject(context);
    }
}

// The picture's packet. The calls of the view objects and of every model without a record of its own kind are written down by a
// context that stands in for the renderer's (DrawTape.h); the others give their values. The order is the original's: the objects,
// the sort values, the models, the highlighted ones, the objects over them.
void cSC43DRender::ExtractMovingView(const SC4DrawContext& view, const s3d::cS3DCamera& camera, bool again, std::vector<cSC4ModelSortElement> (*serial)[3]) {
    scene::MoverPicture& picture = movers_->Begin(view.ShowsBoundingBoxes());
    SC4DrawContext& context = Recorder(view, camera);
    context.RecordOn(&picture.tape);
    if (again) {   // it may be drawn again
        context.RecordStart();
        context.SetLighting(lightingEnabled_);   // the static view may still have to be drawn
        if (fogEnabled_) context.SetFog(true, lightLevels_, fogStart_, fogEnd_);
        picture.again = {0, picture.tape.End()};
        context.RecordOn(&picture.tape);   // the picture itself starts here, with a camera of its own
    }
    DrawViewObjects(0, 3, context);
    picture.before = {picture.again.end, picture.tape.End()};
    if (serial) {   // before a sprite's refresh changes its sort value
        CollectDynamicView();
        (*serial)[0] = modelSortFront_;
        (*serial)[1] = modelSortBack_;
        (*serial)[2] = modelSortLast_;
    }

    context.SetViewPass(4);
    picture.key = KeyOf(view);
    picture.looks = looks_;
    picture.modelsIn = Render3DHost()->ViewModelsIn();
    picture.statics = statics_->drawing.link.Published();
    picture.ground = ground_ ? ground_->sent : 0;
    picture.at[0] = ViewAt().x;
    picture.at[1] = ViewAt().y;
    picture.shake[0] = shakeX_;
    picture.shake[1] = shakeY_;
    picture.view = context.ModelDrawView();
    picture.view.transform = context.Camera()->ViewXform();
    picture.viewProjection = viewUtilities_->Projection();
    ComputeViewportZProjection(picture.projection, *viewUtilities_);
    highlightElements_.clear();
    std::vector<RecordedModel>(&recorded)[3] = recordedModels_;
    for (std::vector<RecordedModel>& models : recorded) models.clear();
    bool any[3] = {};
    if (quadGrid_) {
        const scene::StaticReach looked = StepReach(madeView_ != shownView_ && platform::CitySimThreadMode() == platform::SimThreadMode::Normal);
        const auto [x0, z0, x1, z1] = looked;
        picture.x0 = picture.madeX0 = x0;
        picture.z0 = picture.madeZ0 = z0;
        picture.x1 = picture.madeX1 = x1;
        picture.z1 = picture.madeZ1 = z1;
        picture.pitch = quadGrid_->CellSize();
        const int further = scene::QuadrantsFurther(scene::MovingPlaces::kJump, picture.pitch);
        if (cameraControl_) picture.target = cameraControl_->ViewTarget();
        picture.copied = CopyReach(looked);   // a picture may be drawn again for a view that has moved
        // ... and what has gone out of that by its newest place is still drawn on its way there
        const int dimension = quadGrid_->Dimension(), firstX = std::max(picture.copied.x0 - further, 0), firstZ = std::max(picture.copied.z0 - further, 0);
        const int lastX = std::min(picture.copied.x1, dimension - 1 - further) + further, lastZ = std::min(picture.copied.z1, dimension - 1 - further) + further;
        std::size_t seen = 0;
        const bool turned = Render3DHost()->TurnWaits();
        dynamicElements_.resize(static_cast<std::size_t>(dimension) * static_cast<std::size_t>(dimension));
        for (int x = firstX; x <= lastX; ++x) {
            for (int z = firstZ; z <= lastZ; ++z) {
                SC4QuadGridQuadrant& quadrant = quadGrid_->Quadrant(x, z);
                if ((quadrant.flags & 1) == 0) continue;
                const bool inView = x >= x0 && x <= x1 && z >= z0 && z <= z1;
                std::vector<SC43DGridElement*>& elements = dynamicElements_[static_cast<std::size_t>(x) * static_cast<std::size_t>(dimension) + static_cast<std::size_t>(z)];
                const auto dynamic = [](const SC43DGridElement* element) { return (element->flags & 0x88) != 0x8; };   // DrawDynamicView's test
                if ((quadrant.changed & 1) != 0) {
                    quadrant.changed &= 2;
                    elements.clear();
                    for (SC4GridElement* base : quadrant.elements)
                        if (auto* element = static_cast<SC43DGridElement*>(base); dynamic(element)) elements.push_back(element);
                }
                if (inView) quadrant.flags &= ~1u;   // as in DrawDynamicView
                scene::Quadrant out{x, z, static_cast<std::uint32_t>(picture.order.size()), 0};
                seen += elements.size();
                for (SC43DGridElement* element : elements) {
                    if (!dynamic(element) || !element->model) continue;
                    const std::uint16_t flags = element->flags;
                    if (inView) quadrant.flags |= 1u;
                    const bool drawnHere = inView && x <= std::max(element->x0, x0) && z <= std::max(element->z0, z0);
                    if (drawnHere && (flags & 0x80) != 0) highlightElements_.push_back(element);
                    if ((flags & 0x8) != 0) continue;   // static
                    if (turned && Render3DHost()->IsOldModel(element->model)) continue;   // out of the view: the reach has none left
                    bool first = false;
                    const bool shown = element->x0 <= x1 && element->x1 >= x0 && element->z0 <= z1 && element->z1 >= z0;
                    const std::uint32_t place = movers_->Meet(element->mover, element->model, shown, picture, first);
                    picture.order.push_back(place);
                    if (!first) continue;
                    // an automaton that has left the view by now is still drawn on its way out of it (MoverDrawing::Walk): it gets its light
                    if (!shown && movers_->MetAutomaton() && element->x0 <= x1 + further && element->x1 >= x0 - further && element->z0 <= z1 + further &&
                        element->z1 >= z0 - further)
                        movers_->MetInView();
                    scene::Moving& moving = picture.moving[place];
                    moving.list = (flags & 0x1) != 0 ? 2 : (flags & 0x100) != 0 ? 1 : 0;
                    moving.x0 = element->x0;
                    moving.z0 = element->z0;
                    moving.box = ElementBox(element);
                    if (shown) any[moving.list] = true;
                }
                out.end = static_cast<std::uint32_t>(picture.order.size());
                if (out.end != out.begin) picture.quadrants.push_back(out);
            }
        }
        if (auto* const parts = platform::PerfParts<PublishPart>::open) parts->count[2] = seen, parts->count[3] = picture.moving.size();
    }
    movers_->ReadMet(context, picture, [&](s3d::cIS3DModelInstance* model, std::uint32_t place) {
        recorded[picture.moving[place].list].push_back({model, place, 0});
    });
    WriteViewRow(picture);
    for (std::size_t i = movers_->Count(); i-- > 0;) {   // what is in the dynamic view no more, or out of reach: that joins anew when it is met again
        if (!movers_->Met(i)) movers_->Remove(static_cast<std::uint32_t>(i) + 1);
    }
    // The render passes count on from list to list (DrawDynamicView); one that is not empty has at least one.
    int pass = 0;
    for (int list = 0; list < 3; ++list) {
        std::vector<RecordedModel>& models = recorded[list];
        int passes = any[list] ? 1 : 0;
        std::size_t left = 0;
        for (const RecordedModel entry : models) {
            const auto* element = static_cast<const SC43DGridElement*>(entry.model->GetCustomData());
            const int kept = element && element->mover != 0 ? movers_->Keep(element->mover, context, pass, sceneCheck, picture) : 0;
            passes = std::max(passes, kept);
            if (kept == 0) models[left++] = entry;
        }
        models.resize(left);
        passes += pass;
        pass = std::max(RecordPasses(models, pass, picture), passes);
    }

    picture.highlights.begin = picture.tape.End();
    DrawHighlights(context, &picture);
    highlightElements_.clear();   // the simulation thread may remove them from here on
    picture.highlights.end = picture.after.begin = picture.tape.End();
    DrawViewObjects(1, 5, context);
    picture.after.end = picture.tape.End();
    context.RecordOn(nullptr);
    const std::size_t tapeBytes = picture.tape.Bytes();
    movers_->Publish();
    drains_ = movers_->drawing.link.Lost();   // a step's only
    PictureWaits(true);
    if (!platform::OnMainThread()) return;
    movingStats.tapeBytes = tapeBytes;
    movingStats.count = movers_->Count();
    movingStats.statics = statics_->Count();
    movingStats.resets = movers_->drawing.link.Resets();
    movingStats.skipped = movers_->drawing.link.Skipped();
}

// Writes down the models' render passes from `pass` on, as long as a model wants another one; returns the pass after the last.
int cSC43DRender::RecordPasses(std::vector<RecordedModel>& models, int pass, scene::MoverPicture& picture) {
    for (; !models.empty() && pass <= 11; ++pass) {
        recordContext_->SetRenderPass(pass);
        std::size_t kept = 0;
        for (RecordedModel entry : models) {
            const std::size_t begin = picture.tape.End();
            picture.tape.shapes = false;
            const bool again = entry.model->Draw(recordContext_.get(), false) == 2;
            picture.moving[entry.place].shapes |= picture.tape.shapes;
            const auto place = static_cast<std::uint32_t>(picture.passes.size());
            picture.passes.push_back({{begin, picture.tape.End()}, 0});
            if (entry.last == 0) picture.moving[entry.place].at = place;
            else picture.passes[entry.last - 1].next = place + 1;
            entry.last = place + 1;
            if (again) models[kept++] = entry;
        }
        models.resize(kept);
    }
    return pass;
}

// Without the city: DrawDynamicView's draws, and the view objects' around them.
void cSC43DRender::DrawFromPacket() {
    scene::MoverPicture& picture = movers_->drawing.link.Current().body;
    const bool logs = sc4::motionLog.Draws(movers_->drawing.at, movers_->drawing.fraction, movers_->drawing.places.Delay());
    if (const scene::MovingPlace* const row = logs ? picture.ViewRow() : nullptr) {
        const cS3DVector3 target = GetCameraControl()->ViewTarget();
        float at[4][3], right[3], down[3];
        for (int i = 0; i < 4; ++i) {
            at[i][0] = target.x, at[i][1] = target.y, at[i][2] = target.z;
            if (i > 0) at[i][i - 1] += 64.0f;
            ViewUtilitiesOf(GetCameraControl())->ProjectPointToViewportCoordinates2D(at[i]);
            if (i > 0) right[i - 1] = (at[i][0] - at[0][0]) / 64.0f, down[i - 1] = (at[i][1] - at[0][1]) / 64.0f;
        }
        sc4::motionLog.View(*row, target, right, down);
    }
    bool tells = false;   // the motion log of the rides: the highlights are told of below
    SC4DrawContext::Rides rides{[&](const scene::MovingRide& ride) {
        const scene::MovingShift shift = movers_->drawing.ShiftOf(ride);
        if (tells) sc4::motionLog.Rides(ride, shift);
        return shift;
    }, {}};
    drawContext_->SetRides(&rides);
    ShiftToStore(picture);
    drawContext_->SetViewProjection(picture.viewProjection);
    picture.tape.Play(*drawContext_, picture.before);
    logs ? DrawMovingModels<true>(picture) : DrawMovingModels<false>(picture);
    picture.tape.Play(*drawContext_, picture.highlights);
    if (logs)
        for (const std::uint32_t at : picture.highlighted) sc4::motionLog.Drawn(picture, picture.moving[at], nullptr, nullptr, true);
    tells = logs;
    picture.tape.Play(*drawContext_, picture.after);
    drawContext_->SetRides(nullptr);
    drawContext_->ShiftView(0.0f, 0.0f);
}

template <bool kLogs>
void cSC43DRender::DrawMovingModels(scene::MoverPicture& picture) {
    int pass = 0;
    for (std::vector<scene::MoverDrawing::Entry>& entries : movers_->drawing.lists) {
        for (std::size_t end = entries.size(); end > 0 && pass <= 11; ++pass) {
            std::size_t kept = 0;
            for (std::size_t i = 0; i < end; ++i)
                if (DrawMovingModel<kLogs>(entries[i], picture)) entries[kept++] = entries[i];
            end = kept;
        }
    }
}

// The packet may be of another view than the kept static view: it is drawn where that one shows its places.
void cSC43DRender::ShiftToStore(const scene::MoverPicture& picture) {
    const float scale = cSC4CameraControl::DevicePixelScale();
    const cS3DVector2 moved = Pixels({picture.at[0], picture.at[1]}, storeAt_);
    drawContext_->ShiftView(-2.0f * moved.x / (scale * static_cast<float>(viewportWidth_)), -2.0f * moved.y / (scale * static_cast<float>(viewportHeight_)));
}

cS3DVector2 cSC43DRender::ViewAt() const {
    const cSC4CameraControl* control = const_cast<cSC43DRender*>(this)->GetCameraControl();
    return control ? control->LevelOffset() : cS3DVector2{0.0f, 0.0f};
}
bool cSC43DRender::ViewMoved() const {
    const cS3DVector2 moved = Pixels(storeAt_, ViewAt());
    return moved.x != 0.0f || moved.y != 0.0f;
}
// From one LevelOffset to another in whole window pixels.
cS3DVector2 cSC43DRender::Pixels(const cS3DVector2& from, const cS3DVector2& to) {
    const float scale = cSC4CameraControl::DevicePixelScale();
    return {std::nearbyint((to.x - from.x) * scale), std::nearbyint((to.y - from.y) * scale)};
}

// True: the model wants another render pass.
template <bool kLogs>
bool cSC43DRender::DrawMovingModel(scene::MoverDrawing::Entry& entry, scene::MoverPicture& picture) {
    using Kind = scene::Moving::Kind;
    switch (entry.model->kind) {
        case Kind::Nothing: break;
        case Kind::Plain: {
            const scene::Mover& mover = picture.movers[entry.model->at];
            const scene::MoverResource* resource = movers_->drawing.link.Find(mover.handle);
            if (!resource) break;
            const scene::MovingShift* const shift = movers_->drawing.ShiftOf(*entry.model);
            const cS3DTransform moved = shift ? scene::Shifted(mover.transform, *shift) : cS3DTransform{};
            const cS3DTransform& transform = shift ? moved : mover.transform;
            scene::PreparedModel prepared;
            scene::PrepareModel(picture.view, transform, mover.largestExtent, prepared);
            drawContext_->SubmitModel(prepared, transform, nullptr, resource->meshes.data(), resource->materials.data(),
                                      static_cast<int>(resource->meshes.size()), mover.attributes, false, &mover.light, resource->textures.data());
            if constexpr (kLogs)
                if (prepared.drawn && !resource->meshes.empty()) sc4::motionLog.Drawn(picture, *entry.model, drawContext_->ModelTransform().translation, mover.transform.translation);
            ++movingStats.models;
            break;
        }
        case Kind::Sprite: {
            const scene::MovingShift* const shift = movers_->drawing.ShiftOf(*entry.model);
            const scene::Sprite& stands = picture.sprites[entry.model->at];
            const scene::Sprite moved = shift ? scene::Shifted(stands, *shift) : scene::Sprite{};
            const scene::Sprite& sprite = shift ? moved : stands;
            drawContext_->SubmitSprite(sprite);
            if constexpr (kLogs) sc4::motionLog.Drawn(picture, *entry.model, sprite);
            ++movingStats.models;
            break;
        }
        case Kind::Kept: {
            scene::MoverResource* resource = movers_->drawing.link.Find(picture.kept[entry.model->at]);
            if (!resource || entry.pass >= resource->passes.size()) break;
            drawContext_->Shift(movers_->drawing.ShiftOf(*entry.model));   // each pass by itself: other models' come between
            resource->calls.Play(*drawContext_, resource->passes[entry.pass]);
            drawContext_->Shift(nullptr);
            if constexpr (kLogs)
                if (entry.pass == 0 && entry.model->shapes) sc4::motionLog.Drawn(picture, *entry.model);   // once, whichever pass draws it
            ++movingStats.kept;
            return ++entry.pass < resource->passes.size();
        }
        case Kind::Recorded: {
            const scene::RecordedPass& calls = picture.passes[entry.pass - 1];
            drawContext_->Shift(movers_->drawing.ShiftOf(*entry.model));
            picture.tape.Play(*drawContext_, calls.calls);
            drawContext_->Shift(nullptr);
            if constexpr (kLogs)
                if (entry.pass == entry.model->at + 1 && entry.model->shapes) sc4::motionLog.Drawn(picture, *entry.model);
            ++movingStats.recorded;
            entry.pass = calls.next;
            return calls.next != 0;
        }
    }
    return false;
}

// The lists as DrawDynamicView makes them against those drawn: the same keys in the same order.
void cSC43DRender::CheckMovingView(const std::vector<cSC4ModelSortElement> (&serial)[3]) {
    movers_->drawing.Walk();   // drawing used the lists up
    const std::vector<scene::MoverDrawing::Entry>(&drawn)[3] = movers_->drawing.lists;
    for (int list = 0; list < 3; ++list) {
        for (std::size_t i = 0; i < std::max(serial[list].size(), drawn[list].size()); ++i) {
            const cSC4ModelSortElement* a = i < serial[list].size() ? &serial[list][i] : nullptr;
            const scene::MoverDrawing::Entry* b = i < drawn[list].size() ? &drawn[list][i] : nullptr;
            const auto* element = a && a->model ? static_cast<const SC43DGridElement*>(a->model->GetCustomData()) : nullptr;
            const cS3DBoundingBox box = element ? ElementBox(element) : cS3DBoundingBox{};
            if (a && b && a->key == b->key && element && std::memcmp(&box, &b->model->box, sizeof box) == 0) continue;
            ++movingStats.differences;
            std::fprintf(stderr, "scenecheck: moving models: frame %u list %d place %zu of %zu/%zu differs: key %08x, drawn %08x\n", drawCounter_, list, i,
                         serial[list].size(), drawn[list].size(), a ? a->key : 0, b ? b->key : 0);
        }
    }
}

void cSC43DRender::CollectDynamicView() {
    // Windows 0x007c7830: three sorted lists plus the highlight list. The plain dynamic models go front to back, by depth and
    // their own sort value; the models that go behind them (element flag 0x100) and the ones whose draw attributes carry flag 4
    // (element flag 0x1) go back to front, by depth alone. All three are drawn, in this order (0x007c7c63..0x007c7d31).
    drawContext_->SetViewPass(4);
    modelSortFront_.clear();
    modelSortBack_.clear();
    modelSortLast_.clear();
    highlightElements_.clear();
    SC4RectFloat visible;
    GetVisibleContainerRect(visible, kFrustumView);
    float projection[4] = {};
    ComputeViewportZProjection(projection, *viewUtilities_);
    if (quadGrid_) {
        int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        quadGrid_->GetQuadrantsOfScreenRect(visible, x0, z0, x1, z1);
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                SC4QuadGridQuadrant& quadrant = quadGrid_->Quadrant(x, z);
                if (quadrant.elements.empty() || (quadrant.flags & 1) == 0) continue;
                // The bit says that the quadrant may hold a dynamic or highlighted element. The walk takes it away and gives it
                // back at the first such element (Windows 0x007c79fa / 0x007c7b80), so a quadrant of static models is walked once.
                std::uint32_t walked = quadrant.flags & ~1u;
                for (SC4GridElement* base : quadrant.elements) {
                    auto* element = static_cast<SC43DGridElement*>(base);
                    const std::uint16_t flags = element->flags;
                    if ((flags & 0x8) != 0 && static_cast<std::int8_t>(flags & 0xff) >= 0) continue;
                    walked |= 1u;
                    const bool overlaps =
                        ((x - 1 - element->x0) | (x - x0 - 1)) < 0 && ((z - 1 - element->z0) | (z - z0 - 1)) < 0;
                    if (!overlaps) continue;
                    if ((flags & 0x8) == 0) {
                        if ((flags & 0x1) != 0)
                            modelSortLast_.push_back({element->model, ModelSortKey(*element, projection, false)});
                        else if ((flags & 0x100) != 0)
                            modelSortBack_.push_back({element->model, ModelSortKey(*element, projection, false)});
                        else
                            modelSortFront_.push_back({element->model, ModelSortKey(*element, projection, true)});
                    }
                    if ((flags & 0x80) != 0) highlightElements_.push_back(element);
                }
                quadrant.flags = walked;
            }
        }
        if (!modelSortLast_.empty())
            SortModelList(modelSortLast_.data(), static_cast<int>(modelSortLast_.size()), false);
        if (!modelSortBack_.empty())
            SortModelList(modelSortBack_.data(), static_cast<int>(modelSortBack_.size()), false);
        if (!modelSortFront_.empty())
            SortModelList(modelSortFront_.data(), static_cast<int>(modelSortFront_.size()), true);
    }
}

void cSC43DRender::DrawDynamicView() {
    CollectDynamicView();
    drawContext_->SetRenderPass(0);
    std::vector<cSC4ModelSortElement>* lists[3] = {&modelSortFront_, &modelSortBack_, &modelSortLast_};
    bool passLimitReached = false;
    for (int list = 0; list < 3 && !passLimitReached; ++list) {
        std::vector<cSC4ModelSortElement>& entries = *lists[list];
        if (entries.empty()) continue;
        // The survivors are compacted to the front of the same list and drawn again until none want another pass.
        std::size_t end = entries.size();
        while (end > 0) {
            std::size_t kept = 0;
            for (std::size_t i = 0; i < end; ++i) {
                if (!entries[i].model) continue;
                if (entries[i].model->Draw(drawContext_, false) == 2) {
                    entries[kept] = entries[i];
                    ++kept;
                }
            }
            end = kept;
            drawContext_->SetRenderPass(drawContext_->RenderPass() + 1);
            if (drawContext_->RenderPass() > 11) {
                passLimitReached = true;
                break;
            }
        }
        if (!passLimitReached) entries.clear();
    }
    DrawHighlights(*drawContext_);
}

void cSC43DRender::DrawHighlights(SC4DrawContext& context, scene::MoverPicture* picture) {
    if (highlightElements_.empty()) return;
    context.SetRenderPass(0);
    context.SetDepthOffset(4);
    for (SC43DGridElement* element : highlightElements_) {
        if (picture) picture->tape.shapes = false;
        const scene::MovingRide ride = picture && element->mover != 0 ? picture->RideOf(picture->moving[movers_->Place(element->mover)]) : scene::MovingRide{};
        context.Ride(ride);
        if (element->model) element->model->Draw(&context, true);
        context.EndRide(ride);
        if (picture && element->mover != 0 && picture->tape.shapes) picture->highlighted.push_back(movers_->Place(element->mover));
    }
    context.SetDepthOffset(0);
}

void cSC43DRender::DoSingleModelStaticDrawAddition(s3d::cIS3DModelInstance* model, const cRZRect& rect, std::uint32_t thing) {
    // 0x1007650d0: re-render one model into a dirty rectangle of the static view (reason 8), then refresh that part
    // of the backing store.
    if (rect.left >= rect.right || rect.top >= rect.bottom) return;
    drawContext_->SetViewUpdateReason(kViewUpdateDirtyRectModel);
    Set3DCameraView();
    drawContext_->SetRenderPass(0);
    if (statics_ && !drawsFree_) {   // port: with the static view's scene, its number plus one
        SyncStatics();
        if (const auto* element = model ? static_cast<SC43DGridElement*>(model->GetCustomData()) : nullptr; element && (element->flags & 0x8) != 0) thing = element->thing;
        // It left the static view since: the place is redrawn without it. (In lockstep as without the mod: it draws itself.)
        if (thing == 0 && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) return DoPartialViewUpdate(rect, kViewUpdateDirtyRectPartial);
    }
    AlsoInSecond(rect);   // port
    int result = 2;
    do {
        if (drawContext_->RenderPass() > 11) break;
        result = thing != 0 ? (DrawStaticThing(thing - 1) ? 2 : 1) : model->Draw(drawContext_, false);
        drawContext_->SetRenderPass(drawContext_->RenderPass() + 1);
    } while (result == 2);
    if (backingStoreValid_) {
        backingStoreValid_ = SaveBackingStore(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    }
    drawContext_->SetViewUpdateReason(kViewUpdateNone);
}

// ---------------------------------------------------------------------------------------------
// Partial / translated updates and the dirty-rectangle queue
// ---------------------------------------------------------------------------------------------
void cSC43DRender::DoPartialViewUpdate(const cRZRect& rect, ViewUpdateReason reason) {
    // 0x100764a6c: redraw one viewport rectangle and fold it back into the backing store.
    if (!mbBackingStoreEnabled || rect.left >= rect.right || rect.top >= rect.bottom) return;
    AlsoInSecond(rect);   // port
    drawContext_->SetViewUpdateReason(reason);
    UpdateViewportRect(rect);
    UnsetClipRect();
    if (backingStoreValid_) {
        backingStoreValid_ = SaveBackingStore(rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top);
    }
    drawContext_->SetViewUpdateReason(kViewUpdateNone);
}

void cSC43DRender::DoTranslatedViewUpdate(int dx, int dy) {
    // 0x100763ac6: restore the stored frame shifted by (dx, dy), redraw the two strips the shift uncovers, then save
    // the shifted region again. The eight cases are the sign combination of the two offsets.
    const bool picture = !drawsFree_;   // port: else the store's part alone, without the city (DrawKeptStatics)
    if (picture && inDraw_) return;
    if (picture) inDraw_ = true;
    // The blit: source rectangle in the store, destination in the frame, plus the two uncovered strips and the
    // region the store now describes.
    int sourceX = 0, sourceY = 0, destinationX = 0, destinationY = 0, width = 0, height = 0;
    cRZRect first{0, 0, 0, 0};
    cRZRect second{0, 0, 0, 0};
    int savedLeft = 0, savedTop = 0, savedRight = viewportWidth_, savedBottom = viewportHeight_;
    const bool right = dx > 0;
    const bool left = dx < 0;
    const bool down = dy > 0;
    const bool up = dy < 0;
    drawContext_->SetViewUpdateReason(kViewUpdateTranslated);
    if (picture) {
        shakeX_ = 0;
        shakeY_ = 0;
        if (cameraControl_) cameraControl_->SetCameraPositionTweakAdd(subpixelImageBiasX_, subpixelImageBiasY_);
    }
    drawContext_->SetDefaultRenderStateUnilaterally();
    Set3DCameraView();
    if (fogEnabled_) drawContext_->SetFog(true, lightLevels_, fogStart_, fogEnd_);
    TurnOnLighting(true);
    if (left) {
        sourceX = 0;
        width = viewportWidth_ + dx;
        destinationX = -dx;
        if (down) {
            sourceY = 0;
            height = viewportHeight_ - dy;
            destinationY = dy;
            first = cRZRect{0, 0, -dx, viewportHeight_};
            second = cRZRect{-dx, 0, viewportWidth_, dy};
            savedLeft = -dx;
            savedTop = dy;
            savedRight = viewportWidth_;
            savedBottom = viewportHeight_;
        } else if (up) {
            sourceY = -dy;
            height = viewportHeight_ + dy;
            destinationY = 0;
            first = cRZRect{0, 0, -dx, viewportHeight_};
            second = cRZRect{-dx, viewportHeight_ + dy, viewportWidth_, viewportHeight_};
            savedLeft = -dx;
            savedTop = 0;
            savedRight = viewportWidth_;
            savedBottom = viewportHeight_ + dy;
        } else {
            sourceY = 0;
            height = viewportHeight_;
            destinationY = 0;
            first = cRZRect{0, 0, -dx, viewportHeight_};
            second = cRZRect{0, 0, 0, 0};
            savedLeft = -dx;
            savedTop = 0;
            savedRight = viewportWidth_;
            savedBottom = viewportHeight_;
        }
    } else if (right) {
        sourceX = dx;
        width = viewportWidth_ - dx;
        destinationX = 0;
        if (down) {
            sourceY = 0;
            height = viewportHeight_ - dy;
            destinationY = dy;
            first = cRZRect{viewportWidth_ - dx, 0, viewportWidth_, viewportHeight_};
            second = cRZRect{0, 0, viewportWidth_ - dx, dy};
            savedLeft = 0;
            savedTop = dy;
            savedRight = viewportWidth_ - dx;
            savedBottom = viewportHeight_;
        } else if (up) {
            sourceY = -dy;
            height = viewportHeight_ + dy;
            destinationY = 0;
            first = cRZRect{viewportWidth_ - dx, 0, viewportWidth_, viewportHeight_};
            second = cRZRect{0, viewportHeight_ + dy, viewportWidth_ - dx, viewportHeight_};
            savedLeft = 0;
            savedTop = 0;
            savedRight = viewportWidth_ - dx;
            savedBottom = viewportHeight_ + dy;
        } else {
            sourceY = 0;
            height = viewportHeight_;
            destinationY = 0;
            first = cRZRect{viewportWidth_ - dx, 0, viewportWidth_, viewportHeight_};
            second = cRZRect{0, 0, 0, 0};
            savedLeft = 0;
            savedTop = 0;
            savedRight = viewportWidth_ - dx;
            savedBottom = viewportHeight_;
        }
    } else {
        sourceX = 0;
        width = viewportWidth_;
        destinationX = 0;
        if (down) {
            sourceY = 0;
            height = viewportHeight_ - dy;
            destinationY = dy;
            first = cRZRect{0, 0, viewportWidth_, dy};
            second = cRZRect{0, 0, 0, 0};
            savedLeft = 0;
            savedTop = dy;
            savedRight = viewportWidth_;
            savedBottom = viewportHeight_;
        } else if (up) {
            sourceY = -dy;
            height = viewportHeight_ + dy;
            destinationY = 0;
            first = cRZRect{0, viewportHeight_ + dy, viewportWidth_, viewportHeight_};
            second = cRZRect{0, 0, 0, 0};
            savedLeft = 0;
            savedTop = 0;
            savedRight = viewportWidth_;
            savedBottom = viewportHeight_ + dy;
        } else {
            sourceY = 0;
            height = viewportHeight_;
            destinationY = 0;
            first = cRZRect{0, 0, 0, 0};
            second = cRZRect{0, 0, 0, 0};
        }
    }
    std::optional<platform::CityFreePart> free;   // port
    if (picture && DrawsFromCopies()) {
        std::vector<cRZRect> places;
        for (const cRZRect& strip : {first, second})
            if (strip.right > strip.left && strip.bottom > strip.top)   // with the pixel that is added below
                places.push_back({std::max(0, strip.left - 1), std::max(0, strip.top - 1), std::min(viewportWidth_, strip.right + 1), std::min(viewportHeight_, strip.bottom + 1)});
        TakeCopies(free, places, false);
    }
    const auto restoreMoved = [&] {
        // A picture tiled over the screen is not drawn into the strips (ClearViewport, Windows 0x007c3f80, draws nothing for it in a
        // reduced frustum): outside the city they keep what the frame had.
        if (backgroundPictureEnabled_ && backgroundTexture_ != 0 && !backgroundPictureVisible_) RestoreUnmovedBackingStore();
        if (!translationByPixels_) return void(width > 0 && height > 0 && RestoreBackingStore(destinationX, destinationY, width, height, sourceX, sourceY));
        // Port: the store moves by the exact frame pixels; the strips it uncovers are the logical ones above (the pixel movement
        // rounded away from zero), widened by one logical pixel inward so the rounding at their inner edge is redrawn too.
        if (mpBackingStoreExtension) mpBackingStoreExtension->RestoreMovedByFramePixels(-translationPixelX_, translationPixelY_);
    };
    if (translationByPixels_) {
        const auto widen = [this](cRZRect& strip) {
            if (strip.right <= strip.left || strip.bottom <= strip.top) return;
            strip.left = std::max(0, strip.left - 1);
            strip.top = std::max(0, strip.top - 1);
            strip.right = std::min(viewportWidth_, strip.right + 1);
            strip.bottom = std::min(viewportHeight_, strip.bottom + 1);
        };
        widen(first);
        widen(second);
    }
    if (ShowsOldView()) {   // port: only the new view moves, and what the move uncovers is drawn by this picture's part
        sweep_->Move(dx, dy, viewportWidth_, viewportHeight_, translationByPixels_);
        for (cRZRect* strip : {&first, &second}) sweep_->again.push_back(std::exchange(*strip, {}));
    } else if (sweep_) {   // port: the second store goes along, and what the move uncovers is drawn into it by this picture's part
        mpBackingStoreExtension->ExchangeSecond();
        restoreMoved();
        SaveBackingStore();
        mpBackingStoreExtension->ExchangeSecond();
        sweep_->Move(dx, dy, viewportWidth_, viewportHeight_, translationByPixels_);
        for (const cRZRect& strip : {first, second}) sweep_->again.push_back(strip);
    }
    restoreMoved();
    UpdateViewportRect(first);
    UpdateViewportRect(second);
    UnsetClipRect();
    viewCleanupPending_ = true;
    cleanupRect_[0] = savedLeft;
    cleanupRect_[1] = savedTop;
    cleanupRect_[2] = savedRight;
    cleanupRect_[3] = savedBottom;
    frameTimer_.Reset();
    backingStoreValid_ = SaveBackingStore();
    if (!RendererSettings().TranslatedUpdateRebuildsDrawFrustum()) {
        DrawnView()->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
        viewContainerRectValid_ = false;
        drawContainerRectValid_ = false;
    }
    Set3DCameraView();
    if (!picture) return drawContext_->SetViewUpdateReason(kViewUpdateNone);
    IRender3DSettings& settings = RendererSettings();
    const bool turnOver = settings.DrawDynamicViewEnabled() && DrawMovingView();
    drawContext_->SetLighting(false);
    drawContext_->SetFog(false, nullptr, 3.4028235e38f, 3.4028235e38f);
    SetUICameraView();
    drawContext_->SetViewUpdateReason(kViewUpdateNone);
    if (!turnOver) inDraw_ = false;
}

bool cSC43DRender::ViewCleanupDue() {
    // 0x1007660ee: a translated update leaves a band of the store stale; every +0x358 ms one cleanupStep_-wide slice
    // of it is redrawn (reason 9) until the saved rectangle is used up.
    if (!viewCleanupPending_ || !unknown328_) return false;
    if (!frameTimer_.IsTimerRunning()) {
        frameTimer_.Restart();
        return false;
    }
    return frameTimer_.GetElapsedTimeU32() > static_cast<std::uint32_t>(unknown358_);
}

void cSC43DRender::CleanViewBand() {
    const std::int32_t right = cleanupRect_[2];
    std::int32_t left = cleanupStep_ + cleanupRect_[0];
    if (left > right) left = right;
    const cRZRect band{cleanupRect_[0], cleanupRect_[1], left, cleanupRect_[3]};
    DoPartialViewUpdate(band, kViewUpdateViewCleanup);
    cleanupRect_[0] = left;
    if (right <= left) {
        viewCleanupPending_ = false;
        frameTimer_.Reset();
    }
}

void cSC43DRender::ProcessDirtyRectangleQueue() {
    // 0x1007661ba: drain the dirty-rectangle queue. Kind 0 re-renders one model into its rectangle, every other kind
    // redraws the rectangle (kind 1 with reason 8, the rest with 7), then the store is refreshed if it went stale.
    processingDirtyRectangles_ = true;
    if (BaseDraws() && !dirtyRectangles_.empty()) {   // port: one draw of the base costs the same for one place and for all of them
        cRZRect all{viewportWidth_, viewportHeight_, 0, 0};
        for (const DirtyRectangleQueueItem& item : dirtyRectangles_) {
            const cRZRect rect{std::max(0, item.rect.left), std::max(0, item.rect.top), std::min(viewportWidth_, item.rect.right), std::min(viewportHeight_, item.rect.bottom)};
            if (rect.left < rect.right && rect.top < rect.bottom) all = {std::min(all.left, rect.left), std::min(all.top, rect.top), std::max(all.right, rect.right), std::max(all.bottom, rect.bottom)};
        }
        ClearDirtyRectangleQueue();
        DoPartialViewUpdate(all, kViewUpdateDirtyRectPartial);
    }
    if (!dirtyRectangles_.empty()) {
        if (statics_ && !drawsFree_) SyncStatics();   // port: a thing that is to be drawn alone may be gone
        for (DirtyRectangleQueueItem& item : dirtyRectangles_) {
            cRZRect rect = item.rect;
            const bool visible = rect.right > 0 && rect.left < viewportWidth_ && rect.bottom > 0 &&
                                 rect.top < viewportHeight_;
            if (visible) {
                if (rect.left < 0) rect.left = 0;
                if (rect.right > viewportWidth_) rect.right = viewportWidth_;
                if (rect.top < 0) rect.top = 0;
                if (rect.bottom > viewportHeight_) rect.bottom = viewportHeight_;
                if (item.kind == 0) {
                    if (item.model || item.thing) DoSingleModelStaticDrawAddition(item.model, rect, item.thing);
                } else {
                    DoPartialViewUpdate(rect, item.kind == 1 ? kViewUpdateDirtyRectModel
                                                             : kViewUpdateDirtyRectPartial);
                }
            }
            if (item.model) item.model->Release();
        }
        dirtyRectangles_.clear();
        dirtyScratch_.clear();
        dirtyCount_ = 0;
        dirtyAccumulatedArea_ = 0;
    }
    if (!backingStoreValid_) backingStoreValid_ = SaveBackingStore();
    processingDirtyRectangles_ = false;
}

// What the view has moved since the static view was drawn: the store is shifted, the rest drawn anew. False: it has not, or all of it is
// to be drawn. (Port: Draw's own lines, for pictures without the city too. While the city's camera moves in steps, the way is measured
// between the two places; else the messages add it up, as in the original.)
bool cSC43DRender::FindsTranslation() const { return movers_ && platform::CityWorkerExists() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }
bool cSC43DRender::TranslateView() {
    const cS3DVector2 at = ViewAt();
    if (FindsTranslation()) {
        const cS3DVector2 pixels = Pixels(storeAt_, at);
        viewPixelOffsetX_ = static_cast<int>(pixels.x);
        viewPixelOffsetY_ = static_cast<int>(pixels.y);
        viewOffsetX_ = static_cast<int>(std::nearbyint(at.x - storeAt_.x));
        viewOffsetY_ = static_cast<int>(std::nearbyint(at.y - storeAt_.y));
    }
    storeAt_ = at;
    // Port: at a UI scale other than 1 the frame is finer than the logical viewport; the store then moves by the exact frame pixels
    // and the logical offset (for the uncovered strips and the dirty rectangles) is the pixel movement rounded away from zero.
    const float pixelScale = cSC4CameraControl::DevicePixelScale();
    translationByPixels_ = pixelScale != 1.0f && mpBackingStoreExtension && mpBackingStoreExtension->MovesByFramePixels();
    if (translationByPixels_) {
        const auto logical = [pixelScale](int pixels) {
            const int whole = static_cast<int>(std::ceil(static_cast<float>(pixels < 0 ? -pixels : pixels) / pixelScale));
            return pixels < 0 ? -whole : whole;
        };
        viewOffsetX_ = logical(viewPixelOffsetX_);
        viewOffsetY_ = logical(viewPixelOffsetY_);
    }
    translationPixelX_ = viewPixelOffsetX_;
    translationPixelY_ = viewPixelOffsetY_;
    viewPixelOffsetX_ = 0;
    viewPixelOffsetY_ = 0;
    if (viewOffsetX_ == 0 && viewOffsetY_ == 0) return false;
    return AttemptTranslatedViewUpdate(std::exchange(viewOffsetX_, 0), std::exchange(viewOffsetY_, 0));
}

// ---------------------------------------------------------------------------------------------
// Draw
// ---------------------------------------------------------------------------------------------
void cSC43DRender::Draw() {
    // 0x1007659f6: one frame. A pending translated update is tried first; the static view is restored from (or saved
    // into) the backing store, the dynamic view and the two view-object lists follow, then the UI camera is restored.
    // Port (built-in mod "simthread"): without the city the last picture is drawn again; where there is none nothing is, until a step's comes. Only
    // a debugging switch takes the city.
    if (second_ && !sweep_ && !keepsPicture_ && platform::PerfNowMs() - sweptAt_ > sweepRoomMs) mpBackingStoreExtension->DropSecond(), second_ = false;   // the light stands still by now
    if (farMade_ && far_[1].since == 0.0) FreeFar();
    std::optional<platform::CityExclusive> city;
    if (movers_ && !platform::OwnsCityLock()) {
        if (AsksWhole() || DrawKept()) return;
        if (!WantsCity()) return void(kept_ = false);   // no light for it: from the next frame on there is none
        city.emplace(platform::CityName("picture"));
    }
    struct GroundCopy {   // before the city goes, also where this picture found no whole copy and was drawn from the terrain itself
        const bool on;
        ~GroundCopy() { if (on) Render3DHost()->FollowGroundCopy(); }
    } const copy{movers_ && platform::CityRunsAlone()};
    movingStats.open = false;
    if (movers_) TakeCameraMail(), TakeCityView(), EndPreview("given up");
    keepsPicture_ = pictured_ = false;
    farShown_ = 0;
    if (DropParts("a picture with the city")) storeStale_ = true;
    const bool stale = std::exchange(storeStale_, false);   // (its store is not this view's)
    kept_ = stepsStatics_ = takesStep_ = awaitsStep_ = held_ = false;   // until this picture is one
    if (statics_) AcquireStatics();   // what a step sent and no picture took
    if (movers_) taken_ = made_.load();   // this one is newer than that
    if (DrawsLevel()) ShakeCamera(0, 0);   // before anything asks where a place is on the screen
    IRender3DSettings& settings = RendererSettings();
    if (stale || redrawAll_ || redrawLight_ || (statics_ && (statics_->drawing.redrawAll || statics_->drawing.redrawLight))) RedrawWholeView(kViewUpdateForceFullRedraw);   // port: before the view is moved; TakeRedraws ends it
    // Port (built-in mod "moderncamera"): once the mod has tilted the view (never while it is off), a camera pitch other than
    // the grid's is taken up here, before the frame's translated update and its queries of the grid. So is the mod turned off
    // over a grid still in a tilted one's order, whatever its pitch: the rebuild restores the classic order (ReplaceQuadGrid).
    if (!inDraw_ && PitchTurned()) DoViewPitchChange();
    BeginScene();
    if (TranslateView()) {
        ApplyViewEffects();
        return;
    }
    if (inDraw_) return;
    inDraw_ = true;
    TakeRedraws();   // port
    if (!DrawsLevel()) ShakeCamera(shakeX_, shakeY_);
    ++drawCounter_;   // Windows 0x007cb5b6
    // 0x100765a93: the model changes queued since the last frame are applied before the static view pass.
    if (!modelChanges_.empty()) ProcessModelChangeQueue();
    // Port: what is redrawn is settled here, while the picture has the city.
    const bool cleanup = CleanupIsDue(), dirty = DirtyIsDue();
    std::optional<platform::CityFreePart> free;
    if (DrawsFromCopies()) {
        std::vector<cRZRect> places;
        if (!mbBackingStoreEnabled || !backingStoreValid_) places.push_back({0, 0, viewportWidth_, viewportHeight_});
        if (cleanup) places.push_back({cleanupRect_[0], cleanupRect_[1], std::min(cleanupStep_ + cleanupRect_[0], cleanupRect_[2]), cleanupRect_[3]});
        for (const DirtyRectangleQueueItem& item : dirtyRectangles_)
            if (dirty) places.push_back(item.rect);
        if (!mbBackingStoreEnabled) ClearDirtyRectangleQueue();   // as below
        TakeCopies(free, places, true);
    }
    DrawStaticPart(cleanup, dirty);
    const bool turnOver = settings.DrawDynamicViewEnabled() && DrawMovingView(true);
    drawContext_->SetLighting(false);
    drawContext_->SetFog(false, nullptr, 3.4028235e38f, 3.4028235e38f);
    SetUICameraView();
    if (!turnOver) SettleShake();
    drawContext_->SetViewUpdateReason(kViewUpdateNone);
    if (!turnOver) inDraw_ = false;
    MarkPicture("moving");
    ApplyViewEffects();
}

bool cSC43DRender::CleanupIsDue() { return mbBackingStoreEnabled && viewCleanupPending_ && RendererSettings().ViewCleanupEnabled() && ViewCleanupDue(); }
bool cSC43DRender::DirtyIsDue() const {
    return mbBackingStoreEnabled && !dirtyRectangles_.empty() &&
           (drawCounter_ < dirtyAgeBase_ || dirtyAgeBase_ + RendererSettings().DirtyRectangleMaxAgeFrames() < drawCounter_);
}

// Draw's static view: out of the store, with what is due drawn anew, or all of it. Without the city it is drawn with the drawing's own view.
// inParts: only what is behind it, for the parts to come.
void cSC43DRender::DrawStaticPart(bool cleanup, bool dirty, bool inParts) {
    IRender3DSettings& settings = RendererSettings();
    drawContext_->SetDefaultRenderStateUnilaterally();
    drawContext_->SetLighting(false);
    bool restored = false;
    bool savedByRestore = false;
    if (!mbBackingStoreEnabled || !backingStoreValid_) {
        drewWhole_ = !inParts;
        swept_ = atOnce_ = false;
        if (!inParts && DropParts("all of the view drawn") && ground_) ground_->HoldDaylight(nullptr), drawContext_->KeepDrawnLight();   // with the light there is
        DrawnView()->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
        viewContainerRectValid_ = false;
        drawContainerRectValid_ = false;
        if (!viewportClearColorValid_) {
            viewportClearColorValid_ = true;
            mpGDriver->ClearColor(viewportClearColor_[0], viewportClearColor_[1], viewportClearColor_[2],
                                  viewportClearColor_[3]);
            mpGDriver->ClearDepth(static_cast<double>(unknown2b0_));
        }
        if (!backgroundPictureVisible_) {
            const bool clearDepth = mbBackingStoreEnabled && !backingStoreValid_;
            ClearViewport(clearDepth);
        }
    } else {
        DrawsLevel() ? RestoreShaken(0, 0) : RestoreBackingStore();
        restored = true;
        savedByRestore = true;
    }
    static const bool bsDebug = std::getenv("SC4_BSDEBUG") != nullptr;   // the backing store state per frame, when it changes
    if (platform::HeliTraceOpen() || platform::HeliTraceEveryTick())   // every frame of the helicopter trace window
        std::fprintf(stderr, "render: frame %u backing store enabled %d valid %d restored %d, %zu dirty rectangles\n",
                     drawCounter_, int(mbBackingStoreEnabled), int(backingStoreValid_), int(restored),
                     dirtyRectangles_.size());
    if (bsDebug) {
        static int lastState = -1;
        const int state = int(mbBackingStoreEnabled) | int(backingStoreValid_) << 1 | int(restored) << 2;
        if (state != lastState) std::fprintf(stderr, "bs: frame %u enabled %d valid %d restored %d dirty %zu\n", drawCounter_, int(mbBackingStoreEnabled), int(backingStoreValid_), int(restored), dirtyRectangles_.size());
        lastState = state;
    }
    Set3DCameraView();
    if (fogEnabled_) drawContext_->SetFog(true, lightLevels_, fogStart_, fogEnd_);
    TurnOnLighting(true);
    if (!restored && backgroundPictureVisible_) {
        if (unusedAd_) {
            mpGDriver->ClearColor(0.6f, 0.6f, 0.7f, 1.0f);
            mpGDriver->Clear(0x4000);
        }
        // The original leaves ClearViewport's argument in a stale register here; the port passes false.
        ClearViewport(false);
        Set3DCameraView();
    }
    bool staticViewDrawn = false;
    if (!mbBackingStoreEnabled || backingStoreValid_) {
        if (!savedByRestore) {
            if (!dirtyRectangles_.empty()) ClearDirtyRectangleQueue();
            captureDirtyRectangles_ = false;
            Set3DCameraView();
            if (settings.StaticViewRedrawOnViewportChange()) {
                drawContext_->SetViewPass(0);
                for (const ViewObjectInfo& info : viewObjectLists_[3]) {
                    if (info.object) info.object->DrawViewObject(*drawContext_);
                }
                DrawStaticView();
                drawContext_->SetViewPass(2);
                for (const ViewObjectInfo& info : viewObjectLists_[2]) {
                    if (info.object) info.object->DrawViewObject(*drawContext_);
                }
            }
            staticViewDrawn = true;
        }
    } else {
        MarkPicture("clear");
        if (settings.StaticViewRedrawOnViewportChange() && !inParts) {
            drawContext_->SetViewPass(0);
            for (const ViewObjectInfo& info : viewObjectLists_[3]) {
                if (info.object) info.object->DrawViewObject(*drawContext_);
            }
            MarkPicture("terrain");
            DrawStaticView();
            MarkPicture("static");
            drawContext_->SetViewPass(2);
            for (const ViewObjectInfo& info : viewObjectLists_[2]) {
                if (info.object) info.object->DrawViewObject(*drawContext_);
            }
            MarkPicture("water");
        }
        backingStoreValid_ = SaveBackingStore();
        MarkPicture("store");
        if ((storeLit_ = drawContext_->SceneLight() != nullptr)) storeLight_ = ground_->Day();   // port: the sweep's
    }
    if (!staticViewDrawn) {
        if (cleanup) CleanViewBand();
        if (dirty) ProcessDirtyRectangleQueue();
        captureDirtyRectangles_ = false;
        Set3DCameraView();
    }
}

void cSC43DRender::SettleShake() {
    IRender3DSettings& settings = RendererSettings();
    int offsetY = 0;
    float offsetX = 0.0f;
    if (!settings.ScreenShakeEnabled()) {
        shakeX_ = 0;   // the X and Y offsets are dropped together
    } else {
        SetShakeOffsets();
        shakeX_ += settings.ScreenShakeOffsetX();
        offsetY = shakeY_ + settings.ScreenShakeOffsetY();
        offsetX = static_cast<float>(-shakeX_);
    }
    shakeY_ = offsetY;
    if (cameraControl_) {
        cameraControl_->SetCameraPositionTweakAdd(offsetX + subpixelImageBiasX_,
                                                  static_cast<float>(shakeY_) + subpixelImageBiasY_);
    }
}

// Port: the driver's visual effects and anti-aliasing. The driver decides what is on: a setting may change while a dialog is open,
// and the driver's targets follow it at the next frame of the main loop.
gd::IViewEffects* cSC43DRender::ViewEffects() {
    if (!mpGDriver) return nullptr;
    gd::IViewEffects* effects = nullptr;
    return mpGDriver->Punt(gd::kViewEffectsExtension, &effects) ? effects : nullptr;
}

// Before a picture's first draw or copy, until ApplyViewEffects.
void cSC43DRender::BeginScene() {
    if (gd::IViewEffects* effects = camera_ ? ViewEffects() : nullptr) effects->BeginScene();
}

// Port (phase 21): the built-in visual effects over the finished city view, before the windows over it are drawn. The picture the
// renderer keeps (the frame between frames, the backing store) is its own: every frame restores or redraws the whole view
// before this runs, so an effect never applies to its own output.
void cSC43DRender::ApplyViewEffects() {
    if (!camera_) return;
    if (gd::IViewEffects* effects = ViewEffects())
        effects->ApplyToView(0, 0, static_cast<int>(viewportWidth_), static_cast<int>(viewportHeight_), GetCamera()->ProjectionMatrix());
}

// ---------------------------------------------------------------------------------------------
// Screen-shake offsets
// ---------------------------------------------------------------------------------------------
// The frame's offsets at the shake clock's reading.
void cSC43DRender::SetShakeOffsets() {
    float now = 0.0f;
    shakeTimer_.GetElapsedTimeFloat(now);
    SetShakeOffsetsAt(now);
}

namespace {
// sample(c, u) (render3d.md 10.3): n = 1 -> c[0]; else x = (n - 1) u, i = floor(x), r = x - i, r <= 0 -> c[i], else the blend.
float SampleShakeCurve(const std::vector<float>& curve, float u) {
    if (curve.empty()) return 0.0f;
    if (curve.size() == 1) return curve[0];
    const float x = static_cast<float>(curve.size() - 1) * u;
    const float floorX = std::floor(x);
    const std::size_t i = static_cast<std::size_t>(floorX);
    const float r = x - floorX;
    if (r <= 0.0f || i + 1 >= curve.size()) return curve[std::min(i, curve.size() - 1)];
    return curve[i] + (curve[i + 1] - curve[i]) * r;
}
}  // namespace

// PC 0x007C86D0 / Mac i386 0x00507a20 (render3d.md 10.3): every shake younger than its duration adds its pattern, sampled at
// its phase, scaled by its amplitude curve (and, when positioned, by 1 - d^2 / R^2 with R = 640 x metres per pixel); the sum is
// scaled by 0.6 per zoom level below 4 and rounded half to even to whole pixels.
void cSC43DRender::SetShakeOffsetsAt(float now) {
    // the two pattern tables, built on the first call (render3d.md 10.2)
    if (sShakeTableRandom.empty()) {
        sShakeRandom = std::make_unique<cRZRandom>(0x58);   // cRZRandom::Seed(0x58)
        for (int index = 0; index < 0x40; ++index) {
            const float x = static_cast<float>(sShakeRandom->RandomDoubleRangeUniform(-10.0, 10.0));
            const float y = static_cast<float>(sShakeRandom->RandomDoubleRangeUniform(-10.0, 10.0));
            sShakeTableRandom.push_back(cS3DVector2{x, y});
        }
        // 64 entries around the circle: sin(index * 0.09817477) * 10 (2 * pi / 64 = 0.09817477).
        for (int index = 0; index < 0x40; ++index) {
            const float value = static_cast<float>(std::sin(static_cast<double>(static_cast<float>(index) * 0.09817477f)) * 10.0);
            sShakeTableSine.push_back(cS3DVector2{0.0f, value});
        }
    }
    shakeX_ = 0;
    shakeY_ = 0;
    if (shakes_.empty()) return;
    float centre[3] = {0.0f, 0.0f, 0.0f};   // the view's terrain centre (UpdateVisibleTerrainMetrics)
    if (viewUtilities_) viewUtilities_->GetViewportTerrainCenter(centre);
    const float centreX = centre[0], centreZ = centre[2];
    const float radius = (cameraControl_ ? cameraControl_->WorldPerPixel() : 1.0f) * 640.0f;
    const float inverse = 1.0f / (radius * radius);
    int steps = 4 - (drawContext_ ? drawContext_->Zoom() : 0);
    const float dt = now - unknown3a0_;
    unknown3a0_ = now;
    float sumX = 0.0f, sumY = 0.0f;
    for (auto it = shakes_.begin(); it != shakes_.end();) {
        cSC4Shake& shake = *it;
        const cSC4ShakeDescription& d = shake.description;
        const float t = now - shake.startTime;
        if (t > d.duration) {
            it = shakes_.erase(it);
            continue;
        }
        ++it;
        float weight = 1.0f;
        if (shake.positioned) {
            const float dx = shake.positionX - centreX, dz = shake.positionZ - centreZ;
            weight = 1.0f - (dx * dx + dz * dz) * inverse;
            if (weight < 0.0f) continue;   // out of reach: no offset, the phase stands still
        }
        const float u = t / d.duration;
        const float amplitude = SampleShakeCurve(d.amplitudeCurve, u) * weight;
        const float rate = SampleShakeCurve(d.rateCurve, u);
        const float amplitudeY = amplitude * d.aspect;
        const float amplitudeX = amplitude / d.aspect;
        shake.phase += rate * (dt > t ? t : dt);
        const std::vector<cS3DVector2>* table = d.pattern == 0 ? &sShakeTableRandom : d.pattern == 1 ? &sShakeTableSine : nullptr;
        if (!table || table->empty()) continue;
        const float cycles = shake.phase / static_cast<float>(sShakeTableRandom.size());
        const float fraction = cycles - std::floor(cycles);
        const float x = static_cast<float>(table->size() - 1) * fraction;
        const float floorX = std::floor(x);
        const std::size_t i = static_cast<std::size_t>(floorX);
        const float r = x - floorX;
        cS3DVector2 value = (*table)[i];
        if (r > 0.0f && i + 1 < table->size()) {
            value.x = r * (*table)[i + 1].x + (1.0f - r) * (*table)[i].x;
            value.y = (1.0f - r) * (*table)[i].y + r * (*table)[i + 1].y;
        }
        sumX += value.x * amplitudeX;
        sumY += value.y * amplitudeY;
    }
    float scale = 1.0f;
    for (; steps > 0; --steps) scale *= 0.6f;
    shakeX_ = static_cast<int>(std::lrintf(sumX * scale));
    shakeY_ = static_cast<int>(std::lrintf(sumY * scale));
    static const bool trace = std::getenv("SC4_SHAKEDEBUG") != nullptr;
    if (trace && (shakeX_ != 0 || shakeY_ != 0))
        std::fprintf(stderr, "shake: %zu shakes at %.2f s, offsets %d,%d\n", shakes_.size(), now, shakeX_, shakeY_);
}

// ---------------------------------------------------------------------------------------------
// Snapshots / picking (not ported; see the pending ledger file)
// ---------------------------------------------------------------------------------------------
// The driver's color-buffer extension copies the viewport's frame into a new buffer (i386 0x00503680); false without one.
bool cSC43DRender::TakeSnapshot(cIGZBuffer** out, bool) {
    if (!out) return false;
    auto* extension = static_cast<IWinAnimationColorBuffer*>(mpDriverSnapshotExtension);
    *out = extension ? extension->CopyColorBuffer(0, 0, viewportWidth_, viewportHeight_, nullptr) : nullptr;
    return *out != nullptr;
}
// The snapshot written to `path` by the Gimex factory at quality 100 (i386 0x005036da).
bool cSC43DRender::TakeSnapshot(cIGZString& path, bool a) {
    cIGZBuffer* picture = nullptr;
    if (!TakeSnapshot(&picture, a)) return false;
    auto* factory = new cGZGimexFactory();
    factory->AddRef();
    const bool written = factory->SaveToFile(path, picture, 100);
    factory->Release();
    picture->Release();
    return written;
}
// Where the ray meets the terrain: the terrain view's pick, then again from 4 m higher (a ray that starts just under a slope),
// and with `groundPlane` the y = 0 plane when the terrain was missed.
bool cSC43DRender::PickTerrain(const float* origin, const float* direction, float* out, bool groundPlane, bool includeWater) {
    IRender3DHost* host = Render3DHost();
    if (!host) return false;
    bool hit = host->PickTerrainView(origin, direction, out, false);
    if (!hit) {
        const float raised[3] = {origin[0], origin[1] + 4.0f, origin[2]};   // FLOAT_00a70718
        hit = host->PickTerrainView(raised, direction, out, includeWater);
        if (!hit && groundPlane) {
            constexpr float kGroundPlane[4] = {0.0f, 1.0f, 0.0f, 0.0f};
            hit = SC4GeometryUtilities::RayIntersectsPlane(origin, direction, kGroundPlane, out);
        }
    }
    return hit;
}

// The screen point's eye ray (normalised), picked as above.
bool cSC43DRender::PickTerrain(int x, int y, float* out, bool groundPlane, bool includeWater) {
    IRender3DHost* host = Render3DHost();
    if (!camera_ || !host) return false;
    cS3DVector3 origin, direction;
    if (!GetCamera()->GetEyeRay(cS3DVector2{static_cast<float>(x), static_cast<float>(y)}, origin, direction)) return false;
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (length > 0.0f) { direction.x /= length; direction.y /= length; direction.z /= length; }
    return PickTerrain(&origin.x, &direction.x, out, groundPlane, includeWater);
}

// A pick that always lands somewhere in the city: when the ray misses the terrain (outside the city, or over the edge),
// the part of the ray between its origin and the y = 0 plane is clipped to the city's box (four planes 0.01 inside the
// edges) and the clipped segment is walked: each piece is picked as a segment, the last as a ray, and a hit that lies past
// the piece's end counts only for the last one. The answer keeps the hit's height and takes x / z on the ray at that height.
bool cSC43DRender::PickTerrainAlways(const float* origin, const float* direction, float* out, bool includeWater) {
    IRender3DHost* host = Render3DHost();
    int cellsX = 0, cellsZ = 0;
    if (!host || !host->CityCellCounts(cellsX, cellsZ)) return false;
    if (PickTerrain(origin, direction, out, false, includeWater)) return true;
    if (static_cast<double>(direction[1]) > -9.9999997e-06) return false;   // DOUBLE_00a71068: a ray that does not go down
    struct V4 { float x, y, z, w; };   // cS3DVector4 made from a point: w = 1
    std::vector<V4> points;
    points.push_back({origin[0], origin[1], origin[2], 1.0f});
    const float t = origin[1] / direction[1];
    points.push_back({origin[0] - t * direction[0], origin[1] - direction[1] * t, origin[2] - t * direction[2], 1.0f});
    const float planes[4][4] = {{1.0f, 0.0f, 0.0f, -0.01f},
                                {0.0f, 0.0f, 1.0f, -0.01f},
                                {-1.0f, 0.0f, 0.0f, static_cast<float>(cellsX << 4) - 0.01f},
                                {0.0f, 0.0f, -1.0f, static_cast<float>(cellsZ << 4) - 0.01f}};
    auto side = [](const float* plane, const V4& p) { return p.x * plane[0] + p.y * plane[1] + p.z * plane[2] + p.w * plane[3]; };
    auto project = [](const float* plane, V4& p) {   // onto the plane along its normal (the w term is multiplied by 0)
        const float d = plane[0] * p.x + plane[1] * p.y + plane[2] * p.z + p.w * 0.0f + plane[3];
        p.x -= plane[0] * d; p.y -= plane[1] * d; p.z -= plane[2] * d;
    };
    auto crossing = [](const V4& a, const V4& b, float da, float db) {
        const float f = da / (da - db), g = 1.0f - f;
        return V4{b.x * f + a.x * g, b.y * f + a.y * g, b.z * f + a.z * g, f * b.w + g * a.w};
    };
    for (const float* plane : planes) {
        // Walk the polyline: a front-to-back segment gets its crossing inserted; a point behind the plane is moved onto it,
        // and when the segment comes back to the front its crossing is inserted and this plane is done.
        std::size_t next = 0;
        for (;;) {
            std::size_t i = 0;
            V4 a{}, b{};
            float da = 0.0f, db = 0.0f;
            bool walked = false;
            for (;;) {
                i = next;
                if (points.size() - 1 <= i) { walked = true; break; }
                a = points[i];
                next = i + 1;
                b = points[next];
                da = side(plane, a);
                db = side(plane, b);
                if (da < 0.0f) break;
                if (db < 0.0f) {
                    points.insert(points.begin() + static_cast<std::ptrdiff_t>(i + 1), crossing(a, b, da, db));
                    next = i + 2;
                }
            }
            if (walked) break;
            project(plane, points[i]);
            if (db <= 0.0f) continue;
            points.insert(points.begin() + static_cast<std::ptrdiff_t>(i + 1), crossing(a, b, da, db));
            break;
        }
        if (side(plane, points.back()) < 0.0f) project(plane, points.back());
    }
    for (std::size_t i = 0;; ++i) {
        const bool lastPiece = points.size() - 2 <= i;
        const V4& a = points[i];
        const V4& b = points[i + 1];
        const float delta[4] = {b.x - a.x, b.y - a.y, b.z - a.z, b.w - a.w};
        if (!PickTerrain(&a.x, delta, out, lastPiece, includeWater)) {
            if (lastPiece) return false;
            continue;
        }
        // a hit past the end of an inner piece belongs to a later piece (sfBarrelMinUpwardPitch = 0)
        if (!lastPiece && (b.x - a.x) * (out[0] - b.x) + (b.y - a.y) * (out[1] - b.y) + (b.z - a.z) * (out[2] - b.z) > 0.0f) continue;
        break;
    }
    const float s = (out[1] - origin[1]) / direction[1];
    out[0] = s * direction[0] + origin[0];
    out[2] = s * direction[2] + origin[2];
    return true;
}

bool cSC43DRender::PickTerrainAlways(int x, int y, float* out, bool includeWater) {
    IRender3DHost* host = Render3DHost();
    if (!camera_ || !host) return false;
    cS3DVector3 origin, direction;
    if (!GetCamera()->GetEyeRay(cS3DVector2{static_cast<float>(x), static_cast<float>(y)}, origin, direction)) return false;
    const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (length > 0.0f) { direction.x /= length; direction.y /= length; direction.z /= length; }
    return PickTerrainAlways(&origin.x, &direction.x, out, includeWater);
}
// The screen point's eye ray (not normalised; GetEyeRay's answer is ignored, as in the original), picked below.
bool cSC43DRender::Pick(int x, int y, cISC4OccupantFilter* filter, s3d::cIS3DModelInstance*& out) {   // i386 0x00504220
    if (!camera_) return false;
    cS3DVector3 origin, direction;
    GetCamera()->GetEyeRay(cS3DVector2{static_cast<float>(x), static_cast<float>(y)}, origin, direction);
    return Pick(x, y, &origin.x, &direction.x, filter, out);
}

// Port (built-in mod "simthread"): within 40 pixels, and always so far that a plane or a ship is found by its end.
std::vector<scene::MovingPlace> cSC43DRender::DrawnNear(int x, int y) {
    constexpr float kPixels = 40.0f, kHalfShip = 40.0f;
    const s3d::cS3DCamera* const camera = movers_ && movers_->drawing.places.Count() != 0 ? GetCamera() : nullptr;
    if (!camera) return {};
    cS3DVector3 origin, direction, beside, unused;
    camera->GetEyeRay({static_cast<float>(x), static_cast<float>(y)}, origin, direction);
    camera->GetEyeRay({static_cast<float>(x) + kPixels, static_cast<float>(y)}, beside, unused);
    const float length = std::hypot(direction.x, direction.y, direction.z);
    if (length == 0.0f) return {};
    const float along[3] = {direction.x / length, direction.y / length, direction.z / length};
    return movers_->drawing.DrawnNear(&origin.x, along, std::max(std::hypot(beside.x - origin.x, beside.y - origin.y, beside.z - origin.z), kHalfShip));
}

// render3d.md 11.5 (i386 0x0050c64e): the models of the quad-grid quadrants around the point's container rect (each
// once), the terrain hit as the farthest distance a model may be at, then every candidate the filter lets through is
// asked to hit the ray closer than the distance so far; the last that does is the answer (each hit shortens the
// distance, so it is the closest).
// Port (built-in mod "simthread"): the player clicked on an automaton where it was drawn (platform::ToolEvent::drawn), and it has gone on since,
// perhaps out of these quadrants: it is asked all the same, with the ray moved along to where it is now. Known limit: in a city over wholeCopyMetres
// not one that a far jump has left out of the newest picture since the click (CopyReach).
bool cSC43DRender::Pick(int x, int y, const float* origin, const float* direction, cISC4OccupantFilter* filter,
                        s3d::cIS3DModelInstance*& out) {
    out = nullptr;
    cSC4PickContext context;
    context.origin = cS3DVector3{origin[0], origin[1], origin[2]};
    context.direction = cS3DVector3{direction[0], direction[1], direction[2]};
    context.maxDistance = 3.4028235e38f;
    pickCandidates_.clear();
    SC4RectFloat rect;
    GetViewportRayContainerRect(x, y, rect);
    if (quadGrid_) {
        SC4QuadGridQuadrant* quadrants[6] = {};
        int count = 6;
        quadGrid_->GetQuadrantsOfScreenRect(rect, quadrants, count);
        for (int i = 0; i < count; ++i) {
            for (SC4GridElement* element : quadrants[i]->elements) {
                if (element->flags & 2) continue;
                element->flags |= 2;
                pickCandidates_.push_back(static_cast<SC43DGridElement*>(element));
            }
        }
    }
    const std::vector<scene::MovingPlace>* const drawn = movers_ ? platform::ToolEventQueue().Drawn() : nullptr;
    if (drawn) {
        movers_->ModelsOf(*drawn, [&](s3d::cIS3DModelInstance* model) {
            auto* element = static_cast<SC43DGridElement*>(model->GetCustomData());
            if (!element || (element->flags & 2) != 0) return;
            element->flags |= 2;
            pickCandidates_.push_back(element);
        });
    }
    if (IRender3DHost* host = Render3DHost()) {   // the terrain view (+0x198) slot 4: the ground the ray meets first
        float hit[3] = {};
        const auto distance = [&](const float* from) {
            const float dx = hit[0] - from[0], dy = hit[1] - from[1], dz = hit[2] - from[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        if (host->PickTerrainView(origin, direction, hit, false)) {
            context.maxDistance = distance(origin);
        } else {
            const float raised[3] = {origin[0], origin[1] + 4.0f, origin[2]};
            if (host->PickTerrainView(raised, direction, hit, false)) context.maxDistance = distance(raised);
        }
    }
    bool picked = false;
    for (SC43DGridElement* element : pickCandidates_) {
        s3d::cIS3DModelInstance* model = element->model;
        if (model && (model->GetProperties() & s3d::kModelNotPicked)) model = nullptr;   // port (built-in mod "lotfill")
        bool test = model != nullptr && (filter || !platform::CitySimBeside() || model->GetOwner());   // port: without one it has been taken away, and waits in the queue
        if (test && filter) {   // the model's owner as an occupant (iid 0x26bb767e), then the filter's slot 3
            test = false;
            cIGZUnknown* owner = model->GetOwner();
            void* raw = nullptr;
            if (owner && owner->QueryInterface(kGZIID_cISC4Occupant, &raw) && raw) {
                auto* occupant = static_cast<cISC4Occupant*>(raw);
                test = filter->IsOccupantIncluded(occupant);
                occupant->Release();
            }
        }
        cSC4PickContext ray = context;
        if (const scene::MovingShift since = test && drawn ? movers_->SinceDrawn(model, *drawn) : scene::MovingShift{}; since.moves) {
            const float from[3] = {ray.origin.x, ray.origin.y, ray.origin.z}, along[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
            float at[3], to[3];
            since.Apply(from, at);
            since.Turn(along, to);
            ray.origin = {at[0], at[1], at[2]};
            ray.direction = {to[0], to[1], to[2]};
        }
        const bool hit = test && model->Pick(&ray);
        context.maxDistance = ray.maxDistance;
        if (hit) {
            if (out) out->Release();
            out = model;
            model->AddRef();
            picked = true;
        }
        element->flags = static_cast<std::uint16_t>(element->flags & ~2u);
    }
    return picked;
}

// i386 0x00504d28. The view's centre on the terrain: the mean of the terrain picks at the viewport's centre and 100 pixels to
// each side of it that land above height 1 (a missed pick leaves 0); its reach is the larger of the x / z distances from
// there to the pick under the viewport's bottom-right corner. When no pick lands, the city's border is walked in steps of
// four cells and the border vertex whose projection is inside the viewport and closest to its centre is the centre, with a
// reach of half a zoom-scaled block ((16 << zoom) / 2), or 1 when the border is not on screen either. The visible terrain
// rectangle is the square of the reach around the (unclipped) centre, at least 1 wide, then the centre is clipped into the
// city and the rectangle into [0, city size].
void cSC43DRender::UpdateVisibleTerrainMetrics() {
    IRender3DHost* host = Render3DHost();
    SC4ViewUtilities* view = viewUtilities_;
    if (!view) return;
    constexpr float kMinHeight = 1.0f;   // FLOAT_00a706d8
    const int centreX = viewportWidth_ / 2, centreY = viewportHeight_ / 2;
    static constexpr int kOffsets[5][2] = {{0, 0}, {100, 0}, {0, 100}, {-100, 0}, {0, -100}};
    float sum[3] = {0.0f, 0.0f, 0.0f};
    int hits = 0;
    for (const auto& offset : kOffsets) {
        float point[3] = {0.0f, 0.0f, 0.0f};
        PickTerrain(centreX + offset[0], centreY + offset[1], point, true, false);   // the answer is not checked
        if (kMinHeight < point[1]) {
            ++hits;
            for (int i = 0; i < 3; ++i) sum[i] += point[i];
        }
    }
    float* centre = view->MutableTerrainCenter();
    if (hits == 0) {
        const float viewCentreX = static_cast<float>(viewportWidth_ / 2), viewCentreY = static_cast<float>(viewportHeight_ / 2);
        int cellsX = 0, cellsZ = 0;
        if (host) host->CityCellCounts(cellsX, cellsZ);
        BoundaryIterator border;
        border.SetClipRect(0, 0, cellsX / 4, cellsZ / 4);
        bool found = false;
        float best = 3.4028235e+38f;   // FLOAT_00a70730
        float bestX = 0.0f, bestY = 0.0f, bestZ = 0.0f;
        std::int32_t bx = 0, bz = 0;
        while (border.GetNext(bx, bz)) {
            const float altitude = host ? host->TerrainAltitudeAtVertex(bx * 4, bz * 4) : 0.0f;
            float p[3] = {static_cast<float>(bx << 6), altitude, static_cast<float>(bz << 6)};
            view->ProjectPointToViewportCoordinates(p);
            if (0.0f < p[0] && p[0] < static_cast<float>(viewportWidth_) && 0.0f < p[1] && p[1] < static_cast<float>(viewportHeight_)) {
                const float d = (p[0] - viewCentreX) * (p[0] - viewCentreX) + (p[1] - viewCentreY) * (p[1] - viewCentreY);
                if (d < best) {
                    best = d;
                    bestX = static_cast<float>(bx << 6);
                    bestY = altitude;
                    bestZ = static_cast<float>(bz << 6);
                }
                found = true;
            }
        }
        centre[0] = bestX; centre[1] = bestY; centre[2] = bestZ;
        view->SetTerrainReach(found ? static_cast<float>((16 << (view->Zoom() & 0x1f)) / 2) : 1.0f);
    } else {
        for (int i = 0; i < 3; ++i) centre[i] = sum[i] / static_cast<float>(hits);
        float corner[3] = {0.0f, 0.0f, 0.0f};
        PickTerrain(viewportWidth_, viewportHeight_, corner, true, false);
        float dz = std::fabs(corner[2] - centre[2]), dx = std::fabs(corner[0] - centre[0]);
        if (moderncamera::Tilted()) {
            // Port (built-in mod "moderncamera"): at the table's pitches the two diagonals of the view reach about as far
            // along the city's axes; at a low pitch the other one reaches further, so its corner counts as well.
            float other[3] = {0.0f, 0.0f, 0.0f};
            if (PickTerrain(viewportWidth_, 0, other, true, false)) {
                dz = std::max(dz, std::fabs(other[2] - centre[2]));
                dx = std::max(dx, std::fabs(other[0] - centre[0]));
            }
        }
        view->SetTerrainReach(dz <= dx ? dx : dz);
    }
    const float reach = view->TerrainReach();
    float* rect = view->MutableVisibleTerrainRect();
    rect[0] = centre[0] - reach;
    rect[2] = centre[0] + reach;
    rect[1] = centre[2] - reach;
    rect[3] = centre[2] + reach;
    if (rect[2] <= rect[0]) rect[2] = rect[0] + 1.0f;
    if (rect[3] <= rect[1]) rect[3] = rect[1] + 1.0f;
    view->ClipWorldPositionToCityPosition(centre);
    if (rect[0] < 0.0f) rect[0] = 0.0f;
    if (rect[1] < 0.0f) rect[1] = 0.0f;
    if (citySizeX_ <= rect[2]) rect[2] = citySizeX_;
    if (citySizeZ_ <= rect[3]) rect[3] = citySizeZ_;
    static const bool trace = std::getenv("SC4_VIEWDEBUG") != nullptr;
    if (trace)
        std::fprintf(stderr, "terrain metrics: picks %d centre %.1f,%.1f,%.1f reach %.1f rect %.1f,%.1f..%.1f,%.1f city %.0fx%.0f\n", hits, centre[0],
                     centre[1], centre[2], reach, rect[0], rect[1], rect[2], rect[3], citySizeX_, citySizeZ_);
}

platform::ListenerNeeds::Need cSC43DRender::Needs(cIGZMessage2* message) const {
    const std::uint32_t type = message->GetType();
    const bool zoomed = movers_ && (type == kMsgCameraZoomRotationChanged || type == kMsgCameraZoomRotationDone || type == kMsgCameraMagnificationChanged);
    return zoomed || (statics_ && type == 0x870bc918) ? Need::City : Need::Free;   // the rest is the drawing's own
}

bool cSC43DRender::DoMessage(cIGZMessage2* message) {
    // 0x100762b36 (i386 0x0050be0e). PARTIAL: the camera zoom / rotation, the view translation, the terrain dirty
    // rectangles, the full redraws, the property reload, the city size and the visible terrain metrics (0x26d31ec1 /
    // 0x4a9f2ffe) and the render property change (0xc9f775bb) are ported. The terrain / terrain-view pointers 0x26d31ec1 also hands the draw
    // context are not kept: the native terrain view draws through its own host.
    if (!message) return true;
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    const std::uint32_t type = standard->GetType();
    // Port: these two read the city's size and terrain, for its owner. The first is the load's own: the application posts it, and the first tick of its
    // pump, which has the city as "load", delivers it. The second goes with the city's camera (without the city none is sent: app/CameraMail.h).
    if (type == 0x26d31ec1 || type == 0x4a9f2ffe) platform::AssertCityOwner("the renderer's city init");
    if (type == kCityShutdownMessage && movers_) {
        EndMoverEpoch();
    } else if (type == kCityShutdownMessage && statics_) {   // the mod "modernbase" alone
        EndBase("the city's end");
        statics_->BeginEpoch();
    } else if (type == 0xa6b79601 || type == 0xa6b79602) {
        const auto* oldView = static_cast<const int*>(standard->GetVoid1());   // {zoom, rotation}
        const auto* newView = static_cast<const int*>(standard->GetVoid2());
        if (!oldView || !newView) return true;
        if (movers_ && !platform::OnMainThread()) {   // port: a step or a tick has a new view: the city's part of what follows (ShowStepView)
            const GridLine line(modelChanges_.size());
            if (!modelChanges_.empty()) ProcessModelChangeQueue();
            GridParts::Lap(GridPart::Queue);
            const bool zoomed = type == 0xa6b79602;
            if (zoomed) {
                mail_.Do([taken = CameraZoomRotation{cameraControl_->GetVirtualZoom(), cameraControl_->Rotation()}, look = cameraControl_->Look(), number = ++cityView_](CameraMail& mail, bool) {
                    mail.takenView = taken;
                    if (mail.takenAt == 0.0) mail.takenLook = look;   // the city's own: else TakeViewMail knows where it ends
                    mail.cityView = number;
                });
            }
            if (zoomed ? oldView[0] == newView[0] : oldView[1] == newView[1]) return true;
            const bool flagsSet = RebuildQuadGrid(oldView[0], oldView[1], newView[0], newView[1], zoomed);
            viewUtilities_->BuildDrawFrustumDataFromViewportRect(drawFrustumRect_, drawFrustumRect_ + 2);
            if (zoomed) ReevaluateBackingStoreObjectFlags(flagsSet);
            return true;
        }
        if (type == 0xa6b79601) {   // the rotation changed
            if (oldView[1] != newView[1]) DoViewRotationChange2(oldView[0], oldView[1], newView[0], newView[1]);
            return true;
        }
        viewOffsetX_ = 0;           // the zoom / rotation is done: a pending translated update is dropped
        viewOffsetY_ = 0;
        viewPixelOffsetX_ = 0;
        viewPixelOffsetY_ = 0;
        if (oldView[0] != newView[0]) DoViewZoomChange3(oldView[0], oldView[1], newView[0], newView[1]);
        if (oldView[1] != newView[1] && !modelChanges_.empty()) ProcessModelChangeQueue();
    } else if (type == 0xa6b79612) {   // the camera target moved: the view slides by whole pixels
        DoViewTranslationChange3();
        ++changeCounter_;   // 0x100762c45
    } else if (type == 0xa6b79621) {   // full redraw requests (vslot 0x50 in the i386 build); port: this one is no other look of the city (NoteLook)
        DoFullViewUpdate(kViewUpdateForceFullRedraw);
    } else if (type == 0x6acb92a9) {
        ForceFullRedraw();
    } else if (type == 0x870bc918) {
        // Terrain cells redrawn (cSTETerrain::RedisplayTerrain): data 1 / 2 pack the cell columns / rows (first << 16 | last),
        // data 3 the altitude range (low << 16 | high), data 4 the kind of change; the box goes into the dirty-rectangle
        // queue as kind 3 (i386 0x0050be0e). The cell width is the terrain's (16 in every city).
        constexpr float kCell = 16.0f;
        const auto d1 = static_cast<std::uint32_t>(standard->GetData1()), d2 = static_cast<std::uint32_t>(standard->GetData2());
        const auto d3 = static_cast<std::uint32_t>(standard->GetData3());
        const auto change = static_cast<std::int32_t>(standard->GetData4());
        const float boxMin[3] = {static_cast<float>(d1 >> 16) * kCell, static_cast<float>(d3 >> 16), static_cast<float>(d2 >> 16) * kCell};
        const float boxMax[3] = {static_cast<float>(d1 & 0xffff) * kCell, static_cast<float>(d3 & 0xffff), static_cast<float>(d2 & 0xffff) * kCell};
        const int extra = (static_cast<std::uint32_t>(change - 1) < 2 || change == 3) ? 8 : 0;
        if (viewUtilities_) QueueDirtyRectangleForBox(3, boxMin, boxMax, nullptr, extra);
    } else if (type == 0x26d31ec1) {   // the city is set up: its size, then the view's terrain metrics
        IRender3DHost* host = Render3DHost();
        float sizeX = 0.0f, sizeZ = 0.0f;
        if (host && host->CitySize(sizeX, sizeZ)) {
            citySizeX_ = sizeX;
            citySizeZ_ = sizeZ;
            if (viewUtilities_) viewUtilities_->SetCitySize(sizeX, sizeZ);
            FitContainerToCity(sizeX, sizeZ);
        }
        UpdateVisibleTerrainMetrics();
    } else if (type == 0x4a9f2ffe) {   // the camera changed (zoom or target), once there is a terrain
        IRender3DHost* host = Render3DHost();
        if (host && host->HasTerrain()) UpdateVisibleTerrainMetrics();
    } else if (type == 0xc53d10aa) {
        ReadProperties();
    } else if (type == 0xc9f775bb) {
        // Windows 0x007cb0b0: the render properties changed (Graphic Options, Graphics Rules): partial backing-store
        // copies and the backing store itself follow them at once.
        partialWritesAllowed_ = partialWritesSupported_ && !RendererSettings().DisablePartialRegionWrites();
        UpdateBackingStoreForZoom(drawContext_ ? drawContext_->Zoom() : 0);
        if (base_) base_->zoom = -1;   // port: the blocks were drawn with those before
    } else if (type == 0x8acaa95f) {   // the driver lost its device: the background picture is uploaded again (i386 0x0050c0f6)
        cIGZBuffer* picture = backgroundPicture_;
        if (picture && backgroundTexture_ != 0) {
            picture->AddRef();
            const bool visible = backgroundPictureVisible_;
            SetBackgroundPicture(static_cast<cIGZBuffer*>(nullptr), false);
            SetBackgroundPicture(picture, visible);
            picture->Release();
        }
    }
    return true;
}

}  // namespace sc4
