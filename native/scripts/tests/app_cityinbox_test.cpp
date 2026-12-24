// What a paint does not do itself (app/CityInbox.h, platform/Painting.h): the painting mark and a dialog opened by a paint, the calls
// that wait for the city's next turn, the figures the windows show (app/ShownCity.h), and the list of places that reach the city from a paint.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "app/CameraMail.h"
#include "app/CityInbox.h"
#include "app/NativeWinMgr.h"
#include "app/ShownCity.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct IdleHooks final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
};
struct Listener final : cIGZMessageTarget2 {
    int refs = 0, touched = 0;
    std::vector<std::uint32_t> got;
    sc4::CameraZoomRotation before, now;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { ++touched; return std::uint32_t(++refs); }
    std::uint32_t Release() override { ++touched; return std::uint32_t(--refs); }
    bool DoMessage(cIGZMessage2* message) override {
        auto* m = static_cast<cIGZMessage2Standard*>(message);
        got.push_back(m->GetType());
        before = *static_cast<const sc4::CameraZoomRotation*>(m->GetVoid1());
        now = *static_cast<const sc4::CameraZoomRotation*>(m->GetVoid2());
        return true;
    }
};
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
    int paused = 0;
    const auto paint = [&](const char* name) {   // what a paint asks for, then a pause and its end
        const platform::PaintScope painting(true);
        native::AskCity([&, view = std::string(name)] {
            CHECK(!platform::Painting());
            done += view;
            native::AskCity([&] { done += '.'; });   // asked by a call: made inside it
        });
        native::AskCity([&] { ++paused; });
        native::AskCity([&] { --paused; done += paused ? '!' : '-'; });
    };
    paint("a");   // the mod off: made where it is asked
    CHECK(done == "a.-" && native::g_cityInbox.Waiting() == 0);
    IdleHooks hooks;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
    done.clear();
    paint("b");
    paint("c");
    CHECK(done.empty() && paused == 0);
    native::AskCity([&] { done += 'd'; });   // not from a paint: at once, after what waits
    CHECK(done == "b.-c.-d");
    paint("e");
    native::g_cityInbox.Drop();   // the city goes with its pause count: nothing is made, nothing stays paused
    native::g_cityInbox.Run();
    CHECK(done == "b.-c.-d" && paused == 0);

    {   // a frame's services: with the city at once, without it at the start of the next turn
        std::string made;
        native::AskTurn([&] { made += 'a'; });
        {
            platform::CityReleaseWindow window;
            CHECK(!platform::OwnsCityLock());
            native::AskTurn([&] { made += platform::OwnsCityLock() ? 'b' : '?'; });
            CHECK(made == "a" && native::g_cityInbox.Waiting() == 1);
        }
        native::g_cityInbox.Run();
        CHECK(made == "ab" && native::g_cityInbox.Waiting() == 0);
    }

    {   // a camera message sent by a paint: the drawing hears it at once, and no listener of the city's is so much as referenced
        auto* server = new cGZMessageServer2();
        server->AddRef();
        Listener drawing, city;
        server->AddNotification(&drawing, sc4::kMsgCameraTargetDone);
        server->AddNotification(&city, sc4::kMsgCameraTargetDone);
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
        message->Release();
        before = now = {};   // the camera goes on
        CHECK(drawing.got.size() == 1 && city.got.empty() && city.touched == 0 && drawing.touched == 0);
        native::g_cityInbox.Run();
        CHECK(drawing.got.size() == 1 && city.got.size() == 1);
        CHECK(city.before.zoom == 1 && city.before.rotation == 2 && city.now.zoom == 3 && city.now.rotation == 0);
        server->RemoveNotification(&drawing, sc4::kMsgCameraTargetDone);
        server->RemoveNotification(&city, sc4::kMsgCameraTargetDone);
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
