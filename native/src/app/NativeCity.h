// Loading a city file in the native application: the application's city hooks (the recovered cSC4City, cSC4DBSegment and the
// save-game helpers) and the serializable factory that creates every object of a city file from its class id.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "rz/cRZAutoRefCount.h"
#include "sc4/ISC4RegionalCity.h"

class cIGZSerializable;

class cSC4App;
class cIGZString;
class cIGZUnknown;
class cIGZMessageTarget2;
namespace sc4 { enum class CityComponent : std::uint8_t; class cSC4City; class cSC4Simulator; class cSC4CitySituationManager; class IAdvisorWindow; class cSC4AdvisorUIAdvisorWinProc; }

class cIGZBuffer;
namespace native {

// Installs a neutral stub for every host interface the recovered classes reach (the real hosts replace them as they are written).
void InstallStubHosts();
void InstallAdvisorHosts();   // NativeAdvisors.cpp
// The city view's way to the advisor window (one reference; null without a city) and the window's procedure (borrowed).
sc4::IAdvisorWindow* NativeAdvisorWindow();
sc4::cSC4AdvisorUIAdvisorWinProc* NativeAdvisorWinProc();
void NativeAdvisorWindowReport();   // kit command `advwin`
// cSC4HTMLLinkHandler::DoURL: follows an "sc4://advice/..." link; true when it was followed.
bool NativeHtmlLinkDoURL(const cIGZString& link);
void NativeAdviceLinkProbe(int advisorId, const char* code);   // kit command `adlink`
void NativeRunAppLua(const char* code);
void NativePrintAdvisors();
void NativeSituationsReport();   // NativeCitySituations.cpp: the city situation manager (kit verb `situations`)
void NativeDriveModeReport();    // NativeSimulatorHost.cpp: who reads the U-Drive-It driving mode (kit verb `drivemode`)
void NativeSituationsCommand(const std::string& line);   // `situations [initiate GUID | accept [PNG]]`
bool NativeSituationsAcceptDue(std::string& shot);         // the modal pump: an armed accept and an open situation dialog
void NativeSituationsAccept();                             // ... accepts it through the manager's window procedure
void NativeTickerReport();       // app/NativeWinHtml.cpp: the news ticker (kit command `ticker`)

// The window changes LoadCity asks for once the file is read (the application window's DestroyCurrentScreen / CreateCityScreen).
struct CityScreenCallbacks {
    std::function<void()> destroyCurrentScreen, createCityScreen, createRegionScreen;   // the last: leaving a city
};
void SetCityScreenCallbacks(CityScreenCallbacks callbacks);

// Installs the city hooks once and loads the city file through cSC4App::LoadCity; true when the city came up.
// The exemplar and cohort factories of the resource manager (idempotent; boot and the first city load call it).
void RegisterExemplarFactories();
// holder = the region's slot of the city (its regional record is read into it on load and written from it on save)
bool LoadCityFile(cSC4App& app, const std::string& path, cRZAutoRefCount<cISC4RegionalCity>* holder = nullptr);
// A new city for `holder` with the 8-bit picture as its terrain, saved to its file and closed (MakeWholeRegion's step).
bool NewRegionCityFromHeightField(cSC4App& app, cRZAutoRefCount<cISC4RegionalCity>* holder, cIGZBuffer* heights);
// A new city on a tile that has no city file (cSC4App::RequestNewCity with no height picture), entered and left open.
bool NewRegionCity(cSC4App& app, cRZAutoRefCount<cISC4RegionalCity>* holder);
// One framework tick for the services the simulator host registered (NativeSimulatorHost.cpp): cSC4Simulator::OnTick.
void TickSimulatorServices(std::uint32_t tickNumber);
bool SimulatorServicesRegistered();   // the simulator host has a service to tick (a city's simulator)
// SL::spSimulator vslot 0x98 / 0xa8 (AddAgent / RemoveAgent) on the city's cSC4Simulator: what every simulator's Init / Shutdown
// reaches through its own host seam. False when the city has no simulator yet.
bool AddCitySimulatorAgent(cIGZMessageTarget2* agent, int interval, const char* name, std::uint32_t flags);
void RemoveCitySimulatorAgent(cIGZMessageTarget2* agent);
bool CitySimulatorPresent();   // SL::spSimulator != nullptr
sc4::cSC4Simulator* CitySimulatorObject();   // SL::spSimulator: the city's cSC4Simulator, null outside a city
// cSC4City::Init / Shutdown for one component: its recovered class's Init / Shutdown (NativeCityComponents.cpp).
sc4::cSC4City* HostCity();   // the city being loaded or played (NativeCity.cpp)
void FundingReport(bool setMaximum);   // the bench verb funding max|report: every department's funding (max: set to its maximum)
void TaxesCommand(const std::string& family, float rate);   // the bench verb taxes report | R|C|I|all RATE: the twelve tax types' rates (percent)
void CityStateReport(const std::string& tag);   // the scenario verb citystate: the date, funds and population
// SL::spCity vslot 0x188 (GetCitySituationManager): the city component is a COM wrapper whose plain-object view is the
// manager; null outside a city.
sc4::cSC4CitySituationManager* HostCitySituations();
cIGZSerializable* NativeCreateSerializable(std::uint32_t classId);   // a new object of a city class, one reference (NativeCity.cpp)
void RunCityComponentLifecycle(sc4::CityComponent component, cIGZUnknown* object, bool init);

// The city's prop developer takes `requester` (a cISC4PropRequester view; spPropDeveloper vslot 0x14). Returns false when
// the city has no prop developer or the object is not a requester. app/NativePropDeveloper.cpp.
bool NativeAddPropRequester(cIGZUnknown* requester);
// SL::spPropDeveloper vslot 0x50 AreSignsAndLabelsVisible (true without a developer). app/NativePropDeveloper.cpp.
bool NativeSignsAndLabelsVisible();

}  // namespace native
