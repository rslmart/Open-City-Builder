// The ticks that the port pumps itself (app/NativeZoneTool.h): one list of the budget window's, pumped by the main thread in every frame, and one of the city view's tools', in the city's step.
#include <algorithm>
#include <bit>
#include <vector>

#include "app/NativeZoneTool.h"
#include "platform/CityLock.h"
#include "rz/cRZMessage2Standard.h"

namespace native {
namespace {
struct Tick { cIGZMessageTarget2* target; std::uint32_t interval; };
std::vector<Tick> g_ticks, g_stepTicks;

void Stop(std::vector<Tick>& ticks, cIGZMessageTarget2* target, std::uint32_t interval) {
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

// The main thread's list and targets: no city.
void StartToolTick(cIGZMessageTarget2* target, std::uint32_t interval) {
    platform::AssertMainSide("the budget window's tick");
    g_ticks.push_back({target, interval});
}
void StopToolTick(cIGZMessageTarget2* target, std::uint32_t interval) {
    platform::AssertMainSide("the budget window's tick");
    Stop(g_ticks, target, interval);
}
void PumpToolTicks(int elapsedMs) {
    platform::AssertMainSide("the budget window's tick");
    Pump(g_ticks, elapsedMs);
}
// The city owner's.
void StartStepTick(cIGZMessageTarget2* target, std::uint32_t interval) { g_stepTicks.push_back({target, interval}); }
void StopStepTick(cIGZMessageTarget2* target, std::uint32_t interval) {
    platform::AssertCityOwner("the tools' ticks");
    Stop(g_stepTicks, target, interval);
}
void PumpStepTicks(int elapsedMs) { Pump(g_stepTicks, elapsedMs); }

}  // namespace native
