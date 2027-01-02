// The underground network hosts on the city (NativeUnderground.cpp).
#pragma once
#include <cstdint>

namespace native {

// The underground tool's and the underground occupant's hosts (replace the neutral load-time hosts).
void InstallUndergroundHosts();
// Kit command `pipecells X Z`: the pipes (count, pipe edges, network flags) and other network pieces on the 3x3 cells around.
void NativeUndergroundCellsReport(int x, int z);
// Kit command `subways [N]`: the city's subway pieces (cSC4SubwayOccupant) and subway connections (cSC4SubwayConnectionOccupant):
// the counts, then the first N of each (cell, piece, rotation, edges, flags, model) and each connection's cell and joined pieces;
// with "paths", each listed piece's train paths (builds its path info) and the traffic simulator's subway connections there.
void NativeSubwayReport(int limit, bool paths = false);
// subwayroute X0 Z0 X1 Z1 ALLOWED START: one traffic path search between two cells with the given travel types
// (app/NativeTrafficAutomata.cpp)
void NativeSubwayRouteReport(int x0, int z0, int x1, int z1, std::uint32_t allowed, std::uint32_t start);
// modesplit [LABEL]: the commute mode split of the traffic simulator's current trips (app/NativeTrafficAutomata.cpp)
void NativeModeSplitReport(const char* label);
// slowcars [LABEL]: the passing cars and their steps in jams (mod "realistic"; app/NativeTrafficAutomata.cpp)
void NativeSlowCarsReport(const char* label);
void NativeParkCountReport(const char* label);
// truckload [LABEL]: car_cells counts commuters even with the carpool ordinance. freight_minutes covers the current round so far.
void NativeTruckLoadReport(const char* label);
// parkprobe [LABEL] [walkcar] [exact]: the commuters' jobs searched again without and with a time to park
void NativeParkProbeReport(const char* label, bool walkCar, bool exact);
// shopprobe [LABEL] [check] [PERCENT]: shopping trips measured only; `check`: 100 of their routes tested; PERCENT: how many of
// the blocks with shop jobs are centres (10)
void NativeShopProbeReport(const char* label, bool check, int centrePercent, bool kept);
// outofwork [X0 Z0 X1 Z1]: Realistic City's counts of workers without a job, or the query lines of the homes on a cell rectangle
void NativeOutOfWorkReport(int year, const int* homes);
void NativeTripRectReport(int x0, int z0, int x1, int z1);
void NativeCellConnectionReport(int x0, int z0, int x1, int z1);
void NativeTripProbeReport(int x0, int z0, int x1, int z1, int destinationFlag);
// routeparity [N]: stored commuter routes searched again toward their destinations (app/NativeTrafficAutomata.cpp)
void NativeRouteParityReport(int limit);
// freightprobe X0 Z0 X1 Z1: the freight destinations and one freight search from a lot rect (app/NativeTrafficAutomata.cpp)
void NativeFreightReport(int x0, int z0, int x1, int z1);

}  // namespace native
