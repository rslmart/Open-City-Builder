// The bulldozer tool on the native application (NativeDemolishTool.cpp).
#pragma once

namespace sc4 { class cSC4View3DWin; class cSC4ViewInputControl; }

namespace native {

void InstallDemolishTool(sc4::cSC4View3DWin& view);   // with the city view, like the place-lot host
sc4::cSC4ViewInputControl* CreateDemolishTool();      // IView3DWinHost::CreateDemolishTool
// The call-box host is needed by saved occupants during city Init, before the dispatch tool is installed.
void InstallPylonOccupantHost();
// The emergency dispatch tool (NativeDispatchTool.cpp) binds to the current city view.
void InstallDispatchTool(sc4::cSC4View3DWin& view);
sc4::cSC4ViewInputControl* CreateDispatchTool(int type);

}  // namespace native
