#include <algorithm>
// cSC4PowerSimulator (Mac i386 port): wiring from occupants, the grid flood from a plant, the powered cells and supply values, the
// plant's share of the output, removal, the five-state pass and the version 6 stream.
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <vector>

#include "rz/PortMemoryStreams.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/Occupant.h"
#include "sc4/NeighborDeal.h"
#include "sc4/PowerSimulator.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
constexpr int kCells = 64;

// A building on a cell rectangle (its bounding box spans the cells, its position is the centre).
struct Building final : cISC4Occupant {
    SC4CellRect cells;
    cSCPropertyHolder properties;
    int refs = 1;
    bool answersOccupant = false, inManager = true;   // the pole sweep (PostCityInit) asks QI 0x26bb767e then IsFlagSet(1)
    Building(int x0, int z0, int x1, int z1) { cells.x0 = x0; cells.z0 = z0; cells.x1 = x1; cells.z1 = z1; }
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (!answersOccupant || iid != 0x26bb767e) return false;
        *out = static_cast<cISC4Occupant*>(this);
        ++refs;
        return true;
    }
    std::uint32_t AddRef() override { return std::uint32_t(++refs); }
    std::uint32_t Release() override { return std::uint32_t(--refs); }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool IsInitialized() const override { return true; }
    cISCPropertyHolder* AsPropertyHolder() override { return &properties; }
    std::uint32_t type = kPowerOccupantBuilding;
    std::uint32_t GetType() const override { return type; }
    void GetPosition(float* xyz) override {
        xyz[0] = (float(cells.x0) + float(cells.x1 + 1)) * 8.0f;
        xyz[1] = 0;
        xyz[2] = (float(cells.z0) + float(cells.z1 + 1)) * 8.0f;
    }
    void SetPosition(const float*) override {}
    void GetBoundingBox(float* lo, float* hi) override {
        lo[0] = float(cells.x0) * 16.0f + 1.0f; lo[1] = 0; lo[2] = float(cells.z0) * 16.0f + 1.0f;
        hi[0] = float(cells.x1 + 1) * 16.0f - 1.0f; hi[1] = 10; hi[2] = float(cells.z1 + 1) * 16.0f - 1.0f;
    }
    void GetBoundingCityCells(SC4CellRect& out) override { out = cells; }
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
    bool IsOccupantGroup(std::uint32_t) const override { return false; }
    void AddOccupantGroup(std::uint32_t) override {}
    bool GetOccupantGroups(std::set<std::uint32_t>&) const override { return false; }
    bool GetOccupantManagerBBox(std::uint16_t*) const override { return false; }
    void SetOccupantManagerBBox(const std::uint16_t*) override {}
    bool GetLotTag(std::uint32_t&) const override { return false; }
    void SetLotTag(std::uint32_t) override {}
    void SetFlag(std::uint32_t) override {}
    void SetAllFlags(std::uint32_t) override {}
    void ClearFlag(std::uint32_t) override {}
    bool IsFlagSet(std::uint32_t flag) override { return flag == 1 && answersOccupant && inManager; }
    std::uint32_t GetFlags() override { return 0; }
};

class Host final : public IPowerHost {
public:
    std::vector<cISC4Occupant*> occupants;
    std::map<std::pair<int, int>, std::uint8_t> supply;
    std::set<std::pair<int, int>> poweredLots;
    std::vector<std::uint32_t> posted;
    std::map<std::uint32_t, std::int64_t> history;
    std::int64_t generationCost = -1;
    int cells = kCells;
    int CityCellsX() override { return cells; }
    int CityCellsZ() override { return cells; }
    float CellSizeX() override { return 16.0f; }
    float CellSizeZ() override { return 16.0f; }
    std::optional<PowerRect> firstOccupantQuery;
    void OccupantsInRect(const PowerRect& rect, std::vector<cISC4Occupant*>& out) override {
        if (!firstOccupantQuery) firstOccupantQuery = rect;
        for (cISC4Occupant* occupant : occupants) {
            SC4CellRect c;
            occupant->GetBoundingCityCells(c);
            if (c.x1 >= rect.left && c.x0 <= rect.right && c.z1 >= rect.top && c.z0 <= rect.bottom) out.push_back(occupant);
        }
    }
    bool WireCell(cISC4Occupant* o, int& x, int& z) override {
        if (o->GetType() != kPowerOccupantPylon && o->GetType() != kPowerOccupantNetwork
            && o->GetType() != kPowerOccupantPole) return false;
        x = static_cast<Building*>(o)->cells.x0;
        z = static_cast<Building*>(o)->cells.z0;
        return true;
    }
    // DoTerrainHeightsChanged: a Building listed in `poles` is a pole at its first cell; in `lines` a line joining the two poles
    std::vector<cISC4Occupant*> poles, broken;
    std::map<cISC4Occupant*, std::pair<Building*, Building*>> lines;
    std::vector<std::pair<cIGZUnknown*, cIGZUnknown*>> disconnected;
    PowerRect lastRect{};
    bool PoleCell(cISC4Occupant* o, int& x, int& z) override {
        if (std::find(poles.begin(), poles.end(), o) == poles.end()) return false;
        auto* b = static_cast<Building*>(o);
        x = b->cells.x0;
        z = b->cells.z0;
        return true;
    }
    void BreakPoleAndRemove(cISC4Occupant* pole) override { broken.push_back(pole); }
    bool LinePoles(cISC4Occupant* o, cIGZUnknown*& a, cIGZUnknown*& b) override {
        auto it = lines.find(o);
        if (it == lines.end()) return false;
        a = it->second.first;
        b = it->second.second;
        if (a) a->AddRef();
        if (b) b->AddRef();
        return true;
    }
    void DisconnectPoles(cIGZUnknown* a, cIGZUnknown* b) override { disconnected.emplace_back(a, b); }
    std::set<std::pair<int, int>> zones;
    bool IsZoned(int x, int z) override { return zones.contains({x, z}); }
    void SetSupplyValue(int x, int z, std::uint8_t value) override { supply[{x, z}] = value; }
    int SupplyValueAt(int x, int z) const {
        const auto cell = supply.find({x, z});
        return cell == supply.end() ? 0 : cell->second;
    }
    float OrdinancePowerFactor() override { return 1.0f; }
    bool explicitFunding = false;
    PowerPlantBudgetEntry GetPlantBudgetEntry(cISC4Occupant*) override {
        PowerPlantBudgetEntry e;
        e.tracked = true;
        e.funding = 1.0f;
        e.hasExplicitFunding = explicitFunding;
        return e;
    }
    float DepartmentFundingFraction() override { return 1.0f; }
    void SetGenerationCost(std::int64_t cost) override { generationCost = cost; }
    void SetOccupantLotPowered(cISC4Occupant* building) override {
        SC4CellRect c;
        building->GetBoundingCityCells(c);
        poweredLots.insert({c.x0, c.z0});
    }
    void PostMessage(std::uint32_t type, std::uint32_t, const PowerRect*) override { posted.push_back(type); }
    void AddHistory(std::uint32_t id, std::int64_t value) override { history[id] = value; }
    // plant failure and the nuclear free zone
    bool hasLot = true;
    std::vector<std::pair<cISC4Occupant*, std::uint32_t>> destroyed;
    std::vector<std::pair<float, float>> radiation;   // amount, radius
    std::vector<std::pair<std::uint32_t, cISC4Occupant*>> plantMessages;
    std::vector<std::vector<cISC4Occupant*>> destroyedGroups;
    std::vector<std::uint32_t> groupFlags, droppedTools;
    int distressed = 0;
    void DistressPlantLot(cISC4Occupant*) override { ++distressed; }
    bool DestroyPlantLot(cISC4Occupant* plant, std::uint32_t flags) override {
        if (!hasLot) return false;
        destroyed.emplace_back(plant, flags);
        return true;
    }
    void AddRadiation(const float*, float amount, float radius) override { radiation.emplace_back(amount, radius); }
    void PostPlantMessage(std::uint32_t type, cISC4Occupant* plant) override { plantMessages.emplace_back(type, plant); }
    void DestroyPlantLots(const std::vector<cISC4Occupant*>& plants, std::uint32_t flags) override {
        destroyedGroups.push_back(plants);
        groupFlags.push_back(flags);
    }
    void DropViewToolOfClass(std::uint32_t clsid) override { droppedTools.push_back(clsid); }
};

void MakeConsumer(Building& b, std::uint32_t draw) { cSCPropertyHelp::SetPropertyValue(&b.properties, kPowerConsumed, draw); }
void MakePlant(Building& b, std::uint32_t output) {
    cSCPropertyHelp::SetPropertyValue(&b.properties, kPowerPlantMaxProduced, output);
    cSCPropertyHelp::SetPropertyValue(&b.properties, kPowerPlantPowerType, std::int32_t(1));
    cSCPropertyHelp::SetPropertyValue(&b.properties, kPowerPlantConditionCurve, std::vector<float>{0.0f, 1.0f, 1.0f, 1.0f});
    cSCPropertyHelp::SetPropertyValue(&b.properties, 0xc910b4ce, 2.0f);   // generation cost per unit
}

void RunPass(cSC4PowerSimulator& power) {
    for (int i = 0; i < 6 && !(power.IdleState() == 4 && !power.RefreshRequested()); ++i) power.DoIdle();
}

// a power city of `cells` a side, established, with a one cell wide wire winding from (left, 40) along row 40, back along row 60
// and out again along row 80 to (right, 80): 3 * (right - left) + 40 cells long
cSC4PowerSimulator* WindingCity(Host& host, cRZRandom& random, int cells, int left, int right) {
    host.cells = cells;
    auto* power = new cSC4PowerSimulator(&host, &random);
    power->AddRef();
    CHECK(power->Init());
    power->SetEnabled(true);
    for (int z : {40, 60, 80}) power->SetWireBits({left, z, right, z});
    power->SetWireBits({right, 40, right, 60});
    power->SetWireBits({left, 60, left, 80});
    return power;
}
void Insert(Host& host, cSC4PowerSimulator& power, Building& b) {
    host.occupants.push_back(&b);
    power.DoOccupantInserted(&b);
}
void CheckWireRepairs() {
    Host host;
    cRZRandom seed(7);
    cSC4PowerSimulator power(&host, &seed);
    CHECK(power.Init());
    power.SetEnabled(true);
    const int radius = power.NeighborhoodRadius();
    using Cells = std::set<std::pair<int, int>>;
    const auto stamp = [](Cells& map, const SC4CellRect& rect, int r) {
        for (int x = std::max(0, rect.x0 - r); x <= std::min(kCells - 1, rect.x1 + r); ++x)
            for (int z = std::max(0, rect.z0 - r); z <= std::min(kCells - 1, rect.z1 + r); ++z)
                map.emplace(x, z);
    };
    const auto point = [](int x, int z) {
        SC4CellRect cell;
        cell.x0 = cell.x1 = x;
        cell.z0 = cell.z1 = z;
        return cell;
    };
    const auto zone = [&](int x, int z) {
        if (host.zones.erase({x, z}) == 0) host.zones.emplace(x, z);
        power.CellChanged(unsigned(x), unsigned(z), unsigned(x), unsigned(z));
    };
    const auto remove = [&](Building& building) {
        host.occupants.erase(std::find(host.occupants.begin(), host.occupants.end(), &building));
        power.DoOccupantRemoved(&building);
    };
    const auto compare = [&] {
        RunPass(power);
        Cells expected;
        for (cISC4Occupant* occupant : host.occupants) {
            const auto& building = *static_cast<Building*>(occupant);
            stamp(expected, building.cells, building.type == kPowerOccupantPylon ? 0 : radius);
        }
        for (auto [x, z] : host.zones) stamp(expected, point(x, z), radius);
        for (int x = 0; x < kCells; ++x)
            for (int z = 0; z < kCells; ++z) {
                const bool wired = expected.contains({x, z});
                CHECK(power.IsWired(x, z) == wired);
                CHECK(host.SupplyValueAt(x, z) == (wired ? 1 + power.IsPowered(x, z) : 0));
            }
    };

    Building middle(7, 10, 7, 10), west(3, 10, 3, 10), east(17, 10, 17, 10);
    zone(10, 10);
    for (Building* b : {&middle, &west, &east}) Insert(host, power, *b);
    compare();
    remove(middle);
    compare();
    CHECK(power.IsWired(8, 10) && host.supply.at({8, 10}) == 1);
    remove(west);
    remove(east);
    compare();

    Building plant(0, 0, 0, 0);
    MakePlant(plant, 100);
    Insert(host, power, plant);
    zone(0, 0);
    zone(kCells - 1, kCells - 1);
    compare();
    CHECK(power.IsPowered(0, 0));
    remove(plant);
    compare();
    CHECK(!power.IsPowered(0, 0));

    zone(20, 20);
    zone(21, 20);
    host.firstOccupantQuery.reset();
    compare();
    // The two overlapping repairs must use a single search reaching both outer edges.
    CHECK(host.firstOccupantQuery && host.firstOccupantQuery->left == 20 - 3 * radius
          && host.firstOccupantQuery->right == 21 + 3 * radius);

    Insert(host, power, plant);
    std::mt19937 random(0x534332u);
    std::vector<std::unique_ptr<Building>> occupants;
    for (int pass = 0; pass < 60; ++pass) {
        for (int edit = 0; edit < 12; ++edit) {
            const int x = int(random() % kCells), z = int(random() % kCells);
            switch (random() % 3) {
            case 0:
                zone(x, z);
                zone(std::min(x + 1, kCells - 1), z);
                break;
            case 1: {
                if (occupants.empty()) break;
                const auto it = occupants.begin() + (random() % occupants.size());
                remove(**it);
                occupants.erase(it);
                break;
            }
            case 2: {
                constexpr std::uint32_t types[] = {kPowerOccupantBuilding, kPowerOccupantNetwork,
                                                   kPowerOccupantPole, kPowerOccupantPylon};
                const auto type = types[random() % 4];
                const int right = type == kPowerOccupantBuilding ? std::min(x + int(random() % 4), kCells - 1) : x;
                occupants.push_back(std::make_unique<Building>(x, z, right, z));
                occupants.back()->type = type;
                Insert(host, power, *occupants.back());
                break;
            }
            }
        }
        compare();
    }

    for (int n = 0; n < 257; ++n) zone(n % 2 ? kCells - 1 : 0, n % 2 ? kCells - 1 : 0);
    compare();
    power.Shutdown();
}
}  // namespace

int main() {
    CheckWireRepairs();
    Host host;
    cRZRandom random(7);
    auto* power = new cSC4PowerSimulator(&host, &random);
    power->AddRef();
    CHECK(power->Init());
    CHECK(power->IdleState() == 4 && !power->IsPowered(4, 4));

    Building plant(2, 2, 3, 3), near(4, 4, 4, 4), far(40, 40, 40, 40);
    MakePlant(plant, 100);
    MakeConsumer(near, 10);
    MakeConsumer(far, 5);
    host.occupants = {&plant, &near, &far};
    for (cISC4Occupant* occupant : host.occupants) power->DoOccupantInserted(occupant);
    CHECK(power->Plants().size() == 1 && power->GetPowerPlantCount() == 1 && power->GetPowerPlantCount(1) == 1);
    CHECK(power->consumers == 2 && power->totalConsumption == 15);
    {   // what stands adds up to the same, cell by cell; a total that went wrong is put back
        auto counted = power->CountConsumption();
        auto off = power->CompareConsumption(counted);
        CHECK(counted.total == 15 && off.cells == 0 && off.total == 0 && !off.negative);
        auto wrong = counted;
        for (auto& column : wrong.map) for (auto& cell : column) cell = std::int16_t(-cell);
        wrong.total = 0;
        power->SetConsumption(wrong);
        off = power->CompareConsumption(counted);
        CHECK(off.cells == 2 && off.total == -15 && off.sum == 30 && off.negative);
        power->SetConsumption(counted);
        CHECK(power->totalConsumption == 15 && power->CompareConsumption(counted).cells == 0);
    }
    CHECK(power->IsWired(0, 0) && power->IsWired(6, 6) && !power->IsWired(7, 7) && power->IsWired(38, 42));   // radius 2

    power->DoIdle();                                    // not established yet: nothing happens
    CHECK(power->IdleState() == 4);
    auto* established = new cRZMessage2Standard();
    established->AddRef();
    established->SetType(kMsgPowerCityEstablished);
    power->DoMessage(established);
    established->Release();
    RunPass(*power);
    CHECK(power->IdleState() == 4);
    CHECK(power->IsPowered(4, 4) && power->IsPowered(0, 0) && !power->IsPowered(40, 40));
    CHECK(power->GetPoweredConsumerCount() == 1 && power->GetUnpoweredConsumerCount() == 1);
    // the plant supplies 100 * 1.1 units; the grid used 10 of them, and the plant reports its share of what was used
    CHECK(power->GetMonthlyProduction() == 100 && power->GetMonthlyConsumption() == 10 && power->GetMonthlyDemand() == 10);

    std::int32_t current = -1;
    cSCPropertyHelp::GetPropertyValue(&plant.properties, kPowerPlantCurrentProduced, current);
    CHECK(current == 10);
    CHECK(power->MonthlyPower()[std::size_t(power->CurrentMonth())][1] == 10);
    CHECK((host.supply[{4, 4}] == 2 && host.SupplyValueAt(40, 40) == 1));   // the distant building is wired but unpowered
    CHECK(host.generationCost == 20);                   // booked after the flood: 10 units at 2.0 each
    CHECK(host.history[0xaa11f7ce] == 100 && host.history[0xaa11fb59] == 50);   // produced; half the consumers unpowered
    bool announced = false;
    for (std::uint32_t type : host.posted) announced |= type == kMsgPowerGridChanged;
    CHECK(announced);

    // a consumer placed on a powered cell has power at once
    Building late(5, 5, 5, 5);
    MakeConsumer(late, 1);
    host.occupants.push_back(&late);
    power->DoOccupantInserted(&late);
    CHECK((host.poweredLots.count({5, 5}) == 1 && host.poweredLots.count({40, 40}) == 0));

    // the stream keeps the grid
    PortMemoryOStream out;
    CHECK(power->Write(out));
    auto* copy = new cSC4PowerSimulator(&host, &random);
    copy->AddRef();
    PortMemoryIStream in(out.bytes().data(), out.bytes().size());
    CHECK(copy->Read(in));
    CHECK(copy->IsPowered(4, 4) && !copy->IsPowered(40, 40) && copy->IsWired(38, 42));
    CHECK(copy->GetMonthlyProduction() == 100 && copy->consumers == 3 && copy->CurrentMonth() == power->CurrentMonth());
    CHECK(copy->Plants().size() == 1 && copy->IdleState() == power->IdleState());
    copy->Release();

    {   // FindPowerPlants (i386 0x00181fc2) hands both results out with a reference each (the advisor releases them)
        cISC4Occupant* leastFunded = nullptr;
        cISC4Occupant* mostWorn = nullptr;
        SC4Percentage funding(1.0f);
        int wear = 0;
        const int before = plant.refs;
        host.explicitFunding = true;
        power->FindPowerPlants(&leastFunded, &funding, &mostWorn, &wear);
        CHECK(leastFunded == &plant && plant.refs == before + (mostWorn == &plant ? 2 : 1));
        if (leastFunded) leastFunded->Release();
        if (mostWorn) mostWorn->Release();
        CHECK(plant.refs == before);
        host.explicitFunding = false;
    }

    {   // a changed deal starts the next pass at once when it is for power, and does nothing when it is for water
        auto* deal = new cSC4NeighborDeal();
        deal->AddRef();
        auto send = [&](std::uint32_t dealType, std::uint32_t status) {
            deal->SetType(dealType);
            auto* changed = new cRZMessage2Standard();
            changed->AddRef();
            changed->SetType(kMsgPowerDealsChanged);
            changed->SetData1(status);
            changed->SetIGZUnknown(static_cast<cIGZUnknown*>(static_cast<cISC4NeighborDeal*>(deal)));
            power->DoMessage(changed);
            changed->Release();
        };
        RunPass(*power);
        CHECK(!power->RefreshRequested());
        send(0x4773ffe2, 0);
        send(kPowerDealImport, 7);
        CHECK(!power->RefreshRequested());
        send(kPowerDealImport, 0);
        CHECK(power->RefreshRequested());
        RunPass(*power);
        send(kPowerDealExport, 0);
        CHECK(power->RefreshRequested());
        RunPass(*power);
        deal->Release();
    }
    CHECK(power->GetPowerRequirement() == std::uint32_t(power->totalConsumption) && power->GetPowerRequirement() > power->GetMonthlyDemand());

    for (int cells : {256, 512}) {   // a line that turns at every cell reaches from corner to corner, in the largest city too
        Host wide;
        wide.cells = cells;
        auto* large = new cSC4PowerSimulator(&wide, &random);
        large->AddRef();
        CHECK(large->Init());
        const int last = cells - 10;
        Building source(4, 4, 5, 5), user(last + 1, last + 1, last + 1, last + 1);
        MakePlant(source, 1000);
        MakeConsumer(user, 10);
        std::vector<std::unique_ptr<Building>> line;
        for (int i = 6; i <= last; ++i)
            for (int x : {i, i + 1}) {
                line.push_back(std::make_unique<Building>(x, i, x, i));
                line.back()->type = kPowerOccupantPylon;
            }
        wide.occupants = {&source, &user};
        for (auto& wire : line) wide.occupants.push_back(wire.get());
        for (cISC4Occupant* occupant : wide.occupants) large->DoOccupantInserted(occupant);
        auto* ready = new cRZMessage2Standard();
        ready->AddRef();
        ready->SetType(kMsgPowerCityEstablished);
        large->DoMessage(ready);
        ready->Release();
        RunPass(*large);
        CHECK(large->IsPowered(user.cells.x0, user.cells.z0));
        large->Shutdown();
        large->Release();
    }

    // the plant goes: its cells are rewired from what is left and the next pass powers nothing
    host.occupants = {&near, &far, &late};
    power->DoOccupantRemoved(&plant);
    CHECK(power->Plants().empty() && power->GetPowerPlantCount() == 0 && power->RefreshRequested());
    RunPass(*power);
    CHECK(!power->IsPowered(4, 4) && power->GetPoweredConsumerCount() == 0);
    CHECK((host.supply[{4, 4}] == 1));                    // still wired (the consumers wire their neighbourhood)
    CHECK(plant.refs == 1);                             // the plant list released its reference

    {   // PostCityInit (0x26d31ec1, spec 5.6): a pole out of the occupant manager leaves the list; the cost base is the sum of the
        // remaining poles' upkeep (low 32 bits), and its change asks for a recompute
        Building kept(10, 10, 10, 10), gone(11, 10, 11, 10), plain(12, 10, 12, 10);
        kept.answersOccupant = gone.answersOccupant = true;
        gone.inManager = false;
        cSCPropertyHelp::SetPropertyValue(&kept.properties, kPowerPoleUpkeep, std::int64_t{0x100000005});   // high word dropped
        cSCPropertyHelp::SetPropertyValue(&gone.properties, kPowerPoleUpkeep, std::int64_t{7});
        cSCPropertyHelp::SetPropertyValue(&plain.properties, kPowerPoleUpkeep, std::int64_t{3});
        std::vector<cISC4Occupant*>& poles = power->Poles();
        for (cISC4Occupant* p : poles) if (p) p->Release();
        poles.clear();
        for (Building* b : {&kept, &gone, &plain}) { b->AddRef(); poles.push_back(b); }
        CHECK(!power->RefreshRequested());   // the last pass cleared it
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(0x26d31ec1);
        power->DoMessage(message);
        message->Release();
        CHECK(poles.size() == 2 && poles[0] == &kept && poles[1] == &plain);   // a pole that does not answer the QI stays
        CHECK(power->poleUpkeep == 8 && power->RefreshRequested());
        CHECK(gone.refs == 1);   // released when it left
        for (cISC4Occupant* p : poles) p->Release();
        poles.clear();
    }
    {   // 0x278e6003 (spec 5 / 5.4): the rect (d1 >> 16) - 1 .. d1 & 0xffff (x), the same of d2 (z), clamped; poles inside break and go,
        // lines are disconnected once per pole pair; data4 4 or 5 is ignored
        Building inside(5, 5, 5, 5), outside(30, 30, 30, 30), lineA(6, 6, 6, 6), lineB(6, 7, 6, 7);
        host.poles = {&inside, &outside};
        host.lines = {{&lineA, {&inside, &outside}}, {&lineB, {&inside, &outside}}};   // the same pair twice
        host.occupants = {&inside, &outside, &lineA, &lineB};
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(0x278e6003);
        message->SetData1((5u << 16) | 9u);   // x 4..9
        message->SetData2((0u << 16) | 9u);   // z -1 -> 0 ..9
        message->SetData4(4);
        power->DoMessage(message);
        CHECK(host.broken.empty() && host.disconnected.empty());   // data4 4: ignored
        message->SetData4(0);
        power->DoMessage(message);
        message->Release();
        CHECK(host.broken.size() == 1 && host.broken[0] == &inside);
        CHECK(host.disconnected.size() == 1 && host.disconnected[0].first == &inside && host.disconnected[0].second == &outside);
        host.poles.clear();
        host.lines.clear();
    }
    {   // AgePowerPlant (i386 0x001821de): past the failure limit with failure flags the plant's lot is demolished with flags | 0x300,
        // its radiation (0xaa5c04c5 amount, 0xaa5c04c8 radius) released, and a nuclear plant (type 5) posts 0xaa552f77; without
        // flags it is only distressed; without a lot nothing happens; no radius: no radiation and no message
        Building nuke(20, 20, 21, 21);
        MakePlant(nuke, 50);
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, kPowerPlantPowerType, std::int32_t(5));
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xc910b4cf, 1.5f);   // wear
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xea1cf221, 0.9f);   // distress limit
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xea1cf222, 1.0f);   // failure limit
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xaa5c04c5, 40.0f);  // radiation amount
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xaa5c04c8, 6.0f);   // radiation radius
        power->AgePowerPlant(&nuke);                          // no failure flags: distressed only
        CHECK(host.distressed == 1 && host.destroyed.empty());
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0x6a43150f, std::uint32_t(0x4));
        power->AgePowerPlant(&nuke);
        CHECK(host.distressed == 1);
        CHECK(host.destroyed.size() == 1 && host.destroyed[0].first == &nuke && host.destroyed[0].second == 0x304);
        CHECK(host.radiation.size() == 1 && host.radiation[0].first == 40.0f && host.radiation[0].second == 6.0f);
        CHECK(host.plantMessages.size() == 1 && host.plantMessages[0].first == 0xaa552f77 && host.plantMessages[0].second == &nuke);
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, kPowerPlantPowerType, std::int32_t(1));   // coal: no message
        power->AgePowerPlant(&nuke);
        CHECK(host.destroyed.size() == 2 && host.radiation.size() == 2 && host.plantMessages.size() == 1);
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, 0xaa5c04c8, 0.0f);   // no radius: nothing released
        power->AgePowerPlant(&nuke);
        CHECK(host.destroyed.size() == 3 && host.radiation.size() == 2);
        host.hasLot = false;                                  // no lot under it: nothing
        power->AgePowerPlant(&nuke);
        CHECK(host.destroyed.size() == 3 && host.distressed == 1);
        host.hasLot = true;
    }
    {   // 0xc2c09554 with the nuclear free zone (0xe0d0722e) going on: the nuclear plants' lots go in one call (flags 1) and a
        // current place-lot tool (0x88f154fb) is dropped; another ordinance, or the zone going off, does nothing
        Building nuke(30, 30, 31, 31);
        MakePlant(nuke, 50);
        cSCPropertyHelp::SetPropertyValue(&nuke.properties, kPowerPlantPowerType, std::int32_t(5));
        host.occupants.push_back(&nuke);
        power->DoOccupantInserted(&nuke);
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(0xc2c09554);
        message->SetData1(0xe0d0722e);
        message->SetData2(0);
        power->DoMessage(message);
        message->SetData1(0x12345678);
        message->SetData2(1);
        power->DoMessage(message);
        CHECK(host.destroyedGroups.empty() && host.droppedTools.empty());
        message->SetData1(0xe0d0722e);
        power->DoMessage(message);
        message->Release();
        CHECK(host.destroyedGroups.size() == 1 && host.destroyedGroups[0].size() == 1 && host.destroyedGroups[0][0] == &nuke);
        CHECK(host.groupFlags.size() == 1 && host.groupFlags[0] == 1);
        CHECK(host.droppedTools.size() == 1 && host.droppedTools[0] == 0x88f154fb);
        power->DoOccupantRemoved(&nuke);
        host.occupants.pop_back();
    }
    CHECK(power->Shutdown());
    power->Release();
    {   // a city larger than 256: the grid is marked to its end, past the original's 600 rounds
        Host big;
        cSC4PowerSimulator* grid = WindingCity(big, random, 1024, 40, 340);
        Building first(40, 40, 41, 41), second(100, 80, 101, 81), middle(340, 50, 340, 50), end(340, 80, 340, 80);
        MakePlant(first, 100);
        MakePlant(second, 100);
        MakeConsumer(middle, 10);   // 310 cells along the wire from the first plant
        MakeConsumer(end, 5);       // 940
        Insert(big, *grid, first);
        Insert(big, *grid, middle);
        Insert(big, *grid, end);
        RunPass(*grid);
        CHECK(grid->IsPowered(340, 80) && grid->GetMonthlyDemand() == 15);
        Insert(big, *grid, second);   // 700 cells from the first: the same grid, so the demand counts once
        RunPass(*grid);
        CHECK(grid->GetMonthlyDemand() == 15 && grid->GetPoweredConsumerCount() == 2);
        grid->UpdatePowerGrid(200, 39);   // an unwired seed (a neighbour connection) beside the wire stays unwired
        CHECK(grid->IsMarked(340, 80) && !grid->IsWired(200, 39));
        grid->SetWireBits({500, 1022, 500, 1022});   // the last row but one, wired on only to the row below it
        grid->SetWireBits({500, 1023, 600, 1023});
        grid->UpdatePowerGrid(500, 1022);
        CHECK(grid->IsMarked(600, 1023));
        CHECK(grid->Shutdown());
        grid->Release();
    }
    {   // at 256 and below the original's limit stays
        Host small;
        cSC4PowerSimulator* grid = WindingCity(small, random, 256, 20, 240);
        Building plantAt(20, 40, 21, 41), end(240, 80, 240, 80);
        MakePlant(plantAt, 100);
        MakeConsumer(end, 5);       // 700 cells along the wire
        Insert(small, *grid, plantAt);
        Insert(small, *grid, end);
        RunPass(*grid);
        CHECK(grid->IsPowered(20, 40) && !grid->IsPowered(240, 80));
        CHECK(grid->Shutdown());
        grid->Release();
    }
    std::printf(failures ? "FAILED\n" : "sc4_powersimulator: all passed\n");
    return failures ? 1 : 0;
}
