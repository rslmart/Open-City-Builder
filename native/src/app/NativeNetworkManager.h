// The network manager's native side: its host (the services the original's cSC4NetworkManager reaches directly), its view of
// the network pieces and its road-class tools, through which demolition reaches cSC4NetworkTool::DestroyOccupantsAndResolve.
#pragma once
#include <cstdint>
#include <vector>

namespace sc4 { class cSC4NetworkOccupant; class cSC4NetworkTool; }

namespace native {

// Installs the network manager's host, its occupant view provider and the path info factory (before a city loads: the
// manager's constructor reads its ini and its Init registers its messages and makes its tools through the host).
void InstallNetworkManagerHost();
// The read-only kit verb `netmanager`: what the host answers (message server, ini, language flag, night) and the city manager's
// remap tables, tools and filters.
void PrintNetworkManagerHost();
void NativeLayPowerLine(int x1, int z1, int x2, int z2);   // NativePowerLineTool.cpp: kit verb `powerline`
void NativePowerPoleReport(int x0, int z0, int x1, int z1);   // NativePowerLineTool.cpp: kit verb `poles`
// The pipe tool (cSC4PipeTool) and the subway tool (cSC4SubwayTool), kept for the program (their destructors trap):
// `held` picks the one the player draws with, else the network manager's own. Borrowed.
sc4::cSC4NetworkTool* NativePipeTool(bool held);
sc4::cSC4NetworkTool* NativeSubwayTool(bool held);
// The network manager's GetAllIntersectionPieces for a piece: the other network pieces, one reference each.
void NetworkIntersectionPieces(sc4::cSC4NetworkOccupant* occupant, std::vector<sc4::cSC4NetworkOccupant*>& out);
// The city network manager's MapShadowTexture (its shadow remap tables), or 0 without a city.
std::uint32_t CityMapShadowTexture(std::uint32_t instance, std::uint8_t& rotation, std::uint32_t networkFlags, std::uint32_t raisedEdges);

}  // namespace native
