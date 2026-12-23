#include "app/NativeCity.h"
#include "gz/cGZMessageServer2.h"
#include "platform/RandomSeed.h"
#include "sc4/Simulator.h"
#include "app/NativeZoneDeveloperHost.h"
#include "app/NativeAudio.h"
#include "app/NativeAutomata.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <map>
#include <vector>

#include "gz/cGZPersistResourceManager.h"
#include "rz/cRZMessage2Standard.h"
#include "s3d/ModelInstance.h"
#include "s3d/ModelInstanceAnimatedSprite.h"
#include "s3d/S3DMath.h"
#include "s3d/S3DModel.h"
#include "sc4/AutomataManager.h"
#include "sc4/Automaton.h"
#include "sc4/ModelRegEffects.h"
#include "sc4/TrafficAutomaton.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/Render3D.h"
#include "app/NativeCityView.h"
#include "app/NativeEffects.h"
#include "s3d/ModelProcessor.h"
#include "sc4/LightingManager.h"
#include "sc4/ViewUtilities.h"
#include "sc4/AutomataStates.h"
#include "sc4/VisualEffect.h"
#include "sc4/ServiceLocator.h"
#include "sc4/OccupantManager.h"
#include "sc4audio/AEMSEvents.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {
bool NativeCurrentInputControlIsPlayerDrive();   // app/NativePlayerDrive.cpp
sc4::cSC4AutomataController* NativeFindAttraction(sc4::cISC4Occupant* occupant, cS3DVector3* direction, float* distance, float* strength);   // app/NativeAutomataControllerHost.cpp
sc4::IAutomatonGroupTemplate* NativeFindAutomatonGroup(std::uint32_t id);                                                                  // app/NativeAutomataManagerHost.cpp
s3d::cS3DModelInstanceAnimatedSprite* NativeCreateSpriteInstance(const cGZPersistResourceKey& key);   // app/NativeSprites.cpp
sc4::IAutomatonEffects* NativeNewModelRegEffects();                                                   // app/NativeModelRegEffects.cpp
sc4::cSC4VisualEffect* NativeRegEffectVisual(sc4::IRegEffect* effect);
sc4::cSC4Automaton* NativePlayerDriveAutomaton();                                                   // app/NativePlayerDrive.cpp                                // app/NativeModelRegEffects.cpp
namespace {
using namespace sc4;

constexpr std::uint32_t kGZIID_cIS3DResModel = 0x9ad0e7e3;

sc4::cSC43DRender* g_render = nullptr;
// The current city: SL::spCity, as the original asks (a pointer kept from an earlier city outlives it).
sc4::cSC4City* CurrentCity() { return dynamic_cast<sc4::cSC4City*>(SL::spCity); }
// The automata a save restored into the city's four automata managers, minus the ones flagged 0x8000: read from the
// managers each time, without a reference (the managers own them; a held reference outlived the city).
std::vector<sc4::cSC4Automaton*> RestoredAutomata(sc4::cSC4City* city, int* skipped = nullptr) {
    std::vector<sc4::cSC4Automaton*> out;
    if (!city) return out;
    for (sc4::CityComponent component : {sc4::CityComponent::VehicleManager, sc4::CityComponent::PedestrianManager, sc4::CityComponent::AircraftManager,
                                         sc4::CityComponent::WatercraftManager}) {
        for (void* raw : LoadedAutomataOf(city->GetComponent(component))) {
            auto* automaton = static_cast<sc4::cSC4Automaton*>(raw);
            if (automaton->CheckAutomataFlag(0x8000)) {
                if (skipped) ++*skipped;
                continue;
            }
            out.push_back(automaton);
        }
    }
    return out;
}
std::chrono::steady_clock::time_point g_lastTick = std::chrono::steady_clock::now();
[[maybe_unused]] int g_zoom = 5;
std::vector<s3d::cIS3DModelInstance*> g_pending;   // models made before the renderer existed

// One model instance of an automaton (the interface the recovered class drives).
class AutomatonModel final : public IAutomatonModel {
public:
    // `animated` is the same instance's animated interface when it has one (the sprites: frames, opacity, view).
    explicit AutomatonModel(s3d::cIS3DModelInstance* instance, s3d::cIS3DModelInstanceAnimated* animated = nullptr)
        : instance_(instance), animated_(animated) {}
    // The registration points of the model resource the instance was made from, in the effects collection's form.
    void SetRegPoints(const s3d::RegPointTable* table) {
        regPoints_.clear();
        if (!table) return;
        for (const auto& entry : *table) {
            sc4::RegPointFrames& frames = regPoints_[entry.first];
            frames.reserve(entry.second.size());
            for (const s3d::RegPoint& p : entry.second) frames.push_back(sc4::RegPointTransform{{p.v[0], p.v[1], p.v[2]}, {p.v[3], p.v[4], p.v[5]}, p.v[6]});
        }
    }
    const sc4::RegPointMap* RegPoints() const { return regPoints_.empty() ? nullptr : &regPoints_; }
    s3d::cIS3DModelInstance* Instance() const { return instance_; }
    void AddRef() override { ++refs_; }
    void Release() override { if (--refs_ <= 0) { instance_->Release(); delete this; } }
    void GetBounds(float* minXyz, float* maxXyz) override {
        cS3DBoundingBox box;
        instance_->GetBounds(box);
        for (int i = 0; i < 3; ++i) { minXyz[i] = box.min[i]; maxXyz[i] = box.max[i]; }
    }
    void GetWorldBounds(float* minXyz, float* maxXyz) override {
        cS3DBoundingBox box;
        instance_->GetWorldBounds(box);
        for (int i = 0; i < 3; ++i) { minXyz[i] = box.min[i]; maxXyz[i] = box.max[i]; }
    }
    void GetTransform(cS3DTransform& out) override { instance_->GetTransform(out); }
    void SetOwner(cIGZUnknown* owner) override { instance_->SetOwner(owner); }
    void SetProperties(int properties) override { instance_->SetProperties(properties); }
    void SetTransform(const cS3DTransform& transform) override { instance_->SetTransform(transform); }
    // cS3DModelInstanceAnimated::SetOrientation(dir, up) (i386 0x00138bde) = cS3DTransform::SetRotation (0x00660144): only the
    // rotation changes (z = dir, x = up x z, y = z x x; flag 4, the change counter bumps).
    void SetOrientation(const cS3DVector3& direction, const cS3DVector3& up) override {
        cS3DTransform transform;
        instance_->GetTransform(transform);
        nS3D::SetOrientationForwardUp(transform, direction, up);
        instance_->SetTransform(transform);
    }
    void SetOpacity(float opacity, bool translucent) override { if (animated_) animated_->SetOpacity(translucent, opacity); }
    void SetAutoFrameRate(float rate) override { if (animated_) animated_->SetAutoFrameRate(rate); }
    void UpdateAnimation(float elapsed) override { if (animated_) animated_->DoAutoFrameUpdate(elapsed); }
    int GetFrame() const override { return animated_ ? animated_->GetFrame() : 0; }
    int GetFrameCount() const override { return animated_ ? animated_->GetFrameCount() : 1; }
    void SetFrame(int frame) override { if (animated_) animated_->SetFrame(frame); }
    void SetZoomAndRotation(int zoom, int rotation) override { if (animated_) animated_->SetZoomAndRotation(zoom, rotation); }
    void SetPlayMode(s3d::PlayMode mode) override { if (animated_) animated_->SetPlayMode(mode); }
    float GetOpacity() const override { return instance_->GetDrawAttributes().shade[3]; }
    void AddDrawFlagsAndShade(std::uint32_t flags, const float* shade) override {
        s3d::SC4DrawAttributes attributes = instance_->GetDrawAttributes();
        attributes.flags |= flags;
        for (int i = 0; i < 4; ++i) attributes.shade[i] = shade[i];
        instance_->SetDrawAttributes(attributes);
    }
    bool InitModelProcessor() override {
        if (!processor_) processor_ = std::make_unique<s3d::cS3DModelProcessor>();
        return processor_->SetModel(instance_);
    }
    void ReleaseModelProcessor() override { if (processor_) processor_->SetModel(nullptr); }
    bool HasProcessorModel() const override { return processor_ && processor_->Model(); }
    void LightModel() override {
        if (processor_ && processor_->Model())
            processor_->LightModel(dynamic_cast<sc4::cISC4LightingManager*>(SL::spLightingManager), false);
    }

private:
    s3d::cIS3DModelInstance* instance_;
    s3d::cIS3DModelInstanceAnimated* animated_;
    std::unique_ptr<s3d::cS3DModelProcessor> processor_;   // the automaton's +0xd0 processor (the ghost's)
    sc4::RegPointMap regPoints_;
    int refs_ = 1;
};

sc4::cSTETerrain* Terrain() {
    if (!CurrentCity()) return nullptr;
    cIGZUnknown* object = CurrentCity()->GetComponent(sc4::CityComponent::Terrain);
    void* serializable = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &serializable)) return nullptr;
    auto* terrain = static_cast<sc4::cSTETerrain*>(static_cast<cIGZSerializable*>(serializable));
    static_cast<cIGZSerializable*>(serializable)->Release();
    return terrain;
}

cSC4TrafficNetworkMap* NetworkMap() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::TrafficNetwork) : nullptr;
    return object ? dynamic_cast<cSC4TrafficNetworkMap*>(object) : nullptr;
}

// The collide state's attachment: the vehicle's collide effect. Detach is the effect's Stop (i386 vslot 0x10, 1 when the
// state ends); the reference goes with the attachment.
class CollideEffect final : public sc4::IAutomataStateAttachment {
public:
    explicit CollideEffect(sc4::cSC4VisualEffect* effect) : effect_(effect) {}   // takes the effect's reference
    ~CollideEffect() { effect_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ <= 1) { delete this; return 0; }
        return --refs_;
    }
    void Detach(bool final) override { effect_->Stop(final ? 1 : 0); }
    sc4::cSC4VisualEffect* Effect() const { return effect_; }
private:
    sc4::cSC4VisualEffect* effect_;
    std::uint32_t refs_ = 1;
};

class AutomataHost final : public IAutomatonHost {
public:
    IAutomatonModel* CreateModel(const cGZPersistResourceKey& key) override {
        if (key.type == s3d::kGZIID_cIS3DResSpriteAnim) {   // a sprite animation (GetAnimatedModelFromResourceKey's first branch)
            s3d::cS3DModelInstanceAnimatedSprite* sprite = NativeCreateSpriteInstance(key);
            IAutomatonModel* model = sprite ? new AutomatonModel(sprite->AsModelInstance(), sprite) : nullptr;
            if (ModelTrace()) std::fprintf(stderr, "automata: model %p created from sprite %08x\n", static_cast<void*>(model), key.instance);
            return model;
        }
        void* resource = nullptr;
        if (!SL::spRM || !SL::spRM->GetResource(key, kGZIID_cIS3DResModel, &resource, 0, nullptr) || !resource) return nullptr;
        auto* res = static_cast<s3d::cIS3DResModel*>(resource);
        static const bool frozen = std::getenv("SC4_STATICAUTOMATA") != nullptr;   // A/B: every model stays on its first frame
        if (res->FrameCount() > 1 && !frozen) {   // a model with animation frames plays them (the original makes every automaton model animated)
            res->Release();
            return CreateAnimatedModel(key);
        }
        s3d::cIS3DModelInstance* instance = nullptr;
        const bool ok = res->CreateModelInstance(0, &instance);
        const s3d::RegPointTable* regPoints = res->RegPoints();   // the instance keeps the resource
        res->Release();
        if (std::getenv("SC4_DEBUG")) { static int shown = 0; if (shown++ < 4) std::fprintf(stderr, "automata: model %08x/%08x/%08x -> %s\n", key.type, key.group, key.instance, ok && instance ? "ok" : "none"); }
        AutomatonModel* model = ok && instance ? new AutomatonModel(instance) : nullptr;
        if (model) model->SetRegPoints(regPoints);
        if (ModelTrace()) std::fprintf(stderr, "automata: model %p created from %08x\n", static_cast<void*>(model), key.instance);
        return model;
    }
    // GetAnimatedModelFromResourceKey's model branch: the instance whose meshes follow the model's animation frames.
    IAutomatonModel* CreateAnimatedModel(const cGZPersistResourceKey& key) override {
        if (key.type == s3d::kGZIID_cIS3DResSpriteAnim) return CreateModel(key);
        void* resource = nullptr;
        if (!SL::spRM || !SL::spRM->GetResource(key, kGZIID_cIS3DResModel, &resource, 0, nullptr) || !resource) return nullptr;
        auto* res = static_cast<s3d::cIS3DResModel*>(resource);
        s3d::cIS3DModelInstanceAnimated* animated = nullptr;
        const bool ok = res->CreateAnimatedModelInstance(0, &animated);
        const int rate = res->FrameRate();
        const s3d::RegPointTable* regPoints = res->RegPoints();   // the instance keeps the resource
        res->Release();
        AutomatonModel* model = ok && animated ? new AutomatonModel(animated->AsModelInstance(), animated) : nullptr;
        if (model) model->SetRegPoints(regPoints);
        if (ModelTrace()) std::fprintf(stderr, "automata: model %p created animated from %08x, %d frames, rate %d\n", static_cast<void*>(model), key.instance, model ? model->GetFrameCount() : 0, rate);
        return model;
    }
    void DestroyModel(IAutomatonModel* model) override {
        if (ModelTrace()) std::fprintf(stderr, "automata: model %p destroyed\n", static_cast<void*>(model));
        if (model) model->Release();
    }
    IAutomatonEffects* CreateEffects() override { return NativeNewModelRegEffects(); }
    void DestroyEffects(IAutomatonEffects* effects) override { delete effects; }
    bool AddModelToRenderer(IAutomatonModel* model) override {
        auto* instance = static_cast<AutomatonModel*>(model)->Instance();
        if (std::getenv("SC4_DEBUG")) { static int n = 0; if (n++ < 3) { cS3DTransform t; instance->GetTransform(t); std::fprintf(stderr, "automata: insert model %p render %p pos %.1f %.1f %.1f\n", static_cast<void*>(instance), static_cast<void*>(g_render), t.translation[0], t.translation[1], t.translation[2]); } }
        if (!g_render) { g_pending.push_back(instance); return true; }
        const bool inserted = g_render->InsertModel(instance);
        if (ModelTrace()) { cS3DTransform t; instance->GetTransform(t); std::fprintf(stderr, "automata: model %p insert %d at (%.0f, %.1f, %.0f)\n", static_cast<void*>(model), inserted ? 1 : 0, t.translation[0], t.translation[1], t.translation[2]); }
        return inserted;
    }
    bool RemoveModelFromRenderer(IAutomatonModel* model) override {
        auto* instance = static_cast<AutomatonModel*>(model)->Instance();
        for (auto it = g_pending.begin(); it != g_pending.end(); ++it) if (*it == instance) { g_pending.erase(it); return true; }
        const bool removed = g_render && g_render->RemoveModel(instance);
        if (ModelTrace()) std::fprintf(stderr, "automata: model %p remove %d\n", static_cast<void*>(model), removed ? 1 : 0);
        return removed;
    }
    static bool ModelTrace() { static const bool on = std::getenv("SC4_MODELDEBUG") != nullptr; return on; }   // every renderer insert / remove
    // The renderer keeps every model in a grid by where it stands: a model that moved is filed again.
    void MoveModelInRenderer(IAutomatonModel* model) override {
        static const bool off = std::getenv("SC4_NOMODELMOVE") != nullptr;   // A/B: models stay filed where they were inserted
        if (g_render && model && !off) g_render->MoveModel(static_cast<AutomatonModel*>(model)->Instance());
    }
    void ChangeModelInRenderer(IAutomatonModel* model, int change) override {
        static const bool off = std::getenv("SC4_NOMODELMOVE") != nullptr;
        if (g_render && model && !off) g_render->ChangeModel(static_cast<AutomatonModel*>(model)->Instance(), change);
    }
    // SL::spOccupantManager (Windows cSC4Automaton::PlaceInOccupantManager 0x00507f45 / 0x00507ef2, FinishMove 0x005086d7):
    // InsertOccupant(occupant, 0), RemoveOccupant(occupant, false, 0), MoveOccupant(occupant, false). In the manager an
    // automaton is announced like every occupant (0x99ef1142 / 0x99ef1143) and found by the box and position queries.
    template <class F> static bool WithOccupantManager(F&& f) {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_cISC4OccupantManager, &raw) || !raw) return false;
        auto* manager = static_cast<cISC4OccupantManager*>(raw);
        const bool ok = f(*manager);
        manager->Release();
        return ok;
    }
    bool InsertOccupant(cISC4Occupant* occupant) override {
        return WithOccupantManager([&](cISC4OccupantManager& m) { return m.InsertOccupant(occupant, 0); });
    }
    void RemoveOccupant(cISC4Occupant* occupant) override {
        WithOccupantManager([&](cISC4OccupantManager& m) { return m.RemoveOccupant(occupant, false, 0); });
    }
    bool RefreshOccupant(cISC4Occupant* occupant) override {
        return WithOccupantManager([&](cISC4OccupantManager& m) { return m.MoveOccupant(occupant, false); });
    }
    void OccupantManagerCell(float x, float z, std::int32_t& cellX, std::int32_t& cellZ) override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(kGZIID_cISC4OccupantManager, &raw) || !raw) return;
        auto* manager = static_cast<cISC4OccupantManager*>(raw);
        int cx = cellX, cz = cellZ;
        manager->PositionToOccupantManagerCell(x, z, cx, cz);
        cellX = cx;
        cellZ = cz;
        manager->Release();
    }
    bool HasCity() override { return CurrentCity() != nullptr; }
    float CitySizeX() override { auto* t = Terrain(); return t ? static_cast<float>(t->CellCountX()) * 16.0f : 0.0f; }
    float CitySizeZ() override { auto* t = Terrain(); return t ? static_cast<float>(t->CellCountZ()) * 16.0f : 0.0f; }
    float TerrainHeight(float x, float z) override { auto* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    bool ConstrainVectorToNetworkTile(const cS3DVector3& from, cS3DVector3& point, std::uint32_t flags) override {
        cSC4TrafficNetworkMap* map = NetworkMap();
        return map && map->ConstrainVectorToNetworkTile(from, point, flags);
    }
    float RoadAltitude(float x, float z) override {
        cSC4TrafficNetworkMap* map = NetworkMap();
        return map ? map->GetRoadAltitude(x, z) : TerrainHeight(x, z);
    }
    // cSC4Automaton::MoveTo (i386): an automaton that avoids roads / lots leaves when it lands on a network tile (traffic map
    // vslot 0x38 SafeGetTileInfoAtCell) or a lot (spLotManager vslot 0x14 GetLot(x, z, false)).
    bool NetworkAt(int x, int z) override { cSC4TrafficNetworkMap* map = NetworkMap(); return map && map->SafeGetTileInfoAtCell(x, z) != nullptr; }
    bool LotAt(int x, int z) override { return native::NativeLotAtCell(x, z, false) != nullptr; }
    // traffic network map vslot 0xb0 (Mac i386): a step that would leave the road tiles is pulled back onto them
    void PlaceOnNetwork(const cS3DVector3& from, cS3DVector3& to, std::uint32_t mask) override {
        static const bool off = std::getenv("SC4_NOROADCONSTRAINT") != nullptr;   // A/B switch
        if (off) return;
        if (cSC4TrafficNetworkMap* map = NetworkMap()) map->ConstrainVectorToNetworkTile(from, to, mask);
    }
    cSC4AutomataController* FindAttraction(cISC4Occupant* occupant, cS3DVector3* direction, float* distance, float* strength) override {
        static const bool off = std::getenv("SC4_NOATTRACTION") != nullptr;   // A/B switch
        return off ? nullptr : NativeFindAttraction(occupant, direction, distance, strength);
    }
    IAutomatonGroupTemplate* FindAutomataGroup(std::uint32_t id) override { return NativeFindAutomatonGroup(id); }
    // SL::spSimulator: Windows vslot 0x44 IsEmergencyPaused || !vslot 0x3c IsPaused (no simulator: allowed)
    bool AnimationUpdateAllowed() override {
        sc4::cSC4City* city = native::HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Simulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return true;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        bool allowed = true;
        if (serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4Simulator) {
            auto* simulator = static_cast<sc4::cSC4Simulator*>(serializable);
            allowed = simulator->IsEmergencyPaused() || !simulator->IsPaused();
        }
        serializable->Release();
        return allowed;
    }
    float SimSpeedModifier() override { return cSC4AutomataManager::SimSpeedModifier(); }   // cSC4AutomataManager::sfSimSpeedModifier
    // The int global 0x100b21888 = the second value of tuning property 0x4998c900 (the shipped default speed range 80..110 km/h):
    // every new vehicle starts at this speed (cSC4Vehicle ctor), so a wrong value sends the whole traffic flow at it.
    float MaxSpeedUnits() override { return static_cast<float>(AutomataTuning().f21888); }
    float FadeDurationSeconds() override { return AutomataTuning().f219b4; }   // tuning 0x4998c916 (1.0 in the shipped data)
    void PostMessage(cIGZMessage2* message) override { if (SL::spMS2 && message) SL::spMS2->MessagePost(message, false); }
    bool HoldCallback(cIGZMessageTarget2* target, cIGZMessage2* message) override {
        return SL::spMS2 && static_cast<cGZMessageServer2*>(SL::spMS2)->Hold(target, message);
    }
    void CancelCallbacks(cIGZMessageTarget2* target, const cSC4Automaton* automaton) override {
        if (SL::spMS2) static_cast<cGZMessageServer2*>(SL::spMS2)->CancelHeld(target, automaton);
    }
    // cSC4Automaton::AddToCollisionSystem (i386 0x000c0970): the effect by name, placed, given the velocity and the model
    // instance, started.
    sc4::IAutomataStateAttachment* StartCollideEffect(const char* name, const cS3DTransform& source, const cS3DVector3& velocity,
                                                      IAutomatonModel* model) override {
        sc4::cSC4VisualEffect* effect = CreateNamedEffect(name);
        if (!effect) return nullptr;
        effect->SetSourceTransform(source);
        const float v[3] = {velocity.x, velocity.y, velocity.z};
        effect->SetFloatParams(0xf, v, 3);
        auto* adapter = dynamic_cast<AutomatonModel*>(model);
        void* instance = adapter ? static_cast<void*>(adapter->Instance()) : nullptr;
        effect->SetVoidParams(7, &instance, 1);
        effect->Start(0);
        return new CollideEffect(effect);
    }
    void AttachToCollideEffect(sc4::IAutomataStateAttachment* collide, sc4::IRegEffect* effect, const cS3DTransform& transform) override {
        auto* target = dynamic_cast<CollideEffect*>(collide);
        sc4::cSC4VisualEffect* visual = NativeRegEffectVisual(effect);
        if (!target || !visual) return;
        void* params[2] = {visual, const_cast<cS3DTransform*>(&transform)};
        target->Effect()->SetVoidParams(0x12, params, 2);
    }
    std::uint32_t GenerateSoundInstanceId() override { return NewSoundInstanceId(); }
    void StopSoundLoop(std::uint32_t handle) override { PostSoundSystemEvent(0x6a451908, handle); }
    bool SoundSystemAvailable() override { return native::SoundSystemAvailable(); }
    void StartSoundLoop(std::uint32_t soundId, std::uint32_t handle) override { PostSoundSystemEvent(0xea451903, soundId, handle); }
    void MoveSoundLoop(std::uint32_t handle, std::uint32_t x, std::uint32_t y, std::uint32_t z) override { PostSoundSystemEvent(0xca45190f, handle, x, y, z); }
    std::uint32_t ViewZoom() override { return SL::spViewUtilities ? static_cast<std::uint32_t>(SL::spViewUtilities->Zoom()) : 0; }
    bool LightingAvailable() override { return SL::spLightingManager != nullptr; }
    void ViewZoomAndRotation(int& zoom, int& rotation) override {
        zoom = SL::spViewUtilities ? SL::spViewUtilities->Zoom() : 0;
        rotation = SL::spViewUtilities ? SL::spViewUtilities->Rotation() : 0;
    }
    bool IsDrivingMode() override { return NativeCurrentInputControlIsPlayerDrive(); }   // SL::spVehicleManager IsDrivingMode: the U-Drive-It tool is the view's
    bool PlayerDriveCell(std::int32_t& cellX, std::int32_t& cellZ) override {
        sc4::cSC4Automaton* driven = NativePlayerDriveAutomaton();
        auto* state = driven ? static_cast<sc4::tAutomataStatePlayerDrive*>(driven->FindState(sc4::kStatePlayerDrive)) : nullptr;
        if (!state) return false;
        cellX = state->cellX298;
        cellZ = state->cellZ29c;
        return true;
    }
    bool ViewDirection(cS3DVector3& out) override {
        if (!SL::spViewUtilities) return false;
        out = SL::spViewUtilities->ViewDirection();
        return true;
    }
    // SL::AEMS() EndSound then StartSound (x86_64 slots 0x30 / 0x28): restart the event; nothing without an audio event system.
    void PostAudioEvent(std::uint32_t event) override {
        cIGZUnknown* service = SL::AEMS();
        void* raw = nullptr;
        if (!service || !service->QueryInterface(kGZIID_cISC4AEMSEvents, &raw) || !raw) return;
        auto* events = static_cast<cISC4AEMSEvents*>(raw);
        events->EndSound(static_cast<cISC4AEMSEvents::AEMSEventType>(event));
        events->StartSound(static_cast<cISC4AEMSEvents::AEMSEventType>(event));
        events->Release();
    }
    std::uint32_t RandomBelow(std::uint32_t range) override { return range ? static_cast<std::uint32_t>(rng_() % range) : 0; }
    std::int32_t RandomInt(std::int32_t lo, std::int32_t hi) override { return hi > lo ? lo + static_cast<std::int32_t>(rng_() % static_cast<std::uint32_t>(hi - lo)) : lo; }
    double RandomDouble(double lo, double hi) override { return lo + (hi - lo) * RandomUnit(); }
    double RandomUnit() override { return static_cast<double>(rng_()) / 4294967296.0; }

private:
    std::mt19937 rng_{platform::LaunchSeed(0x4c09c170u, 12345)};   // cSC4Automaton::sRandom, 0x100111b54
};

}  // namespace

void InstallAutomataHost() {
    static AutomataHost host;
    sc4::SetAutomatonHost(&host);
}

void SetAutomataRenderer(sc4::cSC43DRender* render, sc4::cSC4City* city) {
    g_render = render;
    if (g_render) {
        for (s3d::cIS3DModelInstance* instance : g_pending) g_render->InsertModel(instance);
        g_pending.clear();
    }
}

// The effects collections' question (app/NativeModelRegEffects.cpp): the registration points of an automaton's model.
// Another occupant's S3D model instance seen as an automaton model, so a cSC4ModelRegEffects can follow it (a bridge piece's
// model): one reference on the instance, the registration points of its resource model.
sc4::IAutomatonModel* NativeWrapModelInstance(s3d::cIS3DModelInstance* instance) {
    if (!instance) return nullptr;
    instance->AddRef();
    auto* model = new AutomatonModel(instance);
    if (s3d::cIS3DResModel* res = instance->GetResModel()) model->SetRegPoints(res->RegPoints());
    return model;
}

const sc4::RegPointMap* NativeAutomatonModelRegPoints(sc4::IAutomatonModel* model) {
    return model ? static_cast<AutomatonModel*>(model)->RegPoints() : nullptr;
}

// The city posts message 0x26d31ec1 once it is up: every automata manager Inits the automata it restored and re-reads the view
// (cSC4AutomataManager::HandlePostCityInit, i386 0x000c2fea), and its activation (Activate, i386 0x000bd704) is what shows or
// hides them (SetVisible -> PlaceInRenderer). This only keeps a reference list for the SC4_AUTOMATADEBUG trace and has the
// camera announce its zoom and rotation, which the managers' HandleViewChanged reads.
void PostCityInitToAutomataManagers(sc4::cSC4City* city) {
    if (!city) return;
    if (const char* zoom = std::getenv("SC4_ZOOM")) g_zoom = std::atoi(zoom);
    g_lastTick = std::chrono::steady_clock::now();
    int skipped = 0;
    const std::size_t started = RestoredAutomata(city, &skipped).size();
    std::fprintf(stderr, "automata: %zu started, %d skipped\n", started, skipped);
    // The managers keep their view rectangle from the camera's messages; none has come since they subscribed, so the camera
    // announces its zoom and rotation now (their HandleViewChanged reads the current view; without it every automaton counts as
    // offscreen). It carries the current zoom / rotation as both the old and the new pair: every other listener hears no change.
    AnnounceCameraZoomRotation();
}

// A camera move from outside the view's own scroll path (a scenario's `look`) is announced as the scroll it stands for: the
// view's scroll-begin message before the move, its scroll-end message after it (cSC4View3DWin::DoScrollBegin / DoScrollEnd
// post the same two), so the automata managers and the traffic map read the view again where it stopped.
void AnnounceCameraScroll(bool begin) {
    if (!SL::spMS2) return;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(begin ? 0xcad61e00 : 0xead61e16);
    SL::spMS2->MessagePost(message, false);
    message->Release();
}

void TickAutomata() {
    sc4::cSC4City* city = CurrentCity();
    if (!city) return;
    const auto now = std::chrono::steady_clock::now();
    float ms = std::chrono::duration<float, std::milli>(now - g_lastTick).count();
    g_lastTick = now;
    if (ms > 100.0f) ms = 100.0f;
    (void)ms;   // the automata managers tick their automata (cSC4AutomataManager::DoAnimationTick through the animation ticks)
    static int ticks = 0;
    static const bool debug = std::getenv("SC4_AUTOMATADEBUG") != nullptr;
    if (!debug || ticks++ % 60 != 0) return;
    const std::vector<sc4::cSC4Automaton*> automata = RestoredAutomata(city);
    if (!automata.empty()) {
        int alive = 0, moved = 0, inRenderer = 0;
        sc4::cSC4Automaton* sample = nullptr;
        for (sc4::cSC4Automaton* a : automata) {
            if (a->IsFlagSet(sc4::kAutomatonOccupantInRenderer)) ++inRenderer;
            if (!a->Models().empty() && a->GetOpacity() > 0.0f) {
                ++alive;
                if (a->GetActualSpeed() > 0.0f) ++moved;
                if (!sample || a == automata.front()) sample = a;
            }
        }
        std::fprintf(stderr, "automata: tick %d visible %d moving %d in renderer %d of %zu restored\n", ticks, alive, moved, inRenderer,
                     automata.size());
        if (ticks == 1) {
            std::map<std::uint32_t, std::pair<int, int>> byType;   // type -> (in renderer, total)
            for (sc4::cSC4Automaton* a : automata) {
                auto& entry = byType[a->GetType()];
                ++entry.second;
                if (a->IsFlagSet(sc4::kAutomatonOccupantInRenderer)) ++entry.first;
            }
            for (const auto& [type, counts] : byType)
                std::fprintf(stderr, "automata: type %08x in renderer %d of %d\n", type, counts.first, counts.second);
        }
        if (sample) {
            float p[3] = {};
            sample->GetPosition(p);
            auto* traffic = dynamic_cast<sc4::cSC4TrafficAutomaton*>(sample);
            std::fprintf(stderr, "automata: sample type %08x pos %.1f %.1f %.1f speed %.2f self %d reached %d ignorepaths %d occupant %p pathkey %08x state %u\n",
                         sample->GetType(), p[0], p[1], p[2], sample->GetActualSpeed(), sample->GetSelfControlling() ? 1 : 0,
                         sample->GetReachedDestination() ? 1 : 0, sample->CheckAutomataFlag(0x2000) ? 1 : 0,
                         traffic ? static_cast<void*>(traffic->GetNetworkOccupant()) : nullptr, traffic ? traffic->GetPathKey() : 0u,
                         sample->GetState() ? sample->GetState()->stateId : 0u);
        }
        for (std::size_t i = 0; i < automata.size() && i < 0; ++i) {
            float p[3] = {};
            automata[i]->GetPosition(p);
            std::fprintf(stderr, "automata: tick %d #%zu type %08x pos %.1f %.1f %.1f speed %.2f models %zu opacity %.2f state %u\n", ticks, i,
                         automata[i]->GetType(), p[0], p[1], p[2], automata[i]->GetActualSpeed(), automata[i]->Models().size(),
                         automata[i]->GetOpacity(), automata[i]->GetState() ? automata[i]->GetState()->stateId : 0u);
        }
    }
}

}  // namespace native
