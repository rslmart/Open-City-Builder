// What our small windows in the city view (app/NativeSearch.cpp, app/NativeFigures.cpp) share: made from the script that
// app/NativeMods.cpp builds out of the game's own lines, and looked after by a procedure that needs no city.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

#include "gz/WinGen.h"
#include "gz/WinInterfaces.h"
#include "gz/WinProc.h"
#include "gz/WinText.h"
#include "platform/MainSide.h"
#include "rz/cRZString.h"
#include "sc4/DialogWinProcs.h"
#include "sc4/View3DWin.h"

namespace native {

// The window `id` of the script `script`, built in the view; the caller releases it. Null: it could not be built.
inline cIGZWin* NewPanelWindow(sc4::cSC4View3DWin& view, std::uint32_t script, std::uint32_t id) {
    cIGZWin* const window = sc4::SC4CreateWindowFromScript(cGZPersistResourceKey{0, sc4::kUIScriptGroup, script}, view.AsIGZWin(), id);
    if (!window) std::fprintf(stderr, "panel %08x: the window could not be built\n", id);
    return window;
}

// Puts `proc` to a window of the script's that can have one (a GZWinGen).
inline void SetPanelProc(cIGZWin* window, gz::cIGZWinProc* proc) {
    void* out = nullptr;
    if (!window || !window->QueryInterface(gz::kGZIID_cIGZWinGen, &out) || !out) return;
    static_cast<gz::cIGZWinGen*>(out)->SetWinProc(proc);
    window->Release();
}

class PanelProc : public gz::cIGZWinProc, public platform::HearsInput {
public:
    explicit PanelProc(cIGZWin& window) : window_(window) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != gz::kGZIID_cIGZWinProc) return false;
        *out = static_cast<gz::cIGZWinProc*>(this);
        AddRef();
        return true;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ == 0) { delete this; return 0; }
        return refs_;
    }
    bool HearsFree(const cGZMessage&) const override { return true; }   // it touches its windows; the city by CityCall

protected:
    virtual ~PanelProc() = default;
    cIGZWin* Child(std::uint32_t id) const { return window_.GetChildWindowFromIDRecursive(id); }
    template <class T>
    T* As(std::uint32_t id, std::uint32_t iid) const {
        cIGZWin* const child = Child(id);
        void* out = nullptr;
        if (!child || !child->QueryInterface(iid, &out) || !out) return nullptr;
        child->Release();   // borrowed: the window keeps it
        return static_cast<T*>(out);
    }
    void Show(std::uint32_t id, bool show) const {
        if (cIGZWin* const child = Child(id)) show ? child->ShowWindow() : child->HideWindow();
    }
    void Say(std::uint32_t id, const std::string& text, std::uint32_t color) const {
        if (auto* line = As<gz::cIGZWinText>(id, gz::kGZIID_cIGZWinText)) {
            line->SetTextColor(color);
            line->SetCaption(cRZString(text.c_str()));
        }
    }

    cIGZWin& window_;

private:
    std::uint32_t refs_ = 0;
};

}  // namespace native
