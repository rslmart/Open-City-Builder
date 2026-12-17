// Tutorials on the native build (see NativeTutorial.cpp).
#pragma once
#include <cstdint>

struct cGZMessage;
namespace sc4 { class cISC4WinCatalogView; class ICityMouseRouter; }

namespace native {

// The hosts of the tutorial system, its tasks and its instruction window (replace the generated stubs).
void InstallTutorialHosts();
// nsSC4TutorialSystem::FilterUICommandMessage for the open city: false when a running tutorial vetoes the UI command.
bool NativeTutorialFilterUiCommand(cGZMessage& message);
// A catalog the city view opened, handed to a running tutorial (cISC4TutorialSystem::HandleCatalogMenu).
bool NativeTutorialCatalogOpened(sc4::cISC4WinCatalogView* catalog);   // true while a tutorial runs (it took the palette)
// cSC4View3DWin::HandleButtonActivated's tail (Windows 0x007f4690): a running tutorial shows its UI hints again.
void NativeTutorialAfterButton();
// cISC4TutorialSystem::IsTutorial of the open city (NativeDisasters.cpp).
bool NativeTutorialRunning();
// Whether the city being opened starts its tutorial: the tutorial system's own test when the city view starts (the save
// says a tutorial is on and the registry still lists it as not done). Known once the save is read, before the view's windows.
bool NativeTutorialStartsWithCity();
// cSC4ViewInputControlZone::PlaceZone's tutorial gate (i386 0x002db59c): while a running tutorial's current task has a
// region (x0 >= 0), only exactly that rectangle may be zoned, and not by a flood fill; anything else tells the tutorial
// (OnTutorialEvent(1): the zone task's hints and try-again text) and places nothing.
// Kits: the tutorial cheat as typed ("Tutorial next", "Tutorial step N") handed straight to the tutorial system's DoMessage.
bool NativeTutorialCheat(const char* text);
bool NativeTutorialFinish();   // the tutorial scripts' finish message (data1 0): true when the tutorial ended
// Kits: the current tutorial task (number, kind, target GUID, instruction text) on stdout.
void NativeTutorialTaskReport();
// Kits: the current step as a player sees it: its number and kind, its region (x0 < 0: none) and the window it flashes
// (0: none); false without a running tutorial.
struct TutorialStepInfo { int number = -1, kind = 0, x0 = -1, z0 = -1, x1 = -1, z1 = -1; std::uint32_t target = 0; int itemX = -1, itemY = -1; };
bool NativeTutorialStep(TutorialStepInfo& out);
// The city view's mouse router (cSC4View3DWin::GZOnMouseDownL / UpL / Move reach SL::spCity vslot 0x290, the tutorial
// system): null without a tutorial system in the open city.
sc4::ICityMouseRouter* NativeTutorialMouseRouter();
bool NativeTutorialAllowsZone(int x0, int z0, int x1, int z1, bool flood);
// SL::spCity vslot 0x290 (the tutorial system) vslot 0x20 IsTutorial, then vslot 0x28 GetCurrentTask and its region (task vslot
// 0x14): false without a running tutorial or a current task.
bool NativeTutorialTaskRegion(std::int32_t rect[4]);

}  // namespace native
