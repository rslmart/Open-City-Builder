// IControllerManagerHost on the native application (was the generated neutral stub, whose null clock and script system crashed
// cSC4AutomataControllerManager::Init once the city started initialising its components). The answers come from the loaded city's
// components (SL::spCity vslots 0x2b0 / 0x180 / 0x158 / 0x160), the message server, the animation tick manager and the city renderer's
// view utilities.
#include <cstdio>
#include <type_traits>

#include "app/NativeCheats.h"
#include "app/NativeAnimationTicks.h"
#include "app/NativeCity.h"
#include "app/NativeCityView.h"
#include "app/NativeZoneDeveloperHost.h"
#include "platform/Unwired.h"
#include "gz/GZCOMDirector.h"
#include "rz/cRZRandom.h"
#include "sc4/AutomataAttractor.h"
#include "sc4/AutomataControllerManager.h"
#include "sc4/AutomataScriptSystem.h"
#include "sc4/CommonIIDs.h"
#include "sc4/ServiceLocator.h"
#include "sc4/cSC424HourClock.h"
#include "sc4/cSC4City.h"

namespace native {
sc4::cSC4AutomataController* NativeCreateAutomataGenerator();   // app/NativeAutomataGenerator.cpp
void InstallAutomataGenerator();
namespace {
using namespace sc4;

template <class T> T* CityComponentAs(CityComponent component) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(component) : nullptr;
    if constexpr (!std::is_base_of_v<cIGZUnknown, T>) {   // a class kept as plain C++ is held by its adapter: only this id answers it
        void* plain = nullptr;
        return object && object->QueryInterface(kGZIID_PlainObject, &plain) ? static_cast<T*>(plain) : nullptr;
    }
    return dynamic_cast<T*>(object);
}

// The controller manager's view of the city's 24-hour clock (cISC424HourClock vslots 0x50 / 0x68: GetHour / GetMinute).
class ClockView final : public IControllerClock {
public:
    // The save writes the clock as a reference (Windows 0x005174d0): the city's clock component answers for this view.
    bool QueryInterface(std::uint32_t iid, void** out) override {
        cSC4City* city = HostCity();
        cIGZUnknown* clock = city ? city->GetComponent(CityComponent::Clock24Hour) : nullptr;
        return iid == kGZIID_cIGZSerializable && clock && clock->QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return refs_ > 0 ? --refs_ : 0; }   // static: never deleted
    int Hour() override { cSC424HourClock* c = CityComponentAs<cSC424HourClock>(CityComponent::Clock24Hour); return c ? static_cast<int>(c->GetHour()) : 0; }
    int Minute() override { cSC424HourClock* c = CityComponentAs<cSC424HourClock>(CityComponent::Clock24Hour); return c ? static_cast<int>(c->GetMinute()) : 0; }
private:
    std::uint32_t refs_ = 1;
};

// A script system for a city that carries none (never deleted, answers nothing): the manager AddRefs whatever it gets.
class NoScripts final : public IControllerScriptSystem {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    const std::list<IOccupantGroupTemplate*>& OccupantGroupTemplates() override { return none_; }
    IOccupantGroupTemplate* FindGroupTemplate(const cIGZString&) override { return nullptr; }
    IOccupantGroupTemplate* FindGroupTemplate(std::uint32_t) override { return nullptr; }
    tControllerTemplate* FindControllerTemplate(const cIGZString&) override { return nullptr; }
private:
    std::list<IOccupantGroupTemplate*> none_;
};

struct NativeControllerManagerHost final : IControllerManagerHost {
    IControllerClock* AcquireClock() override { static ClockView clock; return &clock; }
    IControllerScriptSystem* AcquireScriptSystem() override {
        if (auto* scripts = CityComponentAs<cSC4AutomataScriptSystem>(CityComponent::AutomataScriptSystem)) return scripts;
        static NoScripts none;   // only without a city: every city makes its automata script system (cSC4City component 0x370)
        return &none;
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    // SL::ATM() vslots 0x28 / 0x30 with the channel as the priority
    void AddTickNotification(cIGZMessageTarget2* target, int channel) override { AnimationTickServerView()->AddNotification(target, static_cast<std::uint32_t>(channel)); }
    void RemoveTickNotification(cIGZMessageTarget2* target, int channel) override { AnimationTickServerView()->RemoveNotification(target, static_cast<std::uint32_t>(channel)); }
    bool CheatManagerAvailable() override { return native::GameCheatCodeManager() != nullptr; }
    bool DebugFunctionalityEnabled() override { return native::GameDebugMode(); }
    void RegisterCheat(std::uint32_t id, const char* name) override { native::RegisterGameCheat(id, name); }
    void UnregisterCheat(std::uint32_t id) override { native::UnregisterGameCheat(id); }
    void AddCheatListener(cIGZMessageTarget* target) override { native::AddGameCheatListener(target, 0); }
    void RemoveCheatListener(cIGZMessageTarget* target) override { native::RemoveGameCheatListener(target, 0); }
    // the vehicle or the pedestrian layer is active (city vslots 0x158 / 0x160, cSC4AutomataManager::IsActive vslot 0x30)
    bool AutomataLayersRunning() override { return CityAutomataLayersActive(); }
    const float* ViewPosition() override { return CityViewEye(); }   // SL::spViewUtilities + 0x44
    int ViewZoom() override { return CityViewZoom(); }               // SL::spViewUtilities + 0x14
    // GZCOM()->CreateInstance(classKey, 0x6a1857f8)
    cSC4AutomataController* CreateController(std::uint32_t classKey) override {
        if (classKey == kControllerTypeAttractor) {
            auto* attractor = new cSC4AutomataAttractor();
            attractor->AddRef();
            return attractor;
        }
        if (classKey == kControllerTypeGenerator) return NativeCreateAutomataGenerator();   // app/NativeAutomataGenerator.cpp
        // Any other class a creator is registered for (the primary pointer answers 0x6a1857f8); null as in the original otherwise.
        cIGZCOM* com = GZCOM();
        void* raw = nullptr;
        if (!com || !com->CreateInstance(classKey, kGZIID_cISC4AutomataController, &raw) || !raw) return nullptr;
        return static_cast<cSC4AutomataController*>(raw);
    }
    // the city's lot manager (city vslot 0x108 -> vslot 0x70): the lot the occupant stands on; the answer is only compared
    // for identity (never two controllers of one template on one lot)
    const void* LotOf(cISC4Occupant* occupant) override {
        if (!occupant) return nullptr;
        float p[3] = {0.0f, 0.0f, 0.0f};
        occupant->GetPosition(p);
        return NativeLotAtCell(static_cast<int>(p[0] / 16.0f), static_cast<int>(p[2] / 16.0f), false);
    }
    double RandomDouble() override { cRZRandom random(0xffffffffu); return random.RandomDoubleUniform(); }   // a fresh clock-seeded generator per call
};

}  // namespace

void InstallControllerManagerStub() {
    static NativeControllerManagerHost s;
    sc4::SetControllerManagerHost(&s);
    InstallAutomataGenerator();   // saved generators load as real controllers
}

}  // namespace native
