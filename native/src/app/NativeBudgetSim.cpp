// The budget simulator's environment and services on the native application (cSC4BudgetSimulator::Init, Mac i386 0x18ff94).
// Before this the simulator had neither: it took no simulator ticks (no monthly budget), heard no messages (an established city
// never got its starting funds) and read no tunables (no starting funds, tax rates or loan terms at all).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "app/NativeMods.h"
#include "app/NativeCheats.h"
#include "app/NativeCity.h"
#include "app/NativeGameData.h"
#include "gz/CommandParameterSet.h"
#include "sc4/GameDataRegistry.h"
#include "app/NativeUi.h"
#include "gz/cGZPersistResourceManager.h"
#include "platform/Unwired.h"
#include "rz/cRZMessage2Standard.h"
#include "platform/RandomSeed.h"
#include "rz/cRZRandom.h"
#include "rz/cRZString.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/BudgetDialogs.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/LandValueSimulator.h"
#include "sc4/Lot.h"
#include "sc4/Occupant.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/Exemplar.h"
#include "sc4/HistoryWarehouse.h"
#include "sc4/NeighborsSimulator.h"
#include "sc4/Ordinance.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/cSC4City.h"

namespace sc4 { void SC4ShowBudgetWindow(bool expense); }   // sc4/BudgetDialogs.cpp

namespace native {
bool NativeDisasterManagerStart(std::uint32_t id, bool start, int x, int z);   // app/NativeDisasters.cpp
constexpr std::uint32_t kEarthquakeManager = 0x42963812;   // sc4::kDisasterManagerIdEarthquake
void InstallBudgetStub();   // hosts/StubBudget.cpp
namespace {

// The registry node object of sc4game.budget (the original uses the simulator itself) and the total_funds handle.
class BudgetNode final : public cIGZUnknown {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1) return false;
        *out = static_cast<cIGZUnknown*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
} g_budgetNode;
int g_totalFundsHandle = 0;
using namespace sc4;


// The simulator tuning exemplar the original reads its budget values from (ReadSimulatorTunableValues, 0x18f898).
constexpr cGZPersistResourceKey kBudgetTuningKey{0x6534284a, 0xe7e2c2db, 0x0bff6824};
constexpr std::uint32_t kExemplarIid = 0xa52160f5;
// The simulator agents of the original's Init: every tick (0), the monthly cycle (6) and the daily history (4).
constexpr int kAgentPeriods[] = {0, 6, 4};

template <class T> T* Component(CityComponent c, std::uint32_t clsid) {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
sc4::cSC4Simulator* Simulator() { return Component<sc4::cSC4Simulator>(CityComponent::Simulator, sc4::kGZCLSID_cSC4Simulator); }
sc4::cSC4HistoryWarehouse* History() { return Component<sc4::cSC4HistoryWarehouse>(CityComponent::HistoryWarehouse, sc4::kGZCLSID_cSC4HistoryWarehouse); }

// The simulator's cIGZMessageTarget2 view (+4 in the original): the message server and the simulator's agents deliver to it.
class BudgetTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cIGZMessageTarget2 && iid != 1) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return refs_ > 1 ? --refs_ : 1; }   // static: lives as long as the process
    bool DoMessage(cIGZMessage2* message) override {
        if (!simulator || !message) return true;
        sc4::BudgetMessage m;
        m.type = static_cast<std::int32_t>(message->GetType());
        void* standard = nullptr;
        if (message->QueryInterface(kGZIID_cIGZMessage2Standard, &standard) && standard) {
            auto* s = static_cast<cIGZMessage2Standard*>(standard);
            m.data1 = static_cast<std::int64_t>(s->GetData1());
            cIGZString* text = nullptr;
            if (m.type == 0x230e27ac) {   // a cheat: the cheat code manager hands the typed line over in void2 (borrowed)
                if (auto* typed = static_cast<cIGZString*>(s->GetVoid2())) m.text = typed->ToChar();
            } else if (s->GetString(kGZIID_cIGZString, reinterpret_cast<void**>(&text)) && text) {
                m.text = text->ToChar();
                text->Release();
            }
            s->Release();
        }
        const bool handled = simulator->DoMessage(m);
        if (m.type == 0x26d31ec4 && std::getenv("SC4_DEBUG"))   // the city was established: its starting funds
            std::fprintf(stderr, "budget: city established, funds %lld\n", static_cast<long long>(simulator->GetTotalFunds()));
        if (m.type == 0x230e27ac && std::getenv("SC4_DEBUG"))   // a cheat the budget hears: the funds after it
            std::fprintf(stderr, "budget: cheat %08llx \"%s\" %s, funds %lld\n", static_cast<unsigned long long>(m.data1), m.text.c_str(),
                         handled ? "handled" : "ignored", static_cast<long long>(simulator->GetTotalFunds()));
        return handled;
    }
    cSC4BudgetSimulator* simulator = nullptr;
private:
    std::uint32_t refs_ = 1;
};
BudgetTarget g_target;

struct BudgetCheat { std::uint32_t id; const char* text; bool debugOnly; };
constexpr BudgetCheat kBudgetCheats[] = {{0xcbf31943, "RiskyMoney", false}, {0x4ab87766, "WeaknessPays", false}, {0x493f4fe6, "Moolah", true}};

// The departments' host while a city loads (before the budget simulator registers and becomes their host): the generated
// stub answered every string empty, so the departments read from a save lost their names (cSC4DepartmentBudget::Read
// resolves the saved name key; the original does it through cSLString).
struct LoadBudgetHost final : sc4::IBudgetHost {
    bool GetBudgetItemForPurpose(sc4::cISCPropertyHolder*, std::uint32_t, sc4::BudgetItem&) override { return false; }
    bool GetBudgetItemInfo(sc4::cISCPropertyHolder*, std::vector<sc4::BudgetItem>&) override { return false; }
    void ChangeBudgetItemCost(sc4::cISCPropertyHolder*, std::uint32_t, std::int64_t) override {}
    void ChangeBudgetItemLocalFunding(sc4::cISCPropertyHolder*, std::uint32_t, float) override {}
    void NeededFundingChanged(sc4::cSC4DepartmentBudget*) override {}
    void FundingPercentageChanged(sc4::cSC4DepartmentBudget*) override {}
    void PostBudgetMessage(std::uint32_t, sc4::cSC4DepartmentBudget*, std::uint32_t, std::uint32_t) override {}
    void NotifyLocalFundingChanged(sc4::cISCPropertyHolder*) override {}
    std::string LoadLocalizedString(std::uint32_t group, std::uint32_t instance) override {
        cRZString text;
        return native::LoadLocalizedString(group, instance, text) ? std::string(text.ToChar()) : std::string();
    }
    std::string BuildingName(std::uint32_t type) override {   // the building development simulator's localized name
        sc4::IBuildingDevelopmentHost* types = sc4::BuildingDevelopment();
        return types ? std::string(types->BuildingName(type).ToChar()) : std::string();
    }
};
LoadBudgetHost g_loadBudgetHost;

struct BudgetServices final : sc4::IBudgetSimServices {
    void RegisterSimulatorNotifications(void* owner) override {
        auto* sim = static_cast<cSC4BudgetSimulator*>(owner);
        g_target.simulator = sim;
        // The departments read their objects' budget items through the city's budget simulator (the stub host only covers the load).
        sc4::SetBudgetHost(sim);
        // The original reads the tunables first thing in Init (ReadSimulatorTunableValues): starting funds, tax rates, loans.
        sc4::cISCPropertyHolder* exemplar = nullptr;
        void* resource = nullptr;
        if (SL::spRM && SL::spRM->GetResource(kBudgetTuningKey, kExemplarIid, &resource, 0, nullptr) && resource)
            exemplar = static_cast<cISCResExemplar*>(resource)->AsISCPropertyHolder();
        if (!exemplar) std::fprintf(stderr, "budget: tuning exemplar %08x not found, defaults stand\n", kBudgetTuningKey.instance);
        sim->ReadSimulatorTunableValues(exemplar);
        if (exemplar) exemplar->Release();   // the read copies the values (the lookup gave one reference)
        if (std::getenv("SC4_DEBUG")) {
            std::string funds;
            for (std::int64_t f : sim->GetTunables().startingFunds) funds += " " + std::to_string(f);
            std::fprintf(stderr, "budget: tunables read, starting funds by difficulty:%s\n", funds.c_str());
        }
        for (int period : kAgentPeriods) AddCitySimulatorAgent(&g_target, period, "cSC4BudgetSimulator", 2);
    }
    void UnregisterSimulator(void*) override {
        RemoveCitySimulatorAgent(&g_target);
        g_target.simulator = nullptr;
        sc4::SetBudgetHost(&g_loadBudgetHost);
    }
    void SubscribeMessage(std::uint32_t message) override { if (SL::spMS2) SL::spMS2->AddNotification(&g_target, message); }
    void UnsubscribeMessage(std::uint32_t message) override { if (SL::spMS2) SL::spMS2->RemoveNotification(&g_target, message); }
    void AcquireServices() override {}   // the city, land value, ordinance simulators and MS2 are reached through the city here
    void ReleaseServices() override {}
    // RiskyMoney and WeaknessPays, and Moolah in debug mode, each registered and heard by the simulator.
    void RegisterCheatCodes() override {
        for (const auto& [id, text, debugOnly] : kBudgetCheats) {
            if (debugOnly && !native::GameDebugMode()) continue;
            native::RegisterGameCheat(id, text);
            native::AddGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_target), id);
        }
    }
    void UnregisterCheatCodes() override {
        for (const auto& [id, text, debugOnly] : kBudgetCheats) {
            native::RemoveGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_target), id);
            native::UnregisterGameCheat(id);
        }
    }
    // Init's tail (Windows 00692ff0): the registry node sc4game.budget with the value total_funds (the funds, exchanged
    // as a 64-bit integer: 0068ffb0) and the command deposit_funds(amount) (00690030), both with the simulator as context.
    void RegisterGameDataNodes(cSC4BudgetSimulator* sim) override {
        sc4::cISC4GameDataRegistry* registry = native::NativeGameDataRegistry();
        if (!registry) return;
        const sc4::EntryId node = registry->AddChildEntry(&g_budgetNode, "budget", registry->GetRootNodeEntry(), 0, sim);
        registry->AddChildEntry(&g_totalFundsHandle, "total_funds", &TotalFunds, node, 0, sim);
        registry->AddChildEntry(reinterpret_cast<void*>(&DepositFundsCommand), "deposit_funds", &DepositFundsCommand, node, 0, sim);
    }
    void UnregisterGameDataNodes(cSC4BudgetSimulator*) override {
        sc4::cISC4GameDataRegistry* registry = native::NativeGameDataRegistry();
        if (!registry) return;
        registry->RemoveChildEntry(&g_totalFundsHandle);
        registry->RemoveChildEntry(reinterpret_cast<void*>(&DepositFundsCommand));
        registry->RemoveChildEntry(static_cast<cIGZUnknown*>(&g_budgetNode));
    }
    static cSC4BudgetSimulator* Context(void* handle, sc4::cISC4GameDataRegistry* registry) {
        return static_cast<cSC4BudgetSimulator*>(registry->GetEntryContext(registry->GetEntryID(handle)));
    }
    static bool TotalFunds(void* handle, cIGZVariant& value, bool write, sc4::cISC4GameDataRegistry* registry) {
        std::int64_t funds = 0;
        if (write) value.GetValSint64(funds);
        cSC4BudgetSimulator::sExchangeFunds(Context(handle, registry), funds, write);
        if (!write) value.SetValSint64(funds);
        return true;
    }
    static bool DepositFundsCommand(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet*, sc4::cISC4GameDataRegistry* registry) {
        cIGZVariant* amount = in ? in->GetParameter(0) : nullptr;
        std::int64_t value = 0;
        if (amount) amount->GetValSint64(value);
        cSC4BudgetSimulator::sDepositFunds(Context(handle, registry), amount ? &value : nullptr);
        return true;
    }
    void ResetHistory(std::uint32_t id, std::uint32_t days) override { if (auto* h = History()) h->SetHistoryDataQueueLength(id, days); }
    std::int64_t MinimumFunds() override { return native::BuiltinModOn("unlimitedmoney") ? 1000000 : INT64_MIN; }   // Cheats row
    bool CityCheatsEnabled() override {   // city vslot 0xb0: RiskyMoney works in an established city only
        sc4::cSC4City* city = HostCity();
        return city && city->GetEstablished();
    }
    double RandomDouble() override { static cRZRandom random(platform::LaunchSeed(0x6c09c3d7u, 0x5eedu)); return random.RandomDoubleUniform(); }   // 0x100223ed4
    void CityCellSize(float& x, float& z) override {
        sc4::cSC4City* city = HostCity();
        x = city ? city->SizeX() : 0.0f;   // city vslots 0x164 / 0x168 (i386): the city's size in metres
        z = city ? city->SizeZ() : 0.0f;
    }
    // the money cheat's earthquake: disaster layer GetDisasterManager(0x42963812) -> AttemptDisasterStart(x, z)
    bool SpawnDisasterAt(int x, int z) override { return NativeDisasterManagerStart(kEarthquakeManager, true, x, z); }
    bool HasDisasterLayer() override { return NativeDisasterManagerStart(kEarthquakeManager, false, 0, 0); }
    void ShowBudgetDialog(bool expense) override { sc4::SC4ShowBudgetWindow(expense); }
};

struct BudgetEnvironment final : sc4::IBudgetSimEnvironment {
    void SimulatorDate(int& year, int& month) override {
        year = month = 0;
        if (sc4::cSC4Simulator* sim = Simulator()) sim->GetSimDate(&year, &month, nullptr, nullptr, nullptr);
    }
    std::int64_t OrdinanceMonthlyIncome() override {
        auto* o = Component<sc4::cSC4OrdinanceSimulator>(CityComponent::OrdinanceSimulator, sc4::kGZCLSID_cSC4OrdinanceSimulator);
        return o ? o->GetOrdinanceMonthlyIncome() : 0;
    }
    std::int64_t OrdinanceMonthlyExpense() override {
        auto* o = Component<sc4::cSC4OrdinanceSimulator>(CityComponent::OrdinanceSimulator, sc4::kGZCLSID_cSC4OrdinanceSimulator);
        return o ? o->GetOrdinanceMonthlyExpense() : 0;
    }
    std::int64_t NeighborsIncome() override {
        auto* n = Component<sc4::cSC4NeighborsSimulator>(CityComponent::NeighborsSimulator, sc4::kGZCLSID_cSC4NeighborsSimulator);
        return n ? n->GetTotalMonthlyNeighborDealIncome() : 0;
    }
    std::int64_t NeighborsExpense() override {
        auto* n = Component<sc4::cSC4NeighborsSimulator>(CityComponent::NeighborsSimulator, sc4::kGZCLSID_cSC4NeighborsSimulator);
        return n ? n->GetTotalMonthlyNeighborDealExpense() : 0;
    }
    int DifficultyLevel() override {
        sc4::cSC4City* city = HostCity();
        return city ? static_cast<int>(city->GetDifficultyLevel()) : 0;
    }
    // ComputeTax's lot walk (budget.md §5.2, i386 0x00691e20): the lot manager's list in its order; a lot with a building in the
    // livable state whose purpose and lot wealth have a tax group gives its size, the land value at its origin cell, the building's
    // value (0xe91a0b5f) and building wealth minus lot wealth.
    void ForEachTaxableLot(const std::function<void(const sc4::LotTaxInfo&)>& visit) override {
        static constexpr int kTaxType[9][4] = {{-1, -1, -1, -1}, {-1, 0, 1, 2}, {-1, 3, 4, 5}, {-1, -1, 6, 7}, {-1, 3, 4, 5},
                                               {-1, 8, 8, 8},    {-1, 9, 9, 9}, {-1, 10, 10, 10}, {-1, 11, 11, 11}};
        auto* lots = Component<sc4::cSC4ZoneDeveloper>(CityComponent::ZoneDeveloper, sc4::cSC4ZoneDeveloper::kZoneDeveloperClassId);
        if (!lots) return;
        auto* landValue = Component<sc4::cSC4LandValueSimulator>(CityComponent::LandValueSimulator, sc4::kGZCLSID_cSC4LandValueSimulator);
        static const bool trace = std::getenv("SC4_TAXDEBUG") != nullptr;
        int counts[5] = {};   // lots, with building, livable, building view, taxed
        for (sc4::cSC4Lot* lot : lots->Lots()) {
            ++counts[0];
            cIGZUnknown* object = lot ? lot->GetBuilding() : nullptr;
            counts[1] += object != nullptr;
            if (object && lot->IsInLivableState()) ++counts[2];
            if (!object || !lot->IsInLivableState()) continue;
            void* raw = nullptr;
            if (!object->QueryInterface(sc4::kGZIID_cISC4BuildingOccupant, &raw) || !raw) continue;
            ++counts[3];
            auto* building = static_cast<sc4::cISC4BuildingOccupant*>(raw);
            const sc4::BuildingProfile& profile = building->GetBuildingProfile();
            const std::uint32_t lotWealth = lot->GetOccupantWealth();
            sc4::LotTaxInfo info;
            if (profile.purpose < 9 && lotWealth < 4) info.taxType = kTaxType[profile.purpose][lotWealth];
            if (info.taxType >= 0) {
                std::uint8_t sizeX = 0, sizeZ = 0;
                lot->GetSize(sizeX, sizeZ);
                info.lotSizeX = sizeX;
                info.lotSizeZ = sizeZ;
                int x = 0, z = 0;
                lot->GetLocation(x, z);
                info.landValue = landValue ? landValue->GetLandValue(x, z) : 0;
                if (sc4::cISC4Occupant* occupant = building->AsOccupant())
                    sc4::cSCPropertyHelp::GetPropertyValue(occupant->AsPropertyHolder(), 0xe91a0b5f, info.assessedValue);
                info.wealthDelta = int(profile.wealth) - int(lotWealth);
                ++counts[4];
                visit(info);
            }
            building->Release();
        }
        if (trace)
            std::fprintf(stderr, "tax: lots %d with building %d livable %d building view %d taxed %d\n", counts[0], counts[1], counts[2], counts[3],
                         counts[4]);
    }
    void PostMessage(std::uint32_t type, std::uint32_t a, std::int64_t b, std::int64_t c) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetData1(a);
        message->SetData2(static_cast<std::uint64_t>(b));
        message->SetData3(static_cast<std::uint64_t>(c));
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    void AddHistory(std::uint32_t id, std::int64_t value) override { if (auto* h = History()) h->RecordHistoryData(id, static_cast<int>(value)); }
    void PostBudgetMessage(std::uint32_t type, cSC4DepartmentBudget* department, std::uint32_t id, std::uint32_t extra) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetVoid1(department);
        message->SetData2(id);
        message->SetData3(extra);
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    // Windows 0x006ab940 (cSC4DepartmentBudget::SetLocalFundingPercent): a funded object that is an occupant (interface
    // 0x26bb767e) goes out as the payload of message 0x6a5fd3fd; the animation coordinator re-evaluates its lot's cells.
    void NotifyLocalFundingChanged(sc4::cISCPropertyHolder* holder) override {
        void* occupant = nullptr;
        if (!holder || !SL::spMS2 || !holder->QueryInterface(0x26bb767e, &occupant) || !occupant) return;
        auto* unknown = static_cast<cIGZUnknown*>(occupant);
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(sc4::kBudgetMessageLocalFundingChanged);
        message->SetIGZUnknown(unknown);
        SL::spMS2->MessagePost(message, false);
        message->Release();
        unknown->Release();
    }
    std::string LoadLocalizedString(std::uint32_t group, std::uint32_t instance) override {
        cRZString text;
        return native::LoadLocalizedString(group, instance, text) ? std::string(text.ToChar()) : std::string();
    }
    std::string BuildingName(std::uint32_t type) override {   // the building development simulator's localized name
        sc4::IBuildingDevelopmentHost* types = sc4::BuildingDevelopment();
        return types ? std::string(types->BuildingName(type).ToChar()) : std::string();
    }
};

// The history warehouse's calendar and agent registration (the original asks the simulator directly): without it every
// point it stores lands on day 0.
class HistoryEnvironment final : public sc4::IHistoryEnvironment {
public:
    std::uint32_t SimDayNumber() override { sc4::cSC4Simulator* sim = Simulator(); return sim ? sim->GetSimDateNumber() : 0; }
    void SimYearMonth(int& year, int& month) override {
        year = month = 0;
        if (sc4::cSC4Simulator* sim = Simulator()) sim->GetSimDate(&year, &month, nullptr, nullptr, nullptr);
    }
    void AddAgent(cIGZMessageTarget2* target, int period, const char* name, std::uint32_t flags) override { AddCitySimulatorAgent(target, period, name, flags); }
    void RemoveAgent(cIGZMessageTarget2* target) override { RemoveCitySimulatorAgent(target); }
};

// The old income / expense dialogs' host (cSC4BudgetUIIncomeWinProc / cSC4BudgetUIExpenseWinProc, i386 0x001aa526 / 0x001ab24c):
// the city's budget simulator, the ordinance simulator's monthly figures and the message server. The original reaches these
// dialogs only from their own buttons (ShowBudgetWindow, i386 0x0018d1ec, runs on message 0x29222f02 that only they send).
struct BudgetDialogHost final : sc4::IBudgetDialogHost {
    sc4::cSC4BudgetSimulator* Budget() override { return Component<sc4::cSC4BudgetSimulator>(CityComponent::BudgetSimulator, sc4::kGZCLSID_cSC4BudgetSimulator); }
    std::int64_t OrdinanceMonthlyExpense() override { auto* o = Ordinances(); return o ? o->GetOrdinanceMonthlyExpense() : 0; }
    std::int64_t OrdinanceMonthlyIncome() override { auto* o = Ordinances(); return o ? o->GetOrdinanceMonthlyIncome() : 0; }
    bool HasOrdinanceSimulator() override { return Ordinances() != nullptr; }
    void Announce(std::uint32_t type, std::uint32_t data) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetData1(data);
        SL::spMS2->MessageSend(message);
        message->Release();
    }
private:
    static sc4::cSC4OrdinanceSimulator* Ordinances() {
        return Component<sc4::cSC4OrdinanceSimulator>(CityComponent::OrdinanceSimulator, sc4::kGZCLSID_cSC4OrdinanceSimulator);
    }
};

}  // namespace


void InstallBudgetSimHosts() {
    sc4::SetBudgetHost(&g_loadBudgetHost);
    static HistoryEnvironment history;
    sc4::SetHistoryEnvironment(&history);
    static BudgetServices services;
    static BudgetEnvironment environment;
    cSC4BudgetSimulator::SetServices(&services);
    cSC4BudgetSimulator::SetEnvironment(&environment);
    static BudgetDialogHost dialogs;
    sc4::SetBudgetDialogHost(&dialogs);
}

}  // namespace native
