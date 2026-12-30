// The visual-effects system in a native city: the effects manager's host (the packed effects library from the game data,
// the animation ticks, its draw pass in the renderer), the particle systems' terrain, model and effect lookups, and the
// terrain's CreateTerrainEffect (the god-mode animal brushes place their herds through it).
//
// The manager is a city component: cSC4City::Init initialises it in its own pass (after the terrain and the surface water, before
// the occupant manager), and its Init reaches the renderer through the host (SL::spRenderer, published by the view's
// DoPreCityInit; vslot 0x100: AddViewObject(manager, list 5, priority 0x76c)), the animation tick manager
// (AddTickableObject(manager, 0xc0)) and the message server. The props reach it as SL::spEffectsManager.
#include "app/NativeCheats.h"
#include <filesystem>
#include "rz/cRZString.h"
#include "platform/CityLock.h"
#include "platform/Unwired.h"
#include "app/NativeEffects.h"
#include "app/NativeWinMgr.h"
#include "app/NativeEffectComponents.h"
#include "sc4/SeaportDeveloper.h"
#include "sc4/NetworkOccupant.h"

#include <cstdio>
#include <cstdlib>
#include <typeinfo>
#include <algorithm>
#include <cmath>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <cctype>
#include <atomic>
#include <functional>

#include "sc4/DrawContext.h"
#include "sc4/PackedRenderState.h"
#include "sc4/Render3D.h"
#include "sc4/RegionalTerrainMap.h"
#include "sc4/RegionalTerrainView.h"
#include "app/NativeAnimationTicks.h"
#include "app/NativeAudio.h"
#include "app/NativeCity.h"
#include "app/NativeDecalOverlay.h"
#include "app/NativeModelMaker.h"
#include "app/NativeUi.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/cIGZPersistResourceKeyList.h"
#include "s3d/ModelInstance.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/CameraControl.h"
#include "sc4/DummyAutoOccupant.h"
#include "sc4/EffectsManager.h"
#include "sc4/EffectsRecord.h"
#include "sc4/GameDataRegistry.h"
#include "sc4/GameDataRegistryHelpers.h"
#include "app/NativeGameData.h"
#include "sc4/RenderProperties.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZCmdLine.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/WeatherSimulator.h"
#include "sc4/Simulator.h"
#include "sc4/LightingManager.h"
#include "sc4/EffectMaps.h"
#include "sc4/EffectsResource.h"
#include "sc4/ModelBasedParticlesEffect.h"
#include "sc4/VisualEffect.h"
#include "sc4/Occupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/PropOccupantVisualEffect.h"
#include "sc4/ServiceLocator.h"
#include "sc4/cSC4City.h"
#include "sc4/ViewUtilities.h"
#include "sc4/cSTETerrain.h"
#include "sc4/OverlayManager.h"

namespace native {
sc4::cSC43DRender* CityRenderer();   // app/NativeCityView.cpp
}  // namespace native
namespace sc4 { class cSC4AutomataController; }
namespace native {
sc4::cSC4AutomataController* NativeFindAttraction(sc4::cISC4Occupant* occupant, cS3DVector3* direction, float* distance, float* strength);   // app/NativeAutomataControllerHost.cpp
namespace {

constexpr std::uint32_t kGZIID_cIS3DResModel = 0x9ad0e7e3;
constexpr std::uint32_t kModelType = 0x5ad0e817, kModelGroup = 0xbadb57f1;
constexpr std::uint32_t kSnowlineTexture = 0x07f94207;   // the snowline height map (terrain FSH)

sc4::cSC4EffectsManager* g_manager = nullptr;
sc4::cSC43DRender* g_render = nullptr;   // the renderer the effects pass is in (the manager's AttachRenderable)
sc4::cSC43DRender* g_regionRender = nullptr;   // the region screen's renderer while its own effects manager runs
bool g_debug = false;

sc4::cSTETerrain* CityTerrain() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
    void* serializable = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &serializable)) return nullptr;
    auto* terrain = static_cast<sc4::cSTETerrain*>(static_cast<cIGZSerializable*>(serializable));
    static_cast<cIGZSerializable*>(serializable)->Release();
    return terrain;
}

// SL::spTerrainMap on the region screen: its regional terrain map (Windows 0x007acdbd), which the effects read there in place of
// a city's terrain. Null while a city runs.
sc4::cSC4RegionalTerrainMap* RegionTerrain() { return g_regionRender ? sc4::RegionalTerrainMapService() : nullptr; }

float MapCellSize() { sc4::cSC4RegionalTerrainMap* r = RegionTerrain(); return r ? r->CellWidth() : sc4::cSTETerrain::CellWidth(); }
int MapCellsX(int none) {
    if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->CellCountX();
    sc4::cSTETerrain* t = CityTerrain();
    return t ? static_cast<int>(t->CellCountX()) : none;
}
int MapCellsZ(int none) {
    if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->CellCountZ();
    sc4::cSTETerrain* t = CityTerrain();
    return t ? static_cast<int>(t->CellCountZ()) : none;
}
float MapSeaLevel() {
    if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->GetSeaLevel();
    sc4::cSTETerrain* t = CityTerrain();
    return t ? t->GetSeaLevel() : 0.0f;
}

// The terrain map cSC4EffectMaps reads (its +0x18, the city's cSTETerrain: vslots 0x30 CellWidth, 0x38 / 0x40 CellCountX / Z,
// 0x70 GetAltitudeAtVertex, 0xe8 GetSeaLevel).
class TerrainMapSource final : public sc4::ITerrainMapSource {
public:
    float WaterLevel() override { return MapSeaLevel(); }
    int CellsX() override { return MapCellsX(0); }
    int CellsZ() override { return MapCellsZ(0); }
    float CellSize() override { return MapCellSize(); }
    float VertexHeight(int x, int z) override {
        if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->GetAltitudeAtVertex(x, z);
        sc4::cSTETerrain* t = CityTerrain();
        return t ? t->GetAltitudeAtVertex(x, z) : 0.0f;
    }
} g_terrainMapSource;

class TypeFilter final : public cIGZPersistResourceKeyFilter {
public:
    explicit TypeFilter(std::uint32_t type) : type_(type) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool IsKeyIncluded(const cGZPersistResourceKey& key) override { return key.type == type_; }
private:
    std::uint32_t type_;
};

// ---- the manager as a message target (the server and the animation tick manager both deliver through DoMessage) ----
class ManagerTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override { return g_manager && g_manager->DoMessage(message); }
};
ManagerTarget g_target;

// ---- the renderer's effects pass (list 5, priority 0x76c): the manager's Update with the frame's draw context ----
// The particle systems draw through the frame's SC4DrawContext (the original hands them the context itself); the billboard basis
// is the view utilities' right (+0x68) and up (+0x74) vectors and the rotation the camera's.
class ParticlesDraw final : public IParticlesDrawContext {
public:
    SC4DrawContext* context = nullptr;
    void SetVertexBuffer(std::uint32_t format, std::uint32_t count, const void* vertices) override {
        if (context) context->SetVertexBuffer(static_cast<int>(format), count, vertices);
    }
    void DrawPrims(std::uint32_t primitive, int first, int count) override { if (context) context->DrawPrims(static_cast<int>(primitive), first, count); }
    void DrawPrimsIndexed(std::uint32_t primitive, int count, const std::uint16_t* indices) override {
        if (context) context->DrawPrimsIndexed(static_cast<int>(primitive), count, indices);
    }
    void SetTexture(int texture, int stage) override { if (context) context->SetTexture(texture, stage); }
    void SetRenderState(const cSC4PackedRenderState& state) override { if (context) context->SetRenderState(state); }
    void SetSelfLitShade(const cS3DVector3& shade) override { if (context) context->SetSelfLitShade(shade); }
    void ResetShade() override { if (context) context->ResetShade(); }
    void ResetModelViewTransform() override { if (context) context->ResetModelViewTransform(); }
    int Rotation() const override {
        sc4::cSC4CameraControl* camera = g_render ? g_render->GetCameraControl() : nullptr;
        return camera ? camera->Rotation() : 0;
    }
    void GetBillboardBasis(cS3DVector3& a, cS3DVector3& b) const override {
        SC4ViewUtilities* view = g_render ? g_render->GetViewUtilities() : nullptr;
        a = view ? view->RightVector() : cS3DVector3{1, 0, 0};
        b = view ? view->UpVector() : cS3DVector3{0, 1, 0};
    }
    SC4DrawContext* DrawContext() override { return context; }
    void Ride(const scene::MovingRide& ride) override { if (context) context->Ride(ride); }
    void EndRide(const scene::MovingRide& ride) override { if (context) context->EndRide(ride); }
};
ParticlesDraw g_draw;

// The particle systems' texture bindings: the FSH of the effects' texture group (0x1abe787d), kept for the process like the
// model textures.
class ParticleTexture final : public IParticlesTextureBinding {
public:
    explicit ParticleTexture(std::uint32_t id) : id_(id) {}
    void Release() override {}
    std::uint32_t TextureId() const override { return id_; }
private:
    std::uint32_t id_;
};
class ParticleTextures final : public IParticlesTextures {
public:
    IParticlesTextureBinding* Create(std::uint32_t instance) override {
        auto& slot = bindings_[instance];
        if (!slot) {
            const unsigned id = FshTextureId(0x1abe787d, instance);
            if (id == 0) return nullptr;
            slot = std::make_unique<ParticleTexture>(id);
        }
        return slot.get();
    }
private:
    std::map<std::uint32_t, std::unique_ptr<ParticleTexture>> bindings_;
};
ParticleTextures g_textures;

sc4::cSC4EffectsRecords g_records;   // with the simulation thread the effects move in the city's step (sc4/EffectsRecord.h)

sc4::cSC4EffectsRecords::View EffectsView(const SC4DrawContext& context) {
    sc4::cSC4EffectsRecords::View view;
    if (const SC4ViewUtilities* utilities = g_render ? g_render->GetViewUtilities() : nullptr) {
        view.right = utilities->RightVector();
        view.up = utilities->UpVector();
        view.unitsPerPixel = utilities->ViewportUnitsToWorldUnits(1.0f);
    }
    constexpr std::uint32_t kRenderParticleEffects = 13;
    view.particles = context.RenderBool(kRenderParticleEffects);
    return view;
}

void MoveEffects(SC4DrawContext& context) {
    g_draw.context = &context;
    g_manager->Update(&context);
    g_draw.context = nullptr;
}

class EffectsPass final : public cISC4ViewObject3D {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    void DrawViewObject(SC4DrawContext& context) override {
        if (!g_manager) return;
        if (g_debug) {
            static int frame = 0;
            if (++frame % 10 == 0) {
                int inUse = 0, started = 0, particles = 0, withModel = 0;
                g_manager->ModelEffectCensus(inUse, started, particles, withModel);
                std::fprintf(stderr, "effects: frame %d, %zu visual effects active, model systems %d (started %d, with model %d), %d particles, dt %.3f, zoom %d lod %d\n",
                                        frame, g_manager->ActiveVisualEffectSlots().size(), inUse, started, withModel, particles, g_manager->ElapsedSeconds(),
                                        g_manager->Zoom(), g_manager->LodLevel());
            }
        }
        constexpr std::uint32_t kRenderSnapshot = 28;   // a save's region picture: Update does nothing in it
        if (context.RenderBool(kRenderSnapshot)) return MoveEffects(context);
        if (!platform::OnMainThread() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) return g_records.DrawLater(context);
        g_records.Draw(context, EffectsView(context), platform::CityRunsAlone(), MoveEffects);
    }
private:
    std::uint32_t refs_ = 1;
};
EffectsPass g_pass;

sc4::cSC4WeatherSimulator* CityWeather() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::WeatherSimulator) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* weather = serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4WeatherSimulator ? static_cast<sc4::cSC4WeatherSimulator*>(serializable) : nullptr;
    serializable->Release();
    return weather;
}
sc4::cISC4LightingManager* Lighting() { return dynamic_cast<sc4::cISC4LightingManager*>(SL::spLightingManager); }

// ---- IEffectsManagerHost ----
// SL::spOccupantManager for the effects manager (its building effect-map hooks).
sc4::cISC4OccupantManager* EffectsOccupantManager() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
    auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
    manager->Release();   // borrowed: the city keeps it
    return manager;
}

class ManagerHost final : public sc4::IEffectsManagerHost {
public:
    std::uint32_t CurrentThreadId() override { return 0; }
    float TerrainCellSize() override { return MapCellSize(); }
    int TerrainCellsX() override { return MapCellsX(64); }
    int TerrainCellsZ() override { return MapCellsZ(64); }
    // SL::spRenderer, one reference (the manager keeps it until its Shutdown).
    cIGZUnknown* Renderer() override {
        cIGZUnknown* renderer = SL::spRenderer;
        if (renderer) renderer->AddRef();
        return renderer;
    }
    void AttachRenderable(cIGZUnknown*) override;     // renderer vslot 0x100 (list 5, priority 0x76c)
    void DetachRenderable(cIGZUnknown*) override;     // renderer vslot 0x108
    IParticlesVertexBuffer* VertexBufferExtension() override { return nullptr; }
    // SL::spWeatherSim: the city's weather simulator, one reference (the manager keeps it until its Shutdown).
    cIGZUnknown* WeatherSim() override {
        sc4::cSC4WeatherSimulator* weather = CityWeather();
        if (!weather) return nullptr;
        cIGZUnknown* object = static_cast<sc4::cISC4WeatherSimulator*>(weather);
        object->AddRef();
        return object;
    }
    // new cSC4EffectMaps (the manager Inits it); the maps read the terrain map (the city's, or the region screen's).
    sc4::cISC4OccupantManager* OccupantManager() override { return EffectsOccupantManager(); }
    sc4::cSC4EffectMaps* CreateEffectMaps() override {
        sc4::SetTerrainMapSource(RegionTerrain() || CityTerrain() ? &g_terrainMapSource : nullptr);
        auto* maps = new sc4::cSC4EffectMaps();
        maps->AddRef();
        return maps;
    }
    cIGZUnknown* CreateEffectsResource() override { return nullptr; }
    void ShutdownEffectsResource(cIGZUnknown*) override {}
    bool EffectsResourceChanged() override { return false; }
    void EffectsResourceReloaded() override {}
    cIGZUnknown* CreateEffectsParser() override { return nullptr; }
    bool PluginEffectTextPresent() override {
        if (!SL::spSC4) return false;
        cRZString folder;
        SL::spSC4->GetSkuSpecificDirectory(folder);
        std::error_code error;
        return std::filesystem::is_regular_file(std::filesystem::path(folder.ToChar()) / "main.fx", error);
    }
    void LoadEffectsFiles() override {}
    void PackedEffectsResources(std::vector<std::vector<std::uint8_t>>& out) override {
        out.clear();
        std::vector<std::uint8_t> bytes;
        if (LoadResourceBytes(sc4::kEffectsResourceType, sc4::kEffectsResourceGroup, 1, bytes)) out.push_back(std::move(bytes));
        if (SL::spRM) {   // the others (mods) after the base library, like LoadAllEffects
            cIGZPersistResourceKeyList* list = nullptr;
            TypeFilter filter(sc4::kEffectsResourceType);
            SL::spRM->GetAvailableResourceList(&list, &filter);
            if (list) {
                for (std::uint32_t i = 0; i < list->Size(); ++i) {
                    const cGZPersistResourceKey* key = list->GetKey(i);
                    if (!key || key->instance == 1) continue;
                    std::vector<std::uint8_t> extra;
                    if (LoadResourceBytes(key->type, key->group, key->instance, extra)) out.push_back(std::move(extra));
                }
                list->Release();
            }
        }
        if (g_debug) std::fprintf(stderr, "effects: %zu packed librar%s\n", out.size(), out.size() == 1 ? "y" : "ies");
    }
    void RegisterMessageHandler(std::uint32_t message) override { if (SL::spMS2) SL::spMS2->AddNotification(&g_target, message); }
    void UnregisterMessageHandler(std::uint32_t message) override { if (SL::spMS2) SL::spMS2->RemoveNotification(&g_target, message); }
    // SL::spCCM vslots 0x38 / 0x40 (listener, 0): the manager hears every cheat.
    void AddCheatHandler(cIGZUnknown* listener) override { native::AddGameCheatListener(dynamic_cast<cIGZMessageTarget2*>(listener), 0); }
    void RemoveCheatHandler(cIGZUnknown* listener) override { native::RemoveGameCheatListener(dynamic_cast<cIGZMessageTarget2*>(listener), 0); }
    void RegisterCheatCode(std::uint32_t id, const char* text) override { native::RegisterGameCheat(id, text); }
    void UnregisterCheatCode(std::uint32_t id) override { native::UnregisterGameCheat(id); }
    bool CheatsEnabled() override { return native::GameDebugMode(); }
    void AddTickNotification(cIGZUnknown*) override {
        if (sc4::cSC4AnimationTickManager* atm = AnimationTickManager()) atm->AddTickableObject(&g_target, 0xc0);
    }
    void RemoveTickNotification(cIGZUnknown*) override {
        if (sc4::cSC4AnimationTickManager* atm = AnimationTickManager()) atm->RemoveTickableObject(&g_target, 0xc0);
    }
    void RegisterGameDataFunctions(cIGZUnknown* manager) override {
        sc4::cISC4GameDataRegistry* registry = NativeGameDataRegistry();
        nsISC4GameDataRegistry::AddNode<cIGZUnknown, cIGZUnknown>(manager, "effects", nullptr, 0, nullptr, registry);
        nsISC4GameDataRegistry::AddValue<cIGZUnknown>(nullptr, "create_effect", &sc4::cSC4EffectsManager::sCreateEffect, manager, 0, manager,
                                                      registry);
    }
    void UnregisterGameDataFunctions(cIGZUnknown* manager) override {
        cIGZUnknown* node = nullptr;
        sc4::cISC4GameDataRegistry* registry = NativeGameDataRegistry();
        if (!registry || !manager || !manager->QueryInterface(1, reinterpret_cast<void**>(&node)) || !node) return;
        registry->RemoveChildEntry(node);
        node->Release();
    }
    // SC4SendProgressMessage(stage, text): message 0x4a44667f with the text and the stage, sent on SL::spMS2
    void SendProgressMessage(int stage, const char* text) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        auto* string = new cRZString(text ? text : "");
        string->AddRef();
        message->SetType(0x4a44667fu);
        message->SetString(string);
        message->SetData1(static_cast<std::uint32_t>(stage));
        SL::spMS2->MessageSend(message);
        message->Release();
        string->Release();
    }
    // SL::spMS2 MessagePost of a cRZMessage2Standard of this type (the effects tick, the parse of the effect files).
    void PostMessage(std::uint32_t type) override {
        if (!SL::spMS2) return;
        cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
        message->SetType(type);
        SL::spMS2->MessagePost(message.get(), false);
    }
    bool EffectsResourceParseFiles() override { return false; }
    const char* EffectsResourceErrorString() override { return ""; }
    void SetView3DErrorReportString(const char*) override {}
    int ViewZoom() override { return SL::spViewUtilities ? SL::spViewUtilities->Zoom() : 0; }   // SL::spViewUtilities +0x14
    // The particle size cap: SL::spViewUtilities +0x158 (world units per viewport unit at this zoom) times the render property
    // kParticleSizeThreshold (float 11, default 300 viewport units).
    float WorldUnitsPerViewportUnit() override {
        SC4ViewUtilities* view = g_render ? g_render->GetViewUtilities() : nullptr;
        return view ? view->ViewportUnitsToWorldUnits(1.0f) : 1.0f;
    }
    float RenderHeightScale() override { return 300.0f; }
    sc4::cSC4RenderProperties* RenderProperties() override { return dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties); }
    bool SimulatorPresent() override { return SL::spSimulator != nullptr; }
    void ForceFullRedraw() override { if (g_render) g_render->ForceFullRedraw(); }
    // SetEnableRenderToScreen / SetTextureFactorySettings keep the defaults: the native window always presents, and the
    // native texture cache has no cS3DTextureBindingFactory free pool, LOD offset or internal bit depth to set.
    // The renderer's screen shakes (vslots 0x158 / 0x160): the shake's handle goes on the effect, which stops it with its effect.
    std::uint32_t AddShake(const cSC4ShakeDescription& shake, const cS3DVector2* position) override {
        return g_render ? g_render->StartScreenShake(shake, position) : 0;
    }
    void RemoveShake(std::uint32_t handle) override { if (g_render) g_render->StopScreenShake(handle); }
    // SL::spLightingManager vslots 0x38 / 0x40 (the lightning's flash, the fires' glow).
    void SetLightingTint(float intensity, const cS3DVector3& colour) override {
        if (sc4::cISC4LightingManager* lighting = Lighting()) lighting->SetLightingTint(colour, intensity);
    }
    void ClearLightingTint() override {
        if (sc4::cISC4LightingManager* lighting = Lighting()) lighting->ResetLightingTint();
    }
    // The snowline is a height-map overlay of the terrain view's overlay manager 0 (SL::TerrainView() vslot 0x48 with 0):
    // AddHeightMap(0x7f94207) (vslot 0x20 i386), RemoveOverlay (0x3c) and SetHeightMapParams(id, bias, altitude) (0x54).
    std::int32_t AddSnowlineEffect() override {
        sc4::cSTEOverlayManager* overlays = DecalOverlayManager(0);
        return overlays ? static_cast<std::int32_t>(overlays->AddHeightMap(kSnowlineTexture)) : -1;
    }
    void RemoveSnowlineEffect(std::int32_t handle) override {
        if (g_render) g_render->NoteLook();
        if (sc4::cSTEOverlayManager* overlays = DecalOverlayManager(0)) overlays->RemoveOverlay(static_cast<std::uint32_t>(handle));
    }
    void SetSnowlineAltitude(std::int32_t handle, float altitude, float bias) override {
        if (g_render) g_render->NoteLook();
        if (sc4::cSTEOverlayManager* overlays = DecalOverlayManager(0))
            overlays->SetHeightMapParams(static_cast<std::uint32_t>(handle), bias, altitude);
    }
    int SimulatorDayOfYear() override {   // SL::spSimulator's date, day of the year
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        if (!simulator) return 0;
        int year = 0, month = 0, day = 0, dayOfYear = 0, weekDay = 0;
        simulator->GetSimDate(&year, &month, &day, &dayOfYear, &weekDay);
        return dayOfYear;
    }
    int CityHemisphere() override { sc4::cSC4City* city = HostCity(); return city ? city->GetWorldHemisphere() : 0; }   // SL::spCity vslot 0xf0
    float TerrainAltitude(float x, float z) override {
        sc4::cSTETerrain* t = CityTerrain();
        return t ? t->GetAltitude(x, z) : 0.0f;
    }
    bool CursorPosition(int& x, int& y) override {
        native::WinMgr* manager = native::ActiveWinMgr();
        if (!manager) { x = y = 0; return false; }
        manager->GetMousePosition(x, y);
        return true;
    }
    bool ViewportPositionToRay(int x, int y, float* origin, float* direction) override {
        return SL::spViewUtilities && SL::spViewUtilities->ViewportPositionToRay(x, y, origin, direction);
    }
    // SL::spSimulator vslot 0x100 GetAnimationTimeDilation: 0 while paused, 1.5 / 2 at the faster speeds (effects.md 6); 1 without a
    // simulator.
    float SimulatorSpeed() override {
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        return simulator ? simulator->GetAnimationTimeDilation() : 1.0f;
    }
    // The weather simulator's ambient wind (vslot 0xb0): its direction scaled to its speed (weather.md 5.1.2).
    void WeatherWind(float& x, float& z) override {
        x = 0.0f;
        z = 0.0f;
        sc4::cSC4WeatherSimulator* weather = CityWeather();
        if (!weather) return;
        float wind[2] = {0.0f, 0.0f};
        weather->GetAmbientWind(wind);
        x = wind[0];
        z = wind[1];
    }
    // SC4ViewUtilities::IsBoundingBoxInViewFrustum: particle systems outside the view are simulated but not drawn.
    bool IsBoundingBoxInView(const cS3DBoundingBox& box) override {
        if (!SL::spViewUtilities) return true;
        return SL::spViewUtilities->IsBoundingBoxInViewFrustum(box.min, box.max);
    }
    IParticlesDrawContext* ParticlesDrawContext(SC4DrawContext* context) override { return context ? &g_draw : nullptr; }
};
ManagerHost g_host;

void ManagerHost::AttachRenderable(cIGZUnknown*) {
    g_render = g_regionRender ? g_regionRender : CityRenderer();
    if (g_render) g_render->AddViewObject(&g_pass, 5, 0x76c);
}
void ManagerHost::DetachRenderable(cIGZUnknown*) {
    if (g_render) g_render->RemoveViewObject(&g_pass);
    g_render = nullptr;
    g_records.Clear();
}

// The renderer's camera control (SL::spRenderer GetCameraControl) as the camera effects use it.
class CameraEffectsCamera final : public sc4::ICameraControl {
public:
    sc4::cSC4CameraControl* control = nullptr;
    int ZoomLevel() override { return control->Zoom(); }
    void SetZoom(float zoom) override { control->SetZoom(zoom); }
    void SetRotation(std::uint32_t rotation) override { control->SetRotation(static_cast<int>(rotation)); }
    void SetViewTargetPosition(const cS3DVector3& position) override { control->SetViewTargetPosition(position); }
};
CameraEffectsCamera g_effectsCamera;

// The effect components' services (sc4/EffectComponents.h): the sound components post their events (start, position, stop)
// to the sound system, where the game's sound manager handles them; the camera effects move the city camera.
class ComponentsHost final : public sc4::IEffectsHost {
public:
    sc4::ICameraControl* Camera() override {
        sc4::cSC43DRender* render = CityRenderer();
        g_effectsCamera.control = render ? render->GetCameraControl() : nullptr;
        return g_effectsCamera.control ? &g_effectsCamera : nullptr;
    }
    // The render property kDoAutoZoomAndRotationChanges (bool 0x25, i386 cSC4CameraEffect::Start 0x003dfc2c); off without
    // the render properties.
    bool CameraEffectsEnabled() override {
        auto* properties = dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties);
        constexpr std::uint32_t kDoAutoZoomAndRotationChanges = 0x25;
        return properties && properties->NumBoolProperties() > kDoAutoZoomAndRotationChanges && properties->BoolValue(kDoAutoZoomAndRotationChanges);
    }
    void AddNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->AddNotification(target, message); }
    void RemoveNotification(cIGZMessageTarget2* target, std::uint32_t message) override { if (SL::spMS2) SL::spMS2->RemoveNotification(target, message); }
    void PostSoundEvent(std::uint32_t event, std::uint32_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d) override {
        if (g_debug) std::fprintf(stderr, "effects: sound event %08x %08x\n", event, a);
        PostSoundSystemEvent(event, a, static_cast<std::uint32_t>(b), static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(d));
    }
    bool HasSoundSystem() override { return SoundSystemAvailable(); }
} g_componentsHost;

// ---- the particle systems' terrain (SL::spTerrainMap) ----
class ParticlesTerrainHost final : public IParticlesTerrain {
public:
    void AddRef() override {}
    void Release() override {}
    float CellSize() const override { return MapCellSize(); }
    int CellCountX() const override { return MapCellsX(64); }
    int CellCountZ() const override { return MapCellsZ(64); }
    float TerrainHeight(float x, float z) override {
        if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->GetAltitude(x, z);
        sc4::cSTETerrain* t = CityTerrain();
        return t ? t->GetAltitude(x, z) : 0.0f;
    }
    float NearestGridHeight(float x, float z) override {
        if (sc4::cSC4RegionalTerrainMap* r = RegionTerrain()) return r->GetAltitudeAtNearestGrid(x, z);
        sc4::cSTETerrain* t = CityTerrain();
        return t ? t->GetAltitudeAtNearestGrid(x, z) : 0.0f;
    }
    void TerrainNormal(float x, float z, cS3DVector3& out) override {
        sc4::cSTETerrain* t = RegionTerrain() ? nullptr : CityTerrain();
        if (!t) { out = cS3DVector3{0, 1, 0}; return; }   // the regional map's normals are straight up
        const float h = t->GetAltitude(x, z);
        const float dx = t->GetAltitude(x + 1.0f, z) - h, dz = t->GetAltitude(x, z + 1.0f) - h;
        cS3DVector3 n{-dx, 1.0f, -dz};
        const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        out = cS3DVector3{n.x / length, n.y / length, n.z / length};
    }
    float WaterLevel() const override { return MapSeaLevel(); }
};
ParticlesTerrainHost g_terrain;

// ---- the city's cell map (land / water) for land-only and water-only emission ----
class CellsHost final : public IParticlesCityCells {
public:
    // Windows 0x005b7323..0x005b7341 (cSC4ParticlesEffect::DoHeightBasedEmit): the city's seaport developer (city vslot 0x130)
    // GetCellSeaAccess(x, z), the sea access byte of the cell (0x80 open sea; the low bits the other water). The port's host
    // used to guess it from the terrain height (1 under the sea level, else 0), so sea-only emitters never emitted in the city.
    unsigned CellFlags(int x, int z) override {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::SeaportDeveloper) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return 0;   // cIGZSerializable
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        auto* seaports = dynamic_cast<sc4::cSC4SeaportDeveloper*>(serializable);
        const unsigned access = seaports ? seaports->GetCellSeaAccess(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)) : 0u;
        serializable->Release();
        return access;
    }
};
class CityHost final : public IParticlesCity {
public:
    void WorldToCell(float x, float z, int& cellX, int& cellZ) override {
        cellX = static_cast<int>(std::floor(x / 16.0f));
        cellZ = static_cast<int>(std::floor(z / 16.0f));
    }
    IParticlesCityCells* Cells() override { return &cells_; }
private:
    CellsHost cells_;
};
CityHost g_cityCells;

// SL::spOccupantManager as the particle systems ask it (cSC4ParticlesEffect::TestBuildingCollision, Mac i386 0x00414dac): every
// occupant in the box (vslot 0x94 GetOccupantsByBBox, no filter, no limit); the first building (0x278128a0) or prop (0xa823821e)
// among them stops the particle; the list goes back through vslot 0xc0 ReleaseOccupantList.
class ParticleOccupantsHost final : public IParticlesOccupants {
public:
    std::atomic<std::uint64_t> queries{0}, hits{0};   // the kit verb particlehits reads them
    bool BuildingInBox(const cS3DVector3& boxMin, const cS3DVector3& boxMax) override {
        sc4::cISC4OccupantManager* manager = Manager();
        if (!manager) return false;
        const float lo[3] = {boxMin.x, boxMin.y, boxMin.z}, hi[3] = {boxMax.x, boxMax.y, boxMax.z};
        sc4::OccupantList found;
        manager->GetOccupantsByBBox(found, lo, hi, static_cast<sc4::cISC4OccupantFilter*>(nullptr), 0xffffffffu);
        bool hit = false;
        for (sc4::cISC4Occupant* occupant : found) {
            const std::uint32_t type = occupant->GetType();
            if (type == 0x278128a0u || type == 0xa823821eu) { hit = true; break; }
        }
        manager->ReleaseOccupantList(found);
        queries.fetch_add(1, std::memory_order_relaxed);
        if (hit) hits.fetch_add(1, std::memory_order_relaxed);
        return hit;
    }
    // UpdateAttractor (i386 0x0041583e): a cSC4DummyAutoOccupant at the particle box's centre in the description's occupant group
    // asks the automata controller manager (spCity vslot 0xbc, vslot 0x58 GetCompositeAttractionEffect) for the summed pull of
    // the attractors in reach; `direction` gets the sum and `length` its size.
    bool AttractorGroundPoint(const cS3DVector3& centre, std::int32_t group, cS3DVector3& direction, float& length) override {
        sc4::cSC4DummyAutoOccupant dummy;
        const float at[3] = {centre.x, centre.y, centre.z};
        dummy.SetPosition(at);
        dummy.SetGroup(static_cast<std::uint32_t>(group));
        direction = cS3DVector3{0.0f, 0.0f, 0.0f};
        float distance = 0.0f, strength = 0.0f;
        NativeFindAttraction(&dummy, &direction, &distance, &strength);
        length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
        if (g_debug) {
            static int lines = 0;
            if (lines++ < 20) std::fprintf(stderr, "effects: attractor group %08x at %.0f,%.0f pull %.2f\n", static_cast<std::uint32_t>(group), centre.x, centre.z, length);
        }
        return length != 0.0f;
    }
private:
    static sc4::cISC4OccupantManager* Manager() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->Release();   // borrowed: the city keeps it
        return manager;
    }
};
ParticleOccupantsHost g_particleOccupants;

// ---- model lookups and effect creation for the model-based particle systems ----
class ModelsHost final : public sc4::IModelParticlesHost {
public:
    sc4::cISC4LightingManager* LightingManager() override { return dynamic_cast<sc4::cISC4LightingManager*>(SL::spLightingManager); }
    bool CreateModel(std::uint32_t modelId, s3d::cIS3DResModel** model, s3d::cIS3DModelInstance** instance) override {
        *model = nullptr;
        *instance = nullptr;
        if (!SL::spRM) return false;
        void* raw = nullptr;
        const cGZPersistResourceKey key{kModelType, kModelGroup, modelId};
        if (!SL::spRM->GetResource(key, kGZIID_cIS3DResModel, &raw, 0, nullptr) || !raw) {
            if (g_debug) std::fprintf(stderr, "effects: model %08x not found\n", modelId);
            return false;
        }
        auto* resource = static_cast<s3d::cIS3DResModel*>(raw);
        if (!resource->CreateModelInstance(0, instance) || !*instance) {
            resource->Release();
            return false;
        }
        *model = resource;
        return true;
    }
    bool HasVisualEffect(const char* name) override { return g_manager && g_manager->HasVisualEffect(name); }
    sc4::cSC4VisualEffect* CreateVisualEffect(const char* name) override {
        sc4::cSC4VisualEffect* effect = nullptr;
        if (!g_manager || !g_manager->CreateVisualEffect(name, &effect)) return nullptr;
        return effect;
    }
};
ModelsHost g_models;

// ---- the terrain's effect (BrushFnPlaceEffect: SetPlacement, Start, Release) ----
class TerrainEffect final : public sc4::ITerrainEffect {
public:
    explicit TerrainEffect(sc4::cSC4VisualEffect* effect) : effect_(effect) {}
    void SetPlacement(const sc4::TerrainEffectPlacement& placement) override {
        cS3DTransform source;
        source.flags = 1;   // translation
        source.changeCounter = 1;
        source.translation[0] = placement.x;
        source.translation[1] = placement.y;
        source.translation[2] = placement.z;
        effect_->SetSourceTransform(source);
    }
    void Start() override { effect_->Start(0); }
    void Release() override {
        effect_->Release();
        delete this;
    }
private:
    sc4::cSC4VisualEffect* effect_;
};

// ---- the effects a particle system starts by name (SL::spEffectsManager as cSC4ParticlesEffect uses it) ----
// A particle's timed effects and what it leaves where it hits the ground or the water ("<name>_terrain", "<name>_water":
// a meteor's crater) are ordinary visual effects made by name.
class ParticleTriggeredEffect final : public IParticlesEffectLookup {
public:
    explicit ParticleTriggeredEffect(sc4::cSC4VisualEffect* effect) : effect_(effect) {}   // takes the caller's reference
    void Release() override {
        if (effect_) effect_->Release();
        delete this;
    }
    void Start(int transition) override { effect_->Start(transition); }
    void SetSourceTransform(const cS3DTransform& transform) override { effect_->SetSourceTransform(transform); }
private:
    sc4::cSC4VisualEffect* effect_;
};
class ParticleEffectPresent final : public IParticlesEffectLookup {   // "there is such an effect": nothing to hold
public:
    void Release() override {}
    void Start(int) override {}
    void SetSourceTransform(const cS3DTransform&) override {}
};
// The effects manager's maps as the particles read them (GZCOM_Interface<cISC4EffectMaps>, i386 ApplyTerrainForces):
// map 0's height and normal; one counted reference per query, given back by Release.
class ParticleEffectMaps final : public IParticlesEffectMaps {
public:
    explicit ParticleEffectMaps(sc4::cSC4EffectMaps* maps) : maps_(maps) { maps_->AddRef(); }
    void Release() override {
        maps_->Release();
        delete this;
    }
    float Height(float x, float z) override { return maps_->MapLerpedHeight(0, x, z); }   // vslot 0x18 (map 0)
    void Normal(float x, float z, cS3DVector3& out) override {                            // vslot 0x20 (map 0)
        float n[3] = {0.0f, 1.0f, 0.0f};
        maps_->MapLerpedNormal(0, x, z, n);
        out = cS3DVector3{n[0], n[1], n[2]};
    }

private:
    sc4::cSC4EffectMaps* maps_;
};
class ParticlesEffectsHost final : public IParticlesEffects {
public:
    IParticlesEffectLookup* FindEffect(const char* name) override {   // vslot 0x14 HasVisualEffect
        static ParticleEffectPresent present;
        return g_manager && g_manager->HasVisualEffect(name) ? &present : nullptr;
    }
    IParticlesEffectLookup* FindTriggerEffect(const char* name) override {   // vslot 0x18 CreateVisualEffect(name)
        sc4::cSC4VisualEffect* effect = nullptr;
        if (!g_manager || !g_manager->CreateVisualEffect(name, &effect) || !effect) return nullptr;
        if (std::getenv("SC4_FXDEBUG")) std::fprintf(stderr, "effects: a particle starts %s\n", name);
        return new ParticleTriggeredEffect(effect);
    }
    IParticlesEffectMaps* EffectMaps() override {
        sc4::cSC4EffectMaps* maps = g_manager ? g_manager->GetEffectMaps() : nullptr;
        return maps ? new ParticleEffectMaps(maps) : nullptr;
    }
};
ParticlesEffectsHost g_particleEffects;

}  // namespace

bool RunSnowCheat(const char* text) {
    if (!g_manager || !text) return false;
    cRZCmdLine line(text);
    const bool done = g_manager->DoSnowCheat(line);
    std::printf("snowline: overlay %d altitude %.1f (low %.1f high %.1f bias %.1f)\n", g_manager->SnowlineEffectId(),
                g_manager->SnowlineAltitude(), g_manager->SnowlineLow(), g_manager->SnowlineHigh(), g_manager->SnowlineBias());
    return done;
}

namespace {
// SC4_EFFECTDUMP=name,name: what the named effects are made of (their records, the component descriptions behind them and the
// effects a sequence plays), printed once when the manager comes up.
void DumpEffect(const sc4::cSC4EffectsCollection& collection, const std::string& name, int depth, std::set<std::string>& seen) {
    std::string key = name;
    for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::string pad(static_cast<std::size_t>(depth) * 2, ' ');
    const auto range = collection.EffectNames().equal_range(key);
    if (range.first == range.second) { std::fprintf(stderr, "fxdump: %s%s: no such effect\n", pad.c_str(), name.c_str()); return; }
    if (!seen.insert(key).second) { std::fprintf(stderr, "fxdump: %s%s: (shown above)\n", pad.c_str(), name.c_str()); return; }
    for (auto it = range.first; it != range.second; ++it) {
        const cSC4EffectDescription& d = collection.Effects()[static_cast<std::size_t>(it->second)];
        std::fprintf(stderr, "fxdump: %s%s [%d]: flags %llx version %u start message %08x %08x %08x, %zu records, %zu events\n", pad.c_str(), name.c_str(), it->second,
                     static_cast<unsigned long long>(d.id), d.version, d.values[0], d.values[1], d.values[2], d.records.size(), d.events.size());
        for (const auto& r : d.records) {
            std::fprintf(stderr, "fxdump: %s  record kind %u type %llx index %d '%s' lod %u..%u count %u spacing %u group %u chance %u at (%.1f, %.1f, %.1f) scale %.2f\n", pad.c_str(),
                         r.kind, static_cast<unsigned long long>(r.type), r.intValue, r.name.c_str(), r.flagA, r.flagB, r.shortA, r.shortB, r.shortC, r.shortD,
                         r.transform.translation[0], r.transform.translation[1], r.transform.translation[2], r.transform.scale);
            if (r.kind == 2) DumpEffect(collection, r.name, depth + 2, seen);
            if (r.kind == 0 && r.intValue >= 0 && static_cast<std::size_t>(r.intValue) < collection.Particles().size()) {
                const cSC4ParticlesDescription& p = collection.Particles()[static_cast<std::size_t>(r.intValue)];
                std::fprintf(stderr, "fxdump: %s    particles flags %08llx flags8 %02llx flag10 %02x/%04x max %u life %.2f..%.2f model ids %zu name '%s' terrain drag %.2f bounce %.2f %.2f %.2f %.2f %.2f %.2f %.2f height %.1f..%.1f\n",
                             pad.c_str(), static_cast<unsigned long long>(p.flags), static_cast<unsigned long long>(p.flags8), p.flag10, p.flag10High, p.maxParticles, p.lifetimeMin,
                             p.lifetimeMax, p.modelIds.size(), p.name.c_str(), p.terrainDrag, p.terrainBounce[0], p.terrainBounce[1], p.terrainBounce[2], p.terrainBounce[3],
                             p.terrainBounce[4], p.terrainBounce[5], p.terrainBounce[6], p.heightMin, p.heightMax);
                for (const auto& timed : p.timedEffects) {
                    std::fprintf(stderr, "fxdump: %s      timed effect '%s' at %.2f\n", pad.c_str(), timed.name.c_str(), timed.time);
                    if (!timed.name.empty()) DumpEffect(collection, timed.name, depth + 4, seen);
                }
                if (p.flag10 & 1) {
                    DumpEffect(collection, p.name + "_slave", depth + 4, seen);
                    DumpEffect(collection, p.name + "_death", depth + 4, seen);
                }
            }
            if (r.kind < 3 || r.kind - 3 >= collection.ComponentDescs().size() || r.intValue < 0) continue;
            const auto& table = collection.ComponentDescs()[r.kind - 3].descriptions;
            if (static_cast<std::size_t>(r.intValue) >= table.size()) continue;
            sc4::cISC4ComponentDescription* c = table[static_cast<std::size_t>(r.intValue)].get();
            if (auto* b = dynamic_cast<sc4::cSC4BrushDescription*>(c))
                std::fprintf(stderr, "fxdump: %s    brush %#x rate %.3f life %.3f oneshot %u zoom %d strength %.3f..%.3f width %.3f..%.3f level %.1f\n", pad.c_str(), b->id, b->f18, b->f1c,
                             b->flag, static_cast<int>(b->u24), b->v28.x, b->v28.y, b->v30.x, b->v30.y, b->f38);
            else if (auto* s = dynamic_cast<sc4::cSC4ScrubberDescription*>(c))
                std::fprintf(stderr, "fxdump: %s    scrubber u18 %#x u20 %#x u24 %#x u28 %u f2c %.3f f30 %.3f u34 %#x u38 %#x u3c %#x u40 %#x u44 %#x u48 %#x f4c %.2f v50 (%.2f, %.2f) f58 %.3f f5c %.3f\n",
                             pad.c_str(), s->u18, s->u20, s->u24, s->u28, s->f2c, s->f30, s->u34, s->u38, s->u3c, s->u40, s->u44, s->u48, s->f4c, s->v50.x, s->v50.y, s->f58, s->f5c);
            else if (auto* a = dynamic_cast<sc4::cSC4AttractorDescription*>(c))
                std::fprintf(stderr, "fxdump: %s    attractor '%s' flag %d\n", pad.c_str(), a->name.c_str(), a->flag);
            else if (auto* snd = dynamic_cast<sc4::cSC4SoundDescription*>(c))
                std::fprintf(stderr, "fxdump: %s    sound %08x flags %#x interval %.2f duration %.2f\n", pad.c_str(), snd->soundId, snd->flags, snd->interval, snd->duration);
            else if (auto* cam = dynamic_cast<sc4::cSC4CameraDescription*>(c))
                std::fprintf(stderr, "fxdump: %s    camera flags %#x zoom %u rotation %u radius %.1f\n", pad.c_str(), cam->flags, cam->zoom, cam->rotation, cam->radius);
            else if (auto* q = dynamic_cast<sc4::cSC4SequenceDescription*>(c)) {
                std::fprintf(stderr, "fxdump: %s    sequence value %#x, %zu items\n", pad.c_str(), q->value, q->items.size());
                for (const auto& item : q->items) {
                    std::fprintf(stderr, "fxdump: %s      item %.2f..%.2f '%s'\n", pad.c_str(), item.range.x, item.range.y, item.name.c_str());
                    if (!item.name.empty()) DumpEffect(collection, item.name, depth + 4, seen);
                }
            }
        }
        for (const auto& e : d.events)
            std::fprintf(stderr, "fxdump: %s  event type %llx '%s' delay %.2f flags %#x\n", pad.c_str(), static_cast<unsigned long long>(e.type), e.name.c_str(), e.delay, e.flags);
    }
}

}  // namespace

// The manager's host and the services its effects reach (the particle systems' terrain, cells, textures and effects, the effect
// components, the models): installed at start-up, before any city creates its manager (the manager keeps the host it was made with).
void InstallEffectsManagerHost() {
    SetParticlesTerrain(&g_terrain);
    SetParticlesCity(&g_cityCells);
    SetParticlesOccupants(&g_particleOccupants);
    SetParticlesTextures(&g_textures);
    SetParticlesEffects(&g_particleEffects);
    sc4::SetEffectsHost(&g_componentsHost);
    // cSC4VisualEffect::SetTransforms, effects that follow the view rotation (flag 1): the city view's zoom and rotation
    // (SC4ViewUtilities::GetZoomAndRotation). Without it every such effect faced rotation 0 whatever the camera did.
    sc4::GetVisualEffectServices().zoomAndRotation = [](int& zoom, std::uint32_t& rotation) {
        int viewRotation = 0;
        sc4::cSC43DRender* render = CityRenderer();
        if (SC4ViewUtilities* view = render ? render->GetViewUtilities() : nullptr) view->GetZoomAndRotation(zoom, viewRotation);
        rotation = static_cast<std::uint32_t>(viewRotation);
    };
    // cSC4VisualEffect::SetModelFromOccupant: the occupant's first model instance and its transform (the demolition effects
    // hand the building's or tree's model to their geometry-sourced particles).
    sc4::GetVisualEffectServices().firstModel = [](sc4::cISC4Occupant* occupant, void*& model, cS3DTransform& transform) {
        sc4::cISC43DPlaceableObject* placeable = occupant ? occupant->GetPlaceableObject() : nullptr;
        if (!placeable || placeable->GetModelCount() < 1) return false;
        sc4::cIS3DModelInstance* models[16] = {};   // the placeable keeps the s3d instances under its own view type (borrowed)
        std::uint32_t count = 16;
        placeable->GetModels(models, count);
        if (count == 0 || !models[0]) return false;
        auto* instance = reinterpret_cast<s3d::cIS3DModelInstance*>(models[0]);
        instance->GetTransform(transform);
        // A network piece is its own model instance in the original: GetModelInstances (i386 0x001335fa) sets the transform's
        // translation from the piece's position first. Without it the piece's transform is the identity and its demolition debris
        // and smoke start at the map origin.
        if (auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant)) network->GetModelInstanceTransform(transform);
        model = instance;
        return true;
    };
    // cSC4ParticlesEffect::SetModel: the same model instance answers its local bounds (the emission box of the fire and smoke
    // that rise from a burning building).
    SetParticlesModelBounds([](void* model, cS3DBoundingBox& bounds) {
        static_cast<s3d::cIS3DModelInstance*>(model)->GetBounds(bounds);
        return true;
    });
    sc4::SetModelParticlesHost(&g_models);
    InstallEffectComponentHosts();            // the scrubber, attractor and sequence classes and the brush component's terrain
    sc4::SetEffectsManagerHost(&g_host);
}

// cSC4City::Init / Shutdown, slot 0x18 / 0x20 of the effects manager component (NativeCityComponents.cpp dispatches here). Init loads
// the packed library, attaches the effects pass to the renderer and registers the messages, the cheats and the tick; the city posts
// "effects active" (0xab96b05f) after its Init and the camera's first view-change message sets the level of detail.
bool CityComponentInit_cSC4EffectsManager(cIGZUnknown* object, bool init) {
    auto* manager = dynamic_cast<sc4::cSC4EffectsManager*>(object);
    if (!manager) return false;
    if (!init) {
        manager->Shutdown();
        if (g_manager == manager) g_manager = nullptr;
        return true;
    }
    g_debug = std::getenv("SC4_DEBUG") != nullptr;
    g_manager = manager;
    manager->Init();
    if (g_debug)
        std::fprintf(stderr, "effects: manager up, %zu effects, %zu bindings\n", manager->Collection().Effects().size(),
                     manager->EffectBindings().size());
    if (const char* part = std::getenv("SC4_EFFECTNAMES")) {   // every effect name that holds the given text
        for (const auto& entry : manager->Collection().EffectNames())
            if (entry.first.find(part) != std::string::npos) std::fprintf(stderr, "fxname: %s [%d]\n", entry.first.c_str(), entry.second);
        for (const auto& trigger : manager->Collection().MessageTriggers())   // the effects a posted message starts
            if (trigger.name.find(part) != std::string::npos) std::fprintf(stderr, "fxtrigger: message %08x -> %s\n", trigger.message, trigger.name.c_str());
    }
    if (std::getenv("SC4_EFFECTFLASHES")) {   // every effect with a screen flash (event type 4) or lighting tint (8) event
        for (const auto& entry : manager->Collection().EffectNames()) {
            if (entry.second < 0 || static_cast<std::size_t>(entry.second) >= manager->Collection().Effects().size()) continue;
            for (const auto& event : manager->Collection().Effects()[static_cast<std::size_t>(entry.second)].events)
                if ((event.type & 1) == 0 && (event.type & 0xc) != 0)
                    std::fprintf(stderr, "fxflash: %s [%d] %s light %u%s\n", entry.first.c_str(), entry.second, (event.type & 4) ? "flash" : "tint",
                                 static_cast<unsigned>(event.flags), (event.type & 2) ? " at-point" : "");
        }
    }
    if (std::getenv("SC4_EFFECTBINDINGS")) {   // every (group, type) key the data binds to an effect name
        for (const auto& binding : manager->Collection().EffectBindings())
            std::fprintf(stderr, "fxbinding: %08x %08x %s\n", binding.second.id, binding.second.value, binding.first.c_str());
    }
    if (const char* names = std::getenv("SC4_EFFECTDUMP")) {
        std::set<std::string> seen;
        std::string list = names;
        for (std::size_t at = 0; at <= list.size();) {
            const std::size_t comma = std::min(list.find(',', at), list.size());
            if (comma > at) DumpEffect(manager->Collection(), list.substr(at, comma - at), 0, seen);
            at = comma + 1;
        }
    }
    return true;
}

// The renderer shuts down (leaving the city): the effects pass leaves it. The manager itself shuts down in the city's pass.
void DetachEffects() {
    if (g_render) g_render->RemoveViewObject(&g_pass);
    g_render = nullptr;
    if (SL::spMS2) static_cast<cGZMessageServer2*>(SL::spMS2)->DropFree();   // what waits for the windows goes before the pools
    g_records.Clear();
}

// The end of the city's step (built-in mod "simthread"), also while the simulation is paused.
void RecordEffects() {
    if (!g_manager || !g_render || !g_records.Wanted()) return;
    platform::AssertCityOwner("RecordEffects");
    g_records.Record(EffectsView(g_records.Context()), MoveEffects);
}
void AskEffectsRecord() {
    if (g_manager && g_render) g_records.Ask(*g_render->GetDrawContext());
}
bool TakeEffectsRecord() { return g_records.Take(); }
std::size_t EffectsRecordBytes() { return g_records.HeldBytes(); }

sc4::ITerrainEffect* CreateTerrainEffect(std::uint32_t group, std::uint32_t type) {
    if (!g_manager) {
        if (std::getenv("SC4_FXDEBUG")) std::fprintf(stderr, "effects: terrain effect %08x/%08x: no manager\n", group, type);
        return nullptr;
    }
    sc4::cSC4VisualEffect* effect = nullptr;
    const bool ok = g_manager->CreateVisualEffect(group, type, &effect) && effect;
    if (g_debug) {
        static int shown = 0;
        if (shown++ < 8 || std::getenv("SC4_FXDEBUG")) std::fprintf(stderr, "effects: terrain effect %08x/%08x -> %s (slot %d)\n", group, type, ok ? "made" : "none", ok ? effect->Slot() : -1);
    }
    if (!ok) return nullptr;
    if (effect->Slot() < 0) {   // a binding without a usable description: nothing would draw
        effect->Release();
        return nullptr;
    }
    return new TerrainEffect(effect);
}

bool HasNamedEffect(const char* name) { return g_manager && g_manager->HasVisualEffect(name); }

// The region screen's own effects manager (Windows cSC4WinRegionScreen +0x258, GZCOM 0x49822f75, made and Init'ed by
// InitApplicationServices 0x007acc90 after the region renderer is SL::spRenderer): the same host as a city's, its pass in the
// region renderer. A city and the region screen never run at once; with a city's manager up nothing is made.
sc4::cSC4EffectsManager* StartRegionEffects(sc4::cSC43DRender* render) {
    if (g_manager || !render) return nullptr;
    g_debug = std::getenv("SC4_DEBUG") != nullptr;
    InstallEffectsManagerHost();   // a first region screen comes before any city installs it (the manager keeps the host it is made with)
    auto* manager = new sc4::cSC4EffectsManager();
    manager->AddRef();
    g_regionRender = render;
    g_manager = manager;
    manager->Init();
    SL::spEffectsManager = manager;
    if (g_debug) std::fprintf(stderr, "effects: region manager up, %zu effects\n", manager->Collection().Effects().size());
    return manager;
}
void StopRegionEffects(sc4::cSC4EffectsManager* manager) {
    if (!manager) return;
    manager->Shutdown();
    if (SL::spEffectsManager == manager) SL::spEffectsManager = nullptr;
    if (g_manager == manager) g_manager = nullptr;
    g_regionRender = nullptr;
    manager->Release();
}

sc4::cSC4VisualEffect* CreateNamedEffect(const char* name) {
    if (!name || !g_manager) return nullptr;
    sc4::cSC4VisualEffect* effect = nullptr;
    if (!g_manager->CreateVisualEffect(name, &effect) || !effect) return nullptr;
    return effect;
}

sc4::cSC4VisualEffect* CreateKeyedEffect(std::uint32_t group, std::uint32_t type) {
    if (!g_manager) return nullptr;
    sc4::cSC4VisualEffect* effect = nullptr;
    const bool ok = g_manager->CreateVisualEffect(group, type, &effect) && effect;
    if (std::getenv("SC4_FXDEBUG")) {
        std::string name = "-";
        if (ok)
            for (const auto& entry : g_manager->Collection().EffectNames())
                if (entry.second == effect->Slot()) { name = entry.first; break; }
        std::fprintf(stderr, "effects: keyed effect %08x/%08x -> %s %s\n", group, type, ok ? "made" : "none", name.c_str());
    }
    return ok ? effect : nullptr;
}

int StartNamedEffect(const char* name, float x, float y, float z) {
    if (!g_manager) return -1;
    sc4::cSC4VisualEffect* effect = nullptr;
    if (!g_manager->CreateVisualEffect(name, &effect) || !effect) return 0;
    cS3DTransform source;   // identity rotation, translation, scale 1
    source.flags = 1;
    source.changeCounter = 1;
    source.translation[0] = x;
    source.translation[1] = y;
    source.translation[2] = z;
    effect->SetSourceTransform(source);
    effect->Start(0);
    effect->Release();
    return 1;
}

}  // namespace native

namespace native {
// The effects manager's effect maps (its QueryInterface 0x0a5eaa1a answers the maps at +0x1060), or null.
sc4::cSC4EffectMaps* EffectMaps() { return g_manager ? g_manager->GetEffectMaps() : nullptr; }
}  // namespace native

namespace native {
// Kit verb "particlehits [X Z]": how many particles asked the occupant manager for a building in their box and how many it
// stopped; with a cell, the same question for a particle 2 m above the cell's center and one 500 m above it.
void NativeParticleCollisionReport(int cellX, int cellZ) {
    std::printf("particlehits: %llu building-collision queries, %llu particles stopped by a building or prop\n",
                static_cast<unsigned long long>(g_particleOccupants.queries.load()), static_cast<unsigned long long>(g_particleOccupants.hits.load()));
    if (cellX >= 0 && cellZ >= 0) {
        sc4::cSTETerrain* t = CityTerrain();
        const float x = (static_cast<float>(cellX) + 0.5f) * 16.0f, z = (static_cast<float>(cellZ) + 0.5f) * 16.0f;
        const float ground = t ? t->GetAltitude(x, z) : 0.0f;
        for (const float above : {2.0f, 500.0f}) {
            const cS3DVector3 lo{x - 1.0f, ground + above - 1.0f, z - 1.0f}, hi{x + 1.0f, ground + above + 1.0f, z + 1.0f};
            std::printf("particlehits: cell %d,%d at %.0f m above the ground: %s\n", cellX, cellZ, above,
                        g_particleOccupants.BuildingInBox(lo, hi) ? "a building or prop stops it" : "free");
        }
    }
}
}  // namespace native
