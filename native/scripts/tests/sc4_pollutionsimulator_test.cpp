#include <cmath>
#include <cstdio>
#include <string>
#include <unistd.h>

#include "gz/cIGZPersistDBSerialRecord.h"
#include "rz/cRZString.h"
#include "sc4/CommonIIDs.h"
#include "sc4/DBSegment.h"
#include "sc4/Exemplar.h"
#include "sc4/PollutionSimulator.h"
#include "sc4/cSC4SimGrid.h"
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;
namespace {
class City final : public ISimGridCity {
public:
    std::int32_t CitySizeXInCells() const override { return 64; }
    std::int32_t CitySizeZInCells() const override { return 64; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }
};
class Occupant final : public IPollutionOccupant {
public:
    cSCPropertyHolder holder;
    bool powered = true;
    cISCPropertyHolder* PropertyHolder() override { return &holder; }
    void Position(float p[3]) override { p[0] = p[1] = p[2] = 0; }
    cIGZUnknown* object = nullptr;
    cIGZUnknown* Object() override { return object; }
};
// A building as the city record references it (a test class): one marker word.
constexpr std::uint32_t kTestOccupantClass = 0x7e570001;
struct OccupantObject final : cIGZSerializable {
    std::uint32_t refs = 0, marker = 0;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZSerializable) { *out = static_cast<cIGZSerializable*>(this); AddRef(); return true; }
        *out = nullptr;
        return false;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (--refs == 0) { delete this; return 0; } return refs; }
    bool Write(cIGZOStream& s) const override { s.SetUint32(marker); return !s.GetError(); }
    bool Read(cIGZIStream& s) override { s.GetUint32(marker); return !s.GetError(); }
    std::uint32_t GetGZCLSID() const override { return kTestOccupantClass; }
};
struct RecordFactory final : ISerializableFactory {
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        if (classId == 0x49b9e605) {
            auto* g = new cSC4SimGrid<std::int16_t>();
            g->AddRef();
            return static_cast<cIGZSerializable*>(g);
        }
        if (classId == kTestOccupantClass) {
            auto* o = new OccupantObject();
            o->AddRef();
            return o;
        }
        return nullptr;
    }
};
cSC4DBSegment* OpenSegment(const std::string& path, bool write) {
    cSC4DBSegment* seg = new cSC4DBSegment();
    seg->AddRef();
    seg->Init();
    cRZString p(path.c_str());
    seg->SetPath(p);
    if (!(write ? seg->Open(false, true) : seg->Open(true, false))) { seg->Release(); return nullptr; }
    return seg;
}
std::vector<std::uint8_t> RecordBytes(cSC4DBSegment* seg, const cGZPersistResourceKey& key) {
    std::vector<std::uint8_t> out;
    cISC4DBSegmentIStream* is = nullptr;
    if (!seg->OpenIStream(key, &is)) return out;
    out.resize(is->GetRecord()->GetSize());
    for (std::uint8_t& b : out) is->GetUint8(b);
    seg->CloseIStream(is);
    is->Release();
    return out;
}
// The record with its object ids zeroed (the serializer numbers the objects per save): the eight grids, then the four lists.
std::vector<std::uint8_t> WithoutObjectIds(std::vector<std::uint8_t> bytes) {
    auto zero = [&](std::size_t at) { for (std::size_t i = at; i < at + 4 && i < bytes.size(); ++i) bytes[i] = 0; };   // 32-bit ids
    auto u32 = [&](std::size_t at) {
        std::uint32_t v = 0;
        for (int i = 3; i >= 0; --i) v = (v << 8) | (at + i < bytes.size() ? bytes[at + i] : 0);
        return v;
    };
    std::size_t at = 2;
    for (int grid = 0; grid < 8; ++grid, at += 8) zero(at);   // id + class
    at += 8;                                                       // the next cell
    for (int list = 0; list < 4; ++list) {
        const std::uint32_t n = u32(at);
        at += 4;
        for (std::uint32_t i = 0; i < n && at < bytes.size(); ++i, at += 8) zero(at);
    }
    return bytes;
}
using TestOccupant = Occupant;
class Host final : public IPollutionHost {
public:
    bool poweredOccupants = true;
    float funding = 0.5f, slots = 2.0f;
    int low = 0, high = 100, load = 5;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> messages;
    std::vector<std::pair<std::uint32_t, std::int64_t>> history;
    bool OccupantPowered(IPollutionOccupant*) override { return poweredOccupants; }
    float SanitationFunding() override { return funding; }
    float RecyclingCapacitySlots() override { return slots; }
    void LandfillRange(int& l, int& h) override { l = low; h = high; }
    int LandfillTransportLoad() override { return load; }
    void PostMessage(std::uint32_t m, std::uint32_t a) override { messages.push_back({m, a}); }
    void AddHistory(std::uint32_t id, std::int64_t v) override { history.push_back({id, v}); }
    void AddAgent(cIGZMessageTarget2*, int, const char*, std::uint32_t) override {}
    void RemoveAgent(cIGZMessageTarget2*) override {}
    void AddNotification(cIGZMessageTarget2*, std::uint32_t) override {}
    void RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override {}
    const cISCPropertyHolder* exemplar = nullptr;
    std::vector<cISC4PropRequester*> requesters;
    const cISCPropertyHolder* SimulatorExemplar() override { return exemplar; }
    void AddPropRequester(cISC4PropRequester* requester) override { requesters.push_back(requester); }
    void CreateHistory(std::uint32_t, std::uint32_t) override {}
    float OrdinanceFactor(std::uint32_t, std::uint32_t) override { return 0.0f; }
    int ZoneTypeAt(int, int) override { return 0; }
    std::uint8_t TrafficAirAt(int, int) override { return 0; }
    void GarbageDeals(std::uint32_t, std::vector<IPollutionDeal*>&) override {}
    void SetSanitationLineItemCost(int, std::int64_t) override {}
    bool footprintOk = false;
    PollutionOccupantFootprint footprint;
    bool OccupantFootprint(void*, PollutionOccupantFootprint& out) override { if (footprintOk) out = footprint; return footprintOk; }
    int sanitationDepartments = 0;
    void EnsureSanitationDepartment() override { ++sanitationDepartments; }
    std::vector<std::pair<cISCPropertyHolder*, bool>> booked;
    void BookSanitationBuilding(cISCPropertyHolder* holder, bool added) override { booked.push_back({holder, added}); }
    int dealRefreshes = 0;
    void RefreshNeighborDeals() override { ++dealRefreshes; }
    // A record's plant reference: with nameObjects the host names every object (as the one adapter `named`).
    bool nameObjects = false;
    TestOccupant named;
    IPollutionOccupant* Occupant(cIGZUnknown* object) override {
        if (!nameObjects) return nullptr;
        named.object = object;
        return &named;
    }
};
}  // namespace

int main() {
    City city;
    SetSimGridCity(&city);
    Host host;
    cSC4PollutionSimulator sim(&host);
    sim.CreateGrids();
    sim.ReadSimulatorTunableValues(nullptr);
    CHECK(sim.Tunables().airThreshold == 16000 && sim.Tunables().landfillTileCapacity == 0x7fff);
    CHECK(sim.GetGZCLSID() == 0x8990c065 && sim.GetRequesterSatisfactionId() == 0xe9a4300b);

    // grids
    sim.SetAirValue(10, 12, 20000);
    int v = 0;
    sim.GetAirValue(10, 12, v);
    CHECK(v == 20000 && sim.IsAirPolluted(10, 12) && !sim.IsAirPolluted(40, 40));
    sim.SetWaterValue(4, 4, 100);
    CHECK(!sim.IsWaterPolluted(4, 4));
    sim.SetGarbageValue(6, 6, 17000);
    CHECK(sim.IsGarbageAccumulated(6, 6));
    sim.SetIsActiveLandfill(6, 6, true, 0xe);                      // quirk: writes tract (6,6) directly
    CHECK(sim.activeLandfillCount_ == 1);
    sim.SetIsActiveLandfill(6, 6, true, 0x3);                      // not a landfill zone: ignored
    CHECK(sim.activeLandfillCount_ == 1);
    sim.SetIsRadioactive(2, 2, true);
    CHECK(sim.IsRadioactive(2, 2) && !sim.IsRadioactive(30, 30));
    CHECK(sim.dirtyAir && sim.dirtyRadiation);

    // garbage supply never goes negative
    sim.AddToGarbageSupply(50);
    sim.AddToGarbageSupply(-80);
    CHECK(sim.GetGarbageSupply() == 0);
    sim.AddToGarbageSupply(30);
    CHECK(sim.GetGarbageSupply() == 30);

    // occupant helpers
    Occupant incinerator;
    cSCPropertyHelp::SetPropertyValue(&incinerator.holder, kPollutionOccIncinerator, std::uint32_t{1000});
    cSCPropertyHelp::SetPropertyValue(&incinerator.holder, kPollutionOccIncineratorUsed, std::uint32_t{250});
    sim.SetEfficiency(0.5f);
    std::uint32_t out = 0;
    sim.GetIncineratorCurrentCapacity(&incinerator, out);
    CHECK(out == 500);
    sim.GetIncineratorUsedCapacity(&incinerator, out);
    CHECK(out == 250);
    CHECK(sim.GetUnusedCapacity(kPollutionOccIncinerator, kPollutionOccIncineratorUsed, &incinerator, out) && out == 250);
    host.poweredOccupants = false;
    sim.GetIncineratorCurrentCapacity(&incinerator, out);
    CHECK(out == 0);
    host.poweredOccupants = true;
    // age curve scales current capacity
    cSCPropertyHelp::SetPropertyValue(&incinerator.holder, kPollutionOccAgeCurve, std::vector<float>{0, 1.0f, 10, 0.0f});
    cSCPropertyHelp::SetPropertyValue(&incinerator.holder, kPollutionOccAge, 5.0f);
    sim.GetIncineratorCurrentCapacity(&incinerator, out);
    CHECK(out == 250);
    float cond = 0;
    CHECK(sim.GetCurrentOccupantCondition(&incinerator, cond) && std::fabs(cond - 0.5f) < 1e-6f);
    float eff = 0;
    CHECK(sim.GetCurrentOccupantEfficiency(&incinerator, eff) && std::fabs(eff - 0.25f) < 1e-6f);
    host.poweredOccupants = false;
    CHECK(!sim.GetCurrentOccupantEfficiency(&incinerator, eff) && eff == 0.0f);
    host.poweredOccupants = true;
    CHECK(std::list<IPollutionOccupant*>().empty());
    CHECK(sim.AddOrRemoveOccupant(sim.IncineratorList(), &incinerator, true) && sim.IncineratorList().size() == 1);
    CHECK(sim.AddOrRemoveOccupant(sim.IncineratorList(), &incinerator, false) && sim.IncineratorList().empty());
    CHECK(!sim.AddOrRemoveOccupant(sim.IncineratorList(), &incinerator, false));

    // eatGarbage priority chain
    sim.SetEfficiency(1.0f);
    sim.recyclingAllowance_ = 10;
    std::uint32_t wte = 30, incin = 20;
    float eaten = sim.eatGarbage(8.0f, incin, wte);
    CHECK(eaten == 8.0f && sim.recycledThisMonth_ == 8 && wte == 30 && incin == 20);
    eaten = sim.eatGarbage(10.0f, incin, wte);                    // 2 recycled, 8 to waste-to-energy (burnt first)
    CHECK(eaten == 10.0f && sim.recycledThisMonth_ == 10 && wte == 22 && incin == 20);
    CHECK(sim.wasteToEnergyThisMonth_ == 8 && sim.incineratedThisMonth_ == 0);
    eaten = sim.eatGarbage(5.0f, incin, wte);                     // waste-to-energy still has room
    CHECK(wte == 17 && incin == 20 && sim.wasteToEnergyThisMonth_ == 13);
    {
        // a fraction costs its whole part: 3.7 takes 3 of the room, 0.75 none
        const auto burnt = sim.wasteToEnergyThisMonth_;
        std::uint32_t room = 50, other = 0;
        CHECK(sim.eatGarbage(3.7f, other, room) == 3.7f && room == 47);
        CHECK(sim.eatGarbage(0.75f, other, room) == 0.75f && room == 47);
        sim.wasteToEnergyThisMonth_ = burnt;
    }
    eaten = sim.eatGarbage(100.0f, incin, wte);                   // budget 17 <= 100: emptied, quirk
    CHECK(wte == 0 && sim.wasteToEnergyThisMonth_ == 13);
    CHECK(incin == 0 && sim.incineratedThisMonth_ == 0);           // 20 <= 100: emptied by the same quirk
    // remaining goes to landfill transport (curve empty -> 0), then abduction
    CHECK(eaten == 100.0f);                                        // whole request goes to abduction (allowance 5000)
    CHECK(sim.abductedThisMonth_ == 100);
    CHECK(sim.eatGarbage(0.0f, wte, incin) == 0.0f);

    // recycling effect
    // weights come from the current recycling capacity (max % x funding x age, x 0.01), not the efficiency
    Occupant r1, r2, r3;
    cSCPropertyHelp::SetPropertyValue(&r1.holder, kPollutionOccRecyclingFactor, 1.0f);
    cSCPropertyHelp::SetPropertyValue(&r2.holder, kPollutionOccRecyclingFactor, 1.0f);
    cSCPropertyHelp::SetPropertyValue(&r3.holder, kPollutionOccRecyclingFactor, 1.0f);
    cSCPropertyHelp::SetPropertyValue(&r1.holder, kPollutionOccRecyclingMax, std::uint32_t{20});
    cSCPropertyHelp::SetPropertyValue(&r2.holder, kPollutionOccRecyclingMax, std::uint32_t{40});
    cSCPropertyHelp::SetPropertyValue(&r2.holder, kPollutionOccAgeCurve, std::vector<float>{0, 0.25f, 10, 0.25f});
    sim.RecyclingList().push_back(&r2);
    sim.RecyclingList().push_back(&r3);                            // no recycling percentage: left out
    sim.RecyclingList().push_back(&r1);
    sim.recyclingCenterCountSnapshot = 3;
    sim.SetEfficiency(1.0f);
    host.slots = 1.0f;
    sim.CalculateRecyclingCenterEffect();
    // r1 0.20 sorts before r2 0.10; one slot: only r1 counts
    CHECK(sim.RecyclingList().size() == 2 && sim.RecyclingList().front() == &r1 && sim.RecyclingList().back() == &r2);
    CHECK(std::fabs(sim.GetRecyclingCenterEffect() - 0.20f) < 1e-6f);
    host.slots = 4.0f;
    sim.CalculateRecyclingCenterEffect();
    CHECK(std::fabs(sim.GetRecyclingCenterEffect() - 0.30f / 4.0f) < 1e-6f);
    host.poweredOccupants = false;                                 // no power: capacity 0, the centres stay listed
    sim.CalculateRecyclingCenterEffect();
    CHECK(sim.RecyclingList().size() == 2 && sim.GetRecyclingCenterEffect() == 0.0f);
    host.poweredOccupants = true;
    sim.CalculateRecyclingCenterEffect();
    CHECK(sim.RecyclingList().size() == 2 && std::fabs(sim.GetRecyclingCenterEffect() - 0.30f / 4.0f) < 1e-6f);
    host.slots = 2.0f;
    // end of cycle
    sim.airSum = 400; sim.waterSum = 200; sim.cellCount = 4; sim.radiationCount = 1;
    sim.SetTotalGarbageUncollected(40);
    sim.FundingEfficiencyCurve().SetResponseCurveData(std::vector<float>{0, 0, 100, 100}.data(), 4);
    host.messages.clear();
    host.history.clear();
    sim.EndOfCycle();
    CHECK(sim.GetAverageAirValue() == 100 && sim.GetAverageWaterValue() == 50 && sim.GetAverageGarbageValue() == 10);
    CHECK(sim.IsGarbageUncollected());
    CHECK(host.history.size() == 5 && host.history[4].second == 25 + 100);
    CHECK(std::fabs(sim.GetEfficiency() - 0.5f) < 1e-5f);
    CHECK(!sim.dirtyAir && host.messages.size() >= 3);
    {   // small accessors
        sim.worstAir = {3, 4, 500}; sim.worstWater = {5, 6, -7}; sim.worstGarbage = {65535, 1, 9};
        int x = 0, z = 0, value = 0;
        sim.GetWorstAirTract(x, z, value);       CHECK(x == 3 && z == 4 && value == 500);
        sim.GetWorstWaterTract(x, z, value);     CHECK(x == 5 && z == 6 && value == -7);
        sim.GetWorstGarbageTract(x, z, value);   CHECK(x == 65535 && z == 1 && value == 9);
        CHECK(sim.GetLandfillTileCapacity() == 0x7fff);
        sim.IncineratorList().clear(); sim.WasteToEnergyList().clear(); sim.RecyclingList().clear();
        IPollutionOccupant* a = &incinerator;
        sim.IncineratorList().push_back(a);
        sim.WasteToEnergyList().push_back(a);
        sim.RecyclingList().push_back(a);
        sim.RecyclingList().push_back(a);
        std::list<IPollutionOccupant*> out;
        sim.GetGarbageBuildings(out);
        CHECK(out.size() == 4);
        sim.IncineratorList().clear(); sim.WasteToEnergyList().clear(); sim.RecyclingList().clear();
    }
    {   // the monthly pass ends by marking the neighbor deals dirty, once
        host.dealRefreshes = 0;
        sim.DoMonthlySimulation();
        CHECK(host.dealRefreshes == 1);
    }
    {   // month end: waste-to-energy garbage is last month's "converted", incinerator garbage its "incinerated"
        sim.recyclingAllowance_ = 0;
        std::uint32_t incin = 50, wte = 50;
        CHECK(sim.eatGarbage(10.0f, incin, wte) == 10.0f && wte == 40 && incin == 50);
        sim.incineratedThisMonth_ = 3;
        host.history.clear();
        sim.DoMonthlySimulation();
        CHECK(sim.GetGarbageConvertedToEnergyPrevMonth() == 10 && sim.GetGarbageIncineratedPrevMonth() == 3);
        std::int64_t incinerated = -1, converted = -1;
        for (const auto& [id, value] : host.history) {
            if (id == 0xea110197) incinerated = value;
            if (id == 0xea1101a1) converted = value;
        }
        CHECK(incinerated == 3 && converted == 10);
    }
    {   // occupant passes
        struct Lot final : IPollutionLot { std::uint32_t state = 0; void SetState(std::uint32_t v) override { state = v; } };
        struct Department final : IPollutionDepartment { std::int64_t added = 0; void AddCost(std::int64_t d) override { added += d; } };
        struct Services final : IPollutionServices {
            Lot lot; Department department; std::int64_t booked = 100; std::int64_t setCost = -1; std::int32_t setId = -1; bool found = true;
            IPollutionLot* LotAtPosition(const float*) override { return &lot; }
            bool FindBudgetLineItem(cISCPropertyHolder*, std::uint32_t id, PollutionBudgetRecord& r) override {
                if (id != 0xca58edc7 || !found) return false;
                r.cost = booked; r.id = 77; return true;
            }
            IPollutionDepartment* DepartmentFor(const PollutionBudgetRecord&) override { return &department; }
            void SetBudgetLineItem(cISCPropertyHolder*, std::int32_t id, std::int64_t c) override { setId = id; setCost = c; }
        } services;
        sim.SetServices(&services);
        sim.SetEfficiency(1.0f);

        // used capacity is spread over the list; an occupant with little room passes the rest on
        Occupant a, b;
        for (Occupant* o : {&a, &b}) {
            cSCPropertyHelp::SetPropertyValue(&o->holder, kPollutionOccIncinerator, std::uint32_t{100});
            cSCPropertyHelp::SetPropertyValue(&o->holder, kPollutionOccIncineratorUsed, std::uint32_t{0});
        }
        cSCPropertyHelp::SetPropertyValue(&a.holder, kPollutionOccIncineratorUsed, std::uint32_t{90});     // 10 free
        std::list<IPollutionOccupant*> list{&a, &b};
        std::uint32_t remaining = 60;
        sim.SetOccupantListUsedCapacity(list, kPollutionOccIncinerator, kPollutionOccIncineratorUsed, 1000, remaining, 2);
        std::uint32_t usedA = 0, usedB = 0;
        cSCPropertyHelp::GetPropertyValue(&a.holder, kPollutionOccIncineratorUsed, usedA);
        cSCPropertyHelp::GetPropertyValue(&b.holder, kPollutionOccIncineratorUsed, usedB);
        // a takes its 10 free; the re-spread uses the remaining count *before* a's share is subtracted (60, not 50), so b takes 60
        // and the unsigned remainder wraps: a quirk of the original that is kept
        CHECK(usedA == 100 && usedB == 60 && remaining == 0xfffffff6u);
        std::uint32_t none = 0;
        sim.SetOccupantListUsedCapacity(list, kPollutionOccIncinerator, kPollutionOccIncineratorUsed, 0, none, 2);
        CHECK(none == 0);

        // maintenance: only a changed cost reaches the department
        cSCPropertyHelp::SetPropertyValue(&a.holder, kPollutionOccMaintenanceBase, std::int64_t{250});
        cSCPropertyHelp::SetPropertyValue(&a.holder, kPollutionOccAge, 0.0f);
        cSCPropertyHelp::SetPropertyValue(&a.holder, kPollutionOccMaintenanceCurve, std::vector<float>{0, 1, 100, 1});
        std::list<IPollutionOccupant*> one{&a};
        sim.CalcMaintenanceCosts(one);
        CHECK(services.department.added == 150 && services.setId == 77 && services.setCost == 250);
        services.booked = 250; services.department.added = 0; services.setCost = -1;
        sim.CalcMaintenanceCosts(one);
        CHECK(services.department.added == 0 && services.setCost == -1);

        // ageing: wear x funding curve x load curve moves the age, thresholds change the lot state
        Occupant old;
        cSCPropertyHelp::SetPropertyValue(&old.holder, kPollutionOccAge, 10.0f);
        cSCPropertyHelp::SetPropertyValue(&old.holder, 0xea1cf220, 5.0f);
        cSCPropertyHelp::SetPropertyValue(&old.holder, 0xea1cf221, 12.0f);
        cSCPropertyHelp::SetPropertyValue(&old.holder, 0xea1cf222, 40.0f);
        sim.AgeCurve().SetResponseCurveData(std::vector<float>{0, 1, 100, 1}.data(), 4);
        sim.EfficiencyCurve().SetResponseCurveData(std::vector<float>{0, 1, 100, 1}.data(), 4);
        std::list<IPollutionOccupant*> aging{&old};
        sim.AgeOccupantList(aging, 0, 0);
        float age = 0;
        cSCPropertyHelp::GetPropertyValue(&old.holder, kPollutionOccAge, age);
        CHECK(std::fabs(age - 15.0f) < 1e-5f && services.lot.state == 2);        // past the warning age, below the abandon age
        cSCPropertyHelp::SetPropertyValue(&old.holder, 0xea1cf222, 14.0f);
        sim.AgeOccupantList(aging, 0, 0);
        CHECK(services.lot.state == 4);

        // radiation: adds an area effect to the radiation grid and announces it (the effect refresh after it is in
        // sc4_pollutioneffects)
        host.messages.clear();
        const float where[3] = {64, 0, 64};
        sim.AddRadiationToCity(where, 0.0f, 20.0f);
        CHECK(host.messages.empty());                             // a zero amount does nothing
        sim.AddRadiationToCity(where, 100.0f, 0.0f);
        sim.AddRadiationToCity(where, 100.0f, 20.0f);
        CHECK(host.messages.size() == 1 && host.messages[0].first == 0xda6dd35d);
        CHECK(sim.IsRadioactive(8, 8));
        sim.SetServices(nullptr);
    }
    // the prop requester (+8, iid 0x89c498be): a new city joins the prop developer once; the interface reads the
    // garbage grid over the rectangle it is given (inclusive), through the prop request curve
    {
        cSCPropertyHolder exemplar;
        cSCPropertyHelp::SetPropertyValue(&exemplar, 0x69a437f6, std::vector<float>{0.0f, 0.0f, 1.0f, 100.0f});
        Host h2;
        h2.exemplar = &exemplar;
        auto* fresh = new cSC4PollutionSimulator(&h2);
        fresh->AddRef();
        CHECK(fresh->Init());
        CHECK(h2.requesters.size() == 1 && h2.requesters[0] == static_cast<cISC4PropRequester*>(fresh));
        CHECK(fresh->Init() && h2.requesters.size() == 1);
        CHECK(h2.sanitationDepartments == 1);   // Init asks for the sanitation department once
        // a sanitation building added and removed books its maintenance through the budget (spec 4.2.4); an exempt one does not
        Occupant building;
        cSCPropertyHolder buildingProps;
        h2.footprintOk = true;
        h2.footprint.occupant = &building;
        h2.footprint.holder = &buildingProps;
        int token = 0;
        fresh->DoOccupantChanged(&token, true);
        fresh->DoOccupantChanged(&token, false);
        CHECK(h2.booked.size() == 2 && h2.booked[0].first == &buildingProps && h2.booked[0].second && !h2.booked[1].second);
        cSCPropertyHelp::SetPropertyValue(&buildingProps, 0x029244db, true);
        fresh->DoOccupantChanged(&token, true);
        CHECK(h2.booked.size() == 2);
        // without radius property 0x68ee9764 the radii default to {2.5, 1.5, 0.5, 4} (Windows 0x006e48a8), so the air value
        // reaches the building's own tract (the Mac build's zero radii skipped the spread)
        {
            Occupant smoker;
            cSCPropertyHolder smokerProps;
            cSCPropertyHelp::SetPropertyValue(&smokerProps, 0x27812851, std::vector<std::uint32_t>{100, 0, 0, 0});
            h2.footprint.occupant = &smoker;
            h2.footprint.holder = &smokerProps;
            h2.footprint.cellX0 = h2.footprint.cellX1 = 20;
            h2.footprint.cellZ0 = h2.footprint.cellZ1 = 20;
            const int before = fresh->ValueGridForTest(0)->GetTractValue(0, 0);   // the building stands at position 0
            fresh->DoOccupantChanged(&token, true);
            CHECK(fresh->ValueGridForTest(0)->GetTractValue(0, 0) > before);
            fresh->DoOccupantChanged(&token, false);
            h2.footprint.occupant = &building;
            h2.footprint.holder = &buildingProps;
        }
        // a waste-to-energy plant gets its own output (0 until month end) and its own month-end rating; the building exemplar
        // it inherits from keeps the nominal value (GOG 0x006e4680, 0x006e3f50: AddProperty looks only at the plant's own list)
        {
            struct Inheriting final : cSCPropertyHolder {
                const cSCPropertyHolder* parent = nullptr;
                bool HasProperty(std::uint32_t id) const override { return cSCPropertyHolder::HasProperty(id) || parent->HasProperty(id); }
                cISCProperty* GetProperty(std::uint32_t id) const override {
                    cISCProperty* own = cSCPropertyHolder::GetProperty(id);
                    return own ? own : parent->GetProperty(id);
                }
                using cSCPropertyHolder::GetProperty;
            };
            cSCPropertyHolder exemplarProps;
            cSCPropertyHelp::SetPropertyValue(&exemplarProps, kPollutionOccWasteToEnergy, std::uint32_t{50000});
            cSCPropertyHelp::SetPropertyValue(&exemplarProps, kPollutionOccWasteToEnergyProduced, std::uint32_t{5000});
            Inheriting plantProps;
            plantProps.parent = &exemplarProps;
            struct Plant final : IPollutionOccupant {
                cISCPropertyHolder* props = nullptr;
                cISCPropertyHolder* PropertyHolder() override { return props; }
                void Position(float p[3]) override { p[0] = p[1] = p[2] = 0; }
                cIGZUnknown* Object() override { return nullptr; }
            } plant;
            plant.props = &plantProps;
            h2.footprint.occupant = &plant;
            h2.footprint.holder = &plantProps;
            fresh->DoOccupantChanged(&token, true);
            std::uint32_t value = 99;
            CHECK(plantProps.cSCPropertyHolder::HasProperty(kPollutionOccWasteToEnergyProduced));
            CHECK(cSCPropertyHelp::GetPropertyValue(&plantProps, kPollutionOccWasteToEnergyProduced, value) && value == 0);
            CHECK(cSCPropertyHelp::GetPropertyValue(&plantProps, kPollutionOccWasteToEnergyRate, value) && value == 5000);
            CHECK(cSCPropertyHelp::GetPropertyValue(&exemplarProps, kPollutionOccWasteToEnergyProduced, value) && value == 5000);
            CHECK(!exemplarProps.HasProperty(kPollutionOccWasteToEnergyRate));
            // 20,140 units converted: 20140 * 5000 / 50000 = 2014 on the plant, the exemplar still says 5000
            plantProps.AddProperty(kPollutionOccWasteToEnergyUsed, std::uint32_t{20140}, false);
            fresh->ComputeWasteToEnergyListCurrentCapacity();
            CHECK(cSCPropertyHelp::GetPropertyValue(&plantProps, kPollutionOccWasteToEnergyProduced, value) && value == 2014);
            CHECK(cSCPropertyHelp::GetPropertyValue(&exemplarProps, kPollutionOccWasteToEnergyProduced, value) && value == 5000);
            fresh->DoOccupantChanged(&token, false);
            h2.footprint.occupant = &building;
            h2.footprint.holder = &buildingProps;
        }
        // the lists hold their plants (Windows 0x006e45f0), and a demolished one is let go. Port: also one whose exemplar no longer
        // says what it was built as (the original keeps it listed, and saves it)
        {
            auto* object = new OccupantObject();
            object->AddRef();
            Occupant plant;
            plant.object = object;
            cSCPropertyHolder plantProps, changed;
            cSCPropertyHelp::SetPropertyValue(&plantProps, kPollutionOccIncinerator, std::uint32_t{100});
            h2.footprint.occupant = &plant;
            h2.footprint.holder = &plantProps;
            const std::size_t before = fresh->IncineratorList().size();
            fresh->DoOccupantChanged(&token, true);
            CHECK(object->refs == 2 && fresh->IncineratorList().size() == before + 1);
            h2.footprint.holder = &changed;
            fresh->DoOccupantChanged(&token, false);
            CHECK(object->refs == 1 && fresh->IncineratorList().size() == before);
            h2.footprint.holder = &plantProps;
            fresh->DoOccupantChanged(&token, true);
            CHECK(object->refs == 2 && fresh->IncineratorList().size() == before + 1);
            fresh->DoOccupantChanged(&token, false);
            CHECK(object->refs == 1 && fresh->IncineratorList().size() == before);
            object->Release();
            h2.footprint.occupant = &building;
            h2.footprint.holder = &buildingProps;
        }
        h2.footprintOk = false;
        void* raw = nullptr;
        CHECK(fresh->QueryInterface(kGZIID_cISC4PropRequester, &raw) && raw == static_cast<cISC4PropRequester*>(fresh));
        auto* view = static_cast<cISC4PropRequester*>(raw);
        fresh->SetGarbageValue(9, 9, 30000);
        const std::int32_t hit[4] = {8, 8, 9, 9}, miss[4] = {0, 0, 7, 7}, edge[4] = {6, 6, 9, 9};
        CHECK(view->GetRequestedShare(hit) == fresh->GetRequestedShare(8, 8, 9, 9) && view->GetRequestedShare(hit) > 0);
        CHECK(view->GetRequestedShare(miss) == 0);
        CHECK(view->GetRequestedShare(edge) == fresh->GetRequestedShare(6, 6, 9, 9) && view->GetRequestedShare(edge) < view->GetRequestedShare(hit));
        CHECK(!view->UsesCustomPropSelector() && view->SelectProp({1, 2}, 0, 0) == 0 && view->GetRequesterSatisfactionId() == 0xe9a4300b);
        view->Release();
        fresh->Release();
    }
    // The city-file record of a new city (i386 0x0006e8c8, spec 6): version 4 in the original's layout, read back whole by the city-file
    // reader, and saved again unchanged (but for the serializer's object ids) once it came from a file.
    {
        Host h3;
        RecordFactory factory;
        SetSerializableFactory(&factory);
        cSC4PollutionSimulator fresh(&h3);
        CHECK(fresh.Init());
        fresh.SetAirValue(10, 12, 1234);
        Occupant plant;
        auto* plantObject = new OccupantObject();
        plantObject->AddRef();
        plantObject->marker = 0xfeed;
        plant.object = plantObject;
        Occupant hidden;                                                       // no object: left out of the list
        CHECK(fresh.AddOrRemoveOccupant(fresh.IncineratorList(), &plant, true) && fresh.AddOrRemoveOccupant(fresh.IncineratorList(), &hidden, true));
        const cGZPersistResourceKey key{0x8990c065, 0x40404040, 1};
        const std::string path = "/tmp/sc4_pollution_fresh_" + std::to_string(getpid()) + ".sc4";
        const std::string again = "/tmp/sc4_pollution_resave_" + std::to_string(getpid()) + ".sc4";
        std::vector<std::uint8_t> first, second;
        if (cSC4DBSegment* seg = OpenSegment(path, true)) {
            cISC4DBSegmentOStream* os = nullptr;
            CHECK(seg->OpenOStream(key, &os, true));
            CHECK(fresh.Write(*os));
            CHECK(seg->CloseOStream(os));
            os->Release();
            CHECK(seg->Close());
            seg->Release();
        }
        cSC4PollutionSimulator back(&h3);
        if (cSC4DBSegment* seg = OpenSegment(path, false)) {
            CHECK(seg->LoadClassObjects(0x41));
            first = RecordBytes(seg, key);
            cISC4DBSegmentIStream* is = nullptr;
            CHECK(seg->OpenIStream(key, &is));
            CHECK(back.Read(*is));
            CHECK(!is->GetError() && is->GetRecord()->GetPosition() == is->GetRecord()->GetSize());
            seg->CloseIStream(is);
            is->Release();
            seg->Close();
            seg->Release();
        }
        // 2 + 8 grids x 8 + 8 + lists (4 + 0, 4 + 8, 4 + 0, 4 + 0) + the fixed fields + the iterator + the department (4)
        CHECK(first.size() > 2 + 64 + 8 + 24 && first[0] == 4 && first[1] == 0);
        int value = 0;
        back.GetAirValue(10, 12, value);
        CHECK(value == 1234 && back.GetIncineratorCount() == 0);   // the lists come back as references only
        if (cSC4DBSegment* seg = OpenSegment(again, true)) {
            cISC4DBSegmentOStream* os = nullptr;
            CHECK(seg->OpenOStream(key, &os, true));
            CHECK(back.Write(*os));
            CHECK(seg->CloseOStream(os));
            os->Release();
            seg->Close();
            seg->Release();
        }
        if (cSC4DBSegment* seg = OpenSegment(again, false)) {
            second = RecordBytes(seg, key);
            seg->Close();
            seg->Release();
        }
        CHECK(!first.empty() && WithoutObjectIds(second) == WithoutObjectIds(first));
        // the incinerator list holds the one building that has an object; the department reference is null
        CHECK(first.size() > 2 + 64 + 8 + 4 + 4 + 8 && first[2 + 64 + 8 + 4] == 1);
        bool nullDepartment = true;
        for (std::size_t i = first.size() - 4; i < first.size(); ++i) nullDepartment = nullDepartment && first[i] == 0;
        CHECK(nullDepartment);
        // Init adopts the record's plant references the host can name: the incinerator is a live plant again, and the record is
        // saved unchanged.
        Host h4;
        h4.nameObjects = true;
        cSC4PollutionSimulator adopted(&h4);
        if (cSC4DBSegment* seg = OpenSegment(path, false)) {
            CHECK(seg->LoadClassObjects(0x41));
            cISC4DBSegmentIStream* is = nullptr;
            CHECK(seg->OpenIStream(key, &is));
            CHECK(adopted.Read(*is));
            seg->CloseIStream(is);
            is->Release();
            seg->Close();
            seg->Release();
        }
        CHECK(adopted.GetIncineratorCount() == 0);
        CHECK(adopted.Init());
        CHECK(adopted.GetIncineratorCount() == 1 && adopted.GetWaterTreatmentPlantCount() == 0);
        CHECK(adopted.IncineratorList().size() == 1 && adopted.IncineratorList().front() == &h4.named);
        CHECK(adopted.Init() && adopted.GetIncineratorCount() == 1);            // a second Init adds nothing
        unlink(again.c_str());
        if (cSC4DBSegment* seg = OpenSegment(again, true)) {
            cISC4DBSegmentOStream* os = nullptr;
            CHECK(seg->OpenOStream(key, &os, true));
            CHECK(adopted.Write(*os));
            CHECK(seg->CloseOStream(os));
            os->Release();
            seg->Close();
            seg->Release();
        }
        std::vector<std::uint8_t> third;
        if (cSC4DBSegment* seg = OpenSegment(again, false)) {
            third = RecordBytes(seg, key);
            seg->Close();
            seg->Release();
        }
        CHECK(WithoutObjectIds(third) == WithoutObjectIds(first));
        unlink(path.c_str());
        unlink(again.c_str());
        SetSerializableFactory(nullptr);
        fresh.Shutdown();
        back.Shutdown();
        // the plant is demolished, and its exemplar (a plugin changed since) does not say what it was: it leaves its lists all the same,
        // and the count that is saved follows
        cSCPropertyHolder exempt;
        cSCPropertyHelp::SetPropertyValue(&exempt, 0x029244db, true);
        h4.footprintOk = true;
        h4.footprint.holder = &exempt;
        h4.footprint.occupant = &h4.named;
        adopted.RecyclingList().push_back(&h4.named);
        adopted.recyclingCenterCountSnapshot = 1;
        int token = 0;
        adopted.DoOccupantChanged(&token, false);
        CHECK(adopted.GetIncineratorCount() == 0 && adopted.RecyclingList().empty() && adopted.recyclingCenterCountSnapshot == 0);
        adopted.Shutdown();
        plantObject->Release();
    }
    {   // a waste-to-energy plant's rated output (0x27812852) is the plant's own property: placing the plant starts it at 0 on the
        // plant (Mac x86_64 DoOccupantChanged 0x1000985bb), so the month-end rating is saved with the plant, not written into the
        // shared exemplar; a plant without its own property (placed by an older OCB build) gets one at the month end
        struct WtePlant final : IPollutionOccupant {
            cSCExemplarPropertyHolder holder;
            cISCPropertyHolder* PropertyHolder() override { return &holder; }
            void Position(float p[3]) override { p[0] = p[1] = p[2] = 0; }
            cIGZUnknown* Object() override { return nullptr; }
        };
        const auto makeExemplar = [] {   // the plant's exemplar as a load reads it: capacity 50,000, nominal output 5,000
            auto* e = new cSCResExemplar();
            e->AddRef();
            cSCPropertyHelp::SetPropertyValue(e->AsISCPropertyHolder(), kPollutionOccWasteToEnergy, std::uint32_t{50000});
            cSCPropertyHelp::SetPropertyValue(e->AsISCPropertyHolder(), kPollutionOccWasteToEnergyProduced, std::uint32_t{5000});
            return e;
        };
        cSCResExemplar* exemplar = makeExemplar();
        WtePlant plant;
        plant.holder.SetDefaultExemplar(exemplar);
        cSCPropertyHolder simExemplar;
        Host h5;
        h5.exemplar = &simExemplar;
        h5.footprintOk = true;
        h5.footprint.occupant = &plant;
        h5.footprint.holder = &plant.holder;
        cSC4PollutionSimulator wteSim(&h5);
        int token = 0;
        wteSim.DoOccupantChanged(&token, true);
        std::uint32_t atPlacement = 1;   // the original starts a placed plant at 0 until its first month end
        CHECK(cSCPropertyHelp::GetPropertyValue(&plant.holder, kPollutionOccWasteToEnergyProduced, atPlacement) && atPlacement == 0);
        cSCPropertyHelp::SetPropertyValue(&plant.holder, kPollutionOccWasteToEnergyUsed, std::uint32_t{20140});
        wteSim.ComputeWasteToEnergyListCurrentCapacity();
        std::uint32_t produced = 0, nominal = 0;
        CHECK(cSCPropertyHelp::GetPropertyValue(&plant.holder, kPollutionOccWasteToEnergyProduced, produced) && produced == 2014);
        CHECK(cSCPropertyHelp::GetPropertyValue(exemplar->AsISCPropertyHolder(), kPollutionOccWasteToEnergyProduced, nominal) &&
              nominal == 5000);
        CHECK(plant.holder.cSCPropertyHolder::HasProperty(kPollutionOccWasteToEnergyProduced));   // saved with the plant
        WtePlant older;   // on the list without its own output property, as a plant in a save written before this fix
        older.holder.SetDefaultExemplar(exemplar);
        older.holder.AddProperty(kPollutionOccWasteToEnergyRate, std::uint32_t{5000}, false);
        older.holder.AddProperty(kPollutionOccWasteToEnergyUsed, std::uint32_t{20140}, false);
        wteSim.WasteToEnergyList().push_back(&older);
        wteSim.ComputeWasteToEnergyListCurrentCapacity();
        CHECK(older.holder.cSCPropertyHolder::HasProperty(kPollutionOccWasteToEnergyProduced));
        CHECK(cSCPropertyHelp::GetPropertyValue(exemplar->AsISCPropertyHolder(), kPollutionOccWasteToEnergyProduced, nominal) &&
              nominal == 5000);
        wteSim.WasteToEnergyList().clear();
        plant.holder.SetDefaultExemplar(nullptr);
        older.holder.SetDefaultExemplar(nullptr);
        exemplar->Release();
    }
    std::printf(failures ? "FAILED\n" : "sc4_pollutionsimulator: all passed\n");
    return failures ? 1 : 0;
}
