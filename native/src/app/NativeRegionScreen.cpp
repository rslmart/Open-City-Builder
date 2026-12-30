#include "gz/GimexFactory.h"
#include "gz/Buffer.h"
#include "app/NativeWinMgr.h"
#include "app/NativeCity.h"
#include "app/NativeEffects.h"
#include "platform/CrashLog.h"
#include "sc4/VisualEffect.h"
#include "app/NativeHeightField.h"
#include "app/NativeSnapshot.h"
#include "app/NativeAudio.h"
#include "app/NativeJobs.h"
#include "app/NativeHugeTiles.h"
#include "rz/cRZFile.h"
#include "app/NativeMods.h"
#include "app/NativeRegionScreen.h"
#include "sc4/cSTETerrain.h"
#include "sc4/SLString.h"
#include "app/NativeKeyboard.h"
#include "gz/WinKeyAcceleratorRes.h"
#include "app/NativeAnimationTicks.h"
#include "sc4/AnimationTickManager.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <string>
#include <vector>

#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

#include "app/NativeBoot.h"
#include "app/NativeUi.h"
#include "dbpf/DBPFReader.h"
#include "lua/ISCLua.h"
#include "gz/RZServices.h"
#include "gz/WinCtrlMgr.h"
#include "gz/WinFont.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/App.h"
#include "sc4/Nation.h"
#include "sc4/RegionCityImages.h"
#include "sc4/RegionalCity.h"
#include "sc4/CellKey.h"
#include "sc4/SaveGame.h"
#include "sc4/SC4UI.h"
#include "sc4/ServiceLocator.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/Exemplar.h"
#include "sc4/LightingManager.h"
#include "sc4/Render3D.h"
#include "sc4/RegionalTerrainView.h"
#include "sc4/TiledScrollingCanvas.h"
#include "sc4/ViewUtilities.h"
#include "sc4/CameraControl.h"
#include "sc4/WinRegion3DView.h"
#include "platform/PerfLog.h"

namespace native {
sc4::cISCPropertyHolder* RenderHighlightProperties();   // NativeRender3DHost.cpp

using namespace sc4;

namespace {

RegionScreenServices g_services;

cISC4Nation* Nation() { return g_services.app ? g_services.app->GetNation() : nullptr; }
cISC4Region* ActiveRegion() {
    cISC4Nation* nation = Nation();
    return nation ? nation->GetActiveRegion() : nullptr;
}
cSC4RegionalCity* Concrete(cISC4RegionalCity* city) { return static_cast<cSC4RegionalCity*>(city); }

// ---- a CPU bitmap as the window system's buffer (the region snapshots) --------------------------------------------------------
class BitmapBuffer final : public IWinBuffer {
public:
    BitmapBuffer() { buffer_ = new cGZBuffer(); buffer_->AddRef(); }
    explicit BitmapBuffer(cGZBuffer* adopted) : buffer_(adopted) {}   // takes the caller's reference
    ~BitmapBuffer() { if (buffer_) buffer_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { if (--refs_ == 0) { delete this; return 0; } return refs_; }
    const cRZRect* GetBounds() const override { return buffer_->GetBufferArea(); }
    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return buffer_->ConvertRGBValueToNative(r, g, b); }
    void NativeToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { buffer_->ConvertNativeValueToRGB(n, r, g, b); }
    void* GetDrawContext() override { return nullptr; }
    // Windows cGZWin::set_fade_state / fade_advance (0x0099caad / 0x0099c026): the fade alpha is the private buffer's shade
    // colour (white, iid 0x86d72b57), which PlotPresent reads back as the blit colour.
    bool SetFadeAlpha(std::uint8_t alpha) override { return buffer_->SetShadeColor(0xff, 0xff, 0xff, alpha); }
    bool GetShadeColor(std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& a) override { return buffer_->GetShadeColor(r, g, b, a); }
    bool Init(int width, int height) override { return buffer_->Init(std::uint32_t(width), std::uint32_t(height), cGZBufferColorType{kBufferColorARGB8888, 32}); }
    bool Fill(std::uint32_t color, const cRZRect& rect) override { return buffer_->Fill(color, rect, nullptr); }
    // The rest of the window-buffer calls go to the bitmap itself, as on the original's one cGZBuffer.
    void Shutdown() override { buffer_->Shutdown(); }
    bool Lock(std::uint32_t flags) override { return buffer_->Lock(static_cast<cIGZBuffer::eLockFlags>(flags)); }
    void Unlock(std::uint32_t flags) override { buffer_->Unlock(static_cast<cIGZBuffer::eLockFlags>(flags)); }
    bool IsReady() override { return buffer_->IsReady(); }
    void SetTransparency(std::uint32_t color) override { buffer_->SetTransparency(color); }
    bool GetTransparency() override { return buffer_->GetTransparency(); }
    bool IsPixelTransparent(int x, int y) override { return buffer_->IsPixelTransparent(std::uint32_t(x), std::uint32_t(y)); }
    bool GetTransparentColor(std::uint32_t& color) override { return buffer_->GetTransparentColor(color); }
    void RemoveTransparency() override { buffer_->RemoveTransparency(); }
    bool Blt(IWinBuffer* source, const cRZRect& sourceRect, const cRZRect& destRect) override {
        cIGZBuffer* from = source ? source->AsGZBuffer() : nullptr;
        return from && buffer_->Blt(from, sourceRect, destRect, nullptr);
    }
    cIGZBuffer* AsGZBuffer() override { return buffer_; }
    gz::IDrawTargetBuffer* AsDrawSource() override { return buffer_; }
    cGZBuffer* Pixels() { return buffer_; }

private:
    int refs_ = 1;
    cGZBuffer* buffer_;
};

// ---- the screen's notification helper (cRZAutoMsg2Notification) --------------------------------------------------------------
class NotificationHelper final : public INotificationHelper {
public:
    void AddMessageTypes(const std::uint32_t* types, int count) override { types_.assign(types, types + count); }
    void AddAllNotifications(cIGZMessageTarget2* target) override {
        if (SL::spMS2) for (std::uint32_t type : types_) SL::spMS2->AddNotification(target, type);
    }
    void RemoveAllNotifications(cIGZMessageTarget2* target) override {
        if (SL::spMS2) for (std::uint32_t type : types_) SL::spMS2->RemoveNotification(target, type);
    }

private:
    std::vector<std::uint32_t> types_;
};

// ---- the region's renderer ---------------------------------------------------------------------------------------------------------
// SL::spGS as the renderer's classes reach it: the screen's buffer and plain CPU buffers (the map tiles).
class GraphicSystem final : public IRender3DGraphicSystem {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }    // static: lives as long as the process
    std::uint32_t Release() override { return 1; }
    bool GetGraphicPorts(void** primary, void** secondary) override { *primary = *secondary = nullptr; return false; }
    cIGZBuffer* GetPrimaryBuffer() override { return g_services.graphics ? g_services.graphics->Primary()->AsGZBuffer() : nullptr; }
    bool CreateBuffer(cIGZBuffer** out) override {
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        *out = buffer;
        return true;
    }
} g_graphicSystem;

// The renderer's host while the region screen is up (cSC43DRender's host is one for every renderer, as SL is in the original):
// the city's answers without a city, and a lighting manager of the region renderer's own (Init makes it, Shutdown deletes it).
struct RegionRender3DHost final : IRender3DHost {
    void RegisterStaticShutdown(bool (*)(void*), void*) override {}
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    sc4::cISCPropertyHolder* RenderPropertyHolder() override { return RenderHighlightProperties(); }
    IS4LightingManager* CreateLightingManager() override {
        auto* manager = new sc4::cSC4LightingManager(nullptr);
        manager->AddRef();
        IS4LightingManager* view = CreateLightingManagerView(manager);   // the view keeps the manager
        lighting_ = manager;
        manager->Release();
        return view;
    }
    IRender3DSettings* Settings() override { return nullptr; }
    sc4::cSC4RenderProperties* RenderProperties() override { return dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties); }
    // The region renderer's lighting manager as SL::spLightingManager (alive while its renderer is: the renderer's view of it holds
    // the reference).
    cIGZUnknown* Lighting() const { return lighting_ ? static_cast<cIGZUnknown*>(static_cast<sc4::cISC4LightingManager*>(lighting_)) : nullptr; }
    sc4::cSC4LightingManager* lighting_ = nullptr;
} g_regionRenderHost;

// The cSC43DRender of one region screen (made by CreateRenderer, let go by Shutdown), and the backdrop's draw call on it.
class Renderer final : public IRegionRenderer, public IRegion3DRenderer {
public:
    // IRegion3DRenderer (cSC4WinRegion3DView holds a reference while it is up)
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }    // static: the renderer object itself is counted below
    std::uint32_t Release() override { return 1; }
    // The window manager's 2-D drawing leaves its clip as the driver viewport: the 3-D pass gets the whole screen back first, as the
    // city view's does (NativeCityView's RendererAdapter::Draw); the backdrop has suspended the 2-D context around this call.
    void DrawRegion3D() override {
        if (!render_) return;
        if (g_services.driver) g_services.driver->SetViewport();
        render_->Draw();
    }

    void Create() {
        Release3D();
        sc4::SetRender3DHost(&g_regionRenderHost);
        SetGraphicSystemService(&g_graphicSystem);
        render_ = new sc4::cSC43DRender();
        render_->AddRef();
    }
    void SetGraphicSystem() override { render_->SetGraphicSystem(&g_graphicSystem); }
    void SetViewportSize(int width, int height) override {
        render_->SetViewportSize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    }
    // StaticSetGDriver sizes the backing store from the driver's viewport, which is the whole screen in the original here; the
    // 2-D windows last left it on one of their own rectangles (as NativeCityView's PrepareCityRenderStack does).
    void SetGDriver() override {
        if (g_services.driver) g_services.driver->SetViewport();
        render_->SetGDriver(g_services.driver);
    }
    void SetCamera(s3d::cS3DCamera* camera) override { render_->SetCamera(camera); }
    void SetCameraControl(cSC4CameraControl* control) override { render_->SetCameraControl(control); }
    void EnableTransparentBackground(bool enable) override { render_->EnableTransparentBackground(enable); }
    void SetMapScaleFactor(int factor) override { render_->SetMapScaleFactor(factor); }
    bool Init() override {
        const bool ok = render_->Init();
        if (std::getenv("SC4_REGIONDEBUG")) std::printf("region: renderer %s\n", ok ? "up" : "FAILED");
        return ok;
    }
    bool AddViewObject(cISC4ViewObject3D* object, int list, std::uint32_t priority) override {
        return render_ && render_->AddViewObject(object, list, priority);
    }
    void Shutdown() override {
        if (!render_) return;
        render_->Shutdown();
        Release3D();
        g_regionRenderHost.lighting_ = nullptr;   // deleted with the renderer's view of it
    }
    void GetScreenOffsets(float& x, float& y) override {
        x = y = 0;
        if (render_) render_->GetShakeOffsets(x, y);
    }
    sc4::cSC43DRender* Render() const { return render_; }

private:
    void Release3D() {
        if (!render_) return;
        sc4::cSC43DRender* render = render_;
        render_ = nullptr;
        const std::uint32_t left = render->Release();
        if (std::getenv("SC4_REGIONDEBUG")) std::printf("region: renderer released, %u references left\n", left);
    }
    sc4::cSC43DRender* render_ = nullptr;
};
Renderer g_renderer;

// The camera control's services on the region screen: messages on SL::spMS2, and SL::spViewUtilities = the region renderer's view
// utilities once the screen published them (the camera then keeps them on its position, as every UpdateCameraPosition does in the
// original). No terrain view on the region screen: nothing to pick.
class RegionCameraHost final : public sc4::ICameraControlHost {
public:
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    cIGZMessage2Standard* CreateMessage() override {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        return message;
    }
    bool HasViewUtilities() override { return View() != nullptr; }
    void UpdateViewUtilities(sc4::cSC4CameraControl* control) override { if (SC4ViewUtilities* view = View()) view->UpdateCameraPosition(control); }
    void GetCityCornerPosition(int corner, cS3DVector3& out) override { if (SC4ViewUtilities* view = View()) view->GetCityCornerPosition(corner, &out.x); }
    bool PickTerrain(const cS3DVector3&, const cS3DVector3&, cS3DVector3&) override { return false; }

private:
    static SC4ViewUtilities* View() {
        sc4::cSC43DRender* render = g_renderer.Render();
        SC4ViewUtilities* view = render ? render->GetViewUtilities() : nullptr;
        return view && SL::spViewUtilities == view ? view : nullptr;
    }
} g_regionCameraHost;
// The animation tick manager (GZCOM 0xa9c73857 / iid 0x86ad10ed): Init / Shutdown / DoAnimationTick (vslots 0x18 / 0x20 / 0x48).
// InitApplicationServices (i386 0x001a114a) creates a NEW manager each time, so the region never inherits the city's pause count
// (cSC4App::PartialCloseCity pauses the animation and nothing resumes it): the city view stopped the shared one in its Shutdown.
class FrameService final : public IRegionFrameService {
public:
    bool Init() override {
        const bool ok = StartAnimationTicks();
        if (std::getenv("SC4_PAUSEDEBUG") && AnimationTickManager())
            std::printf("game pause: region animation ticks start, paused %d\n", int(AnimationTickManager()->IsAnimationSystemPaused()));
        return ok;
    }
    void Shutdown() override { StopAnimationTicks(); }
    void EndFrame() override { TickAnimation(); }
};
// The screen's cSC4EffectsManager (+0x258): native::StartRegionEffects on the region renderer (SL::spRenderer by now).
class EffectsManager final : public IEffectsManager {
public:
    bool Init() override {
        if (!manager_) manager_ = native::StartRegionEffects(g_renderer.Render());
        return true;
    }
    void Shutdown() override {
        native::StopRegionEffects(manager_);
        manager_ = nullptr;
    }
private:
    sc4::cSC4EffectsManager* manager_ = nullptr;
};

// A region view effect (region_airport at a city's airports): the effects manager's visual effect by name, placed by its
// source transform (the view's vslot 0x38) and started / stopped.
class RegionViewEffect final : public sc4::IRegionViewEffect {
public:
    explicit RegionViewEffect(sc4::cSC4VisualEffect* effect) : effect_(effect) {}   // takes the creator's reference
    ~RegionViewEffect() { effect_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ > 0) return refs_;
        delete this;
        return 0;
    }
    void Start(int type) override { effect_->Start(type); }
    void Stop(int type) override { effect_->Stop(type); }
    void SetEffectTransform(const cS3DTransform& transform) override { effect_->SetSourceTransform(transform); }
private:
    sc4::cSC4VisualEffect* effect_;
    std::uint32_t refs_ = 1;
};

// ---- a city, as the screen and the view see it ---------------------------------------------------------------------------------
class CityAdapter final : public IRegionalCity, public IRegionCityView {
public:
    explicit CityAdapter(cISC4RegionalCity* city) : city_(city) { city_->AddRef(); }
    ~CityAdapter() { city_->Release(); }
    // both bases are cIGZUnknown: one shared count
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { if (--refs_ == 0) { delete this; return 0; } return refs_; }
    // IRegionalCity
    int GetPopulation() override { return Concrete(city_)->GetPopulation(); }
    bool IsOccupied() override { return Concrete(city_)->GetEstablished(); }
    void GetSize(int& w, int& h) override { Concrete(city_)->GetCitySize(w, h); }
    void GetName(cRZString& out) override { Concrete(city_)->GetCityName(out); }
    // IRegionCityView
    void GetPosition(int& x, int& z) const override { Concrete(city_)->GetPosition(x, z); }
    int GetPopulation() const override { return Concrete(city_)->GetPopulation(); }
    int GetCommercialJobs() const override { return Concrete(city_)->GetCommercialJobs(); }
    int GetIndustrialJobs() const override { return Concrete(city_)->GetIndustrialJobs(); }
    int GetMayorRating() const override { return Concrete(city_)->GetMayorRating(); }
    int GetDifficultyLevel() const override { return int(Concrete(city_)->GetDifficultyLevel()); }
    void GetCityName(cIGZString& out) const override { Concrete(city_)->GetCityName(out); }
    void GetMayorName(cIGZString& out) const override { Concrete(city_)->GetMayorName(out); }
    bool GetEstablished() const override { return Concrete(city_)->GetEstablished(); }
    double GetBudget() const override { return Concrete(city_)->GetBudget(); }
    int GetTutorialGUID() const override { return Concrete(city_)->GetTutorialGUID(); }
    bool IsTutorial() const override { return Concrete(city_)->IsTutorial(); }
    // cISC4RegionalCity vslot 0x240: the city's airport (0) or seaport (1) points, as the city saved them; untouched when it has none.
    void GetPointsOfInterest(int type, std::vector<RegionalCityPointOfInterest>& out) override {
        std::vector<cISC4RegionalCity::PointOfInterest> points;
        Concrete(city_)->GetPointsOfInterest(static_cast<cISC4RegionalCity::PointOfInterestType>(type), points);
        for (const auto& point : points) out.push_back(RegionalCityPointOfInterest{point.x, point.y, point.z});
        if (std::getenv("SC4_REGIONDEBUG"))
            std::printf("region: city %s has %zu %s point(s), first %.0f,%.0f,%.0f\n", SavePath().c_str(), points.size(),
                        type == 0 ? "airport" : "seaport", points.empty() ? 0.f : points[0].x, points.empty() ? 0.f : points[0].y,
                        points.empty() ? 0.f : points[0].z);
    }
    RegionCityRef* Ref() { return &ref_; }
    std::string SavePath() const { cRZString path; city_->GetCitySaveFilePath(path); return path.ToChar(); }
    void Adopt() { ref_ = static_cast<IRegionalCity*>(this); }
    // Lets go of the adapter's own reference (taken by Adopt); it is freed here unless a caller still counts it.
    void Disown() { ref_ = nullptr; }
    // True when the region no longer holds the city (a closed region, or the cities a re-read replaced): the adapter's
    // reference is the last one.
    bool Stale() const { city_->AddRef(); return city_->Release() == 1; }

private:
    cISC4RegionalCity* city_;
    std::uint32_t refs_ = 0;
    RegionCityRef ref_;
};

// One adapter per regional city, found by its cell. (The region's cells map every cell of a city to the same record.) Never
// destroyed: the adapters of the last region open at exit outlive the region code they would call into.
auto& g_adapters = *new std::map<cISC4RegionalCity*, std::unique_ptr<CityAdapter, void (*)(CityAdapter*)>>();

CityAdapter* AdapterFor(cISC4RegionalCity* city) {
    auto it = g_adapters.find(city);
    if (it != g_adapters.end()) return it->second.get();
    // A city the screen has not seen: the region was (re)read, so the adapters of cities it let go of go with them.
    std::erase_if(g_adapters, [](const auto& entry) { return entry.second->Stale(); });
    auto adapter = std::unique_ptr<CityAdapter, void (*)(CityAdapter*)>(new CityAdapter(city), [](CityAdapter* a) { a->Disown(); });
    CityAdapter* raw = adapter.get();
    raw->Adopt();
    g_adapters.emplace(city, std::move(adapter));
    return raw;
}

// cSC4TutorialRegistry::GetRegionalCity (i386 0x004522ba): the active region's city whose tutorial GUID is `guid` (not for
// -1), else the first whose name holds the GUID as eight hex digits.
CityAdapter* TutorialCityFor(int guid) {
    cISC4Region* region = ActiveRegion();
    if (!region) return nullptr;
    RegionCityList cities;
    region->GetAllCities(cities);
    char hex[16];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(guid));
    for (auto& holder : cities) {
        cISC4RegionalCity* city = holder.get();
        if (!city) continue;
        if (guid != -1 && Concrete(city)->GetTutorialGUID() == guid) return AdapterFor(city);
        cRZString name;
        Concrete(city)->GetCityName(name);
        if (std::strstr(name.ToChar(), hex)) return AdapterFor(city);
    }
    return nullptr;
}

std::int32_t* InactiveTutorials() { return SL::spPreferences ? reinterpret_cast<std::int32_t*>(SL::spPreferences + 0xf34) : nullptr; }

CityAdapter* CityAt(int x, int z) {
    cISC4Region* region = ActiveRegion();
    if (!region) return nullptr;
    cRZAutoRefCount<cISC4RegionalCity>* holder = region->GetCity(x, z);
    return holder && holder->get() ? AdapterFor(holder->get()) : nullptr;
}


class ViewHost final : public sc4::IRegionViewHost {
public:
    // new cSC4TiledScrollingCanvas, then SL::spRenderer vslots 0x100 / 0x108 / 0xa0 (GOG Windows 0x80 / 0x84 / 0x50):
    // AddViewObject(canvas, 0, 1000), RemoveViewObject(canvas), ForceFullRedraw.
    sc4::ITiledScrollingCanvas* CreateTiledScrollingCanvas() override {
        return new sc4::cSC4TiledScrollingCanvas();   // no reference: cSC4WinRegionView::Init takes the one it releases
    }
    void AddRenderLayer(sc4::ITiledScrollingCanvas* canvas) override {
        if (sc4::cSC43DRender* render = g_renderer.Render())
            render->AddViewObject(static_cast<sc4::cSC4TiledScrollingCanvas*>(canvas), 0, 1000);
    }
    void RemoveRenderLayer(sc4::ITiledScrollingCanvas* canvas) override {
        if (sc4::cSC43DRender* render = g_renderer.Render()) render->RemoveViewObject(static_cast<sc4::cSC4TiledScrollingCanvas*>(canvas));
    }
    void InvalidateRenderer() override { if (sc4::cSC43DRender* render = g_renderer.Render()) render->ForceFullRedraw(); }
    int NextActiveTutorialCity() override {   // GetNextActive(region) -> the item's GUID
        sc4::cSC4TutorialRegistry* registry = TutorialRegistry();
        cISC4Region* region = ActiveRegion();
        cIGZString* dir = region ? region->GetDirectoryName() : nullptr;
        if (!registry || !dir) return -1;
        const sc4::cSC4TutorialRegistry::Item* item =
            registry->GetNextActive(dir->ToChar(), [](int guid) { return TutorialCityFor(guid) != nullptr; });
        return item ? item->guid : -1;
    }
    sc4::IRegionCityView* TutorialCity(int guid) override { return TutorialCityFor(guid); }
    bool TutorialItemHidesMayorName(int guid) override {
        sc4::cSC4TutorialRegistry* registry = TutorialRegistry();
        const sc4::cSC4TutorialRegistry::Item* item = registry ? registry->GetItem(guid) : nullptr;
        return item && item->active;
    }
    sc4::IRegionCityView* FindRegionalCity(int, int x, int z) override { return CityAt(x, z); }
    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) override {
        return g_services.createWindowFromScript ? g_services.createWindowFromScript(key, parent, id) : nullptr;
    }
    // The screen's effects manager vslot 0x18 CreateEffect(name, &effect): one reference for the caller.
    bool CreateRegionEffect(const char* name, sc4::IRegionViewEffect** out) override {
        *out = nullptr;
        sc4::cSC4VisualEffect* effect = native::CreateNamedEffect(name);
        if (std::getenv("SC4_FXDEBUG")) std::fprintf(stderr, "region effect %s -> %s\n", name ? name : "", effect ? "made" : "none");
        if (!effect) return false;
        *out = new RegionViewEffect(effect);
        return true;
    }
    // RZ::WCM()'s system font; a host without the control manager service (the Mac viewer) has the font seam.
    cIGZFont* LabelFont(std::uint32_t id) override {
        if (gz::cIGZWinCtrlMgr* controls = RZ::WCM()) {
            gz::IWinFont* font = controls->SystemFont(static_cast<int>(id));
            return font ? font->AsFont() : nullptr;
        }
        gz::IWinFontSource* fonts = gz::WinFontSource();
        gz::IWinFont* font = fonts ? fonts->Font(id) : nullptr;
        return font ? font->AsFont() : nullptr;
    }
    void LabelEllipsis(cIGZString& out) override {
        gz::cIGZWinCtrlMgr* controls = RZ::WCM();
        cIGZString* text = controls ? controls->DefaultText(0x5377be31) : nullptr;
        out.AssignFromCString(text ? text->ToChar() : "...");
    }
    // cSC4WinRegionView::InitSignpost (Windows 0x007b4b80): the empty tile's budget 0x6a9c7718 from the tuning exemplar
    // {6534284a, e7e2c2db, c8e8f6c5} (retail leaves it out: 10000 on both builds). Kept for the process.
    sc4::cISCPropertyHolder* SignpostTuning() override {
        if (!signpostTuning_ && SL::spRM) {
            void* resource = nullptr;
            if (SL::spRM->GetResource(cGZPersistResourceKey{sc4::kRegionViewSignpostTuningType, sc4::kRegionViewSignpostTuningGroup,
                                                            sc4::kRegionViewSignpostTuningInstance},
                                      0xa52160f5, &resource, 0, nullptr) &&
                resource)
                signpostTuning_ = static_cast<sc4::cISCResExemplar*>(resource)->AsISCPropertyHolder();
        }
        return signpostTuning_;
    }
    cIGZWin* ChildWindowForCursorPos(cIGZWin* window, int x, int y) override { return nSC4UI::GetChildWindowForCursorPos(window, x, y); }

private:
    sc4::cISCPropertyHolder* signpostTuning_ = nullptr;
} g_viewHost;

// ---- the region view as the screen's IRegionView ------------------------------------------------------------------------------
class ViewAdapter final : public IRegionView {
public:
    ViewAdapter() {
        view_ = new sc4::cSC4WinRegionView(g_services.graphics ? static_cast<cIGZWinMgr*>(mgr()) : nullptr);
        view_->AddRef();
    }
    ~ViewAdapter() override {
        for (sc4::cSC4RegionViewCity* city : mirrors_) delete city;
        view_->Release();
    }
    static cIGZWinMgr* mgr();

    // The view's record of a city borrows the copy's buffers: the prepared picture (its alpha = the mask), the second picture,
    // the three span lists and the label anchor (RecalculateImagesFromCitySnapshots' results).
    void AddCity(const RegionViewCity& city) override {
        auto* mirror = new sc4::cSC4RegionViewCity();
        mirror->left = city.left; mirror->top = city.top; mirror->x = city.x; mirror->z = city.z;
        mirror->mapX = city.mapX; mirror->mapY = city.mapY; mirror->size = city.size;
        auto copy = std::make_unique<RegionViewCity>(city);   // the copy holds its own references to the pictures
        Mirror(*copy, *mirror);
        mirrors_.push_back(mirror);
        copies_.push_back(std::move(copy));
        view_->AddCity(mirror);
    }
    void UpdateCity(RegionViewCity* city) override {
        if (auto* m = MirrorOf(city->x, city->z)) {
            if (RegionViewCity* copy = CopyOf(m); copy == city) Mirror(*copy, *m);   // the screen re-prepared the copy (delete city)
            view_->UpdateCity(m);
        }
    }
    void SetScrollPos(int x, int y) override { view_->SetScrollPos(x, y); }
    RegionViewCity* GetCityAtPoint(int x, int y) override { return CopyOf(view_->GetCityAtPoint(x, y)); }
    RegionViewCity* GetSelectedCity() override { return CopyOf(view_->GetSelectedCity()); }
    void ClearSelection() override { view_->ClearSelection(); }
    void SetSignpostMode(bool mode, bool second) override { view_->SetSignpostMode(mode, second); }
    void EnableLabels(bool labels, bool second) override { view_->EnableLabels(labels, second); }
    void EnableGrid(bool on) override { view_->EnableGrid(on); }
    void EnableTutorialArrow(bool on) override { view_->EnableTutorialArrow(on); }
    void SetMapMode(int mode) override { view_->SetMapMode(mode); }
    void SelectCity(int x, int y) override { view_->SelectCity(x, y); }
    void GetRegionPlayfieldRect(RegionViewCity* city, cRZRect& out) override { if (auto* m = MirrorOf(city->x, city->z)) view_->GetRegionPlayfieldRect(*m, out); }
    void SetSignpostType(std::uint32_t type, std::uint32_t sub) override { view_->SetSignpostType(type, sub); }
    cIGZWin* SelectedSignpost() override {
        sc4::cSC4RegionViewCity* city = view_->GetSelectedCity();
        return city ? city->signpost : nullptr;
    }
    void SetScrollIndicator(bool on) override { view_->SetScrollIndicator(on); }
    void SetRegionIndex(int index) override { view_->SetRegionIndex(index); }
    void SetLabelColours(std::uint32_t a, std::uint32_t b) override { view_->SetLabelColours(a, b); }
    cIGZWin* AsWindow() override { return static_cast<cIGZWin*>(static_cast<cGZWin*>(view_)); }

private:
    static void Mirror(const RegionViewCity& city, sc4::cSC4RegionViewCity& mirror) {
        mirror.image = city.snapshot ? static_cast<BitmapBuffer*>(city.snapshot.get())->Pixels() : nullptr;
        mirror.imageSmall = city.snapshotSmall ? static_cast<BitmapBuffer*>(city.snapshotSmall)->Pixels() : nullptr;
        mirror.mask = nullptr;   // moved into the picture's alpha
        mirror.hitSpans = city.spans0;
        mirror.gridSpans = city.spans10;
        mirror.selectSpans = city.spans8;
        mirror.centerX = city.centerX;
        mirror.centerY = city.centerY;
    }
    sc4::cSC4RegionViewCity* MirrorOf(int x, int z) {
        for (sc4::cSC4RegionViewCity* m : mirrors_) if (m->x == x && m->z == z) return m;
        return nullptr;
    }
    RegionViewCity* CopyOf(sc4::cSC4RegionViewCity* m) {
        if (!m) return nullptr;
        for (auto& c : copies_) if (c->x == m->x && c->z == m->z) return c.get();
        return nullptr;
    }
    sc4::cSC4WinRegionView* view_;
    std::vector<sc4::cSC4RegionViewCity*> mirrors_;
    std::vector<std::unique_ptr<RegionViewCity>> copies_;
};

// ---- the screen's host --------------------------------------------------------------------------------------------------------------
class ScreenHost final : public IRegionScreenHost {
public:
    cIGZMessageServer2* MessageServer2() override { return SL::spMS2; }
    cIGZCommandServer* CommandServer() override { return native::GameCommandServer(); }   // the region keys' commands
    std::uint8_t* Preferences() override { return g_services.app->GetPreferences(); }
    void SavePreferences() override { g_services.app->SavePreferences(); }
    int DoubleClickTimeMs() override { gz::cIGZWinCtrlMgr* wcm = RZ::WCM(); return wcm ? static_cast<int>(wcm->GetDoubleClickTimeMilliseconds()) : 500; }   // RZ::WCM() [40]
    void PlayUiSound(std::uint32_t soundId) override { PostSoundSystemEvent(1, soundId); }
    cIGZUnknown* GraphicSystemObject() override { return nullptr; }
    void SetTerrainMap(cSC4RegionalTerrainMap* map) override { sc4::SetRegionalTerrainMapService(map); }
    // SL::spViewUtilities / spLightingManager / spRenderer = the region renderer's (GOG Windows 0x007ad0c5..0x007ad0e5); the
    // backdrop window reads SL::spRenderer when it is made, next.
    void SetViewUtilities(IRegionRenderer*) override {
        sc4::cSC43DRender* render = g_renderer.Render();
        if (!render) return;
        SL::spRenderer = static_cast<cIGZUnknown*>(static_cast<cISC43DRender*>(render));
        SL::spViewUtilities = render->GetViewUtilities();
        if (render->GetLightingManager()) SL::spLightingManager = g_regionRenderHost.Lighting();
        sc4::SetWinRegion3DRendererService(&g_renderer);
    }
    void ClearEffectsManagerGlobal() override {}   // StopRegionEffects clears SL::spEffectsManager with the manager
    void ClearViewGlobals() override {
        sc4::cSC43DRender* render = g_renderer.Render();
        if (render && SL::spRenderer == static_cast<cIGZUnknown*>(static_cast<cISC43DRender*>(render))) SL::spRenderer = nullptr;
        if (render && SL::spViewUtilities == render->GetViewUtilities()) SL::spViewUtilities = nullptr;
        if (SL::spLightingManager && SL::spLightingManager == g_regionRenderHost.Lighting()) SL::spLightingManager = nullptr;
        if (sc4::WinRegion3DRendererService() == &g_renderer) sc4::SetWinRegion3DRendererService(nullptr);
    }
    void ClearTerrainMapGlobal() override { sc4::SetRegionalTerrainMapService(nullptr); }
    void FlushResources() override { if (SL::spRM) SL::spRM->ForceGarbageCollection(); }   // SL::spRM [43] ForceGarbageCollection
    IRegionRenderer* CreateRenderer() override {
        g_renderer.Create();
        return &g_renderer;
    }
    void InstallCameraControlHost() override { sc4::SetCameraControlHost(&g_regionCameraHost); }
    IRegionFrameService* CreateFrameService() override { return &frame_; }
    IEffectsManager* CreateEffectsManager() override { return &effects_; }
    cIGZWinKeyAccelerator* CreateKeyAccelerator() override { return native::CreateGameKeyAccelerator(gz::kKeyAcceleratorRegionView); }
    INotificationHelper* CreateNotificationHelper() override { return &notifications_; }
    cIGZMessage2Standard* CreateStandardMessage() override { auto* m = new cRZMessage2Standard(); m->AddRef(); return m; }
    void PostEngineMessage(std::uint32_t type) override {
        if (!SL::spMS2) return;
        cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
        message->SetType(type);
        SL::spMS2->MessagePost(message.get(), false);
    }

    int RegionCount() override { return Nation() ? int(Nation()->GetRegionCount()) : 0; }
    int CurrentRegionIndex() override { return Nation() ? Nation()->GetActiveRegionIndex() : 0; }
    // cSC4WinRegionScreen::Init: nation vslot 0x18 GetRegionCount (its answer unused), then 0x28
    // GetIndexOfCurrentRegionSettingInPreferences: the region the saved view position belongs to (the screen restores the
    // view when it is the current one).
    void UpdateRegionViewState() override { if (cISC4Nation* nation = Nation()) nation->GetRegionCount(); }
    bool PreviousRegionIndex(int& index) override {
        cISC4Nation* nation = Nation();
        return nation && nation->GetIndexOfCurrentRegionSettingInPreferences(index);
    }
    void SelectRegion(int index) override {
        if (!Nation()) return;
        Nation()->SetActiveRegion(std::uint32_t(index));
        native::LogActiveRegion();
    }
    // cSC4NewRegionDialog's nation: the regions' names; a new region (AddNewRegion, then the region's Init,
    // SetBaseTerrainType and Shutdown, as GZOnOK does)
    struct NewRegion final : sc4::INewRegionNation {
        std::vector<std::string> RegionNames() override {
            std::vector<std::string> names;
            cISC4Nation* nation = Nation();
            for (std::uint32_t i = 0; nation && i < nation->GetRegionCount(); ++i) {
                cISC4Region* region = nation->GetRegion(i);
                cIGZString* name = region ? region->GetName() : nullptr;
                names.emplace_back(name ? name->ToChar() : "");
            }
            return names;
        }
        int AddNewRegion(const cIGZString& name, std::uint32_t baseTerrainType, int hugeSide) override {
            cISC4Nation* nation = Nation();
            if (!nation) return -1;
            const std::uint32_t index = nation->AddNewRegion(name);
            cISC4Region* region = nation->GetRegion(index);
            // port (phase 14): every tile 512x512, painted over the region's config.bmp before the region reads it
            if (region && hugeSide) native::MakeHugeTileRegion(RegionDirectoryOf(region), hugeSide);
            if (region) {
                region->Init();
                region->SetBaseTerrainType(static_cast<cISC4Region::eBaseTerrainType>(baseTerrainType));
                region->Shutdown();
            }
            return static_cast<int>(index);
        }
        void NotifyNameInUse() override {
            nSC4UI::GenericNotificationDialog(sc4::cSLString(0x6a231eaa, 0x4a78b7e8, true), sc4::cSLString(0x6a231eaa, 0x8a78b80e, true));
        }
    } newRegion_;
    sc4::INewRegionNation* NewRegionNation() override { return Nation() ? &newRegion_ : nullptr; }
    const char* RegionNameAt(int index) override {
        cISC4Region* region = Nation() ? Nation()->GetRegion(std::uint32_t(index)) : nullptr;
        cIGZString* name = region ? region->GetName() : nullptr;
        return name ? name->ToChar() : nullptr;
    }
    const char* RegionName() override { return RegionNameAt(CurrentRegionIndex()); }
    // cISC4App::RequestGoToRegionView(false): the region screen is destroyed and rebuilt for the active region. The
    // region screen's own button calls this, so the rebuild waits for the end of the frame.
    bool ReloadRegion() override {
        static int pending = -1;
        if (pending >= 0) return true;
        pending = RegisterFrameSwap([] {
            UnregisterFrameSwap(pending);
            pending = -1;
            // RequestGoToRegionView(false) with no city open: destroy the current screen, make a region screen. The app's own
            // screen hooks are only installed with a city, so the nation host's (the app window's) do it here.
            if (::INationHost* nation = ::NationHost()) {
                nation->DestroyCurrentScreen();
                nation->CreateRegionScreen();
            }
        });
        return true;
    }
    void RequestQuitFromRegion(bool ask) override { if (cSC4App* app = BootApplication()) app->RequestQuitFromRegion(ask); }
    void RequestQuit(bool a, bool b) override { if (cSC4App* app = BootApplication()) app->RequestQuit(a, b); }
    // The desktop's own opener through SDL (xdg-open on Linux: the portal / the default browser; ShellExecute on Windows;
    // NSWorkspace on macOS).
    bool ViewExternalWebBrowser(const cRZString& url) override { return url.Strlen() > 0 && SDL_OpenURL(url.ToChar()); }
    void DeleteRegion(int index) override { if (Nation() && index >= 0) Nation()->DeleteRegion(std::uint32_t(index)); }
    bool RegionCellBounds(int& left, int& top, int& right, int& bottom) override {
        cISC4Region* region = ActiveRegion();
        if (!region) return false;
        sc4::SC4RectT<int> rect;
        region->GetBoundingRect(rect);
        left = rect.x0; top = rect.z0; right = rect.x1; bottom = rect.z1;
        return true;
    }
    // SetCitySnapshotsToDefault i386 0x001a216e: the active region's base terrain type picks the default city pictures (1 = the
    // second set).
    int CitySnapshotSet() override {
        cISC4Region* region = ActiveRegion();
        return region ? static_cast<int>(region->GetBaseTerrainType()) : 0;
    }
    void CityLocations(std::vector<cISC4Region::cLocation>& out) override {
        if (cISC4Region* region = ActiveRegion()) region->GetCityLocations(out);
    }
    RegionCityRef* FindCity(int x, int z) override { CityAdapter* adapter = CityAt(x, z); return adapter ? adapter->Ref() : nullptr; }
    // cSC4WinRegionScreen::GetOrCreateRegionalCity (i386 0x0019f368): the region's city at the tile, else (when asked) a new
    // regional city made there: Init, square of (1 << size) cells, the tile's position, the localized "New City" name
    // (0x6a231eaa, 0xaa738c4e), inserted into the region (vslot 0x30), then looked up again.
    RegionCityRef* FindOrCreateCity(const RegionViewCity& city, bool create) override {
        if (RegionCityRef* found = FindCity(city.x, city.z)) return found;
        cISC4Region* region = ActiveRegion();
        auto& services = sc4::GetSaveGameServices();
        if (!create || !region || !services.createRegionalCity) return nullptr;
        if (city.size >= 4 && !GiantCitiesOn()) return nullptr;   // a 1024-cell tile (read with the mod on or off) is made a city only with the mod on
        cISC4RegionalCity* made = services.createRegionalCity();   // one reference
        if (!made) return nullptr;
        made->Init();
        cSC4RegionalCity* concrete = Concrete(made);
        const int side = 1 << (city.size & 0x1f);
        concrete->SetCitySize(side, side);
        concrete->SetPosition(city.x, city.z, false);
        cRZString name;
        if (!LoadLocalizedString(0x6a231eaa, 0xaa738c4e, name)) name = cRZString("New City");
        concrete->SetCityName(name);
        region->InsertCity(made);
        made->Release();
        return FindCity(city.x, city.z);
    }
    void DeleteCity(const RegionViewCity& city) override {
        cISC4Region* region = ActiveRegion();
        cRZAutoRefCount<cISC4RegionalCity>* holder = region ? region->GetCity(city.x, city.z) : nullptr;
        cISC4RegionalCity* object = holder ? holder->get() : nullptr;
        if (!object) return;
        region->DeleteCity(holder);   // the holder dangles from here (the region freed it)
        g_adapters.erase(object);     // the screen's adapter of the deleted city lets go of it
    }
    // The import-city dialog's sources (i386 cSC4ImportCityDialog::GZOnAttach 0x002ec39c): every region's cities, the regions other
    // than the active one Init'ed around GetAllCities, then the cities of the nation's download folder ("Downloads", string
    // 0x2a8f9a7d) with their file paths.
    std::vector<ImportCityGroup> ImportCityGroups() override {
        std::vector<ImportCityGroup> groups;
        cISC4Nation* nation = Nation();
        if (!nation) return groups;
        cISC4Region* active = nation->GetActiveRegion();
        auto describe = [](cISC4RegionalCity* city, bool withPath) {
            ImportCitySource source;
            auto* concrete = Concrete(city);
            cRZString text;
            concrete->GetCityName(text);
            source.name.assign(text.ToChar(), text.Strlen());
            concrete->GetPosition(source.x, source.z);
            concrete->GetCitySize(source.width, source.height);
            if (withPath) {
                cRZString path;
                concrete->GetCitySaveFilePath(path);
                source.path.assign(path.ToChar(), path.Strlen());
            }
            return source;
        };
        for (std::uint32_t i = 0; i < nation->GetRegionCount(); ++i) {
            cISC4Region* region = nation->GetRegion(i);
            if (!region) continue;
            if (region != active) region->Init();
            RegionCityList cities;
            region->GetAllCities(cities);
            ImportCityGroup group;
            if (cIGZString* name = region->GetName()) group.name.assign(name->ToChar(), name->Strlen());
            group.regionIndex = static_cast<int>(i);
            for (auto& city : cities)
                if (city.get()) group.cities.push_back(describe(city.get(), false));
            groups.push_back(std::move(group));
            if (region != active) region->Shutdown();
        }
        cRZString downloads;
        if (!LoadLocalizedString(0x6a231eaa, 0x2a8f9a7d, downloads)) downloads = cRZString("Downloads");
        ImportCityGroup group;
        group.name.assign(downloads.ToChar(), downloads.Strlen());
        if (cRZString* directory = nation->GetRegionDownloadDirectory()) {
            RegionCityList cities;
            cSC4Region::LoadCitiesFromDirectory(cities, *directory);
            for (auto& city : cities)
                if (city.get()) group.cities.push_back(describe(city.get(), true));
        }
        groups.push_back(std::move(group));
        return groups;
    }
    // i386 GZOnCommand 0x4a560002 after the dialog: MoveCity from the chosen region, or the city read from its file.
    bool ImportCity(const ImportCityChoice& choice, int toX, int toZ) override {
        cISC4Nation* nation = Nation();
        cISC4Region* active = nation ? nation->GetActiveRegion() : nullptr;
        if (!active) return false;
        if (choice.path.empty()) {
            cISC4Region* source = nation->GetRegion(static_cast<std::uint32_t>(choice.regionIndex));
            if (!source) return false;
            if (source != active) source->Init();
            cRZAutoRefCount<cISC4RegionalCity>* holder = source->GetCity(choice.x, choice.z);
            return holder && holder->get() && active->MoveCity(source, holder->get(), toX, toZ);
        }
        cISC4RegionalCity* city = nullptr;
        const cRZString path(choice.path.c_str());
        IRegionHost* regionHost = RegionHost();   // SC4ReadRegionalCity
        if (!regionHost || !regionHost->ReadRegionalCity(path, &city) || !city) return false;
        Concrete(city)->SetCitySaveFilePath(path);
        const bool moved = active->MoveCity(nullptr, city, toX, toZ);
        city->Release();
        return moved;
    }
    void CreateSnapshotTaker(cIGZWin* parent) override { native::CreateSnapshotTaker(parent, 1); }
    void ShowSnapshotAlbum(cIGZWin* parent) override { native::ShowRegionSnapshotAlbum(parent); }
    // MakeWholeRegion (i386 0x001a3f1c): the dialog, the 8-bit picture (cSLBuffer(path, 2, 0)), the error box and the
    // per-city step.
    bool RunLoadHeightFieldDialog(cRZString& path) override { return native::RunLoadHeightFieldDialog(path); }
    bool LoadHeightFieldBitmap(const cRZString& path, int& width, int& height) override {
        ReleaseHeightFieldBitmap();
        auto* factory = new cGZGimexFactory();
        factory->AddRef();
        const bool loaded = factory->LoadFromFile(path, &heightBitmap_, 2);
        factory->Release();
        if (!loaded || !heightBitmap_) return false;
        const cRZRect* area = heightBitmap_->GetBufferArea();
        width = area->right - area->left;
        height = area->bottom - area->top;
        return true;
    }
    void ReleaseHeightFieldBitmap() override {
        if (heightBitmap_) heightBitmap_->Release();
        heightBitmap_ = nullptr;
    }
    void ShowMessageBox(const cRZString& text, const cRZString& title) override {
        if (WinMgr* manager = ActiveWinMgr()) manager->GZMsgBox(text, title, 0, true, 0);
    }
    bool NewCityFromHeightField(RegionCityRef* ref, int left, int top, int size) override {
        auto* adapter = ref ? dynamic_cast<CityAdapter*>(ref->get()) : nullptr;
        cISC4Region* region = ActiveRegion();
        if (!adapter || !region || !heightBitmap_ || !g_services.app || size <= 0) return false;
        int x = 0, z = 0;
        adapter->GetPosition(x, z);
        cRZAutoRefCount<cISC4RegionalCity>* holder = region->GetCity(x, z);
        if (!holder || !holder->get()) return false;
        // The tile's square of the picture, pixel for pixel (i386 0x001a4441: a (size x size) 8-bit buffer, GetPixel / SetPixel).
        auto* square = new cGZBuffer();
        square->AddRef();
        bool made = false;
        if (square->Init(static_cast<std::uint32_t>(size), static_cast<std::uint32_t>(size), cGZBufferColorType{2, 8}) &&
            heightBitmap_->Lock(static_cast<cIGZBuffer::eLockFlags>(0x800))) {
            if (square->Lock(static_cast<cIGZBuffer::eLockFlags>(0x8080))) {
                for (int i = 0; i < size; ++i)
                    for (int j = 0; j < size; ++j)
                        square->SetPixel(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j),
                                         heightBitmap_->GetPixel(static_cast<std::uint32_t>(left + i), static_cast<std::uint32_t>(top + j)));
                square->Unlock(static_cast<cIGZBuffer::eLockFlags>(0x8080));
            }
            heightBitmap_->Unlock(static_cast<cIGZBuffer::eLockFlags>(0x800));
            made = native::NewRegionCityFromHeightField(*g_services.app, holder, square);
        }
        square->Release();
        return made;
    }
    // cISC4App [13] LoadCity(name, city): the port's app loads a regional city by its save path, as LaunchCityFromRegion does; a
    // tile without one is left to that call, which follows (a combined tile that cannot open says so once)
    bool LaunchRegionCityByName(const cRZString&, RegionCityRef* city) override {
        auto* adapter = city ? dynamic_cast<CityAdapter*>(city->get()) : nullptr;
        damagedSave_.clear();
        return adapter && !adapter->SavePath().empty() && LaunchCityFromRegion(city) != 0;
    }
    std::string damagedSave_;   // the player has been told: the call that follows does not load it again
    cIGZBuffer* heightBitmap_ = nullptr;   // MakeWholeRegion's picture while it runs
    // cISC4App [39] GetNewCitySpecification() +0x200 = 0: no height picture for the next new city
    void ClearRegionViewSlot() override { if (cSC4App* app = BootApplication()) app->SetNewCityHeightImage(nullptr); }
    std::uint32_t LaunchCityFromRegion(RegionCityRef* ref) override {
        auto* adapter = ref ? dynamic_cast<CityAdapter*>(ref->get()) : nullptr;
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "launch city adapter=%p\n", (void*)adapter);
        if (!adapter || !g_services.loadCity) return 0;
        const std::string path = adapter->SavePath();
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "launch city path \"%s\"\n", path.c_str());
        int x = 0, z = 0;
        adapter->GetPosition(x, z);
        cISC4Region* region = ActiveRegion();
        if (path.empty()) {   // no city file yet: a new city on the tile
            if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "launch city: new city at %d,%d\n", x, z);
            // port (phase 14): a combined tile's first city takes the four tiles' terrain (cSTETerrain::Create)
            std::vector<cIGZPersistDBSegment*> parts;
            native::HugeTileParts saves;
            int tilesX = 0, tilesZ = 0;
            adapter->GetSize(tilesX, tilesZ);
            if (tilesX >= 8 && g_services.app && native::ReadHugeTileParts(ActiveRegionDirectory(), x, z, tilesX, saves)) {
                if (!OpenParts(saves, tilesX, parts)) return 0;
                g_services.app->SetNewCityCombinedParts(parts);
            }
            const bool made = region && g_services.newCity && g_services.newCity(region->GetCity(x, z));
            if (g_services.app) g_services.app->SetNewCityCombinedParts({});
            CloseParts(parts);
            return made ? 1 : 0;
        }
        if (path == std::exchange(damagedSave_, {})) return 0;
        if (g_services.loadCity(path, region ? region->GetCity(x, z) : nullptr)) return 1;
        if (!sc4::CityLoadFault().empty()) {
            damagedSave_ = path;
            nSC4UI::GenericNotificationDialog(cRZString("Damaged  Save"), cRZString((std::filesystem::path(path).stem().string() +
                "  cannot  be  opened:  its  save  is  damaged  (" + sc4::CityLoadFault() + ").  The  file  was  left  as  it  is.").c_str()));
        }
        return 0;
    }
    void QuitToRegionSelect(bool ask) override { if (cSC4App* app = BootApplication()) app->RequestQuitFromRegion(ask); }   // cISC4App [11]

    IRegionView* CreateRegionView() override { return new ViewAdapter(); }
    IWinBuffer* LoadRegionScreenSnapshot(std::uint32_t instance) override {
        cGZBuffer* image = g_services.loadBitmap ? g_services.loadBitmap(0x6a1eed2c, instance) : nullptr;
        return image ? new BitmapBuffer(image) : nullptr;
    }
    IWinBuffer* CreateBlankDisplayBuffer() override { return new BitmapBuffer(); }
    IWinBuffer* ScaleRegionScreenBuffer(IWinBuffer* source, int factor) override {
        auto* from = dynamic_cast<BitmapBuffer*>(source);
        if (!from || factor < 1) return nullptr;
        cGZBuffer* pixels = from->Pixels();
        const cRZRect* area = pixels->GetBufferArea();
        const int width = area->right - area->left, height = area->bottom - area->top;
        if (width <= 0 || height <= 0) return nullptr;
        auto* scaled = new BitmapBuffer();
        if (!scaled->Pixels()->Init(std::uint32_t(width * factor), std::uint32_t(height * factor), pixels->GetColorType())) {
            scaled->Release();
            return nullptr;
        }
        for (int y = 0; y < height * factor; ++y)
            for (int x = 0; x < width * factor; ++x)
                scaled->Pixels()->SetPixel(std::uint32_t(x), std::uint32_t(y), pixels->GetPixel(std::uint32_t(x / factor), std::uint32_t(y / factor)));
        return scaled;
    }
    bool HugeCitiesOn() override { return native::BuiltinModOn("hugecities"); }
    bool GiantCitiesOn() override { return native::BuiltinModOn("giantcities"); }
    // Combine / Split (phase 14, app/NativeHugeTiles.h): the region shut down around the file changes and read again, as MoveCity.
    bool TileUndeveloped(int x, int z) override {
        cISC4Region* region = ActiveRegion();
        cRZAutoRefCount<cISC4RegionalCity>* holder = region ? region->GetCity(x, z) : nullptr;
        if (!holder || !holder->get()) return true;
        int atX = 0, atZ = 0;
        Concrete(holder->get())->GetPosition(atX, atZ);
        return atX == x && atZ == z && !Concrete(holder->get())->GetEstablished();
    }
    // The four saves of a combined tile of `side` region cells, opened for their terrain (nullptr for a tile that never had one;
    // CloseParts after). False, and the player told, when a save is there but its terrain cannot be read.
    static bool OpenParts(const native::HugeTileParts& saves, int side, std::vector<cIGZPersistDBSegment*>& parts) {
        bool ok = !saves.damaged;
        const std::uint32_t cells = std::uint32_t(side) * 32;   // a part's side: half of the tile's, 64 cells to a region cell
        std::vector<float> altitudes;
        std::int32_t type = 0;
        for (const std::string& save : saves.saves) {
            if (!ok) break;
            parts.push_back(save.empty() ? nullptr : sc4::SC4OpenSaveGame(cRZString(save.c_str()), false, true));
            ok = save.empty() || (parts.back() && sc4::cSTETerrain::ReadPart(parts.back(), cells, cells, altitudes, type));
        }
        if (ok) return true;
        CloseParts(parts);
        return Refuse(side, "One  of  the  four  saves  this  tile  is  made  from  cannot  be  read.  Nothing  was  changed.");
    }
    static bool Refuse(int side, const std::string& text) {
        nSC4UI::GenericNotificationDialog(cRZString(side == 8 ? "512x512 City" : "1024x1024 City"), cRZString(text.c_str()));
        return false;
    }
    static void CloseParts(std::vector<cIGZPersistDBSegment*>& parts) {
        for (cIGZPersistDBSegment* segment : parts)
            if (segment) sc4::SC4CloseSaveGame(segment);
        parts.clear();
    }
    bool CombineTiles(int x, int z, int side) override {
        cISC4Region* region = ActiveRegion();
        const std::string directory = ActiveRegionDirectory();
        if (!region || directory.empty()) return false;
        const std::string unreadable = region->UnreadableSave().ToChar();
        if (!unreadable.empty())   // it would be left behind, its tile taken for an empty one
            return Refuse(side, "A  save  in  this  region's  folder  cannot  be  read  and  may  be  one  of  these  tiles.  Move  it  out  of  the  folder  first:  " +
                                    unreadable.substr(unreadable.find_last_of("/\\") + 1));
        native::HugeTileParts parts, inner;
        for (int i = 0; i < 4; ++i) {
            const int partX = x + (i & 1) * side / 2, partZ = z + (i >> 1) * side / 2;
            cRZAutoRefCount<cISC4RegionalCity>* holder = region->GetCity(partX, partZ);
            cRZString path;
            if (holder && holder->get()) Concrete(holder->get())->GetCitySaveFilePath(path);
            if (path.Strlen() != 0 && cRZFile::FileExists(path)) parts.saves[std::size_t(i)] = path.ToChar();
            else if (side == 16 && native::ReadHugeTileParts(directory, partX, partZ, 8, inner))   // its land is in those saves only
                return Refuse(side, "One  of  these  tiles  is  itself  combined  and  has  no  save  of  its  own  yet.  Open  it  once  and  save  it  first.");
        }
        std::vector<cIGZPersistDBSegment*> opened;
        if (!OpenParts(parts, side, opened)) return false;
        CloseParts(opened);
        region->Shutdown();
        const bool combined = native::CombineHugeTile(directory, x, z, side, parts);
        region->Init();
        if (combined) MakeCombinedCity(x, z, side);
        return combined;
    }
    bool SplitTile(int x, int z, int side) override {
        cISC4Region* region = ActiveRegion();
        const std::string directory = ActiveRegionDirectory();
        if (!region || directory.empty()) return false;
        // the big city's save goes with the split, once the region's bitmap is written (a failed write leaves the city)
        cRZString save;
        cRZAutoRefCount<cISC4RegionalCity>* holder = region->GetCity(x, z);
        if (holder && holder->get()) {
            Concrete(holder->get())->GetCitySaveFilePath(save);
            g_adapters.erase(holder->get());   // the region reads its cities anew below
        }
        region->Shutdown();
        const bool split = native::SplitHugeTile(directory, x, z, side, save.Strlen() ? save.ToChar() : "");
        region->Init();
        return split;
    }
    // The combined tile's city made at once from the four saves' terrain and saved (MakeWholeRegion's per-city step: new city,
    // save, close), so the region shows the tile's own picture; without saves the tile stays empty (flat, as a new tile).
    void MakeCombinedCity(int x, int z, int side) {
        native::HugeTileParts saves;
        cISC4Region* region = ActiveRegion();
        std::vector<cIGZPersistDBSegment*> parts;
        if (!region || !g_services.app || !native::ReadHugeTileParts(ActiveRegionDirectory(), x, z, side, saves) || !OpenParts(saves, side, parts)) return;
        RegionViewCity tile;
        tile.x = x;
        tile.z = z;
        tile.size = side == 8 ? 3 : 4;
        if (FindOrCreateCity(tile, true)) {
            g_services.app->SetNewCityCombinedParts(parts);
            const bool made = native::NewRegionCityFromHeightField(*g_services.app, region->GetCity(x, z), nullptr);   // no picture
            g_services.app->SetNewCityCombinedParts({});
            if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "huge tiles: combined city %d,%d made and saved %d\n", x, z, made ? 1 : 0);
        }
        CloseParts(parts);
    }
    static std::string ActiveRegionDirectory() { return RegionDirectoryOf(ActiveRegion()); }
    static std::string RegionDirectoryOf(cISC4Region* region) {
        IRegionHost* regionHost = RegionHost();
        cIGZString* name = region ? region->GetDirectoryName() : nullptr;
        if (!regionHost || !name || name->Strlen() == 0) return {};
        cRZString path;
        regionHost->GetRegionDirectory(path);
        return std::string(path.ToChar()) + std::string(name->ToChar(), name->Strlen()) + "/";
    }
    // The pictures a city file carries for the region map: PNG records {0x8a2482b9, 0x4a2482bb, 0} (the city's block) and 2 (its mask).
    bool LoadCityThumbnails(int x, int z, IWinBuffer** image, IWinBuffer** mask, IWinBuffer** altImage, IWinBuffer** altMask) override {
        cISC4Region* region = ActiveRegion();
        cRZAutoRefCount<cISC4RegionalCity>* holder = region ? region->GetCity(x, z) : nullptr;
        if (!holder || !holder->get() || !DecodeFunction()) {
            if (std::getenv("SC4_DEBUG")) std::printf("region: city %d,%d no thumbnail (region %d, city %d, decoder %d)\n", x, z, region != nullptr, holder && holder->get(), DecodeFunction() != nullptr);
            return false;
        }
        cRZString path;
        Concrete(holder->get())->GetCitySaveFilePath(path);
        dbpf::Package package;
        if (!package.Open(path.ToChar(), false)) {   // a large city's save has hundreds of MB; the pictures are a few
            if (std::getenv("SC4_DEBUG")) std::printf("region: city %d,%d cannot open %s\n", x, z, path.ToChar());
            return false;
        }
        auto load = [&](std::uint32_t instance) -> IWinBuffer* {
            const dbpf::Entry* entry = package.Find(0x8a2482b9, 0x4a2482bb, instance);
            std::vector<std::uint8_t> bytes;
            if (!entry || !package.Read(*entry, bytes)) return nullptr;
            cGZBuffer* decoded = DecodeFunction()(bytes);
            return decoded ? new BitmapBuffer(decoded) : nullptr;
        };
        *image = load(0);
        *mask = load(2);
        *altImage = load(4);
        *altMask = load(6);
        platform::PerfNote("region: city %d,%d pictures: %llu bytes read", x, z, static_cast<unsigned long long>(package.BytesRead()));
        if (std::getenv("SC4_DEBUG")) std::printf("region: city %d,%d thumbnail %s from %s\n", x, z, *image ? "loaded" : "MISSING", path.ToChar());
        return *image != nullptr;
    }
    bool BufferHasPixels(IWinBuffer* buffer) override {
        cGZBuffer* pixels = buffer ? static_cast<BitmapBuffer*>(buffer)->Pixels() : nullptr;
        if (!pixels || !pixels->Lock(cIGZBuffer::kLockRead)) return false;
        bool any = false;
        const cRZRect* area = pixels->GetBufferArea();
        for (int y = 0; y < area->bottom - area->top && !any; ++y)
            for (int x = 0; x < area->right - area->left && !any; ++x) any = pixels->GetPixel(std::uint32_t(x), std::uint32_t(y)) != 0;
        pixels->Unlock(cIGZBuffer::kLockRead);
        return any;
    }
    void RecalculateCityImages(RegionViewCity& city) override {
        auto unwrap = [](IWinBuffer* b) -> cIGZBuffer* { return b ? static_cast<BitmapBuffer*>(b)->Pixels() : nullptr; };
        sc4::RegionCityImages out;
        sc4::SC4RecalculateRegionCityImages(unwrap(city.snapshot.get()), unwrap(city.mask.get()), unwrap(city.snapshotSmall),
                                            unwrap(city.maskSmall), city.mapX, city.mapY, out);
        auto wrap = [](cIGZBuffer* b) -> IWinBuffer* { return b ? new BitmapBuffer(static_cast<cGZBuffer*>(b)) : nullptr; };
        IWinBuffer* image = wrap(out.image);   // adopts the reference
        city.snapshot = image;
        if (image) image->Release();
        city.mask = nullptr;   // the original shuts the mask down once it is in the alpha and the span lists
        if (city.snapshotSmall) city.snapshotSmall->Release();
        if (city.maskSmall) city.maskSmall->Release();
        city.snapshotSmall = wrap(out.altImage);
        city.maskSmall = nullptr;
        city.spans0 = std::move(out.hitSpans);
        city.spans10 = std::move(out.gridSpans);
        city.spans8 = std::move(out.selectSpans);
        city.centerX = out.centerX;
        city.centerY = out.centerY;
    }

    // The region screen's tuning exemplar {0x6534284a, 0x690f693f, 0xaa383bfe} (ReadTunableValues, Mac i386 0x0019fbde): scroll
    // speeds, city half-sizes, water erosion, the grid / label colours and the cloud opacity. One reference, released by the
    // caller through the holder (it is the exemplar itself).
    cISCPropertyHolder* CreateTuningProperties() override {
        if (!SL::spRM) return nullptr;
        void* raw = nullptr;
        const cGZPersistResourceKey key{0x6534284a, 0x690f693f, 0xaa383bfe};
        if (!SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        return static_cast<cISCResExemplar*>(raw)->AsISCPropertyHolder();
    }
    // Property 0xca383cb1: the clouds' opacity range, two bytes.
    bool CloudOpacityBytes(cISCPropertyHolder* holder, std::uint8_t& first, std::uint8_t& second) override {
        std::vector<std::uint8_t> bytes;
        if (!holder || !cSCPropertyHelp::GetPropertyValue(holder, 0xca383cb1, bytes) || bytes.size() < 2) return false;
        first = bytes[0];
        second = bytes[1];
        return true;
    }
    // SL::spViewUtilities +0x68 (right), +0x74 (up), +0x158 (world units per viewport unit): the region renderer's.
    bool CameraBasis(RegionCameraBasis& out) override {
        sc4::cSC43DRender* render = g_renderer.Render();
        SC4ViewUtilities* view = render ? render->GetViewUtilities() : nullptr;
        if (!view) return false;
        const cS3DVector3& right = view->RightVector();
        const cS3DVector3& up = view->UpVector();
        out.right[0] = right.x; out.right[1] = right.y; out.right[2] = right.z;
        out.up[0] = up.x; out.up[1] = up.y; out.up[2] = up.z;
        out.worldPerUnit = view->WorldPerViewportUnit();
        return true;
    }
    // ReadTunableValues: cSC4WinRegionScreen's three erosion statics, which the terrain's image import reads (DoErosion)
    void SetWaterErosionTunables(std::uint32_t clicks, std::uint32_t flowSteps, std::uint32_t smoothing) override {
        sc4::TerrainStatics& statics = sc4::cSTETerrain::Statics();
        statics.imageImportWaterErosionIterations = static_cast<std::int32_t>(clicks);
        statics.imageImportFlowSteps = static_cast<std::int32_t>(flowSteps);
        statics.imageImportSmoothingIterations = static_cast<std::int32_t>(smoothing);
    }
    void SetRegionHeightGlobals(std::uint32_t base, std::uint32_t other) override {
        cSC4Region::sBaseTerrainTypeHeight[0] = base;
        cSC4Region::sBaseTerrainTypeHeight[1] = other;
    }
    // Windows ShowPanel 0x007abdf0: the shown panel's button goes in front of the screen's root child (cIGZWin slot 0x78
    // MoveRelativeTo(rootChild, true)).
    void ActivatePanelButton(cIGZWin* button, cIGZWin* rootChild) override { if (button) button->MoveRelativeTo(rootChild, true); }
    void RunGameOptionsDialog() override {
        native::RunGameOptionsDialog([] { return BootApplication() ? BootApplication()->GetPreferences() : nullptr; });
    }
    void RunAudioOptionsDialog() override {
        native::RunAudioOptionsDialog([] { return BootApplication() ? BootApplication()->GetPreferences() : nullptr; });
    }
    void RunGraphicOptionsDialog() override {
        native::RunGraphicOptionsDialog([] { return BootApplication() ? BootApplication()->GetPreferences() : nullptr; });
    }
    void FormatNumber(std::int64_t value, cRZString& out) override {
        // thousands separated by commas, as the English language utility makes them
        std::string digits = std::to_string(value < 0 ? -value : value);
        for (int i = int(digits.size()) - 3; i > 0; i -= 3) digits.insert(std::size_t(i), ",");
        out = cRZString(((value < 0 ? "-" : "") + digits).c_str());
    }

private:
    FrameService frame_;
    EffectsManager effects_;
    NotificationHelper notifications_;
} g_screenHost;

cIGZWinMgr* g_winMgr = nullptr;

}  // namespace

cIGZWinMgr* ViewAdapter::mgr() { return g_winMgr; }

void LogActiveRegion() {
    cISC4Region* region = ActiveRegion();
    if (!region) { platform::LogStep("region: none"); return; }
    RegionCityList cities;
    region->GetAllCities(cities);
    int founded = 0;
    std::size_t ports[2] = {0, 0};   // airports, seaports
    for (auto& holder : cities) {
        cSC4RegionalCity* city = holder.get() ? Concrete(holder.get()) : nullptr;
        if (!city) continue;
        if (city->GetEstablished()) ++founded;
        for (int type = 0; type < 2; ++type) {
            std::vector<cISC4RegionalCity::PointOfInterest> points;
            city->GetPointsOfInterest(static_cast<cISC4RegionalCity::PointOfInterestType>(sc4::kRegionViewIconEffectType[type]), points);
            ports[type] += points.size();
        }
    }
    const cIGZString* name = region->GetName();
    platform::LogStep("region: %s, %zu city tiles, %d founded, %zu airports, %zu seaports", name ? name->ToChar() : "?", cities.size(), founded,
                      ports[0], ports[1]);
}

void InstallRegionScreenHost(const RegionScreenServices& services) {
    g_services = services;
    g_winMgr = RZ::WM();
    sc4::SetRegionScreenHost(&g_screenHost);
    sc4::SetRegionViewHost(&g_viewHost);
}

void InstallScriptResources();   // app/NativeAutomataScripts.cpp

// The app's scripting host (SL::spLua's cISCLua view, iid 0xea10c4a2; borrowed).
static cISCLua* RegistryLua() {
    cISCLua* lua = nullptr;
    if (SL::spLua && SL::spLua->QueryInterface(0xea10c4a2, reinterpret_cast<void**>(&lua)) && lua) lua->Release();
    return lua;
}

namespace {
sc4::cSC4TutorialRegistry& RegistryObject() {
    static auto* registry = new sc4::cSC4TutorialRegistry();   // program lifetime
    return *registry;
}
[[maybe_unused]] cISCLua* g_registryLua = nullptr;   // the Lua the registry was last read from (cSC4TutorialRegistry +0x30)
bool g_registryReady = false;
}  // namespace

sc4::cSC4TutorialRegistry* TutorialRegistry() {
    sc4::cSC4TutorialRegistry& registry = RegistryObject();
    static bool tried = false;
    bool& ready = g_registryReady;
    if (!tried) {
        cISCLua* lua = RegistryLua();
        if (!lua) return nullptr;   // try again once the app has its Lua
        tried = true;
        g_registryLua = lua;
        InstallScriptResources();   // the loader reads tutorial_registry.lua from the game's packages
        bool listChanged = false;
        ready = registry.Init(lua, InactiveTutorials(), &listChanged);
        if (ready && listChanged && g_services.app) g_services.app->SavePreferences();
        if (std::getenv("SC4_DEBUG")) {
            std::size_t count = 0;
            for (const auto& entry : registry.Items()) count += entry.second.size();
            std::fprintf(stderr, "tutorial registry: %s, %zu tutorials\n", ready ? "read" : "FAILED", count);
        }
    }
    return ready ? &registry : nullptr;
}

// cSC4TutorialRegistry::SetLua (Mac i386 0x00452f2e), reached through cSC4AdvisorSystem::reload_data: a city's scripts have
// run its tutorials' task tables (set_task_range fills each tutorial's task_first / task_count), so the registry is read
// again from the city's Lua. Deviation: the original skips a Lua it already holds; the native region screen reads the
// registry early from the one Lua the app and the city share, before any tutorial script ran, so the city's call re-reads.
bool SetTutorialRegistryLua(cISCLua* lua) {
    if (!lua) return false;
    sc4::cSC4TutorialRegistry& registry = RegistryObject();
    registry.Shutdown();
    g_registryLua = lua;
    g_registryReady = registry.Init(lua, InactiveTutorials(), nullptr);
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "tutorial registry: read again from the city's scripts: %s\n", g_registryReady ? "ok" : "FAILED");
    return g_registryReady;
}

void SetTutorialActive(int guid, bool active) {
    sc4::cSC4TutorialRegistry* registry = TutorialRegistry();
    if (registry && registry->SetActive(guid, active, InactiveTutorials()) && g_services.app) g_services.app->SavePreferences();
}

}  // namespace native
