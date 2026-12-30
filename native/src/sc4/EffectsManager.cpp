// cSC4EffectsManager — clean C++20 port of the original class (see EffectsManager.h for the layout, the seam and the
// quirks). Every function below carries its original address; functions whose body could not be completed are marked
// PARTIAL / SKIPPED in the same comment and in notes/ledger_pending/cSC4EffectsManager.txt.
#include "sc4/EffectsManager.h"
#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>   // the SC4_FXDEBUG sender backtrace
#endif
#include "platform/CrashLog.h"
#include "platform/LiveCount.h"
#include "sc4/RenderProperties.h"
#include "sc4/OccupantManager.h"
#include "sc4/SCPropertyHelp.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "platform/Unwired.h"
#include "rz/PortMemoryStreams.h"
#include "rz/RZStringUtils.h"
#include "s3d/S3DMath.h"
#include "sc4/EffectsResource.h"
#include "sc4/Render3D.h"
#include "sc4/DrawContext.h"
#include "gz/CommandParameterSet.h"
#include "sc4/GameDataRegistry.h"

namespace sc4 {

namespace {
// The render properties DoRenderPropertiesChanged reads (sc4/RenderPropertyDefaults.inc).
constexpr std::uint32_t kRenderFloatTexBindMaxFree = 2, kRenderFloatParticleDensity = 3, kRenderFloatParticleScale = 5,
                        kRenderFloatParticleSizeThreshold = 11;
constexpr std::uint32_t kRenderIntTextureBits = 2, kRenderIntLodOffset = 3, kRenderIntMaxParticlesTarget = 5,
                        kRenderIntParticleLodOffset = 6, kRenderIntEffectPriorityLevel = 7;
constexpr std::uint32_t kRenderFloatParticleDamping = 4;
constexpr std::uint32_t kRenderBoolParticleEffects = 13;
constexpr std::uint32_t kRenderBoolWaterEffects = 3, kRenderBoolCloudsAndFog = 4, kRenderBoolRenderUI = 23, kRenderBoolUseVertexBuffers = 25;
}  // namespace

namespace {

IEffectsManagerHost* g_effectsManagerHost = nullptr;
cSC4EffectsManager* g_effectsManager = nullptr;

// The camera parameters' LOD distance curve sampled at `zoom` (the inlined body of EndCollection 0x1005e0dea and
// DoZoomChanged 0x1005ddf00): t = (count - 1) * zoom * 0.25, index = floor(t), linear interpolation by the fraction,
// count == 1 returns the single key. The original indexes the curve unchecked (an out-of-range zoom reads past the
// vector); the port clamps to the last key.
float SampleLodCurve(const std::vector<float>& keys, float zoom) {
    if (keys.empty()) return 0.0f;
    if (keys.size() == 1) return keys[0];
    const int last = static_cast<int>(keys.size()) - 1;
    const float t = static_cast<float>(last) * zoom * 0.25f;
    int index = static_cast<int>(std::floor(t));
    float fraction = t - static_cast<float>(index);
    if (index < 0) {
        index = 0;
        fraction = 0.0f;
    }
    if (index >= last) {
        index = last;
        fraction = 0.0f;
    }
    float value = keys[static_cast<std::size_t>(index)];
    if (fraction > 0.0f) value += fraction * (keys[static_cast<std::size_t>(index) + 1] - value);
    return value;
}

}  // namespace

IEffectsManagerHost* EffectsManagerHost() { return g_effectsManagerHost; }
void SetEffectsManagerHost(IEffectsManagerHost* host) { g_effectsManagerHost = host; }
cSC4EffectsManager* EffectsManager() { return g_effectsManager; }
void SetEffectsManager(cSC4EffectsManager* manager) { g_effectsManager = manager; }

// @ 0x1005dad3e. The original constructs cSC4EffectMaps at +0x18 and cSC4EffectsCollection at +0xd0, assigns the six
// vtables, and initialises the registry / pool / flash / tint / snowline fields; the port's member initialisers do the
// same (see the field map in the header).
cSC4EffectsManager::cSC4EffectsManager() : host_(EffectsManagerHost()) { OCB_LIVE_INC("cSC4EffectsManager"); }

void cSC4EffectsManager::ManagerLink::AddRef() { owner_->AddRef(); }
void cSC4EffectsManager::ManagerLink::Release() { owner_->Release(); }
void cSC4EffectsManager::ManagerLink::StartAncilliary(cSC4VisualEffect* effect) { owner_->StartAncilliary(effect); }
void cSC4EffectsManager::ManagerLink::StopAncilliary(cSC4VisualEffect* effect) { owner_->StopAncilliary(effect); }

// @ 0x1005db26c (D2; the complete-object alias is 0x1005db97a and the deleting variant 0x1005db9b2). The original only
// tears the sub-objects down: it releases the vertex-buffer extension, the renderer, the weather simulator, the effect
// resource and the parser and lets the containers release the effects. It does NOT release the effect maps at +0x1060
// nor the atmospheric / water effects at +0x1050 / +0x1058 (Shutdown does), and it does not stop the timer.
cSC4EffectsManager::~cSC4EffectsManager() {
    OCB_LIVE_DEC("cSC4EffectsManager");
    if (vertexBufferExtension_) {
        vertexBufferExtension_->Release();
        vertexBufferExtension_ = nullptr;
    }
    if (renderer_) {
        renderer_->Release();
        renderer_ = nullptr;
    }
    if (weatherSim_) {
        weatherSim_->Release();
        weatherSim_ = nullptr;
    }
    if (effectsResource_) {
        effectsResource_->Release();
        effectsResource_ = nullptr;
    }
    if (effectsParser_) {
        effectsParser_->Release();
        effectsParser_ = nullptr;
    }
    if (g_effectsManager == this) g_effectsManager = nullptr;
}

// @ 0x1005dd616. Interface ids: 1 / 0xc97cf5cd -> the manager, 0x452294aa -> the +0x10 interface (same object here),
// 0xc97cf5ce -> the collection at +0xd0, 0xa5eaa1a -> the effect maps at +0x1060 (forwarded, which also AddRefs them).
bool cSC4EffectsManager::QueryInterface(std::uint32_t iid, void** out) {
    if (!out) return false;
    if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cISC4EffectsManager ||
        iid == kGZIID_cISC4EffectsManagerAlt) {
        *out = this;
        AddRef();
        return true;
    }
    if (iid == kGZIID_cISC4EffectsCollection) {
        *out = &collection_;
        AddRef();
        return true;
    }
    if (iid == kGZIID_cISC4EffectMaps) {
        if (!effectMaps_) return false;
        return effectMaps_->QueryInterface(iid, out);
    }
    return false;
}

// @ 0x1005dd6ce: only bumps the counter (the original does not return the value; GZCOM ignores it).
std::uint32_t cSC4EffectsManager::AddRef() { return ++refCount_; }

// @ 0x1005dd746 (Windows 0x008cd450): the original's Release never decrements and always answers 1, and nothing calls
// FinalRelease (its only reference is the vtable's slot 0x2c), so every effects manager (each city's, each region screen's) and
// the effects, terrain and model resources it holds stayed allocated: the city-switch memory growth. Phase 9.5: counted like
// the other components; the last release runs FinalRelease (Shutdown, then delete). Nothing the game shows changes.
std::uint32_t cSC4EffectsManager::Release() {
    if (refCount_ > 1) return --refCount_;
    refCount_ = 0;
    FinalRelease();
    return 0;
}

// @ 0x1005dd78e: vslot 0x20 (Shutdown) followed by vslot 0x60 (the deleting destructor).
void cSC4EffectsManager::FinalRelease() {
    Shutdown();
    delete this;
}

// @ 0x1005dba0e (PARTIAL: LoadAllEffects / ParseEffectsFiles and every service call are host seams; see the pending
// ledger). The order of the original is kept: guard, thread id, the two progress messages, the map extents, the
// renderer / weather / vertex-buffer references, the flash materials, the effect maps, the resource + parser, the
// effect files, the 11 message handlers, the cheats, the tick callback, the ATM registration and the game-data
// functions.
bool cSC4EffectsManager::Init() {
    if (initialised_ != 0) return true;
    initialised_ = 1;
    if (!host_) return true;

    threadId_ = host_->CurrentThreadId();
    host_->SendProgressMessage(1, "");
    host_->SendProgressMessage(2, "");
    tickCount_ = 0;
    elapsedSeconds_ = 0.0f;

    const float halfCell = host_->TerrainCellSize() * 0.5f;
    halfExtentX_ = static_cast<float>(host_->TerrainCellsX()) * halfCell;
    halfExtentZ_ = static_cast<float>(host_->TerrainCellsZ()) * halfCell;

    if (cIGZUnknown* renderer = host_->Renderer()) {
        if (renderer_ != renderer) {
            if (renderer_) renderer_->Release();
            renderer_ = renderer;
            host_->AttachRenderable(this);                       // renderer vslot 0x100(this, 5, 0x76c)
        } else {
            renderer->Release();
        }
    }
    weatherSim_ = host_->WeatherSim();
    vertexBufferExtension_ = host_->VertexBufferExtension();     // QI 0x9cd86f9, one reference
    CreateFlashMaterials();

    effectMaps_ = host_->CreateEffectMaps();
    if (effectMaps_) effectMaps_->Init();
    effectsResource_ = host_->CreateEffectsResource();           // already Init'ed by the host
    effectsParser_ = host_->CreateEffectsParser();
    host_->SendProgressMessage(2, "");
    host_->LoadEffectsFiles();
    LoadAllEffects();
    for (std::uint32_t id : kEffectsMessageIds) host_->RegisterMessageHandler(id);
    host_->AddCheatHandler(this);                                // SL::spCCM vslot 0x38(this, 0)
    host_->RegisterCheatCode(kCheatEffectCode, "Effect");
    if (host_->CheatsEnabled()) {
        host_->RegisterCheatCode(kCheatSnowCode, "Snow");
        host_->RegisterCheatCode(kCheatHeapCheckCode, "HeapCheck");
    }
    tickTimer_.SetCallbackFunction(&EffectsTickCallback, this);
    tickTimer_.SetSide(cRZCallbackTimer::kCity);
    host_->AddTickNotification(this);                            // SL::ATM vslot 0x28(this, 0xc0)
    host_->RegisterGameDataFunctions(this);
    host_->SendProgressMessage(1, "");
    return true;
}

// @ 0x1005dcd62 (PARTIAL: the effect-resource / parser teardown is host work and the decal + three particle-family
// pools are not modelled because their classes are unrecovered; the visual-effect and particles pools, the collection
// tables, the registries and every service reference are torn down in the original's order).
bool cSC4EffectsManager::Shutdown() {
    if (initialised_ == 0) return true;
    initialised_ = 0;
    platform::Effects().running[0] = '\0';
    if (host_) host_->UnregisterGameDataFunctions(this);

    if (atmosphericEffect_) {
        atmosphericEffect_->Stop(1);
        atmosphericEffect_->Release();
        atmosphericEffect_ = nullptr;
    }
    if (waterEffect_) {
        waterEffect_->Stop(1);
        waterEffect_->Release();
        waterEffect_ = nullptr;
    }
    if (host_) host_->RemoveTickNotification(this);
    tickTimer_.Stop();
    if (host_) {
        host_->RemoveCheatHandler(this);
        host_->UnregisterCheatCode(kCheatEffectCode);
        if (host_->CheatsEnabled()) {
            host_->UnregisterCheatCode(kCheatSnowCode);
            host_->UnregisterCheatCode(kCheatHeapCheckCode);
        }
        for (std::uint32_t id : kEffectsMessageIds) host_->UnregisterMessageHandler(id);
        for (const cSC4MessageTriggerDescription& trigger : collection_.MessageTriggers())
            host_->UnregisterMessageHandler(trigger.message);
    }
    effectBindingsByKey_.clear();
    messageTriggers_.clear();
    if (effectMaps_) {
        effectMaps_->Shutdown();
        effectMaps_->Release();
        effectMaps_ = nullptr;
    }
    if (effectsParser_) {
        effectsParser_->Release();
        effectsParser_ = nullptr;
    }
    if (effectsResource_) {
        if (host_) host_->ShutdownEffectsResource(effectsResource_);
        effectsResource_->Release();
        effectsResource_ = nullptr;
    }
    for (cRZAutoRefCount<cSC4VisualEffect>& effect : visualEffects_)
        if (effect) effect->Shutdown();
    visualEffects_.clear();
    newVisualEffectSlots_.clear();
    activeVisualEffectSlots_.clear();
    freeVisualEffectSlots_.clear();
    for (cRZAutoRefCount<cSC4ParticlesEffect>& effect : particlesEffects_)
        if (effect) effect->Shutdown();
    particlesEffects_.clear();
    newParticlesEffectSlots_.clear();
    freeParticlesEffectSlots_.clear();
    for (cRZAutoRefCount<cSC4DecalEffect>& decal : decalEffects_)
        if (decal) decal->Shutdown();
    decalEffects_.clear();
    newDecalSlots_.clear();
    freeDecalSlots_.clear();
    // i386 0x00405980..0x00405a1f: the model-based and geometry-sourced pools are shut down and emptied as well.
    for (cRZAutoRefCount<cSC4ModelBasedParticlesEffect>& effect : modelEffects_)
        if (effect) effect->Shutdown();
    modelEffects_.clear();
    newModelEffectSlots_.clear();
    freeModelEffectSlots_.clear();
    for (cRZAutoRefCount<cSC4GeometrySourcedParticlesEffect>& effect : geometryEffects_)
        if (effect) effect->Shutdown();
    geometryEffects_.clear();
    newGeometrySlots_.clear();
    freeGeometrySlots_.clear();
    for (cRZAutoRefCount<cSC4DynamicParticleEffect>& effect : dynamicEffects_)   // i386 0x00405a24
        if (effect) effect->Shutdown();
    dynamicEffects_.clear();
    newDynamicSlots_.clear();
    freeDynamicSlots_.clear();
    // Quirk: the description tables are only partly cleared (the light table, the camera parameters, the effect
    // bindings and the message triggers survive, as they do in the original).
    collection_.ClearForEffectManagerShutdown();
    if (vertexBufferExtension_) {
        vertexBufferExtension_->Release();
        vertexBufferExtension_ = nullptr;
    }
    if (renderer_) {
        if (host_) host_->DetachRenderable(this);                // renderer vslot 0x108(this)
        renderer_->Release();
        renderer_ = nullptr;
    }
    if (weatherSim_) {
        weatherSim_->Release();
        weatherSim_ = nullptr;
    }
    effectsActive_ = false;
    return true;
}

// @ 0x1005e324a: parse the files the file parser at +0xeb0 was given. The original is a two-branch tail: when
// ParseFiles() answers true it clears the 3D view's error report (SetErrorReportString(nullptr)) and posts
// kEffectsParsedMessage through the message server; when it answers false it hands the parser's ErrorString() to the
// view instead. It does not null-check the parser (Init always creates it); the port returns early for a host that
// supplied none.
void cSC4EffectsManager::ParseEffectsFiles() {
    if (!host_ || !effectsResource_) return;
    if (host_->EffectsResourceParseFiles()) {
        host_->SetView3DErrorReportString(nullptr);
        host_->PostMessage(kEffectsParsedMessage);
        return;
    }
    host_->SetView3DErrorReportString(host_->EffectsResourceErrorString());
}

// @ 0x1005dcb24: the game-data registry's "create_effect" command. `handle` is the manager as registered with the
// registry: the entry id comes from GetEntryID(handle) and the manager back out of its GetEntryContext. The four
// parameters are the effect name (GetValString) and the source position's x, y and z (GetValFloat32 each); the effect is
// created by name, given an identity-with-translation source transform (change counter 1, flag 1 = translation) and
// started with transition 0. Parameter 1 of the out set receives the success flag (a Bool variant), and the one
// reference the creation returned is released. The command itself always succeeds (the original returns true even
// when no manager is reachable; it does not null-check in / out / registry, the port returns / answers false instead).
bool cSC4EffectsManager::sCreateEffect(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet* out,
                                       cISC4GameDataRegistry* registry) {
    cSC4EffectsManager* manager = nullptr;
    if (registry) {
        const EntryId entry = registry->GetEntryID(handle);
        manager = static_cast<cSC4EffectsManager*>(registry->GetEntryContext(entry));
    }
    cSC4VisualEffect* effect = nullptr;
    bool created = false;
    if (manager && in && out) {
        cRZString name;
        cS3DVector3 position;
        (*in)[0].GetValString(name);
        (*in)[1].GetValFloat32(position.x);
        (*in)[2].GetValFloat32(position.y);
        (*in)[3].GetValFloat32(position.z);
        if (manager->CreateVisualEffect(name.ToChar(), &effect)) {
            cS3DTransform source;
            source.changeCounter = 1;
            source.flags = 1;                       // kTransformTranslation (0x1002387cf / 0x1005dcc94 write 0x101)
            source.translation[0] = position.x;
            source.translation[1] = position.y;
            source.translation[2] = position.z;
            effect->SetSourceTransform(source);     // vslot 0x40
            effect->Start(0);                       // vslot 0x18
            created = true;
        }
    }
    if (out) {
        cRZVariant result;
        result.SetValBool(created);
        out->SetParameter(1, result);
    }
    if (effect) effect->Release();
    return true;
}

// @ 0x1005dc2a2: two packed render states — lit-ish (blend, source 4 / dest 1) and dark-ish (source 8 / dest 5).
void cSC4EffectsManager::CreateFlashMaterials() {
    flashStateLit_.PackRenderState(true, false, false, false, true, 0, false, -1, 4, 1, -1, -1.0f, -1, -1);
    flashStateDark_.PackRenderState(true, false, false, false, true, 0, false, -1, 8, 5, -1, -1.0f, -1, -1);
}

// The shared lowercase scratch at +0x2d8. The original calls __tolower with the sign-extended char; the port goes
// through unsigned char (identical for the ASCII effect names the resources use).
std::string cSC4EffectsManager::LowercaseName(const char* name) const {
    scratchName_.clear();
    if (name) {
        for (const char* p = name; *p; ++p)
            scratchName_.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    }
    return scratchName_;
}

// The description selection of CreateVisualEffect(name): the highest version that is > 0 and <= maxEffectVersion_;
// ties keep the first entry the hash range yields.
int cSC4EffectsManager::ResolveDescriptionByName(const std::string& lowercaseName) const {
    const auto& names = collection_.EffectNames();
    const auto range = names.equal_range(lowercaseName);
    const auto& effects = collection_.Effects();
    int best = -1;
    std::uint32_t bestVersion = 0;
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second < 0 || static_cast<std::size_t>(it->second) >= effects.size()) continue;
        const std::uint32_t version = effects[static_cast<std::size_t>(it->second)].version;
        if (bestVersion < version && version <= maxEffectVersion_) {
            best = it->second;
            bestVersion = version;
        }
    }
    return best;
}

// The description selection of CreateVisualEffect(group,type): the binding's effect index when its version is in
// (0, maxEffectVersion_], -1 otherwise (the original still creates a live effect with no description then).
int cSC4EffectsManager::ResolveDescriptionByKey(std::uint32_t group, std::uint32_t type) const {
    const cSC4EffectsCollection::cEffectKey key{group, type};
    const auto it = effectBindingsByKey_.find(key);
    if (it == effectBindingsByKey_.end()) return -1;
    if (it->second < 0 || static_cast<std::size_t>(it->second) >= collection_.Effects().size()) return -1;
    const std::uint32_t version = collection_.Effects()[static_cast<std::size_t>(it->second)].version;
    if (version == 0 || version > maxEffectVersion_) return -1;
    return it->second;
}

// @ 0x1005e06ce: unknown / empty names are false; the lookup lowercases into the shared scratch and counts the
// multimap entries.
bool cSC4EffectsManager::HasVisualEffect(const char* name) const {
    platform::AssertNotPreparing("cSC4EffectsManager::HasVisualEffect");
    if (!name || !*name) return false;
    const std::string lower = LowercaseName(name);
    return collection_.EffectNames().count(lower) != 0;
}

// @ 0x1005e075c (vslot 0x30). One reference is returned to the caller.
bool cSC4EffectsManager::CreateVisualEffect(const char* name, cSC4VisualEffect** out) {
    platform::AssertNotPreparing("cSC4EffectsManager::CreateVisualEffect");
    if (!name) return false;
    if (!out) return false;
    if (!*name) return false;
    const std::string lower = LowercaseName(name);
    const auto range = collection_.EffectNames().equal_range(lower);
    if (range.first == range.second) return false;   // the original repeats the lookup here and always fails
    const int index = ResolveDescriptionByName(lower);
    cSC4VisualEffect* effect = NewVisualEffect();
    effect->SetName(lower);
    effect->SetSlot(index);
    if (index >= 0) {
        effect->SetDescription(collection_.Effects()[static_cast<std::size_t>(index)]);
        ActivateNewVisualEffects();
    }
    *out = effect;
    effect->AddRef();
    return true;
}

// @ 0x1005e0c08 (vslot 0x38). A known binding always produces an effect, even when its description version is out of
// range (the slot then stays -1); an unknown binding fails.
bool cSC4EffectsManager::CreateVisualEffect(std::uint32_t group, std::uint32_t type, cSC4VisualEffect** out) {
    platform::AssertNotPreparing("cSC4EffectsManager::CreateVisualEffect");
    if (!out) return false;
    const cSC4EffectsCollection::cEffectKey key{group, type};
    if (effectBindingsByKey_.find(key) == effectBindingsByKey_.end()) return false;
    const int index = ResolveDescriptionByKey(group, type);
    cSC4VisualEffect* effect = NewVisualEffect();
    effect->SetGroup(group);
    effect->SetType(type);
    effect->SetSlot(index);
    if (index >= 0) {
        effect->SetDescription(collection_.Effects()[static_cast<std::size_t>(index)]);
        ActivateNewVisualEffects();
    }
    *out = effect;
    effect->AddRef();
    return true;
}

// @ 0x1005e099c: the pool grows with `new cSC4VisualEffect` (which is handed the manager as its IEffectsManagerLink)
// or reuses the index at the back of the free list. The returned object carries the pool's reference only.
cSC4VisualEffect* cSC4EffectsManager::NewVisualEffect() {
    if (freeVisualEffectSlots_.empty()) {
        auto* effect = new cSC4VisualEffect();
        effect->SetManager(&managerLink_);
        const int index = static_cast<int>(visualEffects_.size());
        newVisualEffectSlots_.push_back(index);
        visualEffects_.emplace_back(effect);
        return effect;
    }
    const int index = freeVisualEffectSlots_.back();
    freeVisualEffectSlots_.pop_back();
    newVisualEffectSlots_.push_back(index);
    return visualEffects_[static_cast<std::size_t>(index)].get();
}

// @ 0x1005e0b2e: append the new slots to the active list (at most ten rounds), then update the effects that were just
// appended. It does nothing while KillOrphanedEffects' guard is set.
void cSC4EffectsManager::ActivateNewVisualEffects() {
    if (killing_ || newVisualEffectSlots_.empty()) return;
    int guard = 10;
    while (!newVisualEffectSlots_.empty()) {
        if (guard == 0) return;
        const std::size_t first = activeVisualEffectSlots_.size();
        activeVisualEffectSlots_.insert(activeVisualEffectSlots_.end(), newVisualEffectSlots_.begin(),
                                        newVisualEffectSlots_.end());
        newVisualEffectSlots_.clear();
        if (first == activeVisualEffectSlots_.size()) return;
        --guard;
        for (std::size_t i = first; i < activeVisualEffectSlots_.size(); ++i)   // forced: a new effect builds all its components
            UpdateVisualEffect(visualEffects_[static_cast<std::size_t>(activeVisualEffectSlots_[i])].get(), true);
    }
}

// @ 0x1005de2b6: only while the manager is "active" (the 0xab96b05f message sets +0x2f1).
void cSC4EffectsManager::UpdateActiveVisualEffects() {
    if (!effectsActive_) return;
    for (std::size_t i = 0; i < activeVisualEffectSlots_.size(); ++i)   // by index: a component started here can make effects
        UpdateVisualEffect(visualEffects_[static_cast<std::size_t>(activeVisualEffectSlots_[i])].get(), false);
    ActivateNewVisualEffects();
}

namespace {
bool FxTrace() {   // SC4_FXDEBUG: the load-time trace of the atmospheric effect (port diagnostics)
    static const bool on = std::getenv("SC4_FXDEBUG") != nullptr;
    return on;
}
}  // namespace

// @ 0x1005e0102: count the running effects (not the kept ones — quirk), recycle the stopped effects nobody else holds,
// then retire the finished particle systems and activate the new effects.
void cSC4EffectsManager::DeactivateUnusedVisualEffects() {
    activeVisualEffectCount_ = 0;
    killing_ = true;
    bool changed = false;
    std::vector<int> kept;
    kept.reserve(activeVisualEffectSlots_.size());
    for (int index : activeVisualEffectSlots_) {
        auto* effect = visualEffects_[static_cast<std::size_t>(index)].get();
        const bool wasStarted = effect->IsStarted();
        if (!effect->CheckIfStopped()) {
            ++activeVisualEffectCount_;
            kept.push_back(index);
            continue;
        }
        if (effect == atmosphericEffect_ && wasStarted && FxTrace())
            std::fprintf(stderr, "fx: atm stopped frame %d lod %d active %d components %zu\n", fxFrame_, lodLevel_, effectsActive_ ? 1 : 0, effect->Components().size());
        if (effect->RefCount() != 1) {
            kept.push_back(index);
            continue;
        }
        effect->ClearForReuse();
        freeVisualEffectSlots_.push_back(index);
        changed = true;
    }
    activeVisualEffectSlots_.swap(kept);
    if (changed) {
        std::vector<int> stillRunning;
        stillRunning.reserve(newParticlesEffectSlots_.size());
        for (int index : newParticlesEffectSlots_) {
            auto* effect = particlesEffects_[static_cast<std::size_t>(index)].get();
            if (effect->RefCount() == 1 && !effect->IsStarted())
                freeParticlesEffectSlots_.push_back(index);
            else
                stillRunning.push_back(index);
        }
        newParticlesEffectSlots_.swap(stillRunning);
        stillRunning.clear();
        for (int index : newModelEffectSlots_) {
            auto* effect = modelEffects_[static_cast<std::size_t>(index)].get();
            if (effect->RefCount() == 1 && !effect->IsStarted())
                freeModelEffectSlots_.push_back(index);
            else
                stillRunning.push_back(index);
        }
        newModelEffectSlots_.swap(stillRunning);
        stillRunning.clear();
        for (int index : newGeometrySlots_) {   // i386 0x0040700c: the geometry-sourced pool, as the model one
            auto* effect = geometryEffects_[static_cast<std::size_t>(index)].get();
            if (effect->RefCount() == 1 && !effect->IsStarted())
                freeGeometrySlots_.push_back(index);
            else
                stillRunning.push_back(index);
        }
        newGeometrySlots_.swap(stillRunning);
        stillRunning.clear();
        for (int index : newDynamicSlots_) {   // i386 0x004073b0: the dynamic particle pool, as the others
            cSC4DynamicParticleEffect* effect = dynamicEffects_[static_cast<std::size_t>(index)].get();
            if (effect->RefCount() == 1 && !effect->IsStarted())
                freeDynamicSlots_.push_back(index);
            else
                stillRunning.push_back(index);
        }
        newDynamicSlots_.swap(stillRunning);
        stillRunning.clear();
        for (int index : newDecalSlots_) {   // i386 0x0040700c: a decal only the pool holds and not started is free again
            cSC4DecalEffect* decal = decalEffects_[static_cast<std::size_t>(index)].get();
            if (decal->RefCount() == 1 && !decal->IsStarted())
                freeDecalSlots_.push_back(index);
            else
                stillRunning.push_back(index);
        }
        newDecalSlots_.swap(stillRunning);
    }
    killing_ = false;
    ActivateNewVisualEffects();
}

// @ 0x1005e30f8: stop (transition 1) every active effect only the manager references. The killing guard is left set;
// DeactivateUnusedVisualEffects clears it on the next frame (quirk).
void cSC4EffectsManager::KillOrphanedEffects() {
    activeVisualEffectCount_ = 0;
    killing_ = true;
    for (int index : activeVisualEffectSlots_) {
        auto* effect = visualEffects_[static_cast<std::size_t>(index)].get();
        if (effect->RefCount() == 1) effect->Stop(1);
    }
}

// @ 0x1005de004: effects that follow the view rotation re-apply their own source transform (the original passes
// effect+0x88 to SetSourceTransform; no camera rotation is read here — it is already in the transform).
void cSC4EffectsManager::DoRotationChanged() {
    for (int index : activeVisualEffectSlots_) {
        auto* effect = visualEffects_[static_cast<std::size_t>(index)].get();
        if (!effect->CheckEffectFlag(0)) continue;
        cS3DTransform source;
        effect->GetSourceTransform(source);
        effect->SetSourceTransform(source);
    }
}

// @ 0x1005ddf00: record the zoom, derive the LOD level, sample the camera-parameter curve (the original samples it at
// the new zoom) and refresh the active effects.
void cSC4EffectsManager::DoZoomChanged(int zoom) {
    zoom_ = zoom;
    previousLodLevel_ = lodLevel_;
    const int level = (zoom + 1) - lodOffset_;
    lodLevel_ = level > 0 ? level : 1;
    lodScale_ = SampleLodCurve(lodKeys_, static_cast<float>(zoom));
    globalParams_.cameraDistance = lodScale_;
    worldUnitsPerViewportUnit_ = host_ ? host_->WorldUnitsPerViewportUnit() * host_->RenderHeightScale() : 0.0f;
    globalParams_.maxAlpha = worldUnitsPerViewportUnit_;   // the original reads +0xf24 as the particle max alpha
    if (FxTrace()) std::fprintf(stderr, "fx: zoom %d lod %d prev %d active %d frame %d\n", zoom, lodLevel_, previousLodLevel_, effectsActive_ ? 1 : 0, fxFrame_);
    UpdateActiveVisualEffects();
}

// @ i386 0x0040658e. The components the description made earlier are kept while the current LOD level is inside
// their record's [min, max) range (their LOD scale is refreshed when the level moved) and stopped and dropped
// otherwise; components added from outside (record index -1) are always kept. Then every record whose range holds the
// current level but did not hold the previous one (all of them when forced) gets its component, in record order, with
// the "random group" rule: consecutive records sharing a non-zero group are one weighted pick (chances out of 65536).
void cSC4EffectsManager::UpdateVisualEffect(cSC4VisualEffect* effect, bool forceUpdate) {
    if (!effect) return;
    std::vector<cSC4VisualEffect::cComponentRec>& components = effect->MutableComponents();
    if (!components.empty() && effect->Slot() >= 0 && static_cast<std::size_t>(effect->Slot()) < collection_.Effects().size()) {
        const cSC4EffectDescription& description = collection_.Effects()[static_cast<std::size_t>(effect->Slot())];
        std::size_t kept = 0;
        for (std::size_t i = 0; i < components.size(); ++i) {
            cSC4VisualEffect::cComponentRec& rec = components[i];
            bool keep = rec.reserved40 == 0xffffffffull;
            if (!keep && rec.reserved40 < description.records.size()) {
                const cSC4EffectDescription::cDescriptionRec& record = description.records[static_cast<std::size_t>(rec.reserved40)];
                if (!forceUpdate_ && record.flagA <= lodLevel_ && lodLevel_ < record.flagB) {
                    if (lodLevel_ != previousLodLevel_) UpdateLODScale(record, &rec);
                    keep = true;
                }
            }
            if (!keep) {
                if (rec.component) {
                    rec.component->Stop(1);
                    rec.component->Release();
                    rec.component = nullptr;
                }
                continue;
            }
            if (kept != i) components[kept] = rec;
            ++kept;
        }
        components.resize(kept);
    }
    if (forceUpdate_) {
        int index = -1;
        if (!effect->Name().empty())
            index = ResolveDescriptionByName(effect->Name());
        else
            index = ResolveDescriptionByKey(effect->Group(), effect->Type());
        effect->SetSlot(index);
    }
    if (effect->Slot() < 0 || static_cast<std::size_t>(effect->Slot()) >= collection_.Effects().size()) return;
    const cSC4EffectDescription& description = collection_.Effects()[static_cast<std::size_t>(effect->Slot())];
    cSC4ModelBasedParticlesEffect* chained = nullptr;
    std::uint16_t group = 0;
    std::uint32_t pick = 0, total = 0;
    for (std::size_t r = 0; r < description.records.size(); ++r) {
        const cSC4EffectDescription::cDescriptionRec& record = description.records[r];
        const bool inNow = record.flagA <= lodLevel_ && lodLevel_ < record.flagB;
        const bool inBefore = record.flagA <= previousLodLevel_ && previousLodLevel_ < record.flagB;
        if (record.intValue < 0 || !((inNow && !inBefore) || forceUpdate || forceUpdate_)) continue;
        if (record.shortC == 0) {
            group = 0;
        } else {
            if (group != record.shortC) {
                pick = random_.RandomUint32Uniform(0x10000);
                total = 0;
            }
            group = record.shortC;
            total += record.shortD;
            if (total < pick) continue;
            pick = 0x10000;
        }
        if (!inNow) continue;
        components.emplace_back();
        cSC4VisualEffect::cComponentRec* rec = &components.back();
        rec->reserved40 = r;
        CreateComponentFromDescription(record, rec, &chained);
        rec = &components.back();
        if (!rec->component) {   // a kind the port does not create (dynamic particles) or a component that could not be made
            components.pop_back();
            continue;
        }
        UpdateLODScale(record, rec);
        rec->transform = record.transform;
        cS3DTransform local = rec->transform;     // the record's transform times the effect's combined source
        nS3D::MultiplyTransform(local, effect->CombinedSource());
        rec->component->SetTransforms(local, effect->WorldTransform());
        if (effect->IsStarted() && !effect->IsStopping()) rec->component->Start(forceUpdate ? 0 : 1);
    }
    effect->ApplyParams();
}

// @ 0x1005e21f8: interpolate the record's two LOD curves at the current level and hand the pair to the component as
// float parameter 0x102. The fraction uses integer division (quirk) and is not clamped.
void cSC4EffectsManager::UpdateLODScale(const cSC4EffectDescription::cDescriptionRec& record,
                                        cSC4VisualEffect::cComponentRec* component) {
    if (!component || !component->component) return;
    const int first = record.flagA;
    const int last = record.flagB;
    float low = record.floats[0];
    float high = record.floats[2];
    if (first < last - 1) {
        const float fraction = static_cast<float>((lodLevel_ - first) / (last - first - 1));
        low = (record.floats[1] - record.floats[0]) * fraction + record.floats[0];
        high = (record.floats[3] - record.floats[2]) * fraction + record.floats[2];
    }
    const float values[2] = {low, high};
    component->component->SetFloatParams(0x102, values, 2);
}

// @ 0x1005e0d32: unregister the message triggers of the previous collection, clear both registries and start a new
// collection.
void cSC4EffectsManager::BeginCollection() {
    if (host_) {
        for (const cSC4MessageTriggerDescription& trigger : collection_.MessageTriggers())
            host_->UnregisterMessageHandler(trigger.message);
    }
    effectBindingsByKey_.clear();
    messageTriggers_.clear();
    collection_.BeginCollection();
}

// @ 0x1005e0dea: close the collection, cache the camera-parameter curve, build the (group,type) -> effect registry
// (first binding wins for a duplicate key) and register every message trigger. The LOD scale is sampled at the view
// zoom.
void cSC4EffectsManager::EndCollection() {
    collection_.EndCollection();
    const cSC4CameraParams& camera = collection_.CameraParams();
    lodKeys_ = camera.keys;
    for (int i = 0; i < 4; ++i) lodRange_[i] = globalParams_.cameraValues[i] = camera.values[i];
    lodScale_ = SampleLodCurve(lodKeys_, host_ ? static_cast<float>(host_->ViewZoom()) : 0.0f);
    globalParams_.cameraDistance = lodScale_;

    for (const auto& binding : collection_.EffectBindings()) {
        const auto range = collection_.EffectNames().equal_range(binding.first);
        for (auto it = range.first; it != range.second; ++it) {
            if (effectBindingsByKey_.find(binding.second) == effectBindingsByKey_.end())
                effectBindingsByKey_.emplace(binding.second, it->second);
        }
    }
    const auto& triggers = collection_.MessageTriggers();
    for (std::size_t i = 0; i < triggers.size(); ++i)
        messageTriggers_[triggers[static_cast<std::size_t>(i)].message] = static_cast<int>(i);
    if (host_) {
        for (const cSC4MessageTriggerDescription& trigger : triggers)
            host_->RegisterMessageHandler(trigger.message);
    }
}

// @ 0x1005e1318. The labels do not match the fields (quirk): the particle-system line prints the free lists in the
// "A" column and the new lists in the "F" column. The port only owns the cSC4ParticlesEffect family, so the other
// three families contribute zero.
void cSC4EffectsManager::GetStatsString(cRZString& out) {
    out.Sprintf("Active effects: N/%d A/%d F/%d T/%d, decals: N/%d A/%d F/%d, particle systems: "
                "N/%d A/%d F/%d, total particles: %d, density: %f\n",
                static_cast<int>(activeVisualEffectCount_),
                static_cast<int>(activeVisualEffectSlots_.size()),
                static_cast<int>(freeVisualEffectSlots_.size()),
                static_cast<int>(visualEffects_.size()),
                static_cast<int>(decalCount_), static_cast<int>(newDecalSlots_.size()), static_cast<int>(freeDecalSlots_.size()),
                static_cast<int>(particleSystemCount_),
                static_cast<int>(newParticlesEffectSlots_.size()),
                static_cast<int>(freeParticlesEffectSlots_.size()),
                static_cast<int>(particlesDrawn_),
                static_cast<double>(globalParams_.rateScale));
}

// (port) "region_airport x5, region_planes x5, ...": the crash report cannot walk the manager, so the text is kept ready.
void cSC4EffectsManager::NoteRunningEffects() const {
    std::map<std::string, int> names;
    for (int slot : activeVisualEffectSlots_) {
        const cSC4VisualEffect* effect = visualEffects_[static_cast<std::size_t>(slot)].get();
        if (!effect) continue;
        char key[24];
        std::snprintf(key, sizeof key, "%08x/%08x", effect->Group(), effect->Type());
        ++names[effect->Name().empty() ? std::string(key) : effect->Name()];
    }
    std::string text;
    for (const auto& [name, count] : names) {
        if (!text.empty()) text += ", ";
        text += name;
        if (count > 1) text += " x" + std::to_string(count);
    }
    std::snprintf(platform::Effects().running, sizeof platform::Effects().running, "%s", text.c_str());
}

// @ i386 0x00407524 (PARTIAL: the effect-map overlay and the debug bounding boxes are not ported). The running particle
// systems of the three pools are gathered first: those whose bounds are in view (or whose description sets flag 4)
// with a depth key, the rest in a second list. The visible ones then advance and draw in ascending key order, the others
// only advance, walked from the back. Gathering first matters: an Update may start new effects, which grows the pools'
// slot lists, and a system started during this frame first advances on the next one. Then the decals, the screen
// flash / lighting tint, the recycling of finished effects, and the tick time restarts.
bool cSC4EffectsManager::Update(SC4DrawContext* context) {
    platform::AssertNotPreparing("cSC4EffectsManager::Update");
    // Windows 0x00593120: nothing advances or draws while the draw context's render property kRenderSnapshot (28) is set,
    // which the region view thumbnail sets for its frames (Windows 0x005ddec0): the saved thumbnail has no smoke, clouds,
    // decals or flashes, and the elapsed time carries over to the next frame.
    constexpr std::uint32_t kRenderSnapshot = 28;
    if (context && context->RenderBool(kRenderSnapshot)) return true;
    ++fxFrame_;
    static unsigned frame = 0;
    if (frame++ % 30 == 0) NoteRunningEffects();
    const auto note = [](const cSC4ParticlesEffect* effect) {
        const cSC4ParticlesDescription* description = effect->Description();
        platform::Effects().updating.store(description ? description->name.c_str() : "", std::memory_order_release);
    };
    const float elapsed = elapsedSeconds_;
    IParticlesDrawContext* draw = host_ ? host_->ParticlesDrawContext(context) : nullptr;
    // The depth key: the view rotation picks the world axis along which the camera looks and its sign
    // (rotation 0: +z, 1: -x, 2: -z, 3: +x; kfMaxStoplightDistance = 1, kDriveCommand_INACTIVE = -1 in the original).
    float sign = 1.0f;
    int axis = 0;
    switch (draw ? draw->Rotation() : 0) {
    case 0: sign = 1.0f; axis = 2; break;
    case 1: sign = -1.0f; axis = 0; break;
    case 2: sign = -1.0f; axis = 2; break;
    case 3: sign = 1.0f; axis = 0; break;
    default: break;
    }
    std::vector<std::pair<float, cSC4ParticlesEffect*>> drawn;   // +0xd98
    std::vector<cSC4ParticlesEffect*> hidden;                     // +0xda4
    auto gather = [&](cSC4ParticlesEffect* effect) {
        if (!effect || !effect->IsStarted()) return;
        const cSC4ParticlesDescription* description = effect->Description();
        const bool always = description && (description->flags & 0x10u) != 0;
        if (!draw || (!always && !host_->IsBoundingBoxInView(effect->BoundingBox()))) {
            hidden.push_back(effect);
            return;
        }
        const cS3DVector3& at = effect->Position();
        const float along = axis == 0 ? at.x : at.z;
        const float key = sign * along + (description ? description->value130 : 0.0f);
        drawn.emplace_back(key, effect);
    };
    for (int index : newParticlesEffectSlots_) gather(particlesEffects_[static_cast<std::size_t>(index)].get());
    for (int index : newModelEffectSlots_) gather(modelEffects_[static_cast<std::size_t>(index)].get());
    for (int index : newGeometrySlots_) gather(geometryEffects_[static_cast<std::size_t>(index)].get());
    // Windows 0x00593665: the particle density follows the particles the last frame drew. Over kMaxParticlesTarget it
    // shrinks by ((1 - damping) * target / drawn + damping); at or under the target it grows by
    // (drawn * damping + (1 - damping) * target) / drawn, up to kParticleDensity. Then the count restarts.
    cSC4RenderProperties* properties = context ? context->RenderProperties() : nullptr;
    if (properties && properties->NumIntProperties() > static_cast<std::int32_t>(kRenderIntMaxParticlesTarget) &&
        properties->NumFloatProperties() > static_cast<std::int32_t>(kRenderFloatParticleDamping)) {
        const float target = static_cast<float>(properties->IntValue(kRenderIntMaxParticlesTarget));
        const float maxDensity = properties->FloatValue(kRenderFloatParticleDensity);
        const float damping = properties->FloatValue(kRenderFloatParticleDamping);
        const float count = static_cast<float>(particlesDrawn_);
        float& density = globalParams_.rateScale;
        if (count > target) {
            density = ((1.0f - damping) * target / count + damping) * density;
        } else if (density < maxDensity) {
            const float grown = ((1.0f - damping) * target + count * damping) * density;
            density = grown >= count * maxDensity ? maxDensity : grown / count;
        }
    }
    particlesDrawn_ = 0;
    std::sort(drawn.begin(), drawn.end(),
              [](const std::pair<float, cSC4ParticlesEffect*>& a, const std::pair<float, cSC4ParticlesEffect*>& b) {
                  return a.first < b.first;   // tDrawPairSort
              });
    // Windows 0x005937ca: the effects only advance (and draw) while kRenderParticleEffects is set; the view clears it
    // for the length of a scroll, which freezes them. Without a context's properties (tests) they always advance.
    const bool advance = !properties || (properties->NumBoolProperties() > kRenderBoolParticleEffects &&
                                         properties->BoolValue(kRenderBoolParticleEffects));
    static int traced = 0;
    static const bool traceAll = std::getenv("SC4_PDRAWDEBUG") != nullptr;
    auto trace = [&](cSC4ParticlesEffect* effect, int before) {   // runs for every effect each time they advance: no getenv here
        if (FxTrace() && (traceAll || dynamic_cast<cSC4ModelBasedParticlesEffect*>(effect)) && traced++ < 60)
            std::fprintf(stderr, "fx: update %p dt %.3f live %d -> %d started %d delayed %d box %.0f,%.0f,%.0f\n", static_cast<void*>(effect), elapsed, before,
                         effect->LiveParticleCount(), effect->IsStarted() ? 1 : 0, effect->IsInDelayedStop() ? 1 : 0,
                         effect->BoundingBox().min[0], effect->BoundingBox().min[1], effect->BoundingBox().min[2]);
    };
    if (advance) {
        for (const auto& pair : drawn) {
            const int before = pair.second->LiveParticleCount();
            note(pair.second);
            pair.second->Update(elapsed, draw);
            trace(pair.second, before);
            particlesDrawn_ += static_cast<std::uint32_t>(pair.second->LiveParticleCount());
        }
        for (auto it = hidden.rbegin(); it != hidden.rend(); ++it) {
            const int before = (*it)->LiveParticleCount();
            note(*it);
            (*it)->Update(elapsed, nullptr);
            trace(*it, before);
        }
    }
    platform::Effects().updating.store(nullptr, std::memory_order_release);
    decalCount_ = 0;
    for (int index : newDecalSlots_) {   // i386 0x00407524: every started decal advances (vslot 0x24 Update)
        cSC4DecalEffect* decal = decalEffects_[static_cast<std::size_t>(index)].get();
        if (!decal->IsStarted()) continue;
        decal->Update(elapsed);
        ++decalCount_;
    }
    particleSystemCount_ = static_cast<std::uint32_t>(drawn.size());
    if (context && ScreenFlashRuns(*context)) DrawScreenFlashes(context, elapsed);
    if (0.0f < tintInverseDuration_) UpdateLightingTint(elapsed);
    DeactivateUnusedVisualEffects();
    elapsedSeconds_ = 0.0f;
    tickCount_ = 0;
    return true;
}

// Windows 0x00593120: only with render property kUseScreenFlash (31; Graphics Rules: off at Visual Effects Low)
bool cSC4EffectsManager::ScreenFlashRuns(const SC4DrawContext& context) const {
    constexpr std::uint32_t kUseScreenFlash = 31;
    return 0.0f < flashInverseDuration_ && context.RenderBool(kUseScreenFlash);
}

// @ 0x1005e06be: the original's Pick is an empty "return false" (8 bytes).
bool cSC4EffectsManager::Pick(const cS3DVector3& origin, const cS3DVector3& direction, SC4DrawContext* context,
                              float* distance) {
    (void)origin;
    (void)direction;
    (void)context;
    (void)distance;
    return false;
}

// @ 0x1005e1464: for every event of the effect's description start the matching ancilliary (shake, screen flash or
// lighting tint) at the world position the original derives from the effect's and source transforms. Event type bits:
// 1 = shake, 2 = "the event carries a screen position", 4 = screen flash, 8 = lighting tint; the description index is
// the event's flags word (+0x24). The shake handle is remembered on the effect (+0x188) for StopAncilliary.
void cSC4EffectsManager::StartAncilliary(cSC4VisualEffect* effect) {
    platform::AssertNotPreparing("cSC4EffectsManager::StartAncilliary");
    if (!effect || !host_) return;
    cS3DTransform t;
    cS3DTransform s;
    effect->GetEffectTransform(t);
    effect->GetSourceTransform(s);
    // Windows 0x005908a0: the source position through rows 0 and 2 of the effect transform, scaled, plus the
    // translation's x and z (a point on the ground plane).
    const float x = (s.translation[0] * t.rotation[0][0] + s.translation[1] * t.rotation[0][1] +
                     s.translation[2] * t.rotation[0][2]) * t.scale + t.translation[0];
    const float y = t.scale * (s.translation[0] * t.rotation[2][0] + s.translation[1] * t.rotation[2][1] +
                               s.translation[2] * t.rotation[2][2]) + t.translation[2];
    effect->SetAncilliaryHandle(0);
    const int slot = effect->Slot();
    if (slot < 0 || static_cast<std::size_t>(slot) >= collection_.Effects().size()) return;
    const cSC4EffectDescription& description = collection_.Effects()[static_cast<std::size_t>(slot)];
    const auto& shakes = collection_.Shakes();
    const auto& lights = collection_.Lights();
    for (const cSC4EffectDescription::cEventRec& event : description.events) {
        const std::uint64_t type = event.type;
        const std::uint32_t index = event.flags;
        cS3DVector2 position{x, y};
        cS3DVector2* positionPtr = (type & 2) != 0 ? &position : nullptr;
        if ((type & 1) != 0) {
            if (index < shakes.size()) {
                if (host_) effect->SetAncilliaryHandle(host_->AddShake(shakes[index], positionPtr));
            }
            continue;
        }
        if ((type & 4) != 0) {
            if (index < lights.size()) StartScreenFlash(lights[index], positionPtr, event.delay);
        } else if ((type & 8) != 0) {
            if (index < lights.size()) StartLightingTint(lights[index]);
        }
    }
}

// @ 0x1005e162e: copy the light's colour / intensity curves, set the duration and its reciprocal and reset the
// elapsed time; optionally remember a point the flash is centred on.
void cSC4EffectsManager::StartScreenFlash(const cSC4LightDescription& light, cS3DVector2* screenPosition, float scale) {
    flashColours_ = light.colors;
    flashIntensities_ = light.intensities;
    flashDuration_ = light.range;
    flashInverseDuration_ = 1.0f / flashDuration_;
    flashTime_ = 0.0f;
    static const bool trace = std::getenv("SC4_FXDEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "flash start: %zu colours %zu intensities duration %.2f at-point %d\n", flashColours_.size(), flashIntensities_.size(), flashDuration_, screenPosition ? 1 : 0);
    if (!screenPosition) {
        flashAtPoint_ = false;
        return;
    }
    flashAtPoint_ = true;
    flashPoint_ = *screenPosition;
    flashPointScale_ = scale;
}

// @ 0x1005e16de: the same for the lighting tint.
void cSC4EffectsManager::StartLightingTint(const cSC4LightDescription& light) {
    tintColours_ = light.colors;
    tintIntensities_ = light.intensities;
    tintDuration_ = light.range;
    tintInverseDuration_ = 1.0f / tintDuration_;
    tintTime_ = 0.0f;
}

// @ 0x1005e174a: drop the shake, then start the description's label as a new effect at the same transforms
// (transition 0). The label is the description's +0x50 string, not an event.
void cSC4EffectsManager::StopAncilliary(cSC4VisualEffect* effect) {
    platform::AssertNotPreparing("cSC4EffectsManager::StopAncilliary");
    if (!effect) return;
    if (effect->AncilliaryHandle() != 0) {
        if (host_) host_->RemoveShake(effect->AncilliaryHandle());
        effect->SetAncilliaryHandle(0);
    }
    const int slot = effect->Slot();
    if (slot < 0 || static_cast<std::size_t>(slot) >= collection_.Effects().size()) return;
    const cSC4EffectDescription& description = collection_.Effects()[static_cast<std::size_t>(slot)];
    if (description.label.empty()) return;
    cSC4VisualEffect* ending = nullptr;
    if (!CreateVisualEffect(description.label.c_str(), &ending)) return;
    cS3DTransform source;
    cS3DTransform effectTransform;
    effect->GetSourceTransform(source);
    effect->GetEffectTransform(effectTransform);
    ending->SetSourceTransform(source);
    ending->SetEffectTransform(effectTransform);
    ending->Start(0);
    ending->Release();
}

// @ 0x1005dff0a: the curve sampling and timing; the LightingManager's SetLightingTint / ClearLightingTint go through the
// host (app/NativeEffects.cpp).
void cSC4EffectsManager::UpdateLightingTint(float elapsed) {
    const float t = elapsed * tintInverseDuration_ + tintTime_;
    tintTime_ = t;
    if (t > 1.0f) {
        tintInverseDuration_ = 0.0f;
        if (host_) host_->ClearLightingTint();
        return;
    }
    cS3DVector3 colour{0, 0, 0};
    const std::size_t count = tintColours_.size();
    if (count == 1) {
        colour = tintColours_[0];
    } else if (count > 1) {
        const float scaled = t * static_cast<float>(count - 1);
        int index = static_cast<int>(std::floor(scaled));
        if (index < 0) index = 0;
        if (static_cast<std::size_t>(index) >= count - 1) index = static_cast<int>(count) - 2;
        const float fraction = scaled - static_cast<float>(index);
        const cS3DVector3& a = tintColours_[static_cast<std::size_t>(index)];
        const cS3DVector3& b = tintColours_[static_cast<std::size_t>(index) + 1];
        colour.x = b.x * fraction + a.x * (1.0f - fraction);
        colour.y = b.y * fraction + a.y * (1.0f - fraction);
        colour.z = b.z * fraction + a.z * (1.0f - fraction);
    }
    float intensity = 0.0f;
    const std::size_t intensityCount = tintIntensities_.size();
    if (intensityCount == 1) {
        intensity = tintIntensities_[0];
    } else if (intensityCount > 1) {
        const float scaled = t * static_cast<float>(intensityCount - 1);
        int index = static_cast<int>(std::floor(scaled));
        if (index < 0) index = 0;
        if (static_cast<std::size_t>(index) >= intensityCount - 1) index = static_cast<int>(intensityCount) - 2;
        const float fraction = scaled - static_cast<float>(index);
        intensity = tintIntensities_[static_cast<std::size_t>(index)];
        if (fraction > 0.0f)
            intensity += fraction * (tintIntensities_[static_cast<std::size_t>(index) + 1] - intensity);
    }
    if (host_) host_->SetLightingTint(intensity, colour);
}

// @ 0x1005dfb64 (i386 0x00404924). The flash's colour and intensity curves at its time; a flash at a point fades with the
// squared distance from the view's terrain centre (out of reach = nothing drawn) and by 0.6 per zoom level below 4. The
// whole viewport is covered by one rectangle: a negative intensity darkens ((colour - white) x intensity, alpha -intensity,
// the dark state), a positive one adds the colour (alpha up to 1, the lit state).
void cSC4EffectsManager::DrawScreenFlashes(SC4DrawContext* context, float elapsed) {
    const float t = elapsed * flashInverseDuration_ + flashTime_;
    flashTime_ = t;
    if (t > 1.0f) {
        flashInverseDuration_ = 0.0f;
        return;
    }
    cS3DVector3 colour{0, 0, 0};
    const std::size_t count = flashColours_.size();
    if (count == 1) {
        colour = flashColours_[0];
    } else if (count > 1) {
        const float scaled = t * static_cast<float>(count - 1);
        int index = static_cast<int>(std::floor(scaled));
        if (index < 0) index = 0;
        if (static_cast<std::size_t>(index) >= count - 1) index = static_cast<int>(count) - 2;
        const float fraction = scaled - static_cast<float>(index);
        const cS3DVector3& a = flashColours_[static_cast<std::size_t>(index)];
        const cS3DVector3& b = flashColours_[static_cast<std::size_t>(index) + 1];
        colour.x = b.x * fraction + a.x * (1.0f - fraction);
        colour.y = b.y * fraction + a.y * (1.0f - fraction);
        colour.z = b.z * fraction + a.z * (1.0f - fraction);
    }
    float intensity = 0.0f;
    const std::size_t intensityCount = flashIntensities_.size();
    if (intensityCount == 1) {
        intensity = flashIntensities_[0];
    } else if (intensityCount > 1) {
        const float scaled = t * static_cast<float>(intensityCount - 1);
        int index = static_cast<int>(std::floor(scaled));
        if (index < 0) index = 0;
        if (static_cast<std::size_t>(index) >= intensityCount - 1) index = static_cast<int>(intensityCount) - 2;
        const float fraction = scaled - static_cast<float>(index);
        intensity = flashIntensities_[static_cast<std::size_t>(index)];
        if (fraction > 0.0f) intensity += fraction * (flashIntensities_[static_cast<std::size_t>(index) + 1] - intensity);
    }
    if (!context) return;
    IS4ViewUtilities* view = context->ViewUtilities();
    if (flashAtPoint_) {
        float centre[3] = {0.0f, 0.0f, 0.0f};
        if (view) view->GetViewportTerrainCenter(centre);
        const float radius = flashPointScale_ * (view ? view->WorldUnitsPerViewportUnit() : 0.0f);
        const float dx = flashPoint_.x - centre[0], dz = flashPoint_.y - centre[2];
        float falloff = 1.0f - (dx * dx + dz * dz) / (radius * radius);
        if (falloff < 0.0f) return;
        for (int level = 4; zoom_ < level; --level) falloff *= 0.6f;   // FLOAT_00a707a8
        intensity *= falloff;
    }
    std::array<float, 4> rgba;
    const cSC4PackedRenderState* state = nullptr;
    if (intensity < 0.0f) {
        rgba[0] = intensity * (colour.x - 1.0f);   // kColorWhite
        rgba[1] = (colour.y - 1.0f) * intensity;
        rgba[2] = (colour.z - 1.0f) * intensity;
        rgba[3] = -intensity;
        state = &flashStateDark_;
    } else {
        rgba[0] = colour.x;
        rgba[1] = colour.y;
        rgba[2] = colour.z;
        rgba[3] = 1.0f <= intensity ? 1.0f : intensity;
        state = &flashStateLit_;
    }
    // Port: with the renderer of the context that makes the calls: the simulation thread writes them down without one.
    context->CallLater([rgba, state = *state, lit = intensity >= 0.0f](SC4DrawContext& drawing) {
        cISC43DRender* renderer = drawing.Renderer();
        if (!renderer) return;
        std::uint32_t width = 0, height = 0;
        renderer->GetViewportSize(width, height);
        drawing.SetRenderState(state);
        renderer->DrawViewportRectangle(cRZRect{0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)}, rgba.data(), false, true);
        if (lit && rgba[3] > gFlashLitAlphaThisFrame) gFlashLitAlphaThisFrame = rgba[3];   // kit probe (SC4_FLASHPROBE)
    });
    static const bool trace = std::getenv("SC4_FXDEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "flash: t %.3f rgba %.3f %.3f %.3f %.3f %s\n", t, rgba[0], rgba[1], rgba[2], rgba[3], intensity < 0.0f ? "dark" : "lit");
}

float gFlashLitAlphaThisFrame = 0.0f;

// @ 0x1005e2a74: allocate or recycle a cSC4ParticlesEffect, Init it, hand it the manager's global parameters and the
// vertex-buffer extension (when render properties enable the fast path — the host decides by returning null or not).
cSC4ParticlesEffect* cSC4EffectsManager::NewParticlesEffect() {
    if (freeParticlesEffectSlots_.empty()) {
        auto* effect = new cSC4ParticlesEffect();
        effect->Init();
        effect->SetGlobalParams(&globalParams_);
        if (vertexBufferExtension_) effect->SetVertexBufferExtension(vertexBufferExtension_);
        const int index = static_cast<int>(particlesEffects_.size());
        newParticlesEffectSlots_.push_back(index);
        particlesEffects_.emplace_back(effect);
        return effect;
    }
    const int index = freeParticlesEffectSlots_.back();
    freeParticlesEffectSlots_.pop_back();
    newParticlesEffectSlots_.push_back(index);
    return particlesEffects_[static_cast<std::size_t>(index)].get();
}

namespace {
// A particle system as a component of a visual effect (the original's particle classes are cISC4ComponentEffects
// themselves; the port's particle classes keep the particle-only interface, so the component is this adapter). It holds
// one reference on the system; the manager's pool holds the other.
class ParticlesComponent final : public cISC4VisualEffectComponent {
public:
    explicit ParticlesComponent(cSC4ParticlesEffect* effect) : effect_(effect) { effect_->AddRef(); }
    ~ParticlesComponent() override { effect_->Release(); }
    void Start(int transition) override { effect_->Start(transition); }
    void Stop(int transition) override { effect_->Stop(transition); }
    bool IsStarted() const override { return effect_->IsStarted(); }
    void SetTransforms(const cS3DTransform& effect, const cS3DTransform& source) override { effect_->SetTransforms(effect, source); }
    void ApplyEffect(float elapsed) override { effect_->ApplyEffect(elapsed); }
    bool SetFloatParams(int type, const float* values, int count) override { return effect_->SetFloatParams(type, values, count); }
    bool SetVoidParams(int type, void** values, int count) override { return effect_->SetVoidParams(type, values, count); }
    const cSC4ParticlesEffect* ParticleSystem() const override { return effect_; }

private:
    cSC4ParticlesEffect* effect_;
};

// A visual effect as a component of another one (record kind 2). The original's cSC4VisualEffect is a
// cISC4ComponentEffect too (its second vtable, at +4, forwards these seven calls); the port's class has the one
// interface, so the component is this adapter. It holds one reference on the effect; the manager's pool holds the other.
class NestedEffectComponent final : public cISC4VisualEffectComponent {
public:
    explicit NestedEffectComponent(cSC4VisualEffect* effect) : effect_(effect) { effect_->AddRef(); }
    ~NestedEffectComponent() override { effect_->Release(); }
    void Start(int transition) override { effect_->Start(transition); }
    void Stop(int transition) override { effect_->Stop(transition); }
    bool IsStarted() const override { return effect_->IsStarted(); }
    void SetTransforms(const cS3DTransform& source, const cS3DTransform& effect) override { effect_->SetTransforms(source, effect); }
    void ApplyEffect(float elapsed) override { effect_->ApplyEffect(elapsed); }
    bool SetFloatParams(int type, const float* values, int count) override { return effect_->SetFloatParams(static_cast<std::uint32_t>(type), values, count); }
    bool SetVoidParams(int type, void** values, int count) override { return effect_->SetVoidParams(static_cast<std::uint32_t>(type), values, count); }

private:
    cSC4VisualEffect* effect_;
};

bool ModelBased(const cSC4ParticlesDescription& description) { return (description.flag10 & 1) != 0; }
}  // namespace

// @ i386 0x00406246. Kind 0 = particle systems (count of them, each delayed by the record's spacing; model-based ones
// can chain), 1 = a decal from the pool, 2 = another visual effect, by the record's name (a pooled effect like any
// other: the manager builds its components on the next activation round and ticks it itself, on top of the tick it gets
// as a component, as the original does), 3..15 = the component description tables (Instantiate), 16 = a dynamic
// particle from the pool. Bit 0 of the record's type marks the
// component "not needed to finish".
void cSC4EffectsManager::CreateComponentFromDescription(const cSC4EffectDescription::cDescriptionRec& record,
                                                        cSC4VisualEffect::cComponentRec* component,
                                                        cSC4ModelBasedParticlesEffect** chained) {
    const std::uint32_t kind = record.kind;
    if (kind == 0) {
        if (record.intValue < 0 || static_cast<std::size_t>(record.intValue) >= collection_.Particles().size()) return;
        auto* description = const_cast<cSC4ParticlesDescription*>(&collection_.Particles()[static_cast<std::size_t>(record.intValue)]);
        if (std::getenv("SC4_FXDEBUG"))
            std::fprintf(stderr, "fx: record %s kind 0 idx %d count %u flag10 %02x flags %08llx model %08x ids %zu geom %.2f terrain %p\n", record.name.c_str(), record.intValue,
                         record.shortA, description->flag10, static_cast<unsigned long long>(description->flags), description->textureId, description->modelIds.size(),
                         description->values278[0], static_cast<void*>(ParticlesTerrain()));
        for (int i = 0; i < static_cast<int>(record.shortA); ++i) {
            cSC4ParticlesEffect* effect = nullptr;
            cSC4ModelBasedParticlesEffect* modelBased = nullptr;
            bool geometrySourced = false;
            if (!ModelBased(*description)) {
                effect = NewParticlesEffect();
            } else if (description->values278[0] != 0.0f) {
                cSC4GeometrySourcedParticlesEffect* geometry = NewGeometrySourcedParticlesEffect();
                if (geometry) geometry->SetDescription(description);
                effect = geometry;
                geometrySourced = true;
            } else {
                effect = modelBased = NewModelBasedParticlesEffect();
            }
            if (!effect) return;
            // Every system gets the description (i386 vslot 0x30 on each path); the geometry system already took its own.
            if (modelBased) modelBased->SetDescription(description);
            else if (!geometrySourced) effect->SetDescription(description);
            if (i > 0) {
                const float delay = static_cast<float>(static_cast<std::uint32_t>(record.shortB) * static_cast<std::uint32_t>(i));
                effect->SetFloatParams(0x101, &delay, 1);
            }
            if (!modelBased || (record.type & 2) == 0) {
                *chained = nullptr;
            } else {
                if (*chained) {
                    (*chained)->SetChainSystem(modelBased);
                    modelBased->SuppressEmission();
                }
                *chained = modelBased;
            }
            auto* wrapped = new ParticlesComponent(effect);
            wrapped->AddRef();
            if (component->component) component->component->Release();
            component->component = wrapped;
        }
    } else if (kind == 1) {   // i386 0x00406246: a decal from the pool with the record's description
        if (record.intValue < 0 || static_cast<std::size_t>(record.intValue) >= collection_.Decals().size()) return;
        cSC4DecalEffect* decal = NewDecalEffect();
        decal->SetDescription(collection_.Decals()[static_cast<std::size_t>(record.intValue)]);
        decal->AddRef();
        if (component->component) component->component->Release();
        component->component = decal;
    } else if (kind == 2) {
        cSC4VisualEffect* nested = NewVisualEffect();
        const std::string lower = LowercaseName(record.name.c_str());
        nested->SetName(lower);
        const int index = ResolveDescriptionByName(lower);                   // FindEffectDesc 0x0078fcfe
        nested->SetSlot(index);
        if (index >= 0) nested->SetDescription(collection_.Effects()[static_cast<std::size_t>(index)]);
        auto* wrapped = new NestedEffectComponent(nested);
        wrapped->AddRef();
        if (component->component) component->component->Release();
        component->component = wrapped;
    } else if (kind >= 3 && kind - 3 < 13) {
        if (record.intValue < 0) return;
        const auto& table = collection_.ComponentDescs()[kind - 3].descriptions;
        if (static_cast<std::size_t>(record.intValue) >= table.size()) return;
        cISC4ComponentDescription* description = table[static_cast<std::size_t>(record.intValue)].get();
        cISC4VisualEffectComponent* made = description ? description->Instantiate() : nullptr;
        if (!made) return;
        made->AddRef();
        component->component = made;
        component->flags |= 2;
    } else if (kind == 16) {   // i386 0x004063d5: a dynamic particle from the pool with the record's description
        const auto& table = collection_.DynamicParticles();
        if (record.intValue < 0 || static_cast<std::size_t>(record.intValue) >= table.size()) return;   // port guard
        cSC4DynamicParticleEffect* effect = NewDynamicParticleEffect();
        effect->SetDescription(table[static_cast<std::size_t>(record.intValue)]);
        effect->AddRef();
        if (component->component) component->component->Release();
        component->component = effect;
    }
    if (record.type & 1) component->flags |= 4;
    else component->flags &= ~std::uint64_t{4};
}

// @ i386 0x00405cb4: a recycled dynamic particle effect from the free list, or a new one (Init, the global parameters).
cSC4DynamicParticleEffect* cSC4EffectsManager::NewDynamicParticleEffect() {
    if (!freeDynamicSlots_.empty()) {
        const int index = freeDynamicSlots_.back();
        freeDynamicSlots_.pop_back();
        newDynamicSlots_.push_back(index);
        return dynamicEffects_[static_cast<std::size_t>(index)].get();
    }
    auto* effect = new cSC4DynamicParticleEffect();
    effect->Init();
    effect->SetGlobalParams(&globalParams_);
    newDynamicSlots_.push_back(static_cast<int>(dynamicEffects_.size()));
    dynamicEffects_.emplace_back(effect);
    return effect;
}

// @ i386 0x00405dc6: a recycled geometry-sourced system from the free list, or a new one Init'ed with the global parameters.
cSC4GeometrySourcedParticlesEffect* cSC4EffectsManager::NewGeometrySourcedParticlesEffect() {
    if (!freeGeometrySlots_.empty()) {
        const int index = freeGeometrySlots_.back();
        freeGeometrySlots_.pop_back();
        newGeometrySlots_.push_back(index);
        return geometryEffects_[static_cast<std::size_t>(index)].get();
    }
    if (!ParticlesTerrain()) return nullptr;
    auto* effect = new cSC4GeometrySourcedParticlesEffect();
    effect->Init();
    effect->SetGlobalParams(&globalParams_);
    newGeometrySlots_.push_back(static_cast<int>(geometryEffects_.size()));
    geometryEffects_.emplace_back(effect);
    return effect;
}

// @ i386 0x00405bb0: a recycled decal from the free list, or a new one Init'ed and added to the pool.
cSC4DecalEffect* cSC4EffectsManager::NewDecalEffect() {
    if (!freeDecalSlots_.empty()) {
        const int index = freeDecalSlots_.back();
        freeDecalSlots_.pop_back();
        newDecalSlots_.push_back(index);
        return decalEffects_[static_cast<std::size_t>(index)].get();
    }
    auto* decal = new cSC4DecalEffect();
    decal->Init();
    newDecalSlots_.push_back(static_cast<int>(decalEffects_.size()));
    decalEffects_.emplace_back(decal);
    return decal;
}

// @ i386 0x00405ed8: a recycled system from the free list, or a new one Init'ed with the global parameters.
cSC4ModelBasedParticlesEffect* cSC4EffectsManager::NewModelBasedParticlesEffect() {
    if (!freeModelEffectSlots_.empty()) {
        const int index = freeModelEffectSlots_.back();
        freeModelEffectSlots_.pop_back();
        newModelEffectSlots_.push_back(index);
        return modelEffects_[static_cast<std::size_t>(index)].get();
    }
    if (!ParticlesTerrain()) return nullptr;   // Init sizes the system from the terrain
    auto* effect = new cSC4ModelBasedParticlesEffect();
    effect->Init();
    effect->SetGlobalParams(&globalParams_);
    newModelEffectSlots_.push_back(static_cast<int>(modelEffects_.size()));
    modelEffects_.emplace_back(effect);
    return effect;
}

// @ i386 0x00409e36 (the packed half; the plug-in "main.fx" text files need the SCRes parser host and are not loaded).
void cSC4EffectsManager::LoadAllEffects() {
    if (!host_) return;
    std::vector<std::vector<std::uint8_t>> libraries;
    host_->PackedEffectsResources(libraries);
    if (libraries.empty()) return;
    BeginCollection();
    for (const std::vector<std::uint8_t>& bytes : libraries) {
        PortMemoryIStream in(bytes.data(), bytes.size());
        cSC4EffectsResource library;
        if (library.Read(in)) library.AddToCollection(&collection_);
    }
    if (host_->PluginEffectTextPresent())   // only a main.fx that is there and skipped is a gap (no install ships one)
        SC4_UNWIRED("cSC4EffectsManager::LoadAllEffects: the plug-in text effect files (main.fx / Effects/config.fx) are not parsed");
    EndCollection();
    DoRenderPropertiesChanged();   // the original's branch for a plug-in folder without main.fx
}

// @ 0x1005e31cc: allocate the terrain snowline effect on first use, reset the current altitude (which forces the first
// update) and update; disabling removes the effect and clears the id.
void cSC4EffectsManager::SetSnowlineState(bool enabled) {
    if (!host_) return;
    if (enabled) {
        if (snowlineEffectId_ == -1) snowlineEffectId_ = host_->AddSnowlineEffect();
        snowlineCurrent_ = 0.0f;
        UpdateSnowline();
        return;
    }
    if (snowlineEffectId_ != -1) {
        host_->RemoveSnowlineEffect(snowlineEffectId_);
        snowlineEffectId_ = -1;
    }
}

// @ 0x1005de13c: interpolate between the two seasonal altitudes with cos(dayOfYear / 364 * 2pi), mirrored by half a
// year in the southern hemisphere (city hemisphere 2), and push it to the terrain view when it moved more than 8
// units. The original's call to the terrain view has more arguments than Ghidra recovered; the port passes the handle,
// the altitude and the bias.
void cSC4EffectsManager::UpdateSnowline() {
    if (snowlineEffectId_ == -1 || !host_) return;
    const int dayOfYear = host_->SimulatorDayOfYear();
    float t = static_cast<float>(dayOfYear - 1) / 364.0f;
    if (host_->CityHemisphere() == 2) {
        t += 0.5f;
        if (t > 1.0f) t -= 1.0f;
    }
    const float wave = std::cos(t * 6.2831855f);
    const float target = (snowlineLow_ - snowlineHigh_) * (wave + 1.0f) * 0.5f + snowlineHigh_;
    if (std::fabs(target - snowlineCurrent_) > 8.0f) {
        snowlineCurrent_ = target;
        host_->SetSnowlineAltitude(snowlineEffectId_, snowlineCurrent_, snowlineBias_);
    }
}

// @ 0x1005de054: when the effect resource changed, re-open the collection (the parse goes through the host), force a
// description update on every active effect, then take the weather wind into the global parameters and, on December
// 25th by the computer's calendar (0x1005de120: cmp eax, 0x19), turn the snowline on. Nothing turns it off when the day has
// passed (SetSnowlineState's other caller is the snow cheat).
void cSC4EffectsManager::DoEffectsTick() {
    platform::AssertNotPreparing("cSC4EffectsManager::DoEffectsTick");
    static int traced = 0;
    if (traced < 3 && std::getenv("SC4_FXDEBUG")) std::fprintf(stderr, "effects: tick %d\n", ++traced);
    if (effectsResource_ && host_ && host_->EffectsResourceChanged()) {
        BeginCollection();
        host_->LoadEffectsFiles();
        EndCollection();
        forceUpdate_ = true;
        UpdateActiveVisualEffects();
        forceUpdate_ = false;
        host_->EffectsResourceReloaded();
    }
    if (weatherSim_ && host_) {
        float windX = 0.0f;
        float windZ = 0.0f;
        host_->WeatherWind(windX, windZ);
        globalParams_.velocity.x = windX;
        globalParams_.velocity.y = 0.0f;
        globalParams_.velocity.z = windZ;
        cRZDate today;
        if (today.Month() == 12 && today.DayOfMonth() == 25) SetSnowlineState(true);   // 0x00593db4 / 0x00593dc2: 0xc and 0x19
    }
}

// @ 0x1005ddd1c (i386 0x0040448c): the scaled tick accumulates, the pointer's ray reaches the flag-5 effects, every started
// effect applies the tick.
void cSC4EffectsManager::DoAnimationTick(std::uint32_t elapsedMs) {
    platform::AssertNotPreparing("cSC4EffectsManager::DoAnimationTick");
    std::uint32_t scaled = elapsedMs;
    if (host_) scaled = static_cast<std::uint32_t>(std::max(0.0f, static_cast<float>(elapsedMs) * host_->SimulatorSpeed()));
    tickCount_ += scaled;
    elapsedSeconds_ = static_cast<float>(static_cast<double>(tickCount_) * 1e-06);
    // By index, the size read again each time, as the original: an effect's tick can start other effects (a scrubber's
    // demolition makes the rubble effects), which grows this list under the loop; the new ones are ticked in this pass too.
    const float step = static_cast<float>(static_cast<double>(scaled) * 1e-06);
    // i386 0x0040448c: the ray under the pointer (window manager GetMousePosition, ViewportPositionToRay) goes to every started effect
    // with description flag 5 as vector parameter 9 (origin, direction) before it applies the tick.
    float ray[6] = {0, 0, 0, 0, 0, 0};
    int cursorX = 0, cursorY = 0;
    if (host_ && host_->CursorPosition(cursorX, cursorY)) host_->ViewportPositionToRay(cursorX, cursorY, ray, ray + 3);
    for (std::size_t i = 0; i < activeVisualEffectSlots_.size(); ++i) {
        cSC4VisualEffect* effect = visualEffects_[static_cast<std::size_t>(activeVisualEffectSlots_[i])].get();
        if (!effect->IsStarted()) continue;
        if (effect->IsDescriptionFlagSet(5)) effect->SetVectorParams(9, reinterpret_cast<const cS3DVector3*>(ray), 2);
        effect->ApplyEffect(step);
    }
}

// @ 0x1005dd7b8 (PARTIAL). The dispatch of the recovered message types is ported: the message-trigger effects, the
// zoom/rotation notifications, the snowline update, the effects tick, the "effects active" flag and the cursor-ray
// broadcast. The cheat console, the occupant insertion/removal, the animation tick and the render-properties refresh
// need the payload/transform reconstruction Ghidra dropped or the unrecovered neighbours; they are left out.
cS3DVector3 cSC4EffectsManager::SurfacePointTo3D(float x, float z) const {
    platform::AssertNotPreparing("cSC4EffectsManager::SurfacePointTo3D");
    cS3DVector3 point;
    point.x = x;
    point.y = host_ ? host_->TerrainAltitude(x, z) : 0.0f;
    point.z = z;
    return point;
}

// i386 0x0040a90a (the head of DoMessage, before the type dispatch): a message the effects data binds to an effect (a
// message trigger, e.g. 0x26d31ec4 -> "fireworks_establish" when a city is established) starts that effect, created by
// name, at the city's centre (+0xdd8, half the terrain map's extent, set in Init) on the ground and 4 m above it, with a
// transform that carries only the translation.
bool cSC4EffectsManager::StartMessageTriggerEffect(std::uint32_t type) {
    platform::AssertNotPreparing("cSC4EffectsManager::StartMessageTriggerEffect");
    if (messageTriggers_.empty()) return false;
    const auto found = messageTriggers_.find(type);
    if (found == messageTriggers_.end()) return false;
    const auto& triggers = collection_.MessageTriggers();
    if (found->second < 0 || static_cast<std::size_t>(found->second) >= triggers.size()) return false;
    cSC4VisualEffect* effect = nullptr;
    if (CreateVisualEffect(triggers[static_cast<std::size_t>(found->second)].name.c_str(), &effect) && effect) {
        cS3DVector3 at = SurfacePointTo3D(halfExtentX_, halfExtentZ_);
        at.y += 4.0f;
        cS3DTransform source;
        source.flags |= 1;
        source.changeCounter += 1;
        source.translation[0] = at.x;
        source.translation[1] = at.y;
        source.translation[2] = at.z;
        effect->SetSourceTransform(source);
        effect->Start(0);
        if (std::getenv("SC4_FXDEBUG"))
            std::fprintf(stderr, "effects: message %08x starts '%s' at %.1f %.1f %.1f\n", type,
                         triggers[static_cast<std::size_t>(found->second)].name.c_str(), at.x, at.y, at.z);
    }
    if (effect) effect->Release();
    return true;
}

bool cSC4EffectsManager::DoMessage(cIGZMessage2* message) {
    platform::AssertNotPreparing("cSC4EffectsManager::DoMessage");
    if (!message) return false;
    const std::uint32_t type = message->GetType();
    StartMessageTriggerEffect(type);
    if (type == 0xa6b79602 || type == 0xa6b79620) {
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        const auto* oldZoom = static_cast<const int*>(standard->GetVoid1());
        const auto* newZoom = static_cast<const int*>(standard->GetVoid2());
        if (oldZoom && newZoom && FxTrace()) {
            std::fprintf(stderr, "fx: view message %08x old %d/%d new %d/%d lod %d active %d frame %d\n", type, oldZoom[0], oldZoom[1], newZoom[0],
                         newZoom[1], lodLevel_, effectsActive_ ? 1 : 0, fxFrame_);
#if defined(__APPLE__) || defined(__linux__)
            void* frames[12];
            backtrace_symbols_fd(frames, backtrace(frames, 12), 2);   // the sender (port diagnostics)
#endif
        }
        if (oldZoom && newZoom) {
            if (type == 0xa6b79620 || oldZoom[0] != newZoom[0]) DoZoomChanged(newZoom[0]);
            if (oldZoom[1] != newZoom[1]) DoRotationChanged();
        }
        return true;
    }
    if (type == 0x2acd2cf3) {
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        const int x = static_cast<int>(standard->GetData1());
        const int y = static_cast<int>(standard->GetData2());
        float ray[6] = {0, 0, 0, 0, 0, 0};
        if (host_ && host_->ViewportPositionToRay(x, y, ray, ray + 3)) {
            for (int index : activeVisualEffectSlots_) {
                auto* effect = visualEffects_[static_cast<std::size_t>(index)].get();
                if (effect->IsStarted()) effect->SetVectorParams(0xe, reinterpret_cast<cS3DVector3*>(ray), 2);
            }
        }
        return true;
    }
    if (type == 0x86ad10ee) {   // the animation tick manager's tick: data 2 = the elapsed microseconds
        DoAnimationTick(static_cast<std::uint32_t>(static_cast<cIGZMessage2Standard*>(message)->GetData2()));
        return true;
    }
    switch (type) {
        case 0x66956814: UpdateSnowline(); break;
        case 0x697d01ed: DoEffectsTick(); break;
        case 0xab96b05f: {
            auto traceAtm = [&](const char* when) {
                if (FxTrace())
                    std::fprintf(stderr, "fx: effects active %s: active %d lod %d atm %p started %d components %zu frame %d\n", when, effectsActive_ ? 1 : 0, lodLevel_,
                                 static_cast<void*>(atmosphericEffect_), atmosphericEffect_ && atmosphericEffect_->IsStarted() ? 1 : 0,
                                 atmosphericEffect_ ? atmosphericEffect_->Components().size() : 0, fxFrame_);
            };
            traceAtm("before");
            effectsActive_ = true;
            UpdateActiveVisualEffects();
            traceAtm("after");
            break;
        }
        case 0x26d31ec2: suppressOccupantEffects_ = true; break;
        case 0xc9f775bb: DoRenderPropertiesChanged(); break;   // render properties changed
        case 0x26d31ec1:   // PostCityInit (i386 0x0040a90a): the 1000 ms effects tick starts, holding the manager while it runs,
            tickTimer_.StartPeriodic(1000, this);   // then every occupant goes through DoOccupantInserted (vslot 0xb0, no type)
            if (cISC4OccupantManager* occupants = host_ ? host_->OccupantManager() : nullptr)
                occupants->IterateOccupants(
                    [](cISC4Occupant* occupant, void* manager) {
                        static_cast<cSC4EffectsManager*>(manager)->DoOccupantInserted(occupant);
                        return true;
                    },
                    this, nullptr, nullptr, 0u);
            break;
        case 0x99ef1142: DoOccupantInserted(static_cast<cISC4Occupant*>(static_cast<cIGZMessage2Standard*>(message)->GetVoid1())); break;
        case 0x99ef1143: DoOccupantRemoved(static_cast<cISC4Occupant*>(static_cast<cIGZMessage2Standard*>(message)->GetVoid1())); break;
        default: break;
    }
    return true;
}

// @ 0x1005de8d4 (a debug cheat: "Snow [low] [high] [bias]"; with no arguments it toggles).
bool cSC4EffectsManager::DoSnowCheat(cRZCmdLine& commandLine) {
    const int argc = commandLine.argc();
    if (argc > 1) snowlineLow_ = static_cast<float>(RZAtofA(commandLine.argv(1)));
    if (argc > 2) snowlineHigh_ = static_cast<float>(RZAtofA(commandLine.argv(2)));
    if (argc > 3) snowlineBias_ = static_cast<float>(RZAtofA(commandLine.argv(3)));
    bool enable = true;
    if (argc < 2) enable = (snowlineEffectId_ == -1);
    SetSnowlineState(enable);
    return true;
}

// @ 0x1005de30a (i386 0x004099bc): the effect settings from the render properties: particle density and scale, the size
// threshold in world units, the particle LOD offset and the effect priority level; kRenderUI to the graphic system; the
// particle systems' vertex buffers (kUseVertexBuffers); the texture factory's free pool, LOD offset and bit depth. A new
// priority level re-runs the active effects with the update forced. With a simulator, the atmospheric and water effects
// follow kRenderCloudsAndFog / kRenderWaterEffects (made and started when turned on, stopped when off), then the
// renderer redraws fully.
void cSC4EffectsManager::DoRenderPropertiesChanged() {
    cSC4RenderProperties* properties = host_ ? host_->RenderProperties() : nullptr;
    if (!properties) return;   // port guard: the original always has SL::spRenderProperties
    int priorityLevel = static_cast<int>(maxEffectVersion_);
    globalParams_.rateScale = properties->FloatValue(kRenderFloatParticleDensity);
    globalParams_.sizeScale = properties->FloatValue(kRenderFloatParticleScale);
    worldUnitsPerViewportUnit_ = host_->WorldUnitsPerViewportUnit() * properties->FloatValue(kRenderFloatParticleSizeThreshold);
    globalParams_.maxAlpha = worldUnitsPerViewportUnit_;   // the original reads +0xf24 as the particle max alpha
    lodOffset_ = properties->IntValue(kRenderIntParticleLodOffset);
    maxEffectVersion_ = static_cast<std::uint32_t>(properties->IntValue(kRenderIntEffectPriorityLevel));
    host_->SetEnableRenderToScreen(properties->BoolValue(kRenderBoolRenderUI));
    IParticlesVertexBuffer* buffers = host_->VertexBufferExtension();
    IParticlesVertexBuffer* use = properties->BoolValue(kRenderBoolUseVertexBuffers) ? buffers : nullptr;
    for (cRZAutoRefCount<cSC4ParticlesEffect>& effect : particlesEffects_)
        if (effect) effect->SetVertexBufferExtension(use);
    // kTexBindMaxFree is in megabytes: x 1e6, clamped to [0, 2^32 - 1], as an unsigned int
    double freePool = static_cast<double>(properties->FloatValue(kRenderFloatTexBindMaxFree)) * 1000000.0;
    freePool = std::max(0.0, std::min(freePool, 4294967295.0));
    host_->SetTextureFactorySettings(static_cast<std::uint32_t>(freePool), static_cast<std::uint32_t>(properties->IntValue(kRenderIntLodOffset)),
                                     static_cast<std::uint32_t>(properties->IntValue(kRenderIntTextureBits)));
    const bool cloudsAndFog = properties->BoolValue(kRenderBoolCloudsAndFog);
    const bool waterEffects = properties->BoolValue(kRenderBoolWaterEffects);
    if (priorityLevel != static_cast<int>(maxEffectVersion_)) {
        priorityLevel = static_cast<int>(maxEffectVersion_);   // the original keeps the new level: the checks below never see it change
        forceUpdate_ = true;
        UpdateActiveVisualEffects();
        forceUpdate_ = false;
    }
    if (host_->SimulatorPresent()) {
        auto follow = [&](cSC4VisualEffect*& slot, bool on, const char* name) {
            if (slot && (!on || priorityLevel != static_cast<int>(maxEffectVersion_))) {
                slot->Stop(1);
                slot->Release();
                slot = nullptr;
            }
            if (on && !slot && CreateVisualEffect(name, &slot)) slot->Start(0);
        };
        follow(atmosphericEffect_, cloudsAndFog, "atmospheric_effects");
        follow(waterEffect_, waterEffects, "water_effects");
        if (FxTrace())
            std::fprintf(stderr, "fx: atm created %p lod %d components %zu frame %d\n", static_cast<void*>(atmosphericEffect_), lodLevel_,
                         atmosphericEffect_ ? atmosphericEffect_->Components().size() : 0, fxFrame_);
    }
    host_->ForceFullRedraw();
    if (buffers) buffers->Release();
}

namespace {
// IsStaticBuilding (i386 0x00404c26): an occupant whose exemplar has a size (0x27812820..0x27812824) and is not flagged
// 0x29244db, and that is a building (iid 0x87dda3a9) or carries 0x8a5e5db8 set.
bool IsStaticBuilding(cISC4Occupant* occupant) {
    cISCPropertyHolder* holder = occupant ? occupant->AsPropertyHolder() : nullptr;
    if (!holder || holder->HasProperty(0x029244db)) return false;
    if (!holder->HasProperty(0x27812821) && !holder->HasProperty(0x27812820) && !holder->HasProperty(0x27812822) &&
        !holder->HasProperty(0x27812823) && !holder->HasProperty(0x27812824))
        return false;
    void* building = nullptr;
    if (occupant->QueryInterface(0x87dda3a9, &building) && building) {
        static_cast<cIGZUnknown*>(building)->Release();
        return true;
    }
    bool flagged = false;
    return cSCPropertyHelp::GetPropertyValue(holder, 0x8a5e5db8, flagged) && flagged;
}
}  // namespace

// @ 0x1005de68c (i386 0x00404d22): a static building raises effect map 1 over its cells (one cell wider on the far
// sides) by its height, spread 2; the tallest roof is kept.
void cSC4EffectsManager::DoOccupantInserted(cISC4Occupant* occupant) {
    if (!effectMaps_ || suppressOccupantEffects_ || !IsStaticBuilding(occupant)) return;
    float boxMin[3] = {0, 0, 0}, boxMax[3] = {0, 0, 0};
    occupant->GetBoundingBox(boxMin, boxMax);
    const float height = boxMax[1] - boxMin[1];
    SC4CellRect cells;
    occupant->GetBoundingCityCells(cells);
    cells.x1 += 1;
    cells.z1 += 1;
    effectMaps_->SetValueAboveTerrain(1, cells, height, 2);
    if (tallestBuildingAltitude_ < boxMax[1]) tallestBuildingAltitude_ = boxMax[1];
}

// @ 0x1005de762 (i386 0x00404df0): a static building's cells, two wider on the near sides and three on the far, go back to
// the terrain in effect map 1; then every building in a rectangle two cells wider still is inserted again (the
// neighbours whose raised cells that reset took away).
void cSC4EffectsManager::DoOccupantRemoved(cISC4Occupant* occupant) {
    if (!effectMaps_ || suppressOccupantEffects_ || !IsStaticBuilding(occupant)) return;
    SC4CellRect cells;
    occupant->GetBoundingCityCells(cells);
    cells.x0 -= 2;
    cells.z0 -= 2;
    cells.x1 += 3;
    cells.z1 += 3;
    effectMaps_->ResetValueToTerrain(1, cells);
    cISC4OccupantManager* occupants = host_ ? host_->OccupantManager() : nullptr;
    if (!occupants) return;
    const int low[2] = {cells.x0 - 2, cells.z0 - 2}, high[2] = {cells.x1 + 2, cells.z1 + 2};
    OccupantList buildings;
    occupants->GetOccupantsByStandardCityCells(buildings, low, high, 0x278128a0u, 0xffffffffu);   // vslot 0xa0
    for (cISC4Occupant* building : buildings) {
        DoOccupantInserted(building);
        building->Release();
    }
}

// 0x1005dc8c9 (the cRZCallbackTimer callback): the original ignores its user pointer and posts kEffectsTickMessage
// through the message server so the manager's DoMessage runs on the message thread.
void cSC4EffectsManager::TickCallback(void* userData) { EffectsTickCallback(userData); }

}  // namespace sc4

// The free function the callback timer is armed with (0x1005dc8c9).
void EffectsTickCallback(void* userData) {
    (void)userData;
    if (sc4::IEffectsManagerHost* host = sc4::EffectsManagerHost()) host->PostMessage(sc4::kEffectsTickMessage);
}
