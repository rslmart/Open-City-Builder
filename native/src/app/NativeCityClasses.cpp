// The city file's classes that the GZCOM table cannot create directly (a creator that returns a plain object, or a class only
// cSC4COMDirector::AddCls registers), made for the game's serializable factory (app/NativeCity.cpp) with the game's own hosts.
// The original creates each through GZCOM()->CreateInstance(classId, cIGZSerializable) from cSC4COMSerializer; the classes the
// decompilation kept plain (Write/Read/GetGZCLSID without the cIGZUnknown base) are wrapped in sc4/PlainSerializableAdapter.h.
// A host the game has not installed yet is a wiring fault: the class is refused (SC4_UNWIRED names it) instead of falling
// back to a stand-in. The city probe (tools/city_probe_creators*.cpp) keeps its own neutral hosts.
#include "app/NativeCityClasses.h"

#include <cstdint>

#include "gz/SimHostRegistry.h"
#include "platform/Unwired.h"
#include "sc4/AutomataControllerManager.h"
#include "sc4/AutomataGenerator.h"
#include "sc4/AutomataScriptSystem.h"
#include "sc4/Budget.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/BuildingDevelopmentSimulator.h"
#include "sc4/cSC424HourClock.h"
#include "sc4/cSC4Demand.h"
#include "sc4/cSC4SimGrid.h"
#include "sc4/CommercialSimulator.h"
#include "sc4/CrimeSimulator.h"
#include "sc4/Demolition.h"
#include "sc4/FloraOccupant.h"
#include "sc4/IndustrialSimulator.h"
#include "sc4/LandValueSimulator.h"
#include "sc4/Lot.h"
#include "sc4/NeighborsSimulator.h"
#include "sc4/OccupantManager.h"
#include "sc4/Ordinance.h"
#include "sc4/PlainSerializableAdapter.h"
#include "sc4/PropManager.h"
#include "sc4/WeatherSimulator.h"

namespace sc4 {
extern cIGZSerializable* (*g_createLoadedGenerator)();   // app/NativeCityClassHosts.cpp, set by app/NativeAutomataGenerator.cpp
}

namespace native {
namespace {
sc4::ICrimeHost* g_crimeHost = nullptr;   // app/NativeCrime.cpp
sc4::IClockHost* g_clockHost = nullptr;   // app/NativeLighting.cpp

template <class T>
cIGZSerializable* Counted(T* object) {
    object->AddRef();
    return object;
}
}  // namespace

void SetCityClassCrimeHost(sc4::ICrimeHost* host) { g_crimeHost = host; }
void SetCityClassClockHost(sc4::IClockHost* host) { g_clockHost = host; }

cIGZSerializable* CreateCityClass(std::uint32_t classId) {
    using namespace sc4;
    gzcom::SimHosts& hosts = gzcom::GetSimHosts();
    switch (classId) {
        // ---- COM classes with no host --------------------------------------------------------------------------------------
        case 0x098f964d: return Counted(new cSC4OccupantManager());
        case 0xa990c022: return Counted(new cSC4IndustrialSimulator());
        case 0xa990c08e: return Counted(new cSC4OrdinanceSimulator());
        case 0xa9c05c85: return Counted(new cSC4FloraOccupant());
        case 0xe990be01: return Counted(new cSC4BudgetSimulator());
        case 0xe990bffc: return Counted(new cSC4DepartmentBudget());
        case 0xaa313c9f: return new cSC4LineItem(new cSC4DepartmentBudget(), 0, false);   // starts with one reference
        case 0xca14ca03: return Counted(new cSC4AutomataControllerManager());
        case 0x4a1b664e: return Counted(new cSC4AutomataScriptSystem());

        // ---- COM classes on a host ----------------------------------------------------------------------------------------
        case 0xc990c0a4:   // cSC4NeighborsSimulator: with no host of its own it asks the installed NeighborsHost()
            if (!NeighborsHost()) { SC4_UNWIRED("INeighborsHost (loaded neighbors simulator)"); return nullptr; }
            return Counted(new cSC4NeighborsSimulator(nullptr));
        case 0x2990c1bc:
            if (!WeatherHost()) { SC4_UNWIRED("IWeatherHost (loaded weather simulator)"); return nullptr; }
            return Counted(new cSC4WeatherSimulator(WeatherHost()));
        case 0x8990c080:
            if (!hosts.commercial) { SC4_UNWIRED("ICommercialHost (loaded commercial simulator)"); return nullptr; }
            return Counted(new cSC4CommercialSimulator(hosts.commercial));
        case 0xe990c18e:
            if (!hosts.landValue) { SC4_UNWIRED("ILandValueHost (loaded land value simulator)"); return nullptr; }
            return Counted(new cSC4LandValueSimulator(hosts.landValue));

        // ---- cSC4SimGrid<T> (the tract grids) ---------------------------------------------------------------------------
        case 0x49b9e601:   // the original makes the same class for both
        case 0x49b9e602: return Counted(new cSC4SimGrid<std::uint8_t>());
        case 0x49b9e603: return Counted(new cSC4SimGrid<std::int8_t>());
        case 0x49b9e604: return Counted(new cSC4SimGrid<std::uint16_t>());
        case 0x49b9e605: return Counted(new cSC4SimGrid<std::int16_t>());
        case 0x49b9e606: return Counted(new cSC4SimGrid<std::uint32_t>());
        case 0x49b9e607: return Counted(new cSC4SimGrid<std::int32_t>());
        case 0x49b9e608: return Counted(new cSC4SimGrid<std::uint64_t>());
        case 0x49b9e609: return Counted(new cSC4SimGrid<std::int64_t>());
        case 0x49b9e60a: return Counted(new cSC4SimGrid<float>());
        case 0x49b9e60b: return Counted(new cSC4SimGrid<double>());

        // ---- plain classes ------------------------------------------------------------------------------------------------
        case 0x0990c38a:
            if (!hosts.demolition) { SC4_UNWIRED("IDemolitionHost (loaded demolition)"); return nullptr; }
            return WrapPlain(new cSC4Demolition(hosts.demolition));
        case 0x8990c09a:
            if (!g_crimeHost) { SC4_UNWIRED("ICrimeHost (loaded crime simulator)"); return nullptr; }
            static CrimeTypeRegistry registry;   // the original's crime type table is one static (StaticInit 0x1001fd0a2)
            return WrapPlain(new cSC4CrimeSimulator(g_crimeHost, &registry));
        case 0x8990be7a: return WrapPlain(new cSC4BuildingDevelopmentSimulator());
        case 0xa990bd10: return WrapPlain(new cSC4PropManager());
        case 0x299062c0: return CreateCityLotConfigurationManager();   // own translation unit: header constant collision
        case 0xc9bd5d4a: return WrapPlain(new cSC4Lot());
        // cSC4Demand: the demand simulator copies a loaded demand's state into one it hosts itself (DemandSimulator.cpp Init),
        // so the loaded object needs no host.
        case 0x8990c12d: return WrapPlain(new cSC4Demand(nullptr));
        case 0xa7e7f929:
            if (!g_clockHost) { SC4_UNWIRED("IClockHost (loaded 24-hour clock)"); return nullptr; }
            return WrapPlain(new cSC424HourClock(g_clockHost));
        case 0x4a1628c5:   // cSC4AutomataGenerator: the game's controller class (app/NativeAutomataGenerator.cpp)
            if (!g_createLoadedGenerator) { SC4_UNWIRED("automata generator class (loaded generator)"); return nullptr; }
            return g_createLoadedGenerator();
        default: break;
    }
    for (auto create : {CreateCityAutomataClass, CreateCityVehicleClass})
        if (cIGZSerializable* object = create(classId)) return object;
    return nullptr;
}

}  // namespace native
