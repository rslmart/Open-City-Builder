// IAutomataControllerHost on the native application (was the generated neutral stub, whose 0 x 0 city left the controller
// grid without tracts: once the automata scripts ran and a saved controller found its template, the grid wrote outside its
// empty table). The answers come from the loaded city: its size, the terrain, the zone developer's lot map, the controller
// manager's queues and tract grid, the network cells and the city renderer's view utilities.
// Effect triggers are the city view's global effect triggers (vslot 0x170); the controllers' sounds go to the sound system
// (PostSound).
#include <cstdint>
#include "platform/Unwired.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/NativeAudio.h"
#include "app/NativeCity.h"
#include "app/NativeCityView.h"
#include "app/NativeZoneDeveloperHost.h"
#include "rz/cRZRandom.h"
#include "sc4/AutomataController.h"
#include "sc4/AutomataControllerGrid.h"
#include "sc4/AutomataControllerManager.h"
#include "sc4/AutomataScriptSystem.h"
#include "sc4/Automaton.h"
#include "sc4/Lot.h"
#include "sc4/Render3D.h"
#include "sc4/ViewUtilities.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {
bool NativeViewAvailable();                          // app/NativeAutomataManagerHost.cpp (the city renderer's view utilities)
bool NativePointInViewFrustum(const float* xyz);
namespace {
using namespace sc4;

template <class T> T* CityComponentAs(CityComponent component) {
    cSC4City* city = HostCity();
    return city ? dynamic_cast<T*>(city->GetComponent(component)) : nullptr;
}
template <class T> T* SerializableComponent(CityComponent c, std::uint32_t clsid) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
cSTETerrain* Terrain() {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();
    return terrain;
}
int Cells(bool z) {
    cSC4City* city = HostCity();
    return city ? (z ? city->CellCountZ() : city->CellCountX()) : 0;
}

struct NativeAutomataControllerHost final : IAutomataControllerHost {
    // SL::spCity vslot 0x180: the automata script system (the controller keeps a reference)
    cIGZUnknown* CityContext() override {
        return static_cast<IControllerScriptSystem*>(CityComponentAs<cSC4AutomataScriptSystem>(CityComponent::AutomataScriptSystem));
    }
    void BeginWalk() override { walk_ = Walk{true, Terrain(), Lots(), CityWidth(), CityDepth()}; }
    void EndWalk() override { walk_ = Walk{}; }
    // All that IsPointInViewFrustum reads, compared to the last bit: nothing tells of every camera change.
    std::uint64_t ViewRevision() override {
        const SC4ViewUtilities* view = CityRenderer() ? CityRenderer()->GetViewUtilities() : nullptr;
        ViewKey key;
        key.objects[0] = view;
        key.objects[1] = walk_.terrain;
        key.objects[2] = walk_.lots;
        key.size[0] = walk_.width;
        key.size[1] = walk_.depth;
        if (view) {
            const FrustumBounds& f = view->ViewFrustum();
            key.camera = view->Projection();
            const float limits[6] = {f.subLeft, f.subRight, f.subLow, f.subHigh, f.nearPlane, f.farPlane};
            std::copy(limits, limits + 6, key.limits);
        }
        static_assert(sizeof key == 88);   // no gaps
        if (std::memcmp(&key, &viewKey_, sizeof key) != 0) {
            viewKey_ = key;
            viewRevision_ = NextRevision();
        }
        return viewRevision_;
    }
    bool GetOccupantLot(cISC4Occupant* occupant, SC4CellRect& rect, std::uint32_t& facing) override {
        cSC4ZoneDeveloper* lots = walk_.on ? walk_.lots : Lots();
        cSC4Lot* lot = lots && occupant ? lots->GetOccupantLot(occupant) : nullptr;
        if (!lot) return false;
        std::int32_t bounds[4] = {};
        lot->GetBoundingRect(bounds);
        rect.x0 = bounds[0];
        rect.z0 = bounds[1];
        rect.x1 = bounds[2];
        rect.z1 = bounds[3];
        facing = lot->GetFacing();
        return true;
    }
    bool PointInCity(float x, float z) override { return x >= 0.0f && z >= 0.0f && x < CityWidth() && z < CityDepth(); }
    float TerrainHeight(float x, float z) override {
        cSTETerrain* t = walk_.on ? walk_.terrain : Terrain();
        return t ? t->GetAltitude(x, z) : 0.0f;
    }
    float CityTerrainHeight(float x, float z) override { return TerrainHeight(x, z); }
    float GroundHeight(float x, float z) override { return TerrainHeight(x, z); }   // the network manager's height: the terrain's here
    float CityWidth() override { return walk_.on ? walk_.width : float(Cells(false)) * 16.0f; }
    float CityDepth() override { return walk_.on ? walk_.depth : float(Cells(true)) * 16.0f; }
    IControllerQueue* GetQueue(cISC4Occupant* occupant, bool create) override {
        auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
        return manager ? manager->GetControllerQInfo(occupant, create) : nullptr;
    }
    void RegisterActiveController(void* controller) override {
        if (auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager))
            manager->MoveController(static_cast<cSC4AutomataController*>(controller));
    }
    // SL::spView3DWin QueryInterface(0xfa47b3f9): the city view answers the global effect triggers (vslot 0x170).
    bool BeginEffectQuery() override { return NativeHasCityView(); }
    bool IsEffectActive(std::uint32_t effectId) override { return NativeGlobalEffectTriggered(effectId); }
    void EndEffectQuery() override {}
    bool SoundAvailable() override { return SoundSystemAvailable(); }
    void PostSound(std::uint32_t message, std::uint32_t a, std::int64_t b, std::int64_t c, std::int64_t d) override {
        PostSoundSystemEvent(message, a, static_cast<std::uint32_t>(b), static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(d));
    }
    std::uint32_t RandomBelow(std::uint32_t count) override {
        cRZRandom random(0xffffffffu);
        return count ? random.RandomUint32Uniform(count) : 0;
    }
    bool ViewAvailable() override { return NativeViewAvailable(); }
    bool IsPointInViewFrustum(const float* xyz) override { return NativePointInViewFrustum(xyz); }
    int CityCellsX() override { return Cells(false); }
    int CityCellsZ() override { return Cells(true); }
    bool HasNetworkAt(int cellX, int cellZ) override {
        return cellX >= 0 && cellZ >= 0 && cellX < Cells(false) && cellZ < Cells(true) && NativeNetworkTypesAt(cellX, cellZ) != 0;
    }
    // An automaton answers interface 0xa9b40f05 with itself, and its callback message carries itself.
    IControllerAutomaton* AutomatonLink(void* object) override { return static_cast<cSC4Automaton*>(object)->ControllerLinkFor(); }
    IControllerAutomaton* ExistingAutomatonLink(void* object) override { return static_cast<cSC4Automaton*>(object)->ExistingControllerLink(); }
    const cIGZSerializable* AutomatonObject(IControllerAutomaton* link) override {
        return static_cast<const cIGZSerializable*>(cSC4Automaton::OfControllerLink(link));
    }

private:
    static cSC4ZoneDeveloper* Lots() {
        return SerializableComponent<cSC4ZoneDeveloper>(CityComponent::ZoneDeveloper, cSC4ZoneDeveloper::kZoneDeveloperClassId);
    }
    struct Walk {
        bool on = false;
        cSTETerrain* terrain = nullptr;
        cSC4ZoneDeveloper* lots = nullptr;
        float width = 0.0f, depth = 0.0f;
    } walk_;
    struct ViewKey {
        const void* objects[3] = {};
        scene::ViewProjection camera;
        float limits[6] = {}, size[2] = {}, unused = 0.0f;
    } viewKey_;
    std::uint64_t viewRevision_ = NextRevision();
};

}  // namespace

// The controller manager for hosts that cannot include its header next to their own (name clashes).
cIGZUnknown* NativeAddController(sc4::cISC4Occupant* occupant, const char* templateName) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    return manager ? manager->AddControllerFromTemplateName(occupant, cRZString(templateName), nullptr) : nullptr;
}
// cSC4AutomataControllerManager::AddControllerFromTemplateName(null, name, position): a controller standing at a position
// (the landfill's garbage truck generator and attractor). Not referenced; null when the template is unknown.
cIGZUnknown* NativeAddControllerAt(const char* templateName, const float position[3]) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    return manager ? manager->AddControllerFromTemplateName(nullptr, cRZString(templateName), position) : nullptr;
}
void NativeControllerSetFlag(cIGZUnknown* controller, std::uint32_t flag, bool on) {
    if (controller) static_cast<cSC4AutomataController*>(controller)->SetFlag(flag, on);
}
void NativeControllerActivate(cIGZUnknown* controller, bool on) {
    if (controller) static_cast<cSC4AutomataController*>(controller)->Activate(on);
}
void NativeRemoveController(cIGZUnknown* controller) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    if (manager && controller) manager->RemoveController(static_cast<cSC4AutomataController*>(controller));
}

// IAutomatonHost::FindAttraction (cSC4Automaton::UpdateAttraction, i386 0x000c65d2: spCity vslot 0xbc, the controller manager,
// then its vslot 0x58 GetCompositeAttractionEffect). The strongest attractor in reach, not referenced; the sum of the pulls
// goes into `direction`.
sc4::cSC4AutomataController* NativeFindAttraction(sc4::cISC4Occupant* occupant, cS3DVector3* direction, float* distance, float* strength) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    if (!manager || !occupant || !direction || !distance || !strength) return nullptr;
    cSC4AutomataController* found = manager->GetCompositeAttractionEffect(occupant, *direction, *distance, *strength);
    static const bool trace = std::getenv("SC4_ATTRACTDEBUG") != nullptr;
    if (trace && found) {
        static int lines = 0;
        if (lines++ < 200) {
            float at[3] = {};
            occupant->GetPosition(at);
            std::fprintf(stderr, "attraction: occupant %p at (%.0f, %.0f) controller %p distance %.1f strength %.1f\n", static_cast<void*>(occupant),
                         at[0], at[2], static_cast<void*>(found), *distance, *strength);
        }
    }
    return found;
}

// The automata generators' view of the controller manager (SL::spCity vslot 0x178): its message target, which every spawned
// automaton gets as a callback (so the manager hears of its removal), and its clock (vslot 0xc0 GetControllerTime).
cIGZMessageTarget2* NativeControllerManagerTarget() {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    return manager ? static_cast<cIGZMessageTarget2*>(manager) : nullptr;
}
bool NativeControllerManagerNow(float& time, std::int32_t& day) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    if (!manager) return false;
    const ControllerTime& now = manager->GetControllerTime();
    time = now.time;
    day = now.days;
    return true;
}

// The controller manager's AddControllersFromOccupantGroup(group, occupant, position) / RemoveControllers(occupant): a traffic
// accident's controllers.
bool NativeAddControllersFromOccupantGroup(const char* group, sc4::cISC4Occupant* occupant, const float* position) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    const bool ok = manager && occupant && manager->AddControllersFromOccupantGroup(cRZString(group), occupant, position);
    if (std::getenv("SC4_DEBUG"))
        std::fprintf(stderr, "controllers: group %s at %.0f,%.0f -> %s\n", group, position ? position[0] : 0.0f, position ? position[2] : 0.0f,
                     ok ? "added" : "none");
    return ok;
}
void NativeRemoveOccupantControllers(sc4::cISC4Occupant* occupant) {
    auto* manager = CityComponentAs<cSC4AutomataControllerManager>(CityComponent::AutomataControllerManager);
    if (manager && occupant) manager->RemoveControllers(occupant);
}

void InstallAutomataControllerHost() { static NativeAutomataControllerHost s; sc4::SetAutomataControllerHost(&s); }

}  // namespace native
