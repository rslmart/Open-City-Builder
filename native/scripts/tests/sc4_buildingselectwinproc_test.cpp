#include <cstdio>

#include "fake_winmgr.h"
#include "gz/Win.h"
#include "gz/WinBtn.h"
#include "sc4/BuildingSelectWinProc.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
struct Styles final : ITractStyles {
    std::vector<std::uint32_t> active{0x2000}; bool all = false; int years = 5;
    std::vector<std::uint32_t> GetActiveStyles() override { return active; }
    void SetActiveStyles(const std::vector<std::uint32_t>& s) override { active = s; }
    bool IsUsingAllStylesAtOnce() override { return all; }
    void UseAllStylesAtOnce(bool a) override { all = a; }
    int GetYearsBetweenStyleChanges() override { return years; }
    void SetYearsBetweenStyleChanges(int y) override { years = y; }
};

// The shipped script (6bc61f19) nests the years' field and its label below a panel of the field's own number: Init leaves them alone.
void TestLayout() {
    FakeMgr mgr;
    std::vector<cGZWin*> made;
    const auto add = [&](cGZWin* parent, cGZWin* child, std::uint32_t id, const cRZRect& area) {
        child->AddRef();
        child->SetID(id);
        child->SetArea(area);
        if (parent) parent->ChildAdd(child);
        made.push_back(child);
        return child;
    };
    cGZWin* window = add(nullptr, new cGZWin(&mgr), 0xabc619d2, {0, 0, 531, 406});
    add(window, new cGZWin(&mgr), 0x8bca20c3, {-7, 3, 553, 406});
    add(window, new cGZWin(&mgr), 0x2bc619af, {-282, 242, 556, 388});
    cGZWin* panel = add(window, new cGZWin(&mgr), 0xcbc3c2b9, {-282, 265, 556, 410});
    cGZWin* frame = add(panel, new cGZWin(&mgr), 0xcbc619ba, {314, 39, 771, 117});
    add(frame, new gz::cGZWinBtn(&mgr), 0xcbc61559, {32, 45, 228, 61});
    cGZWin* years = add(frame, new cGZWin(&mgr), 0xcbc3c2b9, {224, 41, 293, 68});
    cGZWin* label = add(frame, new cGZWin(&mgr), 0xcbc61581, {296, 42, 343, 66});
    {
        cSC4BuildingSelectWinProc proc(window);
        CHECK(proc.Init());
        CHECK(panel->GetL() == -282 && panel->GetT() == 265);
        CHECK(years->GetL() == 224 && years->GetT() == 41);
        CHECK(label->GetL() == 296 && label->GetT() == 42);
    }
    for (auto it = made.rbegin(); it != made.rend(); ++it) {
        if (cIGZWin* parent = (*it)->GetParentWin()) parent->ChildRemove(*it);
        (*it)->Release();
    }
}
}  // namespace

int main() {
    Styles styles;
    SetBuildingSelectEnvironment(&styles, nullptr);
    cSC4BuildingSelectWinProc proc(nullptr);               // style bookkeeping needs no window
    proc.AddActiveStyle(0x2001);
    proc.AddActiveStyle(0x2001);                           // already there
    CHECK(styles.active.size() == 2 && proc.IsStyleActive(0x2001) && !proc.IsStyleActive(0x2002));
    proc.RemoveActiveStyle(0x2000);
    CHECK(styles.active.size() == 1 && styles.active[0] == 0x2001);
    proc.RemoveActiveStyle(0x2003);                        // absent: no change
    CHECK(styles.active.size() == 1);
    void* iface = nullptr;
    CHECK(!proc.QueryInterface(1, &iface));                // answers only the window procedure interface
    TestLayout();
    if (failures == 0) std::puts("sc4_buildingselectwinproc: all passed");
    return failures ? 1 : 0;
}
