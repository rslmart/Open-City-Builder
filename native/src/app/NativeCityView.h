// The city view's render stack on the native Metal application: what cSC4View3DWin::DoPreCityInit / DoPostCityInit build when a
// city comes up (the camera, the camera control and the 3D renderer) and the window attaches them.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gd { class cIGZGDriver; }
namespace gz { class cIGZDrawContext; }
namespace s3d { class cIS3DModelInstance; }
namespace sc4 { class cSC4View3DWin; class cSC43DRender; class cISC4Occupant; class cSC4OccupantFilter; }
class cISC4City;
class cIGZBuffer;
struct cRZRect;

class cIGZSerializable;
namespace native {

// The city view's renderer (null before the city view exists).
sc4::cSC43DRender* CityRenderer();
// The city's camera follows the drawing's (cSC43DRender::TakeCameraMail), by the city's owner; nothing without a city view.
void TakeCameraMail();
// A command of a button's or a key's, for the city view, on the main thread: also without the city, by the way that each has for that.
void ExecuteViewCommand(std::uint32_t command);
// The city camera sends its zoom / rotation messages (cSC4CameraControl::SendPostViewChangeMessage, kind 2) as after a zoom change.
void AnnounceCameraZoomRotation();
// The renderer's ChangeModel(model, change) (vslot 0xf8); false without a city view.
bool CityRendererChangeModel(s3d::cIS3DModelInstance* model, int change);
// Listen for the next city load's saved camera (the view state record) and open the city there; call before LoadCity.
// cSC4View3DWin::DoLoad / DoSave's host: the loaded view objects (references the call takes over) and the live ones to save.
void ViewObjectsLoaded(void* camera, void* render, void* modelMaker, void* simulator);
bool ViewObjectsToSave(cIGZSerializable*& camera, cIGZSerializable*& render, cIGZSerializable*& modelMaker, cIGZSerializable*& simulator);
// Its view utilities' eye position (+0x44, three floats; zeros without a view) and zoom (+0x14): NativeCityViewQueries.cpp.
const float* CityViewEye();
int CityViewZoom();
int CityViewRotation();   // SC4ViewUtilities +0x18 (i386 +0x10): the view rotation 0..3
// The kit's `cityview`: the view's compass faces, alert border, progress screen and style selector (app/NativeView3DWinHost.cpp).
void NativeCityViewReport();
// The screen the progress screen paints on while a city loads (the frame loop is not running then): its buffer copied onto the
// frame, the frame cleared to a colour, and the frame shown. The application sets it (linux/game_main_linux.cpp).
struct LoadingScreenPresenter {
    virtual ~LoadingScreenPresenter() = default;
    virtual void Show(cIGZBuffer* buffer, const cRZRect& source, const cRZRect& target) = 0;
    virtual void Clear(float r, float g, float b, float a) = 0;
    virtual void Present() = 0;
};
void SetLoadingScreenPresenter(LoadingScreenPresenter* presenter);
// The vehicle or pedestrian automata layer is active (NativeCityQueries.cpp).
bool CityAutomataLayersActive();
// Builds the stack for the city that is loaded and attaches it to the view; true when the renderer came up.
// SC4_DEBUG: prints how many occupants of each type the city holds, one line per type ("<label>: type T xN").
void PrintOccupantCensus(cISC4City* city, const char* label);
// The buildings near a ground point with their models and texture sizes (scenario `probe`).
void ProbeBuildingsAt(float x, float z, float radius);
// Kit verb `pick X Y [KIND]`: what cSC43DRender::Pick answers at a logical view point, with no filter or the query tool's
// filter of that kind (9: the bulldozer's filter): the model's occupant, read only.
void PickOccupantAt(int x, int y, int kind = -1);
std::uint32_t PickedAutomaton(int x, int y);   // what a shift-click finds there: its number (scene::MovingMark), 0: nothing
// app/NativeDispatch.cpp: the dispatch tool's drop without a call box (police 0, fire 1) at a world position; the dispatch id or 0.
std::uint32_t NativeDispatchAt(std::uint32_t type, float x, float z);
void NativeOccupantsInBox(const float* lo, const float* hi, std::uint32_t type, int count, std::vector<sc4::cISC4Occupant*>& out);   // app/NativeTrafficNetworkMap.cpp: the occupant manager's box query (one reference each)
void NativeOccupantCensus(std::uint32_t type, int& inOccupantManager, int& inAutomataManagers);   // app/NativeTrafficAutomata.cpp
void NativeDispatchReport();   // every dispatch record, its vehicle and state
void NativeGeneratorReport();  // every automaton an automata generator made and still holds (app/NativeAutomataGenerator.cpp)
void NativePedestrianReport(int limit);  // the pedestrian manager's count and the first `limit` on screen (app/NativeAutomataManagerHost.cpp)
void NativeIgniteCell(int x, int z, bool force);   // kit command `ignite` (app/NativeDisasters.cpp)
void NativeFireReport();                          // kit command `fires`
void NativeBudgetReport();                        // kit command `budget` (app/NativeSimHosts.cpp)
void NativeNeighborsReport(bool propose);         // kit command `neighbors [propose]` (app/NativeRegion.cpp)
void NativePipeBurstStart(int x, int z);           // kit command `pipeburst X Z` (-1 -1: the manager's own search)
void NativePipeBurstReport();                      // kit command `pipebursts`
void NativeLandfillReport();                        // kit command `landfill` (app/NativeLandfill.cpp)
void NativeToxicStart(int cellX, int cellZ);         // kit command `toxic` (app/NativeToxic.cpp)
void NativeToxicReport();                          // kit command `toxics`
void NativePortReport();                           // kit command `ports` (app/NativePorts.cpp)
void NativeWallReport();                           // kit command `walls` (app/NativeLotWalls.cpp)
void NativeStartRiot(int cellX, int cellZ);       // kit command `riot` (app/NativeRiot.cpp)
void NativePolicePowerReport(int x0, int z0, int x1, int z1, int step);   // kit command `policepower` (app/NativeRiot.cpp)
void NativeRiotReport();                          // kit command `riots`
// The query tool's occupant filter of one kind, new and not yet referenced (the caller AddRefs; null for an unknown kind): 0 traffic query, 1 hover
// queriable, 2 automaton, 3 stoplight prop, 4 queriable (app/NativeQuery.cpp).
sc4::cSC4OccupantFilter* NativeQueryFilter(int kind);
// The bulldozer's cSC4DemolishableOccupantFilter, one reference (app/NativeDemolishTool.cpp).
sc4::cSC4OccupantFilter* NativeDemolishableFilter();
void NativeQueryReport(std::uint32_t skipUi, int limit);   // the query tool's buildings (querylist kit command; app/NativeQuery.cpp)
bool NativeQueryOpenUi(std::uint32_t ui);   // the query dialog of the first building with that query window (queryui kit command)
bool NativeMySimQueryHome(int slot);        // the query dialog of a MySim's residence (querymysim kit command; app/NativeMySim.cpp)
void NativeTrailerReport(int limit);  // the trailer vehicles on screen and the cars they pull (app/NativeAutomataGenerator.cpp)
void NativeCarReport(int samples);  // the vehicle manager's traffic automata: paths, states, samples over time (app/NativeTrafficReport.cpp)
void NativeFollowCar(const float* at);   // kit command `follow`: the view follows the nearest driving car (app/NativeTrafficReport.cpp); null: none
void NativeMySimReport();                  // kit command `mysims`: the MySims of the city and their state (app/NativeMySim.cpp)
void NativeMySimChangeHouse();   // kit command `mysimchangehouse`: the panel's move button for the first sim living in the city
void NativeMySimStartMoveIn(const char* name);   // kit command `mysimtool NAME`: MoveIn as the pick-sim window does, the move-in tool on the view
void NativeMySimMoveIn(const char* name, bool male, unsigned zodiac);   // kit command `mysimmovein NAME`: a MySim moves in through the original's add code
void NativePlayerDriveCommand(const std::string& line);   // kit command `udi` (app/NativePlayerDrive.cpp)
void NativeWatercraftReport();       // the watercraft manager's terminals, routes, marinas and boats (app/NativeWatercraft.cpp)
void NativeAircraftReport();          // the aircraft manager's airports, runway markers and aircraft (app/NativeAircraft.cpp)
void NativeTrainReport(int limit);    // track cells, trains and buses, the first engines with their cars (app/NativeTrafficAutomata.cpp)
std::string NativeJunctionKind(int x, int z);   // the road query's and netconn's kind of junction (app/NativeTrafficAutomata.cpp)
void NativeRoadCellReport(int x0, int z0, int x1, int z1);            // kit verb roadcells: a road junction's traffic, pothole, cars and plants
void NativeNetworkConnectionReport(int x0, int z0, int x1, int z1);   // kit verb netconn: the traffic simulator's networks, connection masks and transit switches per cell (app/NativeTrafficAutomata.cpp)
// The city view's render stack, built as the original's view does: SetCityRenderTarget when the city screen is made,
// PrepareCityRenderStack on DoPreCityInit (before cSC4City::Init: camera, control, 3D render), FinishCityRenderStack on
// DoPostCityInit (after it: the city's size, terrain view, lighting, models, automata, effects, tools, city UI).
void SetCityRenderTarget(sc4::cSC4View3DWin& view, gd::cIGZGDriver* driver, gz::cIGZDrawContext* screen, int viewportWidth, int viewportHeight);
bool PrepareCityRenderStack(cISC4City* city);
// DoPreCityInit after the model maker's Init: SL::OnView3DInit, and the native steps that follow the model maker's models.
void CityViewInit();
bool FinishCityRenderStack(cISC4City* city);

// cISC4View3DWin vslot 0x170 GetGlobalEffectTriggerState on the city view; false without one.
bool NativeGlobalEffectTriggered(std::uint32_t effectId);
bool NativeHasCityView();   // a city view is up (SL::spView3DWin)
}  // namespace native
