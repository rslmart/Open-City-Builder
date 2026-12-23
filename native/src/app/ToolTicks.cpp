// The tick of the city view's tools and of the budget window (app/NativeZoneTool.h): one list, pumped once a frame.
#include <algorithm>
#include <bit>
#include <vector>

#include "app/NativeZoneTool.h"
#include "rz/cRZMessage2Standard.h"

namespace native {
namespace {
struct Tick { cIGZMessageTarget2* target; std::uint32_t interval; bool (*wants)(cIGZMessageTarget2*); };
std::vector<Tick> g_ticks;
}  // namespace

void StartToolTick(cIGZMessageTarget2* target, std::uint32_t interval, bool (*wants)(cIGZMessageTarget2*)) { g_ticks.push_back({target, interval, wants}); }
void StopToolTick(cIGZMessageTarget2* target, std::uint32_t interval) {
    std::erase_if(g_ticks, [&](const Tick& t) { return t.target == target && (interval == 0xffffffffu || t.interval == interval); });
}

bool ToolTicks() {
    return std::any_of(g_ticks.begin(), g_ticks.end(), [](const Tick& t) { return !t.wants || t.wants(t.target); });
}
void PumpToolTicks(int elapsedMs) {
    if (g_ticks.empty()) return;
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(0x86ad10ee);
    // the animation tick manager's layout: data 2 = microseconds, data 3 = the bits of the milliseconds as a float
    message->SetData2(static_cast<std::uint64_t>(elapsedMs) * 1000u);
    message->SetData3(std::bit_cast<std::uint32_t>(static_cast<float>(elapsedMs)));
    const std::vector<Tick> targets = g_ticks;
    for (const Tick& t : targets) t.target->DoMessage(message);
    message->Release();
}

}  // namespace native
