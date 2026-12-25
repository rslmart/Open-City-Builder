#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <functional>
#include <thread>
#include <cstdio>
#include <vector>

#include "fake_winmgr.h"
#include "gz/cGZMessageServer2.h"
#include "platform/MainSide.h"
#include "platform/MainThread.h"
#include "rz/cRZMessage2Standard.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Target final : cIGZMessageTarget2, platform::TurnNeeds {   // as a window: now
    Need Needs(cIGZMessage2*) const override { return Need::Now; }
    int refs = 1;
    std::vector<std::uint32_t> got;
    std::function<void()> onMessage;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool DoMessage(cIGZMessage2* m) override {
        got.push_back(m->GetType());
        if (onMessage) onMessage();
        return true;
    }
};

// A window that says what it needs a turn for.
struct Bar final : cIGZMessageTarget2, platform::TurnNeeds {
    Need need = Need::Later;
    std::vector<std::uint32_t> got;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* m) override { got.push_back(m->GetType()); return true; }
    Need Needs(cIGZMessage2*) const override { return need; }
};

// A window that does not say what it needs.
struct Mute final : cIGZMessageTarget2 {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2*) override { return true; }
};

// A window that is long in saying what it needs.
struct Slow final : cIGZMessageTarget2, platform::TurnNeeds {
    int refs = 1;
    mutable std::atomic<bool> asked{false}, go{false}, gaveUp{false};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool DoMessage(cIGZMessage2*) override { return true; }
    Need Needs(cIGZMessage2*) const override {
        asked = true;
        for (int i = 0; !go && i < 3000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        gaveUp = !go;
        return Need::No;
    }
};

// A listener that, on its last reference, removes its own notifications from the server (as cSC4NetworkTool::Shutdown from its
// destructor): the server's destructor releases it while emptying its table.
struct SelfRemovingTarget final : cIGZMessageTarget2 {
    cGZMessageServer2* server = nullptr;
    int refs = 1, removals = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override {
        if (--refs == 0) {
            for (std::uint32_t type : {20u, 21u}) removals += server->RemoveNotification(this, type) ? 1 : 0;
            delete this;
            return 0;
        }
        return refs;
    }
    bool DoMessage(cIGZMessage2*) override { return true; }
};

struct Framework final : IMessageServerFramework {
    int added = 0, removed = 0;
    void AddTickClient(cIGZSystemService*) override { ++added; }
    void RemoveTickClient(cIGZSystemService*) override { ++removed; }
};

static cRZMessage2Standard* Msg(std::uint32_t type) {
    auto* m = new cRZMessage2Standard();
    m->AddRef();
    m->SetType(type);
    return m;
}

// The queue takes its own reference: drop the one Msg() made.
static void Post(cGZMessageServer2* server, cRZMessage2Standard* message, bool toFront) {
    server->MessagePost(message, toFront);
    message->Release();
}

int main() {
    Framework framework;
    SetMessageServerFramework(&framework);
    auto* server = new cGZMessageServer2();
    server->AddRef();
    CHECK(server->GetServiceID() == 0x04fa845b && server->GetServicePriority() == 5000000);
    CHECK(server->Init() && server->Shutdown() && framework.added == 1 && framework.removed == 1);

    Target a, b, everything;
    CHECK(server->AddNotification(&a, 10) && server->AddNotification(&a, 10) && server->AddNotification(&b, 10));
    CHECK(server->AddNotification(&everything, 0) && a.refs == 2);       // a single reference despite adding twice
    auto* ten = Msg(10);
    auto* eleven = Msg(11);
    CHECK(server->MessageSend(ten));
    CHECK(a.got == std::vector<std::uint32_t>{10} && b.got.size() == 1 && everything.got == std::vector<std::uint32_t>{10});
    server->MessageSend(eleven);
    CHECK(a.got.size() == 1 && everything.got.size() == 2);

    // posting is deferred to the tick; front posts jump the queue
    Post(server, Msg(10), false);
    Post(server, Msg(11), true);
    CHECK(server->GetMessageQueueSize() == 2);
    a.got.clear();
    everything.got.clear();
    server->OnTick(16);
    CHECK(server->GetMessageQueueSize() == 0 && everything.got == (std::vector<std::uint32_t>{11, 10}) && a.got == std::vector<std::uint32_t>{10});

    // a message posted from inside a handler is delivered in the same tick when the queue is always cleared
    b.onMessage = [&] { Post(server, Msg(11), false); b.onMessage = nullptr; };
    everything.got.clear();
    Post(server, Msg(10), false);
    server->OnTick(16);
    CHECK(everything.got == (std::vector<std::uint32_t>{10, 11}));
    // ... and only on the next tick when it is not
    server->SetAlwaysClearQueueOnTick(false);
    b.onMessage = [&] { Post(server, Msg(11), false); b.onMessage = nullptr; };
    everything.got.clear();
    Post(server, Msg(10), false);
    server->OnTick(16);
    CHECK(everything.got == std::vector<std::uint32_t>{10} && server->GetMessageQueueSize() == 1);
    server->OnTick(16);
    CHECK(everything.got == (std::vector<std::uint32_t>{10, 11}));
    server->SetAlwaysClearQueueOnTick(true);

    // changes made while a message is delivered are deferred until it finishes
    Target late;
    a.onMessage = [&] { server->AddNotification(&late, 10); server->RemoveNotification(&b, 10); a.onMessage = nullptr; };
    b.got.clear();
    server->MessageSend(ten);
    CHECK(late.got.empty() && b.got.size() == 1);        // b was already in the delivery list
    server->MessageSend(ten);
    CHECK(late.got.size() == 1 && b.got.size() == 1);    // from now on late listens and b does not

    // general posts go to one target only and can be cancelled
    Target solo;
    server->GeneralMessagePostToTarget(ten, &solo);
    server->GeneralMessagePostToTarget(eleven, &solo);
    server->GeneralMessagePostToTarget(eleven, &late);
    server->CancelGeneralMessagePostsToTarget(&late);
    server->OnTick(16);
    CHECK(solo.got == (std::vector<std::uint32_t>{10, 11}));
    size_t lateBefore = late.got.size();
    server->OnTick(16);
    CHECK(late.got.size() == lateBefore && solo.got.size() == 2);

    // port: a send to the listeners a test picks
    late.got.clear();
    everything.got.clear();
    CHECK(server->MessageSendTo(ten, [&](cIGZMessageTarget2* target) { return target == &late; }));
    CHECK(late.got.size() == 1 && everything.got.empty());

    // port: what another thread sends reaches the windows when the main thread asks, once, and takes no reference to them; the others at once
    {
        platform::MarkMainThread();
        static Target window;
        CHECK(server->AddNotification(&window, 10));
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window; });
        const int refs = window.refs;
        int refsMeanwhile = 0;
        window.got.clear();
        late.got.clear();
        late.onMessage = [&] { refsMeanwhile = window.refs; };
        std::thread([&] { server->MessageSend(ten); server->MessageSend(ten); server->MessageSend(eleven); }).join();
        CHECK(late.got.size() == 2 && window.got.empty() && refsMeanwhile == refs);
        server->SendHeld();
        CHECK(window.got.size() == 2 && late.got.size() == 2 && window.refs == refs);
        server->MessageSend(ten);   // the main thread's own: everybody at once
        CHECK(window.got.size() == 3);
        std::thread([&] { server->MessageSend(ten); }).join();
        server->DropHeld();
        server->SendHeld();
        CHECK(window.got.size() == 3);
        // posted to one target, and a call past the server: held with what they carry, until cancelled
        struct Subject final : cIGZUnknown {
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return ++refs; }
            std::uint32_t Release() override { return --refs; }
            std::uint32_t refs = 0;
        } subject;
        const auto about = [&] {
            auto* message = new cRZMessage2Standard;
            message->SetType(10);
            message->SetVoid1(&subject);
            message->SetIGZUnknown(&subject);
            return cRZAutoRefCount<cIGZMessage2>(message);
        };
        std::thread([&] {
            const auto message = about();
            server->GeneralMessagePostToTarget(message, &window);
            server->GeneralMessagePostToTarget(message, &late);
            server->OnTick(0);
            CHECK(server->Hold(&window, message) && !server->Hold(&late, message) && server->Hold(&late, message, true));
        }).join();
        CHECK(window.got.size() == 3 && late.got.size() == 5 && subject.refs == 1 && server->HeldCount() == 3);
        server->SendHeld();
        CHECK(window.got.size() == 5 && late.got.size() == 6 && subject.refs == 0 && !server->Hold(&window, ten));
        std::thread([&] {
            const auto message = about();
            CHECK(server->Hold(&window, message));
            server->CancelHeld(&window, &server);   // another subject
            CHECK(server->HeldCount() == 1);
            server->CancelHeld(&window, &subject);
            server->GeneralMessagePostToTarget(message, &window);
            server->OnTick(0);
            CHECK(server->HeldCount() == 1);
            server->CancelGeneralMessagePostsToTarget(&window);
        }).join();
        CHECK(server->HeldCount() == 0 && subject.refs == 0);
        // a call that is no message: in order with them, with what it holds, and gone with the view
        std::vector<std::size_t> heardBefore;
        const auto call = [&](cIGZUnknown* holds) { return [&, held = cRZAutoRefCount<cIGZUnknown>(holds)] { heardBefore.push_back(window.got.size()); }; };
        window.got.clear();
        std::thread([&] { CHECK(server->HoldCall(call(&subject))); server->MessageSend(ten); CHECK(server->HoldCall(call(&subject))); }).join();
        CHECK(heardBefore.empty() && server->HeldCount() == 3 && subject.refs == 2);
        server->SendHeld();
        CHECK((heardBefore == std::vector<std::size_t>{0, 1}) && subject.refs == 0 && !server->HoldCall(call(nullptr)));
        std::thread([&] { server->HoldCall(call(&subject)); }).join();
        server->DropHeld();
        server->SendHeld();
        CHECK(heardBefore.size() == 2 && subject.refs == 0);
        // what a window can show late asks for no turn, what it ignores is not kept; the city's listener hears all of it inside the send
        {
            static Bar bar;
            server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window || target == &bar; });
            CHECK(server->AddNotification(&bar, 12) && server->AddNotification(&bar, 13) && server->AddNotification(&late, 12) && server->AddNotification(&window, 13));
            auto *twelve = Msg(12), *thirteen = Msg(13);
            const auto send = [&](cIGZMessage2* message) { std::thread([&] { server->MessageSend(message); }).join(); };
            late.got.clear();
            window.got.clear();
            bar.need = platform::TurnNeeds::Need::No;
            send(twelve);
            CHECK(late.got.size() == 1 && server->HeldCount() == 0);
            bar.need = platform::TurnNeeds::Need::Later;
            send(twelve);
            send(twelve);
            CHECK(late.got.size() == 3 && server->HeldCount() == 2 && !server->HoldsNow() && server->HeldByType() == " 0000000cx2");
            send(thirteen);   // the other window did not say: now
            CHECK(server->HoldsNow() && server->HeldByType() == " 0000000cx2 0000000dx1!");
            send(twelve);
            server->SendHeld();   // in the order they were sent
            CHECK((bar.got == std::vector<std::uint32_t>{12, 12, 13, 12}) && window.got.size() == 1 && late.got.size() == 4 && !server->HoldsNow());
            // the same for a post to it alone (a tick that posts itself again), which is asked again while it waits
            const auto post = [&] { std::thread([&] { server->GeneralMessagePostToTarget(twelve, &bar); server->OnTick(0); }).join(); };
            bar.need = platform::TurnNeeds::Need::No;
            post();
            CHECK(server->HeldCount() == 0);
            bar.need = platform::TurnNeeds::Need::Idle;
            post();
            CHECK(server->HeldCount() == 1 && !server->HoldsNow() && !server->HoldsLater());
            bar.need = platform::TurnNeeds::Need::Later;
            CHECK(!server->HoldsNow() && server->HoldsLater());
            bar.need = platform::TurnNeeds::Need::Now;
            CHECK(server->HoldsNow());
            server->SendHeld();
            CHECK(bar.got.size() == 5 && !server->HoldsNow());
            // one that hears it inside the send does not hear the copy for the others again
            bar.need = platform::TurnNeeds::Need::City;
            send(twelve);
            CHECK(bar.got.size() == 6 && server->HeldCount() == 0);
            send(thirteen);
            CHECK(bar.got.size() == 7 && server->HeldCount() == 1);
            server->SendHeld();
            CHECK(bar.got.size() == 7 && window.got.size() == 2);
            // what a window needs no city for: a copy, once it is released, without a turn; the other window hears its own in the turn, each once
            window.got.clear();
            bar.got.clear();
            bar.need = platform::TurnNeeds::Need::Free;
            send(twelve);
            CHECK(server->HeldCount() == 0);
            server->SendFree();
            CHECK(bar.got.empty());   // its figures are not published yet
            server->ReleaseFree();
            twelve->SetType(99);   // the sender uses its message again
            send(thirteen);
            server->SendFree();
            CHECK((bar.got == std::vector<std::uint32_t>{12}) && window.got.empty() && server->HeldCount() == 1);
            twelve->SetType(12);
            server->SendHeld();   // in a turn all of it
            CHECK((bar.got == std::vector<std::uint32_t>{12, 13}) && window.got.size() == 1);
            send(twelve);
            server->DropHeld();
            server->ReleaseFree();
            server->SendFree();
            CHECK(bar.got.size() == 2);
            // posted to one window alone: with the other free ones, in order and once released, to that window and to no other listener of its type
            bar.got.clear();
            window.got.clear();
            static Bar other;   // free for it as well
            other.need = platform::TurnNeeds::Need::Free;
            server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window || target == &bar || target == &other; });
            CHECK(server->AddNotification(&other, 12));
            send(thirteen);
            post();
            CHECK(server->HeldCount() == 1);   // the 13 of the other window, which did not say
            server->SendFree();
            CHECK(bar.got.empty());
            server->ReleaseFree();
            twelve->SetType(99);   // it has a copy
            server->SendFree();
            twelve->SetType(12);
            post();   // not released
            server->SendFree();
            CHECK((bar.got == std::vector<std::uint32_t>{13, 12}) && other.got.empty() && window.got.empty() && server->HeldCount() == 1);
            server->SendHeld();
            CHECK(server->RemoveNotification(&other, 12));
            CHECK((bar.got == std::vector<std::uint32_t>{13, 12, 12}) && other.got.empty() && (window.got == std::vector<std::uint32_t>{13}));
            // one that goes away first: with its cancelled posts nothing of it is left, the others' stay released; one that cancels nothing is kept until it has heard
            struct Gone final : cIGZMessageTarget2, platform::TurnNeeds {
                struct Seen { int heard = 0, ended = 0; };
                Seen& seen;
                int refs = 1;
                explicit Gone(Seen& s) : seen(s) {}
                ~Gone() { ++seen.ended; }
                bool QueryInterface(std::uint32_t, void**) override { return false; }
                std::uint32_t AddRef() override { return ++refs; }
                std::uint32_t Release() override {
                    const int left = --refs;
                    if (left == 0) delete this;
                    return left;
                }
                bool DoMessage(cIGZMessage2*) override { ++seen.heard; return true; }
                Need Needs(cIGZMessage2*) const override { return Need::Free; }
            };
            server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window || target == &bar || dynamic_cast<Gone*>(target); });
            const auto postGone = [&](Gone* gone) { std::thread([&] { server->GeneralMessagePostToTarget(twelve, gone); server->OnTick(0); }).join(); };
            Gone::Seen cancelled, kept, dropped;
            bar.got.clear();
            auto* gone = new Gone(cancelled);
            postGone(gone);
            post();
            server->ReleaseFree();
            post();
            CHECK(gone->refs == 2 && !server->HoldsLater() && server->HeldCount() == 0);
            server->CancelGeneralMessagePostsToTarget(gone);
            CHECK(gone->refs == 1);
            gone->Release();   // its owner lets it go
            CHECK(cancelled.ended == 1);
            server->SendFree();
            CHECK(cancelled.heard == 0 && bar.got.size() == 1);   // the second one is not released by it
            gone = new Gone(kept);
            postGone(gone);
            gone->Release();
            CHECK(kept.ended == 0);
            server->ReleaseFree();
            server->SendFree();
            CHECK(kept.heard == 1 && kept.ended == 1);
            gone = new Gone(dropped);
            postGone(gone);
            gone->Release();
            server->DropHeld();
            CHECK(dropped.heard == 0 && dropped.ended == 1);
            // what a main side listener only notes for the city: at once on the sending thread, and not again in the turn
            window.got.clear();
            bar.got.clear();
            bar.need = platform::TurnNeeds::Need::City;
            send(twelve);
            CHECK(bar.got.size() == 1 && server->HeldCount() == 0);
            post();
            CHECK(bar.got.size() == 2 && server->HeldCount() == 0);
            bar.got.pop_back();
            send(thirteen);   // the other window's waits, and the turn brings it to that one only
            CHECK(bar.got.size() == 2 && window.got.empty() && server->HeldCount() == 1);
            server->SendHeld();
            CHECK(bar.got.size() == 2 && window.got.size() == 1);
            for (std::uint32_t type : {12u, 13u}) CHECK(server->RemoveNotification(&bar, type));
            CHECK(server->RemoveNotification(&late, 12) && server->RemoveNotification(&window, 13));
            twelve->Release();
            thirteen->Release();
        }
        server->HoldForWindows(nullptr);
        late.onMessage = nullptr;
        CHECK(server->RemoveNotification(&window, 10));
    }

    // port: while another thread asks a window what it needs, the lock is free for the main thread's frame, and a window removed
    // meanwhile is kept until that frame lets it go
    {
        static Slow slow;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &slow; });
        CHECK(server->AddNotification(&slow, 31));
        auto* message = Msg(31);
        std::thread sender([&] { server->MessageSend(message); });
        while (!slow.asked) std::this_thread::yield();
        server->SendFree();
        CHECK(server->RemoveNotification(&slow, 31) && slow.refs == 2);
        server->SendFree();
        CHECK(slow.refs == 2);
        slow.go = true;
        sender.join();
        CHECK(!slow.gaveUp);   // else the frame waited for the answer
        server->SendFree();
        CHECK(slow.refs == 1);
        message->Release();
    }

    // port: a tool that the simulation thread removes while the main thread asks it, without the city: the city's owner lets it go
    {
        static Slow tool;
        static Bar window;
        window.need = platform::TurnNeeds::Need::Free;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &tool || target == &window; });
        CHECK(server->AddNotification(&tool, 33) && server->AddNotification(&window, 33));
        auto* message = Msg(33);
        tool.go = true;
        for (const bool viewGoes : {false, true}) {
            std::thread([&] { server->MessageSend(message); server->ReleaseFree(); }).join();
            tool.asked = tool.go = false;
            std::thread owner([&] {
                while (!tool.asked) std::this_thread::yield();
                server->RemoveNotification(&tool, 33);
                server->ReleaseFree();   // still asked
                tool.go = true;
            });
            server->SendFree();
            owner.join();
            CHECK(!tool.gaveUp && tool.refs == 2);
            server->SendFree();
            CHECK(tool.refs == 2);
            if (viewGoes) server->DropHeld();
            else std::thread([&] { server->ReleaseFree(); }).join();
            CHECK(tool.refs == 1);
            if (!viewGoes) CHECK(server->AddNotification(&tool, 33));
        }
        CHECK(server->RemoveNotification(&window, 33));
        server->HoldForWindows(nullptr);
        message->Release();
    }

    // port: the free replay, without the city, takes no reference on a listener of the city's, nor on a window that takes this one as the city does
    {
        struct Counted final : cIGZMessageTarget2, platform::TurnNeeds {
            Need need = Need::Free;
            int added = 0, heard = 0;
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { ++added; return 2; }
            std::uint32_t Release() override { return 1; }
            bool DoMessage(cIGZMessage2*) override { ++heard; return true; }
            Need Needs(cIGZMessage2*) const override { return need; }
        };
        static Counted city, asCity, window;
        asCity.need = platform::TurnNeeds::Need::City;
        CHECK(server->AddNotification(&city, 32) && server->AddNotification(&asCity, 32) && server->AddNotification(&window, 32));
        auto* message = Msg(32);
        const int added = city.added;
        server->MessageSend(message);
        CHECK(city.added == added + 1);   // the mod off: each listener is noted once, as the original does
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &asCity || target == &window; });
        window.heard = 0;
        std::thread([&] { server->MessageSend(message); }).join();
        server->ReleaseFree();
        const int cityAdded = city.added, asCityAdded = asCity.added;
        server->SendFree();
        CHECK(window.heard == 1 && city.added == cityAdded && asCity.added == asCityAdded);
        CHECK(server->RemoveNotification(&city, 32) && server->RemoveNotification(&asCity, 32) && server->RemoveNotification(&window, 32));
        server->HoldForWindows(nullptr);
        message->Release();
    }

    // port: a window that does not say what it needs fails the thread check when another thread has something for it
    {
        static Mute mute;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &mute; });
        CHECK(server->AddNotification(&mute, 30));
        auto* message = Msg(30);
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            std::thread([&] { server->MessageSend(message); }).join();
            _exit(0);
        }
        int status = 0;
        CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
        CHECK(server->RemoveNotification(&mute, 30));
        server->HoldForWindows(nullptr);
        message->Release();
    }

    // port: a window that hears one message on the sending thread (Need::City) and another on the main one, without the city: both count it
    {
        struct Window final : cGZWin, cIGZMessageTarget2, platform::TurnNeeds {
            using cGZWin::cGZWin;
            std::atomic<int> heard{0}, freed{0};
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return cGZWin::AddRef(); }
            std::uint32_t Release() override { return cGZWin::Release(); }
            using cGZWin::DoMessage;
            bool DoMessage(cIGZMessage2* m) override { ++(m->GetType() == 33 ? heard : freed); return true; }
            Need Needs(cIGZMessage2* m) const override { return m->GetType() == 33 ? Need::City : Need::Free; }
        };
        FakeMgr manager;
        auto* window = new Window(&manager);
        window->AddRef();
        server->HoldForWindows([](cIGZMessageTarget2* target) { return dynamic_cast<Window*>(target) != nullptr; });
        CHECK(server->AddNotification(window, 33) && server->AddNotification(window, 34));
        auto *city = Msg(33), *free = Msg(34);
        constexpr int kSends = 20000;
        std::atomic<bool> done{false};
        std::thread sender([&] {
            for (int i = 0; i < kSends; ++i) {
                server->MessageSend(free);
                server->ReleaseFree();
                server->MessageSend(city);
            }
            done = true;
        });
        while (!done) server->SendFree();
        sender.join();
        server->SendFree();
        CHECK(window->heard == kSends && window->freed == kSends);
        CHECK(window->AddRef() == 4 && window->Release() == 3);   // ours and the two lists'
        CHECK(server->RemoveNotification(window, 33) && server->RemoveNotification(window, 34));
        server->SendFree();
        CHECK(window->Release() == 0);
        server->HoldForWindows(nullptr);
        city->Release();
        free->Release();
    }

    // removing the last listener of a type forgets the type; message creation
    CHECK(server->RemoveNotification(&b, 10) && server->RemoveNotification(&everything, 0));
    void* created = nullptr;
    CHECK(server->CreateMessage(0x46df45e7, 1, &created) && created);
    static_cast<cIGZUnknown*>(created)->Release();
    CHECK(!server->CreateMessage(0x1234, 1, &created));
    void* raw = nullptr;
    CHECK(server->QueryInterface(0x652294c7, &raw) && server->QueryInterface(0x287fb697, &raw) && !server->QueryInterface(5, &raw));
    ten->Release();
    eleven->Release();
    for (int i = 0; i < 3; ++i) server->Release();   // the two QueryInterface calls above took a reference each
    {   // a listener whose last reference goes in the server's destructor removes its notifications from an empty table
        auto* dying = new cGZMessageServer2();
        dying->AddRef();
        auto* tool = new SelfRemovingTarget();
        tool->server = dying;
        CHECK(dying->AddNotification(tool, 20) && dying->AddNotification(tool, 21) && tool->refs == 3);
        tool->Release();   // only the server's references are left
        struct Watch final : cIGZMessageTarget2 {   // outlives the server; counts nothing, keeps a second list alive
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return 2; }
            std::uint32_t Release() override { return 1; }
            bool DoMessage(cIGZMessage2*) override { return true; }
        } watch;
        CHECK(dying->AddNotification(&watch, 20));
        dying->Release();   // under ASan the old destructor read the table it was freeing
    }
    SetMessageServerFramework(nullptr);
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures != 0;
}
