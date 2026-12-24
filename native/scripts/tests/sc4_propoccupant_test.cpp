#include <cstdio>
#include "rz/PortMemoryStreams.h"
#include "sc4/PropOccupant.h"
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;
namespace {
class Host final : public IPropHost {
public:
    int ClockHour() override { return 12; }
    int ClockMinute() override { return 30; }
    void SimulatorDate(cGZDate& out) override { out.Set(6, 10, 2005); }
    std::uint32_t draw = 0;
    int draws = 0;
    std::uint32_t RandomPercent() override { ++draws; return draw; }
    cISC4OccupantManager* OccupantManager() override { return nullptr; }
};

// The state that a timer set is saved and read back.
void TestSavedState() {
    auto* p = new cSC4PropOccupant();
    p->AddRef();
    p->SetState(1);
    p->SetPropTimerState(1 | 2 | 4 | 8, true);
    PortMemoryOStream os;
    CHECK(p->GetState() == 0 && p->Write(os));
    PortMemoryIStream is(os.bytes().data(), os.bytes().size());
    auto* r = new cSC4PropOccupant();
    r->AddRef();
    r->SetState(1);
    CHECK(r->Read(is) && r->GetState() == 0);
    r->Release();
    p->Release();
}
}
int main() {
    Host host;
    SetPropHost(&host);
    CHECK(GetPropTypeIndex(0xaaaa) == GetPropTypeIndex(0xaaaa) && GetPropTypeFromIndex(GetPropTypeIndex(0xbbbb)) == 0xbbbb);
    auto* p = new cSC4PropOccupant();
    p->AddRef();
    CHECK(p->GetType() == kOccupantTypeProp && p->GetRandomChance() == 100 && !p->HasDateRange());
    p->SetPropType(0x1234abcd);
    p->SetOrientation(9);
    CHECK(p->GetOrientation() == 3 && p->GetPropType() == 0x1234abcd);
    const float lo[3] = {0, 1, 2}, hi[3] = {4, 5, 6};
    p->SetBoundingBox(lo, hi);
    p->SetTimeOfDayRange(8.0f, 18.0f);
    float a, b;
    p->GetTimeOfDayRange(a, b);
    CHECK(a == 8.0f && b == 18.0f);
    p->SetSimulatorDateRange(365, 10, 12, 20);          // every 20 December for ten days
    CHECK(p->HasDateRange() && !p->GetPropTimerState(kPropTimerDate));
    p->SetSimulatorDateRange(365, 10, 6, 5);            // 5 June: already past in 2005 -> next year, not active now
    CHECK(!p->GetPropTimerState(kPropTimerDate));
    p->SetSimulatorDateRange(365, 10, 6, 10);           // today
    CHECK(p->GetPropTimerState(kPropTimerDate));
    p->SetPropUsage(7);
    p->SetLotTag(55);
    PortMemoryOStream os;
    CHECK(p->Write(os));
    const auto& bytes = os.bytes();
    PortMemoryIStream is(bytes.data(), bytes.size());
    auto* r = new cSC4PropOccupant();
    r->AddRef();
    CHECK(r->Read(is));
    CHECK(r->GetPropType() == 0x1234abcd && r->GetOrientation() == 3 && r->HasDateRange() && r->GetPropUsage() == 7);
    std::uint32_t tag = 0;
    CHECK(r->GetLotTag(tag) && tag == 55 && r->GetPropTimerBitfield() == p->GetPropTimerBitfield());
    float mn[3], mx[3];
    r->GetBoundingBox(mn, mx);
    CHECK(mn[2] == 2 && mx[0] == 4);
    r->Release();
    p->Release();
    TestSavedState();
    // The four timers (Windows 0x005eca50): the last one to allow the prop makes one chance draw and turns it on (state 0)
    // when the draw is under the chance; a timer that stops allowing it turns it off (state 1).
    {
        auto* t = new cSC4PropOccupant();
        t->AddRef();
        t->SetState(1);
        t->SetRandomChance(40);
        host.draws = 0;
        host.draw = 39;
        t->SetPropTimerState(1, true);
        t->SetPropTimerState(2, true);
        t->SetPropTimerState(4, true);
        CHECK(host.draws == 0 && t->GetState() == 1);
        t->SetPropTimerState(8, true);
        CHECK(host.draws == 1 && t->GetState() == 0);
        t->SetPropTimerState(8, true);                     // already allowed: nothing happens
        CHECK(host.draws == 1 && t->GetState() == 0);
        t->SetPropTimerState(2, false);
        CHECK(host.draws == 1 && t->GetState() == 1);
        host.draw = 40;                                    // not under the chance: it stays off
        t->SetPropTimerState(2, true);
        CHECK(host.draws == 2 && t->GetState() == 1);
        t->Release();
    }
    std::puts(failures ? "sc4_propoccupant: FAILED" : "sc4_propoccupant ok");
    return failures != 0;
}
