// cSC4GrowthDeveloper for the building development host, as an opaque handle (NativeGrowthDevelopers.cpp says why).
#pragma once

#include <cstdint>
#include <string>

#include <array>
#include <list>
#include <vector>

#include "sc4/GrowthItem.h"

class cIGZUnknown;
namespace sc4 { class IQueryGrowthDeveloper; class cISCPropertyHolder; class cSC4LotConfiguration; class cISC4LotConfigurationFilter; template <class T> class cSC4SimGrid; class cSC4GrowthDeveloper; class cSC4Demand; struct TractGrowthRecord; struct TractGrowthAttemptRecord; struct QueryDesirabilityTerms; }

class cIGZPersistDBSegment;
namespace native {

void* NewGrowthDeveloper();                                          // new cSC4GrowthDeveloper, one reference
void* AdoptGrowthDeveloper(cIGZUnknown* object);                     // a loaded cSC4GrowthDeveloper, one more reference; null if not one
void ReleaseGrowthDeveloper(void* developer);                        // Shutdown (vslot 0x10), then one Release
// The current city's developers (the building development simulator's map, NativeBuildingDevelopment.cpp)
std::vector<void*> CityGrowthDeveloperHandles();
void* CityGrowthDeveloperHandleOfType(std::uint32_t type);   // the first of those whose subtype is `type` (or null)
bool GrowthDeveloperInit(void* developer, sc4::cISCPropertyHolder* exemplar);   // vslot 0x18
void GrowthDeveloperStartMapUpdate(void* developer);                 // vslot 0xd8
bool GrowthDeveloperMapUpdateFinished(void* developer);              // vslot 0xe0
std::uint32_t GrowthDeveloperSubType(void* developer);               // vslot 0x30
bool GrowthDeveloperListsValid(void* developer);                     // vslot 0x50
const std::vector<sc4::GrowthItem>& GrowthDeveloperGrowthList(void* developer);   // vslot 0x58: the developer's own list
float GrowthDeveloperActiveDemand(void* developer);                  // vslot 0x90 -> demand vslot 0x60
std::int32_t GrowthDeveloperPurpose(void* developer);                // vslot 0x38
void GrowthDeveloperDeclineList(void* developer, std::vector<std::array<std::int32_t, 3>>& out);   // vslot 0x60 {x, z, style}
// cSC4TractDeveloper::Decline for one developer's tract (the decline plan's outcome); the capacity abandoned
int NativeTractDecline(void* developer, int tractX, int tractZ, std::uint8_t flag);
// The developer as a COM object (its cISC4GrowthDeveloper view): what the building development simulator's record references.
cIGZUnknown* GrowthDeveloperObject(void* developer);
sc4::cSC4GrowthDeveloper* GrowthDeveloperOfType(std::uint32_t type); // the developer of one developer type (or null)
// The debug query's read-outs of one developer type: its max capacity (0x40), capacity (0x38) and desirability (0x34) maps at a
// cell, and its subtype (0x18); false when the type has no developer.
bool GrowthDeveloperCell(std::uint32_t type, int x, int z, std::uint16_t& maxCapacity, std::uint16_t& capacity, std::int16_t& desirability);
bool GrowthDeveloperSubType(std::uint32_t type, std::uint32_t& subType);
// the detailed debug dump's desirability terms of a developer type and its tract maps (NativeGrowthDevelopers.cpp)
bool GrowthDeveloperDesirabilityTerms(std::uint32_t type, sc4::QueryDesirabilityTerms& out);
void GrowthDeveloperTractValues(std::uint32_t type, int tractX, int tractZ, std::int16_t& population, std::uint16_t& capacity,
                                std::uint16_t& maxCapacity, std::int16_t& desirability);
// cSC4TractDeveloper::Grow for one developer's tract (NativeTractDevelopment.cpp); > 0 when something was built
bool NativeLotConfigurationsByFilter(std::vector<sc4::cSC4LotConfiguration*>& out, sc4::cISC4LotConfigurationFilter* filter);   // manager vslot 0x48
int NativeTractGrow(void* developer, int tractX, int tractZ, std::uint8_t style);
// the debug query's build records: building development vslot 0x8c GetTractDeveloper -> GetLastSuccessfulBuild / GetLastFailedBuild
const sc4::TractGrowthRecord* NativeLastSuccessfulBuild(int x, int z, const std::list<std::uint32_t>& types);
const sc4::TractGrowthAttemptRecord* NativeLastFailedBuild(int x, int z, std::uint32_t type);
// cSC4TractDeveloper::UpdatePopulation for one developer's tract (building development vslot 0x118 -> tract developer vslot 0x38).
void NativeTractUpdatePopulation(void* developer, int tractX, int tractZ);
void InstallTractDeveloperHost();
const sc4::cSC4SimGrid<std::int16_t>* NativeEmptyBuildingMap(bool renew);   // port (mod "realistic"): IGrowthDeveloperHost::EmptyBuildingMap (NativeTractDevelopment.cpp)
void TractDevelopmentCityClosed();   // the closing city's growth developer views (NativeTractDevelopment.cpp)
void NativeDeclineReport();   // kit verb "decline": lots by state, abandonments and reoccupations
void NativeGrowTractReport(std::uint32_t developerType, int cellX, int cellZ);   // kit verb "growtract": Grow on one cell's tract, with the outcome counts
bool NativeWriteDemandCounted(cIGZPersistDBSegment* segment);   // the figures the demand totals were counted with, in the city file
void NativeReadDemandCounted(cIGZPersistDBSegment* segment);    // and the correction when those figures changed since
void NativeDemandTotalsReport();   // kit verb "demandtotals": the demand totals beside what the city's buildings account for
void NativeLotsRectReport(int x0, int z0, int x1, int z1);   // kit verb "lotsrect": the zoned lots overlapping a cell rectangle
// The demand simulator's view (NativeDemandHost.cpp): the zone kind (+0x28, 1..3), the source demand channel, the desirability at a
// cell, every developer.
std::uint32_t GrowthDeveloperKind(void* developer);
sc4::cSC4Demand* GrowthDeveloperDemandChannel(void* developer);
std::int16_t GrowthDeveloperDesirabilityAt(void* developer, unsigned x, unsigned z);
sc4::cSC4SimGrid<std::int16_t>* GrowthDeveloperDesirabilityMap(std::uint32_t developerType);   // the land value simulator
sc4::cSC4SimGrid<std::int16_t>* GrowthDeveloperPopulationMap(std::uint32_t developerType);     // the residential simulator
// The residential simulator's maps for the growth developers (NativeSimHosts.cpp): proximity by wealth 1..3 (slot 5), the school /
// hospital grade maps (slots 39 / 40).
sc4::cSC4SimGrid<std::uint8_t>* NativeResidentialProximityMap(int wealth);
sc4::cSC4SimGrid<float>* NativeResidentialGradeMap(bool school);
std::vector<void*> AllGrowthDevelopers();
void InstallDemandSimulatorHost();   // NativeDemandHost.cpp
void InstallLotConfigurationHosts();   // NativeLotConfigHost.cpp: the lot configuration manager and the lot configurations   // the demand simulator's IDemandSimulatorHost (DEMAND-1)   // the tract developer's ITractDeveloperHost (growth layer 3)

// The land value simulator's maps (NativeGrowthMaps.cpp)
sc4::cSC4SimGrid<std::uint8_t>* NativeTotalLandValueMap();
sc4::cSC4SimGrid<std::uint8_t>* NativeIntrinsicLandValueMap();
sc4::cSC4SimGrid<float>* NativeSlopeMap();

void InstallGrowthDeveloperHost();
// cSC4ViewInputControlQuery::FindBestDeveloper (Mac i386 0x0020eab6) as the query host answers it: the developer of `developerType`
// when the lot has a building (non-zero type), else the zone's developer with the highest estimated desirability at the cell (ties:
// the larger active demand); zones 1-9 only. Null when none. The result is a session-long adapter over the city's developer.
sc4::IQueryGrowthDeveloper* NativeQueryGrowthDeveloper(std::uint32_t developerType, std::uint32_t zoneType, int cellX, int cellZ);
// " subtype:growth/decline" per developer ('!' when the lists are not valid yet), for SC4_SIMDEBUG
std::string GrowthDevelopersSummary();   // the growth developers' IGrowthDeveloperHost (growth layer 2)

}  // namespace native
