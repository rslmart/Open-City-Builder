// The tick of the city view's tools and of the budget window (app/NativeZoneTool.h): one list, pumped once a frame, and that of the tools that need no turn.
#include <algorithm>
#include <bit>
#include <vector>

#include "app/NativeZoneTool.h"
#include "platform/CityLock.h"
#include "rz/cRZMessage2Standard.h"

namespace native {
namespace {
struct Tick { cIGZMessageTarget2* target; std::uint32_t interval; bool (*wants)(cIGZMessageTarget2*); };
std::vector<Tick> g_ticks, g_stepTicks;

// The lists and their targets are the city owner's. The main thread asks ToolTicks' last answer (platform::ToolState::tick).
void Stop(std::vector<Tick>& ticks, cIGZMessageTarget2* target, std::uint32_t interval) {
    platform::AssertCityOwner("the tools' ticks");
    std::erase_if(ticks, [&](const Tick& t) { return t.target == target && (interval == 0xffffffffu || t.interval == interval); });
}
void Pump(const std::vector<Tick>& ticks, int elapsedMs) {
    if (ticks.empty()) return;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(0x86ad10ee);
    // the animation tick manager's layout: data 2 = microseconds, data 3 = the bits of the milliseconds as a float
    message->SetData2(static_cast<std::uint64_t>(elapsedMs) * 1000u);
    message->SetData3(std::bit_cast<std::uint32_t>(static_cast<float>(elapsedMs)));
    const std::vector<Tick> targets = ticks;
    for (const Tick& t : targets) t.target->DoMessage(message);
    message->Release();
}
}  // namespace

void StartToolTick(cIGZMessageTarget2* target, std::uint32_t interval, bool (*wants)(cIGZMessageTarget2*)) {
    platform::AssertCityOwner("the tools' ticks");
    g_ticks.push_back({target, interval, wants});
}
void StopToolTick(cIGZMessageTarget2* target, std::uint32_t interval) { Stop(g_ticks, target, interval); }
void StartStepTick(cIGZMessageTarget2* target, std::uint32_t interval) { g_stepTicks.push_back({target, interval, nullptr}); }
void StopStepTick(cIGZMessageTarget2* target, std::uint32_t interval) { Stop(g_stepTicks, target, interval); }

bool ToolTicks() {
    platform::AssertCityOwner("the tools' ticks");
    return std::any_of(g_ticks.begin(), g_ticks.end(), [](const Tick& t) { return !t.wants || t.wants(t.target); });
}
void PumpToolTicks(int elapsedMs) { Pump(g_ticks, elapsedMs); }
void PumpStepTicks(int elapsedMs) { Pump(g_stepTicks, elapsedMs); }

}  // namespace native
