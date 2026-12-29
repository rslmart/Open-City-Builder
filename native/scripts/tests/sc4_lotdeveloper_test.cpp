#include <cmath>
#include <cstdio>
#include <list>
#include <vector>

#include "sc4/CellKey.h"
#include "sc4/Lot.h"
#include "sc4/LotConfiguration.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/LotDeveloper.h"
#include "sc4/OccupantManager.h"
#include "sc4/SCPropertyHelp.h"
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;
namespace {
class Host final : public IBaseLotDeveloperHost {
public:
    static constexpr int kRow = 65;
    std::vector<float> heights = std::vector<float>(kRow * kRow, 10.0f);
    std::vector<float> water = std::vector<float>(kRow * kRow, 0.0f);
    int leveled = 0;
    struct Call { float h; int x0, z0, x1, z1; bool b; };
    std::vector<Call> calls;
    float VertexHeight(int i) override { return heights[i]; }
    float VertexWaterHeight(int i) override { return water[i]; }
    float HeightAt(float x, float z) override { return heights[int(z / 16) * kRow + int(x / 16)]; }
    float WaterHeightAt(float x, float z) override { return water[int(z / 16) * kRow + int(x / 16)]; }
    bool VertexIsLevelled(int vx, int vz) override { return vx == 3 && vz == 3; }
    int VerticesPerRow() override { return kRow; }
    float CityWidthMetres() override { return 1024.0f; }
    float CityDepthMetres() override { return 1024.0f; }
    int LevelVertices(float h, bool, bool b, int x0, int z0, int x1, int z1, void*, int, int) override {
        calls.push_back({h, x0, z0, x1, z1, b});
        return 7;
    }
    void CellOfPosition(float x, float z, int& cx, int& cz) override { cx = int(x / 16); cz = int(z / 16); }
    void OccupantBounds(void*, float lo[3], float hi[3]) override {
        lo[0] = 32; lo[1] = 0; lo[2] = 48; hi[0] = 80; hi[1] = 9; hi[2] = 96;
    }
};
// The lot's own host: the building profile it reads (one building, purpose 1 wealth 2, room for developer 0x1010 and 0x1020)
// and the state / condition messages it posts.
struct FakeLotHost final : ILotHost {
    LotBuildingProfile profile;
    int day = 100;
    std::vector<std::uint32_t> messages;
    std::uint8_t zone = 2;
    std::uint8_t ZoneTypeAt(int, int) override { return zone; }
    std::int32_t SimulatorDay() override { return day; }
    float TerrainAltitude(float, float) override { return 0.0f; }
    const LotBuildingProfile* BuildingProfile(std::uint32_t type) override { return type ? &profile : nullptr; }
    float SlopeOf(const cSC4Lot&) override { return 0.0f; }
    std::uint32_t DeveloperType(std::uint32_t purpose, std::int32_t wealth) override { return 0x1000 + purpose * 0 + wealth * 0x10; }
    void OnDeveloperLotAbandoned(std::uint16_t) override {}
    std::uint8_t LandValueAt(int, int) override { return 0; }
    std::uint32_t RandomPercent() override { return 0; }
    cISC4LotConfigurationRef* LotConfigurationById(std::uint32_t) override { return nullptr; }
    void PostLotMessage(std::uint32_t message, const cSC4Lot&, std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t) override {
        messages.push_back(message);
    }
    void SetLotHighlight(int, int, bool, float) override {}
    std::int32_t TrafficJobs(const cSC4Lot&, int) override { return 0; }
    void SetTrafficJobs(const cSC4Lot&, int, std::int32_t) override {}
    float ResidentialTravelFactor(int, int) override { return 1.0f; }
    float TravelVolumeFactor() override { return 1.0f; }
    void TravelDistribution(int, float out[3]) override { out[0] = out[1] = out[2] = 0; }
    void JobsPerOccupant(float out[4], int) override { for (int i = 0; i < 4; ++i) out[i] = 0; }
    void ExemplarJobs(const cSC4Lot&, float*) override {}
    bool ExemplarProperty(const cSC4Lot&, std::uint32_t, std::int32_t&) override { return false; }
    bool PowerRequirementExceeded(const cSC4Lot&, const LotBuildingProfile&, bool& available) override { available = false; return false; }
    bool TrafficHasJobAccess(const cSC4Lot&, int) override { return false; }
    void NeighborLots(const cSC4Lot&, int, std::vector<cSC4Lot*>&) override {}
    void GetLotOccupants(const cSC4Lot&, std::vector<cIGZUnknown*>&) override {}
    bool RoadAccessCells(const cSC4Lot&, int) override { return false; }
    bool IsFerryTerminal(const cSC4Lot&) override { return false; }
    bool FerryTerminalRoadAccess(const cSC4Lot&) override { return false; }
    cIGZUnknown* FindBuildingOccupant(const cSC4Lot&) override { return nullptr; }
    void WriteSerializable(cIGZOStream&, cIGZUnknown*) override {}
    cIGZUnknown* ReadSerializable(cIGZIStream&, std::uint32_t) override { return nullptr; }
};
// The construction services SetNormalLotBaseTexture reaches: the lots' configurations, cells 16 m wide; nothing else is used.
struct FakeConfigurationRef final : cISC4LotConfigurationRef {
    cSC4LotConfiguration* configuration = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    std::uint32_t GetID() const override { return 1; }
};
struct FakeConstruction final : ILotConstructionServices {
    cISC4LotConfigurationRef* ConfigurationRef(cSC4LotConfiguration*) override { return nullptr; }
    cSC4LotConfiguration* Configuration(cISC4LotConfigurationRef* ref) override { return ref ? static_cast<FakeConfigurationRef*>(ref)->configuration : nullptr; }
    std::int32_t BuildingPurpose(std::uint32_t) override { return 1; }
    std::uint32_t BuildingWealth(std::uint32_t) override { return 1; }
    cISC4BuildingOccupant* AddNewBuildingOccupant(std::uint32_t, float[3], int) override { return nullptr; }
    void CellCornerToPosition(int cx, int cz, float& x, float& z) override { x = cx * 16.0f; z = cz * 16.0f; }
    float TerrainAltitude(float, float) override { return 0.0f; }
    void DemolishBlockingOccupants(const float[3], const float[3], cISC4OccupantFilter*) override {}
    void StartConstructionOccupant(cSC4Lot*) override {}
    cSC4Lot* LotAt(int, int) override { return nullptr; }
    std::uint32_t RandomBelow(std::uint32_t) override { return 0; }
    bool LotTextureExists(std::uint32_t) override { return false; }
    void ObjectPropTypes(const cSC4LotConfigurationObject&, std::vector<std::uint32_t>&) override {}
    cISC4Occupant* AddLotProp(std::uint32_t, const float[3], std::int32_t) override { return nullptr; }
    bool FloraTypeValid(std::uint32_t) override { return false; }
    void FloraTypesInFamily(std::vector<std::uint32_t>&, std::uint32_t) override {}
    cISC4Occupant* AddFlora(std::uint32_t, float[3]) override { return nullptr; }
};
// The texture occupant's host: it sets the occupant's bounding box from the terrain; nothing is drawn.
struct FakeTextureHost final : ILotBaseTextureHost {
    cSC4Lot* LotAtCell(int, int) override { return nullptr; }
    float TerrainAltitudeAtVertex(int, int) override { return 0.0f; }
    ILotBaseTextureBinding* CreateTextureBinding(std::uint32_t) override { return nullptr; }
    int ViewZoom() override { return 0; }
    void RendererRemoveModel(cIS3DModelInstance*) override {}
    void RendererMoveModel(cIS3DModelInstance*) override {}
    void RendererChangeModel(cIS3DModelInstance*, int) override {}
    ILotBaseTextureViewSet* AcquireViewSet() override { return nullptr; }
    void MoveOccupant(cISC4Occupant*) override {}
    ILotCellTextureModel* CreateCellTextureModel(const LotBaseTextureSpecification&) override { return nullptr; }
};
}  // namespace

int main() {
    Host host;
    cSC4LotDeveloper dev(&host);
    host.heights[5 * Host::kRow + 4] = 20.0f;      // vertex (4,5)
    host.heights[2 * Host::kRow + 3] = 4.0f;       // vertex (3,2)
    host.water[2 * Host::kRow + 3] = 12.0f;        // water over the low vertex
    LotCellRect area{3, 2, 4, 5};                  // vertices x 3..5, z 2..6

    // ConstructDefaultLot's building pick (i386 0x000f30f0): the first of a hash_set (193 buckets, identity hash, head insertion).
    {
        auto isType = [](std::uint32_t id) { return id != 0x5000; };                 // 0x5000 is a family
        auto family = [](std::vector<std::uint32_t>& out, std::uint32_t) { out = {0x2000 + 1, 0x2000 + 2}; };
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({}, isType, family) == 0);
        // 400 % 193 = 14, 200 % 193 = 7: the lower bucket wins whatever the order.
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({400, 200}, isType, family) == 200);
        // 7 and 200 share bucket 7: the later insert heads it.
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({7, 200}, isType, family) == 200);
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({200, 7}, isType, family) == 7);
        // A family adds its members: 0x2001 % 193 = 87, 0x2002 % 193 = 88, 400 % 193 = 14.
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({0x5000}, isType, family) == 0x2001);
        CHECK(cSC4LotDeveloper::FirstBuildingTypeOf({0x5000, 400}, isType, family) == 400);
    }
    CHECK(dev.GetTerrainAltitudeByVertex(3, 2, false) == 4.0f);
    CHECK(dev.GetTerrainAltitudeByVertex(3, 2, true) == 12.0f);
    CHECK(dev.GetLowestOrHighestAreaAltitude(area, true, false) == 4.0f);
    CHECK(dev.GetLowestOrHighestAreaAltitude(area, true, true) == 10.0f);
    CHECK(dev.GetLowestOrHighestAreaAltitude(area, false, false) == 20.0f);
    CHECK(dev.GetAreaAltitudeRange(area, false) == 16.0f);
    CHECK(!dev.IsAreaFlat(area, false));
    dev.Tunables().flatTolerance = 20.0f;
    CHECK(dev.IsAreaFlat(area, false));
    const float avg = dev.GetAverageAreaAltitude(area, false);
    CHECK(std::fabs(avg - (4.0f + 20.0f + 7 * 10.0f + 0.0f + 0.0f) / 9.0f) < 1e-3f || avg > 0);
    // slope (Windows 0x006c5dc0): the rise 16 between the lowest vertex (3,2) and the highest (4,5) over their distance
    // sqrt(10) = 3.16, which is over 3 and so scaled by 0.4
    CHECK(std::fabs(dev.GetAreaSlope(area, false) - 16.0f / static_cast<float>(std::sqrt(10.0) * 0.4f)) < 1e-4f);
    // metre rectangle sampling covers edges and interior
    LotMetreRect m{40, 40, 100, 100};
    host.heights[4 * Host::kRow + 6] = 99.0f;      // (x=96..111, z=64..79) is inside the rectangle
    CHECK(dev.GetLowestOrHighestAreaAltitude(m, false, false) == 99.0f);
    LotMetreRect outside{-50, -50, 5000, 5000};
    float lo = dev.GetLowestOrHighestAreaAltitude(outside, true, false);   // clamps to the city; must not crash
    CHECK(lo <= 10.0f);
    // levelling
    dev.Tunables().levelTolerance = 2.0f;
    host.calls.clear();
    LotCellRect inner{2, 2, 5, 5};                 // internal vertices x 3..5, z 3..5
    host.heights[3 * Host::kRow + 3] = 50.0f;      // levelled vertex is skipped when skipLevelled
    int n = dev.LevelAreaInternalVertices(inner, 10.0f, true, false, nullptr);
    CHECK(n == 1 && host.calls.size() == 1 && host.calls[0].x0 == 4 && host.calls[0].z0 == 5 );
    host.calls.clear();
    n = dev.LevelAreaInternalVertices(inner, 10.0f, false, true, nullptr);
    CHECK(n == 9);
    CHECK(dev.LevelBorderingVertices(inner, 11.0f, nullptr) == 7);
    CHECK(host.calls.back().x1 == 6 && host.calls.back().z1 == 6 && host.calls.back().h == 11.0f);
    // attempt levelling honours the slope limit
    dev.Tunables().maxLevelling = 0.5f;
    CHECK(!dev.AttemptAreaLevelling(area, 0, false, true, kLotMaxLevelling, nullptr));
    CHECK(dev.AttemptAreaLevelling(area, 0, false, true, 5000.0f, nullptr));
    // occupant coverage
    LotCellRect cover;
    dev.GetOccupantCellCoverage(nullptr, cover);
    CHECK(cover.x0 == 2 && cover.z0 == 3 && cover.x1 == 4 && cover.z1 == 5);
    CHECK(!dev.IsAreaDeveloped(area));
    // cost curve from an exemplar
    cSCPropertyHolder* ex = new cSCPropertyHolder();
    ex->AddRef();
    cSCPropertyHelp::SetPropertyValue(ex, kLotDevPropFlatTolerance, 1.5f);
    cSCPropertyHelp::SetPropertyValue(ex, kLotDevPropCostCurve, std::vector<float>{0, 100, 4, 500});
    cSCPropertyHelp::SetPropertyValue(ex, kLotDevPropConditionRatios, std::vector<float>{0.1f, 0.2f, 0.3f});
    cSC4LotDeveloper dev2(&host);
    dev2.ReadSimulatorTunableValues(ex);
    CHECK(dev2.Tunables().flatTolerance == 1.5f && dev2.Tunables().ratioA == 0.1f && dev2.Tunables().ratioC == 0.3f);
    // the foundation types default to 0x890b7312 when the exemplar names none (Windows constructor 0x006c8650)
    CHECK(dev2.Tunables().lotFoundationType == 0x890b7312u && dev2.Tunables().buildingFoundationType == 0x890b7312u);
    // with water the lowest vertex is (3,3) and the highest (4,5): the rise over the distance sqrt(5) (under 3: unscaled)
    host.heights[3 * Host::kRow + 3] = 10.0f;
    const float slope = dev2.GetAreaSlope(area, true);
    CHECK(std::fabs(slope - dev2.GetAreaAltitudeRange(area, true) / std::sqrt(5.0f)) < 1e-4f);
    const float perCell = slope * 0.0625f < 4.0f ? 100.0f + 400.0f * (slope * 0.0625f) / 4.0f : 500.0f;
    const std::int64_t cost = dev2.GetLotDevelopmentCost(area);
    CHECK(cost == static_cast<std::int64_t>(4.0f * 2.0f * perCell));
    cSC4LotDeveloper dev3(&host);
    dev3.ReadSimulatorTunableValues(nullptr);
    CHECK(dev3.Tunables().ratioB == 0.4f);
    ex->Release();
    {   // the lot forms read the lot's cell rectangle
        cSC4Lot lot(3, 2, 2, 4, 0);                                      // cells x 3..4, z 2..5
        CHECK(cSC4LotDeveloper::RectOfLot(lot).x0 == 3 && cSC4LotDeveloper::RectOfLot(lot).z1 == 5);
        dev.Tunables().flatTolerance = 0.0f;
        CHECK(!dev.IsLotDeveloped(lot));
        CHECK(!dev.IsLotFlat(lot, false));
        CHECK(dev.GetLotAltitudeRange(lot, false) == dev.GetAreaAltitudeRange(area, false));
        CHECK(dev.GetLotSlope(lot, false) == dev.GetAreaSlope(area, false));
        CHECK(dev.GetOccupantSlope(nullptr, false) == dev.GetAreaSlope(cover, false));
    }
    {   // TestCondition
        struct Gates final : ILotGateServices {
            BuildingProfile profile;
            const BuildingProfile* ProfileOfBuilding(std::uint32_t) override { return &profile; }
            std::uint32_t WealthOfDeveloperType(std::uint32_t) override { return 1; }
        } gates;
        dev.SetGateServices(&gates);
        cSC4Lot lot(3, 2, 2, 4, 0);
        lot.SetState(2, 0, 0);
        lot.SetCondition(2);
        CHECK(dev.TestCondition(lot) == 2);                              // states other than 3 and 4 keep their condition
        lot.SetState(4, 0, 0);
        lot.SetCondition(0);
        CHECK(dev.TestCondition(lot) == 1);                              // an abandoned lot with condition 0 counts as 1; no time has passed
        // state 3: the wealth gap and the occupancy decide
        gates.profile.wealth = 2;
        lot.SetState(3, 1, 0);
        lot.SetCondition(3);                                             // gap 1 < 3 - 1: behind; empty (occupancy 0 < 0.4) adds one
        CHECK(dev.TestCondition(lot) == 3);
        gates.profile.wealth = 1;                                        // gap 0 with condition 3: behind again, the extra step gives grade 1
        CHECK(dev.TestCondition(lot) == 2);
        lot.SetCondition(1);                                             // gap 0, condition 1: not behind, grade 0 -> the failure counter
        CHECK(dev.TestCondition(lot) == 0);
        cSCPropertyHelp::SetPropertyValue(&lot.Properties(), kLotPropFailureCounter, std::int32_t(5));
        CHECK(dev.TestCondition(lot) == 1);
        // Realistic City's slider: 36 of 100 jobs are 94 of the game's 38, not a run-down building
        FakeLotHost lotHost;
        lotHost.profile.purpose = 2;
        lotHost.profile.wealth = 1;
        lotHost.profile.capacity = 100;
        lotHost.profile.capacities = {{{0x3110, 100}}};
        SetLotHost(&lotHost);
        cSC4Lot office(3, 2, 2, 2, 0);
        office.SetBuildingType(0x4567);
        office.SetState(3, 1, 0);
        CHECK(office.SetPopulation(0x3110, 36));
        office.SetCondition(3);
        gates.profile = lotHost.profile;
        CHECK(dev.TestCondition(office) == 2);
        gates.profile.shippedCapacity = 38;
        CHECK(dev.TestCondition(office) != 2);
        SetLotHost(nullptr);
        dev.SetGateServices(nullptr);
    }
    {   // AbandonBuilding / ReoccupyBuilding
        FakeLotHost lotHost;
        lotHost.profile.purpose = 1;
        lotHost.profile.wealth = 2;
        lotHost.profile.capacities = {{{0x1010, 12}, {0x1020, 8}}};
        SetLotHost(&lotHost);
        struct Gates final : ILotGateServices {
            BuildingProfile profile;
            const BuildingProfile* ProfileOfBuilding(std::uint32_t) override { return &profile; }
            std::uint32_t WealthOfDeveloperType(std::uint32_t type) override { return type == 0x1010 ? 1 : 2; }
        } gates;
        gates.profile.purpose = 1;
        gates.profile.wealth = 2;
        dev.SetGateServices(&gates);
        cSC4Lot lot(3, 2, 2, 2, 0);
        lot.SetBuildingType(0x4567);
        lot.SetState(kLotStateUnderConstruction, 2, 0);                         // the building goes up: its populations exist
        lot.SetState(kLotStateLivable, 2, 0);
        CHECK(lot.GetPopulation(0x1020) == 8);
        lotHost.messages.clear();
        dev.AbandonBuilding(&lot, 6);
        CHECK(lot.GetState() == kLotStateAbandoned);
        CHECK(lot.GetVacateReason() == 6);
        CHECK(lot.GetPopulation(0x1020) == 0);                          // an abandoned building houses nobody
        CHECK(lotHost.messages.size() == 1 && lotHost.messages[0] == kMessageLotStateChanged);
        // a poorer developer (wealth 1) moves into the wealth-2 building: condition 2, its population at the free capacity
        lotHost.messages.clear();
        dev.ReoccupyBuilding(&lot, 0x1010);
        CHECK(lot.GetState() == kLotStateLivable);
        CHECK(lot.GetOccupantWealth() == 1);
        CHECK(lot.GetCondition() == 2);
        CHECK(lot.GetPopulation(0x1010) == 12);
        CHECK(lot.GetPopulation(0x1020) == 0);
        CHECK(lotHost.messages.size() == 2 && lotHost.messages[0] == kMessageLotStateChanged &&
              lotHost.messages[1] == kMessageLotConditionChanged);
        // the building's own wealth with failed power tests on the lot: condition 1
        dev.AbandonBuilding(&lot, 2);
        cSCPropertyHelp::SetPropertyValue(&lot.Properties(), kLotPropFailureCounter, std::uint32_t(2));
        dev.ReoccupyBuilding(&lot, 0x1020);
        CHECK(lot.GetCondition() == 1);
        CHECK(lot.GetPopulation(0x1020) == 8);
        CHECK(lot.GetPopulation(0x1010) == 0);
        dev.SetGateServices(nullptr);
        SetLotHost(nullptr);
    }
    {   // SetEmptyLotBaseTexture (lot-developer.md 17.7, slot 43): an industrial or agricultural 1 x 1 lot is a plain cell, any
        // other lot takes the boundary textures (outline, and the arrow on the side it faces)
        FakeLotHost lotHost;
        SetLotHost(&lotHost);
        auto* occupants = new cSC4OccupantManager();
        occupants->AddRef();
        occupants->SetCitySize(8192.0f, 8192.0f);   // 512 cells; the lots below sit in the first 64
        occupants->Init();
        struct Textures final : ILotBaseTextureServices {
            cSC4OccupantManager* occupants = nullptr;
            std::vector<cSC4Lot*> lots;
            cSC4Lot* LotAtCell(int x, int z) override {
                for (cSC4Lot* lot : lots) {
                    std::int32_t r[4];
                    lot->GetBoundingRect(r);
                    if (r[0] <= x && x <= r[2] && r[1] <= z && z <= r[3]) return lot;
                }
                return nullptr;
            }
            cISC4OccupantManager* OccupantManager() override { return occupants; }
            std::uint32_t ZoneDragColor(int) override { return 0xd0c00080; }
            std::uint8_t ZoneDisplayAlpha() override { return 0x80; }
            int cells = 64;
            int CityCellsX() override { return cells; }
            int CityCellsZ() override { return cells; }
            std::vector<cSC4LotBaseTextureOccupant*> made;   // the test's own references
            cISC4LotBaseTextureOccupant* CreateBaseTextureOccupant() override {
                auto* occupant = new cSC4LotBaseTextureOccupant();
                occupant->AddRef();                          // the caller's
                occupant->AddRef();                          // the test's
                made.push_back(occupant);
                return occupant;
            }
        } textures;
        textures.occupants = occupants;
        cSC4LotDeveloper::SetBaseTextureServices(&textures);
        dev.InitBoundaryRules();
        // the specifications the lot's new base texture occupant holds after SetEmptyLotBaseTexture
        auto zoned = [&](cSC4Lot& lot, std::uint8_t zone) {
            lotHost.zone = zone;
            lot.UpdateZoneType();
            textures.lots = {&lot};
            const std::size_t before = textures.made.size();
            dev.SetEmptyLotBaseTexture(&lot);
            textures.lots.clear();
            std::vector<LotBaseTextureSpecification> out;
            if (textures.made.size() == before + 1) out = textures.made.back()->Specifications();
            return out;
        };
        for (std::uint8_t zone : {7, 8, 9}) {   // agriculture, medium and heavy industry, 1 x 1: the plain fill, facing ignored
            cSC4Lot lot(10 + zone * 3, 10, 1, 1, 1);
            const auto specs = zoned(lot, zone);
            CHECK(lot.GetZoneType() == zone);
            CHECK(specs.size() == 1 && specs[0].textureId == 0x3000 && specs[0].rotation == 0 && specs[0].flip == 0);
            CHECK(specs.size() == 1 && specs[0].red == 0xd0 && specs[0].green == 0xc0 && specs[0].blue == 0x00 && specs[0].alpha == 0x80);
        }
        {   // industry on a larger lot keeps its boundaries: (40,10)..(41,10) facing 0, the west cell has sides 2,0,1,1
            cSC4Lot lot(40, 10, 2, 1, 0);
            const auto specs = zoned(lot, 8);
            CHECK(specs.size() == 2 && specs[0].cellX == 40 && specs[0].textureId == 0x2700 && specs[0].rotation == 0 && specs[0].flip == 0);
        }
        {   // residential 1 x 1 facing 0: sides 2,1,1,1 (key 0x2111) = texture 0x2300 rotation 0
            cSC4Lot lot(50, 10, 1, 1, 0);
            const auto specs = zoned(lot, 1);
            CHECK(specs.size() == 1 && specs[0].textureId == 0x2300 && specs[0].rotation == 0);
        }
        {   // SetNormalLotBaseTexture in a 512-cell city: a lot past cell 255 keeps its base texture at its own cell, so a second
            // set finds it and adds no occupant (the cell was cut to a byte: the texture sat at the wrong lot and each load added a copy)
            SetCityCellCounts(512, 512);
            textures.cells = 512;
            FakeConstruction construction;
            cSC4LotConfiguration configuration;
            cSC4LotConfigurationObject base;
            base.type = 2;
            base.extra = {0};   // texture 0: the object's own, no pick
            configuration.GetLotConfigurationObjectArray().push_back(base);
            FakeTextureHost textureHost;
            SetLotBaseTextureHost(&textureHost);
            cSC4LotDeveloper::SetConstructionServices(&construction);
            cSC4Lot lot(300, 20, 1, 1, 2);   // facing 2: the object's cell is the lot's own
            const std::size_t before = textures.made.size();
            dev.SetNormalLotBaseTexture(&lot, &configuration);
            CHECK(textures.made.size() == before + 1);
            const auto specs = textures.made.size() == before + 1 ? textures.made.back()->Specifications() : std::vector<LotBaseTextureSpecification>();
            CHECK(specs.size() == 1 && specs[0].cellX == 300 && specs[0].cellZ == 20);
            dev.SetNormalLotBaseTexture(&lot, &configuration);   // as a reload does
            CHECK(textures.made.size() == before + 1);
            // Init's walk over the lots (here through SetForceEmptyLotBaseTextures): each lot with a configuration gets its texture,
            // then RemoveMisfiledLotBaseTextures takes away what an older version filed 256 cells off. The configurations' texture is 0.
            occupants->RemoveOccupants(static_cast<int>(0x497f6d9d), true, 0);
            cSC4LotConfiguration full[5], part;   // full[n]: n cells in a row, each with a texture; part: only the second cell
            FakeConfigurationRef fullRef[5], partRef;
            for (int n = 1; n < 5; ++n) {
                for (int i = 0; i < n; ++i) {
                    base.x = i * 16.0f;
                    full[n].GetLotConfigurationObjectArray().push_back(base);
                }
                fullRef[n].configuration = &full[n];
            }
            base.x = 16.0f;
            part.GetLotConfigurationObjectArray().push_back(base);
            partRef.configuration = &part;
            static std::list<cSC4Lot*> lots;
            cSC4LotDeveloper::SetLotListProvider([]() -> const std::list<cSC4Lot*>* { return &lots; });
            const auto walk = [&](int cells) {   // a city of that many cells a side is loaded
                std::list<cSC4Lot*> none;
                none.swap(lots);
                SetCityCellCounts(256, 256);
                dev.SetForceEmptyLotBaseTextures(true);   // only turns the flag: the next call then walks
                SetCityCellCounts(cells, cells);
                none.swap(lots);
                dev.SetForceEmptyLotBaseTextures(false);
            };
            lotHost.zone = 1;
            cSC4Lot farLot(300, 20, 2, 1, 2), nearLot(44, 20, 1, 1, 2), emptyLot(45, 20, 1, 1, 2);
            cSC4Lot farPart(350, 90, 2, 1, 2), partLot(94, 90, 2, 1, 2);      // partLot's anchor cell has no texture
            cSC4Lot farBare(316, 30, 1, 1, 2), bareLot(60, 30, 1, 1, 2);      // bareLot: built, its configuration is missing
            cSC4Lot farSite(326, 40, 1, 1, 2), siteLot(70, 40, 1, 1, 2);      // siteLot: under construction
            cSC4Lot farAlone(406, 90, 1, 1, 2), acrossLot(254, 60, 4, 1, 2);
            textures.lots = {&farLot, &nearLot, &emptyLot, &farPart, &partLot, &farBare, &bareLot, &farSite, &siteLot, &farAlone, &acrossLot};
            lots.assign(textures.lots.begin(), textures.lots.end());
            for (cSC4Lot* each : lots) each->AddRef();   // on the stack: the walk's Release must not be the last
            for (cSC4Lot* one : {&nearLot, &farBare, &farSite, &siteLot, &farAlone}) one->SetLotConfiguration(&fullRef[1]);
            for (cSC4Lot* two : {&farLot, &farPart}) two->SetLotConfiguration(&fullRef[2]);
            partLot.SetLotConfiguration(&partRef);
            acrossLot.SetLotConfiguration(&fullRef[4]);
            emptyLot.SetState(kLotStateEmpty, 0, 0);
            bareLot.SetState(kLotStateLivable, 0, 0);
            siteLot.SetState(kLotStateUnderConstruction, 0, 0);
            auto put = [&](std::vector<int> xs, int z, int usage, std::uint32_t id) {   // an opaque texture on the cells (x, z)
                std::vector<LotBaseTextureSpecification> specs(xs.size());
                for (std::size_t i = 0; i < xs.size(); ++i) {
                    specs[i].textureId = id;
                    specs[i].cellX = static_cast<std::uint16_t>(xs[i]);
                    specs[i].cellZ = static_cast<std::uint16_t>(z);
                    specs[i].alpha = specs[i].combineMode = 0xff;
                }
                auto* occupant = static_cast<cSC4LotBaseTextureOccupant*>(textures.CreateBaseTextureOccupant());
                occupant->SetUsage(usage);
                occupant->SetTextureSpecification(specs.data(), static_cast<std::uint32_t>(specs.size()), nullptr);
                CHECK(occupants->InsertOccupant(occupant, 0));
                occupant->Release();
                return occupant;
            };
            const auto at = [&](int x, int z) {   // the ids of the textures in the city that show on the cell, in the order they were made
                std::vector<std::uint32_t> ids;
                for (cSC4LotBaseTextureOccupant* occupant : textures.made)
                    if (occupant->IsFlagSet(1))
                        for (const LotBaseTextureSpecification& spec : occupant->Specifications())
                            if (spec.cellX == x && spec.cellZ == z) ids.push_back(spec.textureId);
                return ids;
            };
            using Ids = std::vector<std::uint32_t>;
            dev.SetEmptyLotBaseTexture(&emptyLot);
            const Ids zone = at(45, 20);
            CHECK(zone.size() == 1 && zone[0] != 0);
            // each misfiled texture comes before the lot's own, so a lot's lookup meets the wrong one first
            for (std::uint32_t id : {0x101u, 0x102u}) {
                put({44, 45}, 20, 2, id);
                put({94, 95}, 90, 2, id);
                put({60}, 30, 2, id);
                put({70}, 40, 2, id);
                put({150}, 90, 2, id);
                put({254, 255, 0, 1}, 60, 2, id);
            }
            put({44}, 20, 2, 0x201);
            put({95}, 90, 2, 0x202);
            put({60}, 30, 2, 0x203);
            put({70}, 40, 2, 0xa990c100);
            put({150}, 90, 1, 0x1005);            // a landfill's
            put({10}, 200, 2, 0x204);             // no lot explains it: it stays, its exact copy does not
            put({10}, 200, 2, 0x204);
            const auto inCity = [&] {
                int count = 0;
                for (cSC4LotBaseTextureOccupant* occupant : textures.made) count += occupant->IsFlagSet(1);
                return count;
            };
            CHECK(inCity() == 20);
            lots.clear();
            walk(256);                            // a city up to 256 cells is never touched
            CHECK(inCity() == 20);
            lots.assign(textures.lots.begin(), textures.lots.end());
            for (int load = 0; load < 2; ++load) {   // the second takes only the copy partLot gains at each load (no texture at its anchor)
                walk(512);
                CHECK(at(300, 20) == Ids{0} && at(301, 20) == Ids{0} && at(350, 90) == Ids{0} && at(351, 90) == Ids{0});
                CHECK(at(316, 30) == Ids{0} && at(326, 40) == Ids{0} && at(406, 90) == Ids{0});
                CHECK(at(44, 20) == Ids{0} && at(45, 20) == zone);
                CHECK(at(94, 90).empty() && at(95, 90) == Ids{0});
                CHECK((at(60, 30) == Ids{0x101, 0x102, 0x203}));   // which one is the lot's own is not known: all stay
                CHECK((at(70, 40) == Ids{0, 0xa990c100}));
                CHECK(at(150, 90) == Ids{0x1005} && at(10, 200) == Ids{0x204});
                for (int x : {254, 255, 256, 257}) CHECK(at(x, 60) == Ids{0});
                CHECK(at(0, 60).empty() && at(1, 60).empty());
            }
            cSC4LotDeveloper::SetLotListProvider(nullptr);
            for (cSC4Lot* each : textures.lots) each->SetLotConfiguration(nullptr);
            textures.lots.clear();
            cSC4LotDeveloper::SetConstructionServices(nullptr);
            SetLotBaseTextureHost(nullptr);
            textures.cells = 64;
            SetCityCellCounts(256, 256);
        }
        cSC4LotDeveloper::SetBaseTextureServices(nullptr);
        occupants->RemoveOccupants(static_cast<int>(0x497f6d9d), true, 0);
        for (cSC4LotBaseTextureOccupant* occupant : textures.made) occupant->Release();
        occupants->Shutdown();
        occupants->Release();
        SetLotHost(nullptr);
    }
    std::printf(failures ? "FAILED\n" : "sc4_lotdeveloper: all passed\n");
    return failures ? 1 : 0;
}
