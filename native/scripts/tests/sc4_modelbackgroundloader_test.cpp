// cSC4ModelBackgroundLoader: the scheduling of a load (Windows 0x0048dae0 start, 0x0048e460 the thread's pass, 0x0048dcd0 its
// work on a task, 0x0048e170 / 0x0048d800 the main thread's side), with the defaults ReadTunableValues sets when the
// exemplar is missing (0x0048cf10), in a city without occupants (every cell is an empty cell) and, last, one with a few.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <list>
#include <set>
#include <utility>
#include <vector>

#include "sc4/ModelBackgroundLoader.h"
#include "sc4/PlaceableObject.h"
#include "sc4/SCPropertyHelp.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace sc4 {
// The model maker: a city's occupant manager, and a load of an occupant that notes it and marks its models made.
cISC4OccupantManager* g_city = nullptr;
std::vector<cISC4Occupant*> g_asked;
cSC4ModelMaker::cSC4ModelMaker() { occupantManager_ = g_city; }
cSC4ModelMaker::~cSC4ModelMaker() = default;
DeferredOccupantOperation::~DeferredOccupantOperation() = default;
bool cSC4ModelMaker::QueryInterface(std::uint32_t, void**) { return false; }
bool cSC4ModelMaker::DoMessage(cIGZMessage2*) { return false; }
bool cSC4ModelMaker::Write(cIGZOStream&) const { return false; }
bool cSC4ModelMaker::Read(cIGZIStream&) { return false; }
void cSC4ModelMaker::LoadOccupantModelsForZoomAndRotation(cISC4Occupant* occupant, int zoom, int rotation) {
    g_asked.push_back(occupant);
    occupant->GetPlaceableObject()->SetZoomLevelsCreatedFor(1u << zoom);
    occupant->GetPlaceableObject()->SetRotationsCreatedFor(1u << rotation);
}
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
    std::vector<sc4::cISC4Occupant*> preloaded;
    int HardwareLevel() override { return level; }
    sc4::cISCPropertyHolder* TunablesExemplar(int) override { if (exemplar) exemplar->AddRef(); return exemplar; }   // one reference, as the game host
    bool PhysicalMemoryMegabytes(std::uint32_t& total, std::uint32_t& free) override { total = 4096; free = available; return true; }
    std::uint32_t ViewWidth() override { return 1024; }
    bool HasViewUtilities() override { return view; }
    void CitySize(int& x, int& z) override { x = 64; z = 64; }
    void SimulatorHiddenPause() override { ++pauses; }
    void SimulatorHiddenResume() override { ++resumes; }
    void PreloadOccupantModels(sc4::cISC4Occupant* occupant, int, int) override { preloaded.push_back(occupant); }
    void ReleasePreloadedModels() override { ++released; }
    std::uint64_t NowMicroseconds() override { clock += step; return clock; }
    // for the slices in pieces: `objects` occupants in every cell, `longObjects` in the cell `longCell`; making one's models
    // takes `cost` microseconds
    std::uint64_t piece = 0, cost = 0;
    bool input = false, cuts = false;   // cuts: another thread's calls are in pieces (the main thread's question)
    bool CutsSlices() override { return cuts || piece != 0; }
    int reach = 0;
    int PictureReach() override { return reach; }
    sc4::PictureOutline outline;
    sc4::PictureOutline Outline() override { return outline; }
    bool shows = true;
    bool ShowsView() override { return shows; }
    std::uint32_t objects = 0, longObjects = 0, longCell = 0;
    std::vector<std::uint32_t> made;   // cell * 16 + object, in the order the models were made
    std::uint64_t PieceMicroseconds() override { return piece; }
    bool InputWaiting() override { return input; }
    // (with a city, the last case's, the model maker's side is the game's own)
    void CellOccupants(sc4::cSC4ModelMaker* maker, const int* cell, sc4::cISC4OccupantFilter* filter, std::list<sc4::cISC4Occupant*>& out) override {
        if (sc4::g_city) return IModelBackgroundLoaderHost::CellOccupants(maker, cell, filter, out);
        const std::uint32_t number = static_cast<std::uint32_t>(cell[0] * 100 + cell[1]);
        for (std::uint32_t i = 0; i < (number == longCell && longObjects ? longObjects : objects); ++i)
            out.push_back(reinterpret_cast<sc4::cISC4Occupant*>(static_cast<std::uintptr_t>(number * 16 + i + 16)));
    }
    void ReleaseCellOccupants(sc4::cSC4ModelMaker* maker, std::list<sc4::cISC4Occupant*>& list) override {
        if (sc4::g_city) return IModelBackgroundLoaderHost::ReleaseCellOccupants(maker, list);
        list.clear();
    }
    void LoadOccupantModels(sc4::cSC4ModelMaker* maker, sc4::cISC4Occupant* occupant, int zoom, int rotation) override {
        if (sc4::g_city) return IModelBackgroundLoaderHost::LoadOccupantModels(maker, occupant, zoom, rotation);
        clock += cost;
        made.push_back(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(occupant)) - 16);
    }
};
// An occupant over x0..x1 metres of the 16 m cells in row 5.
struct Box final : sc4::cSC4Occupant {
    float x0, x1;
    mutable int asked = 0;
    sc4::cISC43DPlaceableObject* GetPlaceableObject() const override { ++asked; return sc4::cSC4Occupant::GetPlaceableObject(); }
    Box(float from, float to) : x0(from), x1(to) { SetPlaceableObject(new sc4::cSC43DPlaceableObject()); }
    void GetBoundingBox(float* lo, float* hi) override { lo[0] = x0; lo[1] = 0; lo[2] = 81; hi[0] = x1; hi[1] = 1; hi[2] = 95; }
};

// A 20 x 20 load with 2 ms a cell, a call a step (the thread's sleep over) unless a slice in pieces waits, as the game runs it.
struct Load {
    std::vector<std::uint32_t> made;
    std::uint64_t longest = 0, longestHeld = 0;
    int calls = 0, pauses = 0, resumes = 0;
    std::size_t firstSlice = 0;   // the cells that were made when the first slice ended
    bool heldAfterFirst = false, heldInFirst = true;
};
Load Drive(Host& host, std::uint64_t piece, std::uint32_t longCell = 0, std::uint32_t longObjects = 0, std::uint32_t objects = 1) {
    host = Host();
    host.step = 0;
    host.piece = piece;
    host.objects = objects;
    host.cost = 2000;
    host.longCell = longCell;
    host.longObjects = longObjects;
    auto* loader = new sc4::cSC4ModelBackgroundLoader();
    loader->AddRef();
    loader->Init(nullptr);
    loader->StartLoadingForZoomAndRotation(4, 1, sc4::SC4RectT<int>{0, 0, 19, 19}, sc4::SC4Point<int>{10, 10});
    Load load;
    for (; !loader->Idle() && load.calls < 100000; ++load.calls) {
        const std::uint64_t before = host.clock;
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        load.longest = std::max(load.longest, host.clock - before);
        if (load.firstSlice == 0 && loader->PiecesWaiting()) load.heldInFirst = load.heldInFirst && loader->HoldsPicture();
        else if (load.firstSlice == 0) load.firstSlice = host.made.size();
        else load.heldAfterFirst = load.heldAfterFirst || loader->HoldsPicture();
        if (!loader->PiecesWaiting()) host.clock += 70000;
    }
    load.made = host.made;
    load.pauses = host.pauses;
    load.resumes = host.resumes;
    loader->Release();
    return load;
}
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
        host.cuts = true;   // port: the answer changes under the pause: it ends all the same
        // the next pass comes when the thread's sleep is over
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Tasks().size() == 1);
        host.clock += 70000;
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Tasks().empty() && loader->PendingCellCount() == 0 && loader->Idle());
        CHECK(host.pauses == 1 && host.resumes == 1);
        // ... and a load of the main thread's, in a city whose other loads come in pieces (built-in mod "simthread"), pauses nothing
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 9, 9}, Point{5, 5});
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->Idle() && host.pauses == 1 && host.resumes == 1 && !loader->SimulatorPaused());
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

    {   // port: in pieces of 5 ms the same load makes the same models in the same order, in the same slices; no call takes
        // longer than the piece and one cell, where a whole slice takes 400 ms
        const Load whole = Drive(host, 0), pieces = Drive(host, 5000);
        std::printf("loader: longest call %llu us whole, %llu us in pieces of 5000 (%d and %d calls)\n",
                    static_cast<unsigned long long>(whole.longest), static_cast<unsigned long long>(pieces.longest), whole.calls, pieces.calls);
        CHECK(whole.made.size() == 400 && pieces.made == whole.made);
        CHECK(whole.longest >= 400000 && pieces.longest <= 5000 + 2000);
        CHECK(whole.firstSlice == 201 && pieces.firstSlice == whole.firstSlice);
        CHECK(whole.pauses == 1 && whole.resumes == 1 && pieces.pauses == 0 && pieces.resumes == 0);   // port: in pieces the city runs on
        // the picture is held while the first slice is in pieces, and not beyond it
        CHECK(pieces.heldInFirst && !pieces.heldAfterFirst && !whole.heldAfterFirst);

        // a cell of 8 objects at 2 ms each is cut between two of them, and held while it is; each gets its models once
        const std::uint32_t last = whole.made.back() / 16;
        const Load longWhole = Drive(host, 0, last, 8), longPieces = Drive(host, 5000, last, 8);
        CHECK(longWhole.made.size() == 407 && longPieces.made == longWhole.made);
        CHECK(longPieces.longest <= 5000 + 2000 && longPieces.heldAfterFirst && !longWhole.heldAfterFirst);
        // the piece's time does not start anew in each cell: cells of two objects, 4 ms each, one and a half to a call
        const Load two = Drive(host, 0, 0, 0, 2), twoPieces = Drive(host, 5000, 0, 0, 2);
        CHECK(two.made.size() == 800 && twoPieces.made == two.made && twoPieces.longest <= 5000 + 2000);
    }

    {   // port: input that waits ends a call after one cell; CoverViewNow finishes a slice in pieces in one go; a cancel drops it
        const std::vector<std::uint32_t> order = Drive(host, 0).made;
        host = Host();
        host.step = 0;
        host.piece = 5000;
        host.objects = 1;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 19, 19}, Point{10, 10});
        host.input = true;
        loader->ProcessBackgroundThreadToMainThreadCommunications();   // the thread's pass ends after one refill of work
        CHECK(host.made.empty() && loader->PiecesWaiting() && loader->PendingCellCount() > 0 && loader->PendingCellCount() < 400);
        for (int i = 0; i < 20 && host.made.empty(); ++i) loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(host.made.size() == 1 && loader->PendingCellCount() == 399 && loader->PiecesWaiting());
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(host.made.size() == 2);
        CHECK(loader->TakePieceStats().cells == 2 && loader->TakePieceStats().cells == 0);
        loader->CoverViewNow();
        CHECK(host.made == order && loader->Idle() && !loader->PiecesWaiting() && !loader->HoldsPicture());   // the cut pass's order too
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 19, 19}, Point{10, 10});
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->PiecesWaiting() && loader->HoldsPicture());
        loader->CancelAllLoadTasks();
        CHECK(!loader->PiecesWaiting() && !loader->HoldsPicture());
        loader->Release();
        host = Host();
    }

    {   // port: a step's picture is due while a cell is cut: FinishCell makes its rest and nothing after it, unless a turn is waited for
        const std::vector<std::uint32_t> order = Drive(host, 0, 0, 0, 8).made;
        host = Host();
        host.step = 0;
        host.piece = 5000;
        host.cost = 2000;
        host.objects = 8;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        loader->StartLoadingForZoomAndRotation(4, 1, SC4RectT<int>{0, 0, 19, 19}, Point{10, 10});
        const auto cut = [&] { return loader->HoldsPicture() && host.made.size() % 8 != 0; };
        while (!cut()) loader->ProcessBackgroundThreadToMainThreadCommunications();
        std::size_t made = host.made.size();
        loader->FinishCell();
        CHECK(host.made.size() == made && loader->HoldsPicture());   // the first slice, which fills the view, stays held
        while (loader->PiecesWaiting()) loader->ProcessBackgroundThreadToMainThreadCommunications();
        host.clock += 70000;
        while (!cut()) loader->ProcessBackgroundThreadToMainThreadCommunications();
        made = host.made.size();
        host.input = true;
        loader->FinishCell();
        CHECK(host.made.size() == made + 1 && (loader->HoldsPicture() || host.made.size() % 8 == 0));
        host.input = false;
        while (!cut()) loader->ProcessBackgroundThreadToMainThreadCommunications();
        made = host.made.size();
        loader->FinishCell();
        CHECK(host.made.size() == (made / 8 + 1) * 8 && !loader->HoldsPicture());
        made = host.made.size();
        loader->FinishCell();
        CHECK(host.made.size() == made);   // no cell is cut
        loader->CoverViewNow();
        CHECK(host.made == order && loader->Idle());   // the same models in the same order
        loader->Release();
        host = Host();
    }

    {   // port: after a zoom the first slice holds the picture until its cells cover the view, and goes on behind the pictures
        host = Host();
        host.step = 0;
        host.piece = 5000;
        host.cost = 500;   // ten cells to a call; the slice ends with cell 801
        host.objects = 1;
        const SC4RectT<int> city{0, 0, 39, 39};
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        const auto held = [&] {   // the cells that are done when the picture may go out; then the load's rest
            host.made.clear();
            while (loader->HoldsPicture()) loader->ProcessBackgroundThreadToMainThreadCommunications();
            const std::size_t cells = host.made.size();
            while (loader->PiecesWaiting()) loader->ProcessBackgroundThreadToMainThreadCommunications();
            return cells;
        };
        const auto load = [&](int zoom, int rotation) { loader->StartLoadingForZoomAndRotation(zoom, rotation, city, Point{20, 20}); };
        host.reach = 3;
        load(3, 0);
        CHECK(held() == 801);   // the city's first load: nothing stands yet
        load(4, 0);
        CHECK(held() == 290);   // the picture may look 3 cells far, and the view stand 4 off: 8 each way are done, 17 x 17
        const std::vector<std::uint32_t> order = host.made;
        std::set<std::uint32_t> done(order.begin(), order.begin() + 290);
        for (std::uint32_t x = 12; x <= 28; ++x)
            for (std::uint32_t z = 12; z <= 28; ++z) CHECK(done.count((x * 100 + z) * 16) == 1);
        load(3, 1);
        CHECK(held() == 801);   // a turn, a zoom with it or not: nothing stands
        load(3, 1);
        CHECK(held() == 801);   // another place, the same zoom
        CHECK(host.made.size() == 1600 && host.made == order);   // the same cells in the same order
        load(2, 1);
        loader->ProcessBackgroundThreadToMainThreadCommunications();
        load(4, 1);
        CHECK(held() == 290);   // a zoom while the last one's picture is still held
        load(3, 1);   // moved to the city's edge meanwhile: 11 x 12 cells of the rings are in it
        loader->RefocusLoadToNewViewLocation(city, Point{2, 3});
        load(4, 1);
        loader->RefocusLoadToNewViewLocation(city, Point{2, 3});
        CHECK(held() == 140);
        load(3, 1);   // the wheel's magnification comes when the load has begun, and shows more: also when the picture was out already
        while (loader->HoldsPicture()) loader->ProcessBackgroundThreadToMainThreadCommunications();
        host.reach = 6;
        CHECK(loader->HoldsPicture());
        CHECK(held() == 530 - 290);
        host.objects = 8;   // the picture is out, and a step's comes while a cell is cut: it is finished first
        host.cost = 100;
        host.reach = 3;
        load(4, 1);
        host.made.clear();
        while (host.made.size() < 290 * 8 || host.made.size() % 8 == 0) loader->ProcessBackgroundThreadToMainThreadCommunications();
        CHECK(loader->HoldsPicture());
        loader->FinishCell();
        CHECK(host.made.size() % 8 == 0 && !loader->HoldsPicture());
        host.objects = 1;
        host.cost = 500;
        host.reach = 0;   // not known
        load(3, 1);
        CHECK(held() == 801);
        host.reach = 3;
        loader->CancelAllLoadTasks();   // whole-city loads follow, in any rotation
        load(4, 1);
        CHECK(held() == 801);
        loader->Release();
        host = Host();
    }

    {   // port: after a turn of a far view, and after a zoom amid its load, the cells that the picture shows come first: it is covered when they are in, and those
        // beside it, nearer to the middle than its corners, still wait. They come after it. Else the order is the spiral's.
        host = Host();
        host.step = 0;
        host.piece = 5000;
        host.cost = 100;
        host.objects = 1;
        const sc4::PictureOutline outline{30.0f, 32.0f, 61.0f, 40.0f, 0.9238795f, 0.3826834f};   // over the city's edge: its middle is not the focus
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        const auto load = [&](int zoom, int rotation, bool all) {   // the cells in the order they were made in, all or until the picture is covered
            loader->StartLoadingForZoomAndRotation(zoom, rotation, SC4RectT<int>{0, 0, 99, 99}, Point{50, 50});
            host.made.clear();
            while (!(all ? loader->Idle() : loader->PictureCovered())) {
                if (!loader->PiecesWaiting()) host.clock += 1000;
                loader->ProcessBackgroundThreadToMainThreadCommunications();
            }
            return host.made;
        };
        const auto order = load(1, 1, true);   // no outline is known
        std::vector<std::uint32_t> shown, beside;
        for (const std::uint32_t made : order) (outline.Holds(static_cast<int>(made / 1600), static_cast<int>(made / 16 % 100)) ? shown : beside).push_back(made);
        host.outline = outline;
        CHECK(shown.size() > 3000 && load(1, 2, false) == shown && !loader->Idle());
        CHECK(!loader->StillComesTo({50, 50, 50, 50}) && loader->StillComesTo({10, 50, 10, 50}));
        CHECK(load(0, 2, false) == shown);   // the zoom
        shown.insert(shown.end(), beside.begin(), beside.end());
        CHECK(load(1, 2, true) == shown);
        CHECK(load(0, 2, true) == order);    // nothing is bare: the whole city was loaded
        CHECK(load(2, 3, true) == order);    // a nearer view
        loader->Release();
        host = Host();
    }

    {   // port: a view that moves while its load runs (a scroll) holds no step's picture once a first slice has ended for this zoom and side
        host = Host();
        host.step = 0;
        host.piece = 5000;
        host.cost = 1000;
        host.objects = 8;
        const SC4RectT<int> city{0, 0, 39, 39};
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        const auto piece = [&] { loader->ProcessBackgroundThreadToMainThreadCommunications(); };
        const auto cut = [&] { while (host.made.size() % 8 == 0) piece(); };   // to the middle of a cell
        const auto scroll = [&](int x) {   // ... and to the middle of the new place's first slice
            loader->RefocusLoadToNewViewLocation(city, Point{x, 20});
            host.made.clear();
            host.clock += 70000;
            piece();
            cut();
        };
        loader->StartLoadingForZoomAndRotation(4, 0, city, Point{20, 20});
        scroll(10);
        loader->FinishCell();
        CHECK(host.made.size() % 8 != 0 && loader->HoldsPicture());   // none has ended yet
        while (loader->HoldsPicture()) piece();
        for (int x = 15; x < 30; x += 5) {
            scroll(x);
            loader->FinishCell();
            CHECK(host.made.size() % 8 == 0 && loader->PiecesWaiting() && !loader->HoldsPicture());   // whole cells only
            CHECK(loader->HalfMade());   // a dialog's picture has the rest first
        }
        scroll(18);   // ... and the view moves again while a cell is cut, with no step between
        loader->RefocusLoadToNewViewLocation(city, Point{12, 20});
        CHECK(host.made.size() % 8 == 0 && !loader->HoldsPicture());   // its rest is made first
        scroll(18);
        host.shows = false;
        loader->RefocusLoadToNewViewLocation(city, Point{12, 20});
        host.shows = true;
        CHECK(host.made.size() % 8 != 0 && loader->HoldsPicture());
        piece();
        loader->FinishCell();
        CHECK(loader->HoldsPicture());   // it was not made: the picture waits for the new place's first slice
        while (loader->HoldsPicture()) piece();
        scroll(25);
        host.shows = false;   // the picture is still the one from before the zoom or turn, whole where this one is not
        CHECK(loader->HoldsPicture());
        host.shows = true;
        loader->StartLoadingForZoomAndRotation(3, 0, city, Point{20, 20});
        CHECK(loader->HoldsPicture());   // a zoom
        scroll(10);
        loader->FinishCell();
        CHECK(loader->HoldsPicture());
        host.piece = 0;
        piece();
        CHECK(!loader->HalfMade());   // the main thread's call is whole
        loader->Release();
        host = Host();
    }

    {   // port: the load thread's next pass is due when its sleep is over, with no step to call it; a due pass holds no picture
        host = Host();
        host.step = 0;
        host.piece = 5000;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(nullptr);
        CHECK(!loader->PiecesWaiting() && loader->MsUntilPass() < 0.0);   // no task
        loader->StartLoadingForZoomAndRotation(0, 0, SC4RectT<int>{0, 0, 59, 59}, Point{30, 30});
        CHECK(loader->PiecesWaiting() && loader->HoldsPicture() && loader->MsUntilPass() == 0.0);
        loader->ProcessBackgroundThreadToMainThreadCommunications();   // a pass and, with a clock that stands, its whole slice
        CHECK(loader->PendingCellCount() == 0 && loader->Tasks().size() == 1);
        CHECK(!loader->PiecesWaiting() && loader->MsUntilPass() == 65.536 / 4.0);   // the view waits for its models
        host.clock += 65535 / 4;
        CHECK(!loader->PiecesWaiting() && loader->MsUntilPass() > 0.0);
        host.clock += 1;
        CHECK(loader->PiecesWaiting() && loader->MsUntilPass() == 0.0 && !loader->HoldsPicture());
        loader->SuspendLoading();
        CHECK(!loader->PiecesWaiting() && loader->MsUntilPass() < 0.0);
        loader->ResumeLoading();
        host.piece = 0;   // no caller's calls are in pieces: the mod off
        CHECK(!loader->PiecesWaiting() && loader->MsUntilPass() < 0.0);
        host.cuts = true;   // asked by the main thread of a city with a simulation thread
        CHECK(loader->PiecesWaiting());
        host.cuts = false;
        host.piece = 5000;
        // a new view position starts the first slice anew; a pass that is only due still holds no picture
        loader->RefocusLoadToNewViewLocation(SC4RectT<int>{0, 0, 59, 59}, Point{10, 10});
        CHECK(loader->PiecesWaiting() && !loader->HoldsPicture());
        for (int i = 0; i < 100 && !loader->Idle(); ++i) {   // only what waits is called, the clock going by the sleeps
            if (loader->PiecesWaiting()) loader->ProcessBackgroundThreadToMainThreadCommunications();
            else host.clock += 65536;
        }
        CHECK(loader->Idle() && !loader->PiecesWaiting() && loader->MsUntilPass() < 0.0);
        loader->Release();
        host = Host();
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

    {   // the loader's filter (made at 0x0048e910, set per load at 0x0048dc24): occupants with models for the view are left out
        host = Host();
        auto* city = new sc4::cSC4OccupantManager();
        city->AddRef();
        CHECK(city->SetCitySize(1024, 1024) && city->Init());
        Box *a = new Box(81, 95), *done = new Box(81, 95), *b = new Box(81, 95), *wide = new Box(81, 111);   // wide: cells 5 and 6
        for (Box* box : {a, done, b, wide}) { box->AddRef(); CHECK(city->InsertOccupant(box, 0)); }
        done->GetPlaceableObject()->SetZoomLevelsCreatedFor(1u << 4);
        done->GetPlaceableObject()->SetRotationsCreatedFor(1u << 1);
        b->GetPlaceableObject()->SetZoomLevelsCreatedFor(1u << 4);   // the zoom alone is not enough
        sc4::g_city = city;
        sc4::cSC4ModelMaker maker;
        auto* loader = new cSC4ModelBackgroundLoader();
        loader->AddRef();
        loader->Init(&maker);
        using List = std::vector<sc4::cISC4Occupant*>;
        const auto load = [&](int rotation) {   // one whole load: who the main thread asked for models
            sc4::g_asked.clear();
            host.preloaded.clear();
            loader->StartLoadingForZoomAndRotation(4, rotation, SC4RectT<int>{0, 0, 9, 9}, Point{5, 5});
            loader->ProcessBackgroundThreadToMainThreadCommunications();
            CHECK(loader->Idle());
            return sc4::g_asked;
        };
        CHECK((load(1) == List{a, b, wide}));                  // wide is made in its first cell and not asked for in the next
        CHECK((host.preloaded == List{a, b, wide, wide}));     // the listing pass runs before any model is made
        done->asked = 0;
        CHECK(load(1).empty() && host.preloaded.empty());      // the same view again
        CHECK(done->asked == 2);   // once in each pass: the other cells of its 64 m have not asked it (AskAfterBox)
        b->GetPlaceableObject()->RemoveAll();
        CHECK((load(1) == List{b}));                           // models dropped in between: asked again
        CHECK((load(2) == List{a, done, b, wide}));            // another view: the filter is set for each load
        loader->Release();
        city->Shutdown();
        city->Release();
        for (Box* box : {a, done, b, wide}) box->Release();
    }

    if (failures == 0) std::printf("sc4_modelbackgroundloader: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
