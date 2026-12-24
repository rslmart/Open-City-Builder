// cSC4ModelBackgroundLoader: the scheduling of a load (Windows 0x0048dae0 start, 0x0048e460 the thread's pass, 0x0048dcd0 its
// work on a task, 0x0048e170 / 0x0048d800 the main thread's side), with the defaults ReadTunableValues sets when the
// exemplar is missing (0x0048cf10) and a city without occupants: every cell is an empty cell.
#include <cstdint>
#include <cstdio>
#include <set>
#include <utility>
#include <vector>

#include "sc4/ModelBackgroundLoader.h"
#include "sc4/SCPropertyHelp.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace sc4 {
// The model maker's own load of an occupant is not reached (no occupants); the loader's link needs the name.
void cSC4ModelMaker::LoadOccupantModelsForZoomAndRotation(cISC4Occupant*, int, int) {}
std::uint32_t cSC4ModelMaker::AddRef() { return 1; }
std::uint32_t cSC4ModelMaker::Release() { return 1; }
}  // namespace sc4

namespace {
struct Host final : sc4::IModelBackgroundLoaderHost {
    int level = 0, pauses = 0, resumes = 0, released = 0;
    std::uint64_t clock = 0, step = 10;   // every read of the clock is `step` microseconds later
    std::uint32_t available = 0;
    bool view = true;
    sc4::cISCPropertyHolder* exemplar = nullptr;
    int HardwareLevel() override { return level; }
    sc4::cISCPropertyHolder* TunablesExemplar(int) override { if (exemplar) exemplar->AddRef(); return exemplar; }   // one reference, as the game host
    bool PhysicalMemoryMegabytes(std::uint32_t& total, std::uint32_t& free) override { total = 4096; free = available; return true; }
    std::uint32_t ViewWidth() override { return 1024; }
    bool HasViewUtilities() override { return view; }
    void CitySize(int& x, int& z) override { x = 64; z = 64; }
    void SimulatorHiddenPause() override { ++pauses; }
    void SimulatorHiddenResume() override { ++resumes; }
    void PreloadOccupantModels(sc4::cISC4Occupant*, int, int) override {}
    void ReleasePreloadedModels() override { ++released; }
    std::uint64_t NowMicroseconds() override { clock += step; return clock; }
};
}  // namespace

int main() {
    using sc4::cSC4ModelBackgroundLoader;
    using sc4::SC4RectT;
    using sc4::SetModelBackgroundLoaderHost;
    using Point = sc4::SC4Point<int>;
    Host host;
    SetModelBackgroundLoaderHost(&host);

    {   // the defaults, and the load rectangle: the zoom's radius, or the free memory times a fraction (0 by default)
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        CHECK(loader->Init(nullptr));
        CHECK(loader->MaxPendingCells() == 1000 && loader->PauseUntilProgress() == 0.7f && loader->HardwareLevel() == 0);
        CHECK(loader->RadiusPerZoom().size() == 5 && loader->RadiusPerZoom()[0] == 8 && loader->RadiusPerZoom()[4] == 4);
        host.available = 2000;
        SC4RectT<int> rect{10, 20, 30, 40};
        loader->ExpandLoadRect(rect, 2);
        CHECK(rect.x0 == 4 && rect.z0 == 14 && rect.x1 == 36 && rect.z1 == 46);   // radius 6 at zoom 2
        loader->ExpandLoadRect(rect, 9);                                          // a zoom past the table reads its last entry
        CHECK(rect.x0 == 0 && rect.z1 == 50);
        CHECK(loader->Idle());
        loader->Release();
    }

    {   // the free-memory radius is truncated, as the original's cvttss2si does: 1000 MB x 0.0155 = 15.5 cells gives 15, not 16
        auto* tunables = new sc4::cSCPropertyHolder();
        tunables->AddRef();
        sc4::cSCPropertyHelp::SetPropertyValue(tunables, 0x0b579c29, std::vector<float>{0.0f, 0.0f, 0.0f, 0.0f, 0.0155f});
        host = Host();
        host.exemplar = tunables;
        host.available = 1000;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        CHECK(loader->Init(nullptr));
        SC4RectT<int> rect{20, 20, 30, 30};
        loader->ExpandLoadRect(rect, 4);
        CHECK(rect.x0 == 5 && rect.z0 == 5 && rect.x1 == 45 && rect.z1 == 45);   // radius 15
        loader->Release();
        tunables->Release();
        host = Host();
    }

    {   // a small load: 10 x 10 cells from the middle, done within one pass of the thread (80 empty cells per refill of work)
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 9, 9}, Point{5, 5});
        CHECK(loader->Tasks().size() == 1 && !loader->Idle() && host.pauses == 0);   // the pause is a command for the main thread
        CHECK(host.released == 1);
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        // the thread's pass took all 100 cells (the task is finished and gone), the main thread made their models (none),
        // paused the simulator at the start and let it go when the zoom level was loaded
        CHECK(loader->Tasks().empty() && loader->PendingCellCount() == 0 && loader->Idle());
        CHECK(host.pauses == 1 && host.resumes == 1 && !loader->SimulatorPaused());
        loader->ProcessBackgroundThreadToMainThreadCommunications();   // nothing more happens
        CHECK(host.pauses == 1 && host.resumes == 1 && loader->Idle());
        loader->Release();
    }

    {   // the built-in mod "viewmovesim": the same small load with its queued pause dropped runs without pausing the simulator
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 9, 9}, Point{5, 5});
        loader->DropSimulatorPause();
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Tasks().empty() && loader->Idle());
        CHECK(host.pauses == 0 && host.resumes == 0 && !loader->SimulatorPaused());
        loader->Release();
    }

    {   // a load larger than the waiting list: 40 x 40 = 1600 cells against 1000 waiting cells
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 39, 39}, Point{20, 20});
        const std::uint32_t sleep = loader->RunLoadThreadSlice();
        CHECK(loader->PendingCellCount() == 1000);                 // the pass stops when the list is full
        CHECK(loader->Tasks().size() == 1 && loader->Tasks().front().state == 1);
        CHECK(sleep == 65536);                                     // the default sleep between passes
        CHECK(loader->Progress() >= 0.0f && loader->Progress() < 1.0f);   // view 170 cells wide at zoom 0: far from covered
        loader->ProcessBackgroundThreadToMainThreadCommunications();     // main: the 1000 cells (the slice's time is not up)
        CHECK(loader->PendingCellCount() == 0 && loader->SimulatorPaused() && host.pauses == 1 && host.resumes == 0);
        CHECK(!loader->Idle());
        // the next pass comes when the thread's sleep is over
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Tasks().size() == 1);
        host.clock += 70000;
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Tasks().empty() && loader->PendingCellCount() == 0 && loader->Idle());
        CHECK(host.pauses == 1 && host.resumes == 1);
        loader->Release();
    }

    {   // CoverViewNow: the same 1600-cell load without waiting for the thread's sleep or the next tick: every cell is
        // handed out and its models made in one call (the load is done before it reaches a view 170 cells wide)
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 39, 39}, Point{20, 20});
        CHECK(!loader->ViewCovered());
        loader->CoverViewNow();
        CHECK(loader->ViewCovered() && loader->Tasks().empty() && loader->PendingCellCount() == 0 && loader->Idle());
        CHECK(host.pauses == 1 && host.resumes == 1 && !loader->SimulatorPaused());
        // while loading is suspended the call gives up after one turn that moved nothing
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 39, 39}, Point{20, 20});
        loader->SuspendLoading();
        loader->CoverViewNow();
        CHECK(!loader->ViewCovered() && loader->Tasks().size() == 1 && loader->PendingCellCount() == 0);
        loader->ResumeLoading();
        loader->CoverViewNow();
        CHECK(loader->ViewCovered() && loader->Idle());
        loader->Release();
    }

    {   // the main thread's slice ends when its time is up, after the minimum number of cells; the rest waits for the next call
        host = Host();
        host.step = 5000;   // a slow machine: 5 ms per look at the clock
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 39, 39}, Point{20, 20});
        // the thread's pass: its 16,384 us are up at the fourth look at the clock, after four refills of 80 empty cells
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        // the main thread: 100 cells are made whatever the time; from the 101st the clock is read each cell and its
        // 400,000 us are up 80 cells later, so some of the 320 cells wait for the next call
        const std::size_t left = loader->PendingCellCount();
        CHECK(left > 0 && left <= 320 - 101);
        CHECK(320 - left <= 200);
        CHECK(loader->SimulatorPaused());
        loader->Release();
    }

    {   // suspended: no cell leaves the spiral; a new focus starts the spiral again; cancelling drops the task
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 39, 39}, Point{20, 20});
        loader->SuspendLoading();
        loader->RunLoadThreadSlice();
        CHECK(loader->PendingCellCount() == 0 && loader->Tasks().size() == 1);
        loader->ResumeLoading();
        loader->RunLoadThreadSlice();
        CHECK(loader->PendingCellCount() == 1000);
        loader->RefocusLoadToNewViewLocation(SC4RectT<int>{0, 0, 19, 19}, Point{3, 3});
        CHECK(loader->PendingCellCount() == 0 && loader->Tasks().front().progress == 0.0f && loader->Tasks().front().rect.x1 == 19);
        loader->RunLoadThreadSlice();
        CHECK(loader->PendingCellCount() == 400 && loader->Tasks().empty());   // the smaller rectangle, whole
        loader->CancelAllLoadTasks();
        CHECK(loader->PendingCellCount() == 0 && loader->Tasks().empty());
        loader->Release();
    }

    {   // StillComesTo: every cell it names is one the spiral has not handed out, at every point of a load off the city's middle
        host = Host();
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        const SC4RectT<int> rect{2, 0, 31, 29};
        const Point focus{7, 20};
        CHECK(!loader->StillComesTo({30, 5, 30, 5}));         // nothing loads
        loader->StartLoadingForZoomAndRotation(0, 0, rect, focus);
        auto walk = sc4::SpiralIterator::Unbounded();
        walk.SetClipRect(rect.x0, rect.z0, rect.x1, rect.z1);
        walk.Reset(focus.x, focus.z);
        std::set<std::pair<int, int>> gone;
        host.step = 20000;                                     // one refill of work (80 empty cells) a pass
        int named = 0, wrong = 0;
        for (int pass = 0; pass < 100 && !loader->Tasks().empty(); ++pass) {
            for (int x = rect.x0; x <= rect.x1; ++x)
                for (int z = rect.z0; z <= rect.z1; ++z)
                    if (loader->StillComesTo({x, z, x, z})) { ++named; wrong += static_cast<int>(gone.count({x, z})); }
            loader->RunLoadThreadSlice();
            for (int x = 0, z = 0; gone.size() < loader->PendingCellCount() && walk.GetNext(x, z);) gone.insert({x, z});
        }
        CHECK(named > 2000 && wrong == 0 && gone.size() == 900);
        loader->StartLoadingForZoomAndRotation(0, 0, rect, focus);
        CHECK(loader->StillComesTo({30, 5, 30, 5}) && !loader->StillComesTo({42, 5, 42, 5}) && !loader->StillComesTo({7, 5, 7, 20}));
        loader->SuspendLoading();
        CHECK(!loader->StillComesTo({30, 5, 30, 5}));
        loader->Release();
    }

    {   // no view: a start makes no task
        host = Host();
        host.view = false;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 9, 9}, Point{5, 5});
        CHECK(loader->Tasks().empty());
        loader->Release();
    }

    if (failures == 0) std::printf("sc4_modelbackgroundloader: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
