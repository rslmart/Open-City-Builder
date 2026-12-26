// cSC4View3DWin keeps the MySim procedure as IMySimWindow; the recovered class is a plain window procedure, so this
// forwards to it (one reference on the procedure, released with the adapter). The panel's window has this one for its
// procedure, so it says too what the procedure says of the player's input.
#pragma once
#include "sc4/MySimWinProc.h"
#include "sc4/View3DWin.h"

namespace native {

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
    bool HearsFree(const cGZMessage& message) const override { return proc_->HearsFree(message); }
    void Init() override { proc_->Init(); }
    void Show() override { proc_->Show(); }
    void Hide() override { proc_->Hide(); }

private:
    sc4::cSC4MySimWinProc* proc_;
    std::uint32_t refs_ = 0;
};

}  // namespace native
