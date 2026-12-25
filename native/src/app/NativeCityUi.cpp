#include <fstream>
#include <cstdlib>
#include <string>
#include "gz/GimexFactory.h"
#include "gz/Buffer.h"
#include "app/NativeCityUi.h"

#include "app/NativeCitySystems.h"
#include "app/NativeGameData.h"
#include "app/NativeUi.h"
#include "gz/WinInterfaces.h"
#include "sc4/GraphsViewWinProc.h"
#include "sc4/MySimAgentSimulator.h"
#include "sc4/MySimWinProc.h"
#include "sc4/App.h"
#include "app/NativeWinMgr.h"
#include "app/NativeBoot.h"
#include "sc4/MySimPool.h"
#include "sc4/MySim.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/PickSimWinProc.h"
#include "sc4/ServiceLocator.h"
#include "sc4/WinLocationSaver.h"
#include "sc4/View3DWin.h"

namespace native {
sc4::cSC4MySimAgentSimulator* NativeMySimAgentSimulator();   // app/NativeMySim.cpp
// the exemplars of the vehicle (0) or pedestrian (1) manager's model records; false without that manager
bool NativeAutomataModelExemplars(int index, std::vector<sc4::cISCResExemplar*>* out);   // app/NativeAutomataManagerHost.cpp
// The city view as its window (SL::spView3DWin; null without a city view).
cIGZWin* NativeCityView3DWindow() {
    sc4::cSC4View3DWin* view = CityView3DWin();
    return view ? view->AsIGZWin() : nullptr;
}
namespace {

// The MySim panel's view of the city's cSC4MySimAgentSimulator (the original hands the panel the simulator itself; its
// interface slots 0x28..0x60 forward to the recovered class). It looks the simulator up on every call, so it follows the
// city that is open.
class MySimAgentView final : public sc4::IMySimAgentSimulator {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != kGZIID_cIGZUnknown) return false;
        *out = static_cast<cIGZUnknown*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return refs_ > 1 ? --refs_ : (refs_ = 1); }   // owned by the panel host
    void GetActiveMySims(std::vector<cRZAutoRefCount<sc4::cISC4MySim>>& out) override {
        out.clear();
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->GetActiveMySims(out);
    }
    void TrackLocation(sc4::cISC4MySim* sim) override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->TrackLocation(sim);
    }
    void HideLocation() override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->HideLocation();
    }
    bool MySimLivesHere(sc4::cISC4BuildingOccupant* building) override {
        sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator();
        return agent && agent->MySimLivesHere(building) != nullptr;
    }
    void CancelMoveIn() override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->CancelMoveIn();
    }
    void SetActiveUIPanelSim(int index) override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->SetActiveUIPanelSim(index);
    }
    void GetActiveUIPanelSim(int& index) override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator()) agent->GetActiveUIPanelSim(index);
    }

private:
    std::uint32_t refs_ = 1;
};

// The MySim panel's services. The game-data registry, the vehicle / pedestrian managers and
// the window-location saver are not up in the native city yet, so those answer null and the panel runs without them.
class MySimHost final : public sc4::IMySimWinProcHost {
public:
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    sc4::cISC4GameDataRegistry* GameDataRegistry() override { return NativeGameDataRegistry(); }
    sc4::IMySimAgentSimulator* MySimAgentSimulator() override { return NativeMySimAgentSimulator() ? &agentView_ : nullptr; }
    // SL::spVehicleManager / spPedestrianManager vslot 0xe0: the automata model records' exemplars
    sc4::IModelManager* VehicleManager() override { return NativeAutomataModelExemplars(0, nullptr) ? &vehicles_ : nullptr; }
    sc4::IModelManager* PedestrianManager() override { return NativeAutomataModelExemplars(1, nullptr) ? &pedestrians_ : nullptr; }
    void RestoreWindowLocation(cIGZWin* window) override {   // SL::spWinLocationSaver
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->RestoreWindowLocation(window, true);
    }
    void SaveWindowLocation(cIGZWin* window) override {
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->SaveWindowLocation(window);
    }
    bool MySimDirectory(cIGZString& out) override {
        cSC4App* app = BootApplication();
        if (!app) return false;
        app->GetMySimDirectory(out);
        return true;
    }
    // the "add a sim" dialog for a MySim slot (cSC4PickSimWinProc); the panel Init's it, which runs it modally
    sc4::IPickSimWinProc* CreatePickSimWinProc(std::uint32_t index) override;
    cIGZWinMgr* WindowManager() override { return window_ ? window_->GetWindowManager() : nullptr; }
    bool CreateTransportDialog(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id, std::uint32_t iid, void** out) override {
        cIGZWin* window = CreateWindowFromScript(key, parent, id);
        if (!window) return false;
        const bool ok = window->QueryInterface(iid, out);
        window->Release();
        return ok;
    }
    // the panel's move / change-job buttons (0x2bbaaa79 and its job twin) run the concrete MySim's tool wrappers
    bool CreateChangeHouseTool(sc4::cISC4MySim* sim) override {
        auto* concrete = dynamic_cast<sc4::cSC4MySim*>(sim);
        return concrete && concrete->CreateChangeHouseTool();   // i386 cSC4MySim::CreateChangeHouseTool
    }
    bool CreateChangeJobTool(sc4::cISC4MySim* sim) override {
        auto* concrete = dynamic_cast<sc4::cSC4MySim*>(sim);
        return concrete && concrete->CreateChangeJobTool();
    }
    void ChangeTools(std::function<void()>&& change) override { if (auto* view = CityView3DWin()) view->ChangeTools(std::move(change)); }
    // SC4PostMessage2: a posted message with four data words and an object
    void PostMessage2(std::uint32_t type, std::uint32_t d1, std::uint32_t d2, std::uint32_t d3, std::uint32_t d4, cIGZUnknown* unknown) override {
        if (!SL::spMS2) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(type);
        message->SetData1(d1);
        message->SetData2(d2);
        message->SetData3(d3);
        message->SetData4(d4);
        if (unknown) message->SetIGZUnknown(unknown);
        SL::spMS2->MessagePost(message, false);
        message->Release();
    }
    // SC4LoadExemplarString: the string the property's resource key points at
    bool ExemplarString(cRZString& out, sc4::cISCPropertyHolder* holder, std::uint32_t property) override {
        return holder && LoadExemplarString(out, holder, property);
    }

    cIGZWin* window_ = nullptr;   // any window of the UI, for its window manager
    MySimAgentView agentView_;
    struct Models final : sc4::IModelManager {
        int index = 0;
        explicit Models(int which) : index(which) {}
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 1; }
        std::uint32_t Release() override { return 1; }
        void ModelExemplars(std::vector<sc4::cISCResExemplar*>& out) override {
            NativeAutomataModelExemplars(index, &out);
        }
    };
    Models vehicles_{0}, pedestrians_{1};
};

// cSC4View3DWin keeps the MySim procedure as IMySimWindow; the recovered class is a plain window procedure, so this
// forwards to it (one reference on the procedure, released with the adapter).
class MySimWindow final : public sc4::IMySimWindow {
public:
    explicit MySimWindow(sc4::cSC4MySimWinProc* proc) : proc_(proc) { proc_->AddRef(); }
    ~MySimWindow() { proc_->Shutdown(); proc_->Release(); }
    bool QueryInterface(std::uint32_t iid, void** out) override { return proc_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ > 1) return --refs_;
        delete this;
        return 0;
    }
    bool DoWinProcMessage(cIGZWin* window, cGZMessage& message) override { return proc_->DoWinProcMessage(window, message); }
    void Init() override { proc_->Init(); }
    void Show() override { proc_->Show(); }
    void Hide() override { proc_->Hide(); }

private:
    sc4::cSC4MySimWinProc* proc_;
    std::uint32_t refs_ = 0;
};

class GraphsViewWindow final : public sc4::IGraphsViewWindow {
public:
    explicit GraphsViewWindow(sc4::cSC4GraphsViewWinProc* proc) : proc_(proc) { proc_->AddRef(); }
    ~GraphsViewWindow() { proc_->Shutdown(); proc_->Release(); }
    bool QueryInterface(std::uint32_t iid, void** out) override { return proc_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ > 1) return --refs_;
        delete this;
        return 0;
    }
    bool DoWinProcMessage(cIGZWin* window, cGZMessage& message) override { return proc_->DoWinProcMessage(window, message); }
    bool Init() override { return proc_->Init(); }
    void ShowWindow() override { proc_->ShowWindow(); }
    void HideWindow() override { proc_->HideWindow(); }
    bool IsVisible() override { return proc_->IsVisible(); }
    void ShowGraphType(std::uint32_t option) override { proc_->ShowGraphType(option); }

private:
    sc4::cSC4GraphsViewWinProc* proc_;
    std::uint32_t refs_ = 0;
};

}  // namespace

// The "add a sim" dialog's and the MySim pool's services.
class PickSimHost final : public sc4::IPickSimHost, public sc4::IMySimPoolHost {
public:
    cIGZWinMgr* WindowManager() override { return ActiveWinMgr(); }
    gz::cIGZWinGen* CreateDialog(const cGZPersistResourceKey& key, std::uint32_t id) override {
        cIGZWin* window = CreateWindowFromScript(key, nullptr, id);   // a parentless script window goes on the main window
        if (!window) return nullptr;
        void* raw = nullptr;
        const bool ok = window->QueryInterface(gz::kGZIID_cIGZWinGen, &raw) && raw;
        window->Release();
        return ok ? static_cast<gz::cIGZWinGen*>(raw) : nullptr;
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    void MySimDirectory(cIGZString& out) override {
        if (cSC4App* app = BootApplication()) app->GetMySimDirectory(out);
    }
    // Windows reads HKLM\SOFTWARE\Maxis\The Sims (RegQueryValue, 0x005fab10). On Linux The Sims runs under Wine, whose
    // registry is the prefix's system.reg ($WINEPREFIX, else ~/.wine); a 64-bit prefix keeps 32-bit programs' keys under
    // Wow6432Node. The value is a Windows path on a Wine drive (dosdevices/<letter>:).
    bool TheSimsRegistryPath(const char* value, std::string& out) override {
        const char* prefixEnv = std::getenv("WINEPREFIX");
        const char* home = std::getenv("HOME");
        const std::string prefix = prefixEnv && *prefixEnv ? prefixEnv : (home ? std::string(home) + "/.wine" : std::string());
        if (prefix.empty()) return false;
        std::ifstream reg(prefix + "/system.reg");
        if (!reg) return false;
        const std::string wanted = std::string("\"") + value + "\"=";
        std::string line;
        bool inKey = false;
        while (std::getline(reg, line)) {
            if (!line.empty() && line[0] == '[') {
                std::string key = line.substr(1, line.find(']') == std::string::npos ? std::string::npos : line.find(']') - 1);
                for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                inKey = key == "software\\\\maxis\\\\the sims" || key == "software\\\\wow6432node\\\\maxis\\\\the sims";
                continue;
            }
            if (!inKey || line.compare(0, wanted.size(), wanted) != 0) continue;
            std::string data = line.substr(wanted.size());
            if (data.size() < 2 || data.front() != '"') continue;
            data = data.substr(1, data.rfind('"') - 1);
            std::string windows;
            for (std::size_t i = 0; i < data.size(); ++i) {   // registry escapes: \\ is one backslash
                if (data[i] == '\\' && i + 1 < data.size()) ++i;
                windows.push_back(data[i]);
            }
            if (windows.size() < 2 || windows[1] != ':') return false;
            std::string path = prefix + "/dosdevices/" + static_cast<char>(std::tolower(static_cast<unsigned char>(windows[0]))) + ":";
            for (std::size_t i = 2; i < windows.size(); ++i) path.push_back(windows[i] == '\\' ? '/' : windows[i]);
            out = path;
            return true;
        }
        return false;
    }
    bool MakeImportFace(const std::string& jpg, const std::string& bmp) override {
        auto* factory = new cGZGimexFactory();
        factory->AddRef();
        cIGZBuffer* image = nullptr;
        bool ok = factory->LoadFromFile(cRZString(jpg.c_str()), &image, 9) && image;
        cGZBuffer* face = nullptr;
        if (ok) {   // a face of one colour (within 10 in each channel of the top-left pixel) is no face
            std::uint8_t r0 = 0, g0 = 0, b0 = 0;
            image->ConvertNativeValueToRGB(image->GetPixel(0, 0), r0, g0, b0);
            bool uniform = true;
            for (std::uint32_t x = 0; x < image->Width() && uniform; ++x) {
                for (std::uint32_t y = 0; y < image->Height(); ++y) {
                    std::uint8_t r = 0, g = 0, b = 0;
                    image->ConvertNativeValueToRGB(image->GetPixel(x, y), r, g, b);
                    if (std::abs(int(r) - int(r0)) > 10 || std::abs(int(g) - int(g0)) > 10 || std::abs(int(b) - int(b0)) > 10) {
                        uniform = false;
                        break;
                    }
                }
            }
            ok = !uniform;
        }
        if (ok) {
            face = new cGZBuffer();
            face->AddRef();
            ok = face->Init(36, 41, image->GetColorType());
        }
        if (ok) {
            const cRZRect source{5, 2, 41, 43}, area{0, 0, 36, 41};
            face->Blt(image, source, area, nullptr);
            const std::uint32_t magenta = face->ConvertRGBValueToNative(0xff, 0, 0xff);
            static constexpr int kCorners[12][2] = {{0, 0}, {1, 0}, {0, 1}, {34, 0}, {35, 0}, {35, 1},
                                                    {0, 39}, {0, 40}, {1, 40}, {35, 39}, {35, 40}, {34, 40}};
            for (const auto& c : kCorners) face->SetPixel(std::uint32_t(c[0]), std::uint32_t(c[1]), magenta);
            ok = factory->SaveToFile(cRZString(bmp.c_str()), face, area, 100);
        }
        if (face) face->Release();
        if (image) image->Release();
        factory->Release();
        return ok;
    }
    void RestoreWindowLocation(cIGZWin* window) override {
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->RestoreWindowLocation(window, true);
    }
    void SaveWindowLocation(cIGZWin* window) override {
        if (auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver)) saver->SaveWindowLocation(window);
    }
    void MoveIn(cRZString& name, bool male, std::uint8_t zodiac, cRZString& bio, std::uint32_t bitmapId, cRZString& bitmapFile,
                std::uint8_t slot) override {
        if (sc4::cSC4MySimAgentSimulator* agent = NativeMySimAgentSimulator())
            agent->MoveIn(slot, name, male, zodiac, bio, bitmapId, bitmapFile);
    }
    bool LoadExemplarString(cIGZString& out, sc4::cISCPropertyHolder* exemplar, std::uint32_t property) override {
        return native::LoadExemplarString(out, exemplar, property);
    }
};

sc4::IPickSimWinProc* MySimHost::CreatePickSimWinProc(std::uint32_t index) {
    static PickSimHost host;
    sc4::SetPickSimHost(&host);
    sc4::SetMySimPoolHost(&host);
    return new sc4::cSC4PickSimWinProc(index);
}

sc4::IMySimWindow* CreateMySimWindow(gz::cIGZWinGen* panel) {
    static MySimHost host;
    host.window_ = panel ? panel->AsIGZWin() : nullptr;
    sc4::SetMySimWinProcHost(&host);
    auto* window = new MySimWindow(new sc4::cSC4MySimWinProc(panel));
    window->AddRef();
    return window;
}

sc4::IGraphsViewWindow* CreateGraphsViewWindow(cIGZWin* graphs) {
    auto* window = new GraphsViewWindow(new sc4::cSC4GraphsViewWinProc(graphs));
    window->AddRef();
    return window;
}

}  // namespace native
