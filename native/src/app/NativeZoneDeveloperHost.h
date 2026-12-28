// The native IZoneDeveloperHost and the lot developer's base-texture services (NativeZoneDeveloperHost.cpp).
#pragma once
#include <cstdint>

namespace sc4 { class cSC4City; class cSC4Lot; class cISC4Occupant; class IZoneManagerHost; }

namespace native {
void NativeConstructionModShare(float& changed, float& whole);   // IBuildingDevelopmentSimHost::ConstructionModShare

// Installs both on the loaded city and initialises its zone developer; true when it came up.
// The zone developer's and the lots' services (before the city initializes its components).
void InstallZoneDeveloperServices();
// The zone manager's host (cell counts, the zone tunables exemplar, the stream services); NativeSimHosts installs it in
// gzcom::GetSimHosts() before the city creates its zone manager.
sc4::IZoneManagerHost* NativeZoneManagerHost();
bool InstallZoneDeveloperHost(sc4::cSC4City* city);

// The network types (bit n = network type n) of the first network occupant on a city cell; 0 when the cell has none.
std::uint32_t NativeNetworkTypesAt(int x, int z);
// cSC4LotDeveloper::GetAreaSlope over an inclusive cell rect {x0, z0, x1, z1} (0 without the lot developer).
sc4::cSC4Lot* NativeLotAtCell(int x, int z, bool exactCell);   // the zone developer's lot map (lot manager vslot 0x28)
void NativeDeleteLot(sc4::cSC4Lot* lot);
bool NativeForceEmptyLotBaseTextures();
// spLotManager vslot 0x48 GetLotSavvyTerrainAltitude: a lot's altitude where a lot is (onLot), else the terrain's.
bool NativeLotSavvyAltitude(float x, float z, float& altitude, bool& onLot);                         // spLotDeveloper vslot 0xb8 GetForceEmptyLotBaseTextures                        // lot manager slot 24 DeleteLot
float NativeAreaSlope(const std::int32_t rect[4], bool includeWater);
// cSC4RealisticOccupantFilter with its three flags clear (occupant-manager.md §13.2.3): the default filter's test, then not in
// group 0x5001 (zots, signs), not a lot base texture on an empty lot, not a signpost or text decal prop.
bool NativeRealisticOccupant(sc4::cISC4Occupant* occupant);

}  // namespace native
