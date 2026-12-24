// The adapter that shows a cISC4WinCalloutBox through the IMySimCallout seam (cSC4MySim::ShowResidence i386 0x00541cf0 /
// UpdateResidence): text font style, icon, background image (-1, -1), text, point of interest, and the window's ChildAdd on
// the city view, ShowWindow, SendToBack and HideWindow.
// Port (built-in mod "simthread"): the box is a window, and a sim moves or hides it from the simulation thread too (the camera follows the
// sim, its house is demolished). There the main thread makes the call in its next frame, without a turn: it needs nothing of the city
// (platform/ToolEvents.h, ToolReplies). The call holds the box, so the count of references is both threads'.
#pragma once

#include <atomic>
#include <memory>

#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "rz/cRZAutoRefCount.h"
#include "sc4/ISC4WinCalloutBox.h"
#include "sc4/MySim.h"
#include "sc4/SLBuffer.h"

namespace native {

void NativeViewAddChildWindow(cIGZWin* window);   // app/NativeView3DWinHost.cpp

class CalloutView final : public sc4::IMySimCallout {
public:
    explicit CalloutView(sc4::cISC4WinCalloutBox* box) : box_(box) {}   // takes the box's reference
    ~CalloutView() {   // a window ends on the main thread, whoever lets go last
        if (box_) platform::ToolReplyQueue().Make([box = std::shared_ptr<sc4::cISC4WinCalloutBox>(box_, [](auto* b) { b->Release(); })] {});
    }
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
        cRZPoint point;
        point.x = static_cast<std::int32_t>(xy[0]);
        point.y = static_cast<std::int32_t>(xy[1]);
        platform::ToolReplyQueue().Make([self = cRZAutoRefCount<CalloutView>(this), point] { self.get()->box_->SetPointOfInterest(point); });
    }
    void AddToView() override { NativeViewAddChildWindow(box_->AsIGZWin()); }
    void Show() override {
        platform::AssertMainSide("a sim's callout");
        if (cIGZWin* w = box_->AsIGZWin()) w->ShowWindow();
    }
    void Activate() override { if (cIGZWin* w = box_->AsIGZWin()) w->SendToBack(); }
    void Hide() override {
        platform::ToolReplyQueue().Make([self = cRZAutoRefCount<CalloutView>(this)] {
            if (cIGZWin* w = self.get()->box_->AsIGZWin()) w->HideWindow();
        });
    }

private:
    sc4::cISC4WinCalloutBox* box_;
    std::atomic<std::uint32_t> refs_{0};
};

}  // namespace native
