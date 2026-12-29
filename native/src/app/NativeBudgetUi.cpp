#include "app/NativeTutorial.h"
#include "app/NativeBudgetUi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include "app/NativeBoot.h"
#include "app/NativeCitySystems.h"
#include "app/NativeUi.h"
#include "app/NativeDemolition.h"
#include "app/NativeWinMgr.h"
#include "app/NativeZoneTool.h"
#include "gz/LowBar.h"
#include "gz/WinInterfaces.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/App.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/BudgetUIWinProc.h"
#include "sc4/CameraControl.h"
#include "sc4/DemandSimulator.h"
#include "sc4/Occupant.h"
#include "gz/Buffer.h"
#include "gz/WinBMP.h"
#include "gz/WinBtn.h"
#include "gz/WinCombo.h"
#include "gz/cGZPersistResourceManager.h"
#include "sc4/Exemplar.h"
#include "sc4/NeighborsSimulator.h"
#include "gz/WinFont.h"
#include "gz/WinGen.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "gz/GZCOMDirector.h"
#include "gz/RZServices.h"
#include "rz/LanguageManager.h"
#include "gz/WinCtrlFactory.h"
#include "sc4/Ordinance.h"
#include "sc4/SubBudgetWindow.h"
#include "sc4/ServiceLocator.h"
#include "sc4/WinLocationSaver.h"
#include "sc4/SC4Utilities.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"
#include "sc4/cSC4City.h"

namespace native {
bool NativeBuildingService(sc4::cISCPropertyHolder* holder, std::uint32_t kind, sc4::ISubBudgetWindowHost::BuildingService& out);   // NativeQuery.cpp
bool NativeSetBuildingFunding(sc4::cISCPropertyHolder* holder, std::uint32_t kind, bool secondary, float fraction);                  // NativeQuery.cpp
}  // namespace native

namespace native {
namespace {

cIGZWin* g_view = nullptr;

sc4::cSC4City* LoadedCity() {
    cSC4App* app = BootApplication();
    return app ? dynamic_cast<sc4::cSC4City*>(app->GetCity()) : nullptr;
}

template <class T> T* Component(sc4::CityComponent c, std::uint32_t clsid) {
    sc4::cSC4City* city = LoadedCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    T* out = serializable->GetGZCLSID() == clsid ? static_cast<T*>(serializable) : nullptr;
    serializable->Release();
    return out;
}

// The ordinance simulator as the budget panel reads it (CalculateValues: the available ordinances that are on, and each one's
// current monthly income).
class OrdinanceBudget final : public sc4::IOrdinanceBudgetApi {
public:
    std::uint32_t AvailableCount() override {
        sc4::cSC4OrdinanceSimulator* o = Simulator();
        return o ? static_cast<std::uint32_t>(o->GetOrdinanceAvailableCount()) : 0;
    }
    void AvailableIds(std::uint32_t* out, std::uint32_t& count) override {
        sc4::cSC4OrdinanceSimulator* o = Simulator();
        if (o) o->GetOrdinanceAvailableArray(out, count);
        else count = 0;
    }
    sc4::IOrdinanceBudgetItem* OrdinanceById(std::uint32_t id) override {
        sc4::cSC4OrdinanceSimulator* o = Simulator();
        item_.ordinance = o ? dynamic_cast<sc4::cSC4OrdinanceSimple*>(o->GetOrdinanceByID(id)) : nullptr;
        return item_.ordinance ? &item_ : nullptr;
    }
    bool IsOrdinanceOn(std::uint32_t id) override {
        sc4::cSC4OrdinanceSimulator* o = Simulator();
        return o && o->IsOrdinanceOn(id);
    }

private:
    struct Item final : sc4::IOrdinanceBudgetItem {
        sc4::cSC4OrdinanceSimple* ordinance = nullptr;
        std::int64_t CurrentMonthlyIncome() override {
            const std::int64_t income = ordinance ? ordinance->GetCurrentMonthlyIncome() : 0;
            if (std::getenv("SC4_SUBBUDGETDEBUG"))
                std::fprintf(stderr, "budget panel: ordinance %08x on %d income %lld\n", ordinance ? ordinance->GetID() : 0, ordinance && ordinance->IsOn() ? 1 : 0,
                             static_cast<long long>(income));
            return income;
        }
    } item_;
    static sc4::cSC4OrdinanceSimulator* Simulator() {
        return Component<sc4::cSC4OrdinanceSimulator>(sc4::CityComponent::OrdinanceSimulator, sc4::kGZCLSID_cSC4OrdinanceSimulator);
    }
};

class BudgetHost final : public sc4::IBudgetUIWinProcHost {
public:
    cIGZWin* ViewWindow() override { return g_view; }
    bool CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id, std::uint32_t iid, void** out) override {
        cIGZWin* window = native::CreateWindowFromScript(key, parent, id);
        if (!window) return false;
        const bool ok = window->QueryInterface(iid, out);
        window->Release();
        return ok;
    }
    cIGZWinMgr* WindowManager() override { return g_view ? g_view->GetWindowManager() : nullptr; }
    bool WindowManagerIsModal() override { WinMgr* manager = ActiveWinMgr(); return manager && manager->IsModal(); }   // RZ::WM() vslot 0x150
    sc4::cSC4BudgetSimulator* Budget() override { return Component<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator, sc4::kGZCLSID_cSC4BudgetSimulator); }
    int HighestAcceptedTax(int taxType) override { return native::HighestAcceptedTax(taxType); }
    int TaxHistoryDays() override {
        auto* demand = Component<sc4::cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, sc4::kGZCLSID_cSC4DemandSimulator);
        return demand ? static_cast<int>(demand->HistoryDays()) : 0;
    }
    sc4::IOrdinanceBudgetApi* Ordinances() override { return &ordinances_; }
    sc4::INeighborsBudgetApi* Neighbors() override { return CityNeighborsSimulator() ? &neighbors_ : nullptr; }
    cIGZMessageServer2* Messages() override { return SL::spMS2; }
    void AddTickNotification(cIGZMessageTarget2* target, std::uint32_t channel) override {
        StartToolTick(target, channel);
    }
    void RemoveTickNotification(cIGZMessageTarget2* target) override { StopToolTick(target); }
    void HiddenPause() override { if (auto* s = Component<sc4::cSC4Simulator>(sc4::CityComponent::Simulator, sc4::kGZCLSID_cSC4Simulator)) s->HiddenPause(); }
    void HiddenResume() override { if (auto* s = Component<sc4::cSC4Simulator>(sc4::CityComponent::Simulator, sc4::kGZCLSID_cSC4Simulator)) s->HiddenResume(); }
    // SL::spWinLocationSaver vslots 0x28 / 0x48: the tax, loan and department windows open where the player left them
    bool SaveWindowLocation(cIGZWin* window) override {
        auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver);
        return !Placed(window) && saver && saver->SaveWindowLocation(window);
    }
    bool RestoreWindowLocation(cIGZWin* window, bool keepOnScreen) override {
        auto* saver = static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver);
        return !Placed(window) && saver && saver->RestoreWindowLocation(window, keepOnScreen);
    }
    // The tax window has a place of its own on the low bar (UiPlaces.cpp), and leaves the other looks theirs.
    static bool Placed(cIGZWin* window) { return gz::g_lowBar && window && window->GetID() == 0xca4c332d; }
    void DecimalSeparator(cIGZString& out) override { out.AssignFromCString("."); }
    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return 0xff000000u | (std::uint32_t(r) << 16) | (std::uint32_t(g) << 8) | b; }
    bool FilterUICommandMessage(cGZMessage& message) override { return NativeTutorialFilterUiCommand(message); }   // a running tutorial may veto it
    sc4::ISubBudgetWindow* CreateSubBudgetWindow() override { return new sc4::cSC4SubBudgetWindow(); }   // the department dialogs

private:
    // SL::spNeighborsSim GetTotalMonthlyNeighborDealIncome / Expense: the neighbour deal rows of the budget window
    struct NeighborsBudget final : sc4::INeighborsBudgetApi {
        std::int64_t MonthlyDealIncome() override { auto* n = CityNeighborsSimulator(); return n ? n->GetTotalMonthlyNeighborDealIncome() : 0; }
        std::int64_t MonthlyDealExpense() override { auto* n = CityNeighborsSimulator(); return n ? n->GetTotalMonthlyNeighborDealExpense() : 0; }
    };
    OrdinanceBudget ordinances_;
    NeighborsBudget neighbors_;
};

// SC4MakeMoneyString (Windows 0x005f9ab0), SC4MakeFormattedMoneyString (0x005f9b50) and the number strings: the language
// manager's utility for the current language, RZ::LM() -> GetLanguageUtility(0), formats them (its grouping, separators
// and where the currency symbol goes).
class LanguageFormatter final : public sc4::ILanguageFormatter {
public:
    void FormatMoney(std::int64_t value, cIGZString& out, const cRZString& symbol) override {
        if (cIGZLanguageUtility* utility = Utility()) utility->MakeMoneyString(value, out, &symbol);
    }
    void FormatMoney(double value, cIGZString& out, const cIGZString& format, const cRZString& symbol) override {
        if (cIGZLanguageUtility* utility = Utility()) utility->MakeFormattedMoneyString(value, out, format, &symbol);
    }
    void FormatNumber(std::int64_t value, cRZString& out) override {
        if (cIGZLanguageUtility* utility = Utility()) utility->MakeNumberString(value, out);
    }

private:
    static cIGZLanguageUtility* Utility() {
        cIGZLanguageManager* manager = RZ::LM();
        return manager ? manager->GetLanguageUtility(0) : nullptr;
    }
};

class BudgetWindow final : public sc4::IBudgetUIWindow {
public:
    explicit BudgetWindow(sc4::cSC4BudgetUIWinProc* proc) : proc_(proc) { proc_->AddRef(); }
    ~BudgetWindow();   // below g_window: drops the proc's reference taken here and the module's pointer
    bool QueryInterface(std::uint32_t iid, void** out) override { return proc_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ > 1) return --refs_;
        delete this;
        return 0;
    }
    void Init() override { proc_->Init(); }
    void ShowWindow() override { proc_->ShowWindow(); }
    void HideWindow() override { proc_->HideWindow(); }
    bool IsVisible() override { return proc_->IsVisible(); }
    cIGZWin* BalanceSheetWindow() override { return proc_->Window() ? proc_->Window()->AsIGZWin() : nullptr; }
    void Update() { proc_->Update(); }

private:
    sc4::cSC4BudgetUIWinProc* proc_;
    std::uint32_t refs_ = 0;
};

BudgetWindow* g_window = nullptr;
BudgetWindow::~BudgetWindow() {
    proc_->Shutdown();
    proc_->Release();   // the constructor's reference
    if (g_window == this) g_window = nullptr;
}

// The department budget dialog's services (sc4::ISubBudgetWindowHost): the controls the original made through RZ::WCM()
// (cGZWinCtrlMgr::CreateLabel / CreateSlider / CreateButton, Mac i386 0x0016a49a / 0x0016a8be / 0x0016a18c), made here
// directly on the window classes with the same settings.
class SubBudgetHost final : public sc4::ISubBudgetWindowHost {
public:
    void SimulatorHiddenPause(bool pause) override {
        auto* simulator = Component<sc4::cSC4Simulator>(sc4::CityComponent::Simulator, sc4::kGZCLSID_cSC4Simulator);
        if (simulator) pause ? simulator->HiddenPause() : simulator->HiddenResume();
    }
    sc4::cSC4BudgetSimulator* BudgetSimulator() override {
        return Component<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator, sc4::kGZCLSID_cSC4BudgetSimulator);
    }
    sc4::cSC4OrdinanceSimulator* OrdinanceSimulator() override {
        return Component<sc4::cSC4OrdinanceSimulator>(sc4::CityComponent::OrdinanceSimulator, sc4::kGZCLSID_cSC4OrdinanceSimulator);
    }
    cIGZWinMgr* WindowManager() override { return g_view ? g_view->GetWindowManager() : nullptr; }
    gz::cIGZWinGen* CreateWinGen() override {
        void* raw = nullptr;
        return GZCOM() && GZCOM()->CreateInstance(gz::kGZCLSID_cGZWinGen, gz::kGZIID_cIGZWinGen, &raw) && raw ? static_cast<gz::cIGZWinGen*>(raw) : nullptr;
    }
    cIGZBuffer* UiImage(std::uint32_t instance) override {
        auto cached = images_.find(instance);
        if (cached != images_.end()) return cached->second;
        cIGZBuffer* image = LoadBitmapResource(0x46a006b0, instance);   // the table keeps the reference
        images_[instance] = image;
        return image;
    }
    gz::IWinFont* Font(std::uint32_t styleId) override {
        gz::IWinFontSource* source = gz::WinFontSource();
        return source ? source->Font(styleId) : nullptr;
    }
    std::uint32_t MakeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override {
        return 0xff000000u | (std::uint32_t{r} << 16) | (std::uint32_t{g} << 8) | b;
    }
    gz::cIGZWinText* CreateLabel(std::uint32_t id, const cIGZString& caption) override {
        cIGZWinMgr* manager = WindowManager();
        if (!manager) return nullptr;
        auto* label = new gz::cGZWinText(manager);
        auto* view = static_cast<gz::cIGZWinText*>(label);
        view->AddRef();
        cIGZWin* win = view->AsIGZWin();
        win->SetID(id);
        win->SetCaption(caption);
        if (gz::IWinFont* font = Font(gz::kWinDefaultFontStyle)) view->SetFont(font);
        view->SetAlignment(1);
        view->SetBackgroundOpaque(false);   // text vslot 0x40
        view->SetWinTextFlag(2, false);     // text vslot 0x1c
        view->FitWindowToText(false, false);
        return view;
    }
    gz::cIGZWinSlider* CreateSlider(std::uint32_t id, int direction, int minimum, int maximum, int value) override {
        cIGZWinMgr* manager = WindowManager();
        if (!manager) return nullptr;
        auto* slider = new gz::cGZWinSlider(manager);
        auto* view = static_cast<gz::cIGZWinSlider*>(slider);
        view->AddRef();
        view->AsIGZWin()->SetID(id);
        view->SetDirection(static_cast<gz::tSliderWindowDirection>(direction));
        if (gz::IWinCtrlFactory* factory = gz::WinCtrlFactory())
            view->SetImage(factory->Image(direction == 1 ? 0x88963ec1 : 0xa8963ec4), nullptr);
        view->SetMinimumValue(minimum);
        view->SetMaximumValue(maximum);
        view->SetValue(value);
        return view;
    }
    gz::cIGZWinBtn* CreateButton(std::uint32_t style, std::uint32_t id, const cIGZString& caption, cIGZBuffer* image) override {
        cIGZWinMgr* manager = WindowManager();
        if (!manager) return nullptr;
        auto* button = new gz::cGZWinBtn(manager);
        auto* view = static_cast<gz::cIGZWinBtn*>(button);
        view->AddRef();
        view->AsIGZWin()->SetID(id);
        view->AsIGZWin()->SetCaption(caption);
        if (!image) if (gz::IWinCtrlFactory* factory = gz::WinCtrlFactory()) image = factory->Image(0xe8963ef1);
        view->SetStyle(static_cast<int>(style), image, nullptr);
        if (image) view->AsIGZWin()->SetSize(static_cast<int>(image->Width()) / 4, static_cast<int>(image->Height()));
        return view;
    }
    cIGZWin* CreateBitmap(cIGZBuffer* image, int x, int y) override {
        cIGZWinMgr* manager = WindowManager();
        if (!manager || !image) return nullptr;
        auto* bitmap = new gz::cGZWinBMP(manager);
        cIGZWin* win = bitmap;
        win->AddRef();
        win->SetArea(x, y, x + static_cast<int>(image->Width()), y + static_cast<int>(image->Height()));
        static_cast<gz::cIGZWinBMP*>(bitmap)->SetBMP(image);
        return win;
    }
    sc4::cSC4NeighborsSimulator* NeighborsSimulator() override {
        return Component<sc4::cSC4NeighborsSimulator>(sc4::CityComponent::NeighborsSimulator, sc4::kGZCLSID_cSC4NeighborsSimulator);
    }
    gz::cIGZWinCombo* CreateComboBox() override {   // GZCOM 0x59b: an editable combo the dialog then makes read-only
        cIGZWinMgr* manager = WindowManager();
        if (!manager) return nullptr;
        auto* combo = new gz::cGZWinCombo(manager, true);
        auto* view = static_cast<gz::cIGZWinCombo*>(combo);
        view->AddRef();
        return view;
    }
    sc4::cISCPropertyHolder* Exemplar(std::uint32_t group, std::uint32_t instance) override {
        const std::uint64_t id = (std::uint64_t(group) << 32) | instance;
        auto it = exemplars_.find(id);
        if (it == exemplars_.end()) {
            void* raw = nullptr;
            const cGZPersistResourceKey key{0x6534284a, group, instance};
            auto* exemplar = SL::spRM && SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) && raw ? static_cast<sc4::cISCResExemplar*>(raw) : nullptr;
            it = exemplars_.emplace(id, exemplar).first;   // kept for the session, like the simulators' exemplars
        }
        return it->second ? it->second->AsISCPropertyHolder() : nullptr;
    }

    // ---- the single-building dialog
    sc4::cSC4BudgetSimulator* Budget() { return Component<sc4::cSC4BudgetSimulator>(sc4::CityComponent::BudgetSimulator, sc4::kGZCLSID_cSC4BudgetSimulator); }
    void LocallyFundedBuildings(std::uint32_t department, std::uint32_t kind, std::vector<sc4::cISCPropertyHolder*>& out) override {
        out.clear();
        sc4::cSC4BudgetSimulator* budget = Budget();
        sc4::cSC4DepartmentBudget* found = budget ? budget->GetDepartmentBudget(department) : nullptr;   // budget slot 28 (borrowed)
        if (!found) return;
        found->GetLocallyFundedItemsByPurpose(kind, out);   // department slot 32: one reference each
    }
    float DepartmentMaxFunding(std::uint32_t department) override {
        sc4::cSC4BudgetSimulator* budget = Budget();
        sc4::cSC4DepartmentBudget* found = budget ? budget->GetDepartmentBudget(department) : nullptr;
        return found ? found->GetMaxAllowedFundingPercentage() : 1.0f;
    }
    bool QueryBuildingService(sc4::cISCPropertyHolder* holder, std::uint32_t kind, BuildingService& out) override {
        return NativeBuildingService(holder, kind, out);
    }
    bool BuildingName(sc4::cISCPropertyHolder* holder, cRZString& out) override {
        void* raw = nullptr;
        if (!holder || !holder->QueryInterface(sc4::kGZIID_cISC4BuildingOccupant, &raw) || !raw) return false;
        auto* building = static_cast<sc4::cISC4BuildingOccupant*>(raw);
        out = building->GetBuildingName();
        building->Release();
        return out.Strlen() != 0;
    }
    bool HasBudgetItem(sc4::cISCPropertyHolder* holder, std::uint32_t purpose) override {
        sc4::cSC4BudgetSimulator* budget = Budget();
        sc4::BudgetItem item;
        return budget && holder && budget->GetBudgetItemForPurpose(holder, purpose, item);   // budget slot 51
    }
    bool SetBuildingFunding(sc4::cISCPropertyHolder* holder, std::uint32_t kind, bool secondary, float fraction) override {
        return NativeSetBuildingFunding(holder, kind, secondary, fraction);
    }
    void MoneyString(std::int64_t amount, cRZString& out) override { sc4::SC4MakeMoneyString(amount, out); }
    bool LookAtBuilding(sc4::cISCPropertyHolder* holder) override {
        void* raw = nullptr;
        if (!holder || !holder->QueryInterface(sc4::kGZIID_cISC4Occupant, &raw) || !raw) return false;
        auto* occupant = static_cast<sc4::cISC4Occupant*>(raw);
        float xyz[3] = {};
        occupant->GetPosition(xyz);
        occupant->Release();
        sc4::cSC4View3DWin* view = CityView3DWin();
        sc4::cSC4CameraControl* camera = view ? view->CameraControl() : nullptr;
        return camera && camera->SetViewTargetPosition(cS3DVector3{xyz[0], xyz[1], xyz[2]});
    }

private:
    std::map<std::uint32_t, cIGZBuffer*> images_;
    std::map<std::uint64_t, sc4::cISCResExemplar*> exemplars_;
};

}  // namespace

void SetBudgetViewWindow(cIGZWin* view) { g_view = view; }

int HighestAcceptedTax(int taxType) {
    auto* demand = Component<sc4::cSC4DemandSimulator>(sc4::CityComponent::DemandSimulator, sc4::kGZCLSID_cSC4DemandSimulator);
    return demand ? demand->HighestAcceptedTax(taxType) : -1;
}

void InstallLanguageFormatter() {
    static LanguageFormatter formatter;
    sc4::SetLanguageFormatter(&formatter);
}

sc4::IBudgetUIWindow* CreateBudgetUiWindow() {
    static BudgetHost host;
    static SubBudgetHost subHost;
    InstallLanguageFormatter();
    sc4::SetBudgetUIWinProcHost(&host);
    sc4::SetSubBudgetWindowHost(&subHost);
    g_window = new BudgetWindow(new sc4::cSC4BudgetUIWinProc());
    g_window->AddRef();
    return g_window;
}

bool BudgetUiOpen(cIGZUnknown* window) { return window && window == static_cast<cIGZUnknown*>(g_window) && g_window->IsVisible(); }
void BudgetUiRefresh(cIGZUnknown* window) { if (window && window == static_cast<cIGZUnknown*>(g_window)) g_window->Update(); }

}  // namespace native
