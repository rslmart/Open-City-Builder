#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unistd.h>

#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AircraftDispatchSource.h"
#include "sc4/DBSegment.h"
#include "sc4/PoliceSimulator.h"
#include "sc4/SCProperty.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {

class FakeCity : public ISimGridCity {
public:
    std::int32_t CitySizeXInCells() const override { return 16; }
    std::int32_t CitySizeZInCells() const override { return 16; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }
};

struct Building : IPoliceOccupant {
    cSCPropertyHolder props;
    float x, z;
    bool budget = false;
    Building(float px, float pz) : x(px), z(pz) {}
    std::uint32_t OccupantType() override { return kProtectionBuildingOccupantType; }
    void Position(float p[3]) override { p[0] = x; p[1] = 0; p[2] = z; }
    cISCPropertyHolder* PropertyHolder() override { return &props; }
    bool IsPropOccupant() override { return budget; }
    cIGZUnknown* object = nullptr;
    cIGZUnknown* Object() override { return object; }
};

// A jail as the city record references it (a test class that answers for cISC4Occupant): one marker word.
struct JailObject final : cIGZSerializable {
    static inline int live = 0;
    std::uint32_t refs = 0, marker = 0;
    JailObject() { ++live; }
    ~JailObject() { --live; }
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cIGZUnknown && iid != kGZIID_cIGZSerializable && iid != 0x26bb767e) { *out = nullptr; return false; }
        *out = static_cast<cIGZSerializable*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (--refs == 0) { delete this; return 0; } return refs; }
    bool Write(cIGZOStream& s) const override { s.SetUint32(marker); return !s.GetError(); }
    bool Read(cIGZIStream& s) override { s.GetUint32(marker); return !s.GetError(); }
    std::uint32_t GetGZCLSID() const override { return 0x7e570003; }
};
struct JailFactory final : ISerializableFactory {
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        cIGZSerializable* out = classId == 0x7e570003 ? new JailObject() : nullptr;
        if (classId == 0x49b9e602) out = static_cast<cIGZSerializable*>(new cSC4SimGrid<std::uint8_t>());
        if (classId == 0x49b9e605) out = static_cast<cIGZSerializable*>(new cSC4SimGrid<std::int16_t>());
        if (out) out->AddRef();
        return out;
    }
};

struct Host : IPoliceHost {
    int day = 100;
    std::map<std::uint32_t, int> messages;
    std::map<std::uint32_t, std::int64_t> history;
    float funding = 1.0f;
    bool hasRecord = true;
    int strikerAdds = 0, strikerRemoves = 0, jailbreakAdds = 0, jailbreakRemoves = 0;
    int CurrentDay() override { return day; }
    void PostMessage(std::uint32_t m, IPoliceOccupant*) override { ++messages[m]; }
    void AddHistory(std::uint32_t id, std::int64_t v) override { history[id] = v; }
    bool FundingFraction(IPoliceOccupant*, std::uint32_t, float& f) override { f = funding; return hasRecord; }
    std::uint32_t fundingInfoProperty = 0;
    bool FundingInfo(IPoliceOccupant*, std::uint32_t property, int& cost, float& f) override {
        fundingInfoProperty = property; cost = 4321; f = funding; return hasRecord;
    }
    float DepartmentBudgetFraction() override { return funding; }
    struct Department { std::uint32_t id, name; float maxFunding; };
    std::vector<Department> departments;
    void EnsureDepartment(std::uint32_t id, std::uint32_t name, float maxFunding) override { departments.push_back({id, name, maxFunding}); }
    void SetStrikerGroup(IPoliceOccupant*, bool add) override { (add ? strikerAdds : strikerRemoves)++; }
    void SetJailbreakGroup(IPoliceOccupant*, bool add) override { (add ? jailbreakAdds : jailbreakRemoves)++; }
    std::set<std::pair<IPoliceOccupant*, std::uint32_t>> budget;   // the department's locally funded objects
    bool hasDepartment = true;
    bool RegisterFundedStation(IPoliceOccupant* o, std::uint32_t purpose, bool add) override {
        if (!hasDepartment) return false;
        if (add) budget.insert({o, purpose}); else budget.erase({o, purpose});
        return true;
    }
    std::vector<IPoliceOccupant*> placed;               // the occupant manager's buildings
    static inline std::vector<cIGZUnknown*> endedDispatches;   // the stations whose calls were ended
    bool FindPlacedBuildings(PlacedBuildings& out) override {
        out.endDispatches = [](cIGZUnknown* station) { endedDispatches.push_back(station); };
        for (IPoliceOccupant* o : placed) { out.all.insert(o->Object()); out.eligible.push_back(o->Object()); }
        return true;
    }
    int AvailableDispatchCount(std::uint32_t) override { return 5; }
    std::vector<std::uint32_t> ActiveDispatches(std::uint32_t) override { return {}; }
    bool GetDispatch(std::uint32_t, ProtectionDispatchInfo&) override { return false; }
    bool LotAllowsDispatch(IProtectionStation*) override { return true; }
    bool IsAboveWater(float, float) override { return true; }
    bool IsZonedAt(int, int) override { return true; }
    std::map<void*, std::unique_ptr<Building>> jails;   // the station views by occupant
    IPoliceOccupant* PoliceOccupant(void* occupant) override {
        std::unique_ptr<Building>& jail = jails[occupant];
        if (!jail) {
            jail = std::make_unique<Building>(100.0f, 100.0f);
            jail->object = static_cast<cIGZSerializable*>(occupant);
            cSCPropertyHelp::SetPropertyValue(&jail->props, kPoliceJailCapacity, std::uint32_t(100));
        }
        return jail.get();
    }
};

const cGZPersistResourceKey kPoliceKey{0x6990c04f, 0x50505050, 1};
cSC4DBSegment* OpenSegment(const std::string& path, bool write) {
    cSC4DBSegment* seg = new cSC4DBSegment();
    seg->AddRef();
    seg->Init();
    cRZString p(path.c_str());
    seg->SetPath(p);
    if (!(write ? seg->Open(false, true) : seg->Open(true, false))) { seg->Release(); return nullptr; }
    return seg;
}
void Save(const cSC4PoliceSimulator& sim, const std::string& path) {
    unlink(path.c_str());   // a new file: a shorter record in an old one keeps the old size
    cSC4DBSegment* seg = OpenSegment(path, true);
    cISC4DBSegmentOStream* os = nullptr;
    CHECK(seg && seg->OpenOStream(kPoliceKey, &os, true));
    if (!os) return;
    CHECK(sim.Write(*os));
    CHECK(seg->CloseOStream(os));
    os->Release();
    seg->Close();
    seg->Release();
}
void Load(cSC4PoliceSimulator& sim, const std::string& path) {
    cSC4DBSegment* seg = OpenSegment(path, false);
    cISC4DBSegmentIStream* is = nullptr;
    CHECK(seg && seg->LoadClassObjects(0x41) && seg->OpenIStream(kPoliceKey, &is));
    if (!is) return;
    CHECK(sim.Read(*is));
    CHECK(is->GetRecord()->GetPosition() == is->GetRecord()->GetSize());
    seg->CloseIStream(is);
    is->Release();
    seg->Close();
    seg->Release();
}
std::uint32_t Marker(IPoliceOccupant* jail) { return static_cast<JailObject*>(jail->Object())->marker; }

}  // namespace

int main() {
    FakeCity city;
    SetSimGridCity(&city);
    Host host;
    cSC4PoliceSimulator sim(&host);
    sim.Protection().CreateGrids(16, 16);
    sim.Protection().zoneColumns.assign(16, std::vector<std::int8_t>(16, 1));

    // efficiency: curve (0,0)(100,100)(120,110)
    Building station(32, 32);
    cSCPropertyHelp::SetPropertyValue(&station.props, kPoliceStationEffectPeak, std::int32_t(100));
    cSCPropertyHelp::SetPropertyValue(&station.props, kPoliceStationEffectEdge, std::int32_t(10));
    cSCPropertyHelp::SetPropertyValue(&station.props, kPoliceStationRadius, 64.0f);
    cSCPropertyHelp::SetPropertyValue(&station.props, kPoliceStationDispatchCount, std::uint32_t(3));
    CHECK(sim.IsPoliceStation(&station) && !sim.IsJail(&station));
    host.funding = 0.5f;
    CHECK(std::fabs(sim.GetStationEfficiency(&station) - 0.5f) < 1e-5f);
    host.funding = 1.1f;
    CHECK(std::fabs(sim.GetStationEfficiency(&station) - 1.05f) < 1e-5f);
    host.hasRecord = false;
    CHECK(sim.GetStationEfficiency(&station) == 0.0f);
    host.hasRecord = true;
    host.funding = 1.0f;

    ProtectionEffect effect;
    CHECK(sim.ProtectionGetStationEffect(&station, effect));
    CHECK(effect.peak == 100 && effect.radius == 64.0f && effect.x == 32.0f && effect.capacity == 100);
    float covered = -1, strength = -1;
    SC4Percentage half{0.5f};
    CHECK(sim.GetOccupantCoverage(&station, half, covered, strength));
    CHECK(strength == 64.0f && std::fabs(covered - 50.0f * 64.0f / 90.0f) < 1e-3f);   // used 50 lies between edge 10 and peak 100
    SC4Percentage over{2.0f};
    CHECK(sim.GetOccupantCoverage(&station, over, covered, strength) && covered == 0.0f);

    sim.DoOccupantInserted(&station);
    CHECK(sim.GetPoliceStationCount() == 1 && host.messages[kPoliceMessageStationsChanged] == 1);
    CHECK(sim.GetTotalDispatchCount() == 3);
    std::uint32_t mask = 0, base = 0, count = 0;
    CHECK(sim.GetDispatchesAtStation(&station, &mask, &base, &count) && count == 3 && base == 1 && mask == 7);
    CHECK(sim.GetNearestStation(200, 200) == &station);

    // jails and criminals
    Building jail(100, 100);
    cSCPropertyHelp::SetPropertyValue(&jail.props, kPoliceJailCapacity, std::uint32_t(100));
    CHECK(sim.IsJail(&jail));
    sim.DoOccupantInserted(&jail);
    CHECK(sim.GetJailCount() == 1 && sim.GetJailCapacity() == 100);
    CHECK(host.messages[kPoliceMessageStationsChanged] == 1);   // a jail is not a station: no 0xa949569a
    sim.DoOccupantChanged(&jail);
    CHECK(host.messages[kPoliceMessageStationsChanged] == 1);
    sim.DoOccupantChanged(&station);
    CHECK(host.messages[kPoliceMessageStationsChanged] == 2);
    int cost = 0;
    CHECK(sim.ProtectionGetStationFunding(&station, nullptr));
    CHECK(sim.ProtectionGetStationFunding(&station, &cost) && cost == 4321 &&
          host.fundingInfoProperty == kPoliceStationFundingProperty);
    sim.SetCriminalCount(50);
    sim.RecalculateCriminalStatistics();
    CHECK(sim.GetJailPopulation() == 50 && sim.GetJailedPercentage() == 0.5f);
    sim.SetCriminalCount(250);
    sim.RecalculateCriminalStatistics();
    CHECK(sim.GetJailPopulation() == 100 && sim.GetJailedPercentage() == 1.0f);
    CHECK(sim.ResetUnjailedCriminals() == 250 - 110);        // 100 * 1.1 stay free-roaming allowance
    CHECK(sim.GetCriminalCount() == 110);
    sim.DoMonthlyCriminalRehabilitation();                   // 110 * 0.01 rounds to 1
    CHECK(sim.GetCriminalCount() == 109);

    // monthly crime statistics
    sim.AddCrimes(7);
    sim.AddArrests(3);
    sim.ProcessMonthlyCrimeStats();
    CHECK(sim.GetCriminalCount() == 112 && sim.GetArrestCount() == 3 && sim.GetCrimeCount() == 7);
    CHECK(host.history[kPoliceHistoryCrimes] == 7 && host.history[kPoliceHistoryArrests] == 3);
    sim.UpdatePoliceStationCrimeStats(&station, cSC4PoliceSimulator::kArrest);
    sim.UpdatePoliceStationCrimeStats(&station, cSC4PoliceSimulator::kCrime);
    CHECK(sim.GetPoliceStationCrimeCount(&station) == 0 && sim.GetPoliceStationArrestCount(&station) == 0);   // rolled stats only
    sim.UpdatePoliceStationCrimeStats(&station, cSC4PoliceSimulator::kRollover);
    CHECK(sim.GetPoliceStationCrimeCount(&station) == 2 && sim.GetPoliceStationArrestCount(&station) == 1);

    // jailbreak
    CHECK(sim.GetChanceOfJailbreak(&jail) > 0.0f);           // jail is full (100%): curve(100) = 100%
    CHECK(sim.BeginJailbreak(&jail) && sim.IsInJailbreak(&jail) && !sim.BeginJailbreak(&jail));
    CHECK(sim.GetChanceOfJailbreak(&jail) == 0.0f);
    CHECK(sim.GetCriminalCount() < 112);                     // inmates escaped
    sim.SetCriminalCount(0);
    sim.RecalculateCriminalStatistics();
    sim.CheckForJailbreakEnd();                              // 0% jailed < 50% threshold
    CHECK(!sim.IsInJailbreak(&jail) && host.messages[kPoliceMessageJailbreakEnd] == 1);

    // strikes: very low funding makes the curve (20% at 0) fire eventually; with funding 0 chance is 20%
    host.funding = 0.0f;
    CHECK(std::fabs(sim.GetChanceOfStrike() - 0.2f) < 1e-5f);
    bool started = false;
    for (int i = 0; i < 100 && !started; ++i) started = sim.UpdateStrikingState(&station);
    CHECK(started && cSC4PoliceSimulator::IsStationOnStrike(&station) && host.strikerAdds == 1);
    CHECK(sim.BeginStrike(&station) && sim.IsOnStrike() && !sim.BeginStrike(&station));
    CHECK(sim.GetStrikeLength() == 0 && sim.GetChanceOfStrike() == 1.0f);
    host.funding = 1.0f;
    CHECK(sim.GetStationEfficiency(&station) == 1.0f * 0.5f);   // striking stations work at half efficiency
    host.day += 5;
    CHECK(sim.UpdateStrikingState(&station) && !cSC4PoliceSimulator::IsStationOnStrike(&station));   // funding back above 0.9 ends it
    CHECK(host.strikerRemoves == 1 && sim.EndStrike() && !sim.IsOnStrike() && sim.GetStrikeLength() == -1);
    {   // list copies and raw values
        std::list<IProtectionStation*> stations{nullptr};
        std::list<IPoliceOccupant*> jails;
        const int stationCount = sim.GetPoliceStations(stations);
        CHECK(stationCount == int(sim.Protection().Stations().size()) && int(stations.size()) == stationCount);   // replaced, not appended
        CHECK(sim.GetJails(jails) == int(sim.Jails().size()) && jails.size() == sim.Jails().size());
        sim.SetPoliceRawValues(0x1122334455667788ull, 0x99);
        CHECK(sim.GetJailDepartmentBudget() == 0x1122334455667788ull && sim.GetPolicePowerGrid() == 0x99);
    }
    // Jails across saves: the original reads both lists as live buildings (0x1000a325e) and writes them back (0x1000a311c).
    {
        JailFactory factory;
        SetSerializableFactory(&factory);
        const std::string path = "/tmp/sc4_police_jails_" + std::to_string(getpid()) + ".sc4";
        const auto newJail = [](Host& h, std::uint32_t marker) {   // held by the test, as the occupant manager would
            auto* object = new JailObject();
            object->AddRef();
            object->marker = marker;
            return h.PoliceOccupant(static_cast<cIGZSerializable*>(object));
        };
        Host h1, h2, h3, h4;
        cSC4PoliceSimulator first(&h1), second(&h2), third(&h3), fourth(&h4);
        IPoliceOccupant* one = newJail(h1, 1);
        first.DoOccupantInserted(one);
        CHECK(first.GetJailCapacity() == 100);
        Save(first, path);

        Load(second, path);
        second.SetCriminalCount(50);
        second.RecalculateCriminalStatistics();
        CHECK(second.GetJailCount() == 1 && second.GetJailCapacity() == 100 && second.GetJailPopulation() == 50);
        Save(second, path);                                      // no change: the list stays
        Load(third, path);
        IPoliceOccupant* two = newJail(h3, 2);
        third.DoOccupantInserted(two);                           // built after the load
        CHECK(third.GetJailCount() == 2 && third.GetJailCapacity() == 200);
        Save(third, path);

        Load(fourth, path);
        fourth.RecalculateCriminalStatistics();
        CHECK(fourth.GetJailCount() == 2 && fourth.GetJailCapacity() == 200);
        if (fourth.GetJailCount() == 2) {
            IPoliceOccupant* loaded = fourth.Jails().front();
            CHECK(Marker(loaded) == 1);
            const int live = JailObject::live;
            fourth.BeginJailbreak(loaded);
            loaded->Object()->AddRef();                          // the demolition's own reference
            fourth.DoOccupantRemoved(loaded);
            loaded->Object()->Release();
            CHECK(fourth.GetJailCount() == 1 && fourth.GetJailCapacity() == 100 && fourth.IsInJailbreak(loaded));
            fourth.EndJailbreak(loaded);                         // the list held the demolished jail until here
            CHECK(JailObject::live == live - 1);
        }
        Save(fourth, path);
        Host h5;
        cSC4PoliceSimulator fifth(&h5);
        Load(fifth, path);
        CHECK(fifth.GetJailCount() == 1 && Marker(fifth.Jails().front()) == 2);
        // A save of version 0.1.7: the demolished jail and station 1 is still listed, the standing 3 is not. When the city is
        // initialized the lists follow the occupant manager, 2 keeps its place and its budget entry is not made again.
        Host h6, h7;
        cSC4PoliceSimulator sixth(&h6), seventh(&h7);
        const auto alsoStation = [](IPoliceOccupant* o) {
            cSCPropertyHelp::SetPropertyValue(o->PropertyHolder(), kPoliceStationEffectPeak, std::int32_t(100));
            cSCPropertyHelp::SetPropertyValue(o->PropertyHolder(), kPoliceStationRadius, 64.0f);
        };
        IPoliceOccupant* ghost = newJail(h6, 1);
        IPoliceOccupant* standing = newJail(h6, 2);
        sixth.Protection().CreateGrids(16, 16);
        for (IPoliceOccupant* o : {ghost, standing}) { alsoStation(o); sixth.DoOccupantInserted(o); }
        CHECK(h6.budget.size() == 4);
        Save(sixth, path);
        Load(seventh, path);
        seventh.Protection().CreateGrids(16, 16);
        IPoliceOccupant* missing = newJail(h7, 3);
        alsoStation(missing);
        CHECK(seventh.GetJailCount() == 2 && seventh.GetPoliceStationCount() == 2);
        if (seventh.GetJailCount() == 2) {
            IPoliceOccupant* kept = seventh.Jails().back();
            alsoStation(kept);
            cIGZUnknown* const dropped = seventh.Jails().front()->Object();
            // the budget's own record: it still has the ghost's jail, and has the missing station but not its jail
            h7.budget = {{seventh.Jails().front(), kPoliceJailFundingProperty}, {missing, kPoliceStationFundingProperty}};
            h7.placed = {missing, kept};
            cRZMessage2Standard initialized;
            initialized.AddRef();
            initialized.SetType(0x26d31ec1);
            const int live = JailObject::live;
            initialized.SetData2(1);                    // a new city: no repair
            seventh.DoMessage(&initialized);
            CHECK(seventh.Jails().size() == 2 && seventh.Jails().back() == kept && Host::endedDispatches.empty());
            initialized.SetData2(0);
            for (int pass = 0; pass < 2; ++pass) {      // the second one finds nothing to do
                seventh.DoMessage(&initialized);
                CHECK((seventh.Jails() == std::list<IPoliceOccupant*>{kept, missing}));
                CHECK((seventh.Protection().Stations() == std::list<IProtectionStation*>{kept, missing}));
                CHECK(seventh.GetJailCapacity() == 200 && JailObject::live == live - 1);
                CHECK((h7.budget == decltype(h7.budget){{missing, kPoliceStationFundingProperty}, {missing, kPoliceJailFundingProperty}}));
            }
            CHECK((Host::endedDispatches == std::vector<cIGZUnknown*>(3, dropped)));   // once for each list it was in
            Save(seventh, path);
            Host h8;
            cSC4PoliceSimulator eighth(&h8);
            Load(eighth, path);
            CHECK(eighth.GetJailCount() == 2 && eighth.GetPoliceStationCount() == 2 && Marker(eighth.Jails().front()) == 2 && Marker(eighth.Jails().back()) == 3);
        }
        // Without its department a jail is a jail but not a funded one (0x1000a51ca): built, and when the lists are repaired.
        Host h9, h10;
        h9.hasDepartment = h10.hasDepartment = false;
        cSC4PoliceSimulator ninth(&h9), tenth(&h10);
        IPoliceOccupant* unfunded = newJail(h9, 4);
        ninth.DoOccupantInserted(unfunded);
        CHECK(ninth.GetJailCount() == 1 && ninth.GetFundedJailCount() == 0 && ninth.GetJailCapacity() == 100);
        Save(ninth, path);
        Load(tenth, path);
        h10.placed = {tenth.Jails().front()};
        cRZMessage2Standard loaded;
        loaded.AddRef();
        loaded.SetType(0x26d31ec1);
        tenth.DoMessage(&loaded);
        CHECK(tenth.GetJailCount() == 1 && tenth.GetFundedJailCount() == 0);
        for (IPoliceOccupant* o : {ghost, standing, missing, unfunded}) o->Object()->Release();
        unlink(path.c_str());
        SetSerializableFactory(nullptr);
        one->Object()->Release();
        two->Object()->Release();
    }
    // Init makes the helicopter dispatch source (class 0x0c0b06e8) and initializes it; Shutdown shuts it down and lets it go.
    CHECK(sim.HelicopterDispatchSource() == nullptr);
    sim.Init();
    // Init asks for the police and jail departments with their names and the tuned funding cap (1.2 by default)
    CHECK(host.departments.size() == 2 && host.departments[0].id == 0xa2963983 && host.departments[0].name == 0xaa493855 &&
          host.departments[1].id == 0xa2963984 && host.departments[1].name == 0x4a4fc955 && host.departments[0].maxFunding == 1.2f);
    CHECK(sim.HelicopterDispatchSource() && sim.HelicopterDispatchSource()->IsInitialized() && sim.HelicopterDispatchSource()->GetGZCLSID() == 0x0c0b06e8);
    CHECK(sim.HelicopterDispatchSource() && sim.HelicopterDispatchSource()->CanHandleDispatchType(6));
    sim.Shutdown();
    CHECK(sim.HelicopterDispatchSource() == nullptr);
    std::printf(failures ? "FAILED\n" : "sc4_policesimulator: all passed\n");
    return failures ? 1 : 0;
}
