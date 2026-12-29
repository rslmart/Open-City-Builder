#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <unistd.h>

#include "gz/cIGZSerializable.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "sc4/AircraftDispatchSource.h"
#include "sc4/CommonIIDs.h"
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

// A building as a city record references it (a test class): answers the occupant interface the simulator's Read asks for.
constexpr std::uint32_t kTestOccupantClass = 0x7e570003;
struct OccupantObject final : cIGZSerializable {
    std::uint32_t refs = 0, capacity = 0;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZSerializable || iid == 0x26bb767e) { *out = static_cast<cIGZSerializable*>(this); AddRef(); return true; }
        *out = nullptr;
        return false;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (--refs == 0) { delete this; return 0; } return refs; }
    bool Write(cIGZOStream& s) const override { s.SetUint32(capacity); return !s.GetError(); }
    bool Read(cIGZIStream& s) override { s.GetUint32(capacity); return !s.GetError(); }
    std::uint32_t GetGZCLSID() const override { return kTestOccupantClass; }
};
struct RecordFactory final : ISerializableFactory {
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        cIGZSerializable* out = nullptr;
        if (classId == 0x49b9e602) out = static_cast<cIGZSerializable*>(new cSC4SimGrid<std::uint8_t>());
        else if (classId == 0x49b9e605) out = static_cast<cIGZSerializable*>(new cSC4SimGrid<std::int16_t>());
        else if (classId == kTestOccupantClass) out = new OccupantObject();
        if (out) out->AddRef();
        return out;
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
    std::vector<IPoliceOccupant*> unfunded;   // taken out of their department
    void RegisterFundedStation(IPoliceOccupant* o, std::uint32_t, bool add) override { if (!add) unfunded.push_back(o); }
    int AvailableDispatchCount(std::uint32_t) override { return 5; }
    std::vector<std::uint32_t> ActiveDispatches(std::uint32_t) override { return {}; }
    bool GetDispatch(std::uint32_t, ProtectionDispatchInfo&) override { return false; }
    bool LotAllowsDispatch(IProtectionStation*) override { return true; }
    bool IsAboveWater(float, float) override { return true; }
    bool IsZonedAt(int, int) override { return true; }
    // the jail funding's department, and a loaded occupant's jail view (made on first sight, with the capacity the object carries)
    bool department = true;
    bool FundingDepartmentExists(IPoliceOccupant*, std::uint32_t) override { return hasRecord && department; }
    std::map<void*, std::unique_ptr<Building>> views;
    IPoliceOccupant* PoliceOccupant(void* raw) override {
        if (!raw) return nullptr;
        std::unique_ptr<Building>& view = views[raw];
        if (!view) {
            auto* object = static_cast<OccupantObject*>(static_cast<cIGZSerializable*>(raw));
            view = std::make_unique<Building>(0.0f, 0.0f);
            view->object = object;
            cSCPropertyHelp::SetPropertyValue(&view->props, kPoliceJailCapacity, object->capacity);
        }
        return view.get();
    }
};

const cGZPersistResourceKey kRecordKey{0x8990c0f0, 0x50505050, 2};
void Save(cSC4PoliceSimulator& sim, const std::string& path) {
    unlink(path.c_str());   // a new file each time: a shorter record written over a longer one keeps the old length
    cSC4DBSegment* seg = OpenSegment(path, true);
    CHECK(seg != nullptr);
    if (!seg) return;
    cISC4DBSegmentOStream* os = nullptr;
    CHECK(seg->OpenOStream(kRecordKey, &os, true));
    CHECK(sim.Write(*os));
    CHECK(seg->CloseOStream(os));
    os->Release();
    seg->Close();
    seg->Release();
}
void Load(cSC4PoliceSimulator& sim, const std::string& path) {
    cSC4DBSegment* seg = OpenSegment(path, false);
    CHECK(seg != nullptr);
    if (!seg) return;
    CHECK(seg->LoadClassObjects(0x41));
    cISC4DBSegmentIStream* is = nullptr;
    CHECK(seg->OpenIStream(kRecordKey, &is));
    CHECK(sim.Read(*is));
    CHECK(!is->GetError() && is->GetRecord()->GetPosition() == is->GetRecord()->GetSize());
    seg->CloseIStream(is);
    is->Release();
    seg->Close();
    seg->Release();
}
// A jail of the city with the object its record references.
struct Jail {
    Building view{100.0f, 100.0f};
    OccupantObject* object = new OccupantObject();
    explicit Jail(std::uint32_t capacity) {
        object->AddRef();
        object->capacity = capacity;
        view.object = object;
        cSCPropertyHelp::SetPropertyValue(&view.props, kPoliceJailCapacity, capacity);
    }
    ~Jail() { object->Release(); }
};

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
    {   // a jail is funded only when its budget item's department exists
        struct : Host { IPoliceOccupant* PoliceOccupant(void* raw) override { return static_cast<Building*>(raw); } } plain;
        plain.department = false;
        cSC4PoliceSimulator bare(&plain);
        Building lone(10, 10);
        cSCPropertyHelp::SetPropertyValue(&lone.props, kPoliceJailCapacity, std::uint32_t(10));
        bare.DoOccupantInserted(&lone);
        CHECK(bare.Jails().size() == 1 && bare.FundedJails().empty());
        bare.DoOccupantRemoved(&lone);
        plain.department = true;
        bare.DoOccupantInserted(&lone);
        CHECK(bare.Jails().size() == 1 && bare.FundedJails().size() == 1);
        // its exemplar became exempt after it was listed: the jail still leaves both lists
        cSCPropertyHelp::SetPropertyValue(&lone.props, 0x029244db, true);
        cRZMessage2Standard removed;
        removed.AddRef();
        removed.SetType(0x99ef1143);
        removed.SetVoid1(&lone);
        bare.DoMessage(&removed);
        CHECK(bare.Jails().empty() && bare.FundedJails().empty());
    }
    {   // A city file. Both jail lists are the buildings themselves after a load (the capacity is counted again, the jail
        // can be demolished), and a save writes the lists as they are then: a jail built after the load is in it, a
        // demolished one is not.
        RecordFactory factory;
        SetSerializableFactory(&factory);
        const std::string path = "/tmp/sc4_police_city_" + std::to_string(getpid()) + ".sc4";
        Host first;
        cSC4PoliceSimulator saved(&first);
        saved.Protection().CreateGrids(16, 16);
        Jail old(100);
        saved.DoOccupantInserted(&old.view);
        CHECK(saved.Jails().size() == 1 && saved.FundedJails().size() == 1);
        Save(saved, path);

        Host second;
        cSC4PoliceSimulator loaded(&second);
        Load(loaded, path);
        CHECK(loaded.Jails().size() == 1 && loaded.FundedJails().size() == 1);
        IPoliceOccupant* oldLoaded = loaded.Jails().empty() ? nullptr : loaded.Jails().front();
        CHECK(oldLoaded && loaded.FundedJails().front() == oldLoaded && loaded.IsJail(oldLoaded));
        loaded.SetCriminalCount(40);
        loaded.RecalculateCriminalStatistics();
        CHECK(loaded.GetJailCapacity() == 100 && loaded.GetJailPopulation() == 40);
        Jail built(60);
        loaded.DoOccupantInserted(&built.view);
        CHECK(loaded.GetJailCapacity() == 160);
        Save(loaded, path);

        Host third;
        cSC4PoliceSimulator again(&third);
        Load(again, path);
        CHECK(again.Jails().size() == 2 && again.FundedJails().size() == 2);
        again.RecalculateCriminalStatistics();
        CHECK(again.GetJailCapacity() == 160);
        // demolished after this load, in the middle of a jailbreak: it leaves both lists at once, and the jailbreak keeps
        // the building until it ends
        IPoliceOccupant* doomed = again.Jails().front();
        auto* doomedObject = static_cast<OccupantObject*>(static_cast<cIGZSerializable*>(doomed->Object()));
        again.SetCriminalCount(160);
        again.RecalculateCriminalStatistics();
        CHECK(again.BeginJailbreak(doomed));
        doomedObject->AddRef();                              // the test's own, to read the count after the lists let go
        const std::uint32_t held = doomedObject->refs;
        again.DoOccupantRemoved(doomed);
        CHECK(again.Jails().size() == 1 && again.FundedJails().size() == 1 && again.IsInJailbreak(doomed));
        CHECK(doomedObject->refs == held - 2);               // the two lists' file references are gone, the jailbreak's stays
        Save(again, path);
        again.SetCriminalCount(0);
        again.RecalculateCriminalStatistics();
        again.CheckForJailbreakEnd();
        CHECK(!again.IsInJailbreak(doomed) && doomedObject->refs == held - 3);
        doomedObject->Release();

        Host fourth;
        cSC4PoliceSimulator last(&fourth);
        Load(last, path);
        CHECK(last.Jails().size() == 1 && last.FundedJails().size() == 1);
        last.RecalculateCriminalStatistics();
        CHECK(last.GetJailCapacity() == 60);                 // the jail built after the first load is the one left

        // The repair of lists an earlier version saved wrong: a jail that is no longer a building of the city leaves, a
        // jail the lists lack joins (funded with its department), right entries stay, and a second pass finds nothing.
        IPoliceOccupant* kept = last.Jails().front();
        kept->Object()->AddRef();                            // the city's own, which outlives the lists' references
        Jail missing(30);
        Building shop(5, 5);                                 // a protection building that is not a jail
        int counts[4] = {-1, -1, -1, -1};
        CHECK(last.ReconcileWithCity({&missing.view, &shop}, counts));
        CHECK(fourth.unfunded.size() == 1 && fourth.unfunded[0] == kept);   // the city no longer pays for the one that left
        CHECK(counts[2] == 1 && counts[3] == 1 && last.Jails().size() == 1 && last.Jails().front() == &missing.view);
        CHECK(last.FundedJails().size() == 1 && last.FundedJails().front() == &missing.view && last.GetJailCapacity() == 30);
        CHECK(!last.ReconcileWithCity({&missing.view, &shop}, counts) && counts[2] == 0 && counts[3] == 0);
        CHECK(last.ReconcileWithCity({kept, &missing.view}, counts) && counts[2] == 0 && counts[3] == 1 && last.Jails().size() == 2);
        CHECK(last.Jails().front() == &missing.view);        // the entry that was right kept its place
        kept->Object()->Release();
        unlink(path.c_str());
        SetSerializableFactory(nullptr);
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
