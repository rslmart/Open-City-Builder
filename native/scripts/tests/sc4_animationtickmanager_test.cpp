// cSC4AnimationTickManager: priority buckets, the 8-tick schedule, queued additions / removals during a tick, pause and step (the
// stepped time is deterministic: stepDelta + the bucket's last time), the delta clamp and the message contents.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <SDL.h>
#include "app/NativeAnimationTicks.h"
#include "app/NativeBoot.h"
#include "app/NativeZoneTool.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "platform/SimClock.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AnimationTickManager.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Target : cIGZMessageTarget2 {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool DoMessage(cIGZMessage2* message) override {
        auto* m = static_cast<cIGZMessage2Standard*>(message);
        ++calls;
        type = message->GetType();
        delta = static_cast<std::uint32_t>(m->GetData2());
        const std::uint32_t bits = static_cast<std::uint32_t>(m->GetData3());
        std::memcpy(&milliseconds, &bits, sizeof bits);
        if (onTick) onTick();
        return true;
    }
    std::uint32_t refs = 1;
    int calls = 0;
    std::uint32_t type = 0, delta = 0;
    float milliseconds = 0;
    std::function<void()> onTick;
};
struct Window final : Target, platform::TicksWithoutCity {};
}  // namespace
cGZFramework* native::BootFramework() { return nullptr; }

int main() {
    auto* atm = new cSC4AnimationTickManager;
    atm->AddRef();
    CHECK(atm->Init());

    Target high, mid, low, lowest;
    CHECK(atm->AddTickableObject(&high, 0xc0));     // bucket 0
    CHECK(atm->AddTickableObject(&mid, 0x80));      // bucket 1
    CHECK(atm->AddTickableObject(&low, 0x40));      // bucket 2
    CHECK(atm->AddTickableObject(&lowest, 0x3f));   // bucket 3
    CHECK(atm->AddTickableObject(&high, 0xc0));     // already there: no second reference
    CHECK(high.refs == 2 && lowest.refs == 2);
    CHECK(atm->BucketSize(0) == 1 && atm->BucketSize(1) == 1 && atm->BucketSize(2) == 1 && atm->BucketSize(3) == 1);
    CHECK(atm->FindTickableObject(&mid, 0xffffffffu) && atm->FindTickableObject(&mid, 0x90) && !atm->FindTickableObject(&mid, 0xc0));

    // Stepping: paused, every DoAnimationTick with a pending step advances each due bucket by the step delta (100000 us).
    atm->PauseAnimationSystem(true);
    CHECK(atm->IsAnimationSystemPaused());
    CHECK(atm->DoAnimationTick() == 0);   // paused, nothing pending: no bucket runs
    CHECK(high.calls == 0);
    // ticks 2..9 (slot = count & 7): schedule {3,5,3,9,3,5,3,1}
    int highCalls = 0, midCalls = 0, lowCalls = 0, lowestCalls = 0;
    for (int i = 0; i < 8; ++i) {
        atm->StepAnimationSystem();
        atm->DoAnimationTick();
    }
    highCalls = high.calls; midCalls = mid.calls; lowCalls = low.calls; lowestCalls = lowest.calls;
    CHECK(highCalls == 8);    // bit 0 is in every mask
    CHECK(midCalls == 4);     // masks 3 at slots 0, 2, 4, 6
    CHECK(lowCalls == 2);     // masks 5 at slots 1, 5
    CHECK(lowestCalls == 1);  // mask 9 at slot 3
    CHECK(high.type == kAnimationTickMessage);
    CHECK(high.delta == 100000 && high.milliseconds == 100000.0f * 0.001f);   // stepDelta, clamped to [2000, 500000]; ms = delta * 0.001f (0x100a16da0)

    // The clamp: a larger step is cut to the maximum.
    atm->SetStepTickTimeDelta(900000);
    atm->StepAnimationSystem();
    atm->DoAnimationTick();
    CHECK(high.delta == 500000);
    atm->SetMinAndMaxTickTimeDeltas(0, 0);   // minimum 0 becomes 1, maximum below it becomes 1
    atm->StepAnimationSystem();
    atm->DoAnimationTick();
    CHECK(high.delta == 1);
    atm->SetMinAndMaxTickTimeDeltas(2000, 500000);
    atm->SetStepTickTimeDelta(100000);

    // A removal during the tick is queued: the object is skipped for the rest of that tick and removed after it.
    static cSC4AnimationTickManager* s_atm = atm;
    static Target* s_mid = &mid;
    high.onTick = [] { s_atm->RemoveTickableObject(s_mid, 0xffffffffu); };
    const int midBefore = mid.calls;
    // find a tick where bucket 1 runs (slots 0, 2, 4, 6): step until mid has been removed
    for (int i = 0; i < 2; ++i) {
        atm->StepAnimationSystem();
        atm->DoAnimationTick();
    }
    CHECK(mid.calls == midBefore);   // skipped while queued, then gone
    CHECK(!atm->FindTickableObject(&mid, 0xffffffffu));
    CHECK(mid.refs == 1);            // the queue's and the bucket's references are both released
    high.onTick = nullptr;

    // An addition during the tick lands after it.
    Target late;
    static Target* s_late = &late;
    high.onTick = [] { s_atm->AddTickableObject(s_late, 0xff); };
    atm->StepAnimationSystem();
    atm->DoAnimationTick();
    CHECK(late.calls == 0 && atm->FindTickableObject(&late, 0xff));
    high.onTick = nullptr;
    atm->StepAnimationSystem();
    atm->DoAnimationTick();
    CHECK(late.calls == 1);

    // SetNewPriority moves an object between buckets.
    atm->SetNewPriority(&late, 0x10);
    CHECK(atm->FindTickableObject(&late, 0x10) && !atm->FindTickableObject(&late, 0xff) && late.refs == 2);

    // Shutdown releases every object.
    CHECK(atm->Shutdown());
    CHECK(high.refs == 1 && low.refs == 1 && lowest.refs == 1 && late.refs == 1);
    CHECK(atm->BucketSize(0) == 0);
    atm->Release();

    // The game's manager between two screens: the next screen's first tick is a normal one. Before, the old screen's last times stayed
    // while the clock started again, and the first step was the 500 ms maximum.
    Target prop;
    g_ticks = 1000;
    CHECK(native::StartAnimationTicks());
    native::AnimationTickManager()->AddTickableObject(&prop, 0xc0);
    g_ticks += 60000;   // a minute in the region
    native::TickAnimation();
    native::StopAnimationTicks();
    CHECK(prop.calls == 1 && prop.refs == 1);
    CHECK(native::StartAnimationTicks());
    native::AnimationTickManager()->AddTickableObject(&prop, 0xc0);
    g_ticks += 16;
    native::TickAnimation();
    CHECK(prop.calls == 2 && prop.delta == 16000);
    CHECK(native::AnimationTickManager()->TickCount() == 1);
    // A tick without some of the objects: the others get the time since the last tick.
    static Target window;
    const auto isWindow = [](cIGZMessageTarget2* target) { return target == &window; };
    native::AnimationTickManager()->AddTickableObject(&window, 0xc0);
    g_ticks += 16;
    native::TickAnimation();
    CHECK(window.calls == 1 && prop.calls == 3);
    g_ticks += 10;
    native::TickAnimation(isWindow);
    CHECK(window.calls == 1 && prop.calls == 4 && prop.delta == 10000);
    native::StopAnimationTicks();

    // What is called after the ticks leaves the others' order as it is without it, and is not called while the ticks are paused. (One more
    // object in the lists changes that order, and so which of them draws which random number: the last run shows it.)
    {
        platform::FixedStepState().on = true;   // the order does not hang on the addresses
        static std::vector<int> order;
        const auto run = [](void (*after)(), bool inList) {
            order.clear();
            CHECK(native::StartAnimationTicks());
            if (after) native::CallAfterTicks(after);
            Target first, others[200];   // 40 at a time: they come and go, as building sites do
            if (inList) native::AnimationTickManager()->AddTickableObject(&first, 0xc0);
            for (int i = 0; i < 200; ++i) {
                others[i].onTick = [i] { order.push_back(i); };
                native::AnimationTickManager()->AddTickableObject(&others[i], 0xc0);
                if (i >= 40) native::AnimationTickManager()->RemoveTickableObject(&others[i - 40], 0xffffffffu);
            }
            native::TickAnimation();
            native::AnimationTickManager()->PauseAnimationSystem(true);
            native::TickAnimation();
            native::StopAnimationTicks();   // it is called no more
            return order;
        };
        const std::vector<int> alone = run(nullptr, false);
        std::vector<int> with = run([] { order.push_back(-1); }, false);
        CHECK(alone.size() == 40 && with.size() == 41 && with.back() == -1);
        with.pop_back();
        const std::vector<int> longer = run(nullptr, true);
        CHECK(with == alone && longer.size() == 40 && longer != alone);
        platform::FixedStepState().on = false;
    }

    // A window that is marked is ticked by itself in every frame, with the time since its last one; nothing else is.
    {
        CHECK(native::StartAnimationTicks());
        Window marked;
        Target other;
        cSC4AnimationTickManager& ticks = *native::AnimationTickManager();
        ticks.AddTickableObject(&marked, 0xc0);
        ticks.AddTickableObject(&other, 0xc0);
        ticks.TickFree(100);
        CHECK(marked.calls == 1);
        ticks.TickFree(116);
        CHECK(marked.calls == 2 && marked.milliseconds == 16.0f && marked.type == kAnimationTickMessage);
        ticks.PauseAnimationSystem(true);
        ticks.TickFree(132);
        CHECK(marked.calls == 2);
        ticks.PauseAnimationSystem(false);
        ticks.RemoveTickableObject(&marked, 0xffffffffu);
        ticks.TickFree(200);
        CHECK(marked.calls == 2 && marked.refs == 1 && other.calls == 0);
        native::StopAnimationTicks();
        CHECK(other.refs == 1);
    }

    // Port, the simulation thread: a window's changes come from both threads, without the city. Each list changes on its owner's thread: free_ at
    // the main thread's next frame, the buckets with the city; the buckets' reference is let go on the main thread, behind the change.
    {
        platform::MarkMainThread();
        CHECK(native::StartAnimationTicks());
        cSC4AnimationTickManager& ticks = *native::AnimationTickManager();
        platform::CityLockState& lock = platform::CityLockData();
        lock.mode = platform::SimThreadMode::Normal;
        lock.worker = true;
        const auto free = [](cIGZMessageTarget2* target) { return dynamic_cast<platform::TicksWithoutCity*>(target) != nullptr; };
        const auto onCityThread = [&](auto&& work) {
            std::thread([&] {
                platform::citylock::Take(lock);
                work();
                platform::citylock::Give(lock);
            }).join();
        };
        const auto step = [&] { onCityThread([&] { ticks.TickExcept(free); }); };
        const auto inBucket = [&](Window& window, std::uint32_t priority) {
            bool found = false;
            onCityThread([&] { found = ticks.FindTickableObject(&window, priority); });
            return found;
        };
        double now = 1000;
        const auto frames = [&](Window& window, int count) {   // how often the window is ticked in so many frames
            const int before = window.calls;
            for (int i = 0; i < count; ++i) ticks.TickFree(now += 16);
            return window.calls - before;
        };
        Window window;
        ticks.AddTickableObject(&window, 0xc0);   // the main thread without the city: ticked from this frame on
        CHECK(window.refs == 2 && frames(window, 8) == 8 && !inBucket(window, 0xffffffffu));
        step();
        CHECK(inBucket(window, 0xc0) && window.refs == 2);
        onCityThread([&] { ticks.SetNewPriority(&window, 0x3f); });   // the simulation thread: the buckets at once, free_ in the next frame
        CHECK(inBucket(window, 0x3f) && !inBucket(window, 0xc0) && window.refs == 2 && frames(window, 8) == 1);
        ticks.RemoveTickableObject(&window, 0xffffffffu);
        CHECK(frames(window, 8) == 0 && window.refs == 2 && inBucket(window, 0x3f));   // the city still has it, so it lives
        onCityThread([&] { ticks.SetNewPriority(&window, 0xc0); });                      // too late: it is not put back
        CHECK(!inBucket(window, 0xffffffffu) && window.refs == 2);                      // let go by the main thread alone
        CHECK(frames(window, 8) == 0 && window.refs == 1);
        ticks.AddTickableObject(&window, 0xc0);   // and again: twice counts once, a removal before the city heard of it leaves nothing
        ticks.AddTickableObject(&window, 0xc0);
        ticks.RemoveTickableObject(&window, 0xffffffffu);
        step();
        CHECK(!inBucket(window, 0xffffffffu) && frames(window, 8) == 0 && window.refs == 1);

        // both at the same time (the thread check's part)
        std::atomic<bool> done{false};
        std::thread simulation([&] {
            for (std::uint32_t i = 0; !done; ++i) {
                platform::citylock::Take(lock);
                ticks.SetNewPriority(&window, i & 1 ? 0xc0 : 0x40);
                ticks.TickExcept(free);
                platform::citylock::Give(lock);
            }
        });
        for (int i = 0; i < 2000; ++i) {
            if (i % 3 == 0) ticks.AddTickableObject(&window, 0xc0);
            if (i % 3 == 2) ticks.RemoveTickableObject(&window, 0xffffffffu);
            ticks.TickFree(now += 16);
        }
        done = true;
        simulation.join();
        ticks.RemoveTickableObject(&window, 0xffffffffu);
        step();
        ticks.TickFree(now += 16);
        CHECK(window.refs == 1);

        // the city goes with changes that nobody has made yet
        Window late;
        ticks.AddTickableObject(&window, 0xc0);
        step();
        ticks.RemoveTickableObject(&window, 0xffffffffu);
        ticks.AddTickableObject(&late, 0xc0);
        CHECK(window.refs == 2 && late.refs == 2);
        platform::citylock::Take(lock);
        native::StopAnimationTicks();
        platform::citylock::Give(lock);
        CHECK(window.refs == 1 && late.refs == 1);
        lock.worker = false;
        lock.mode = platform::SimThreadMode::Off;
    }

    // The budget window's tick, with the simulation thread: started, pumped and stopped while that thread has the city (the thread check's part)
    {
        platform::CityLockState& lock = platform::CityLockData();
        platform::MarkMainThread();
        lock.mode = platform::SimThreadMode::Normal;
        lock.worker = true;
        Target panel;
        {
            std::atomic<int> state{0};
            std::thread simulation([&] {
                platform::citylock::Take(lock);
                state = 1;
                while (state != 2) std::this_thread::yield();
                platform::citylock::Give(lock);
            });
            while (state != 1) std::this_thread::yield();
            native::StartToolTick(&panel, 0xff);
            native::PumpToolTicks(16);
            native::StopToolTick(&panel);
            native::PumpToolTicks(16);
            state = 2;
            simulation.join();
        }
        CHECK(panel.calls == 1);
        lock.worker = false;
        lock.mode = platform::SimThreadMode::Off;
    }

    // The city's frame ticks the animations after the messages, right before the draw, as the original's GZPaint (Windows 0x007f6367):
    // the other way round a My Sim's balloon never learns where the Sim is on screen. The frame loop links into no test: its text.
    std::ifstream file("src/app/linux/game_main_linux.cpp");
    std::stringstream text;
    text << file.rdbuf();
    const std::string loop = text.str();
    const std::size_t turn = loop.find("bool FrameWithCity("), end = loop.find("\n}\n", turn);
    const std::size_t messages = loop.find("gMessages2->OnTick(16)", turn), tick = loop.find("native::TickAnimation()", turn);
    CHECK(turn != std::string::npos && messages < tick && tick < end);
    const std::size_t pump = loop.find("native::PumpToolTicks(16)", turn), without = loop.find("    if (!has) {", end);   // and the budget window's, with the city or without
    CHECK(pump < end && without != std::string::npos && loop.find("native::PumpToolTicks(16)", without) < loop.find("\n    }\n", without));
    // A city that the messages loaded is given away before the main thread ticks its animation, and one loaded elsewhere at the next frame's start.
    const std::size_t gives = loop.find("GiveLoadedCity()", messages), frame = loop.find("\nvoid Frame(bool ordinary) {");
    CHECK(gives < tick && loop.find("GiveLoadedCity();", frame) < loop.find("FrameFree()", frame));

    // The map view's host changes the priority on the thread that asks (the section with the simulation thread above). Its text too.
    std::ifstream host("src/app/NativeWinMapView.cpp");
    std::stringstream hostText;
    hostText << host.rdbuf();
    CHECK(hostText.str().find("atm->SetNewPriority(target, flags)") != std::string::npos && hostText.str().find("AskPlayer") == std::string::npos);

    if (failures == 0) std::printf("sc4_animationtickmanager: all ok\n");
    return failures ? 1 : 0;
}
