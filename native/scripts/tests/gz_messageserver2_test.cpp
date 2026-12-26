#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <functional>
#include <mutex>
#include <thread>
#include <cstdio>
#include <vector>

#include "city_owner.h"
#include "fake_winmgr.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "platform/MainThread.h"
#include "rz/cRZMessage2Standard.h"

struct platform::CountedLocksTest {
    static auto All(cGZMessageServer2& server) { return std::scoped_lock(server.notificationLock_, server.queueLock_, server.generalLock_); }
};
struct Frames {   // for its scope the main thread has not the city, as in an ordinary frame
    Frames() { platform::CityLockData().worker = true; }
    ~Frames() { platform::CityLockData().worker = false; }
};

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Target final : cIGZMessageTarget2, platform::ListenerNeeds {   // as a window: it gets a copy
    Need Needs(cIGZMessage2*) const override { return Need::Free; }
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

// A window that says how it hears the simulation thread.
struct Bar final : cIGZMessageTarget2, platform::ListenerNeeds {
    Need need = Need::Free;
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
struct Slow final : cIGZMessageTarget2, platform::ListenerNeeds {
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

    // port: what another thread sends reaches the windows as a copy when the main thread asks, once, and takes no reference to them; the others at once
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
        server->SendFree(true);
        CHECK(window.got.size() == 2 && late.got.size() == 2 && window.refs == refs);
        server->MessageSend(ten);   // the main thread's own: everybody at once
        CHECK(window.got.size() == 3);
        std::thread([&] { server->MessageSend(ten); }).join();
        server->DropFree();
        server->SendFree(true);
        CHECK(window.got.size() == 3);
        // posted to one target: a window's copy without the object that the message is about, the city's listener with it
        struct Subject final : cIGZUnknown {
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return ++refs; }
            std::uint32_t Release() override { return --refs; }
            std::uint32_t refs = 0;
        } subject;
        std::thread([&] {
            auto* message = new cRZMessage2Standard;
            message->SetType(10);
            message->SetIGZUnknown(&subject);
            const cRZAutoRefCount<cIGZMessage2> held(message);
            server->GeneralMessagePostToTarget(message, &window);
            server->GeneralMessagePostToTarget(message, &late);
            server->OnTick(0);
        }).join();
        CHECK(window.got.size() == 3 && late.got.size() == 5 && subject.refs == 0);
        server->SendFree(true);
        CHECK(window.got.size() == 4 && late.got.size() == 5);
        // the last message of a tick, whose handler posts to one target: that goes in the same tick, also where the queue is not always cleared (the game)
        server->SetAlwaysClearQueueOnTick(false);
        late.got.clear();
        late.onMessage = [&] { server->GeneralMessagePostToTarget(eleven, &late); late.onMessage = nullptr; };
        std::thread([&] { Post(server, Msg(10), false); server->OnTick(0); }).join();
        CHECK((late.got == std::vector<std::uint32_t>{10, 11}));
        server->SetAlwaysClearQueueOnTick(true);
        server->DropFree();
        // what a window ignores is not kept; the city's listener hears all of it inside the send
        {
            static Bar bar;
            server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window || target == &bar; });
            CHECK(server->AddNotification(&bar, 12) && server->AddNotification(&bar, 13) && server->AddNotification(&late, 12) && server->AddNotification(&window, 13));
            auto *twelve = Msg(12), *thirteen = Msg(13);
            const auto send = [&](cIGZMessage2* message) { std::thread([&] { server->MessageSend(message); }).join(); };
            const auto post = [&] { std::thread([&] { server->GeneralMessagePostToTarget(twelve, &bar); server->OnTick(0); }).join(); };
            late.got.clear();
            window.got.clear();
            bar.need = platform::ListenerNeeds::Need::No;
            send(twelve);
            post();
            bar.need = platform::ListenerNeeds::Need::Free;
            server->SendFree(true);
            CHECK(late.got.size() == 1 && bar.got.empty());
            // the copies: once they are released, in the order they were sent, each once
            send(twelve);
            server->SendFree();
            CHECK(bar.got.empty());   // its figures are not published yet
            server->ReleaseFree();
            twelve->SetType(99);   // the sender uses its message again
            send(thirteen);
            server->SendFree();
            CHECK((bar.got == std::vector<std::uint32_t>{12}) && window.got.empty());
            twelve->SetType(12);
            server->SendFree(true);   // with the city all of it
            CHECK((bar.got == std::vector<std::uint32_t>{12, 13}) && window.got.size() == 1);
            send(twelve);
            server->DropFree();
            server->ReleaseFree();
            server->SendFree();
            CHECK(bar.got.size() == 2);
            // posted to one window alone: with the others' copies, in order and once released, to that window and to no other listener of its type
            bar.got.clear();
            window.got.clear();
            static Bar other;
            server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &window || target == &bar || target == &other; });
            CHECK(server->AddNotification(&other, 12));
            send(thirteen);
            post();
            server->SendFree();
            CHECK(bar.got.empty());
            server->ReleaseFree();
            twelve->SetType(99);   // it has a copy
            server->SendFree();
            twelve->SetType(12);
            post();   // not released
            server->SendFree();
            CHECK((bar.got == std::vector<std::uint32_t>{13, 12}) && other.got.empty() && (window.got == std::vector<std::uint32_t>{13}));
            server->SendFree(true);
            CHECK(server->RemoveNotification(&other, 12));
            CHECK((bar.got == std::vector<std::uint32_t>{13, 12, 12}) && other.got.empty() && window.got.size() == 1);
            // one that goes away first: with its cancelled posts nothing of it is left, the others' stay released; one that cancels nothing is kept until it has heard
            struct Gone final : cIGZMessageTarget2, platform::ListenerNeeds {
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
            CHECK(gone->refs == 2);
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
            server->DropFree();
            CHECK(dropped.heard == 0 && dropped.ended == 1);
            // what a main side listener only notes for the city: at once on the sending thread, and not again with the others' copies
            window.got.clear();
            bar.got.clear();
            bar.need = platform::ListenerNeeds::Need::City;
            send(twelve);
            post();
            CHECK(bar.got.size() == 2);
            send(thirteen);
            CHECK(bar.got.size() == 3 && window.got.empty());
            server->SendFree(true);
            CHECK(bar.got.size() == 3 && window.got.size() == 1);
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

    // port: neither side waits for the other: another thread has every lock of the server's all the while, and each side goes on while the other
    // stands in the middle of a send. Nothing is lost, and all comes in the order it was sent.
    {
        static Slow slow;
        static Bar window, late, posted;
        static Target city;
        for (Bar* bar : {&window, &late, &posted}) bar->need = platform::ListenerNeeds::Need::Free;
        city.got.clear();
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target != &city; });
        CHECK(server->AddNotification(&slow, 40) && server->AddNotification(&city, 41) && server->AddNotification(&window, 41) && server->AddNotification(&window, 42));
        const int refs = slow.refs;
        std::atomic<bool> held{false}, over{false};
        std::thread holder([&] {
            const auto locks = platform::CountedLocksTest::All(*server);
            held = true;
            for (int i = 0; !over && i < 10000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(over);   // else somebody waited for them
        });
        while (!held) std::this_thread::yield();
        const auto send = [&](std::uint32_t type) {
            auto* message = Msg(type);
            server->MessageSend(message);
            message->Release();
        };
        const auto post = [&](std::uint32_t type, cIGZMessageTarget2* target) {
            auto* message = Msg(type);
            target ? server->GeneralMessagePostToTarget(message, target) : server->MessagePost(message, false);
            message->Release();
        };
        {
            const Frames frames;
            // the simulation stands in a send; the main thread's windows come and go, hear what there is, post and cancel
            std::thread simulation([&] {
                const AsTheOwner step;
                send(41);
                server->ReleaseFree();
                send(40);   // stands here
                for (const std::uint32_t type : {42u, 41u}) send(type);
                server->OnTick(0);
                server->ReleaseFree();
            });
            while (!slow.asked) std::this_thread::yield();
            server->SendFree();
            CHECK(window.got == std::vector<std::uint32_t>{41});
            send(42);   // the main thread's own: at once
            CHECK((window.got == std::vector<std::uint32_t>{41, 42}));
            CHECK(server->AddNotification(&late, 42) && server->RemoveNotification(&window, 42) && server->RemoveNotification(&slow, 40));
            CHECK(slow.refs == refs);   // it is being asked
            post(43, &late);
            post(44, &posted);
            server->CancelGeneralMessagePostsToTarget(&posted);
            post(41, nullptr);
            server->SendFree();
            slow.go = true;
            simulation.join();
            CHECK(!slow.gaveUp);
            server->SendFree();
            CHECK(slow.refs == refs - 1 && posted.got.empty() && (city.got == std::vector<std::uint32_t>{41, 41, 41}));
            CHECK((window.got == std::vector<std::uint32_t>{41, 42, 41, 41}) && (late.got == std::vector<std::uint32_t>{42, 43}));

            // the main thread stands in a picture's; the simulation sends, posts, releases, and takes a window away
            window.got.clear();
            late.got.clear();
            CHECK(server->AddNotification(&slow, 42));
            std::thread([&] { const AsTheOwner step; send(42); server->ReleaseFree(); }).join();
            slow.asked = slow.go = false;
            std::atomic<bool> done{false};
            std::thread goesOn([&] {
                const AsTheOwner step;
                while (!slow.asked) std::this_thread::yield();
                CHECK(server->RemoveNotification(&slow, 42) && slow.refs == refs);
                for (const std::uint32_t type : {41u, 42u, 41u}) send(type);
                post(45, &window);
                server->OnTick(0);
                server->ReleaseFree();
                done = true;
                slow.go = true;
            });
            server->SendFree();   // stands until the other is through
            CHECK(done && !slow.gaveUp && (late.got == std::vector<std::uint32_t>{42}) && window.got.empty());
            goesOn.join();
            server->SendFree();
            CHECK((window.got == std::vector<std::uint32_t>{41, 41, 45}) && (late.got == std::vector<std::uint32_t>{42, 42}));
            std::thread([&] { const AsTheOwner step; server->ReleaseFree(); }).join();
            CHECK(slow.refs == refs - 1);
        }
        over = true;
        holder.join();
        CHECK(server->RemoveNotification(&city, 41) && server->RemoveNotification(&window, 41) && server->RemoveNotification(&late, 42));
        server->HoldForWindows(nullptr);
    }

    // port: a tool that the simulation thread removes while the main thread asks it, without the city: the city's owner lets it go
    {
        static Slow tool;
        static Bar window;
        window.need = platform::ListenerNeeds::Need::Free;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target == &tool || target == &window; });
        CHECK(server->AddNotification(&tool, 33) && server->AddNotification(&window, 33));
        auto* message = Msg(33);
        tool.go = true;
        for (const bool viewGoes : {false, true}) {
            std::thread([&] { server->MessageSend(message); server->ReleaseFree(); }).join();
            tool.asked = tool.go = false;
            std::thread owner([&] {
                for (int i = 0; !tool.asked && i < 3000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(tool.asked);
                server->RemoveNotification(&tool, 33);
                server->ReleaseFree();   // still asked
                tool.go = true;
            });
            server->SendFree();
            owner.join();
            CHECK(!tool.gaveUp && tool.refs == 2);
            server->SendFree();
            CHECK(tool.refs == 2);
            if (viewGoes) server->DropFree();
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
        struct Counted final : cIGZMessageTarget2, platform::ListenerNeeds {
            Need need = Need::Free;
            int added = 0, heard = 0;
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { ++added; return 2; }
            std::uint32_t Release() override { return 1; }
            bool DoMessage(cIGZMessage2*) override { ++heard; return true; }
            Need Needs(cIGZMessage2*) const override { return need; }
        };
        static Counted city, asCity, window;
        asCity.need = platform::ListenerNeeds::Need::City;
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

    // port: ... and so does what the main thread sends without the city, where the city has a listener for it
    {
        static Bar city;
        server->HoldForWindows([](cIGZMessageTarget2* target) { return target != &city; });
        CHECK(server->AddNotification(&city, 36));
        auto* message = Msg(36);
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            const Frames frame;
            server->MessageSend(message);
            const AsTheOwner step;
            server->ReleaseFree();
            _exit(0);
        }
        int status = 0;
        CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
        CHECK(server->RemoveNotification(&city, 36));
        server->HoldForWindows(nullptr);
        message->Release();
    }

    // port: a window that hears one message on the sending thread (Need::City) and another on the main one, without the city: both count it
    {
        struct Window final : cGZWin, cIGZMessageTarget2, platform::ListenerNeeds {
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
