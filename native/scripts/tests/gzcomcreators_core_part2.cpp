// Part of gz_gzcomcreators_core: the creators of GZCOMCreators7.cpp (its headers cannot share a translation unit
// with the other creator file's).
#include <cstdio>

#include "fake_winmgr.h"
#include "gz/GZCOM.h"
#include "gz/SimHostRegistry.h"
#include "sc4/CommercialSimulator.h"
#include "sc4/FireProtectionSimulator.h"
#include "sc4/LandValueSimulator.h"
#include "sc4/LotDeveloper.h"
#include "sc4/PoliceSimulator.h"
#include "sc4/PollutionSimulator.h"
#include "sc4/PowerSimulator.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ResidentialSimulator.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/WealthRequester.h"
#include "sc4/WinAuraAlert.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4FlammabilitySimulator.h"
#include "sc4/cSC4ZoneManager.h"

namespace {
// The city's constructor and destructor talk to their host and the alert windows need a window manager, so the test
// installs minimal ones (the simulators accept the default null hosts until they are used).
struct NullCityHost final : sc4::ICityHost {
    std::uint32_t CreateCitySerialNumber() override { return 1; }
    void GetCurrentLanguageAndCountry(int& language, int& country) override { language = country = 0; }
    cIGZUnknown* CreateComponent(std::uint32_t, std::uint32_t) override { return nullptr; }
    void PostMessage(cIGZMessage2*) override {}
    void SendMessage(cIGZMessage2*) override {}
};

template <class T>
void Destroy(T* object) {
    if constexpr (requires { delete object; }) delete object;
    else object->Release();
}

// The pollution simulator gets the city services (lot lookup, budget items) the original reaches through SL::spCity,
// SL::spLotManager and SL::spBudgetSim from the registry: a plant whose maintenance cost changed is charged on its line item.
int CheckPollutionServices() {
    int failures = 0;
    struct Department final : sc4::IPollutionDepartment {
        std::int64_t added = 0;
        void AddCost(std::int64_t delta) override { added += delta; }
    };
    struct Services final : sc4::IPollutionServices {
        Department line;
        std::int64_t setCost = -1;
        sc4::IPollutionLot* LotAtPosition(const float*) override { return nullptr; }
        bool FindBudgetLineItem(sc4::cISCPropertyHolder*, std::uint32_t, sc4::PollutionBudgetRecord& r) override { r.cost = 100; r.id = 3; return true; }
        sc4::IPollutionDepartment* DepartmentFor(const sc4::PollutionBudgetRecord&) override { return &line; }
        void SetBudgetLineItem(sc4::cISCPropertyHolder*, std::int32_t, std::int64_t cost) override { setCost = cost; }
    } services;
    struct Plant final : sc4::IPollutionOccupant {
        sc4::cSCPropertyHolder holder;
        sc4::cISCPropertyHolder* PropertyHolder() override { return &holder; }
        void Position(float p[3]) override { p[0] = p[1] = p[2] = 0; }
    } plant;
    sc4::cSCPropertyHelp::SetPropertyValue(&plant.holder, sc4::kPollutionOccMaintenanceBase, std::int64_t{250});
    sc4::cSCPropertyHelp::SetPropertyValue(&plant.holder, sc4::kPollutionOccAge, 0.0f);
    sc4::cSCPropertyHelp::SetPropertyValue(&plant.holder, sc4::kPollutionOccMaintenanceCurve, std::vector<float>{0, 1, 100, 1});
    gzcom::GetSimHosts().pollutionServices = &services;
    auto* sim = static_cast<sc4::cSC4PollutionSimulator*>(gzcom::GZCOM_CreatecSC4PollutionSimulator());
    std::list<sc4::IPollutionOccupant*> plants{&plant};
    sim->CalcMaintenanceCosts(plants);
    if (services.line.added != 150 || services.setCost != 250) { std::printf("FAIL pollution services not installed\n"); ++failures; }
    Destroy(sim);
    gzcom::GetSimHosts().pollutionServices = nullptr;
    return failures;
}
}  // namespace

int CheckSimulatorCreators(int& created) {
    int failures = 0;
    static NullCityHost cityHost;
    if (!gzcom::GetSimHosts().city) gzcom::GetSimHosts().city = &cityHost;
    static FakeMgr windowManager;   // the alert windows are cGZWin objects and need a manager
    if (!gzcom::GetSimHosts().windowManager) gzcom::GetSimHosts().windowManager = &windowManager;
#define CREATE(Type, Name) do { \
        void* p = gzcom::GZCOM_Create##Name(); \
        const gzcom::ClassFactoryInfo* info = gzcom::FindClassFactory(gzcom::kCLSID_##Name); \
        if (!p || !info || info->create != &gzcom::GZCOM_Create##Name) { std::printf("FAIL %s\n", #Name); ++failures; } \
        if (p) { ++created; Destroy(static_cast<Type*>(p)); } \
    } while (0)
    CREATE(sc4::cSC4City, cSC4City);
    CREATE(sc4::cSC4TrafficSimulator, cSC4TrafficSimulator);
    CREATE(sc4::cSC4PollutionSimulator, cSC4PollutionSimulator);
    CREATE(sc4::cSC4PoliceSimulator, cSC4PoliceSimulator);
    CREATE(sc4::cSC4FlammabilitySimulator, cSC4FlammabilitySimulator);
    CREATE(sc4::cSC4LandValueSimulator, cSC4LandValueSimulator);
    CREATE(sc4::cSC4WealthRequester, cSC4WealthRequester);
    CREATE(sc4::cSC4LotDeveloper, cSC4LotDeveloper);
    CREATE(sc4::cSC4ZoneManager, cSC4ZoneManager);
    CREATE(sc4::cSC4CommercialSimulator, cSC4CommercialSimulator);
    CREATE(sc4::cSC4ResidentialSimulator, cSC4ResidentialSimulator);
    CREATE(sc4::cSC4PowerSimulator, cSC4PowerSimulator);
    CREATE(sc4::cSC4FireProtectionSimulator, cSC4FireProtectionSimulator);
    CREATE(sc4::cSC4WinAlertBorder, cSC4WinAlertBorder);
    CREATE(sc4::cSC4WinAuraBar, cSC4WinAuraBar);
#undef CREATE
    failures += CheckPollutionServices();
    return failures;
}
