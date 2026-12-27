// The command layer's hosts on the native build (sc4/CommandSystemSupport.h): the system pieces of the misc commands
// (process memory, the desktop folder, the browser, the mouse buttons), the city objects the tool commands drive, and the
// game window's cursor for the window commands.
#include "sc4/CommandSystemSupport.h"

#include <SDL3/SDL.h>
#if defined(_WIN32)
#include "ocb_windows.h"
#else
#include <sys/resource.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include "app/NativeCity.h"
#include "app/NativeCityView.h"
#include "app/NativeDemolition.h"
#include "app/NativeUi.h"
#include "app/NativeWinMgr.h"
#include "gz/CheatCodeManager.h"
#include "gz/WinMgrBase.h"
#include "platform/ToolEvents.h"
#include "rz/cRZString.h"
#include "gz/StreamOps.h"
#include "app/NativeBoot.h"
#include "sc4/App.h"
#include "sc4/CameraControl.h"
#include "sc4/Demolition.h"
#include "sc4/LotConfigurationManager.h"
#include "sc4/NetworkTool.h"
#include "sc4/NetworkToolUI.h"
#include "sc4/PipeOccupant.h"
#include "sc4/Render3D.h"
#include "sc4/ServiceLocator.h"
#include "sc4/SubwayOccupant.h"
#include "sc4/ViewInputControlPlaceLot.h"
#include "sc4/ViewUtilities.h"
#include "sc4/WinSC4App.h"
#include "sc4/WinSmallViews.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/cSTETerrain.h"


namespace native {

bool NativeTakeWindowSnapshot(const cIGZString& path, std::uint32_t x, std::uint32_t y, std::uint32_t width,
                              std::uint32_t height);              // app/NativeAnimationRecorder.cpp
sc4::cSC4NetworkTool* NativeManagerNetworkTool(std::uint32_t type);   // app/NativeNetworkManager.cpp
}  // namespace native

namespace {

using namespace sc4;

// The game's window (the only one the game opens).
SDL_Window* GameWindow() {
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    SDL_Window* window = windows && count > 0 ? windows[0] : nullptr;
    SDL_free(windows);
    return window;
}

// ---- the misc commands ----------------------------------------------------------------------------------------------

#if !defined(_WIN32)
// /proc/self/status "Name:   1234 kB" in KB, 0 when the line is missing
std::uint32_t StatusKb(const std::string& status, const char* key) {
    const std::size_t at = status.find(key);
    return at == std::string::npos ? 0 : std::uint32_t(std::strtoul(status.c_str() + at + std::strlen(key), nullptr, 10));
}
#endif

class MiscHost final : public ICommandSystemSupportHost {
public:
    bool AnyMouseButtonDown() override {
        if (platform::OnSimThread()) return platform::ToolEventQueue().dialogWaits.load(std::memory_order_relaxed);   // port: both, noted in each frame
        float x = 0, y = 0;
        const SDL_MouseButtonFlags buttons = SDL_GetMouseState(&x, &y);
        return (buttons & (SDL_BUTTON_LMASK | SDL_BUTTON_MMASK | SDL_BUTTON_RMASK)) != 0;
    }
    // GetProcessMemoryInfo's counters, the Linux way: page faults from getrusage, the resident set and its peak, the
    // private data size and the peak virtual size as the nearest to the committed bytes and their peak
    bool GetProcessMemInfo(ProcessMemInfo& out) override {
        out = ProcessMemInfo{};
#if defined(_WIN32)   // the counters the original read, from the same call
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = sizeof counters;
        if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters)) return false;
        out.pageFaults = std::uint32_t(counters.PageFaultCount);
        out.peakRamKb = std::uint32_t(counters.PeakWorkingSetSize / 1024);
        out.ramKb = std::uint32_t(counters.WorkingSetSize / 1024);
        out.commitKb = std::uint32_t(counters.PagefileUsage / 1024);
        out.peakCommitKb = std::uint32_t(counters.PeakPagefileUsage / 1024);
        return true;
#else
        std::ifstream file("/proc/self/status");
        if (!file) return false;
        const std::string status((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        out.pageFaults = std::uint32_t(usage.ru_minflt + usage.ru_majflt);
        out.peakRamKb = StatusKb(status, "VmHWM:");
        out.ramKb = StatusKb(status, "VmRSS:");
        out.commitKb = StatusKb(status, "VmData:");
        out.peakCommitKb = StatusKb(status, "VmPeak:");
        return true;
#endif
    }
    // The XDG desktop folder (user-dirs.dirs XDG_DESKTOP_DIR, else $HOME/Desktop), with the separator after it
    void GetDesktopDirectory(cIGZString& out) override {
        std::string desktop;
        if (const char* env = std::getenv("XDG_DESKTOP_DIR")) desktop = env;
        const char* home = std::getenv("HOME");
        if (desktop.empty() && home) {
            const char* config = std::getenv("XDG_CONFIG_HOME");
            std::ifstream dirs(std::string(config && *config ? config : std::string(home) + "/.config") + "/user-dirs.dirs");
            for (std::string line; std::getline(dirs, line);) {
                if (line.rfind("XDG_DESKTOP_DIR=", 0) != 0) continue;
                std::string value = line.substr(16);
                if (value.size() >= 2 && value.front() == '"') value = value.substr(1, value.size() - 2);
                if (value.rfind("$HOME", 0) == 0) value = std::string(home) + value.substr(5);
                desktop = value;
            }
            if (desktop.empty()) desktop = std::string(home) + "/Desktop";
        }
        if (!desktop.empty() && desktop.back() != '/') desktop += '/';
        out.AssignFromCString(desktop.c_str());
    }
    // There is no registry on this system: nothing to read or write, the commands fail as for a missing key.
    bool ReadRegistry(const cIGZString&, cIGZString&) override { return false; }
    bool WriteRegistry(const cIGZString&, const cIGZString&) override { return false; }
    bool ViewExternalWebBrowser(const cIGZString& url, bool minimizeApp) override {
        platform::AssertMainSide("ViewExternalWebBrowser");
        if (url.Strlen() == 0) return false;
        const bool opened = SDL_OpenURL(url.ToChar());   // xdg-open / ShellExecute / NSWorkspace, as the platform does it
        if (opened && minimizeApp)
            if (SDL_Window* window = GameWindow()) SDL_MinimizeWindow(window);
        return opened;
    }
    bool TakeSnapshot(const cIGZString& path, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) override {
        return native::NativeTakeWindowSnapshot(path, x, y, width, height);
    }
    bool AppWindowFrames(float& rate, std::uint32_t& count) override {
        cSC4App* app = native::BootApplication();
        auto* window = app ? dynamic_cast<cWinSC4App*>(app->GetMainWindow()) : nullptr;
        if (!window) return false;
        rate = window->GetFrameRate();
        count = window->GetFrameCount();
        return true;
    }
    bool WindowManagerIsModal() override {
        if (platform::OnSimThread()) return false;
        auto* manager = native::ActiveWinMgr();
        return manager && manager->IsModal();
    }
    bool CityUILockCount(std::uint32_t& count) override {
        auto* city = dynamic_cast<cSC4City*>(SL::spCity);
        if (!city) return false;
        count = city->UIGetLockCount();
        return true;
    }
    bool DoDefaultCheatCodeProcessing(const cIGZString& text, std::uint32_t& id) override {
        auto* cheats = dynamic_cast<cGZCheatCodeManager*>(SL::spCCM);
        return cheats && cheats->DoDefaultCheatCodeProcessing(text, id);
    }
    void GameDelay(int delay, bool timed) override { SC4GameDelay(delay, timed); }
} g_miscHost;

// ---- the tool commands ----------------------------------------------------------------------------------------------

cSTETerrain* CityTerrain() {
    cSC4City* city = native::HostCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();
    return terrain;
}

cSC4ZoneManager* CityZones() {
    cSC4City* city = native::HostCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::ZoneManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* zones = dynamic_cast<cSC4ZoneManager*>(serializable);
    serializable->Release();
    return zones;
}

cSC4CameraControl* CityCamera() {
    auto* renderer = SL::spRenderer ? static_cast<cISC43DRender*>(SL::spRenderer) : nullptr;
    return renderer ? renderer->GetCameraControl() : nullptr;
}

class ToolHost final : public IToolCommandSupportHost {
public:
    bool CityOpen() override { return SL::spCity != nullptr; }
    bool LotConfigurationExists(std::uint32_t id) override {
        const auto& map = cSC4LotConfigurationManager::GetLotConfigurationMap();
        const auto found = map.find(id);
        return found != map.end() && found->second;
    }
    bool PlaceLot(std::uint32_t id, const float position[3], int facing, bool playEffects) override {
        auto* control = new cSC4ViewInputControlPlaceLot(0, id, 0, false);
        control->AddRef();
        bool placed = false;
        if (control->Init()) {
            SC4Rect<int> rect{};
            placed = control->PlaceLot(cS3DVector3{position[0], position[1], position[2]}, facing, playEffects, rect);
            control->Shutdown();
        }
        control->Release();
        return placed;
    }
    bool HasDemolition() override { return SL::spDemolition != nullptr; }
    bool DemolishRegion(const SC4CellRegion<int>& cells, int privilege, std::uint32_t flags, std::int64_t& cost) override {
        DemolitionRegion region;
        region.bounds = DemolitionCellRect{cells.bounds.x0, cells.bounds.z0, cells.bounds.x1, cells.bounds.z1};
        region.mask.assign(std::size_t(cells.bounds.x1 - cells.bounds.x0 + 1),
                           std::vector<bool>(std::size_t(cells.bounds.z1 - cells.bounds.z0 + 1), false));
        for (int x = cells.bounds.x0; x <= cells.bounds.x1; ++x)
            for (int z = cells.bounds.z0; z <= cells.bounds.z1; ++z)
                region.mask[std::size_t(x - cells.bounds.x0)][std::size_t(z - cells.bounds.z0)] = cells.Test(x, z);
        return native::DemolishRegion(true, region, privilege, flags, false, &cost);
    }
    bool HasZoneManager() override { return CityZones() != nullptr; }
    bool PlaceZone(SC4CellRegion<int>& region, int zoneType, bool checkTerrain, std::int64_t& cost) override {
        cSC4ZoneManager* zones = CityZones();
        int reason = 0;
        return zones && zones->PlaceZone(region, zoneType, true, false, checkTerrain, true, false, &cost, &reason, nullptr);
    }
    bool PlaceNetworkOccupants(std::uint32_t networkType, int x0, int z0, int x1, int z1) override {
        cSC4NetworkTool* tool = native::NativeManagerNetworkTool(networkType);
        if (!tool) return false;
        if (networkType == sc4::kPipeNetworkType || networkType == sc4::kSubwayNetworkType) tool->Init();   // port: the player's is another tool
        const bool placed = tool->PlaceNetworkOccupants(x0, z0, x1, z1, 0, nullptr, true, -1);
        tool->Shutdown();   // the original shuts the tool down after the placement (slot 0x10)
        return placed;
    }
    void WithNetworkUITool(std::uint32_t networkType, void (*drag)(void*), void* context) override {
        cSC4NetworkTool* tool = native::NativeManagerNetworkTool(networkType);
        if (!tool) return;
        cISC4NetworkToolUI* ui = nullptr;
        if (tool->GetUITool(&ui) && ui) {
            drag(context);
            ui->Shutdown();
            ui->Release();
        }
        tool->Shutdown();
    }
    bool GetViewTarget(float out[3]) override {
        cSC4CameraControl* camera = CityCamera();
        if (!camera) return false;
        const cS3DVector3& target = camera->ViewTarget();
        out[0] = target.x;
        out[1] = target.y;
        out[2] = target.z;
        return true;
    }
    bool SetViewTarget(const float position[3]) override {
        cSC4CameraControl* camera = CityCamera();
        return camera && camera->SetViewTargetPosition(cS3DVector3{position[0], position[1], position[2]});
    }
    bool HasTerrain() override { return CityTerrain() != nullptr; }
    float TerrainAltitude(float x, float z) override {
        cSTETerrain* terrain = CityTerrain();
        return terrain ? terrain->GetAltitude(x, z) : 0.0f;
    }
    bool HasViewUtilities() override { return SL::spViewUtilities != nullptr; }
    void ProjectPointToViewport(float point[3]) override {
        if (SL::spViewUtilities) SL::spViewUtilities->ProjectPointToViewportCoordinates2D(point);
    }
} g_toolHost;

// ---- the window commands --------------------------------------------------------------------------------------------

class WinHost final : public IWinCommandSupportHost {
public:
    void GetCursorPosition(int& x, int& y) override {
        float fx = 0, fy = 0;
        SDL_GetMouseState(&fx, &fy);
        x = int(fx);
        y = int(fy);
    }
    // Within the game window only: the system cursor never leaves it for a script.
    void SetCursorPosition(int x, int y) override {
        platform::AssertMainSide("SetCursorPosition");
        if (SDL_Window* window = GameWindow()) SDL_WarpMouseInWindow(window, float(x), float(y));
    }
    void SetScriptedInput(std::uint32_t mask, bool driven) override {
        platform::AssertMainSide("SetScriptedInput");
        scriptedMask_ = driven ? mask : 0;
        if (mask & 2) {   // the mouse: the system cursor hides while a script moves the game's own
            if (driven) SDL_HideCursor();
            else SDL_ShowCursor();
        }
    }
    cIGZWin* CreateWindowFromScript(std::uint32_t instance, cIGZWin* parent, std::uint32_t id) override {
        return native::CreateWindowFromScript(cGZPersistResourceKey{0, 0x96a006b0, instance}, parent, id);
    }
    void SendMessageToWindow(cIGZWin* window, std::uint32_t type, std::int64_t p1, std::int64_t p2) override {
        if (auto* manager = native::ActiveWinMgr()) manager->SendMessageToTarget(window, type, std::uint64_t(p1), std::uint64_t(p2), 0);
    }
    std::int64_t DoModalWin(cIGZWin* window) override {
        auto* manager = native::ActiveWinMgr();
        return manager ? std::int64_t(manager->DoModalWin(window)) : 0;
    }
    void GameDelay(int delay, bool timed) override { SC4GameDelay(delay, timed); }

private:
    std::uint32_t scriptedMask_ = 0;
} g_winHost;

}  // namespace

namespace native {
bool PopupDialogsSafe() { return ActiveWinMgr() && ActiveWinMgr()->modalDialogs && sc4::SC4GetPopupModalDialogsSafe(); }
void NoteDialogsSafe() { platform::ToolEventQueue().dialogWaits.store(g_miscHost.AnyMouseButtonDown() || g_miscHost.WindowManagerIsModal(), std::memory_order_relaxed); }
bool PopupDialogsEnabled() { return ActiveWinMgr() && ActiveWinMgr()->modalDialogs && SL::spSC4 && SL::spSC4->GetPopupDialogsEnabled(); }

void InstallCommandSupportHosts() {
    sc4::SetCommandSystemSupportHost(&g_miscHost);
    sc4::SetToolCommandSupportHost(&g_toolHost);
    sc4::SetWinCommandSupportHost(&g_winHost);
}
}  // namespace native
