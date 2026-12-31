#include <array>
#include <cstdio>
#include <cmath>
#include "rz/PortMemoryStreams.h"
#include "sc4/Lot.h"
#include "LotHost.h"
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;
int main() {
    StubLotHost host;
    host.profile.purpose = 2;
    host.profile.wealth = 2;
    host.profile.capacities = {{{0x201, 10}, {0x202, 20}}, {{0x201, 30}}};
    host.profile.allowPartialCapacity = true;
    SetLotHost(&host);

    // geometry and facing
    auto* lotp = new cSC4Lot(10, 20, 3, 2, 0);
    cSC4Lot& lot = *lotp;
    std::int32_t r[4];
    lot.GetBoundingRect(r);
    CHECK(r[0] == 10 && r[1] == 20 && r[2] == 12 && r[3] == 21);
    int cx, cz;
    lot.GetLocation(cx, cz);
    std::uint8_t sx, sz;
    lot.GetSize(sx, sz);
    CHECK(cx == 12 && cz == 20 && sx == 3 && sz == 2 && lot.GetZoneType() == 32);
    cSC4Lot rot(10, 20, 3, 2, 1);
    rot.GetLocation(cx, cz);
    rot.GetSize(sx, sz);
    CHECK(cx == 12 && cz == 21 && sx == 2 && sz == 3);
    float c[3];
    lot.GetCenter(c);
    CHECK(c[0] == (12 * 16 + 16 + 160) * 0.5f && c[2] == (21 * 16 + 16 + 320) * 0.5f);

    // init: altitude from terrain, slope from the sim, random percent once
    lot.AddRef();
    CHECK(lot.Init() && lot.IsInitialized() && lot.GetAltitude() == 270.0f && lot.GetSlope() == 1.5f);
    lot.SetAltitude(270.0f + 0.0005f);
    CHECK(lot.GetAltitude() == 270.0f);

    // building + state machine
    lot.SetBuildingType(0x1234);
    lot.SetState(kLotStateUnderConstruction, 2, 0);
    CHECK(lot.GetState() == kLotStateUnderConstruction && lot.GetOccupantWealth() == 2 && host.messages == 1 &&
          host.lastMessage == kMessageLotStateChanged && lot.GetPopulations().size() == 2);
    CHECK(lot.GetCapacity(0x201, false) == 10 && lot.GetCapacity(0x202, true) == 20);
    lot.SetState(kLotStateLivable, 0, 0);
    CHECK(lot.IsInLivableState() && lot.HasCapacity() && lot.GetDaysSinceLastStateChange() == 0);
    // becoming livable fills the top developer type to capacity
    CHECK(lot.GetPopulation(0x202) == 20 && lot.GetAvailableCapacity(0x201, false) == 0);
    CHECK(lot.SetPopulation(0x202, 0) && lot.GetPopulation(0x202) == 0);
    CHECK(lot.SetPopulation(0x201, 4) && lot.GetPopulation(0x201) == 4);
    CHECK(lot.GetAvailableCapacity(0x201, false) == 10);
    CHECK(lot.SetPopulation(0x202, 5));
    // 4/10 of the other developer type consumed -> 60% of 20 available
    CHECK(lot.GetAvailableCapacity(0x202, false) == 12);
    CHECK(lot.SetPopulation(0x202, 99) && lot.GetPopulation(0x202) == 12);
    host.profile.capacities[0][0x201] = 3;   // a slider made the building smaller than its 4 people of the other type: no room, not 65,529
    CHECK(lot.GetAvailableCapacity(0x202, false) == 0);
    host.profile.capacities[0][0x201] = 10;
    std::map<std::uint32_t, float> by;
    lot.GetOccupancyByType(by);
    CHECK(by.size() == 2);
    host.day = 130;
    CHECK(lot.GetDaysSinceLastStateChange() == 30);
    lot.SetCondition(2);
    CHECK(host.lastMessage == kMessageLotConditionChanged);

    // flags
    lot.SetHistorical(true);
    lot.SetHasPower(true);
    CHECK(lot.IsHistorical() && lot.GetHasPower() && !lot.GetNeedsPower());
    lot.SetFlags(1);
    CHECK(lot.GetFlags() == 1);

    // road access caches
    CHECK(lot.HasRoadAccess() && host.roadCalls == 1);
    CHECK(lot.HasRoadAccess() && host.roadCalls == 1);
    host.road = false;
    lot.UpdateRoadAccess();
    CHECK(!lot.HasRoadAccess());

    // jobs
    float jobs[4];
    lot.GetJobs(jobs);
    CHECK(lot.GetOccupantWealth() == 2 && jobs[1] == 12 && jobs[2] == 24 && jobs[3] == 36);

    // travel
    auto* otherp = new cSC4Lot(1, 1, 1, 1, 0);
    cSC4Lot& other = *otherp;
    other.AddRef();
    other.Init();
    other.AddTravelPopulation(lot);
    CHECK(other.GetTravelPopulation(0x201) == 4);
    other.Commute().made = true;   // port (mod "realistic"): the noted search goes with the people
    other.SetState(kLotStateLivable, 0, 0);
    CHECK(other.Commute().made);
    other.SetState(kLotStateAbandoned, 0, 0);
    CHECK(!other.Commute().made);

    // job access: none, unless the lot still awaits its road network's number
    CHECK(!lot.HasJobAccess());
    host.awaitsNumber = true;
    CHECK(lot.HasJobAccess());
    host.awaitsNumber = false;

    // trips
    lot.SetState(kLotStateLivable, 0, 0);
    lot.UpdateTrafficVolume();

    // round trip
    PortMemoryOStream os;
    CHECK(lot.Write(os));
    PortMemoryIStream is(os.bytes().data(), os.bytes().size());
    auto* backp = new cSC4Lot();
    cSC4Lot& back = *backp;
    back.AddRef();
    CHECK(back.Read(is));
    std::int32_t r2[4];
    back.GetBoundingRect(r2);
    CHECK(r2[0] == 10 && r2[3] == 21 && back.GetState() == kLotStateLivable && back.GetPopulation(0x201) == 4 &&
          back.GetBuildingType(false) == 0x1234 && back.GetFacing() == 0 && back.GetFlags() == 1);
    CHECK(back.GetAltitude() == 270.0f && back.GetCondition() == 2);
    back.Release();
    other.Release();
    lot.Release();

    // a landmark's traffic jobs through the lot pass's refresh. With a built-in mod's jobs (or its mark in the save) every wealth gets
    // its own number; otherwise the original's comparison with the first: one within a tenth of it is left, and none follows it to 0
    StubLotHost city;
    city.building = &city.config;
    SetLotHost(&city);
    auto* landmark = new cSC4Lot(5, 5, 1, 1, 0);
    landmark->AddRef();
    landmark->Init();
    landmark->SetBuildingType(0x99);
    using Jobs = std::array<std::int32_t, 3>;
    const auto refresh = [&](bool mods, const Jobs& saved, const Jobs& today) {
        city.modsChangeJobs = mods;
        city.trafficJobs = saved;
        city.buildingJobs = today;
        landmark->ResetTravelPopulation();
        landmark->AddTravelPopulation(*landmark);
        return city.trafficJobs;
    };
    CHECK(refresh(true, {1400, 4550, 1050}, {0, 0, 0}) == (Jobs{0, 0, 0}));
    CHECK(refresh(true, {0, 0, 0}, {100, 95, 40}) == (Jobs{100, 95, 40}));
    CHECK(refresh(false, {1400, 4550, 1050}, {0, 0, 0}) == (Jobs{0, 4550, 1050}));
    CHECK(refresh(false, {0, 0, 0}, {100, 95, 40}) == (Jobs{100, 0, 40}));
    landmark->Release();

    // realistic.failedfirst: a home of 100 in two groups of 50, one with a job and one without, shrinks to 80
    city.profile.capacities = {{{0x1020, 200}}};
    for (const bool failedFirst : {false, true}) {
        city.failedFirst = failedFirst;
        auto* home = new cSC4Lot(1, 0, 1, 1, 0);   // zone type 1, residential
        home->AddRef();
        home->Init();
        home->SetBuildingType(0x99);
        home->SetState(kLotStateLivable, 2, 0);
        const auto groups = [&](std::uint16_t people) {
            CHECK(home->SetPopulation(0x1020, people));
            home->ResetTravelPopulation();
            home->AddTravelPopulation(*home);
            home->UpdateTrafficVolume();
            std::array<int, 2> at{};   // the people of strategies 0 and 1
            for (const auto& trip : home->GetTripDataList()) at[trip.index != 0] += trip.count;
            return at;
        };
        CHECK(groups(100) == (std::array<int, 2>{50, 50}));
        home->GetTripDataList().front().kind = 3;
        home->GetTripDataList().back().kind = 5;
        CHECK(groups(80) == (failedFirst ? std::array<int, 2>{50, 30} : std::array<int, 2>{40, 40}));
        CHECK(groups(80) == (failedFirst ? std::array<int, 2>{50, 30} : std::array<int, 2>{40, 40}));   // and nobody is moved over
        CHECK(groups(90) == (std::array<int, 2>{45, 45}));   // growing: the game's split
        home->Release();
    }
    std::puts(failures ? "sc4_lot: FAILED" : "sc4_lot ok");
    return failures != 0;
}
