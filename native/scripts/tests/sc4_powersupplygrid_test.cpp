// The power simulator's supply grid in a city file (app/NativePowerSupplyGrid.h): a city saved before its first power pass still
// writes the grid the original's Init creates (cSC4SimGrid<uint8> 0x49b9e602, instance 0x49d5bc86, cells x cells, zeroed), never a
// null reference; the original's UpdatePoweredLots calls through that reference without a check. Saved through the city file's
// serializer (cSC4COMSerializer: the simulator as a class object, the grid as the class object it references).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

#include "app/NativePowerSupplyGrid.h"
#include "rz/cRZRandom.h"
#include "rz/cRZString.h"
#include "sc4/DBSegment.h"
#include "sc4/PowerSimulator.h"
#include "sc4/cSC4SimGrid.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
constexpr int kCells = 64;
constexpr std::uint32_t kSimGridUint8ClassId = 0x49b9e602, kSupplyGridInstance = 0x49d5bc86;

struct GridCity final : ISimGridCity {
    std::int32_t CitySizeXInCells() const override { return kCells; }
    std::int32_t CitySizeZInCells() const override { return kCells; }
    float CellSizeXMeters() const override { return 16.0f; }
    float CellSizeZMeters() const override { return 16.0f; }
};

// The native host's file hooks: the department and the supply grid as references (app/NativePower.cpp).
class Host final : public IPowerHost {
public:
    native::PowerSupplyGrid supply;
    int supplyValues = 0;
    int CityCellsX() override { return kCells; }
    int CityCellsZ() override { return kCells; }
    float CellSizeX() override { return 16.0f; }
    float CellSizeZ() override { return 16.0f; }
    void OccupantsInRect(const PowerRect&, std::vector<cISC4Occupant*>&) override {}
    bool WireCell(cISC4Occupant*, int&, int&) override { return false; }
    bool IsZoned(int, int) override { return false; }
    void SetSupplyValue(int, int, std::uint8_t) override { ++supplyValues; }   // only a power pass writes supply values
    float OrdinancePowerFactor() override { return 1.0f; }
    PowerPlantBudgetEntry GetPlantBudgetEntry(cISC4Occupant*) override { return {}; }
    float DepartmentFundingFraction() override { return 1.0f; }
    void WriteDepartment(cIGZOStream& stream) override { SC4WriteGZSerializable(stream, nullptr); }
    void WriteSupplyGrid(cIGZOStream& stream) override { supply.Write(stream, CityCellsX()); }
};

std::uint32_t U32(const std::vector<std::uint8_t>& b, std::size_t at) {
    std::uint32_t v = 0;
    if (at + 4 <= b.size()) std::memcpy(&v, b.data() + at, 4);
    return v;
}

std::vector<std::uint8_t> RecordBytes(cSC4DBSegment* seg, const cGZPersistResourceKey& key) {
    std::vector<std::uint8_t> out;
    cISC4DBSegmentIStream* is = nullptr;
    if (!seg->OpenIStream(key, &is) || !is) return out;
    std::uint8_t b = 0;
    while (is->GetUint8(b)) out.push_back(b);
    seg->CloseIStream(is);
    is->Release();
    return out;
}
}  // namespace

int main() {
    GridCity gridCity;
    SetSimGridCity(&gridCity);
    Host host;
    cRZRandom random(7);
    auto* power = new cSC4PowerSimulator(&host, &random);
    power->AddRef();
    CHECK(power->Init());

    // a plant and a row of poles wire their cells; the city is not established, so no power pass runs
    power->SetWireBits(PowerRect{2, 2, 3, 3});
    power->SetWireBits(PowerRect{4, 3, 20, 3});
    CHECK(power->IsWired(2, 2) && power->IsWired(20, 3) && !power->IsWired(30, 30));
    CHECK(host.supplyValues == 0 && host.supply.Get() == nullptr);

    // saved at once: the simulator as a class object of the city file, its supply grid as the object it references
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = std::string(tmp && *tmp ? tmp : "/tmp") + "/sc4_powersupplygrid_" + std::to_string(getpid()) + ".sc4";
    const cGZPersistResourceKey top{0x90909090, 0xa0a0a0a0, 1};
    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef(); seg->Init();
        cRZString p(path.c_str()); seg->SetPath(p);
        CHECK(seg->Open(false, true));
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(top, &os, true) && os);
        if (os) {
            CHECK(SC4WriteGZSerializable(*os, static_cast<cIGZSerializable*>(power)));
            CHECK(seg->CloseOStream(os));
            os->Release();
        }
        CHECK(seg->Close());   // SaveClassObjects
        seg->Release();
    }

    cSC4DBSegment* seg = new cSC4DBSegment();
    seg->AddRef(); seg->Init();
    cRZString p(path.c_str()); seg->SetPath(p);
    CHECK(seg->Open(true, false));
    // the 0x0990c005 class record: size, crc, id, then Write: version 6, department reference (null), 15 words of totals
    // (one of them the 64-bit pole upkeep), then the supply grid reference (id, class id)
    const std::vector<std::uint8_t> sim = RecordBytes(seg, {kGZCLSID_cSC4PowerSimulator, kClassObjectGroup, 0});
    const std::size_t supplyAt = 12 + 2 + 4 + 15 * 4;
    CHECK(sim.size() > supplyAt + 8);
    const std::uint32_t supplyId = U32(sim, supplyAt);
    CHECK(supplyId != 0);
    CHECK(U32(sim, supplyAt + 4) == kSimGridUint8ClassId);
    // the 0x49b9e602 class record holds that grid: version 1, initialised, class, instance 0x49d5bc86, tract size 1,
    // shift 0, cells x cells, then the widths and one zeroed byte per cell
    const std::vector<std::uint8_t> grid = RecordBytes(seg, {kSimGridUint8ClassId, kClassObjectGroup, 0});
    CHECK(grid.size() == 12 + 2 + 1 + 6 * 4 + 4 * 4 + std::size_t(kCells * kCells));
    CHECK(U32(grid, 0) == grid.size() && U32(grid, 8) == supplyId);
    CHECK(U32(grid, 15) == kSimGridUint8ClassId && U32(grid, 19) == kSupplyGridInstance);
    CHECK(U32(grid, 23) == 1 && U32(grid, 27) == 0 && U32(grid, 31) == std::uint32_t(kCells) && U32(grid, 35) == std::uint32_t(kCells));
    bool zeroed = grid.size() > 55;
    for (std::size_t i = 55; i < grid.size(); ++i) zeroed &= grid[i] == 0;
    CHECK(zeroed);
    seg->Close();
    seg->Release();
    unlink(path.c_str());

    // the host keeps the grid it wrote; a second Ensure keeps it
    cSC4SimGrid<std::uint8_t>* written = host.supply.Get();
    CHECK(written && written->GetInstanceID() == kSupplyGridInstance && written->GetTractCountX() == kCells);
    written->SetTractValue(3, 4, 2);   // a powered cell must survive a second Ensure (no in-place reset)
    host.supply.Ensure(kCells);
    CHECK(host.supply.Get() == written && written->GetTractValue(3, 4) == 2);

    power->Shutdown();
    power->Release();
    host.supply.Release();
    SetSimGridCity(nullptr);
    if (failures) { std::printf("%d failures\n", failures); return 1; }
    std::printf("sc4_powersupplygrid: ok\n");
    return 0;
}
