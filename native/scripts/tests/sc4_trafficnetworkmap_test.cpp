#include <array>
#include <bit>
// cSC4TrafficNetworkMap: tile storage, the per-cell volume/congestion accumulation, intersections,
// train junctions, surrounding-road and geometry queries, view tracking and shutdown.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "sc4/DBSegment.h"
#include "sc4/TrafficNetworkMap.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {

struct FakeOccupant;
struct FakeBase;

// The serializable face of a fake network piece (class 0x7e570001): the class record carries the piece's tag, which the
// test host maps back to the piece when a map reads its references.
constexpr std::uint32_t kFakePieceClass = 0x7e570001u;
struct SerialFace : cIGZSerializable {
    FakeBase* base = nullptr;
    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override;
    std::uint32_t Release() override;
    bool Write(cIGZOStream& stream) const override;
    bool Read(cIGZIStream& stream) override;
    std::uint32_t GetGZCLSID() const override { return kFakePieceClass; }
};

// cISC4Occupant implementation used by the seams that hand occupants back.
struct FakeBase : cISC4Occupant {
    FakeOccupant* owner = nullptr;
    int refs = 1;
    std::uint32_t tag = 0;
    SerialFace serial;
    FakeBase() { serial.base = this; }
    SC4CellRect cells{0, 0, 0, 0};
    float position[3] = {0, 0, 0};
    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool IsInitialized() const override { return true; }
    cISCPropertyHolder* AsPropertyHolder() override { return nullptr; }
    std::uint32_t type = kTrafficNetworkOccupantType;   // a network piece unless a check says otherwise
    std::set<std::uint32_t> groups;
    std::uint32_t GetType() const override { return type; }
    void GetPosition(float* xyz) override { for (int i = 0; i < 3; ++i) xyz[i] = position[i]; }
    void SetPosition(const float*) override {}
    void GetBoundingBox(float*, float*) override {}
    void GetBoundingCityCells(SC4CellRect& r) override { r = cells; }
    void SetRemovalFlags(int) override {}
    void UnsetRemovalFlags(int) override {}
    bool CanRemove(int) override { return true; }
    void PostOccupantMessage(std::uint32_t, std::uint32_t) override {}
    std::uint32_t GetHighlight() const override { return 0; }
    void SetHighlight(int, bool) override {}
    void SetVisibility(bool, bool) override {}
    cISC43DPlaceableObject* GetPlaceableObject() const override { return nullptr; }
    cISC43DPlaceableObject* GetOrCreatePlaceableObject() override { return nullptr; }
    void SetPlaceableObject(cISC43DPlaceableObject*) override {}
    bool IsOccupantGroup(std::uint32_t group) const override { return groups.count(group) != 0; }
    void AddOccupantGroup(std::uint32_t) override {}
    bool GetOccupantGroups(std::set<std::uint32_t>&) const override { return false; }
    bool GetOccupantManagerBBox(std::uint16_t*) const override { return false; }
    void SetOccupantManagerBBox(const std::uint16_t*) override {}
    bool GetLotTag(std::uint32_t&) const override { return false; }
    void SetLotTag(std::uint32_t) override {}
    void SetFlag(std::uint32_t) override {}
    void SetAllFlags(std::uint32_t) override {}
    void ClearFlag(std::uint32_t) override {}
    bool IsFlagSet(std::uint32_t) override { return false; }
    std::uint32_t GetFlags() override { return 0; }
};

struct FakePathInfo : ITrafficNetworkMapPathInfo {
    bool intersections[8] = {};
    int stopPoints = 1, freeEdge = -1;   // the edge without one
    std::vector<std::uint32_t> junctionKeys;
    std::uint8_t junctionEntry = 3;
    bool IsIntersection(std::uint32_t type) override { return type < 8 && intersections[type]; }
    int SnapPointToAnyPath(cS3DVector3& point, std::uint32_t, std::uint32_t*) override {
        point.y = 42.0f;
        return 0;
    }
    int GetStopPointCount(std::uint32_t, std::uint8_t edge, std::uint8_t, std::uint8_t) override { return edge == freeEdge ? 0 : stopPoints; }
    bool GetJunctionKeys(std::uint32_t pathType, std::uint8_t, std::vector<std::uint32_t>& keys) override {
        if ((pathType != 3 && pathType != 7) || junctionKeys.empty()) return false;
        keys = junctionKeys;
        return true;
    }
    void MakeTunnelPaths(ITrafficNetworkMapOccupant*, ITrafficNetworkMapOccupant*) override {}
};

struct FakeOccupant : ITrafficNetworkMapOccupant {
    FakeBase base;
    FakePathInfo pathInfo;
    int refs = 1;
    std::uint32_t flags = 0x10000001u;   // usable + one road flag
    std::uint32_t types = 0;             // bit 0 = street
    std::uint32_t cellX = 0, cellZ = 0;
    float altitude = 42.0f;
    bool usable = true;
    bool connects = true;
    bool circle = false;
    bool IsTrafficCircle() const override { return circle; }
    int releases = 0;
    FakeOccupant() { base.owner = this; }
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == 0xa821ef94u || iid == 1u) { *out = this; AddRef(); return true; }
        return false;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool HasNetworkFlag(std::uint32_t f) const override { return (flags & f) == f; }
    bool HasAnyNetworkFlag(std::uint32_t f) const override { return (flags & f) != 0; }
    void SetNetworkFlag(std::uint32_t f) override { flags |= f; }
    void ClearNetworkFlag(std::uint32_t f) override { flags &= ~f; }
    bool ConnectsToNeighbor(int, std::uint32_t) const override { return connects; }
    cISC4Occupant* AsOccupant() override { return &base; }
    ITrafficNetworkMapPathInfo* GetPathInfo() override { return &pathInfo; }
    void ReleasePathInfo() override { ++releases; }
    bool PathConnectionExists(std::uint32_t, std::uint8_t, std::uint8_t) const override { return true; }
    bool IsIntersection() const override { return false; }
    float GetAltitude(float, float) const override { return altitude; }
    void GetOccupiedCell(std::uint32_t& x, std::uint32_t& z) const override { x = cellX; z = cellZ; }
    bool IsOfType(std::uint32_t type) const override { return type < 32 && ((types >> type) & 1u) != 0; }
    bool IsUsable() const override { return usable; }
};

struct FakeAutomaton : ITrafficNetworkMapAutomaton {
    int refs = 1;
    bool removed = false;
    std::uint32_t lane = 0;
    std::uint32_t pathType = 0;
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
    bool IsRemoved() override { return removed; }
    std::uint32_t GetLane() override { return lane; }
    std::uint32_t PathTypeWord() const override { return pathType; }
    cISC4Occupant* occupant = nullptr;
    cISC4Occupant* MapOccupantOfAutomaton() override { return occupant; }
};

struct FakeProp : ITrafficNetworkMapProp {
    int refs = 1;
    std::uint32_t group = 0x5002;
    std::uint32_t property = 0x4a70d491;
    int state = 0;
    int orientation = 0;
    bool flag80 = true;
    float position[3] = {0, 0, 0};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool IsOccupantGroup(std::uint32_t g) override { return g == group; }
    bool HasProperty(std::uint32_t id) override { return id == property; }
    int GetState() override { return state; }
    void SetState(int value) override { state = value; }
    void GetPosition(float* xyz) override { for (int i = 0; i < 3; ++i) xyz[i] = position[i]; }
    int GetOrientation() override { return orientation; }
    bool IsFlagSet(std::uint32_t f) override { return f == 0x80 && flag80; }
};

struct FakeLot : ITrafficNetworkMapLot {
    bool livable = true;
    std::uint8_t wealth = 1;
    std::uint16_t travelPopulation = 7;
    std::int32_t rect[4] = {1, 3, 1, 3};
    void GetBoundingRect(std::int32_t r[4]) override { std::memcpy(r, rect, sizeof rect); }
    bool IsLivable() override { return livable; }
    std::uint8_t OccupantWealth() override { return wealth; }
    std::uint16_t TravelPopulation(std::uint32_t) override { return travelPopulation; }
};

struct FakeBuilding : ITrafficNetworkMapBuilding {
    std::uint32_t purpose = 2;
    std::uint32_t wealth = 1;
    std::uint32_t Purpose() override { return purpose; }
    std::uint32_t Wealth() override { return wealth; }
};

struct Host : ITrafficNetworkMapHost {
    int cellsX = 8, cellsZ = 4;
    bool active = true, terrain = true;
    float viewPosition[3] = {0, 0, 0};
    float viewTarget[3] = {0, 0, 0};
    std::vector<cISC4Occupant*> box;
    std::vector<ITrafficNetworkMapProp*> props;
    FakeLot* lotAtCell = nullptr;
    FakeBuilding* building = nullptr;
    int activeEdges = 0;
    int subscribed = 0, unsubscribed = 0;
    int CityCellsX() override { return cellsX; }
    int CityCellsZ() override { return cellsZ; }
    void PositionToCell(float x, float z, int& cellX, int& cellZ) override {
        cellX = static_cast<int>(std::floor(x / 16.0f));
        cellZ = static_cast<int>(std::floor(z / 16.0f));
    }
    bool SimulationActive() override { return active; }
    ITrafficNetworkMapLot* LotAtCell(int, int) override { return lotAtCell; }
    ITrafficNetworkMapLot* LotOf(cISC4Occupant*) override { return lotAtCell; }
    std::vector<cISC4Occupant*> NetworkOccupantsInBox(const float*, const float*) override { return box; }
    void ReleaseOccupants(const std::vector<cISC4Occupant*>& list) override {
        for (cISC4Occupant* occupant : list) occupant->Release();
    }
    std::vector<ITrafficNetworkMapProp*> PropsAtCell(int, int) override { return props; }
    bool HasTerrain() override { return terrain; }
    float TerrainHeightAt(float, float) override { return 7.0f; }
    ITrafficNetworkMapBuilding* LotBuilding(ITrafficNetworkMapLot*) override { return building; }
    int ActiveEdgesForBuilding(std::uint32_t, std::uint8_t) override { return activeEdges; }
    void GetViewPosition(float& x, float& y, float& z) override { x = viewPosition[0]; y = viewPosition[1]; z = viewPosition[2]; }
    void GetViewTarget(float& x, float& y, float& z) override { x = viewTarget[0]; y = viewTarget[1]; z = viewTarget[2]; }
    void SubscribeMessage(std::uint32_t) override { ++subscribed; }
    void UnsubscribeMessage(std::uint32_t) override { ++unsubscribed; }
    std::vector<std::uint32_t> tickables;
    std::array<std::uint16_t, 16> density{};
    bool TrafficEdgeDensity(int, int, std::uint16_t out[16]) override { for (int i = 0; i < 16; ++i) out[i] = density[std::size_t(i)]; return true; }
    void AddTickable(std::uint32_t priority) override { tickables.push_back(priority); }
    void RemoveTickable(std::uint32_t priority) override { tickables.push_back(0x80000000u | priority); }
    void MakeTunnelPaths(ITrafficNetworkMapPathInfo*, ITrafficNetworkMapOccupant*, ITrafficNetworkMapOccupant*) override {}
    // every cISC4Occupant of this test is a FakeBase; a piece read back from a file is found by its tag
    std::vector<FakeOccupant*> pieces;
    std::vector<ITrafficNetworkMapOccupant*> asked;   // the pieces in the order a read asks for them
    ITrafficNetworkMapOccupant* AsMapOccupant(cISC4Occupant* occupant) override;
};

bool FakeBase::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZSerializable) {
        *out = static_cast<cIGZSerializable*>(&serial);
        AddRef();
        return true;
    }
    if (iid == 0x26bb767eu) {   // cISC4Occupant: the occupant itself
        *out = static_cast<cISC4Occupant*>(this);
        AddRef();
        return true;
    }
    if (!owner || iid != 0xa821ef94u) return 0;
    *out = owner;
    owner->AddRef();
    return true;
}

bool SerialFace::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZSerializable) {
        *out = static_cast<cIGZSerializable*>(this);
        AddRef();
        return true;
    }
    return base->QueryInterface(iid, out);
}
std::uint32_t SerialFace::AddRef() { return base->AddRef(); }
std::uint32_t SerialFace::Release() { return base->Release(); }
bool SerialFace::Write(cIGZOStream& stream) const { return stream.SetUint32(base->tag); }
bool SerialFace::Read(cIGZIStream& stream) { return stream.GetUint32(base->tag); }

ITrafficNetworkMapOccupant* Host::AsMapOccupant(cISC4Occupant* occupant) {
    auto* base = static_cast<FakeBase*>(occupant);
    FakeOccupant* found = base->owner;
    if (!found && base->tag < pieces.size()) found = pieces[base->tag];
    if (found) {
        found->AddRef();
        asked.push_back(found);
    }
    return found;
}

// Makes the fake pieces a file names: each new object of the fake class is a bare FakeBase that reads its tag.
struct PieceFactory final : ISerializableFactory {
    std::vector<std::unique_ptr<FakeBase>> made;
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        if (classId != kFakePieceClass) return nullptr;
        made.push_back(std::make_unique<FakeBase>());
        return &made.back()->serial;
    }
};

void InitStreet(FakeOccupant& occupant, std::uint32_t x, std::uint32_t z) {
    occupant.types = 1u << 0;   // street
    occupant.cellX = x;
    occupant.cellZ = z;
    occupant.base.cells = SC4CellRect{static_cast<std::int32_t>(x), static_cast<std::int32_t>(z),
                                      static_cast<std::int32_t>(x), static_cast<std::int32_t>(z)};
    occupant.base.position[0] = static_cast<float>(x) * 16.0f + 8.0f;
    occupant.base.position[1] = 30.0f;
    occupant.base.position[2] = static_cast<float>(z) * 16.0f + 8.0f;
}

}  // namespace

int main() {
    {   // a position that is not a number (a damaged save) counts as 0, or the sort of a save's entries would break
        struct Broken { void GetPosition(float (&at)[3]) { at[0] = __builtin_nanf(""); at[1] = 2.0f; at[2] = 3.0f; } } broken;
        CHECK(platform::PositionKey(&broken) == (std::array<float, 3>{3.0f, 0.0f, 2.0f}));
    }
    Host host;
    TrafficNetworkMapTuning tuning;
    tuning.stoplightPeriodA = 10.0f;
    tuning.stoplightPeriodB = 12.0f;
    cSC4TrafficNetworkMap map(&host, &tuning);

    // ---- Init ----
    CHECK(!map.Initialized());
    CHECK(map.Init());
    CHECK(map.Initialized());
    CHECK(map.CellsX() == 8 && map.CellsZ() == 4);
    CHECK(map.TileCount() == 0);
    CHECK(host.subscribed == 9);   // nine message ids; the animation ticks come from the tick manager (priority 0xc0)
    CHECK(host.tickables.size() == 1 && host.tickables[0] == 0xc0);
    CHECK(map.SafeGetTileInfoAtCell(-1, 0) == nullptr);
    CHECK(map.SafeGetTileInfoAtCell(8, 0) == nullptr);

    // ---- tile storage / insert ----
    FakeOccupant street;
    InitStreet(street, 2, 3);
    CHECK(map.HandleInsertNetworkOccupant(&street));
    CHECK(map.UnusableRoads().size() == 1);
    CHECK(street.refs == 2);
    CHECK(!map.HandleInsertNetworkOccupant(&street));   // already present
    CHECK(street.refs == 2);

    CHECK(map.HandleNetworkOccupantUsable(&street, false));
    CHECK(map.TileCount() == 1);
    CHECK(map.GetTileInfoAtCell(2, 3) != nullptr);
    CHECK(map.GetTileInfoAtCell(2, 3)->occupant == &street);
    CHECK(map.GetTileInfoByNetwork(&street) != nullptr);
    CHECK(map.FindNetworkOccupant(2, 3) == &street);
    CHECK(map.FindNetworkOccupant(2, 3, 0x10000000u, false) == &street);
    CHECK(map.FindNetworkOccupant(2, 3, 0x00000002u, false) == nullptr);
    CHECK(map.ConnectionExists(2, 3, 0, 0, 1));

    float position[3] = {2 * 16.0f + 8.0f, 30.0f, 3 * 16.0f + 8.0f};
    CHECK(map.FindNetworkOccupant(position) == &street);
    CHECK(map.FindNetworkTile(2, 3, 20.0f, 40.0f) != nullptr);
    CHECK(map.FindNetworkTile(2, 3, 40.0f, 50.0f) == nullptr);

    // a second occupant on the same cell chains in front of the first
    FakeOccupant street2;
    InitStreet(street2, 2, 3);
    CHECK(map.HandleNetworkOccupantUsable(&street2, false));
    CHECK(map.TileCount() == 2);
    CHECK(map.GetTileInfoAtCell(2, 3)->occupant == &street2);
    CHECK(map.GetTileInfoAtCell(2, 3)->next->occupant == &street);
    CHECK(map.FindNetworkOccupant(2, 3) == &street2);

    // ---- intersections: the street becomes a stoplight junction ----
    street.pathInfo.intersections[kPathTypeCar] = true;
    map.AddIntersection(&street);
    CHECK(map.GetIntersectionMap().size() == 1);
    const TrafficIntersectionArray& intersection = map.GetIntersectionMap().at(&street);
    CHECK(intersection.approaches[0].type == 2);
    CHECK(intersection.approaches[0].otherDuration == 10.0f);
    CHECK(intersection.approaches[0].green == 0);          // group A starts on the north/south edges
    CHECK(intersection.approaches[1].green == 1);
    CHECK(intersection.approaches[0].timeLeft == 10.0f);

    FakeProp prop;
    host.props.push_back(&prop);
    map.UpdateIntersection(&street);   // InitIntersectionProps pulls the prop from the host
    CHECK(intersection.props.size() == 1);
    map.UpdateIntersectionProps(&street, const_cast<TrafficIntersectionArray&>(intersection), false);
    CHECK(prop.state == 2);            // approach 0 is red for vehicles

    TrafficIntersectionInfo* first = nullptr;
    map.TickSingleIntersection(&street, const_cast<TrafficIntersectionArray&>(intersection), 0.25f);
    first = const_cast<TrafficIntersectionInfo*>(&intersection.approaches[0]);
    CHECK(std::fabs(first->timeLeft - 9.75f) < 1e-4f);
    first->green = 1;
    first->timeLeft = 0.5f;
    map.UpdateIntersectionProps(&street, const_cast<TrafficIntersectionArray&>(intersection), false);
    CHECK(prop.state == 1);            // green and about to switch
    first->timeLeft = 0.1f;
    map.TickSingleIntersection(&street, const_cast<TrafficIntersectionArray&>(intersection), 0.2f);
    CHECK(first->green == 0);
    CHECK(first->timeLeft == first->otherDuration);
    CHECK(intersection.dirty == 0);

    // ---- DoMessage 0x99ef1142 / 0x99ef1143 for occupants outside the network filter (i386 0x001ecdf2 / 0x001ece8b): an
    // inserted stoplight prop (type 0xa823821e, group 0x5002 or 0x5003) refreshes the props of the intersection at its cell
    // (UpdateIntersectionProps, flag 1); a removed train (type 0xc7cc75f1, group 0x4005) leaves the intersections' train
    // lists and a list it empties marks the intersection dirty ----
    {
        FakeOccupant junctionPiece;
        FakeProp light;
        FakeBase lightOccupant, otherProp, trainOccupant, carOccupant;
        FakeAutomaton train, car;
        Host lightHost;
        cSC4TrafficNetworkMap lights(&lightHost, &tuning);
        CHECK(lights.Init());
        InitStreet(junctionPiece, 5, 1);
        CHECK(lights.HandleNetworkOccupantUsable(&junctionPiece, false));
        junctionPiece.pathInfo.intersections[kPathTypeCar] = true;
        lights.AddIntersection(&junctionPiece);
        lightHost.props.push_back(&light);
        lights.UpdateIntersection(&junctionPiece);
        auto& array = const_cast<TrafficIntersectionArray&>(lights.GetIntersectionMap().at(&junctionPiece));
        CHECK(array.props.size() == 1);
        const auto send = [&lights](std::uint32_t type, cISC4Occupant* occupant) {
            auto* message = new cRZMessage2Standard();
            message->AddRef();
            message->SetType(type);
            message->SetVoid1(occupant);
            lights.DoMessage(static_cast<cIGZMessage2*>(message));
            message->Release();
        };
        otherProp.type = kTrafficPropOccupantType;
        otherProp.groups = {0x5001};
        otherProp.position[0] = 5 * 16.0f + 4.0f;
        otherProp.position[2] = 1 * 16.0f + 4.0f;
        light.state = 9;
        array.dirty = 1;
        send(kTrafficMessageOccupantInserted, &otherProp);   // not a stoplight prop: nothing
        CHECK(light.state == 9 && array.dirty == 1);
        lightOccupant.type = kTrafficPropOccupantType;
        lightOccupant.groups = {0x5003};
        lightOccupant.position[0] = 5 * 16.0f + 4.0f;
        lightOccupant.position[2] = 1 * 16.0f + 4.0f;
        send(kTrafficMessageOccupantInserted, &lightOccupant);
        CHECK(light.state == 2);   // approach 0 starts red: UpdateIntersectionProps ran
        CHECK(array.dirty == 0);

        trainOccupant.type = kTrafficAutomatonOccupantType;
        trainOccupant.groups = {0x4005};
        carOccupant.type = kTrafficAutomatonOccupantType;   // a traffic automaton outside group 0x4005
        train.occupant = &trainOccupant;
        car.occupant = &carOccupant;
        lights.MarkTrainInCell(&train, 5, 1);
        CHECK(array.automata.size() == 1 && train.refs == 2);
        array.automata.push_back(&car);
        car.AddRef();
        send(kTrafficMessageOccupantRemoved, &carOccupant);   // not a train: stays
        CHECK(array.automata.size() == 2 && car.refs == 2);
        array.automata.pop_back();
        car.Release();
        array.dirty = 0;
        send(kTrafficMessageOccupantRemoved, &trainOccupant);
        CHECK(array.automata.empty() && train.refs == 1);
        CHECK(array.dirty == 1);   // set only, no props update
        CHECK(lights.HandleRemoveNetworkOccupant(&junctionPiece));
        CHECK(lights.Shutdown());
    }

    // ---- CheckIntersection (i386 0x001ed956): a piece next to a junction asks for its approach; a red stoplight answers 2,
    // a green one 0 (the port answered 2 for green too, and cars waited at green lights forever); a stop sign red 1, green 0
    {
        map.HandleViewChanged();   // the visible cells around the (zero) view
        static FakeOccupant approachPiece;   // outlives the map (the map keeps the tile)
        InitStreet(approachPiece, 3, 3);   // east of the junction cell (edge 0 = west), inside the visible cells
        CHECK(map.HandleNetworkOccupantUsable(&approachPiece, false));
        TrafficTileInfo* tile = map.GetTileInfoAtNeighborEdge(&approachPiece, 0, false, 0);
        CHECK(tile && tile->occupant);
        auto* junctionPiece = tile ? static_cast<FakeOccupant*>(tile->occupant) : nullptr;
        if (junctionPiece) {
            junctionPiece->pathInfo.intersections[kPathTypeCar] = true;
            map.AddIntersection(junctionPiece);
            auto& junction = const_cast<TrafficIntersectionArray&>(map.GetIntersectionMap().at(junctionPiece));
            TrafficIntersectionInfo& approach = junction.approaches[2];   // (edge 0 + 2) & 3
            FakeAutomaton car;
            float time = 0.0f;
            approach.type = 2;
            approach.green = 0;
            CHECK(map.CheckIntersection(&approachPiece, &car, 0, time) == 2);
            approach.green = 1;
            CHECK(map.CheckIntersection(&approachPiece, &car, 0, time) == 0);
            approach.type = 1;
            CHECK(map.CheckIntersection(&approachPiece, &car, 0, time) == 0);
            approach.green = 0;
            CHECK(map.CheckIntersection(&approachPiece, &car, 0, time) == 1);
            if (junctionPiece != &street) map.RemoveIntersection(junctionPiece);
        }
        map.HandleRemoveNetworkOccupant(&approachPiece);   // the map as it was for the checks below
    }

    // ---- the road query's kind of junction (mod "realistic"), by the lights' and stop signs' rule
    {
        Host kindHost;
        cSC4TrafficNetworkMap kinds(&kindHost, &tuning);
        CHECK(kinds.Init());
        static FakeOccupant piece, west;   // outlive the map (the map keeps the tiles)
        InitStreet(piece, 3, 1);
        InitStreet(west, 2, 1);
        CHECK(kinds.HandleNetworkOccupantUsable(&piece, false) && kinds.HandleNetworkOccupantUsable(&west, false));
        const unsigned both = 1u << 0 | 1u << 2;   // cars come in from the west and the east
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Traffic lights");
        CHECK(kinds.JunctionKind(3, 1, both, false) == "Traffic lights");   // an avenue's half of a crossing: two movements only
        CHECK(kinds.JunctionKind(5, 1, both, true).empty());    // no road piece
        // a traffic circle: the query names it, and no approach has a light or a stop sign, so nothing there turns red or ticks
        piece.circle = true;
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Traffic circle");
        piece.pathInfo.intersections[kPathTypeCar] = true;
        kinds.AddIntersection(&piece);
        auto& circle = const_cast<TrafficIntersectionArray&>(kinds.GetIntersectionMap().at(&piece));
        kinds.TickSingleIntersection(&piece, circle, 100.0f);
        for (const TrafficIntersectionInfo& approach : circle.approaches) CHECK(approach.type == 0 && approach.green == 1);
        kinds.RemoveIntersection(&piece);
        piece.circle = piece.pathInfo.intersections[kPathTypeCar] = false;
        piece.pathInfo.freeEdge = 2;
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Mixed: traffic lights, free flow");
        piece.types = 1u << 6;   // an avenue: that edge is its other half, where the cars have stopped already
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Traffic lights");
        piece.types = 1u << 0;
        piece.pathInfo.freeEdge = -1;
        west.types = 1u << 3;   // an approach from a street: a stop sign over that edge
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Mixed: traffic lights, stop sign");
        CHECK(kinds.JunctionKind(3, 1, 1u << 0, true) == "Stop sign");
        piece.pathInfo.stopPoints = 0;
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Free flow");
        CHECK(kinds.JunctionKind(3, 1, both, false).empty());   // no junction
        piece.pathInfo.stopPoints = 1;
        piece.types = 1u << 0 | 1u << 1;   // the game's third kind, a rail crossing: said without a road junction too
        CHECK(kinds.JunctionKind(3, 1, both, false) == "Rail crossing");
        piece.types = 1u << 0 | 1u << 2;   // a road under an elevated highway has its text, the highway alone none
        CHECK(kinds.JunctionKind(3, 1, both, true) == "Mixed: traffic lights, stop sign");
        piece.types = piece.flags = 1u << 2;
        CHECK(kinds.JunctionKind(3, 1, both, true).empty());
    }

    // ---- UpdateIntersectionTiming (i386 0x001ed25c): a lone stoplight intersection; densities 30 on axis A (entries 0..3 and
    // 8..11) and 90 on axis B: ratio 3 clamps to 2, the base period 10 splits 20 / 3 for even approaches and the rest for odd
    // ones; every stoplight approach takes the first one's time left and phase (even approaches the flipped phase)
    {
        auto& lights = const_cast<TrafficIntersectionArray&>(intersection);
        host.density.fill(0);
        host.density[0] = 10; host.density[9] = 20;    // axis A 30
        host.density[4] = 50; host.density[15] = 40;   // axis B 90
        int firstLight = -1;
        for (int i = 0; i < 4; ++i) if (lights.approaches[i].type == 2 && firstLight < 0) firstLight = i;
        CHECK(firstLight >= 0);
        if (firstLight >= 0) {
            const float time = lights.approaches[firstLight].timeLeft;
            std::uint8_t phase = lights.approaches[firstLight].green;
            if (firstLight == 0 || firstLight == 2) phase ^= 1;
            map.UpdateIntersectionTiming(&street, lights);
            for (int i = 0; i < 4; ++i) {
                const TrafficIntersectionInfo& a = lights.approaches[i];
                if (a.type != 2) continue;
                const bool even = (i & 1) == 0;
                CHECK(std::fabs(a.stateDuration - (even ? 20.0f / 3.0f : 40.0f / 3.0f)) < 1e-4f);
                CHECK(std::fabs(a.otherDuration - (even ? 40.0f / 3.0f : 20.0f / 3.0f)) < 1e-4f);
                CHECK(a.timeLeft == time);
                CHECK(a.green == (even ? std::uint8_t(phase ^ 1) : phase));
            }
        }
    }

    // ---- train junctions ----
    FakeOccupant train;
    InitStreet(train, 5, 1);
    train.types = 0;   // not a road type; the junction comes from the path info
    train.pathInfo.junctionKeys = {11u, 22u};
    map.AddTrainJunction(&train);
    CHECK(map.TrainJunctions().size() == 1);
    CHECK(map.GetTrainJunctionPath(&train, 0) == 11u);
    CHECK(map.ToggleTrainJunction(&train));
    CHECK(map.GetTrainJunctionPath(&train, 0) == 22u);
    std::vector<std::uint32_t> keys;
    std::uint16_t cursor = 0;
    CHECK(map.GetTrainJunctionKeys(&train, 0, keys, cursor) == 2);
    CHECK(keys.size() == 2 && keys[0] == 11u && keys[1] == 22u && cursor == 1);
    map.RemoveTrainJunction(&train);
    CHECK(map.TrainJunctions().empty());

    // ---- volume / congestion counters ----
    float* laneTick = map.GetLaneTick(&street, 0, 4, 2, 7);
    CHECK(laneTick != nullptr);
    CHECK(*laneTick == 0.0f);
    *laneTick = 0.25f;   // a fraction of a second is kept
    CHECK(map.GetLaneTick(&street, 0, 4, 2, 7) == laneTick);
    CHECK(*map.GetAutosPerSecond(&street, 0, 4, 2, 7) == 0);
    std::uint16_t* automataCount = map.GetAutomataCount(&street, 0, 4, 2, 7);
    *automataCount = 3;
    CHECK(*map.GetAutomataCount(&street, 0, (4u << 24) | (2u << 8) | 7u) == 3);
    CHECK(*map.GetAutomataCount(&street, 0, (4u << 24) | (1u << 16) | (2u << 8) | 7u) == 3);   // the lanes share one count
    CHECK(*map.GetAutomataCount(&street, 3, (4u << 24) | (2u << 8) | 7u) == 0);                // each layer has its own
    CHECK(*map.GetLaneTick(&street, 0, 4, 2, 7) == 0.25f);

    FakeAutomaton automaton;
    automaton.lane = (4u << 24) | 3u;
    automaton.pathType = 2;
    CHECK(map.EnterNetwork(&automaton, &street));
    CHECK(automaton.refs == 2);
    CHECK(*map.GetAutomataCount(&street, automaton.pathType, automaton.lane) == 1);
    CHECK(map.GetAutomataCountForLane(&street, automaton.lane) == 1);
    CHECK(!map.EnterNetwork(&automaton, &street));   // already in the list
    // A later arrival goes in front of the earlier one: FindLeaderInTile scans from an automaton towards the end of the
    // list, i.e. over the automata that entered the tile before it (Mac i386 0x001ea0da pushes at the front).
    FakeAutomaton later;
    later.lane = automaton.lane;
    later.pathType = 2;
    CHECK(map.EnterNetwork(&later, &street));
    {
        const TrafficTileInfo* listTile = map.GetTileInfoByNetwork(&street);
        CHECK(listTile && listTile->automata.size() == 2);
        CHECK(listTile && listTile->automata.front() == &later && listTile->automata.back() == &automaton);
    }
    CHECK(map.ExitNetwork(&later, &street, later.lane));
    CHECK(map.ExitNetwork(&automaton, &street, automaton.lane));
    CHECK(automaton.refs == 1);
    CHECK(*map.GetAutomataCount(&street, automaton.pathType, automaton.lane) == 0);

    // ---- occupancy from neighbouring buildings ----
    FakeLot lot;
    FakeBuilding building;
    host.lotAtCell = &lot;
    host.building = &building;
    TrafficTileInfo* streetTile = map.GetTileInfoByNetwork(&street);
    map.UpdateRoadNeighborInfo(&street, streetTile);
    CHECK(streetTile->edgeOccupancy[0] == 7);   // west neighbour at (1,3)
    CHECK(streetTile->occupancyMask == kTrafficFootprintMaskZ[0]);
    CHECK(streetTile->buildingMask == kTrafficFootprintMaskX[1]);
    CHECK(streetTile->roadMask == kTrafficBuildingTypeMask[1]);
    map.UpdateNetworkOccupancyInfo(&street, streetTile);
    CHECK(streetTile->edgeOccupancy[0] == 7);

    // the per-type table has one entry per path type; the two getters share it
    std::uint16_t* aggregate = map.GetAutomataCount(&street, 7);
    CHECK(aggregate != nullptr && *aggregate == 0);
    *aggregate = 2;
    CHECK(map.GetAutomataCount(&street, 7) == aggregate);
    float* autos = map.GetAutosPerSecond(&street, 7);
    CHECK(autos != nullptr && *autos == 0);
    CHECK(map.GetAutosPerSecond(&street, 7) == autos);
    // a path type outside 1..12 is clamped to slot 0 (kept quirk)
    CHECK(map.GetLaneTick(&street, 0, 0, 1, 2) != nullptr);
    CHECK(map.GetLaneTick(&street, 0, 13, 1, 2) != nullptr);

    // ---- weighted edge choice ----
    std::uint8_t edges[4] = {0xff, 0xff, 0xff, 0xff};
    const float noWeights[4] = {0, 0, 0, 0};
    CHECK(map.ChooseWeightedEdge(noWeights, edges) == 0);
    const float secondOnly[4] = {0, 1, 0, 0};
    CHECK(map.ChooseWeightedEdge(secondOnly, edges) == 1 && edges[0] == 1);
    const float firstOnly[4] = {1, 0, 0, 0};
    CHECK(map.ChooseWeightedEdge(firstOnly, edges) == 1 && edges[0] == 0);

    // ---- geometry ----
    cS3DVector3 point{40.0f, 5.0f, 40.0f};
    CHECK(map.ConstrainPointToNetworkTile(point, 0x1f4f));
    CHECK(point.x == 40.0f && point.z == 48.0f && point.y == 42.0f);
    CHECK(map.GetRoadAltitude(40.0f, 56.0f) == 42.0f);   // snaps to the street tile's altitude
    cS3DVector3 onTile{40.0f, 42.0f, 56.0f};
    CHECK(map.ConstrainVectorToNetworkTile(onTile, onTile, 0x1f4f));   // already on the network

    // ---- a step off the road is turned along the tile edge it crossed (Mac i386 0x001e9154) ----
    {
        // the street tile is cell (2, 3): x 32..48, z 48..64, road altitude 42; nothing else around it carries a road
        const cS3DVector3 from{40.0f, 42.0f, 56.0f};
        cS3DVector3 north{44.0f, 42.0f, 45.0f};                 // 3 past the low z edge, heading +x
        CHECK(map.ConstrainVectorToNetworkTile(from, north, 0x1f4f));
        CHECK(north.x == 47.0f && north.z == 48.0f && north.y == 42.0f);
        cSC4TrafficNetworkMap& mapRef = map;
        cS3DVector3 south{44.0f, 42.0f, 66.0f};                 // 2 past the high z edge: the point stops just inside it
        CHECK(mapRef.ConstrainVectorToNetworkTile(from, south, 0x1f4f));
        CHECK(south.x == 46.0f && std::fabs(south.z - 63.99f) < 1e-4f);
        cS3DVector3 west{30.0f, 42.0f, 54.0f};                  // 2 past the low x edge, heading -z
        CHECK(map.ConstrainVectorToNetworkTile(from, west, 0x1f4f));
        CHECK(west.x == 32.0f && west.z == 52.0f);
        // a corner step whose two turned points both land off the road: clamped into the starting tile, and the answer is false
        const cS3DVector3 corner{34.0f, 42.0f, 50.0f};
        cS3DVector3 out{30.0f, 9.0f, 46.0f};
        CHECK(!map.ConstrainVectorToNetworkTile(corner, out, 0x1f4f));
        CHECK(out.x == 32.0f && out.z == 48.0f && out.y == 42.0f);
        // a step inside a tile without a road crosses no edge: the nearest road tile around the point takes it
        const cS3DVector3 offRoad{40.0f, 5.0f, 40.0f};
        cS3DVector3 stillOff{41.0f, 5.0f, 41.0f};
        CHECK(map.ConstrainVectorToNetworkTile(offRoad, stillOff, 0x1f4f));
        CHECK(stillOff.x == 41.0f && stillOff.z == 48.0f && stillOff.y == 42.0f);
        // networks the tile does not carry do not hold the step
        cS3DVector3 other{44.0f, 42.0f, 45.0f};
        CHECK(!map.ConstrainVectorToNetworkTile(from, other, 0x2));
    }

    // ---- surrounding roads ----
    FakeOccupant near;   // top-left inside the rectangle -> rejected as "surrounding"
    InitStreet(near, 2, 3);
    FakeOccupant far;
    InitStreet(far, 6, 3);
    host.box = {&near.base, &far.base};
    std::vector<ITrafficNetworkMapOccupant*> roads;
    CHECK(map.GetSurroundingRoads(roads, SC4RectInt32{2, 3, 2, 3}, 1, 1, 0x10000000u));
    CHECK(roads.size() == 1 && roads.front() == &far);
    for (ITrafficNetworkMapOccupant* road : roads) road->Release();
    host.box.clear();
    CHECK(map.GetSurroundingRoads(roads, &near.base, 1, 1, 0x10000000u) == false);
    {
        // the minimum distance (not the maximum) grows the rect that is left out, and an occupant is left out when its cells
        // overlap that rect: within 4 cells of (2,3) but not within 2, (3,3) is out and (0,3) / (4,3) / (6,3) are in
        FakeOccupant west, close, edge;
        InitStreet(west, 0, 3);
        InitStreet(close, 3, 3);
        InitStreet(edge, 4, 3);
        host.box = {&near.base, &west.base, &close.base, &edge.base, &far.base};
        CHECK(map.GetSurroundingRoads(roads, SC4RectInt32{2, 3, 2, 3}, 4, 2, 0x10000000u));
        CHECK(roads.size() == 3);
        CHECK(std::find(roads.begin(), roads.end(), &west) != roads.end());
        CHECK(std::find(roads.begin(), roads.end(), &edge) != roads.end());
        CHECK(std::find(roads.begin(), roads.end(), &far) != roads.end());
        for (ITrafficNetworkMapOccupant* road : roads) road->Release();
        // no minimum distance: every road in the box
        CHECK(map.GetSurroundingRoads(roads, SC4RectInt32{2, 3, 2, 3}, 4, 0, 0x10000000u));
        CHECK(roads.size() == 5);
        for (ITrafficNetworkMapOccupant* road : roads) road->Release();
        host.box.clear();
    }

    // ---- view tracking ----
    host.viewPosition[0] = 2 * 16.0f;
    host.viewPosition[2] = 3 * 16.0f;
    host.viewTarget[0] = 4 * 16.0f;
    host.viewTarget[2] = 1 * 16.0f;
    CHECK(map.HandleViewChanged());
    const SC4RectInt32& visible = map.VisibleRect();
    CHECK(visible.x0 == 0 && visible.x1 == 7 && visible.z0 == 0 && visible.z1 == 3);

    // ---- animation tick drives the occupancy refresh and the path-info GC ----
    building.purpose = 0;   // no traffic source, but the edge occupancy keeps its previous value
    street.releases = 0;
    host.viewPosition[0] = -1000.0f;   // move the visible rectangle so the street cell is outside
    host.viewPosition[2] = -1000.0f;
    host.viewTarget[0] = -1000.0f;
    host.viewTarget[2] = -1000.0f;
    CHECK(map.HandleViewChanged());
    map.DoMessage2(kTrafficMessageTileOccupancyDirty, 0, 0.0f);
    map.DoAnimationTick(0, 1000.0f);
    CHECK(street.releases >= 1);       // GarbageCollectPathInfo releases the cached path info

    // ---- removal ----
    CHECK(map.HandleRemoveNetworkOccupant(&street));
    CHECK(map.TileCount() == 1);   // street2 remains
    CHECK(map.GetIntersectionMap().count(&street) == 0);
    CHECK(map.UnusableRoads().empty());

    // ---- usable-changed (0x89d3e9f3): a piece that becomes usable leaves the unusable list for the tiles, through the
    // map's network filter (any of the network flags 0x1fcf); data1 0 and pieces outside the filter are ignored ----
    {
        FakeOccupant fresh;
        InitStreet(fresh, 6, 1);
        CHECK(map.HandleInsertNetworkOccupant(&fresh));
        CHECK(map.FindNetworkOccupant(6, 1) == nullptr);
        CHECK(map.FindNetworkOccupant(6, 1, 0x1u, true) == &fresh);   // only in the unusable list
        const auto send = [&map](cISC4Occupant* occupant, std::uint32_t usable) {
            auto* message = new cRZMessage2Standard();
            message->AddRef();
            message->SetType(0x89d3e9f3);
            message->SetIGZUnknown(occupant);
            message->SetData1(usable);
            map.DoMessage(static_cast<cIGZMessage2*>(message));
            message->Release();
        };
        send(&fresh.base, 0);
        CHECK(map.FindNetworkOccupant(6, 1) == nullptr);
        fresh.flags = 0x10000000u;   // usable, but no road / rail / transit flag
        send(&fresh.base, 1);
        CHECK(map.FindNetworkOccupant(6, 1) == nullptr);
        fresh.flags = 0x10000001u;
        send(&fresh.base, 1);
        CHECK(map.FindNetworkOccupant(6, 1) == &fresh);
        CHECK(map.FindNetworkOccupant(6, 1, 0x1u, false) == &fresh);
        const auto unusable = map.UnusableRoads().find((6u << 16) | 1u);
        CHECK(unusable == map.UnusableRoads().end() || unusable->second.empty());
        CHECK(map.HandleRemoveNetworkOccupant(&fresh));   // the fake leaves the map before it goes out of scope
        CHECK(map.FindNetworkOccupant(6, 1) == nullptr);
    }

    // ---- persistence: a populated map is written to a city file, read back into a new map and written again ----
    {
        PieceFactory factory;
        sc4::SetSerializableFactory(&factory);
        FakeOccupant pieceA, pieceB, pieceC, pieceD;   // a stoplight junction, a plain street, a train junction, an unusable road
        FakeOccupant* pieces[] = {&pieceA, &pieceB, &pieceC, &pieceD};
        host.pieces.assign(std::begin(pieces), std::end(pieces));
        for (std::uint32_t i = 0; i < 4; ++i) pieces[i]->base.tag = i;
        InitStreet(pieceA, 1, 1);
        InitStreet(pieceB, 2, 1);
        InitStreet(pieceC, 4, 2);
        InitStreet(pieceD, 6, 3);
        pieceA.pathInfo.intersections[kPathTypeCar] = true;
        pieceC.types = 0;
        pieceC.pathInfo.junctionKeys = {11u, 22u, 33u};
        host.props.clear();
        cSC4TrafficNetworkMap saved(&host, &tuning);
        CHECK(saved.Init());
        CHECK(saved.HandleNetworkOccupantUsable(&pieceA, false));
        CHECK(saved.HandleNetworkOccupantUsable(&pieceB, false));
        CHECK(saved.HandleNetworkOccupantUsable(&pieceC, false));
        CHECK(saved.HandleInsertNetworkOccupant(&pieceD));
        TrafficTileInfo* tileA = saved.GetTileInfoAtCell(1, 1);
        TrafficTileInfo* tileB = saved.GetTileInfoAtCell(2, 1);
        CHECK(tileA && tileB);
        if (tileA && tileB) {
            tileA->laneTicks.resize(2);
            tileA->laneTicks[1].push_back(TrafficLaneTick{0x01000102u, 37.5f, 0.0f, 0});
            tileA->frequencies.push_back(TrafficFrequency{1u, 5.5f, 3});
            tileB->frequencies.push_back(TrafficFrequency{3u, 2.0f, 9});
            tileB->roadMask = 0x5u;
            tileB->occupancyMask = 0xau;
            tileB->buildingMask = 0x3u;
            tileB->edgeOccupancy[2] = 17;
            tileB->distribution[1][3] = 4242;
        }
        CHECK(saved.GetIntersectionMap().size() == 1 && saved.TrainJunctions().size() == 1);
        auto& junction = const_cast<TrafficIntersectionArray&>(saved.GetIntersectionMap().at(&pieceA));
        junction.flag50 = 1;
        junction.dirty = 1;
        junction.approaches[3].type = 2;
        junction.approaches[3].green = 1;
        junction.approaches[3].nearSwitch = 1;
        junction.approaches[3].stateDuration = 4.5f;
        junction.approaches[3].otherDuration = 6.25f;
        junction.approaches[3].timeLeft = 1.75f;
        saved.StoplightGroupB() = false;
        const cSC4TrafficNetworkMap::Counts counts = saved.GetCounts();
        CHECK(counts.tiles == 3 && counts.laneTicks == 1 && counts.frequencies == 2 && counts.intersections == 1 &&
              counts.unusableCells == 1 && counts.unusableRoads == 1 && counts.trainJunctions == 1 && counts.trainJunctionKeys == 12);

        // The record as the original's Read takes it (i386 0x001ec0d6): every reference is a 32-bit id plus a class id, as the
        // Windows build writes them (a null one is the id alone), tiles = cell, piece, lanes, automata (none), flag, three masks, four edges of a float
        // and four u16, a u16, frequencies of 10 bytes; intersections = piece, flag, automata, four approaches of 17 bytes;
        // unusable roads = key, count, pieces; view rectangle, two stoplight phases with their group; train junctions =
        // piece, four key lists with their cursor.
        const std::size_t ref = 8;
        std::size_t expected = 2 + 4 + 4;
        for (int z = 0; z < saved.CellsZ(); ++z)
            for (int x = 0; x < saved.CellsX(); ++x)
                for (TrafficTileInfo* tile = saved.GetTileInfoAtCell(x, z); tile; tile = tile->next) {
                    expected += 4 + ref + 4;
                    for (const auto& lane : tile->laneTicks) expected += 8 + 8 * lane.size();
                    expected += 4 + 1 + 12 + 4 * (4 + 8) + 2 + 4 + 10 * tile->frequencies.size();
                }
        expected += 4 + (ref + 1 + 4 + 4 * 17);
        expected += 4 + (4 + 4 + ref);
        expected += 16 + 5 + 5;
        expected += 4 + ref;
        for (const auto& keys : saved.TrainJunctions().at(&pieceC).keys) expected += 4 + 4 * keys.size() + 2;

        const auto open = [](const std::string& path, bool write) -> sc4::cSC4DBSegment* {
            auto* seg = new sc4::cSC4DBSegment();
            seg->AddRef();
            seg->Init();
            cRZString p(path.c_str());
            seg->SetPath(p);
            if (!(write ? seg->Open(false, true) : seg->Open(true, false))) { seg->Release(); return nullptr; }
            return seg;
        };
        const auto writeRecord = [&open](const std::string& path, const cGZPersistResourceKey& key, const auto& write) {
            sc4::cSC4DBSegment* seg = open(path, true);
            if (!seg) return false;
            sc4::cISC4DBSegmentOStream* os = nullptr;
            bool ok = seg->OpenOStream(key, &os, true) && write(*os);
            if (os) {
                ok = seg->CloseOStream(os) && ok;
                os->Release();
            }
            seg->Close();
            seg->Release();
            return ok;
        };
        const auto save = [&writeRecord](const cSC4TrafficNetworkMap& map, const std::string& path,
                                         const cGZPersistResourceKey& key) {
            return writeRecord(path, key, [&map](cIGZOStream& os) { return map.Write(os); });
        };
        const auto bytesOf = [](sc4::cSC4DBSegment* seg, const cGZPersistResourceKey& key) {
            std::vector<std::uint8_t> out;
            sc4::cISC4DBSegmentIStream* is = nullptr;
            if (!seg->OpenIStream(key, &is)) return out;
            out.resize(is->GetRecord()->GetSize());
            for (std::uint8_t& b : out) is->GetUint8(b);
            seg->CloseIStream(is);
            is->Release();
            return out;
        };
        const cGZPersistResourceKey key{0x6a0f82b2u, 0x60606060u, 1u};
        const char* tmp = std::getenv("TMPDIR");
        const std::string dir = tmp && *tmp ? tmp : "/tmp";
        const std::string path = dir + "/sc4_trafficmap_" + std::to_string(getpid()) + ".sc4";
        const std::string again = dir + "/sc4_trafficmap_again_" + std::to_string(getpid()) + ".sc4";
        CHECK(save(saved, path, key));

        cSC4TrafficNetworkMap back(&host, &tuning);
        std::vector<std::uint8_t> first, second;
        if (sc4::cSC4DBSegment* seg = open(path, false)) {
            CHECK(seg->LoadClassObjects(0x41));
            first = bytesOf(seg, key);
            sc4::cISC4DBSegmentIStream* is = nullptr;
            CHECK(seg->OpenIStream(key, &is));
            if (is) {
                CHECK(back.Read(*is));
                CHECK(!is->GetError() && is->GetRecord()->GetPosition() == is->GetRecord()->GetSize());
                CHECK(back.Init());   // the city inits the map after the read; the read grid is kept
                seg->CloseIStream(is);
                is->Release();
            }
            seg->Close();
            seg->Release();
        } else {
            CHECK(!"the saved city file opens");
        }
        CHECK(first.size() == expected);
        CHECK(back.GetCounts() == counts);
        TrafficTileInfo* readA = back.GetTileInfoAtCell(1, 1);
        TrafficTileInfo* readB = back.GetTileInfoAtCell(2, 1);
        CHECK(readA && readA->occupant == &pieceA && readB && readB->occupant == &pieceB);
        CHECK(back.GetTileInfoAtCell(4, 2) && back.GetTileInfoAtCell(4, 2)->occupant == &pieceC);
        if (readA && readB) {
            CHECK(readA->laneTicks.size() == 2 && readA->laneTicks[1].size() == 1 && readA->laneTicks[1][0].key == 0x01000102u &&
                  readA->laneTicks[1][0].laneTick == 37.5f);
            CHECK(readA->frequencies.size() == 1 && readA->frequencies[0].key == 1u &&
                  readA->frequencies[0].autosPerSecond == 5.5f && readA->frequencies[0].automataCount == 3);
            CHECK(readB->roadMask == 0x5u && readB->occupancyMask == 0xau && readB->buildingMask == 0x3u);
            CHECK(readB->edgeOccupancy[2] == 17 && readB->distribution[1][3] == 4242);
        }
        const auto intersection = back.GetIntersectionMap().find(&pieceA);
        CHECK(intersection != back.GetIntersectionMap().end());
        if (intersection != back.GetIntersectionMap().end()) {
            const TrafficIntersectionArray& array = intersection->second;
            CHECK(array.flag50 == 1 && array.dirty == 0);   // the flag comes back, the dirty mark starts clear
            CHECK(array.approaches[3].type == 2 && array.approaches[3].green == 1 && array.approaches[3].nearSwitch == 0);
            CHECK(array.approaches[3].stateDuration == 4.5f && array.approaches[3].otherDuration == 6.25f &&
                  array.approaches[3].timeLeft == 1.75f);
            CHECK(array.approaches[0].type == junction.approaches[0].type &&
                  array.approaches[0].timeLeft == junction.approaches[0].timeLeft);
        }
        const auto train = back.TrainJunctions().find(&pieceC);
        CHECK(train != back.TrainJunctions().end() && train->second.keys[0] == pieceC.pathInfo.junctionKeys);
        const auto unusable = back.UnusableRoads().find((6u << 16) | 3u);
        CHECK(unusable != back.UnusableRoads().end() && unusable->second.size() == 1 && unusable->second[0] == &pieceD);
        CHECK(back.GetVisibleCellRect().x0 == saved.GetVisibleCellRect().x0 &&
              back.GetVisibleCellRect().z1 == saved.GetVisibleCellRect().z1);
        CHECK(back.StoplightPhaseA() == saved.StoplightPhaseA() && back.StoplightGroupB() == false);

        // written again, the record is the same bytes (the references name the same objects)
        CHECK(save(back, again, key));
        if (sc4::cSC4DBSegment* seg = open(again, false)) {
            second = bytesOf(seg, key);
            seg->Close();
            seg->Release();
        }
        CHECK(!first.empty() && second == first);

        // the record lists the intersections and the train junctions by position, whatever order their maps (keyed by address)
        // walk them in
        {
            FakeOccupant junctions[6];
            host.pieces.clear();
            cSC4TrafficNetworkMap lights(&host, &tuning);
            CHECK(lights.Init());
            for (std::uint32_t i = 0; i < 6; ++i) {
                junctions[i].base.tag = i;
                host.pieces.push_back(&junctions[i]);
                InitStreet(junctions[i], 1 + 2 * (i % 3), 1 + 2 * (i / 3));
                junctions[i].pathInfo.intersections[kPathTypeCar] = true;
                junctions[i].pathInfo.junctionKeys = {11u};
                CHECK(lights.HandleNetworkOccupantUsable(&junctions[i], false));
            }
            CHECK(lights.GetIntersectionMap().size() == 6 && lights.TrainJunctions().size() == 6);
            // positions against the map's walk: z first (falling along it), x only between equal z
            std::vector<ITrafficNetworkMapOccupant*> expectedOrder;
            float z = 6.0f;
            for (const auto& entry : lights.GetIntersectionMap()) {
                float* position = static_cast<FakeBase*>(entry.first->AsOccupant())->position;
                position[0] = 100.0f - z;
                position[2] = z;
                z -= 1.0f;
                expectedOrder.insert(expectedOrder.begin(), entry.first);
            }
            CHECK(save(lights, path, key));
            cSC4TrafficNetworkMap loaded(&host, &tuning);
            host.asked.clear();
            if (sc4::cSC4DBSegment* seg = open(path, false)) {
                CHECK(seg->LoadClassObjects(0x41));
                sc4::cISC4DBSegmentIStream* is = nullptr;
                CHECK(seg->OpenIStream(key, &is));
                if (is) {
                    CHECK(loaded.Read(*is));
                    seg->CloseIStream(is);
                    is->Release();
                }
                seg->Close();
                seg->Release();
            }
            CHECK(host.asked.size() == 18);   // the six tiles, the six intersections, the six train junctions
            if (host.asked.size() == 18) {
                CHECK(std::equal(expectedOrder.begin(), expectedOrder.end(), host.asked.begin() + 6));
                CHECK(std::equal(expectedOrder.begin(), expectedOrder.end(), host.asked.begin() + 12));
            }
            loaded.Shutdown();
            lights.Shutdown();
        }
        // Version 7 with the old frequency field order, as written before the traffic figures fix.
        constexpr std::uint8_t legacyRecord[] = {
            7, 0, 32, 0, 0, 0, 1, 0, 0, 0,             // version, grid size, one tile
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,        // cell index, null occupant, no lanes
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,   // no automata, flag, masks
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,        // edge occupancy and distribution
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 1, 0, 0, 0,                          // reserved, one frequency
            1, 0, 0, 0, 0, 0, 0xe0, 0x40, 13, 0,       // key 1, count 7.0f, density 13
            0, 0, 0, 0, 0, 0, 0, 0,                    // no intersections or unusable roads
            1, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 3, 0, 0, 0,      // visible rect
            0, 0, 0, 0, 0, 0, 0, 0x20, 0x40, 1,        // two stoplight phases and groups
            0, 0, 0, 0,                                // no train junctions
        };
        CHECK(writeRecord(path, key, [&legacyRecord](cIGZOStream& os) {
            return os.SetVoid(legacyRecord, sizeof(legacyRecord));
        }));
        if (sc4::cSC4DBSegment* legacy = open(path, false)) {
            cSC4TrafficNetworkMap loaded(&host, &tuning);
            sc4::cISC4DBSegmentIStream* is = nullptr;
            CHECK(legacy->OpenIStream(key, &is));
            if (is) {
                const bool read = loaded.Read(*is);
                CHECK(read);
                const TrafficTileInfo* tile = read ? loaded.GetTileInfoAtCell(0, 0) : nullptr;
                // The figures read swapped until new cars set off.
                CHECK(tile && tile->frequencies.size() == 1 && tile->frequencies[0].key == 1 &&
                      tile->frequencies[0].autosPerSecond == 7.0f && tile->frequencies[0].automataCount == 13);
                CHECK(is->GetRecord()->GetPosition() == sizeof(legacyRecord));
                CHECK(loaded.GetVisibleCellRect().x0 == 1 && loaded.GetVisibleCellRect().z1 == 3);
                CHECK(loaded.StoplightPhaseB() == 2.5f && loaded.StoplightGroupB());
                legacy->CloseIStream(is);
                is->Release();
            }
            loaded.Shutdown();
            legacy->Close();
            legacy->Release();
        } else {
            CHECK(!"the legacy city file opens");
        }
        unlink(path.c_str());
        unlink(again.c_str());
        sc4::SetSerializableFactory(nullptr);
        back.Shutdown();
        saved.Shutdown();
        host.pieces.clear();
    }

    // ---- shutdown ----
    {   // the tick message (0x86ad10ee: frame in data 2, milliseconds as float bits in data 3) runs DoAnimationTick
        const float before = map.StoplightPhaseA();
        const bool active = host.active;
        host.active = true;
        auto* tick = new cRZMessage2Standard();
        tick->AddRef();
        tick->SetType(0x86ad10ee);
        tick->SetData2(7);
        tick->SetData3(std::bit_cast<std::uint32_t>(250.0f));
        map.DoMessage(tick);
        tick->Release();
        host.active = active;
        CHECK(map.StoplightPhaseA() == before + 0.25f || map.StoplightPhaseA() == 0.0f);
        CHECK(map.StoplightPhaseA() != before);
    }
    CHECK(map.Shutdown());
    CHECK(!host.tickables.empty() && host.tickables.back() == (0x80000000u | 0xc0));   // Shutdown leaves the ticks
    CHECK(!map.Initialized());
    CHECK(map.TileCount() == 0);
    CHECK(map.GetIntersectionMap().empty());

    // ---- COM surface (Release destroys the object below two references) ----
    auto* heap = new cSC4TrafficNetworkMap(&host, &tuning);
    void* iface = nullptr;
    CHECK(heap->QueryInterface(kGZIID_cISC4TrafficNetworkMap, &iface));
    CHECK(iface == heap && heap->RefCount() == 2);
    CHECK(heap->Release() == 1);
    CHECK(heap->Release() == 0);

    if (failures == 0) std::printf("sc4_trafficnetworkmap: ok\n");
    return failures == 0 ? 0 : 1;
}
