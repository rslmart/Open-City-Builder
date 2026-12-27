// The region's pictures (sc4/RegionViewThumbnail.h) over a view, a renderer and a stack of data views that keep count: the real
// SC4WriteCityRegionViewThumbnail, with a data view of the player's open. For sc4_appcity_test.
#pragma once
#include <cstdint>
#include <vector>

#include "FakeLighting.h"
#include "FakeRender3D.h"
#include "gz/Buffer.h"
#include "s3d/Camera.h"
#include "sc4/AutoHelpers.h"
#include "sc4/CameraControl.h"
#include "sc4/DrawContext.h"
#include "sc4/ModernCamera.h"
#include "sc4/OccupantFilters2.h"
#include "sc4/RegionViewThumbnail.h"
#include "sc4/RenderProperties.h"
#include "sc4/View3DWin.h"
#include "sc4/ViewUtilities.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/WinMapView.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"

// Linked, not called: the masks return at once without a draw context.
void SC4DrawContext::SetDepthOffset(int) {}
void SC4DrawContext::SetRenderState(const cSC4PackedRenderState&) {}
void SC4DrawContext::SetVertexBuffer(int, std::uint32_t, const void*) {}
void SC4DrawContext::DrawPrimsIndexed(int, int, const std::uint16_t*) {}
void SC4DrawContext::SetModelTransform(const cS3DMatrix4&) {}
void SC4DrawContext::ResetModelViewTransform() {}
void SC4DrawContext::SetModelViewTransformChanged() {}
void SC4DrawContext::SetDefaultRenderStateUnilaterally() {}
void SC4DrawContext::DrawPrims(int, int, int) {}

struct PictureView final : sc4::cISC4View3DWin {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool SetZoomAndRotation(int zoom, int rotation) override { return camera->SetZoomAndRotation(zoom, rotation); }
    void GetCurrentViewFilterInfo(sc4::cSC4ViewFilterInformation& out) override {
        out.filter = filter;
        if (filter) filter->AddRef();
    }
    bool SetCurrentViewFilterInfo(sc4::cSC4ViewFilterInformation& info) override {   // as the model maker hears it: another one is walked for
        if (info.filter == filter) return true;
        if (!held) ++walks;
        if (info.filter) info.filter->AddRef();
        if (filter) filter->Release();
        filter = info.filter;
        return true;
    }
    void GetCurrentViewLevelInfo(sc4::cSC4ViewLevelInformation& out) override { out.level = level; }
    void SetCurrentViewLevelInfo(sc4::cSC4ViewLevelInformation& info) override { level = info.level; }
    sc4::cSC4CameraControl* camera = nullptr;
    cIGZUnknown* filter = nullptr;
    std::uint32_t level = 3;
    int walks = 0;
    bool held = false;
};

struct PictureRender final : FakeRender3D {
    sc4::cSC4CameraControl* GetCameraControl() override { return &camera; }
    cIGZBuffer* GetBackgroundPicture(bool* visible) const override {
        if (visible) *visible = shown;
        return background;
    }
    bool SetBackgroundPicture(cIGZBuffer* buffer, bool visible) override {
        if (buffer) buffer->AddRef();
        if (background) background->Release();
        background = buffer;
        shown = visible;
        return true;
    }
    bool GetBackingStoreEnabled() override { return store; }
    void SetBackingStoreEnabled(bool enable) override { store = enable; }
    mutable sc4::cSC4CameraControl camera;
    cIGZBuffer* background = nullptr;
    bool shown = false, store = true;
};

struct PictureLight final : FakeLighting {
    float GetTimeOfDay() const override { return time; }
    bool SetTimeOfDay(float to) override { return time = to, true; }
    float time = 21.0f;
};

// What the camera asks of the game: no city corners, no messages.
struct PictureCamera final : sc4::ICameraControlHost {
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    cIGZMessage2Standard* CreateMessage() override { return nullptr; }
    bool HasViewUtilities() override { return false; }
    void UpdateViewUtilities(sc4::cSC4CameraControl*) override {}
    void GetCityCornerPosition(int, cS3DVector3& out) override { out = {}; }
    bool PickTerrain(const cS3DVector3&, const cS3DVector3&, cS3DVector3&) override { return false; }
};

// A picture whose bits can be out of reach.
struct PictureBuffer final : cGZBuffer {
    bool Lock(eLockFlags flags) override { return !unlockable && cGZBuffer::Lock(flags); }
    bool unlockable = false;
};

struct PictureScene final : sc4::IRegionViewThumbnailHost {
    // The player's data view comes back when the pictures' base view is popped.
    struct Views final : sc4::cISC4ViewManager {
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        void SetBaseView(std::uint32_t) override {}
        void PushView(std::uint32_t) override { ++depth; }
        void PopView(std::uint32_t view) override {
            --depth;
            sc4::cSC4ViewFilterInformation data{scene->dataView};
            if (view == 0) scene->view.SetCurrentViewFilterInfo(data);
        }
        PictureScene* scene = nullptr;
        int depth = 0;
    } views;
    struct Colors final : sc4::IWinAnimationColorBuffer {
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        cIGZBuffer* CopyColorBuffer(int, int, int, int, cIGZBuffer*) override {
            if (scene->sampling && !scene->reads) return nullptr;
            auto* buffer = new PictureBuffer();
            buffer->AddRef();
            buffer->Init(8, 8, cGZBufferColorType{kBufferColorARGB8888, 0x20});
            if (scene->sampling && scene->badMask && scene->held.size() < 2) {   // the first picture and its mask, held for the count
                buffer->AddRef();
                scene->held.push_back(buffer);
                buffer->unlockable = scene->held.size() == 2;
            }
            return buffer;
        }
        PictureScene* scene = nullptr;
    } colors;

    explicit PictureScene(sc4::cSC4City* city) : city_(city) {
        views.scene = colors.scene = this;
        sc4::SetCameraControlHost(&cameraHost);
        render.camera.Init({512, 0, 512}, new s3d::cS3DCamera());
        render.camera.SetZoomAndRotation(3, 1);
        view.camera = &render.camera;
        dataView->AddRef();
        sc4::cSC4ViewFilterInformation data{dataView};
        view.SetCurrentViewFilterInfo(data);
        view.walks = 0;
        graphics_ = sc4::GetGamePauseServices().graphics;   // the drawing's pause: only the pictures' own asks for it
        sc4::GetGamePauseServices().graphics = [this](bool on) { paused += on ? 1 : -1; };
    }
    ~PictureScene() override {
        sc4::GetGamePauseServices().graphics = graphics_;
        sc4::cSC4ViewFilterInformation none;
        view.SetCurrentViewFilterInfo(none);
        dataView->Release();
        render.SetBackgroundPicture(nullptr, false);
        render.camera.Shutdown();
        sc4::SetCameraControlHost(before_);
        properties->Release();
    }

    // What must be even, or back, whether the city closes or not.
    bool Even() const {
        dataView->AddRef();
        const std::uint32_t refs = dataView->Release();
        return refs == 2 /* ours and the view's */ && heldPumps == 0 && paused == 0 && views.depth == 0 && !view.held && loading == 0 &&
               !properties->BoolValue(0x1c) && light.time == 21.0f && !sampling && render.store && terrainView.IsWaterGlareEnabled() && !sc4::moderncamera::g_state.classicHold && !render.background;
    }

    bool CreateBuffer(cIGZBuffer** out) override {
        *out = new cGZBuffer();
        (*out)->AddRef();
        return true;
    }
    cISC4App* App() override { return heldPumps += view.held, ++pumps, nullptr; }   // no message is pumped under the model hold
    sc4::cSC4City* City() override { return city_; }
    sc4::cISC4View3DWin* View() override { return &view; }
    SC4ViewUtilities* ViewUtilities() override { return &utilities; }
    cISC43DRender* Renderer() override { return &render; }
    void ForceFullRedraw() override {}
    void Draw() override { ++draws, sampled += sampling && !render.store; }
    bool BeginFourSamples(float (&)[4][2]) override { return ++begins, sampling = card; }
    bool ResolveFourSamples() override { return sampling; }
    void EndFourSamples() override { sampling = false; }
    void EndWholeCityModelLoads() override { --loading; }
    void CoverViewWithModels() override { ++covers; }
    void HoldModelViewUpdates(bool hold) override { view.held = hold; }
    sc4::cISC4LightingManager* LightingManager() override { return &light; }
    sc4::cSC4RenderProperties* RenderProperties() override { return properties; }
    sc4::cSTETerrainView3D* TerrainView() override { return &terrainView; }
    sc4::cSTETerrain* Terrain() override { return nullptr; }
    sc4::cISC4ViewManager* ViewManager() override { return &views; }
    cIGZMessageServer2* MessageServer2() override { return nullptr; }
    sc4::IWinAnimationColorBuffer* DriverColorBuffer() override { return &colors; }

    sc4::cSC4City* city_;
    PictureCamera cameraHost;
    PictureView view;
    PictureRender render;
    PictureLight light;
    SC4ViewUtilities utilities;
    sc4::cSTETerrainView3D terrainView{nullptr};
    sc4::cSC4RenderProperties* properties = [] { auto* p = new sc4::cSC4RenderProperties(); p->AddRef(); return p; }();
    cIGZUnknown* dataView = static_cast<sc4::cISC4OccupantFilter*>(new sc4::cSC4RealisticOccupantFilter());   // any that is not the pictures'
    int paused = 0, pumps = 0, heldPumps = 0, draws = 0, covers = 0, loading = 1;   // the whole-city loading that the pictures' begin asks for, still on

    bool card = false, reads = true, sampling = false;   // whether the card has four samples to a pixel and they can be read; they are drawn into
    int begins = 0, sampled = 0;                         // asked for; pictures drawn into them, with the renderer's store off
    bool badMask = false;                                // the first mask of four samples cannot be locked ...
    std::vector<cIGZBuffer*> held;                       // ... and it and its picture, with a count of ours

private:
    sc4::ICameraControlHost* before_ = sc4::CameraControlHost();
    decltype(sc4::GamePauseServices::graphics) graphics_;
};
