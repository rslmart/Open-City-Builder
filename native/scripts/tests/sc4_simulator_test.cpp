// cSC4Simulator: speed/pause bookkeeping, calendar stepping, agent rounds, enabling and persistence.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "rz/PortMemoryStreams.h"
#include "rz/cRZString.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"
#include "app/HiddenPause.h"
#include "sc4/Simulator.h"
#include "platform/CityLock.h"
#include "platform/SimClock.h"
#include "app/NativeCheetahSpeed.h"
#include "city_owner.h"

namespace SL { cIGZMessageServer2* spMS2 = nullptr; }
using namespace sc4;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
std::uint32_t g_now = 1000;

struct Host final : ISimulatorHost {
    int services = 0, cheats = 0, commands = 0;
    cIGZMessageServer2* Messages() override { return nullptr; }
    void RegisterService(cIGZSystemService*) override { ++services; }
    void UnregisterService(cIGZSystemService*) override { --services; }
    void RegisterCheat(std::uint32_t, const char*) override { ++cheats; }
    void UnregisterCheat(std::uint32_t) override { --cheats; }
    void AddCheatNotification(cIGZMessageTarget2*, std::uint32_t) override {}
    void RemoveCheatNotification(cIGZMessageTarget2*, std::uint32_t) override {}
    void RegisterCommand(std::uint32_t, const char*) override { ++commands; }
    void UnregisterCommand(std::uint32_t) override { --commands; }
    bool DebugFunctionalityEnabled() override { return false; }
    bool IsDrivingMode() override { return false; }
    cISCPropertyHolder* tuning = nullptr;
    cISCPropertyHolder* TuningExemplar() override { return tuning; }
    bool smooth = false;
    bool SmootherFrames() override { return smooth; }
};

struct Agent final : cIGZMessageTarget2 {
    std::vector<std::uint32_t> got;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* m) override { got.push_back(m->GetType()); return true; }
};
struct IdleHooks final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
} g_idle;
}  // namespace

int main() {
    platform::MarkMainThread();
    Host host;
    SetSimulatorHost(&host);
    cSC4Simulator sim;
    sim.SetClockForTest([] { return g_now; });
    CHECK(sim.Init());
    CHECK(host.services == 1 && host.cheats == 1 && host.commands == 1);
    CHECK(sim.GetSimSpeed() == 0);                    // speed 3 means "pick the slowest"
    CHECK(sim.IsHiddenPaused());
    {   // the city-started message (0x26d31ec1) releases Init's hidden pause (vslot 0x68), not the player's pause
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        sim.DoMessage(&started);
    }
    CHECK(!sim.IsHiddenPaused());
    CHECK(!sim.IsPaused());
    sim.HiddenPause();
    sim.HiddenResume();
    CHECK(!sim.IsHiddenPaused());

    // speed changes and pause counting
    CHECK(sim.SetSimSpeed(2));
    CHECK(sim.GetSimSpeed() == 2);
    sim.Pause(); sim.Pause();
    sim.Resume();
    CHECK(sim.IsPaused());
    sim.Resume();
    CHECK(!sim.IsPaused());
    sim.EmergencyPause();
    CHECK(!sim.SetSimSpeed(1));                       // locked while the emergency pause holds
    sim.EmergencyResume();
    CHECK(sim.SetSimSpeed(1));

    // agents: add, enumerate, enable by name, remove
    Agent agents[2];
    Agent &a = agents[1], &b = agents[0];             // the first one added lies higher in memory
    cRZString nameA("alpha"), nameB("beta");
    sim.AddAgent(&a, 4, nameA, 3);
    sim.AddAgent(&b, 4, nameB, 1);                    // only before the city is established
    CHECK(sim.AgentCount(4) == 2);
    sim.SetCityEstablished(true);
    CHECK(sim.GetAgentEnabled(nameA));
    CHECK(!sim.GetAgentEnabled(nameB));
    std::vector<std::string> names;
    sim.EnumerateAgentsByName(names);
    CHECK((names == std::vector<std::string>{"alpha", "beta"}));   // in the order they were added, not by address
    CHECK(sim.RemoveAgent(&b, 4));
    CHECK(sim.AgentCount(4) == 1);

    // one day passes: the calendar moves and the daily agent is told once
    sim.SetSimSpeed(2);                               // 100 ms per day
    g_now += 5000;
    sim.SetMaxMillisecondsPerTick(1000000);
    for (int i = 0; i < 4; ++i) { sim.SimulateTimePassage(); sim.SimulateAgents(); g_now += 200; }
    CHECK(sim.GetSimDate().DayNumber() >= cGZDate(1u, 1u, 2000u).DayNumber());

    // persistence round trip
    PortMemoryOStream out;
    CHECK(sim.Write(out));
    cSC4Simulator other;
    PortMemoryIStream in(out.bytes().data(), out.bytes().size());
    CHECK(other.Read(in));
    CHECK(other.GetSimSpeed() == sim.GetSimSpeed());
    CHECK(other.GetSimDateNumber() == sim.GetSimDateNumber());
    CHECK(other.IsCityEstablished());

    sim.Shutdown();
    CHECK(host.services == 0 && host.commands == 0);

    // Pace at cheetah with the shipped tuning (exemplar 0x89590e6d = 2000/1000/50 ms per day): the tick loop fills the frame
    // to 1000/15 ms, so a fast frame gets about 15 days a second; a frame slower than a day gets one day per frame.
    for (const std::uint32_t renderMs : {5u, 750u}) {
        cSCPropertyHolder tuning;
        cSCPropertyHelp::SetPropertyValue(&tuning, 0x89590e6d, std::vector<std::uint32_t>{2000, 1000, 50});
        host.tuning = &tuning;
        static double clock = 0;                        // every read of the clock costs 20 µs of loop work
        clock = 100000;
        cSC4Simulator paced;
        paced.SetClockForTest([] { clock += 0.02; return static_cast<std::uint32_t>(clock); });
        CHECK(paced.Init());
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        paced.DoMessage(&started);
        paced.SetCityEstablished(true);
        CHECK(paced.SetSimSpeed(2));
        const std::uint32_t firstDay = paced.GetSimDateNumber();
        int frames = 0;
        for (const double end = clock + 10000; clock < end; ++frames) {
            clock += renderMs;
            paced.OnTick(0);
        }
        const std::uint32_t days = paced.GetSimDateNumber() - firstDay;
        std::printf("cheetah, %u ms frames: %u days in 10 s, %d frames\n", renderMs, days, frames);
        if (renderMs == 5) CHECK(days >= 130 && days <= 210);
        else CHECK(days + 1 >= static_cast<std::uint32_t>(frames) && days <= static_cast<std::uint32_t>(frames));
        if (renderMs == 5) {
            // The live cheetah factor (ours): the cheetah entry divided, to the nearest millisecond; another speed puts
            // it back to 1; nothing is saved and Init starts again at x1.
            const std::uint32_t expected[5] = {50, 50, 25, 17, 12};                       // factor 0 clamps to 1
            for (int factor = 0; factor <= 4; ++factor) {
                paced.SetCheetahFactor(factor);
                CHECK(paced.GetPaceMilliseconds() == expected[factor]);
            }
            paced.SetCheetahFactor(9);
            CHECK(paced.GetCheetahFactor() == 4);
            CHECK(paced.SetSimSpeed(2) && paced.GetCheetahFactor() == 4);                 // cheetah again while on cheetah keeps it
            CHECK(paced.SetSimSpeed(1) && paced.GetPaceMilliseconds() == 1000 && paced.GetCheetahFactor() == 1);   // leaving drops it
            CHECK(paced.SetSimSpeed(2) && paced.GetPaceMilliseconds() == 50);
            // The mod's speed selector: positions 0 paused, 1 turtle, 2 llama, 3..6 cheetah x1..x4, one step at a time, clamped
            // at both ends; nothing without a simulator.
            using native::SelectorPosition, native::StepSelector;
            CHECK(SelectorPosition(true, 2, 4) == 0 && SelectorPosition(false, 0, 3) == 1 && SelectorPosition(false, 1, 1) == 2);
            CHECK(SelectorPosition(false, 2, 1) == 3 && SelectorPosition(false, 2, 4) == 6);
            CHECK(SelectorPosition(paced) == 3 && !StepSelector(nullptr, 1));
            const std::uint32_t upPace[4] = {25, 17, 12, 12};
            for (int i = 0; i < 4; ++i) {
                CHECK(StepSelector(&paced, 1) == (i < 3));                          // the fourth is the clamp at x160
                CHECK(SelectorPosition(paced) == (i < 3 ? 4 + i : 6) && paced.GetPaceMilliseconds() == upPace[i]);
            }
            const std::uint32_t downPace[5] = {17, 25, 50, 1000, 2000};
            for (int i = 0; i < 5; ++i) {
                CHECK(StepSelector(&paced, -1) && SelectorPosition(paced) == 5 - i && paced.GetPaceMilliseconds() == downPace[i]);
                CHECK(!paced.IsPaused() && paced.GetSimSpeed() == (i < 3 ? 2 : i == 3 ? 1 : 0));
            }
            CHECK(StepSelector(&paced, -1) && paced.IsPaused() && SelectorPosition(paced) == 0);   // down from turtle pauses
            CHECK(!StepSelector(&paced, -1) && paced.IsPaused());
            paced.Resume();                                                               // the pause key, at llama: back to llama
            CHECK(paced.SetSimSpeed(1));
            paced.Pause();
            paced.Resume();
            CHECK(SelectorPosition(paced) == 2);
            paced.Pause();
            CHECK(StepSelector(&paced, 1) && !paced.IsPaused() && SelectorPosition(paced) == 1);   // up from paused: turtle
            CHECK(StepSelector(&paced, 1) && StepSelector(&paced, 1) && SelectorPosition(paced) == 3);
            CHECK(paced.GetPaceMilliseconds() == 50 && StepSelector(&paced, 1) && StepSelector(&paced, 1));
            CHECK(StepSelector(&paced, 1) && paced.GetCheetahFactor() == 4 && paced.GetPaceMilliseconds() == 12);
            // the readout: the set multiplier, then the measured speed with one decimal; an ellipsis until it is measured
            CHECK(native::SelectorCaption(0, 0) == "x0 (x0.0)" && native::SelectorCaption(3, 35.24) == "x40 (x35.2)");
            CHECK(native::SelectorCaption(6, 166.66) == "x160 (x166.7)" && native::SelectorCaption(1, 1) == "x1 (x1.0)");
            CHECK(native::SelectorCaption(3, native::kSelectorNotMeasured) == "x40 (\xe2\x80\xa6)");
            CHECK(native::SelectorCaption(0, native::kSelectorNotMeasured) == "x0 (x0.0)");   // paused needs no measurement
            CHECK(native::SelectorSetCaption(6) == "x160" && native::SelectorMeasuredCaption(6, 150.04) == "(x150.0)");
            // the measured speed: a multiple of turtle over windows of at least 1.5 s between day messages
            native::SelectorRate turtle, cheetah;
            double measured = -1;
            CHECK(!turtle.OnDay(10, 5000, measured) && turtle.OnDay(11, 7000, measured) && measured == 1.0);
            CHECK(turtle.OnDay(12, 9000, measured) && measured == 1.0);
            int results = 0;
            for (std::uint32_t day = 0; day <= 60; ++day)
                if (cheetah.OnDay(100 + day, 40000 + 50 * day, measured)) { ++results; CHECK(measured == 40.0); }
            CHECK(results == 2);                                                          // at 1.5 s and 3 s
            cheetah.Reset();
            CHECK(!cheetah.OnDay(200, 50000, measured) && !cheetah.OnDay(201, 50050, measured));
            // the toolbar script: the four speed buttons give way to '<' and '>' (the game's navy arrow pictures) around the
            // readout, an inset like the date's built from crops of the panel's image over the old buttons, with the two texts
            // (meeting at a fixed column) inside; a script without one of the lines, or already patched, stays as it is
            const std::string line = "   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=%s area=(%s) fillcolor=(204,204,204) caption=\" \" image={46a006b0,13d14c50} "
                                     "toggle=off style=toggle tiptext=\"Speed|Depress this (now)\" tipres={6a231eaa,4a4963c5} align=center >\r\n";
            auto button = [&](const char* id, const char* area) {
                std::string out = line;
                out.replace(out.find("%s"), 2, id);
                return out.replace(out.find("%s"), 2, area);
            };
            const std::string date = "      <LEGACY clsid=GZWinText iid=IGZWinText id=0x00000001 area=(0,0,72,15) fillcolor=(0,128,0) caption=\"129038565\" font=PUckDate align=lefttop opaque=no forecolor=(51,68,102) >\r\n";
            const std::string head = "<LEGACY clsid=0x89e1567c iid=IGZWinGen id=0x0987b48f area=(30,-5,265,218) >\r\n<CHILDREN>\r\n", tail = "</CHILDREN>\r\n";
            const std::string cheetahLine = button("0x8998bbdf", "159,163,188,179"), llamaLine = button("0x4a4fbb60", "134,163,158,179");
            const std::string turtleLine = button("0x6a4fbb31", "114,163,133,179"), pauseLine = button("0xc998bb81", "95,163,113,179");
            const std::string other = button("0x8988bc94", "195,174,229,200");
            std::string script = head + date + cheetahLine + llamaLine + turtleLine + pauseLine + other + tail;
            CHECK(native::PatchSpeedSelectorScript(script));
            const std::string arrow = "   <LEGACY clsid=GZWinBtn iid=IGZWinBtn id=%s area=(%s) fillcolor=(204,204,204) image={46a006b0,%s} "
                                      "toggle=off style=standard tiptext=\"%s\" align=center showcaption=no winflag_alphablend=yes >\r\n";
            auto made = [&](const char* id, const char* area, const char* image, const char* tip) {
                std::string out = arrow;
                for (const char* value : {id, area, image, tip}) out.replace(out.find("%s"), 2, value);
                return out;
            };
            auto crop = [&](const char* indent, const char* id, const char* area, const char* rect, const char* buffered) {
                return std::string(indent) + "<LEGACY clsid=GZWinBMP iid=IGZWinBMP " + id + "area=(" + area
                       + ") fillcolor=(0,0,0) winflag_visible=yes winflag_enabled=yes winflag_moveable=no winflag_sizeable=no"
                         " winflag_sortable=no winflag_pbuff=" + buffered + " winflag_pbufftrans=no winflag_pbufferase=no winflag_pbuffvid=no"
                         " winflag_alphablend=no winflag_acceptfocus=yes winflag_mousetrans=no winflag_ignoremouse=no"
                         " image={46a006b0,13d14ca0} imagerect=(" + rect + ") notify=no transparentbkg=yes edgeimage=no >\r\n";
            };
            const std::string wanted = head + date
                + made("0x0cbc4f11", "83,164,93,177", "13f15259", "Slower|One speed slower; from the slowest speed, pause (Control and -)")
                + crop("   ", "id=0x0cbc4f15 ", "94,159,184,179", "94,158,184,178", "yes") + "   <CHILDREN>\r\n"
                + crop("      ", "", "0,0,70,6", "90,134,160,140", "no") + crop("      ", "", "70,0,84,6", "156,134,170,140", "no")
                + crop("      ", "", "0,6,70,20", "90,143,160,157", "no") + crop("      ", "", "70,6,90,20", "156,143,176,157", "no")
                + "      <LEGACY clsid=GZWinText iid=IGZWinText id=0x0cbc4f12 area=(6,0,36,20) fillcolor=(0,128,0) caption=\"x1\" font=PUckDate align=rightcenter opaque=no forecolor=(51,68,102) >\r\n"
                + "      <LEGACY clsid=GZWinText iid=IGZWinText id=0x0cbc4f14 area=(36,0,82,20) fillcolor=(0,128,0) caption=\"(\xe2\x80\xa6)\" font=PUckDate align=leftcenter opaque=no forecolor=(51,68,102) gutters=(2,0) >\r\n"
                + "   </CHILDREN>\r\n"
                + made("0x0cbc4f13", "185,164,195,177", "13f15258", "Faster|One speed faster; from paused, the slowest speed (Control and =)")
                + other + tail;
            CHECK(script == wanted);
            if (script != wanted) std::printf("%s\n", script.c_str());
            std::string again = script;
            CHECK(!native::PatchSpeedSelectorScript(again) && again == wanted);         // our ids are there already
            std::string noLlama = head + date + cheetahLine + turtleLine + pauseLine + tail, kept = noLlama;
            CHECK(!native::PatchSpeedSelectorScript(noLlama) && noLlama == kept);         // a line is missing: untouched
            std::string unclosed = head + date + cheetahLine + llamaLine + turtleLine + pauseLine + tail, unclosedKept;
            unclosed.erase(unclosed.find(cheetahLine) + cheetahLine.rfind('>'), 1);        // a line copied from has no closing '>'
            unclosedKept = unclosed;
            CHECK(!native::PatchSpeedSelectorScript(unclosed) && unclosed == unclosedKept);
            std::string oneId = head + date + cheetahLine + llamaLine + turtleLine + pauseLine + button("0x0cbc4f13", "195,174,229,200") + tail, oneIdKept = oneId;
            CHECK(!native::PatchSpeedSelectorScript(oneId) && oneId == oneIdKept);       // one of our ids alone is enough to refuse
            PortMemoryOStream fast, plain;
            CHECK(paced.Write(fast));
            paced.SetCheetahFactor(1);
            CHECK(paced.Write(plain) && fast.bytes() == plain.bytes());                   // the save does not carry it
            paced.SetCheetahFactor(4);
            paced.Shutdown();
            CHECK(paced.Init());                                                          // the next city
            CHECK(paced.GetCheetahFactor() == 1 && paced.GetSimSpeed() == 0 && paced.GetPaceMilliseconds() == 2000);
            CHECK(paced.SetSimSpeed(2) && paced.GetPaceMilliseconds() == 50);
        }
        paced.Shutdown();
        if (renderMs == 5) {   // a plugin's cheetah interval of 2^31 ms: doubling it must not wrap to 0 at x1
            cSCPropertyHolder extreme;
            cSCPropertyHelp::SetPropertyValue(&extreme, 0x89590e6d, std::vector<std::uint32_t>{2000, 1000, 0x80000000u});
            host.tuning = &extreme;
            cSC4Simulator slow;
            CHECK(slow.Init() && slow.SetSimSpeed(2) && slow.GetPaceMilliseconds() == 0x80000000u);
            slow.SetCheetahFactor(2);
            CHECK(slow.GetPaceMilliseconds() == 0x40000000u);
            slow.Shutdown();
        }
        host.tuning = nullptr;
    }
    {   // the built-in mod "smoothframes": the tick's budget is the original's 1000 / 30, 20, 15 ms by speed, and with the mod on
        // 1000 / 60 ms at every speed; the FPS cheat (0x0ac07e24) still sets its own value afterwards
        static constexpr std::uint32_t original[3] = {1000 / 30, 1000 / 20, 1000 / 15};
        for (const bool smooth : {false, true}) {
            host.smooth = smooth;
            cSC4Simulator frames;                         // not started: OnTick only works out the budget (the clock stands still)
            frames.SetClockForTest([] { return g_now; });
            for (const int speed : {2, 1, 0}) {
                CHECK(frames.SetSimSpeed(speed));
                frames.OnTick(0);                         // the first one starts the tick clock
                frames.OnTick(0);
                // fixed step keeps the original targets (its tick budget runs on the counted clock)
                CHECK(frames.GetMaxMillisecondsPerTick() == (smooth && !platform::FixedStep() ? 1000 / 60 : original[speed]));
            }
            cRZString text("FPS 10");
            cRZMessage2Standard cheat;
            cheat.SetType(0x230e27ac);
            cheat.SetData1(0x0ac07e24);
            cheat.SetVoid2(&text);
            frames.DoMessage(&cheat);
            frames.OnTick(0);
            CHECK(frames.GetMaxMillisecondsPerTick() == 100);
        }
        // with the built-in mod "simthread" running too, the simulation thread wins: the original's budgets, and its frame cap paces
        host.smooth = true;
        platform::CityLockData().mode = platform::SimThreadMode::Normal;
        cSC4Simulator threaded;
        threaded.SetClockForTest([] { return g_now; });
        for (const int speed : {2, 1, 0}) {
            CHECK(threaded.SetSimSpeed(speed));
            threaded.OnTick(0);
            threaded.OnTick(0);
            CHECK(threaded.GetMaxMillisecondsPerTick() == original[speed]);
        }
        platform::CityLockData().mode = platform::SimThreadMode::Off;
        host.smooth = false;
    }
    {   // With that thread a tick ends when the city's next step is due, but has 15 ms at least. Without it, and where no step comes, as ever.
        platform::CityLockState& lock = platform::CityLockData();
        cSC4Simulator beside;
        beside.SetClockForTest([] { return g_now; });
        CHECK(beside.SetSimSpeed(2));
        beside.OnTick(0);
        const auto budget = [&](double stepIn) {
            lock.pace.stepAt = platform::PerfNowMs() + stepIn - platform::kStepMs;
            beside.OnTick(0);
            return beside.GetMaxMillisecondsPerTick();
        };
        CHECK(budget(40) == 1000 / 15);
        platform::CityStartWorker(platform::SimThreadMode::Normal, &g_idle);
        CHECK(budget(40) > 15 && budget(40) <= 40 && budget(5) == 15 && budget(-1000) == 15 && budget(1000) == 1000 / 15);
        {
            const platform::ParkScope park;
            CHECK(budget(40) == 1000 / 15);
        }
        platform::CityShutdownRelease();
        lock.quit = false;
        lock.parkDepth = 0;
        lock.pace = {};
    }
    {   // rule H (built-in mod "simthread"): with the main thread waiting for the city lock, a tick ends at its next budget check.
        // The clock stands still here, so without the early end this tick would never end.
        Agent idle;   // outlives the simulator that holds it
        cSC4Simulator held;
        held.SetClockForTest([] { return g_now; });
        CHECK(held.Init());
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        held.DoMessage(&started);
        CHECK(held.AddAgent(&idle, kIntervalIdle, cRZString("idle"), 3));
        platform::CityLockData().wanted.store(true);
        held.OnTick(0);
        platform::CityLockData().wanted.store(false);
        CHECK(idle.got.empty() && held.IdleMessagesSent() == 0 && !held.InTick());
    }
    if (!platform::FixedStep()) {   // the cadence: work due, the pace's next day, and the sleep deadline (paused: the filler deadline)
        cSC4Simulator cadence;
        g_now = 1000;
        cadence.SetClockForTest([] { return g_now; });
        CHECK(cadence.Init());
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        cadence.DoMessage(&started);
        CHECK(cadence.SetSimSpeed(2));                    // the pace starts now
        const std::uint32_t pace = cadence.GetPaceMilliseconds();
        std::uint32_t due = 0;
        CHECK(!cadence.WorkDue() && cadence.NextPaceDueMs(due) && due == 1000 + pace && cadence.TickPeriodMs() == 1000 / 15);
        g_now += pace;
        CHECK(cadence.WorkDue());                         // a day due by the pace
        const std::uint32_t last = g_now - 5;
        CHECK(SimThreadWaitDeadline(last, 66, true, last + 10) == last + 10);    // the pace's day before the filler deadline
        CHECK(SimThreadWaitDeadline(last, 66, true, last + 100) == last + 66);
        cadence.Pause();
        g_now += 100000;                                  // the pace deadline long past while paused
        const bool paceDue = cadence.NextPaceDueMs(due);
        CHECK(!cadence.WorkDue() && !paceDue && cadence.TickPeriodMs() == 33);
        CHECK(SimThreadWaitDeadline(last, cadence.TickPeriodMs(), paceDue, due) == last + 33);   // never an expired deadline
        cadence.Resume();
    }
    {   // the view's pause from a paint (app/HiddenPause.h): made by the city's owner, and its end lost with a city that closes
        cSC4Simulator paused;
        paused.SetClockForTest([] { return g_now; });
        static cSC4Simulator* city = &paused;
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        CHECK(paused.Init() && paused.DoMessage(&started));
        const auto ask = [](bool pause) {
            const platform::PaintScope painting(true);
            native::AskHiddenPause([] { return city; }, pause);
        };
        platform::CityStartWorker(platform::SimThreadMode::Normal, &g_idle);
        ask(true);
        CHECK(!paused.IsHiddenPaused());
        platform::ToolEventQueue().Drain([](const platform::ToolEvent& event) { event.call(); });
        CHECK(paused.IsHiddenPaused());
        ask(false);
        platform::ToolEventQueue().Drop();
        platform::CityShutdownRelease();
        CHECK(paused.IsHiddenPaused() && paused.Shutdown() && paused.Init());
        paused.DoMessage(&started);   // the next city runs
        CHECK(!paused.IsHiddenPaused());
        paused.Shutdown();
    }
    {   // the tools are sent an event while a tick runs: that tick ends for it, no other, and the idle agents go on
        platform::CityLockState& lock = platform::CityLockData();
        lock.quit = false;
        lock.parkDepth = 0;
        Agent idle;   // outlives the simulator that holds it
        cSC4Simulator away;
        CHECK(away.Init());
        cRZMessage2Standard started;
        started.SetType(0x26d31ec1);
        away.DoMessage(&started);
        away.Pause();   // idle work only
        CHECK(away.AddAgent(&idle, kIntervalIdle, cRZString("idle"), 3));
        struct Ticks final : platform::CityWorkerHooks {
            cSC4Simulator& simulator;
            std::atomic<int> askCut{0}, idleTicks{0};   // ended for the event alone; ticks in which the agent was served
            bool sent = false;
            void HandleToolEvents() override { platform::CityLockData().toolEvents = false; }
            explicit Ticks(cSC4Simulator& s) : simulator(s) {}
            bool CanTick() override { return true; }
            double MsUntilTick() override { return 0.0; }
            std::uint32_t Tick(std::uint32_t) override {
                const std::uint32_t before = simulator.IdleMessagesSent();
                if (!std::exchange(sent, true)) platform::CityLockData().toolEvents = true;
                simulator.OnTick(0);
                // The closing window cuts ticks as well: the one it finds and each that starts before the main thread is in the queue for
                // the lock. How many is the scheduler's choice, so they do not count; `wanted` stays set until the main thread has the lock.
                if (simulator.LastTick().end == 'w' && !platform::CityLockData().wanted) ++askCut;
                if (simulator.IdleMessagesSent() != before) ++idleTicks;
                return 0;
            }
        } ticks(away);
        platform::CityStartWorker(platform::SimThreadMode::Normal, &ticks);
        {
            WithoutCity window;
            for (int i = 0; i < 5000 && ticks.idleTicks < 5; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        platform::CityShutdownRelease();
        CHECK(ticks.idleTicks >= 5 && ticks.askCut == 1);   // the first one
        away.Shutdown();
    }
    if (!failures) std::printf("sc4_simulator OK\n");
    return failures != 0;
}
