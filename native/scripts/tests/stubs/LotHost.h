// The lot host of the lot test, also for the simulator test's real lot.
#pragma once
#include <array>
#include "sc4/Lot.h"
namespace {
using namespace sc4;
class Config final : public cISC4LotConfigurationRef {
public:
    explicit Config(std::uint32_t id) : id_(id) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    std::uint32_t GetID() const override { return id_; }
    std::uint32_t id_, refs_ = 0;
};
class StubLotHost final : public ILotHost {
public:
    LotBuildingProfile profile;
    Config config{0x777};
    int day = 100;
    int roadCalls = 0;
    bool road = true;
    int messages = 0;
    std::uint32_t lastMessage = 0;
    std::uint8_t ZoneTypeAt(int x, int z) override { return static_cast<std::uint8_t>(x + z); }
    std::int32_t SimulatorDay() override { return day; }
    float TerrainAltitude(float, float) override { return 270.0f; }
    const LotBuildingProfile* BuildingProfile(std::uint32_t t) override { return t ? &profile : nullptr; }
    float SlopeOf(const cSC4Lot&) override { return 1.5f; }
    std::uint32_t DeveloperType(std::uint32_t purpose, std::int32_t wealth) override { return purpose * 0x100 + wealth; }
    void OnDeveloperLotAbandoned(std::uint16_t) override {}
    std::uint8_t LandValueAt(int a, int b) override { return static_cast<std::uint8_t>(a + b); }
    std::uint32_t RandomPercent() override { return 42; }
    cISC4LotConfigurationRef* LotConfigurationById(std::uint32_t id) override { return id == 0x777 ? &config : nullptr; }
    void PostLotMessage(std::uint32_t m, const cSC4Lot&, std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t) override { ++messages; lastMessage = m; }
    void SetLotHighlight(int, int, bool, float) override {}
    std::array<std::int32_t, 3> trafficJobs{}, buildingJobs{};
    bool modsChangeJobs = false;
    std::int32_t TrafficJobs(const cSC4Lot&, int kind) override { return trafficJobs[std::size_t(kind)]; }
    void SetTrafficJobs(const cSC4Lot&, int kind, std::int32_t jobs) override { trafficJobs[std::size_t(kind)] = jobs; }
    bool ModsChangeJobs() override { return modsChangeJobs; }
    bool failedFirst = false;   // the setting realistic.failedfirst
    bool FailedFirst() override { return failedFirst; }
    float ResidentialTravelFactor(int, int) override { return 1.0f; }
    float TravelVolumeFactor() override { return 1.0f; }
    void TravelDistribution(int, float out[3]) override { out[0] = 0.5f; out[1] = 0.5f; out[2] = 0; }
    void JobsPerOccupant(float out[4], int) override { out[1] = 1; out[2] = 2; out[3] = 3; }
    void ExemplarJobs(const cSC4Lot&, float* out) override { for (std::size_t i = 0; i < 3; ++i) out[i + 1] = float(buildingJobs[i]); }
    bool ExemplarProperty(const cSC4Lot&, std::uint32_t, std::int32_t&) override { return false; }
    bool PowerRequirementExceeded(const cSC4Lot&, const LotBuildingProfile&, bool& available) override { available = false; return false; }
    bool TrafficHasJobAccess(const cSC4Lot&, int) override { return false; }
    bool awaitsNumber = false;
    bool AwaitsNetworkNumber(const cSC4Lot&) override { return awaitsNumber; }
    void NeighborLots(const cSC4Lot&, int, std::vector<cSC4Lot*>&) override {}
    void GetLotOccupants(const cSC4Lot&, std::vector<cIGZUnknown*>&) override {}
    bool RoadAccessCells(const cSC4Lot&, int) override { ++roadCalls; return road; }
    bool IsFerryTerminal(const cSC4Lot&) override { return false; }
    bool FerryTerminalRoadAccess(const cSC4Lot&) override { return false; }
    cIGZUnknown* building = nullptr;
    cIGZUnknown* FindBuildingOccupant(const cSC4Lot&) override { return building; }
    void WriteSerializable(cIGZOStream& s, cIGZUnknown* o) override { s.SetUint8(o ? 1 : 0); }
    cIGZUnknown* ReadSerializable(cIGZIStream& s, std::uint32_t) override { std::uint8_t b = 0; s.GetUint8(b); return nullptr; }
};
}
