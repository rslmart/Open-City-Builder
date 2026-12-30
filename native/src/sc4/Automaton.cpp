#include "sc4/Automaton.h"
#include "sc4/AutomataTrace.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <string>
#include <dlfcn.h>
#include <cmath>
#include "sc4/ModelRegEffects.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "platform/CityLock.h"
#include "platform/Unwired.h"
#include "rz/cRZMessage2Standard.h"
#include "s3d/S3DMath.h"
#include "sc4/AutomataGenerator.h"   // AutomataFloorIdiom
#include "gz/CommandParameterSet.h"
#include "sc4/GameDataRegistryHelpers.h"
#include "sc4/DBSegment.h"
#include "sc4/SCPropertyHelp.h"

namespace sc4 {

namespace {

IAutomatonHost* g_host = nullptr;

constexpr std::uint32_t kControllerIid = 0x6a1857f8;   // cISC4AutomataController
constexpr std::uint32_t kSerializableIid = 0xe4fda3d4;  // cIGZSerializable
constexpr std::uint32_t kMessageTargetIid = 0x452294aa; // cIGZMessageTarget2
constexpr std::uint16_t kAutomatonStreamVersion = 8;
constexpr float kDirectionEpsilon = 1e-5f;
constexpr float kDestinationEpsilon = 0.01f;

bool IsFinite(float v) { return !std::isnan(v) && !std::isinf(v); }

// The original's and-mask clamp: 0 for a negative ratio, otherwise min(ratio, 1).
float ClampRatio(float ratio) {
    if (!(ratio > 0.0f)) return 0.0f;
    return ratio <= 1.0f ? ratio : 1.0f;
}

cS3DVector3 MakeVector(float x, float y, float z) { return cS3DVector3{x, y, z}; }

void StoreVector(float* out, const cS3DVector3& v) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

cS3DVector3 LoadVector(const float* in) { return cS3DVector3{in[0], in[1], in[2]}; }

float Length(const cS3DVector3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

// The 16 m cell the "avoid lots / avoid roads" tests use.
int CellOfWorldCoordinate(float world) { return AutomataFloorIdiom(world * 0.0625f); }

}  // namespace

IAutomatonHost* AutomatonHost() { return g_host; }
void SetAutomatonHost(IAutomatonHost* host) { g_host = host; }

namespace {
AutomatonRegistrySource g_registrySource;
cISC4GameDataRegistry* RegistryOfSource() { return g_registrySource.registry ? g_registrySource.registry() : nullptr; }
}  // namespace
void SetAutomatonRegistrySource(const AutomatonRegistrySource& source) { g_registrySource = source; }

// ---- TweenStruct -----------------------------------------------------------------------------------------------------
void AutomatonTween::SetDesired(float value, float seconds) {
    if (desired != value || std::isnan(desired) || std::isnan(value)) {
        float start = desired;
        if (duration > 0.0f) start = ClampRatio(elapsed / duration) * (desired - current) + current;
        current = start;
        desired = value;
        duration = seconds;
        elapsed = 0.0f;
    }
}

float AutomatonTween::Ratio() const { return ClampRatio(elapsed / duration); }

void AutomatonTween::Write(cIGZOStream& stream) const {
    stream.SetFloat32(current);
    stream.SetFloat32(desired);
    stream.SetFloat32(duration);
    stream.SetFloat32(elapsed);
}

void AutomatonTween::Read(cIGZIStream& stream) {
    stream.GetFloat32(current);
    stream.GetFloat32(desired);
    stream.GetFloat32(duration);
    stream.GetFloat32(elapsed);
}

// ---- AutomataOBB -----------------------------------------------------------------------------------------------------
AutomataOBB::AutomataOBB(const cSC4Automaton& automaton, const cS3DVector3& position, float scale)
    : centerX(position.x), centerZ(position.z) {
    IAutomatonModel* model = automaton.GetModelInstance();
    if (!model) return;
    float bounds[6] = {0, 0, 0, 0, 0, 0};
    model->GetBounds(bounds, bounds + 3);
    const float minX = bounds[0], minZ = bounds[2], maxX = bounds[3], maxZ = bounds[5];
    // The original asks the automaton for interface 0x4a416254 (wide vehicles) and shrinks the box less.
    const bool wide = false;   // the port's automata do not answer that interface
    const float shrinkX = wide ? 1.0f : 0.5f;
    const float shrinkZ = wide ? 2.0f : 0.5f;
    halfX = (maxX - minX - shrinkX) * 0.5f * scale;
    halfZ = (maxZ - minZ - shrinkZ) * 0.5f * scale;
    cS3DTransform transform;
    model->GetTransform(transform);
    centerX = transform.translation[0] + position.x;
    centerZ = transform.translation[2] + position.z;
    const float length = std::sqrt(transform.rotation[0][0] * transform.rotation[0][0] +
                                   transform.rotation[0][2] * transform.rotation[0][2]);
    if (length > 0.0f) {
        dirX = transform.rotation[0][0] / length;
        dirZ = -transform.rotation[0][2] / length;
    }
    valid = true;
}

bool AutomataOBB::TestForCollision(const AutomataOBB& other) const {
    if (!valid || !other.valid) return false;
    const float dx = other.centerX - centerX;
    const float dz = other.centerZ - centerZ;
    const float axisDot = dirX * other.dirX + dirZ * other.dirZ;
    const float axisCross = dirX * other.dirZ - other.dirX * dirZ;
    const float projected = dz * dirZ + dirX * dx;
    const float negCross = -axisCross;
    if (std::fabs(projected) - (std::fabs(other.halfZ * negCross) + std::fabs(other.halfX * axisDot) + halfX) > 0.0f)
        return false;
    const float projectedZ = dirX * dz - dx * dirZ;
    if (std::fabs(projectedZ) - (std::fabs(axisDot * other.halfZ) + std::fabs(other.halfX * axisCross) + halfZ) > 0.0f)
        return false;
    if (std::fabs(projectedZ * axisCross + projected * axisDot) -
            (std::fabs(axisCross) * halfZ + other.halfX + halfX * std::fabs(axisDot)) > 0.0f)
        return false;
    return std::fabs(projectedZ * axisDot + projected * negCross) -
               (std::fabs(axisDot) * halfZ + other.halfZ + halfX * std::fabs(negCross)) <= 0.0f;
}

// ---- ControllerLink --------------------------------------------------------------------------------------------------
// The original hands `this` to the controller. The port's cSC4AutomataController takes its IControllerAutomaton seam
// instead, whose slot names differ from the automaton's vtable: its "SetController" is slot 0x68 = Remove(bool) and its
// "SetPosition" is slot 0x50 = SetDestination (verified in the controller's HandleStateTick: *0x50(automaton) with the
// queue point). GetLeader/SetLeader are slots 0x180/0x188 and GetPosition/GetLength are the leader's 0x58/0x88.
class cSC4Automaton::ControllerLink final : public IControllerAutomaton, public IControllerLeader {
public:
    explicit ControllerLink(cSC4Automaton& owner) : owner_(owner) {}
    cSC4Automaton& owner() const { return owner_; }

    void AddRef() override { owner_.AddRef(); }
    void Release() override { owner_.Release(); }
    void SetController(void* controller) override { owner_.Remove(controller != nullptr); }
    void SetPosition(const float* xyz) override { owner_.SetDestination(xyz); }
    IControllerLeader* GetLeader() override {
        cSC4Automaton* leader = owner_.GetLeader();
        return leader ? static_cast<ControllerLink*>(leader->ControllerLinkFor()) : nullptr;
    }
    void SetLeader(IControllerAutomaton* leader) override {
        owner_.SetLeader(leader ? &static_cast<ControllerLink*>(leader)->owner() : nullptr);
    }
    void GetPosition(float* xyz) override { owner_.GetPosition(xyz); }
    float GetLength() override { return owner_.Radius(); }

private:
    cSC4Automaton& owner_;
};

// ---- construction ----------------------------------------------------------------------------------------------------
namespace {
// The move instruments (SC4_MOVEFAST / SC4_MOVEJUMP) follow automata by address: a new automaton at a freed one's address starts over.
std::unordered_set<const cSC4Automaton*>& TraceNewborn() {
    static std::unordered_set<const cSC4Automaton*> set;
    return set;
}
const bool kTraceMoves = std::getenv("SC4_MOVEFAST") != nullptr || std::getenv("SC4_MOVEJUMP") != nullptr;
// SC4_MOVELIFE=1: how long every automaton lived (constructor to destructor), printed with its group when it goes.
const bool kTraceLife = std::getenv("SC4_MOVELIFE") != nullptr;
std::unordered_map<const cSC4Automaton*, std::chrono::steady_clock::time_point>& TraceBirth() {
    static std::unordered_map<const cSC4Automaton*, std::chrono::steady_clock::time_point> map;
    return map;
}
struct TraceRemoval { std::string why; double atMs = 0; };
std::unordered_map<const cSC4Automaton*, TraceRemoval>& TraceRemovals() {
    static std::unordered_map<const cSC4Automaton*, TraceRemoval> map;
    return map;
}
// The first time an automaton is marked for removal: who asked (the manager's reason, or the caller's address in the executable).
void TraceFirstRemoval(const cSC4Automaton* automaton, void* caller) {
    if (!kTraceLife || TraceRemovals().count(automaton)) return;
    char text[96];
    if (gAutomatonRemovalContext) std::snprintf(text, sizeof text, "%s", gAutomatonRemovalContext);
    else {
        Dl_info info{};
        dladdr(caller, &info);
        std::snprintf(text, sizeof text, "+0x%lx", static_cast<unsigned long>(static_cast<char*>(caller) - static_cast<char*>(info.dli_fbase)));
    }
    auto born = TraceBirth().find(automaton);
    const double at = born == TraceBirth().end() ? -1.0 : std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - born->second).count();
    TraceRemovals()[automaton] = TraceRemoval{text, at};
}
}  // namespace

cSC4Automaton::cSC4Automaton(IAutomatonHost* host, const cGZPersistResourceKey& modelKey) : host_(host) {
    if (kTraceMoves) TraceNewborn().insert(this);
    if (kTraceLife) TraceBirth()[this] = std::chrono::steady_clock::now();
    type_ = kAutomatonOccupantType;            // +0x50
    flags_ = static_cast<std::uint8_t>(flags_ | 0x10);   // +0x5b: the automaton's own occupant flag bit
    saved_ = false;                            // +0x70
    position_ = Uninit3DVector();      // i386 0x000c96b3: +0x40 and +0x4c from kUninit3DVector
    destination_ = Uninit3DVector();
    orientation_ = MakeVector(1.0f, 0.0f, 0.0f);   // +0x8c = (1, 0, 0)
    for (float& value : unset_) value = kAutomatonUnsetCoordinate;
    radius_ = 0.0f;
    defaultSpeed_ = kAutomatonInitialSpeed;
    automataFlags_ = 0;
    dispatchInfoId_ = 0;
    soundInstanceId_ = 0;
    priority_ = 0;
    actualSpeed_ = 0.0f;
    attractionDistance_ = 0.0f;
    attractionStrength_ = 0.0f;
    speedTween_ = AutomatonTween{kAutomatonInitialSpeed, kAutomatonInitialSpeed, 0.0f, 0.0f};
    opacityTween_ = AutomatonTween{1.0f, 1.0f, 0.0f, 0.0f};
    if (modelKey.instance != 0) AddModelResourceKey(modelKey);
}

cSC4Automaton::~cSC4Automaton() {
    if (kTraceLife) {
        auto born = TraceBirth().find(this);
        if (born != TraceBirth().end()) {
            auto removal = TraceRemovals().find(this);
            std::fprintf(stderr, "automaton life: group %08x %.0f ms, removal asked at %.0f ms by %s\n", automataGroupId_,
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - born->second).count(),
                         removal == TraceRemovals().end() ? -1.0 : removal->second.atMs, removal == TraceRemovals().end() ? "nobody" : removal->second.why.c_str());
            if (removal != TraceRemovals().end()) TraceRemovals().erase(removal);
            TraceBirth().erase(born);
        }
    }
    ClearStateStack();
    if (auxiliaryModel_) {
        Host() ? Host()->DestroyModel(auxiliaryModel_) : auxiliaryModel_->Release();
        auxiliaryModel_ = nullptr;
    }
    ReleaseLitModel();
    for (IAutomatonModel* model : models_) {
        if (Host()) Host()->DestroyModel(model);
        else if (model) model->Release();
    }
    models_.clear();
    if (attractionController_) attractionController_->Release();
    AdoptLeader(nullptr);
    if (effects_) {
        effects_->SetModel(nullptr);
        effects_->Shutdown();
        if (Host()) Host()->DestroyEffects(effects_);
    }
    effects_ = nullptr;
    delete controllerLink_;
    delete extension_;
    controllerLink_ = nullptr;
}

bool cSC4Automaton::QueryInterface(std::uint32_t iid, void** out) {
    if (!out) return false;
    if (iid == 1 || iid == kAutomatonIid) {
        *out = this;
    } else if (iid == kMessageTargetIid) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else {
        return cSC4Occupant::QueryInterface(iid, out);
    }
    AddRef();
    return true;
}

// 0x10010dfc2: a reference count below two runs Shutdown (slot 0x20) and FinalRelease (slot 0x238) without decrementing.
std::uint32_t cSC4Automaton::Release() {
    if (RefCount() > 1) return cSC4Occupant::Release();
    Shutdown();
    return cSC4Occupant::Release();
}

IControllerAutomaton* cSC4Automaton::ControllerLinkFor() {
    // Allocated lazily and kept alive by the automaton: the controller's queue stores the pointer it is given.
    if (!controllerLink_) controllerLink_ = new ControllerLink(*this);
    return controllerLink_;
}

IControllerAutomaton* cSC4Automaton::ExistingControllerLink() const { return controllerLink_; }

cSC4Automaton* cSC4Automaton::OfControllerLink(IControllerAutomaton* link) {
    return link ? &static_cast<ControllerLink*>(link)->owner() : nullptr;
}

IAutomatonEffects* cSC4Automaton::EnsureEffects() {
    if (!effects_ && Host()) effects_ = Host()->CreateEffects();
    return effects_;
}

// ---- Init / Shutdown -------------------------------------------------------------------------------------------------
bool cSC4Automaton::Init() {
    bool result = true;
    if (!IsInitialized()) {
        result = LoadModels();
        if (result) InitEffectsList();
        cSC4Occupant::Init();
    }
    return result;
}

void cSC4Automaton::InitEffectsList() {
    if (models_.empty()) return;
    if (IAutomatonEffects* effects = EnsureEffects()) {
        effects->SetModel(models_.front());
        effects->Init();
        effects->Update(position_, orientation_, actualSpeed_);   // Windows 0x00505940: +0x94 = the actual speed (0x004facf0)
        StartAllEffects();
    }
}

bool cSC4Automaton::Shutdown() {
    UnregisterInGameDataRegistry();
    if (effects_) {
        effects_->StopAll(true);   // Windows 0x0050ba50: effect list slot 0x1c with 1
        effects_->SetModel(nullptr);
    }
    if (IsInitialized()) {
        HandleExitState(GetState());
        ClearStateStack();
        AdoptLeader(nullptr);
        if (IsFlagSet(kAutomatonOccupantInManager)) PlaceInOccupantManager(false);
        if (IsFlagSet(kAutomatonOccupantInRenderer)) PlaceInRenderer(false);
        ShutdownGhostModel();
        UnloadModels();
        callbacks_.clear();
        if (attractionController_) {
            cSC4AutomataController* old = attractionController_;
            attractionController_ = nullptr;
            old->Release();
        }
        automataFlags_ = 0;
        radius_ = 0.0f;
        if (activeSoundHandle_ != 0 && Host()) Host()->StopSoundLoop(activeSoundHandle_);
        activeSoundHandle_ = 0;
        cSC4Occupant::Shutdown();
    }
    return true;
}

// ---- models ----------------------------------------------------------------------------------------------------------
bool cSC4Automaton::AddModelResourceKey(const cGZPersistResourceKey& key) {
    if (key.instance != 0 && primaryKey_.instance == 0) {
        primaryKey_ = key;
        primaryInstanceId_ = key.instance;
    }
    modelKeys_.push_back(key);
    bool result = true;
    if (IsInitialized()) result = AddModelInstance(key) != nullptr;
    return result;
}

// Mac i386 0x000c15c8: an automaton already in the renderer leaves it while the instance joins and enters again with it.
IAutomatonModel* cSC4Automaton::AddModelInstance(const cGZPersistResourceKey& key, bool animated) {
    if (!Host() || key.instance == 0) return nullptr;
    if (primaryKey_.instance == 0) {   // i386 0x000c15e6: the first model's key becomes the primary key
        primaryKey_ = key;
        primaryInstanceId_ = key.instance;
    }
    const bool inRenderer = IsFlagSet(kAutomatonOccupantInRenderer);
    if (inRenderer) PlaceInRenderer(false);
    IAutomatonModel* model = animated ? Host()->CreateAnimatedModel(key) : Host()->CreateModel(key);
    if (model) {
        PrepareModelInstance(model);
        PositionModelInstance(model);   // a new instance starts at the automaton's position and heading
        models_.push_back(model);
        // i386 0x000c1700: the key joins the saved model keys (+0xc0), so an auxiliary model (a tank's turret and barrel, a
        // car's headlights) is in the record and LoadModels makes it again after a load.
        modelKeys_.push_back(key);
    }
    if (inRenderer) PlaceInRenderer(true);
    UpdateEffects();   // vslot 0x1c4
    if (model) InitLighting();   // Windows 0x0050e4d0: vslot 0x1a8 after a model joined
    return model;
}

// i386 0x000c15c8 / 0x000c11fc: a new instance's owner is the automaton (instance vslot 0x10, which is how a pick finds it),
// its properties are 1 (vslot 0x38), and it takes the view's zoom and rotation (SC4ViewUtilities::GetZoomAndRotation,
// animated vslot 0x6c).
void cSC4Automaton::PrepareModelInstance(IAutomatonModel* model) {
    model->SetOwner(static_cast<cISC4Occupant*>(this));
    model->SetProperties(1);
    int zoom = 0, rotation = 0;
    Host()->ViewZoomAndRotation(zoom, rotation);
    model->SetZoomAndRotation(zoom, rotation);
}

// i386 0x000c11fc: the instance `old` gives way to one made from `key`, in the same place in the instance list and the stored
// keys. Nothing happens when `key` is the instance already shown (+0x128). The effects collection lets go of the first
// instance while it changes, and an automaton in the renderer leaves it meanwhile. A sprite animation key (0x29a5d1ec) without
// a sprite falls back to the S3D model of the same group and instance.
void cSC4Automaton::ReplaceModelInstance(IAutomatonModel* old, const cGZPersistResourceKey& key) {
    if (key.instance == primaryInstanceId_) return;
    primaryInstanceId_ = key.instance;
    bool effectsOnFirst = false;
    if (!models_.empty() && effects_ && effects_->GetModel() == models_.front()) {
        effects_->SetModel(nullptr);
        effectsOnFirst = true;
    }
    const bool inRenderer = IsFlagSet(kAutomatonOccupantInRenderer);
    if (inRenderer) PlaceInRenderer(false);
    auto it = std::find(models_.begin(), models_.end(), old);
    const std::size_t index = static_cast<std::size_t>(it - models_.begin());
    IAutomatonModel* model = Host() ? Host()->CreateAnimatedModel(key) : nullptr;
    if (!model && key.type == 0x29a5d1ecu && Host())
        model = Host()->CreateAnimatedModel(cGZPersistResourceKey{0x5ad0e817u, key.group, key.instance});
    if (model) {
        PrepareModelInstance(model);
        PositionModelInstance(model);
        if (it != models_.end()) {
            it = models_.erase(it);
            if (old) {
                old->SetOwner(nullptr);   // the instance's own release ends its owner reference in the original
                Host()->DestroyModel(old);
            }
            models_.insert(it, model);
        } else {
            models_.push_back(model);
        }
        if (index < modelKeys_.size()) modelKeys_[index] = key;
    }
    if (inRenderer) PlaceInRenderer(true);
    if (effectsOnFirst && !models_.empty()) effects_->SetModel(models_.front());
    UpdateEffects();   // vslot 0x1c4
    if (model) InitLighting();   // Windows 0x0050e620: vslot 0x1a8 after the swap
}

bool cSC4Automaton::RemoveModelInstance(IAutomatonModel* model) {
    if (model == nullptr) return false;
    if (!models_.empty() && effects_ && models_.front() == model) effects_->SetModel(nullptr);
    const bool inRenderer = IsFlagSet(kAutomatonOccupantInRenderer);
    if (inRenderer && !models_.empty() && Host()) PlaceInRenderer(false);
    auto it = std::find(models_.begin(), models_.end(), model);
    if (it != models_.end()) {
        models_.erase(it);
        if (litModel_ == model) ReleaseLitModel();   // Windows 0x0050b400: the processor lets go of the removed model
        if (Host()) Host()->DestroyModel(model);
        else model->Release();
    }
    if (inRenderer && !models_.empty() && Host()) PlaceInRenderer(true);
    UpdateEffects();
    InitLighting();   // Windows 0x0050b400: vslot 0x1a8
    return true;
}

bool cSC4Automaton::LoadModels() {
    // The model system (cS3DModelProcessor and the animated-instance loader) is unrecovered: the host turns each stored
    // key into a model instance and the bounding box comes from the first one (what the original does in-process).
    // i386 0x000c1a5c for the radius and the auxiliary models.
    // i386 0x000c9f20: each model's owner is the automaton (vslot 0x10 SetOwner(this + 4)), which is how a renderer pick
    // finds the automaton under the pointer.
    // i386 0x000c9f20: nothing to do while instances exist; with no stored key the primary key is the one; each stored key
    // makes an instance directly (not through AddModelInstance, which would store the key again), and a key without a
    // model ends the load (false).
    if (!models_.empty()) {
        InitLighting();   // Windows 0x0050e8b0 ends with vslot 0x1a8 on this path too
        return false;
    }
    if (modelKeys_.empty() && primaryKey_.instance != 0) modelKeys_.push_back(primaryKey_);
    if (!Host()) return false;
    bool loaded = false;
    for (const cGZPersistResourceKey& key : modelKeys_) {
        IAutomatonModel* model = key.instance != 0 ? Host()->CreateModel(key) : nullptr;
        if (!model) return false;
        models_.push_back(model);
        if (models_.size() == 1) {
            // i386 0x000c9fd4: the first model's box is read BEFORE the instance is placed, so the radius is half the model's
            // own length (its z extent); a model longer than 64 gets 32. Read after the placement (the automaton's default
            // heading is +x) the port took half the WIDTH: a ferry got 3.7 instead of its half length, and its dock point,
            // pushed out by the radius, left it over its terminal's lot.
            float bounds[6] = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
            model->GetWorldBounds(bounds, bounds + 3);   // instance vslot 0x20
            radius_ = (bounds[5] - bounds[2]) * 0.5f;
            if (32.0f < radius_) radius_ = 32.0f;
        }
        PositionModelInstance(model);
        model->SetOwner(static_cast<cISC4Occupant*>(this));
        // Windows 0x0050ea12: properties 3 (instance vslot 0x38), then the view's zoom and rotation (0x007f66a0, animated
        // vslot 0x20). An instance keeps its default properties (2) otherwise, which the renderer takes for a static model:
        // every move of an automaton loaded from a save was drawn into the backing store and left a trail behind it.
        model->SetProperties(3);
        int zoom = 0, rotation = 0;
        Host()->ViewZoomAndRotation(zoom, rotation);
        model->SetZoomAndRotation(zoom, rotation);
        loaded = true;
    }
    if (!models_.empty()) {
        float bounds[6] = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        models_.front()->GetWorldBounds(bounds, bounds + 3);   // the placed box (the port's occupant bounds)
        std::memcpy(boundingBox_, bounds, sizeof(boundingBox_));
    }
    // the auxiliary models the exemplar lists (property 0xcc21420d: 1 headlights, 2 emergency lights, 3 trailer part) join
    // the instances; the references LoadAuxiliaryModel hands out are dropped
    std::vector<std::uint32_t> auxiliary;
    if (cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kAutomatonPropertyAuxiliaryModels, auxiliary)) {
        for (std::uint32_t specifier : auxiliary) {
            if (specifier - 1u >= 3u) continue;
            IAutomatonModel* model = nullptr;
            LoadAuxiliaryModel(specifier, &model);
            if (model) model->Release();
        }
    }
    InitLighting();   // Windows 0x0050e8b0: vslot 0x1a8 last
    return loaded;
}

bool cSC4Automaton::UnloadModels() {
    if (effects_) effects_->SetModel(nullptr);
    ReleaseLitModel();   // Windows 0x0050d3c0: the lighting processor's SetModel(nullptr) comes first
    for (IAutomatonModel* model : models_) {
        if (model) model->SetOwner(nullptr);   // the owner reference ends with the instance in the original
        if (Host()) Host()->DestroyModel(model);
        else if (model) model->Release();
    }
    models_.clear();
    modelKeys_.clear();   // i386 0x000be73e: the stored keys go with the instances (LoadModels falls back to the primary key)
    InitLighting();       // Windows 0x0050d3c0: vslot 0x1a8 (no models: nothing to light)
    return true;
}

// i386 0x000c1720: the automaton's exemplar names its extra models by resource key: the headlights (1), the emergency
// lights (2) and the trailer (3). The model joins the automaton's instances and the caller gets a counted reference.
// (Specifier 0 leaves the property id unset in the original; it answers nothing here.)
bool cSC4Automaton::LoadAuxiliaryModel(std::uint32_t specifier, IAutomatonModel** out) {
    if (out) *out = nullptr;
    std::uint32_t property = 0;
    switch (specifier) {
        case 1: property = kAutomatonPropertyHeadlightModel; break;
        case 2: property = kAutomatonPropertyEmergencyLightModel; break;
        case 3: property = kAutomatonPropertyTrailerModel; break;
        default: return false;
    }
    cGZPersistResourceKey key;
    if (!cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), property, key)) return false;
    IAutomatonModel* model = AddModelInstance(key);
    if (out) *out = model;
    if (!model) return false;
    model->AddRef();
    return true;
}

cGZPersistResourceKey cSC4Automaton::GetModelResourceKey(int index) const {
    if (index >= 0 && static_cast<std::size_t>(index) < modelKeys_.size()) return modelKeys_[static_cast<std::size_t>(index)];
    return cGZPersistResourceKey{};
}

IAutomatonModel* cSC4Automaton::GetModelInstance() const { return models_.empty() ? nullptr : models_.front(); }

void cSC4Automaton::PositionModelInstance(IAutomatonModel* model) {
    if (!model) return;
    cS3DTransform transform;
    model->GetTransform(transform);
    nS3D::Matrix3 rotation;
    nS3D::AlignZToDirWithYUp(orientation_, rotation);
    std::memcpy(transform.rotation, rotation.m, sizeof(rotation.m));
    transform.translation[0] = position_.x;
    transform.translation[1] = position_.y;
    transform.translation[2] = position_.z;
    transform.flags = static_cast<std::uint8_t>(transform.flags | nS3D::kTransformRotation | nS3D::kTransformTranslation);
    ++transform.changeCounter;
    model->SetTransform(transform);
}

bool cSC4Automaton::GetTransform(cS3DTransform& transform) const {
    if (models_.empty()) return false;
    models_.front()->GetTransform(transform);
    return true;
}

void cSC4Automaton::SetTransform(const cS3DTransform& transform) {
    for (IAutomatonModel* model : models_) {
        if (model) model->SetTransform(transform);
    }
}

void cSC4Automaton::SetZoomAndRotation(int zoom, int rotation) {
    for (IAutomatonModel* model : models_) {
        if (model) model->SetZoomAndRotation(zoom, rotation);
    }
}

// ---- serialization ---------------------------------------------------------------------------------------------------
bool cSC4Automaton::Write(cIGZOStream& stream) const {
    stream.SetUint16(kAutomatonStreamVersion);
    if (!cSC4Occupant::Write(stream)) return false;
    stream << position_ << destination_ << orientation_;
    stream.SetFloat32(radius_);
    stream.SetFloat32(defaultSpeed_);
    stream.SetUint32(automataFlags_);
    stream.SetUint32(dispatchInfoId_);
    const cIGZUnknown* controller = nullptr;
    if (attractionController_ && !attractionController_->CheckFlag(kControllerFlagTransient))
        controller = static_cast<const cIGZSerializable*>(attractionController_);
    SC4WriteGZSerializable(stream, controller);
    stream.SetFloat32(attractionDistance_);
    stream.SetFloat32(attractionStrength_);
    stream << attraction_;
    SC4WriteGZSerializable(stream, static_cast<const cIGZSerializable*>(leader_));
    stream.SetUint32(static_cast<std::uint32_t>(states_.size()));
    for (const tAutomataState* state : states_) {
        stream.SetUint32(state->stateType);
        state->Write(stream);
    }
    stream.SetUint32(static_cast<std::uint32_t>(modelKeys_.size()));
    for (const cGZPersistResourceKey& key : modelKeys_) stream << key;
    stream << primaryKey_;
    stream.SetUint32(primaryInstanceId_);
    // Only the callbacks that are serializable are saved (the original queries 0xe4fda3d4 on each).
    std::vector<cIGZSerializable*> savedCallbacks;
    for (const cRZAutoRefCount<cIGZMessageTarget2>& callback : callbacks_) {
        if (!callback.get()) continue;
        void* raw = nullptr;
        if (callback.get()->QueryInterface(kSerializableIid, &raw) && raw) {
            savedCallbacks.push_back(static_cast<cIGZSerializable*>(raw));
        }
    }
    stream.SetUint32(static_cast<std::uint32_t>(savedCallbacks.size()));
    for (cIGZSerializable* callback : savedCallbacks) SC4WriteGZSerializable(stream, callback);
    for (cIGZSerializable* callback : savedCallbacks) callback->Release();
    speedTween_.Write(stream);
    opacityTween_.Write(stream);
    stream.SetUint8(priority_);
    stream.SetUint32(automataGroupId_);
    return !stream.GetError();
}

bool cSC4Automaton::Read(cIGZIStream& stream) {
    saved_ = true;   // +0x70: a record has been loaded
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version >= 9 || !cSC4Occupant::Read(stream)) return false;
    stream >> position_ >> destination_ >> orientation_;
    stream.GetFloat32(radius_);
    stream.GetFloat32(defaultSpeed_);
    stream.GetUint32(automataFlags_);
    stream.GetUint32(dispatchInfoId_);
    void* rawController = nullptr;
    SC4ReadGZSerializable(stream, kControllerIid, &rawController, false);
    if (attractionController_) attractionController_->Release();
    attractionController_ = static_cast<cSC4AutomataController*>(rawController);
    stream.GetFloat32(attractionDistance_);
    stream.GetFloat32(attractionStrength_);
    stream >> attraction_;
    void* rawLeader = nullptr;
    SC4ReadGZSerializable(stream, kAutomatonIid, &rawLeader, false);
    AdoptLeader(static_cast<cSC4Automaton*>(rawLeader));   // the reader's reference
    std::uint32_t stateCount = 0;
    stream.GetUint32(stateCount);
    for (std::uint32_t i = 0; i < stateCount; ++i) {
        std::uint32_t stateType = 0;
        stream.GetUint32(stateType);
        tAutomataState* state = CreateAutomataState(stateType);
        if (state) {
            state->stateType = stateType;
            state->stateId = static_cast<std::uint32_t>(states_.size());
            state->Read(stream);
        }
        states_.push_back(state);
    }
    std::uint32_t keyCount = 0;
    stream.GetUint32(keyCount);
    for (std::uint32_t i = 0; i < keyCount; ++i) {
        cGZPersistResourceKey key;
        stream >> key;
        modelKeys_.push_back(key);
    }
    stream >> primaryKey_;
    stream.GetUint32(primaryInstanceId_);
    std::uint32_t callbackCount = 0;
    stream.GetUint32(callbackCount);
    for (std::uint32_t i = 0; i < callbackCount; ++i) {
        void* raw = nullptr;
        SC4ReadGZSerializable(stream, kMessageTargetIid, &raw, false);
        callbacks_.emplace_back(static_cast<cIGZMessageTarget2*>(raw));
        if (raw) static_cast<cIGZMessageTarget2*>(raw)->Release();
    }
    speedTween_.Read(stream);
    opacityTween_.Read(stream);
    stream.GetUint8(priority_);
    if (version > 7) stream.GetUint32(automataGroupId_);
    return !stream.GetError();
}

// ---- leader ----------------------------------------------------------------------------------------------------------
cSC4Automaton* cSC4Automaton::GetLeader() const { return leader_; }

void cSC4Automaton::SetLeader(cSC4Automaton* leader) {
    if (leader_ == leader) return;
    if (leader) leader->AddRef();
    AdoptLeader(leader);
}

void cSC4Automaton::AdoptLeader(cSC4Automaton* leader) {
    cSC4Automaton* previous = leader_;
    if (leader) ++leader->followers_;
    leader_ = leader;
    if (!previous) return;
    assert(previous->followers_ > 0);
    --previous->followers_;
    previous->Release();
}

// 0x100106ae4: the pursuit target of a chase state reports that it is gone (data2 2 or 3).
bool cSC4Automaton::DoMessage(cIGZMessage2* message) {
    if (!message || message->GetType() != kAutomatonMsgAutomaton) return false;
    // The original reads the payload through the cIGZMessage2Standard slots; the port already has the concrete class,
    // so no reference is taken here (a message may be a stack object with no owner reference).
    auto* standard = dynamic_cast<cIGZMessage2Standard*>(message);
    if (!standard) return false;
    const std::uint64_t data2 = standard->GetData2();
    if ((data2 & ~static_cast<std::uint64_t>(1)) != 2) return false;
    tAutomataState* found = FindState(kStatePursuit);
    if (found) {
        auto* chase = static_cast<tAutomataStateChase*>(found);
        if (chase->target != nullptr && chase->target == standard->GetVoid1()) {
            chase->target->Release();
            chase->target = nullptr;
            PopState();
        }
    }
    return true;
}

// ---- position / heading ----------------------------------------------------------------------------------------------
void cSC4Automaton::GetPosition(float* xyz) {
    if (!xyz) return;
    StoreVector(xyz, position_);
}

void cSC4Automaton::SetPosition(const float* xyz) {
    if (!xyz) return;
    ++mark_.relocations;   // it is put there; what drives there goes through MoveTo
    // Occupant flags bits 0 and 1 set means "placed": the move then goes through MoveTo so the models follow.
    if ((flags_ & 3) == 3) {
        MoveTo(xyz, nullptr);
        return;
    }
    position_ = LoadVector(xyz);
    for (IAutomatonModel* model : models_) {
        if (!model) continue;
        cS3DTransform transform;
        model->GetTransform(transform);
        transform.translation[0] = position_.x;
        transform.translation[1] = position_.y;
        transform.translation[2] = position_.z;
        transform.flags = static_cast<std::uint8_t>(transform.flags | nS3D::kTransformTranslation);
        ++transform.changeCounter;
        model->SetTransform(transform);
    }
}

void cSC4Automaton::SetOrientation(const float* xyz) {
    if (!xyz) return;
    if ((flags_ & 3) == 3) {
        MoveTo(nullptr, xyz);
        return;
    }
    const cS3DVector3 direction = LoadVector(xyz);
    float length = Length(direction);
    const float inverse = length > 0.0f ? 1.0f / length : 0.0f;
    orientation_ = MakeVector(direction.x * inverse, direction.y * inverse, direction.z * inverse);
    for (IAutomatonModel* model : models_) PositionModelInstance(model);
}

bool cSC4Automaton::GetOrientation(float* xyz) const {
    if (!xyz) return false;
    StoreVector(xyz, orientation_);
    return true;
}

void cSC4Automaton::SetDestination(const float* xyz) {
    if (!xyz) return;
    destination_ = LoadVector(xyz);
}

void cSC4Automaton::GetDestination(float* xyz) const {
    if (!xyz) return;
    StoreVector(xyz, destination_);
}

void cSC4Automaton::GetBoundingBox(float* minXyz, float* maxXyz) {
    if (minXyz) {
        minXyz[0] = boundingBox_[0];
        minXyz[1] = boundingBox_[1];
        minXyz[2] = boundingBox_[2];
    }
    if (maxXyz) {
        maxXyz[0] = boundingBox_[3];
        maxXyz[1] = boundingBox_[4];
        maxXyz[2] = boundingBox_[5];
    }
}

void cSC4Automaton::SetVisible(bool visible) {
    cSC4Occupant::SetVisibility(visible, false);
    if (!IsInitialized()) return;
    PlaceInRenderer(visible);
    if (visible) {
        StartAllEffects();
    } else if (IAutomatonEffects* effects = EnsureEffects()) {
        effects->StopAll(true);
    }
}

// ---- placement -------------------------------------------------------------------------------------------------------
bool cSC4Automaton::PlaceInOccupantManager(bool add) {
    const bool inManager = IsFlagSet(kAutomatonOccupantInManager);
    if (add == inManager) return true;
    if (!Host()) return false;
    if (add) {
        if (!models_.empty()) {
            float bounds[6];
            models_.front()->GetWorldBounds(bounds, bounds + 3);   // i386 0x000bde78: instance vslot 0x20
            std::memcpy(boundingBox_, bounds, sizeof(boundingBox_));
        }
        if (!Host()->InsertOccupant(this)) return false;
        SetFlag(kAutomatonOccupantInManager);
        return true;
    }
    if (IsFlagSet(kAutomatonOccupantInRenderer)) {
        for (IAutomatonModel* model : models_) {
            if (model) Host()->RemoveModelFromRenderer(model);
        }
        ClearFlag(kAutomatonOccupantInRenderer);
    }
    Host()->RemoveOccupant(this);
    ClearFlag(kAutomatonOccupantInManager);
    return true;
}

namespace {
// The value a tween shows right now.
float TweenValue(const AutomatonTween& tween) {
    if (tween.duration <= 0.0f) return tween.desired;
    return ClampRatio(tween.elapsed / tween.duration) * (tween.desired - tween.current) + tween.current;
}
}  // namespace

// 0x100107370. Quirk kept: the remove path (and the no-op case) answer true, the add path answers false even when it
// registered the models.
bool cSC4Automaton::PlaceInRenderer(bool add) {
    const bool inRenderer = IsFlagSet(kAutomatonOccupantInRenderer);
    if (add == inRenderer) return true;
    if (!Host()) return false;
    if (!add) {
        for (IAutomatonModel* model : models_) {
            if (model) Host()->RemoveModelFromRenderer(model);
        }
        ClearFlag(kAutomatonOccupantInRenderer);
        return true;
    }
    if (!IsFlagSet(kAutomatonOccupantInManager)) PlaceInOccupantManager(true);
    if (!IsFlagSet(kAutomatonOccupantInManager)) return false;
    const float opacity = TweenValue(opacityTween_);
    bool registered = true;
    for (IAutomatonModel* model : models_) {
        if (!model) continue;
        model->SetOpacity(opacity <= 1.0f ? opacity : 1.0f, opacity < 1.0f);
        if (!Host()->AddModelToRenderer(model)) {
            registered = false;
            break;
        }
    }
    if (!registered) return false;
    SetFlag(kAutomatonOccupantInRenderer);
    return false;
}

void cSC4Automaton::FinishMove(bool fadeIn, bool fadeOut) {
    if (!models_.empty()) {
        float bounds[6];
        models_.front()->GetWorldBounds(bounds, bounds + 3);   // the occupant's box is where the model stands (instance vslot 0x20)
        std::memcpy(boundingBox_, bounds, sizeof(boundingBox_));
    }
    if (IsFlagSet(kOccupantFlagVisible) && Host()) {
        if (!IsFlagSet(kAutomatonOccupantInRenderer)) {
            if (!IsFlagSet(kAutomatonOccupantInManager)) PlaceInOccupantManager(true);
            else Host()->RefreshOccupant(this);
            if (IsFlagSet(kAutomatonOccupantInManager)) PlaceInRenderer(true);
        } else {
            for (IAutomatonModel* model : models_) {
                if (!model) continue;
                if (fadeIn) Host()->MoveModelInRenderer(model);
                else if (fadeOut) Host()->ChangeModelInRenderer(model, 3);
            }
            if (IsFlagSet(kAutomatonOccupantInManager)) Host()->RefreshOccupant(this);
        }
    }
    if (animTimer_ > 100.0f) {
        SendCallbackMessage(kAutomataEventMoveFinished, 0);
        animTimer_ = 0.0f;
    }
}

// 0x100107572: heading first (direction), then the position; both may be null. Quirk kept: the city bounds are only
// checked when a coordinate is NaN, and FinishMove always runs.
namespace {
// SC4_MOVEFAST=KMH: the real-time speed of every automaton (car, train, boat, aircraft, pedestrian, animal), measured as the
// straight-line distance it covers over each half second of wall-clock time. A window faster than KMH prints the class, the
// speed, where it is and how many MoveTo calls made it up; windows holding a single jump of 40 m or more (a re-used or
// re-placed automaton) are left out.
void TraceFastMove(const cSC4Automaton* automaton, std::uint32_t classId, std::uint32_t group, const float* to) {
    static const char* threshold = std::getenv("SC4_MOVEFAST");
    if (!threshold || !to) return;
    struct Window {
        std::chrono::steady_clock::time_point start;
        double from[3], last[3], maxStep;
        int calls;
    };
    static std::unordered_map<const cSC4Automaton*, Window> windows;
    static const auto runStart = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    static std::unordered_map<const cSC4Automaton*, std::chrono::steady_clock::time_point> lastMove;   // SC4_MOVEJUMP
    if (TraceNewborn().erase(automaton)) {
        windows.erase(automaton);
        lastMove.erase(automaton);
    }
    auto found = windows.find(automaton);
    if (found == windows.end()) {
        windows[automaton] = Window{now, {to[0], to[1], to[2]}, {to[0], to[1], to[2]}, 0.0, 0};
        return;
    }
    Window& w = found->second;
    const double sx = to[0] - w.last[0], sy = to[1] - w.last[1], sz = to[2] - w.last[2];
    w.maxStep = std::max(w.maxStep, std::sqrt(sx * sx + sy * sy + sz * sz));
    {   // SC4_MOVEJUMP=METERS: every single move of at least that length, with the wall-clock time since the automaton's last move
        static const char* jump = std::getenv("SC4_MOVEJUMP");
        if (jump) {
            const double step = std::sqrt(sx * sx + sy * sy + sz * sz);
            auto seen = lastMove.find(automaton);
            const double since = seen == lastMove.end() ? -1.0 : std::chrono::duration<double, std::milli>(now - seen->second).count();
            lastMove[automaton] = now;
            static long jumps = 0;
            if (step >= std::atof(jump) && jumps < 20000) {
                ++jumps;
                std::fprintf(stderr, "[%.1f s] %p move jump: class %08x group %08x %.1f m after %.0f ms from (%.0f,%.0f,%.0f) to (%.0f,%.0f,%.0f)\n",
                             std::chrono::duration<double>(now - runStart).count(), static_cast<const void*>(automaton), classId, group, step, since,
                             w.last[0], w.last[1], w.last[2], to[0], to[1], to[2]);
            }
        }
    }
    w.last[0] = to[0]; w.last[1] = to[1]; w.last[2] = to[2];
    ++w.calls;
    const double ms = std::chrono::duration<double, std::milli>(now - w.start).count();
    if (ms < 500.0) return;
    const double dx = to[0] - w.from[0], dy = to[1] - w.from[1], dz = to[2] - w.from[2];
    const double meters = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double kmh = meters / ms * 3600.0;
    static long printed = 0;
    if (ms < 1500.0 && w.maxStep < 40.0 && kmh > std::atof(threshold) && printed < 20000) {
        ++printed;
        std::fprintf(stderr, "[%.1f s] %p move fast: class %08x group %08x %.0f km/h (%.1f m in %.0f ms, %d moves, biggest %.1f m) at (%.0f,%.0f,%.0f)\n",
                     std::chrono::duration<double>(now - runStart).count(), static_cast<const void*>(automaton), classId, group, kmh,
                     meters, ms, w.calls, w.maxStep, to[0], to[1], to[2]);
    }
    w = Window{now, {to[0], to[1], to[2]}, {to[0], to[1], to[2]}, 0.0, 0};
}
}  // namespace

void cSC4Automaton::MoveTo(const float* position, const float* direction) {
    TraceFastMove(this, GetGZCLSID(), automataGroupId_, position);
    bool moved = false;
    if (direction && IsFinite(direction[0]) && IsFinite(direction[1]) && IsFinite(direction[2]) &&
        !(std::fabs(direction[0]) < kDirectionEpsilon && std::fabs(direction[1]) < kDirectionEpsilon &&
          std::fabs(direction[2]) < kDirectionEpsilon)) {
        const cS3DVector3 hint = LoadVector(direction);
        const float inverse = 1.0f / Length(hint);
        orientation_ = MakeVector(hint.x * inverse, hint.y * inverse, hint.z * inverse);
        nS3D::Matrix3 rotation;
        nS3D::AlignZToDirWithYUp(orientation_, rotation);
        for (IAutomatonModel* model : models_) {
            if (!model) continue;
            cS3DTransform transform;
            model->GetTransform(transform);
            std::memcpy(transform.rotation, rotation.m, sizeof(rotation.m));
            transform.flags = static_cast<std::uint8_t>(transform.flags | nS3D::kTransformRotation);
            ++transform.changeCounter;
            model->SetTransform(transform);
        }
        moved = true;
    }
    bool positioned = false;
    if (position != nullptr) {
        if (!IsFinite(position[0]) || !IsFinite(position[1]) || !IsFinite(position[2])) {
            if (position[0] < 0.0f || position[2] < 0.0f) {
                Remove(false);
                return;
            }
            if (Host() && (position[0] >= Host()->CitySizeX() || position[2] >= Host()->CitySizeZ())) {
                Remove(false);
                return;
            }
        }
        position_ = LoadVector(position);
        for (IAutomatonModel* model : models_) {
            if (!model) continue;
            cS3DTransform transform;
            model->GetTransform(transform);
            transform.translation[0] = position_.x;
            transform.translation[1] = position_.y;
            transform.translation[2] = position_.z;
            transform.flags = static_cast<std::uint8_t>(transform.flags | nS3D::kTransformTranslation);
            ++transform.changeCounter;
            model->SetTransform(transform);
        }
        positioned = true;
        if (!GetMarkedForRemove() && (CheckAutomataFlag(kAutomataFlagAvoidLots) || CheckAutomataFlag(kAutomataFlagAvoidRoads))) {
            const int cellX = CellOfWorldCoordinate(position_.x);
            const int cellZ = CellOfWorldCoordinate(position_.z);
            if ((CheckAutomataFlag(kAutomataFlagAvoidLots) && Host() && Host()->LotAt(cellX, cellZ)) ||
                (CheckAutomataFlag(kAutomataFlagAvoidRoads) && Host() && Host()->NetworkAt(cellX, cellZ))) {
                Remove(false);
            }
        }
    }
    UpdateLighting();
    UpdateEffects();
    FinishMove(positioned, moved);
}

// ---- speed / opacity -------------------------------------------------------------------------------------------------
float cSC4Automaton::GetCurrentSpeed() const { return TweenValue(speedTween_); }

float cSC4Automaton::GetOpacity() const { return TweenValue(opacityTween_); }

float cSC4Automaton::GetMaxSpeed() const { return Host() ? Host()->MaxSpeedUnits() * kAutomatonSpeedScale : 0.0f; }

void cSC4Automaton::SetSpeed(float speed, float seconds) { speedTween_.SetDesired(speed, seconds); }

void cSC4Automaton::SetOpacity(float opacity, float seconds) {
    opacityTween_.SetDesired(opacity, seconds);
    if (seconds < 0.001f) {
        for (IAutomatonModel* model : models_) {
            if (!model) continue;
            model->SetOpacity(opacity <= 1.0f ? opacity : 1.0f, opacity < 1.0f);
        }
    }
}

void cSC4Automaton::UpdateOpacity(float milliseconds) {
    const float duration = opacityTween_.duration;
    float value = 0.0f;      // the value the models end up with
    float previous = 0.0f;   // the value they showed before
    if (duration <= 0.0f) {
        previous = opacityTween_.desired;
        value = previous;
    } else {
        const float ratio = opacityTween_.elapsed / duration;
        previous = ClampRatio(ratio) * (opacityTween_.desired - opacityTween_.current) + opacityTween_.current;
        value = opacityTween_.desired;
    }
    if (duration <= opacityTween_.elapsed) {
        if (duration > 0.0f) {
            value = ClampRatio(opacityTween_.elapsed / duration) * (value - opacityTween_.current) + opacityTween_.current;
        }
    } else {
        opacityTween_.elapsed += milliseconds * (1.0f / 1000.0f);
        if (opacityTween_.elapsed < duration) {
            value = ClampRatio(opacityTween_.elapsed / duration) * (value - opacityTween_.current) + opacityTween_.current;
        } else {
            opacityTween_.duration = 0.0f;
            opacityTween_.current = value;
        }
    }
    if (value == previous && !std::isnan(value) && !std::isnan(previous)) return;
    for (IAutomatonModel* model : models_) {
        if (!model) continue;
        model->SetOpacity(value <= 1.0f ? value : 1.0f, value < 1.0f);
    }
}

// ---- flags and small accessors ---------------------------------------------------------------------------------------
void cSC4Automaton::SetAutomataFlag(std::uint32_t flag, bool on) {
    automataFlags_ = on ? (automataFlags_ | flag) : (automataFlags_ & ~flag);
}

bool cSC4Automaton::CheckAutomataFlag(std::uint32_t flag) const { return (automataFlags_ & flag) != 0; }

bool cSC4Automaton::GetMarkedForRemove() const { return CheckAutomataFlag(kAutomataFlagMarkedForRemove); }
void cSC4Automaton::SetMarkedForRemove(bool on) {
    if (on) TraceFirstRemoval(this, __builtin_return_address(0));
    SetAutomataFlag(kAutomataFlagMarkedForRemove, on);
}
bool cSC4Automaton::GetSelfControlling() const { return CheckAutomataFlag(kAutomataFlagSelfControlling); }
void cSC4Automaton::SetSelfControlling(bool on) { SetAutomataFlag(kAutomataFlagSelfControlling, on); }
bool cSC4Automaton::GetReachedDestination() const { return CheckAutomataFlag(kAutomataFlagReachedDestination); }
bool cSC4Automaton::GetSpecialRouteFlag() const { return CheckAutomataFlag(kAutomataFlagSpecialRoute); }
void cSC4Automaton::SetSpecialRouteFlag(bool on) { SetAutomataFlag(kAutomataFlagSpecialRoute, on); }
bool cSC4Automaton::GetDisabled() const { return CheckAutomataFlag(kAutomataFlagDisabled); }

float cSC4Automaton::GetSpeedModifier() const {
    const float modifier = Host() ? Host()->SimSpeedModifier() : 0.0f;
    if (CheckAutomataFlag(kAutomataFlagIgnoreSpeedModifier)) return 0.0f < modifier ? 1.0f : 0.0f;
    return modifier;
}

// ---- effects, lighting, attraction -----------------------------------------------------------------------------------
// i386 0x000c06c6. A key's effect counts as held while the player-drive record's key byte (i386 +0x205 + key) is set.
void cSC4Automaton::StartAllEffects() {
    IAutomatonEffects* effects = EnsureEffects();
    if (!effects) return;
    std::vector<AutomatonKeyEffect> keys;
    if (IAutomatonGroupTemplate* group = GetAutomataGroup()) group->KeyEffects(keys);
    std::vector<std::pair<std::string, bool>> keyed;
    auto* drive = static_cast<tAutomataStatePlayerDrive*>(FindState(kStatePlayerDrive));
    for (const AutomatonKeyEffect& key : keys)
        keyed.emplace_back(key.effect, drive && key.key < 13 && drive->keyEffectOn205[key.key] != 0);
    effects->StartAllEffectsByKeys(keyed);
}

scene::MovingRide cSC4Automaton::Ride() const {
    scene::MovingRide ride;
    if (mark_.number == 0 || !platform::CitySimBeside()) return ride;
    ride.number = mark_.number;
    ride.ticks = scene::movingTicks.count + 1;   // it is counted when it is over
    ride.place[0] = position_.x, ride.place[1] = position_.y, ride.place[2] = position_.z;
    ride.heading[0] = orientation_.x, ride.heading[1] = orientation_.y, ride.heading[2] = orientation_.z;
    return ride;
}

void cSC4Automaton::UpdateEffects() {
    const scene::MovingCarrier carries(Ride());
    if (IAutomatonEffects* effects = EnsureEffects()) effects->Update(position_, orientation_, actualSpeed_);   // Windows 0x00505940: +0x94 = the actual speed (0x004facf0)
}

void cSC4Automaton::AddRegEffect(const cRZString& effect, const cRZString& point) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->AddRegEffect(effect, point);
}

void cSC4Automaton::FindRegEffect(const cRZString& effect) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->FindRegEffect(effect);
}

void cSC4Automaton::RemoveRegEffect(const cRZString& effect) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->RemoveRegEffect(effect);
}

void cSC4Automaton::StartNamedEffects(const cRZString& effect, int transition, bool loop) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->StartNamed(effect, transition, loop);
}

// Stopping, toggling and recreating end with UpdateEffects (Windows 0x004fae00, 0x004fae30, 0x004fae60); starting does not.
// A vehicle at rest never moves, so the haze effect its drive tick stops is what places the effects of its held keys.
void cSC4Automaton::StopNamedEffects(const cRZString& effect, int transition) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->StopNamed(effect, transition);
    UpdateEffects();
}

void cSC4Automaton::ToggleNamedEffects(const cRZString& effect, int transition, bool on) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->ToggleNamed(effect, transition, on);
    UpdateEffects();
}

void cSC4Automaton::RecreateNamedEffects(const cRZString& effect, int transition, bool on) {
    if (IAutomatonEffects* effects = EnsureEffects()) effects->RecreateNamed(effect, transition, on);
    UpdateEffects();
}

// i386 0x000be656: the effects of the group's player-drive keys stop, except those whose key is held (the drive record's
// key byte, i386 +0x205 + key).
void cSC4Automaton::StopKeyEffects() {
    if (!effects_) return;
    std::vector<AutomatonKeyEffect> keys;
    if (IAutomatonGroupTemplate* group = GetAutomataGroup()) group->KeyEffects(keys);
    auto* drive = static_cast<tAutomataStatePlayerDrive*>(FindState(kStatePlayerDrive));
    for (const AutomatonKeyEffect& key : keys) {
        if (drive && key.key < 13 && drive->keyEffectOn205[key.key] != 0) continue;
        effects_->StopNamed(cRZString(key.effect.c_str()), 1);
    }
}

// i386 0x000c050c: every player-drive key of the group that names a registration point gets its effect there, not started.
void cSC4Automaton::InitKeyEffects() {
    if (!effects_) return;
    std::vector<AutomatonKeyEffect> keys;
    if (IAutomatonGroupTemplate* group = GetAutomataGroup()) group->KeyEffects(keys);
    for (const AutomatonKeyEffect& key : keys)
        if (!key.point.empty()) effects_->AddKeyEffect(cRZString(key.point.c_str()), cRZString(key.effect.c_str()));
}

// The lighting processor (Windows +0x12c) lights the first model. Windows 0x005093a0: with models, lighting allowed and a
// first model the processor does not hold yet, SetModel(first) and keep it when that succeeds; every other case (no
// models, flag 0x100000, a failed SetModel, or the first model ALREADY held) leaves the processor empty.
// QUIRK (Windows): the already-held case empties it too, so adding a second model (an auxiliary one) stops the
// relighting until the next InitLighting finds a different first model; LoadModels ends with one, which binds it again.
void cSC4Automaton::InitLighting() {
    if (!models_.empty() && !CheckAutomataFlag(kAutomataFlagNoLighting) && models_.front() != litModel_) {
        IAutomatonModel* first = models_.front();
        ReleaseLitModel();
        first->AddRef();
        litModel_ = first;
        if (first->InitModelProcessor()) return;
    }
    ReleaseLitModel();
}

void cSC4Automaton::ReleaseLitModel() {
    if (!litModel_) return;
    IAutomatonModel* model = litModel_;
    litModel_ = nullptr;
    model->ReleaseModelProcessor();
    model->Release();
}

// Windows 0x00509290: relight the first model (cS3DModelProcessor::LightModel with SL::spLightingManager, no rotation
// flip) once the automaton has moved or turned past the zoom's thresholds since the last lighting. Tables at Windows
// 0x00a95540 (squared distance per zoom) and 0x00a95554 (orientation x/y/z change per zoom).
namespace {
constexpr float kRelightDistanceSquared[5] = {9216.0f, 9216.0f, 9216.0f, 4096.0f, 2304.0f};
constexpr float kRelightTurn[5][3] = {{0.3f, 0.4f, 0.3f}, {0.3f, 0.4f, 0.3f}, {0.3f, 0.4f, 0.3f},
                                      {0.2f, 0.4f, 0.2f}, {0.2f, 0.3f, 0.2f}};
}  // namespace

void cSC4Automaton::UpdateLighting() {
    if (CheckAutomataFlag(kAutomataFlagNoLighting) || !Host() || !Host()->LightingAvailable()) return;
    if (!litModel_ || !litModel_->HasProcessorModel()) return;
    std::uint32_t zoom = Host()->ViewZoom();
    if (zoom > 4) zoom = 4;   // the view's zoom is 0..4 (the tables hold five entries)
    float* lastPosition = unset_;
    float* lastOrientation = unset_ + 3;
    const float dx = position_.x - lastPosition[0];
    const float dy = position_.y - lastPosition[1];
    const float dz = position_.z - lastPosition[2];
    if (kRelightTurn[zoom][0] < std::fabs(orientation_.x - lastOrientation[0]) ||
        kRelightTurn[zoom][1] < std::fabs(orientation_.y - lastOrientation[1]) ||
        kRelightTurn[zoom][2] < std::fabs(orientation_.z - lastOrientation[2]) ||
        kRelightDistanceSquared[zoom] < dx * dx + dy * dy + dz * dz) {
        litModel_->LightModel();
        lastPosition[0] = position_.x;
        lastPosition[1] = position_.y;
        lastPosition[2] = position_.z;
        lastOrientation[0] = orientation_.x;
        lastOrientation[1] = orientation_.y;
        lastOrientation[2] = orientation_.z;
    }
}

void cSC4Automaton::UpdateAttraction() {
    if (CheckAutomataFlag(kAutomataFlagIgnoreAttractors) || !Host()) return;
    cSC4AutomataController* controller = Host()->FindAttraction(this, &attraction_, &attractionDistance_, &attractionStrength_);   // i386 0x000c65d2: +0xa4, +0x9c, +0xa0
    if (controller) controller->AddRef();
    if (controller != attractionController_) {
        if (attractionController_) {
            while (true) {
                tAutomataState* top = GetState();
                if (!top || top->controller != attractionController_) break;
                PopState();
            }
        }
        // +0x98 is a cRZAutoRefCount: the member holds its own reference (every other site releases one). Without it the first
        // automaton to leave an attractor's reach freed the controller under the manager and its grid.
        if (attractionController_) attractionController_->Release();
        attractionController_ = controller;
        if (attractionController_) attractionController_->AddRef();
    }
    if (attractionController_) {
        const tBehaviorTemplate* behavior = attractionController_->GetBehaviorTemplate(attractionDistance_, &position_.x);
        if (behavior && Host()->RandomUnit() <= behavior->percentage) {
            while (true) {
                tAutomataState* top = GetState();
                if (!top) break;
                if (top->controller == nullptr) break;
                if (top->controller->GetOccupant() != attractionController_->GetOccupant() ||
                    top->stateType == behavior->state)
                    break;
                PopState();
            }
            tAutomataState* top = GetState();
            if (!top || top->runtime30 != reinterpret_cast<std::uint64_t>(behavior))
                PushBehavior(behavior, attractionController_);
        }
    }
    if (controller) controller->Release();
}

// ---- callbacks -------------------------------------------------------------------------------------------------------
void cSC4Automaton::AddCallback(cIGZMessageTarget2* target) {
    if (!target) return;
    for (const cRZAutoRefCount<cIGZMessageTarget2>& callback : callbacks_) {
        if (callback.get() == target) return;
    }
    callbacks_.emplace_back(target);
}

void cSC4Automaton::RemoveCallback(cIGZMessageTarget2* target) {
    for (auto it = callbacks_.begin(); it != callbacks_.end(); ++it) {
        if (it->get() == target) {
            callbacks_.erase(it);
            return;
        }
    }
}

void cSC4Automaton::SendCallbackMessage(std::uint32_t event, std::uint32_t data) {
    if (callbacks_.empty()) return;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(kAutomatonMsgAutomaton);
    message->SetVoid1(this);
    message->SetData2(event);
    message->SetData3(data);
    // The next node is taken before the call (as the original does): a callback may remove itself from the list.
    for (auto it = callbacks_.begin(); it != callbacks_.end();) {
        cIGZMessageTarget2* callback = it->get();
        ++it;
        if (callback) callback->DoMessage(message);
    }
    message->Release();
}

// ---- sound -----------------------------------------------------------------------------------------------------------
bool cSC4Automaton::StartSFX(std::uint32_t sfx) {
    if (sfx == 0 || !Host()) return false;
    constexpr std::uint32_t kSfxStartMessage = 0x8a385dd8;
    soundInstanceId_ = Host()->GenerateSoundInstanceId();
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(kSfxStartMessage);
    message->SetIGZUnknown(AsOccupant());   // Windows 1.1.641 0x509950: the handler asks it where to place the sound
    message->SetData1(sfx);
    message->SetData2(soundInstanceId_);
    Host()->PostMessage(message);
    message->Release();
    return true;
}

bool cSC4Automaton::StopSFX(std::uint32_t sfx) {
    (void)sfx;
    if (soundInstanceId_ == 0 || !Host()) return true;
    constexpr std::uint32_t kSfxStopMessage = 0xaa396960;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(kSfxStopMessage);
    message->SetVoid1(this);
    message->SetData2(soundInstanceId_);
    Host()->PostMessage(message);
    message->Release();
    return true;
}

// 0x10010ea18: the active sound loop reads its parameters from occupant property 0x6c044bb5 once, when first enabled.
void cSC4Automaton::EnableActiveSound(bool on) {
    if (!activeSoundEnabled_ && on) {
        activeSoundData_.clear();
        cSCPropertyHelp::GetPropertyValue(AsPropertyHolder(), kAutomatonPropertyActiveSound, activeSoundData_);
    }
    activeSoundEnabled_ = on;
}

// Mac i386 0x000bcb0c. Every 100 ms: the sound for the view's zoom (the last entry for a closer zoom than the list has;
// none while the loop is off or in driving mode); a loop playing another sound stops, the new one starts under a new
// instance id, and the playing loop follows the automaton (a coordinate below 0 is sent as 0).
void cSC4Automaton::UpdateActiveSound(float milliseconds) {
    IAutomatonHost* host = Host();
    if (!host || !host->SoundSystemAvailable()) return;
    const std::uint32_t count = static_cast<std::uint32_t>(activeSoundData_.size());
    if (count == 0) return;
    activeSoundTimer_ += milliseconds;
    if (activeSoundTimer_ <= 100.0f) return;
    activeSoundTimer_ = 0.0f;
    std::uint32_t level = host->ViewZoom();
    if (count <= level) level = count - 1;
    const std::uint32_t sound = (!activeSoundEnabled_ || host->IsDrivingMode()) ? 0 : activeSoundData_[level];
    if (activeSoundHandle_ != 0 && sound != activeSoundId_) {
        host->StopSoundLoop(activeSoundHandle_);
        activeSoundHandle_ = 0;
        activeSoundId_ = 0;
    }
    if (activeSoundHandle_ == 0) {
        if (sound == 0) return;
        activeSoundHandle_ = host->GenerateSoundInstanceId();
        activeSoundId_ = sound;
        host->StartSoundLoop(activeSoundId_, activeSoundHandle_);
    }
    float position[3] = {0.0f, 0.0f, 0.0f};
    GetPosition(position);
    for (float& coordinate : position) if (coordinate <= 0.0f) coordinate = 0.0f;
    host->MoveSoundLoop(activeSoundHandle_, static_cast<std::uint32_t>(position[0]), static_cast<std::uint32_t>(position[1]),
                        static_cast<std::uint32_t>(position[2]));
}

// ---- states ----------------------------------------------------------------------------------------------------------
tAutomataState* cSC4Automaton::GetState() { return states_.empty() ? nullptr : states_.back(); }

tAutomataState* cSC4Automaton::FindState(std::uint32_t state) const {
    for (auto it = states_.rbegin(); it != states_.rend(); ++it) {
        if (*it && (*it)->stateType == state) return *it;
    }
    return nullptr;
}

// 0x10010d0d4: the original answers the state whose stored stack index (+0x18) is one less; the port's state record
// stores the state id there, so the predecessor is found by position in the stack (the same answer while the stack is
// well formed).
tAutomataState* cSC4Automaton::PrevState(const tAutomataState* state) const {
    if (state == nullptr || states_.empty() || states_.front() == state) return nullptr;
    for (std::size_t i = 1; i < states_.size(); ++i) {
        if (states_[i] == state) return states_[i - 1];
    }
    return nullptr;
}

std::uint32_t cSC4Automaton::GetBehavior() const { return states_.empty() || !states_.back() ? 0 : states_.back()->stateType; }

tAutomataState* cSC4Automaton::CreateAutomataState(std::uint32_t state) {
    tAutomataState* created = nullptr;
    switch (state) {
        case 8: {
            auto* value = new tAutomataStateRiotLeader();
            value->value38 = -1;
            value->value3c = -1;
            created = value;
            break;
        }
        case kStateRandomWalk: created = new tAutomataStateRandomWalk(); break;
        case kStatePlummet: created = new tAutomataStatePlummet(); break;
        case kStatePlopJump: created = new tAutomataStatePlopJump(); break;
        case kStatePlayerDrive: created = new tAutomataStatePlayerDrive(); break;
        case kStateBumped: created = new tAutomataStateBumped(); break;
        case kStateAttachAnim: created = new tAutomataStateAttachAnim(); break;
        case kStateCollide: created = new tAutomataStateCollide(); break;
        case kStatePullOver: created = new tAutomataStatePullOver(); break;
        case kStatePursuit: created = new tAutomataStateChase(); break;
        default: created = new tAutomataState(); break;
    }
    if (created) created->stateType = state;
    return created;
}

void cSC4Automaton::ClearStateStack() {
    for (tAutomataState* state : states_) {
        if (!state) continue;
        state->Shutdown(this);
        delete state;
    }
    states_.clear();
}

bool cSC4Automaton::SetState(std::uint32_t state, cSC4AutomataController* controller, float timer, bool flag,
                             std::uint32_t animOffset, std::uint32_t sfx, const tBehaviorTemplate* behavior) {
    while (!states_.empty()) {
        tAutomataState* top = states_.back();
        if (top && top->flag) return false;
        if (!PopState()) break;
    }
    return PushState(state, controller, timer, flag, animOffset, sfx, behavior);
}

bool cSC4Automaton::PushState(std::uint32_t stateType, cSC4AutomataController* controller, float timer, bool flag,
                              std::uint32_t animOffset, std::uint32_t sfx, const tBehaviorTemplate* behavior) {
    if (stateType == 0 && controller == nullptr) {
        if (states_.empty()) return false;
        return SetState(0, nullptr, timer, flag, animOffset, sfx, behavior);
    }
    if (!states_.empty()) {
        tAutomataState* top = states_.back();
        if (top && top->stateType == stateType && top->controller == controller) return false;
    }
    HandleExitState(states_.empty() ? nullptr : states_.back());
    tAutomataState* state = CreateAutomataState(stateType);
    if (!state) return false;
    states_.push_back(state);
    state->stateType = stateType;
    state->controller = controller;
    state->timer = timer;
    state->flag = flag;
    state->value28 = animOffset;
    state->soundHandle = sfx;
    state->runtime30 = reinterpret_cast<std::uint64_t>(behavior);
    if (controller) controller->AddRef();
    state->stateId = static_cast<std::uint32_t>(states_.size() - 1);
    HandleEnterState(state);
    return true;
}

bool cSC4Automaton::PopState() {
    if (states_.empty()) return false;
    tAutomataState* state = states_.back();
    HandleExitState(state);
    if (!state->flag || state->stateType == kStateIdle) {
        if (state->controller) state->controller->Release();
        states_.pop_back();
        delete state;
        if (!GetSelfControlling() && !states_.empty()) HandleEnterState(states_.back());
        return true;
    }
    PushState(kStateIdle, nullptr, -1.0f, false, 0, 0, nullptr);
    return true;
}

void cSC4Automaton::SetBehavior(const tBehaviorTemplate* behavior, cSC4AutomataController* controller) {
    HandleExitState(GetState());
    ClearStateStack();
    PushBehavior(behavior, controller);
}

bool cSC4Automaton::PushBehavior(const tBehaviorTemplate* behavior, cSC4AutomataController* controller) {
    if (!behavior) return false;
    std::uint32_t sfx = 0;
    std::uint32_t animOffset = 0;
    if (!behavior->sfx.empty() && Host()) sfx = behavior->sfx[Host()->RandomBelow(static_cast<std::uint32_t>(behavior->sfx.size()))];
    if (!behavior->anims.empty() && Host())
        animOffset = GetAnimOffsetByName(behavior->anims[Host()->RandomBelow(static_cast<std::uint32_t>(behavior->anims.size()))]);
    const float timer = behavior->GetTimeoutMilliseconds();   // -1.0f = no timeout
    return PushState(behavior->state, controller, timer, behavior->final, animOffset, sfx, behavior);
}

void cSC4Automaton::SetSpeedFromBehaviorTemplate(const tBehaviorTemplate* behavior) {
    if (!behavior) return;
    float speed = defaultSpeed_;
    std::int32_t kph = behavior->kph[0];
    if (kph > 0 && behavior->kph[1] > 0) {
        if (kph != behavior->kph[1] && Host()) kph = Host()->RandomInt(kph, behavior->kph[1]);
        speed = static_cast<float>(kph) * kAutomatonSpeedScale;
    }
    const float multiplyLow = behavior->kphMultiply[0];
    const float multiplyHigh = behavior->kphMultiply[1];
    if (multiplyLow != multiplyHigh || std::isnan(multiplyLow) || std::isnan(multiplyHigh)) {
        if (Host()) speed = static_cast<float>(static_cast<double>(speed) * Host()->RandomDouble(multiplyLow, multiplyHigh));
    } else {
        speed *= multiplyLow;
    }
    SetSpeed(speed, behavior->acceleration);
}

void cSC4Automaton::SetAutomataGroup(IAutomatonGroupTemplate* group) {
    if (!group) return;
    automataGroupId_ = group->GroupId();
    if (group->SpeedMin() > 0.0f) {
        float high = group->SpeedMax();
        IAutomatonGroupTemplate* current = group;
        while (high <= 0.0f) {
            current = current->Parent();
            if (!current) {
                high = 0.0f;
                break;
            }
            high = current->SpeedMax();
        }
        if (Host()) {
            const float speed = static_cast<float>(Host()->RandomDouble(group->SpeedMin(), high)) * kAutomatonSpeedScale;
            defaultSpeed_ = speed;
            SetSpeed(speed, 0.0f);
        }
    }
    StopKeyEffects();
    InitKeyEffects();
}

IAutomatonGroupTemplate* cSC4Automaton::GetAutomataGroup() const {
    if (automataGroupId_ == 0 || !Host()) return nullptr;
    return Host()->FindAutomataGroup(automataGroupId_);
}

// 0x100108016: the group of a loaded automaton is the largest occupant group; the original calls
// GetGroupHierarchyDepth for every group but the first and discards the answer (quirk kept).
bool cSC4Automaton::PostInit() {
    if (!saved_ || automataGroupId_ != 0 || !Host()) return true;
    std::set<std::uint32_t> groups;
    if (!GetOccupantGroups(groups)) return true;
    std::uint32_t groupId = 0;
    for (std::uint32_t id : groups) {
        const bool hadPrevious = groupId != 0;
        groupId = id;
        if (hadPrevious) {
            if (IAutomatonGroupTemplate* group = Host()->FindAutomataGroup(groupId)) group->GetGroupHierarchyDepth();
        }
        automataGroupId_ = groupId;
    }
    return true;
}

bool cSC4Automaton::HandleEnterState(tAutomataState* state) {
    if (!state) {
        PlayAnim(static_cast<std::uint32_t>(0));
        SendCallbackMessage(kAutomataEventStateEntered, 0);
        return false;
    }
    state->value2c = automataFlags_;
    PlayAnim(state->value28);
    if (state->soundHandle != 0) StartSFX(state->soundHandle);
    switch (state->stateType) {
        case kStateRandomWalk: {
            auto* walk = static_cast<tAutomataStateRandomWalk*>(state);
            walk->turnTimer = 0.0f;
            walk->walkTimer = -0.01f;   // 0xbc23d70a: stands for an instant, then the first walk starts
            walk->direction = orientation_;
            break;
        }
        case kStatePlummet: {
            auto* plummet = static_cast<tAutomataStatePlummet*>(state);
            plummet->value48 = 0.0f;
            if (Host()) plummet->value44 = static_cast<float>(Host()->RandomDouble(1.0, 2.5) * 1000.0);
            plummet->value40 = orientation_.y;
            plummet->value38 = -0.0041666669f;   // 0xbb88888a
            plummet->value3c = 0.5f;
            plummet->runtime50 = 0;
            break;
        }
        case kStatePlopJump: {
            auto* jump = static_cast<tAutomataStatePlopJump*>(state);
            jump->value38 = position_.y;
            if (Host()) jump->value3c = static_cast<float>(Host()->RandomDouble(30.0, 50.0) * 0.0002777778);
            break;
        }
        case kStatePlayerDrive: {
            auto* drive = static_cast<tAutomataStatePlayerDrive*>(state);
            // i386 0x000c0dd4: the drive starts from the automaton's heading, half its radius behind its position (the
            // off-road integration in the vehicles' DoPlayerDriveTick continues from drivePos54), with the rudder, the
            // damage, the mouse and the on-road report cleared. The original also sets i386 +0x74 to 0 and +0x22c / +0x230
            // to -1; the port has no reader of those three.
            drive->value38 = 0.0f;
            drive->value3c = 0.0f;
            drive->steer48 = orientation_;
            drive->drivePos54 = cS3DVector3{position_.x - orientation_.x * radius_ * 0.5f, position_.y - orientation_.y * radius_ * 0.5f,
                                            position_.z - orientation_.z * radius_ * 0.5f};
            drive->driveDir60 = drive->steer48;
            drive->steering6c = 0.0f;
            drive->damage70 = 0;
            drive->mouseX214 = 0;
            drive->mouseY218 = 0;
            drive->onRoad254 = 0;
            drive->toggle229 = 0;
            // i386 HandleEnterState: every command released, no uses, unlimited, never reloading, ready.
            for (int i = 0; i < 13; ++i) {
                drive->history[i] = -1.0f;
                drive->tableF4[i] = 0.0f;
                drive->tapped[i] = 0;
                drive->limit[i] = -1;
                drive->used[i] = 0;
                drive->reload[i] = -1.0f;
                drive->timer[i] = 0.0f;
                drive->ready[i] = 1;
                drive->keyEffectOn205[i] = 0;
            }
            drive->history[4] = 0.0f;   // i386 +0x8c
            SetMarkedForRemove(false);
            SetOpacity(1.0f, 0.0f);
            SetAutomataFlag(kAutomataFlagPlayerDrive, true);
            SetAutomataFlag(kAutomataFlagSelfControlling, true);
            SetAutomataFlag(kAutomataFlagNoCollision, true);
            speedTween_ = AutomatonTween{0.0f, 0.0f, 0.0f, 0.0f};
            opacityTween_ = AutomatonTween{1.0f, 1.0f, 0.0f, 0.0f};
            break;
        }
        case kStateMagnet:
            SetAutomataFlag(kAutomataFlagPlayerDrive, true);
            SetAutomataFlag(kAutomataFlagIgnorePaths, true);
            break;
        case kStateCollide:
            AddToCollisionSystem(static_cast<tAutomataStateCollide*>(state));
            break;
        default: break;
    }
    const auto* behavior = reinterpret_cast<const tBehaviorTemplate*>(state->runtime30);
    if (behavior) {
        if (behavior->ignorePaths) SetAutomataFlag(kAutomataFlagIgnorePaths, true);
        if (behavior->ignoreRoads) SetAutomataFlag(kAutomataFlagIgnoreRoads, true);
        if (behavior->ignoreTerrain) SetAutomataFlag(kAutomataFlagIgnoreTerrain, true);
        if (behavior->ignoreAttractors) SetAutomataFlag(kAutomataFlagIgnoreAttractors, true);
        if (behavior->avoidLots) SetAutomataFlag(kAutomataFlagAvoidLots, true);
        if (behavior->avoidRoads) SetAutomataFlag(kAutomataFlagAvoidRoads, true);
        SetSpeedFromBehaviorTemplate(behavior);
    }
    std::uint32_t stateType = state->stateType;
    if (stateType == kStateIdle) {
        Remove(false);
        stateType = state->stateType;
    }
    SendCallbackMessage(kAutomataEventStateEntered, stateType);
    if (state->controller) return state->controller->HandleEnterState(ControllerLinkFor(), state->stateType);
    return false;
}

bool cSC4Automaton::HandleExitState(const tAutomataState* state) {
    if (!state) return false;
    const std::uint32_t stateType = state->stateType;
    if (stateType == kStatePlayerDrive) {
        StopKeyEffects();
    } else if (stateType != kStateCollide) {
        if (stateType == kStateAttachAnim) {
            auto* attach = const_cast<tAutomataStateAttachAnim*>(static_cast<const tAutomataStateAttachAnim*>(state));
            if (attach->animation) {
                attach->animation->Release();
                attach->animation = nullptr;
            }
            if (attach->model) {   // i386 0x000c0418: the attached instance leaves with its state
                IAutomatonModel* model = attach->model;
                attach->model = nullptr;
                RemoveModelInstance(model);
                model->Release();
            }
        }
    } else {
        const_cast<tAutomataState*>(state)->Shutdown(this);
    }
    if (state->soundHandle != 0) StopSFX(state->soundHandle);
    automataFlags_ = (automataFlags_ & 0x600c001u) | state->value2c;
    SendCallbackMessage(kAutomataEventStateExited, stateType);
    if (state->controller) return state->controller->HandleExitState(ControllerLinkFor(), state->stateType);
    return true;
}

// 0x10010c00a (i386 0x000c29a2): once per automaton, a nameless node (the automaton's cIGZUnknown) under the automata script
// system's node, with the position as three float values ("x", "y", "z", flags 2) and six commands registered with a null
// handle (the registry then uses the entry itself), each carrying the automaton's cIGZUnknown as its context.
void cSC4Automaton::RegisterInGameDataRegistry() {
    cISC4GameDataRegistry* registry = RegistryOfSource();
    cIGZUnknown* system = g_registrySource.scriptSystem ? g_registrySource.scriptSystem() : nullptr;
    if (!registry) return;
    cIGZUnknown* self = static_cast<cISC4Occupant*>(this);
    if (registry->GetEntryID(self) != 0) return;
    nsISC4GameDataRegistry::AddNode<cIGZUnknown, cIGZUnknown>(self, "", system, 0, nullptr, registry);
    nsISC4GameDataRegistry::AddValue<cSC4Automaton>(&position_.x, "x", nsISC4GameDataRegistry::GenericValueExchnageFuncFloat32, this, 2, nullptr, registry);
    nsISC4GameDataRegistry::AddValue<cSC4Automaton>(&position_.y, "y", nsISC4GameDataRegistry::GenericValueExchnageFuncFloat32, this, 2, nullptr, registry);
    nsISC4GameDataRegistry::AddValue<cSC4Automaton>(&position_.z, "z", nsISC4GameDataRegistry::GenericValueExchnageFuncFloat32, this, 2, nullptr, registry);
    const struct { const char* name; GameDataCommandFn fn; } commands[] = {
        {"fade_out", sFadeOut}, {"remove", sRemove}, {"attach_anim", sAttachAnim},
        {"play_anim", sPlayAnim}, {"play_sfx", sPlaySfx}, {"push_state", sPushState},
    };
    for (const auto& command : commands)
        nsISC4GameDataRegistry::AddValue<cIGZUnknown>(nullptr, command.name, command.fn, self, 0, self, registry);
}

// 0x10010cc76 (i386 0x000bb9de): the node goes with its whole subtree.
void cSC4Automaton::UnregisterInGameDataRegistry() {
    if (cISC4GameDataRegistry* registry = RegistryOfSource()) registry->RemoveChildEntry(static_cast<cIGZUnknown*>(static_cast<cISC4Occupant*>(this)));
}

namespace {
// The commands' common head: entry context (vslot 0x48 of GetEntryID(handle)) asked for the automaton interface; counted.
cSC4Automaton* CommandAutomaton(void* handle, cISC4GameDataRegistry* registry) {
    if (!registry) return nullptr;
    auto* context = static_cast<cIGZUnknown*>(registry->GetEntryContext(registry->GetEntryID(handle)));
    void* automaton = nullptr;
    if (!context || !context->QueryInterface(kAutomatonIid, &automaton)) return nullptr;
    return static_cast<cSC4Automaton*>(automaton);
}
// = cSC4AutomataScriptSystem::GetHexFromVariant (the commands call it there; a copy keeps the script system out of every link
// that has the automaton): a Lua string (0x800e) is read as hex, anything else has to convert to uint32, else 0.
std::uint32_t HexFromVariant(cIGZVariant& value) {
    if (value.GetType() == 0x800e) {
        cRZString text;
        value.GetValString(text);
        return static_cast<std::uint32_t>(std::strtoul(text.ToChar(), nullptr, 16));
    }
    std::uint32_t result = 0;
    return value.GetValUint32(result) ? result : 0;
}
cGZPersistResourceKey CommandKey(cIGZCommandParameterSet* in) {   // type, group, instance as hex variants
    cGZPersistResourceKey key{};
    key.type = HexFromVariant((*in)[0]);
    key.group = HexFromVariant((*in)[1]);
    key.instance = HexFromVariant((*in)[2]);
    return key;
}
}  // namespace

// i386 0x000c8ab4: push_state(state [, seconds]); no seconds = no timeout (-1, tAutomataStatePlayerDrive::kDriveCommand_INACTIVE).
bool cSC4Automaton::sPushState(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        const std::uint32_t state = (*in)[0].GetValUint32();
        float timer = -1.0f;
        if (in->GetParameterCount() > 1) timer = (*in)[1].GetValFloat32() * 1000.0f;
        automaton->PushState(state, nullptr, timer, false, 0, 0, nullptr);
        automaton->Release();
    }
    return true;
}

// i386 0x000c91e0 / 0x000c9276: Remove(false) fades the automaton out, Remove(true) takes it away at once.
bool cSC4Automaton::sFadeOut(void* handle, cIGZCommandParameterSet*, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        automaton->Remove(false);
        automaton->Release();
    }
    return true;
}
bool cSC4Automaton::sRemove(void* handle, cIGZCommandParameterSet*, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        automaton->Remove(true);
        automaton->Release();
    }
    return true;
}

// i386 0x000c930c: attach_anim(type, group, instance) -> AttachAnim(key, mode 1, true, -1).
bool cSC4Automaton::sAttachAnim(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        automaton->AttachAnim(CommandKey(in), static_cast<s3d::PlayMode>(1), true, -1.0f);
        automaton->Release();
    }
    return true;
}

// i386 0x000c942c: play_anim(type, group, instance) plays a key; play_anim(name) plays by name. Quirk kept: the one-argument
// form reads parameter 1 (the parameter set's null variant), so the name is always empty.
bool cSC4Automaton::sPlayAnim(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        if (in->GetParameterCount() == 3) {
            automaton->PlayAnim(CommandKey(in));
        } else if (in->GetParameterCount() == 1) {
            cRZString name;
            (*in)[1].GetValString(name);
            automaton->PlayAnimByName(name);
        }
        automaton->Release();
    }
    return true;
}

// i386 0x000c95a0: play_sfx(id), nonzero ids only.
bool cSC4Automaton::sPlaySfx(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet*, cISC4GameDataRegistry* registry) {
    if (cSC4Automaton* automaton = CommandAutomaton(handle, registry)) {
        if (const std::uint32_t sfx = HexFromVariant((*in)[0])) automaton->StartSFX(sfx);
        automaton->Release();
    }
    return true;
}

// ---- animation -------------------------------------------------------------------------------------------------------
// i386 0x000c1570: the key replaces the first instance (ReplaceModelInstance).
bool cSC4Automaton::PlayAnim(const cGZPersistResourceKey& key) {
    if (key.instance != 0 && !models_.empty()) ReplaceModelInstance(models_.front(), key);
    return true;
}

// i386 0x000c14fa: the animation is the primary key's instance plus `animId` (not the instance shown now).
bool cSC4Automaton::PlayAnim(std::uint32_t animId) {
    if (primaryKey_.instance != 0 && !models_.empty()) {
        cGZPersistResourceKey key = primaryKey_;
        key.instance = primaryKey_.instance + animId;
        ReplaceModelInstance(models_.front(), key);
    }
    return true;
}

bool cSC4Automaton::PlayAnimByName(const cRZString& name) {
    PlayAnim(GetAnimOffsetByName(name));
    return true;
}

// 0x10010aee2 (i386 0x000bbb98): the first of the automaton's occupant groups (property 0xaa1dd396) whose group template (the
// script system's, through the city) knows the named animation gives its offset; 0 when none does.
std::uint32_t cSC4Automaton::GetAnimOffsetByName(const cRZString& name) const {
    std::vector<std::uint32_t> groups;
    if (!cSCPropertyHelp::GetPropertyValue(const_cast<cSC4Automaton*>(this)->AsPropertyHolder(), 0xaa1dd396, groups)) return 0;
    for (std::uint32_t groupId : groups) {
        std::uint32_t offset = 0;
        if (IAutomatonGroupTemplate* group = Host()->FindAutomataGroup(groupId); group && group->AnimOffset(name, offset)) return offset;
    }
    return 0;
}

bool cSC4Automaton::AttachAnim(const cGZPersistResourceKey& key, s3d::PlayMode mode, bool flag, float rate) {
    // Mac i386 0x000c1b92: an attach-animation state on top of the stack that owns one more model instance, invisible at
    // first (DoAttachAnimTick fades it in).
    if (!PushState(kStateAttachAnim, nullptr, rate, false, 0, 0, nullptr)) return false;
    auto* attach = static_cast<tAutomataStateAttachAnim*>(GetState());
    attach->flag40 = flag;
    attach->value44 = static_cast<std::uint32_t>(mode);
    IAutomatonModel* model = AddModelInstance(key, true);
    if (model) model->AddRef();
    if (attach->model) attach->model->Release();
    attach->model = model;
    if (!model) return false;
    model->SetPlayMode(mode);
    model->SetOpacity(0.0f, true);
    return true;
}

void cSC4Automaton::UpdateAnimation(float milliseconds) {
    if (Host() && !Host()->AnimationUpdateAllowed()) return;
    for (IAutomatonModel* model : models_) {
        if (model) model->UpdateAnimation(milliseconds);
    }
    if (!callbacks_.empty() && !models_.empty()) {
        const int frame = models_.front()->GetFrame();
        const int frameCount = models_.front()->GetFrameCount();
        if (frameCount - 1 <= frame) SendCallbackMessage(kAutomataEventAnimationDone, 0);
    }
    animTimer_ += milliseconds;
}

// ---- the simulated step ----------------------------------------------------------------------------------------------
// 0x100107ce2: advance the tweens and, while the automaton controls itself, run the state machine or walk towards the
// destination.
bool cSC4Automaton::DoAnimationTick(std::uint32_t unknown, float milliseconds) {
    (void)unknown;
    if (speedTween_.elapsed < speedTween_.duration) {
        speedTween_.elapsed += milliseconds * (1.0f / 1000.0f);
        if (speedTween_.elapsed >= speedTween_.duration) {
            speedTween_.duration = 0.0f;
            speedTween_.current = speedTween_.desired;
        }
    }
    UpdateOpacity(milliseconds);
    UpdateAnimation(milliseconds);
    if (GetSelfControlling()) {
        if (!DoStateTick(milliseconds)) {
            if (!GetReachedDestination()) {
                if (destination_.x < 0.0f || destination_.y < 0.0f || destination_.z < 0.0f) destination_ = position_;
                const cS3DVector3 delta = destination_ - position_;
                const float distance = Length(delta);
                if (distance <= kDestinationEpsilon) {
                    SetAutomataFlag(kAutomataFlagReachedDestination, true);
                    SendCallbackMessage(kAutomataEventDestinationReached, 0);
                } else {
                    orientation_ = delta * (1.0f / distance);
                    const cS3DVector3 velocity = orientation_ * GetCurrentSpeed();
                    const float modifier = GetSpeedModifier();
                    cS3DVector3 next = position_ + velocity * (modifier * milliseconds);
                    if (!CheckAutomataFlag(kAutomataFlagIgnoreRoads) && Host())
                        Host()->PlaceOnNetwork(position_, next, kAutomataMoveNetworkMask);
                    if (!CheckAutomataFlag(kAutomataFlagIgnoreTerrain) && Host())
                        next.y = Host()->TerrainHeight(next.x, next.z);
                    const cS3DVector3 previous = position_;
                    MoveTo(&next.x, &orientation_.x);
                    actualSpeed_ = Length(next - previous) / milliseconds;
                }
            }
        }
    }
    SendCallbackMessage(kAutomataEventTick, 0);
    return true;
}

bool cSC4Automaton::DoStateTick(float milliseconds) {
    if (states_.empty()) return false;
    tAutomataState* state = states_.back();
    if (state->timer > 0.0f) {
        state->timer -= milliseconds;
        if (state->timer < 0.0f) {
            PopState();
            if (states_.empty()) return true;
            state = states_.back();
        }
    }
    if (state->controller &&
        state->controller->HandleStateTick(ControllerLinkFor(), state->stateType, milliseconds)) {
        return true;
    }
    switch (state->stateType) {
        case kStateIdle:
            if (!GetMarkedForRemove()) Remove(false);
            return true;
        case kStateIdleTick: return DoIdleTick(milliseconds);
        case kStateScripted: return DoScriptedTick(milliseconds);
        case kStateRandomWalk: return DoRandomWalkTick(milliseconds);
        case kStatePlopJump: return DoPlopJumpTick(milliseconds);
        case kStatePlayerDrive: return DoPlayerDriveTick(milliseconds);
        case kStateMagnet: return DoMagnetTick(milliseconds);
        case kStateAttachAnim: return DoAttachAnimTick(milliseconds);
        case kStateCollide: return DoCollideTick(milliseconds);
        default: return false;
    }
}

bool cSC4Automaton::DoIdleTick(float milliseconds) {
    (void)milliseconds;
    if (!GetMarkedForRemove()) UpdateAttraction();
    return !GetMarkedForRemove();
}

// i386 0x000c4b58. The walk alternates between walking (walk timer >= 0) and standing (walk timer < 0). While walking,
// every `delay` seconds the heading turns by a random part of a circle (up to +-turn[0], plus turn[1] the same way); the
// automaton steers toward that heading (and its attraction) and steps at its current speed, kept on its network tile or on
// the road / ground height. After `idle_delay` seconds it slows to a stop for `idle_time` seconds, with the idle
// animation once it is slow enough; an idle delay of 0 never stands.
bool cSC4Automaton::DoRandomWalkTick(float milliseconds) {
    tAutomataState* generic = GetState();
    if (!generic) return true;
    auto* state = static_cast<tAutomataStateRandomWalk*>(generic);
    static const tBehaviorTemplate sDefaultBehaviorTemplate;
    const auto* behavior = reinterpret_cast<const tBehaviorTemplate*>(state->runtime30);
    if (!behavior) behavior = &sDefaultBehaviorTemplate;
    const auto random = [this](float lo, float hi) { return Host() ? Host()->RandomDouble(lo, hi) : static_cast<double>(lo); };
    const float seconds = milliseconds * (1.0f / 1000.0f);
    const float walkTimer = state->walkTimer;
    if (0.0f <= walkTimer) {
        bool walking = std::fabs(behavior->idleDelay[0] - 1e-05f) < 0.0001f;   // no idle delay: the timer is left alone
        if (!walking) {
            state->walkTimer = walkTimer - seconds;
            walking = 0.0f < state->walkTimer;
        }
        if (walking) {
            float turnTimer = state->turnTimer - seconds;
            state->turnTimer = turnTimer;
            while (turnTimer <= 0.0f) {
                const float wait = static_cast<float>(random(behavior->delay[0], behavior->delay[1]));
                state->turnTimer = turnTimer + wait;
                const float heading = static_cast<float>(std::atan2(static_cast<double>(state->direction.z), static_cast<double>(state->direction.x)));
                const float turn = Host() ? static_cast<float>(Host()->RandomDouble(static_cast<double>(-behavior->turn[0]) - 1e-05,
                                                                                    static_cast<double>(behavior->turn[0]) + 1e-05))
                                          : 0.0f;
                float angle = turn * 6.2831855f + heading;
                if (0.0f <= turn) angle = behavior->turn[1] * 6.2831855f + angle;
                else angle = angle - behavior->turn[1] * 6.2831855f;
                const float sine = std::sin(angle);
                state->direction.x = std::cos(angle);
                state->direction.y = 0.0f;
                state->direction.z = sine;
                turnTimer = state->turnTimer;
                if (!(0.0f < wait)) break;   // port guard: the original spins here on a delay range of 0
            }
            cS3DVector3 heading = state->direction;
            if (!CheckAutomataFlag(kAutomataFlagIgnoreAttractors)) heading = heading + attraction_;
            const float blend = milliseconds * (1.0f / 500.0f);
            heading.z = blend * heading.z + orientation_.z;
            heading.y = blend * heading.y + orientation_.y;
            heading.x = blend * heading.x + orientation_.x;
            nS3D::Normalize(heading);
            cS3DVector3 next = position_;
            const float modifier = GetSpeedModifier();
            const float speed = GetCurrentSpeed();
            next.x = speed * heading.x * modifier * milliseconds + next.x;
            next.y = speed * heading.y * modifier * milliseconds + next.y;
            next.z = speed * heading.z * modifier * milliseconds + next.z;
            if (!CheckAutomataFlag(kAutomataFlagIgnoreRoads)) {
                if (Host()) Host()->ConstrainVectorToNetworkTile(position_, next, 0xc49);
            } else if (!CheckAutomataFlag(kAutomataFlagIgnoreTerrain)) {
                if (Host()) next.y = Host()->RoadAltitude(next.x, next.z);
            }
            MoveTo(&next.x, &heading.x);
            if (!CheckAutomataFlag(kAutomataFlagIgnoreAttractors)) UpdateAttraction();
        } else {
            state->walkTimer = -static_cast<float>(random(behavior->idleTime[0], behavior->idleTime[1]));
            SetSpeed(0.0f, behavior->deceleration);
        }
    } else {
        state->walkTimer = walkTimer + seconds;
        if (state->walkTimer < 0.0f) {
            if (!state->idleAnimStarted && GetCurrentSpeed() < 0.01f) {
                state->idleAnimStarted = true;
                PlayAnimByName(cRZString("idle"));   // kszIdleAnimName
            }
        } else {
            state->walkTimer = static_cast<float>(random(behavior->idleDelay[0], behavior->idleDelay[1]));
            SetSpeedFromBehaviorTemplate(behavior);
            state->idleAnimStarted = false;
            PlayAnim(state->value28);
        }
    }
    return true;
}

bool cSC4Automaton::DoPlopJumpTick(float milliseconds) {
    if (CheckAutomataFlag(kAutomataFlagMarkedForRemove)) return false;
    tAutomataState* generic = GetState();
    if (!generic) return true;
    auto* state = static_cast<tAutomataStatePlopJump*>(generic);
    cS3DVector3 next = position_;
    const float risen = state->value3c * milliseconds + position_.y;
    float height = state->value38;
    if (height <= risen) {
        state->value3c += milliseconds * -5.5555563e-05f;
        height = risen;
    }
    next.y = height;
    MoveTo(&next.x, nullptr);
    return true;
}

// i386 0x000bc412: advances the held commands' times (capped at FLT_MAX), runs TranslatePlayerDriveCommands, and records the
// occupant-manager cell under the automaton in the drive record (i386 +0x26c / +0x270).
bool cSC4Automaton::DoPlayerDriveTick(float milliseconds) {
    if (CheckAutomataFlag(kAutomataFlagMarkedForRemove)) return false;
    tAutomataState* generic = GetState();
    if (!generic) return true;
    auto* state = static_cast<tAutomataStatePlayerDrive*>(generic);
    for (float& value : state->history) {
        if (value < 0.0f) continue;
        float next = 3.4028235e+38f;
        if (value < 3.4028235e+38f - milliseconds) {
            next = value + milliseconds;
            value = next;
        }
        value = next;
    }
    TranslatePlayerDriveCommands(state, milliseconds);
    if (Host()) Host()->OccupantManagerCell(position_.x, position_.z, state->cellX298, state->cellZ29c);
    return true;
}

bool cSC4Automaton::DoBumpedTick(float milliseconds) {
    (void)milliseconds;
    return !CheckAutomataFlag(kAutomataFlagMarkedForRemove);
}

// PARTIAL: the heading is turned towards the attraction controller's position and the step goes through the network;
// the original's terrain/network flag test (slot 0xf8, argument dropped by the decompiler) is taken to be 0x20000.
bool cSC4Automaton::DoMagnetTick(float milliseconds) {
    (void)milliseconds;
    if (CheckAutomataFlag(kAutomataFlagMarkedForRemove)) return false;
    tAutomataState* state = GetState();
    if (state && state->controller) {
        cS3DVector3 target{0.0f, 0.0f, 0.0f};
        state->controller->GetPosition(&target.x);
        target = target - position_;
        const float distance = Length(target);
        if (distance > 0.0001f) {
            // i386 0x000c49d0: one step of the current speed (the tween at +0x1b0) toward the controller per tick, not
            // scaled by the tick's milliseconds; on the terrain unless flag 0x40000; MoveTo without a direction.
            cS3DVector3 direction = target;
            nS3D::Normalize(direction);   // cS3DVector3::Normalize
            const float speed = GetCurrentSpeed();
            cS3DVector3 next{speed * direction.x + position_.x, speed * direction.y + position_.y,
                             direction.z * speed + position_.z};
            if (!CheckAutomataFlag(kAutomataFlagIgnoreTerrain) && Host()) next.y = Host()->TerrainHeight(next.x, next.z);
            MoveTo(&next.x, nullptr);
        }
    }
    UpdateAttraction();
    return true;
}

bool cSC4Automaton::DoScriptedTick(float milliseconds) {
    (void)milliseconds;
    return !CheckAutomataFlag(kAutomataFlagMarkedForRemove);
}

bool cSC4Automaton::DoCollideTick(float milliseconds) {
    (void)milliseconds;
    if (CheckAutomataFlag(kAutomataFlagMarkedForRemove)) return false;
    if (IsFlagSet(kAutomatonOccupantInRenderer)) SetVisible(false);
    if (!models_.empty()) {
        float bounds[6];
        models_.front()->GetWorldBounds(bounds, bounds + 3);   // the occupant's box is where the model stands (instance vslot 0x20)
        std::memcpy(boundingBox_, bounds, sizeof(boundingBox_));
    }
    if (IsFlagSet(kAutomatonOccupantInManager) && Host()) Host()->RefreshOccupant(this);
    if (animTimer_ > 100.0f) {
        SendCallbackMessage(kAutomataEventMoveFinished, 0);
        animTimer_ = 0.0f;
    }
    return true;
}

bool cSC4Automaton::DoAttachAnimTick(float milliseconds) {
    // Mac i386 0x000bbf9c: the attached instance fades in over half the automata fade time; an animation that does not
    // repeat (any mode but ping-pong and loop) ends the state on its last frame.
    if (CheckAutomataFlag(kAutomataFlagMarkedForRemove)) return false;
    tAutomataState* state = GetState();
    if (!state) return true;
    auto* attach = static_cast<tAutomataStateAttachAnim*>(state);
    if (IAutomatonModel* model = attach->model) {
        float opacity = model->GetOpacity();
        if (opacity < 1.0f) {
            opacity = milliseconds / (0.5f * (Host() ? Host()->FadeDurationSeconds() : 0.0f)) + opacity;   // the global 0x00c1f07c
            if (1.0f < opacity) opacity = 1.0f;
            model->SetOpacity(opacity, true);
        }
        if (1u < attach->value44 - 2u && model->GetFrameCount() - 1 <= model->GetFrame()) {
            PopState();
            return true;
        }
    }
    return attach->flag40;
}

// i386 0x000bfa8c: the per-command bookkeeping every vehicle's translation starts with. A command released within 250 ms of
// being held is "tapped". A command whose uses are unlimited or used up readies again after its reload time; one that
// still has uses is not ready while held, and holding it restarts the AEMS "fire" event 0x14.
bool cSC4Automaton::TranslatePlayerDriveCommands(tAutomataStatePlayerDrive* state, float milliseconds) {
    if (!state) return true;
    constexpr float kInactive = -1.0f;   // tAutomataStatePlayerDrive::kDriveCommand_INACTIVE
    for (int i = 0; i < 13; ++i) {
        const float held = state->previous[i] - state->history[i];
        state->tapped[i] = (held <= 0.0f || 250.0f <= held) ? 0 : 1;
    }
    for (int i = 0; i < 13; ++i) {
        const float current = state->history[i];
        state->previous[i] = current;
        if (static_cast<float>(state->limit[i]) == kInactive || state->used[i] < state->limit[i]) {
            if (state->ready[i] == 0) {
                if (state->timer[i] < state->reload[i]) {
                    state->timer[i] += milliseconds;
                } else {
                    state->ready[i] = 1;
                    state->timer[i] = 0.0f;
                }
            }
        } else {
            state->ready[i] = 0;
            if (current != kInactive && Host()) Host()->PostAudioEvent(0x14);
        }
    }
    return true;
}

bool cSC4Automaton::HandlePlayerDriveCommand(std::uint32_t command, bool on) {
    tAutomataState* found = FindState(kStatePlayerDrive);
    if (!found || command >= 13) return false;
    auto* drive = static_cast<tAutomataStatePlayerDrive*>(found);
    const float current = drive->history[command];
    if (!on) {
        if (current >= 0.0f) SendCallbackMessage(kAutomataEventPlayerDriveStop, command);
        drive->history[command] = -1.0f;
        return true;
    }
    if (current < 0.0f) {
        drive->history[command] = 0.0f;
        SendCallbackMessage(kAutomataEventPlayerDriveStart, command);
    }
    return true;
}

// ---- removal / route / collision -------------------------------------------------------------------------------------
void cSC4Automaton::Remove(bool immediate) {
    TraceFirstRemoval(this, __builtin_return_address(0));
    SetAutomataFlag(kAutomataFlagMarkedForRemove, true);
    SetAutomataFlag(kAutomataFlagRemoved, true);
    if (immediate) {
        SetOpacity(0.0f, 0.0f);
        if (IAutomatonEffects* effects = EnsureEffects()) effects->StopAll(false);
        return;
    }
    SendCallbackMessage(kAutomataEventRemoving, 0);
    SetOpacity(0.0f, Host() ? Host()->FadeDurationSeconds() : 0.0f);
    if (IAutomatonEffects* effects = EnsureEffects()) {
        effects->StopAll(true);
        effects->SetModel(nullptr);
    }
}

void cSC4Automaton::HandleReachedRouteDestination() {
    SetAutomataFlag(kAutomataFlagReachedDestination, true);
    SetAutomataFlag(0x20, true);   // the route-reached flag
    SendCallbackMessage(kAutomataEventRouteReached, 0);
    if (!CheckAutomataFlag(kAutomataFlagKeepAfterRoute)) Remove(false);
}

void cSC4Automaton::HandleDispatched(const cS3DVector3& position, cISC4Occupant* occupant) {
    (void)position;
    (void)occupant;
    SendCallbackMessage(kAutomataEventDispatched, 0);
}

bool cSC4Automaton::HandleRemoveController(cSC4AutomataController* controller) {
    if (!controller) return true;
    while (true) {
        tAutomataState* top = GetState();
        if (!top || top->controller != controller) break;
        PopState();
    }
    for (auto it = states_.begin(); it != states_.end();) {
        tAutomataState* state = *it;
        if (state && state->controller == controller) {
            controller->Release();
            delete state;
            it = states_.erase(it);
        } else {
            ++it;
        }
    }
    if (attractionController_ == controller) {
        attractionController_ = nullptr;
        controller->Release();
    }
    return true;
}

bool cSC4Automaton::ShouldCollide(cSC4Automaton* other) const {
    if (!other || other == this) return false;
    if (!other->CheckAutomataFlag(kAutomataFlagCollideCandidate)) return false;
    if (other->GetMarkedForRemove()) return false;
    if (!CheckAutomataFlag(kAutomataFlagForceCollision)) return true;
    if (!other->CheckAutomataFlag(kAutomataFlagForceCollision)) {
        return (other->GetFlags() & kOccupantFlagVisible) != 0;
    }
    return true;
}

void cSC4Automaton::GetCollidePosition(cS3DVector3& out) const {
    out = position_ - orientation_ * radius_;
}

bool cSC4Automaton::GetChaseVector(cS3DVector3& out) const {
    if (GetBehavior() != kStatePursuit) return false;
    const tAutomataState* state = states_.empty() ? nullptr : states_.back();
    if (!state) return false;
    auto* chase = static_cast<const tAutomataStateChase*>(state);
    if (!chase->target) return false;
    auto* automaton = dynamic_cast<cSC4Automaton*>(chase->target);
    if (!automaton) return false;
    cS3DVector3 target;
    automaton->GetPosition(&target.x);
    out = target - position_;
    return true;
}

bool cSC4Automaton::HandleCollision(cSC4Automaton* other, const cS3DVector3& point) {
    (void)other;
    (void)point;
    return true;
}

// i386 0x000c0970: an automaton with a model is handed over to its collide effect ("vehicle_collide_fx"; a train's
// "train_engine_collide_fx", or "train_car_collide_fx" for a car of group 0x4236): the effect starts at the automaton,
// facing along its heading, moving along it at 1500 x its speed, with the model (the effect's dynamic particle tosses
// it about). The automaton stops colliding and following paths, and its running registered effects move onto the
// collide effect. True when the effect was made.
bool cSC4Automaton::AddToCollisionSystem(tAutomataStateCollide* state) {
    if (!state) return false;   // port guard
    if (!models_.empty()) {
        const char* name = "vehicle_collide_fx";                     // kVehicleCollideFx
        if (IsOccupantGroup(0x4005)) name = IsOccupantGroup(0x4236) ? "train_car_collide_fx" : "train_engine_collide_fx";
        cS3DTransform source;
        source.translation[0] = position_.x;
        source.translation[1] = position_.y;
        source.translation[2] = position_.z;
        source.flags |= 1;
        ++source.changeCounter;
        nS3D::Matrix3 facing;
        nS3D::AlignDirToXWithYUp(orientation_, facing);
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) source.rotation[r][c] = facing.m[3 * r + c];
        source.flags |= 4;
        ++source.changeCounter;
        cS3DVector3 velocity = orientation_;
        const float speed = 1500.0f * actualSpeed_;                   // 0x00a7082c
        const float length = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y + velocity.z * velocity.z);
        if (length > 0.0f) velocity = cS3DVector3{velocity.x * (speed / length), velocity.y * (speed / length), velocity.z * (speed / length)};
        IAutomatonHost* host = Host();
        state->attachment = host ? host->StartCollideEffect(name, source, velocity, models_.front()) : nullptr;
        if (state->attachment) {
            SetAutomataFlag(kAutomataFlagNoCollision, true);
            SetAutomataFlag(kAutomataFlagIgnorePaths, true);
            SetAutomataFlag(kAutomataFlagPlayerDrive, true);
            SetAutomataFlag(kAutomataFlagMarkedForRemove, false);
            std::vector<AutomatonCurrentEffect> running;
            if (effects_ && effects_->GetCurrentEffects(running)) {
                effects_->Shutdown();
                for (AutomatonCurrentEffect& item : running) {
                    item.effect->Start(0);
                    host->AttachToCollideEffect(state->attachment, item.effect, item.transform);
                }
            }
            for (AutomatonCurrentEffect& item : running) item.effect->Release();
        }
    }
    return state->attachment != nullptr;
}

// ---- debug text ------------------------------------------------------------------------------------------------------
// PARTIAL: the original builds a long line listing every set automata flag and the extra state data.
const char* cSC4Automaton::GetDebugFlagsText() const { return ""; }
const char* cSC4Automaton::GetDebugExtraText() const { return ""; }

// ---- ghost model: while U-Drive-It drives, the automata sharing the driven vehicle's occupant-manager cell get a green,
// half-transparent copy of their first model, lifted toward the camera, so the player sees them through what hides them.
bool cSC4Automaton::sGhostModelsEnabled = true;

// i386 0x000c1fd8: the copy from the first model key (the animated instance), shaded (0.6, 1, 0.6) at half opacity with
// draw flag 0x20, at the first model's transform, in the renderer, with the model processor on it.
bool cSC4Automaton::InitGhostModel() {
    if (GetType() == 0x496e5783 && GetType() == 0x897f7ec2) return false;   // as the original compares (never both)
    if (modelKeys_.empty() || !Host()) return false;
    if (ghost_) {
        IAutomatonModel* old = ghost_;
        ghost_ = nullptr;
        old->Release();
    }
    ghost_ = Host()->CreateAnimatedModel(modelKeys_[0]);
    if (!ghost_) return false;
    const float shade[4] = {0.6f, 1.0f, 0.6f, 0.5f};
    ghost_->AddDrawFlagsAndShade(0x20, shade);
    if (!models_.empty()) {
        cS3DTransform transform;
        models_[0]->GetTransform(transform);
        ghost_->SetTransform(transform);
    }
    Host()->AddModelToRenderer(ghost_);
    ghost_->InitModelProcessor();
    return true;
}

// i386 0x000bbf18: out of the renderer (when it is there) and released.
bool cSC4Automaton::ShutdownGhostModel() {
    if (!ghost_) return false;
    if (Host()) Host()->RemoveModelFromRenderer(ghost_);   // the renderer's IsModelInserted test is RemoveModel's own
    IAutomatonModel* old = ghost_;
    ghost_ = nullptr;
    old->Release();
    return true;
}

// i386 0x000c1ce8: with ghost models on and the vehicle manager driving, a ghost is made for an automaton in the driven
// vehicle's cell and then follows the first model, moved toward the camera by 1.5 x the model's height, lit each update.
// Otherwise any ghost goes.
bool cSC4Automaton::UpdateGhostModel() {
    if (GetType() == 0x496e5783 && GetType() == 0x897f7ec2) return false;   // as the original compares (never both)
    IAutomatonHost* host = Host();
    if (!sGhostModelsEnabled || !host || !host->IsDrivingMode()) {
        if (sGhostModelsEnabled && !ghost_) return false;
        ShutdownGhostModel();
        return true;
    }
    if (!ghost_ && !models_.empty()) {
        std::int32_t driveX = 0, driveZ = 0, cellX = 0, cellZ = 0;
        if (host->PlayerDriveCell(driveX, driveZ)) {
            host->OccupantManagerCell(position_.x, position_.z, cellX, cellZ);
            if (driveX == cellX && driveZ == cellZ) {
                InitGhostModel();
                return true;
            }
        }
    }
    if (!ghost_ || models_.empty()) return false;
    cS3DTransform transform;
    models_[0]->GetTransform(transform);
    float minXyz[3] = {}, maxXyz[3] = {};
    models_[0]->GetBounds(minXyz, maxXyz);
    const float lift = (maxXyz[1] - minXyz[1]) * 1.5f;   // 0x00a707b0
    cS3DVector3 view{0.0f, 0.0f, 0.0f};
    host->ViewDirection(view);
    transform.translation[2] -= lift * view.z;
    transform.translation[1] -= lift * view.y;
    transform.translation[0] -= lift * view.x;
    transform.flags |= 1;
    ++transform.changeCounter;
    ghost_->SetTransform(transform);
    host->MoveModelInRenderer(ghost_);
    ghost_->LightModel();
    return true;
}

}  // namespace sc4
