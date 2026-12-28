// Native hosts of the city simulators that ran on the city probe's bindings (NativeSimHosts.cpp).
#pragma once

namespace native {
void InstallNativeSimHosts();   // before the city's components are created
void ProtectionPostCityInit();  // after a load: the station and jail lists against the city's buildings
void ModsPostCityInit();         // after a load: the saved sums of buildings' numbers, where a mod changes or changed those (NativeZoneDeveloperHost.cpp)
void NativeProtectionReport();  // the kit's `protection`
float NativeResidentialWorkforcePercent(int x, int z);   // residential simulator slot 30 (a lot's commuter share)
float NativeResidentialCellEQ(int x, int z);             // residential simulator i386 vslot 0x8c GetCellEQ
int NativeResidentialPopulation();                       // residential simulator vslot 0x40 GetPopulation
}
