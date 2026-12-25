// What a paint does not do itself (app/CityInbox.h, platform/Painting.h): the painting mark and a dialog opened by a paint, the calls
// that the city's owner makes (platform::CityCall), the figures the windows show (app/ShownCity.h), and the list of places that reach the city from
// a paint.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "app/CameraMail.h"
#include "app/CityInbox.h"
#include "app/NativeWinMgr.h"
#include "app/ShownCity.h"
#include "city_owner.h"
#include "platform/MainSide.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct IdleHooks final : platform::CityWorkerHooks {
    void HandleToolEvents() override {
        platform::ToolEventQueue().Drain([](const platform::ToolEvent&) { return true; }, [](const platform::ToolEvent& event) { event.call(); });
    }
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
};
struct Listener final : cIGZMessageTarget2, platform::TurnNeeds {   // as a window: now
    Need need = Need::Now;
    Need Needs(cIGZMessage2*) const override { return need; }
    int refs = 0, touched = 0;
    std::vector<std::uint32_t> got;
    sc4::CameraZoomRotation before, now;
    std::string heard;   // each message's before and after
    bool views = false;   // the copy has them too
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { ++touched; return std::uint32_t(++refs); }
    std::uint32_t Release() override { ++touched; return std::uint32_t(--refs); }
    bool DoMessage(cIGZMessage2* message) override {
        auto* m = static_cast<cIGZMessage2Standard*>(message);
        got.push_back(m->GetType());
        if (need == Need::Free && !views) return true;   // a copy for a frame without a turn has numbers alone
        before = *static_cast<const sc4::CameraZoomRotation*>(m->GetVoid1());
        now = *static_cast<const sc4::CameraZoomRotation*>(m->GetVoid2());
        for (int n : {before.zoom, before.rotation, now.zoom, now.rotation}) heard += std::to_string(n);
        return true;
    }
};
// The simulation thread has the city until it has taken every call that waits.
void LetTheOwnerRun() {
    LetTheOwner([] { return platform::ToolEventQueue().Empty(); });
}
}  // namespace

int main() {
    setenv("SC4_PAINTCHECK", "1", 1);
    platform::MarkMainThread();
    {   // a dialog opened by a paint: its frames do not paint, and the paint goes on when it ends
        native::WinMgr windows;
        int frames = 0;
        windows.modalPump = [&] {
            CHECK(!platform::Painting());
            ++frames;
            windows.PostWinMessage(gz::kWinMgrMsgEndModal, 0, 7, 0);
        };
        const platform::PaintScope painting(true);
        CHECK(windows.RunModalLoop(nullptr, nullptr, 0, 0) == 7 && frames == 1 && platform::Painting());
    }
    CHECK(!platform::Painting());

    std::string done;
    int paused = 0, onSim = 0, made = 0;
    const auto note = [&] { ++made, onSim += !platform::OnMainThread(); };
    const auto paint = [&](const char* name) {   // what a paint asks for, then a pause and its end
        const platform::PaintScope painting(true);
        native::AskCity([&, view = std::string(name)] {
            CHECK(!platform::Painting());
            note();
            done += view;
            native::AskCity([&] { done += '.'; });   // asked by a call: with the mod off made inside it, else behind what waits
        });
        native::AskCity([&] { note(), ++paused; });
        native::AskCity([&] { note(), --paused, done += paused ? '!' : '-'; });
    };
    paint("a");   // the mod off: made where it is asked
    CHECK(done == "a.-" && platform::ToolEventQueue().Empty());
    IdleHooks hooks;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
    done.clear();
    onSim = made = 0;
    paint("b");
    paint("c");
    CHECK(done.empty() && paused == 0);
    LetTheOwnerRun();
    CHECK(done == "b-c-.." && made == 6 && onSim == 6);   // each once, in order, on the simulation thread
    native::AskCity([&] { done += 'd'; });   // not from a paint, the city here: at once
    CHECK(done == "b-c-..d");
    {
        platform::CityReleaseWindow window;   // ... without the city: its owner's
        native::AskCity([&] { note(), done += 'e'; });
        LetTheOwnerRun();
    }
    CHECK(done == "b-c-..de" && made == 7 && onSim == 7);
    {   // a save makes a window's call that waits, not a paint's: that one comes after it
        std::string order;
        {
            const platform::PaintScope painting(true);
            native::AskCity([&] { order += 'p'; });
        }
        native::AskCity([&] { order += 'w'; });
        platform::FinishCityCalls();
        CHECK(order == "w");
        LetTheOwnerRun();
        CHECK(order == "wp");
    }
    paint("f");
    platform::ToolEventQueue().Drop();   // the city goes with its pause count: nothing is made on the next one, nothing stays paused
    paint("g");
    LetTheOwnerRun();
    CHECK(done == "b-c-..deg-." && paused == 0);

    {   // a camera message sent by a paint: the drawing hears it at once, and no listener of the city's is so much as referenced
        static Listener* window = nullptr;
        auto* server = new cGZMessageServer2();
        server->AddRef();
        Listener drawing, city, later;
        window = &later;
        static Listener* drawn = nullptr;   // the renderer is the main thread's to the server too
        drawn = &drawing;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == window || target == drawn; }, nullptr);
        server->AddNotification(&drawing, sc4::kMsgCameraTargetDone);
        server->AddNotification(&city, sc4::kMsgCameraTargetDone);
        server->AddNotification(&later, sc4::kMsgCameraTargetDone);
        city.touched = drawing.touched = 0;
        sc4::CameraZoomRotation before{1, 2}, now{3, 0};
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(sc4::kMsgCameraTargetDone);
        message->SetVoid1(&before);
        message->SetVoid2(&now);
        {
            const platform::PaintScope painting(true);
            native::MailCameraMessage(message, server, {&drawing, nullptr});
        }
        before = now = {};   // the camera goes on
        CHECK(drawing.got.size() == 1 && city.got.empty() && city.touched == 0 && drawing.touched == 0);
        LetTheOwnerRun();
        CHECK(drawing.got.size() == 1 && city.got.size() == 1 && later.got.empty());
        CHECK(city.before.zoom == 1 && city.before.rotation == 2 && city.now.zoom == 3 && city.now.rotation == 0);
        before = {3, 0}, now = {4, 1};   // and moves once more before a window has heard of the first move
        {
            const platform::PaintScope painting(true);
            native::MailCameraMessage(message, server, {&drawing, nullptr});
        }
        LetTheOwnerRun();
        server->SendHeld();   // a window hears them in a turn, after the calls are gone: each with its own views
        CHECK(later.heard == "12303041");
        CHECK(drawing.got.size() == 2);   // and the drawing, which heard both at once, not again
        later.heard.clear();
        city.heard.clear();
        server->AddNotification(&later, sc4::kMsgCameraTargetChanged);
        std::thread([&] {   // the simulation thread's camera moves twice, with one message and one pair of views as the controller has
            auto* reused = new cRZMessage2Standard();
            reused->AddRef();
            reused->SetVoid1(&before);
            reused->SetVoid2(&now);
            before = {1, 1}, now = {2, 2};
            reused->SetType(sc4::kMsgCameraTargetChanged);
            native::SendCameraMessage(reused, server, &drawing);
            before = {2, 2}, now = {3, 3};
            reused->SetType(sc4::kMsgCameraTargetDone);
            native::SendCameraMessage(reused, server, &drawing);
            reused->Release();
        }).join();
        before = now = {};
        CHECK(city.heard == "2233" && later.heard.empty() && drawing.got.size() == 2);   // the city at once, a window in a turn
        later.got.clear();
        server->SendHeld();
        CHECK(later.heard == "11222233" && (later.got == std::vector<std::uint32_t>{sc4::kMsgCameraTargetChanged, sc4::kMsgCameraTargetDone}));
        // the same for those that hear it without a turn
        later.need = drawing.need = platform::TurnNeeds::Need::Free;
        later.got.clear();
        std::thread([&] { native::SendCameraMessage(message, server, &drawing); server->ReleaseFree(); }).join();
        server->SendFree();
        CHECK(later.got.size() == 1 && drawing.got.size() == 2);
        // ... but a zoom's or a rotation's two views, which last
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == window || target == drawn; }, &native::CopyViewForWindows);
        server->AddNotification(&later, sc4::kMsgCameraZoomRotationDone);
        later.heard.clear();
        later.views = true;
        message->SetType(sc4::kMsgCameraZoomRotationDone);
        before = {1, 3}, now = {5, 2};
        std::thread([&] { native::SendCameraMessage(message, server, &drawing); server->ReleaseFree(); }).join();
        before = now = {};
        server->SendFree();
        CHECK(later.heard == "1352" && server->HeldCount() == 0);
        server->RemoveNotification(&later, sc4::kMsgCameraZoomRotationDone);
        message->Release();
        server->RemoveNotification(&later, sc4::kMsgCameraTargetChanged);
        server->RemoveNotification(&drawing, sc4::kMsgCameraTargetDone);
        server->RemoveNotification(&city, sc4::kMsgCameraTargetDone);
        server->RemoveNotification(&later, sc4::kMsgCameraTargetDone);
        server->Release();
    }

    {   // the check names a place once
        const platform::PaintScope painting(true);
        bool first = false, again = true;
        for (int i = 0; i < 2; ++i) (i ? again : first) = platform::NotePaintRead("the test's city");
        CHECK(first && !again);
    }

    {   // the figures: the owner sees each change at once, a paint those of the last turn's end, all of one moment, and none of a closed city
        static native::CityFigures city;
        static int reads, listed;   // of the live city, and those the check lists
        native::ShownCity shown([](native::CityFigures& out) {
            ++reads;
            listed += platform::tShowing;
            out = city;
        });
        const auto painted = [&] {
            const platform::PaintScope painting(true);
            return shown.Now();
        };
        city.city = true, city.name = "Old", city.day = 1, city.funds = 100;
        shown.Publish();
        city.day = 2, city.funds = -5, city.paused = true;   // an edit while paused: no tick follows, and its notification comes before the picture
        reads = listed = 0;
        shown.BeginNotice();
        {
            const platform::ShowScope handler(true);
            CHECK(shown.Now().day == 2);
            CHECK(shown.Now().funds == -5 && shown.Now().paused);
            CHECK(reads == 1 && listed == 0);   // one packet for all it shows
        }
        shown.EndNotice();
        {
            const platform::ShowScope handler(true);   // without a packet: right, and listed
            CHECK(shown.Now().funds == -5 && listed == 1);
        }
        CHECK(painted().day == 1 && painted().funds == 100 && !painted().paused);
        shown.Publish();
        CHECK(painted().day == 2 && painted().funds == -5 && painted().paused);
        city = {};
        shown.Publish();
        CHECK(!painted().city && painted().name.empty() && painted().funds == 0 && !painted().paused);
    }
    {   // the check reports a read by what shows, not one by the copy
        bool copied = true, showed = false;
        platform::CopyFromCity([&] { copied = platform::NoteShownRead("a copied value"); }, [&] { showed = platform::NoteShownRead("a live value"); });
        CHECK(!copied && showed && !platform::tShowing);
    }
    platform::CityShutdownRelease();

    if (!failures) std::printf("city inbox: ok\n");
    return failures != 0;
}
