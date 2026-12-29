// The native host of cSC4BuildingDevelopmentSimulator (NativeBuildingDevelopment.cpp).
#pragma once
#include <cstdint>

#include <functional>
#include <list>
#include <vector>

#include "rz/cRZAutoRefCount.h"

namespace sc4 { class cSC4LotConfiguration; class cSC4BuildingDevelopmentSimulator; struct BuildingProfile; class cSC4Demand; struct DemandBuildingProfile; class cISC4BuildingOccupant; class cISC4Occupant; }
struct cGZPersistResourceKey;

namespace native {

// Replaces the generated neutral host; installed before the city's components Init.
void InstallBuildingDevelopmentHost();
sc4::cSC4BuildingDevelopmentSimulator* NativeBuildingDevelopmentSimulator();   // the city's (SL::spBuildingDevelopmentSim), null without a city
std::uint32_t NativeGrowthScale();   // the hugegrowth mod's k, as that simulator latched it; 1 without a city
float NativeStagePopulationMultiplier(int difficulty);   // the BDS table 0x47e2c383 at a difficulty (1 without a city / past its end)

// The building development simulator's catalogue for the growth developers' host (NativeGrowthDevelopers.cpp cannot include
// BuildingDevelopmentSimulator.h: the headers clash). Null / 0 / false without a city or a building development simulator.
sc4::cISC4BuildingOccupant* NativeAddNewBuildingOccupant(std::uint32_t type, float position[3], int rotation);   // vslot 0x1c
const sc4::BuildingProfile* NativeBuildingProfile(std::uint32_t buildingType);            // vslot 0x138
float NativeMaxCapacity(int zoneType, std::uint32_t purpose, std::uint32_t wealth);      // vslot 0x168
void NativeSpecialBuildings(std::list<cRZAutoRefCount<sc4::cISC4Occupant>>& out);              // vslot 0x160
sc4::cSC4Demand* NativeDemandChannel(std::uint32_t type, std::uint32_t keyOffset);       // SL::spDemandSim vslot 0x30
bool NativeWorkersForMoreJobs();   // the city and its neighbours have fewer than 1.1 jobs per worker (ITractDeveloperHost::WorkersForMoreJobs)
std::uint32_t NativeDeveloperType(std::uint32_t purpose, std::int32_t wealth);           // GetDeveloperType_Static
std::uint32_t NativeDeveloperWealth(std::uint32_t developerType);                          // GetWealth_Static
void NativeAllBuildingTypes(std::vector<std::uint32_t>& out);
bool NativeBuildingKeyFromType(std::uint32_t type, cGZPersistResourceKey& key);
std::int32_t NativeDayOfLastSuccessfulBuild(std::uint32_t developerType);
bool NativeCheatDebugGrowth();   // vslot 0xe4 (i386) CheatDebugGrowth: the tract developer keeps its attempt records only with it
const sc4::DemandBuildingProfile* NativeDemandBuildingProfile(std::uint32_t buildingType);   // the census's copy of the profile
void NativeEnsureBuildingCatalogue();   // cSC4BuildingDevelopmentSimulator::StaticInit (idempotent)
bool NativeIsBuildingType(std::uint32_t id);                                           // IsBuildingTypeValid
const char* NativeBuildingExemplarName(std::uint32_t type);                           // vslot 0x94 GetExemplarName ("" without a city)
bool NativeIsBuildingFamily(std::uint32_t id);                                         // IsBuildingFamilyTypeValid
void NativeBuildingsInFamily(std::uint32_t family, std::vector<std::uint32_t>& out);   // GetBuildingTypesByFamily
bool NativeIsBuildingInFamily(std::uint32_t type, std::uint32_t family);
bool NativeRetainingWallExists(std::uint32_t id);                                      // GetLotRetainingWallKeyFromType
bool NativeBuildingFitsInZone(std::uint32_t buildingPurpose, std::uint32_t zoneType);    // @ 0x100150a86
std::uint16_t NativeFreeConstructionResources();                                       // vslot 0x180
void NativeAddConstructionModShare();                                                  // after a load
bool NativeClaimConstructionResources(std::uint16_t amount);                           // vslot 0x190
void NativeReleaseConstructionResources(std::uint16_t amount);                         // vslot 0x198
bool NativeBuildingCheat(int which);   // 0 CheatIgnorePlumbing (0x1b0), 1 CheatIgnorePower (0x1b8), 2 CheatIgnoreCaps (0x1c0)
// Kit verbs (read only): `buildingcosts TEXT` = the catalogue's construction and monthly costs of the buildings whose name
// contains TEXT (and how many carry a monthly cost); `zonecapacity` = the zone capacity map (GetMaxCapacity per zone type).
void NativeBuildingCostReport(const char* match);
// SL::spLotConfigurationManager vslot 0x50 GetLotConfigurationMap: every loaded lot configuration (NativeLotConfigHost.cpp).
void NativeForEachLotConfiguration(const std::function<void(sc4::cSC4LotConfiguration*)>& fn);
void NativeZoneCapacityReport();

}  // namespace native
