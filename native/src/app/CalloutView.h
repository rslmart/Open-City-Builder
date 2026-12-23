// The adapter that shows a cISC4WinCalloutBox through the IMySimCallout seam (cSC4MySim::ShowResidence i386 0x00541cf0 /
// UpdateResidence): text font style, icon, background image (-1, -1), text, point of interest, and the window's ChildAdd on
// the city view, ShowWindow, SendToBack and HideWindow.
// Port (built-in mod "simthread"): the box is a window, and a sim moves or hides it from the simulation thread too (the camera follows the
// sim, its house is demolished). There the call waits for the main thread's turn, and the box with it.
#pragma once

#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/ISC4WinCalloutBox.h"
#include "sc4/MySim.h"
#include "sc4/SLBuffer.h"
#include "sc4/ServiceLocator.h"

namespace native {

void NativeViewAddChildWindow(cIGZWin* window);   // app/NativeView3DWinHost.cpp

class CalloutView final : public sc4::IMySimCallout, public cIGZMessageTarget2, public platform::MainSide {
public:
    explicit CalloutView(sc4::cISC4WinCalloutBox* box) : box_(box) {}   // takes the box's reference
    ~CalloutView() override { if (box_) box_->Release(); }
    bool QueryInterface(std::uint32_t iid, void** out) override { return box_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { const std::uint32_t left = --refs_; if (left == 0) delete this; return left; }
    void SetStyle(std::uint32_t style) override { box_->SetTextFontStyle(style); }                 // 0x2c
    void SetOptions(int options) override { (void)options; box_->SetIcon(nullptr); }   // 0x30 SetIcon(0): ShowResidence passes 0
    void SetImage(const cGZPersistResourceKey& key) override {
        cSLBuffer image(key, 1, false);
        if (cIGZBuffer* buffer = image.GetBuffer()) box_->SetBackgroundImage(buffer, -1, -1);   // 0x10
    }
    void SetText(const cIGZString& text) override { box_->SetText(text); }                       // 0x20
    void SetScreenPosition(const float* xy) override {                                           // 0x3c
        const auto x = static_cast<std::int32_t>(xy[0]), y = static_cast<std::int32_t>(xy[1]);
        if (!Later(kMove, x, y)) Move(x, y);
    }
    void AddToView() override { NativeViewAddChildWindow(box_->AsIGZWin()); }
    void Show() override {
        platform::AssertMainSide("a sim's callout");
        if (cIGZWin* w = box_->AsIGZWin()) w->ShowWindow();
    }
    void Activate() override { if (cIGZWin* w = box_->AsIGZWin()) w->SendToBack(); }
    void Hide() override { if (!Later(kHide, 0, 0)) HideNow(); }

    bool DoMessage(cIGZMessage2* message) override {   // only what Later held
        auto* held = static_cast<cIGZMessage2Standard*>(message);
        if (held->GetType() == kHide) HideNow();
        else Move(static_cast<std::int32_t>(held->GetData1()), static_cast<std::int32_t>(held->GetData2()));
        return true;
    }

private:
    static constexpr std::uint32_t kMove = 1, kHide = 2;
    bool Later(std::uint32_t call, std::int32_t x, std::int32_t y) {
        if (!SL::spMS2 || platform::OnMainThread()) return false;
        const cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard);
        message->SetType(call);
        message->SetData1(static_cast<std::uint32_t>(x));
        message->SetData2(static_cast<std::uint32_t>(y));
        return static_cast<cGZMessageServer2*>(SL::spMS2)->Hold(this, message);
    }
    void Move(std::int32_t x, std::int32_t y) {
        cRZPoint point;
        point.x = x;
        point.y = y;
        box_->SetPointOfInterest(point);
    }
    void HideNow() { if (cIGZWin* w = box_->AsIGZWin()) w->HideWindow(); }

    sc4::cISC4WinCalloutBox* box_;
    std::uint32_t refs_ = 0;
};

}  // namespace native
