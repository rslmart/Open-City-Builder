#include "sc4/ModelBackgroundLoader.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "platform/PerfLog.h"
#include "sc4/OccupantFilters4.h"
#include "sc4/OccupantManager.h"
#include "sc4/SCPropertyHelp.h"

namespace sc4 {

namespace {
IModelBackgroundLoaderHost* g_host = nullptr;

// The view's width in cells per pixel of its width, by zoom (0x0048dbdd: 0x3e2a0000, 0x3db60000, 0x3d380000, 0x3ca00000,
// 0x3c200000).
constexpr float kCellsPerPixel[5] = {0.166015625f, 0.0888671875f, 0.044921875f, 0.01953125f, 0.009765625f};
constexpr float kSleepNoTasksMicros = 1000000.0f;   // 0x00a867ac
constexpr float kSleepLongestMicros = 5000000.0f;   // 0x00a8ed6c

// A response curve that answers `value` for every input (the defaults: two points, at 0 and at 2).
void SetFlat(cSC4ResponseCurve& curve, float value) {
    const float points[4] = {0.0f, value, 2.0f, value};
    curve.SetResponseCurveData(points, 4);
}

int ClampZoom(int zoom) { return zoom < 0 ? 0 : (zoom > 4 ? 4 : zoom); }
}  // namespace

IModelBackgroundLoaderHost* ModelBackgroundLoaderHost() { return g_host; }
void SetModelBackgroundLoaderHost(IModelBackgroundLoaderHost* host) { g_host = host; }

void IModelBackgroundLoaderHost::CellOccupants(cSC4ModelMaker* owner, const int* cell, cISC4OccupantFilter* filter, OccupantList& out) {
    if (cISC4OccupantManager* occupants = owner ? owner->OccupantManager() : nullptr) occupants->GetOccupantsByStandardCityCells(out, cell, cell, filter, 0xffffffffu);
}
void IModelBackgroundLoaderHost::ReleaseCellOccupants(cSC4ModelMaker* owner, OccupantList& list) { owner->OccupantManager()->ReleaseOccupantList(list); }
void IModelBackgroundLoaderHost::LoadOccupantModels(cSC4ModelMaker* owner, cISC4Occupant* occupant, int zoom, int rotation) {
    owner->LoadOccupantModelsForZoomAndRotation(occupant, zoom, rotation);
}

// ---- construction (0x0048e2b0) ------------------------------------------------------------------------------------------------

cSC4ModelBackgroundLoader::cSC4ModelBackgroundLoader() {
    spiral_ = SpiralIterator::Unbounded();
    radiusPerZoom_.assign(5, 0);
    memoryFractionPerZoom_.assign(5, 0.0f);
    pendingCells_.reserve(100);
}

cSC4ModelBackgroundLoader::~cSC4ModelBackgroundLoader() {
    if (initialized_) Shutdown();
}

bool cSC4ModelBackgroundLoader::QueryInterface(std::uint32_t iid, void** out) {   // 0x0048c940: only interface 1
    if (iid != 1) return false;
    *out = static_cast<cIGZUnknown*>(this);
    AddRef();
    return true;
}

std::uint32_t cSC4ModelBackgroundLoader::Release() {   // 0x0048c920
    if (refCount_ < 2) {
        delete this;
        return 0;
    }
    return --refCount_;
}

// ---- Init (0x0048e900) / Shutdown (0x0048cc90) --------------------------------------------------------------------------------

bool cSC4ModelBackgroundLoader::Init(cSC4ModelMaker* owner) {
    if (initialized_) return true;
    hardwareLevel_ = g_host ? g_host->HardwareLevel() : 0;
    ReadTunableValues();
    owner_ = owner;
    if (owner_) owner_->AddRef();
    // its zoom / rotation filter (0x00496790): a load's cell queries leave out the occupants whose models are made for the view
    filter_ = new cSC4ZoomRotationModelChangeOccupantFilter();
    filter_->AddRef();
    int sizeX = 1, sizeZ = 1;
    if (g_host) g_host->CitySize(sizeX, sizeZ);
    cityMaxX_ = sizeX - 1;
    cityMaxZ_ = sizeZ - 1;
    threadState_ = 1;
    nextSliceAt_ = 0;
    initialized_ = true;
    return true;
}

void cSC4ModelBackgroundLoader::Shutdown() {
    if (!initialized_) return;
    initialized_ = false;
    if (simulatorPaused_) {
        if (g_host) g_host->SimulatorHiddenResume();
        simulatorPaused_ = false;
    }
    if (g_host) g_host->ReleasePreloadedModels();
    tasks_.clear();
    pendingCells_.clear();
    DropPieces();
    commands_.clear();
    commandsPending_ = false;
    if (filter_) {
        filter_->Release();
        filter_ = nullptr;
    }
    if (owner_) {
        cSC4ModelMaker* owner = owner_;
        owner_ = nullptr;
        owner->Release();
    }
}

// ---- tunables (0x0048cf10) ----------------------------------------------------------------------------------------------------

void cSC4ModelBackgroundLoader::ReadTunableValues() {
    preload_ = true;
    SetFlat(threadSliceMicros_, 16384.0f);
    SetFlat(threadSleepMicros_, 65536.0f);
    SetFlat(mainSliceMicros_, 400000.0f);
    SetFlat(mainMinimumCells_, 100.0f);
    SetFlat(costOccupiedCell_, 1.0f);
    SetFlat(costEmptyCell_, 0.1f);
    SetFlat(workPerRefill_, 8.0f);
    radiusPerZoom_ = {8, 8, 6, 6, 4};
    memoryFractionPerZoom_ = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    maxPendingCells_ = 1000;
    pauseUntilProgress_ = 0.7f;
    cISCPropertyHolder* exemplar = g_host ? g_host->TunablesExemplar(hardwareLevel_) : nullptr;
    if (!exemplar) return;
    cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c20, preload_);
    cSC4ResponseCurve* const curves[7] = {&threadSliceMicros_, &threadSleepMicros_, &mainSliceMicros_, &mainMinimumCells_,
                                          &costOccupiedCell_,  &costEmptyCell_,     &workPerRefill_};
    for (std::uint32_t i = 0; i < 7; ++i) {
        std::vector<float> values;
        if (exemplar->HasProperty(0x0b579c21 + i) && cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c21 + i, values) && !values.empty())
            curves[i]->SetResponseCurveData(values.data(), values.size());
    }
    std::vector<std::uint32_t> radius;
    if (cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c28, radius) && radius.size() >= 5) radiusPerZoom_ = radius;
    std::vector<float> fractions;
    if (cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c29, fractions) && fractions.size() >= 5) memoryFractionPerZoom_ = fractions;
    cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c2a, maxPendingCells_);
    cSCPropertyHelp::GetPropertyValue(exemplar, 0x0b579c2b, pauseUntilProgress_);
    if (pauseUntilProgress_ < 0.0f) pauseUntilProgress_ = 0.0f;
    exemplar->Release();
}

// ---- the load rectangle (0x0048ca40) ------------------------------------------------------------------------------------------

// The rectangle grows by the zoom's radius, or by the free physical memory (megabytes) times the zoom's fraction when that
// is more: a machine with memory to spare loads further around the view.
void cSC4ModelBackgroundLoader::ExpandLoadRect(SC4RectT<int>& rect, int zoom) {
    const int index = ClampZoom(zoom);
    std::uint32_t radius = 0;
    std::uint32_t total = 0, available = 0;
    if (g_host && g_host->PhysicalMemoryMegabytes(total, available))
        radius = static_cast<std::uint32_t>(static_cast<float>(available) * memoryFractionPerZoom_[static_cast<std::size_t>(index)]);   // _ftol2: truncated
    const std::uint32_t minimum = radiusPerZoom_[static_cast<std::size_t>(index)];
    if (radius < minimum) radius = minimum;
    rect.x0 -= static_cast<int>(radius);
    rect.z0 -= static_cast<int>(radius);
    rect.x1 += static_cast<int>(radius);
    rect.z1 += static_cast<int>(radius);
}

// ---- tasks ----------------------------------------------------------------------------------------------------------------------

void cSC4ModelBackgroundLoader::PushCommand(Command command) {
    commands_.push_back(command);
    commandsPending_ = true;
}

// 0x0048dae0: one task replaces whatever was loading.
void cSC4ModelBackgroundLoader::StartLoadingForZoomAndRotation(int zoom, int rotation, const SC4RectT<int>& rect, const SC4Point<int>& focus) {
    const int level = g_host ? g_host->HardwareLevel() : 0;
    if (hardwareLevel_ != level) {
        hardwareLevel_ = level;
        ReadTunableValues();
    }
    turned_ = rotation != rotation_ || (turned_ && !Idle());
    tasks_.clear();
    progress_ = 0.0f;
    if (g_host) g_host->ReleasePreloadedModels();
    pendingCells_.clear();
    DropPieces();
    zoomed_ = zoom != zoom_ && rotation == rotation_ && (!firstSlice_ || zoomed_);
    firstSlice_ = true;
    sliceEnded_ = false;
    focus_ = focus;
    zoom_ = zoom;
    rotation_ = rotation;
    if (filter_) filter_->SetZoomAndRotation(zoom, rotation);   // 0x0048dc24
    const std::uint32_t width = g_host ? g_host->ViewWidth() : 0x400;
    viewCells_ = static_cast<int>(std::lround(static_cast<float>(width) * kCellsPerPixel[ClampZoom(zoom)]));
    if (!g_host || !g_host->HasViewUtilities()) return;
    Task task;
    task.rect = rect;
    task.focus = focus;
    tasks_.push_back(task);
    if (!g_host->CutsSlices()) PushCommand(kPauseSimulator);   // port: a load in pieces (built-in mod "simthread") leaves the city running
    if (threadState_ == 2) threadState_ = 1;   // the thread is resumed
    nextSliceAt_ = 0;                          // and runs at once
    platform::PerfNote("model loader: load for zoom %d rotation %d, cells (%d,%d)-(%d,%d) from (%d,%d), view %d cells", zoom, rotation, rect.x0, rect.z0,
                       rect.x1, rect.z1, focus.x, focus.z, viewCells_);
}

// 0x0048cb40: the first load task gets the new rectangle and focus and starts its spiral again.
void cSC4ModelBackgroundLoader::RefocusLoadToNewViewLocation(const SC4RectT<int>& rect, const SC4Point<int>& focus) {
    platform::PerfNote("model loader: refocus to (%d,%d)", focus.x, focus.z);
    for (Task& task : tasks_) {
        if (task.kind != 0) continue;
        task.progress = 0.0f;
        task.focus = focus;
        task.rect = rect;
        if (!cellMade_.empty() && !HoldsView()) {   // port: the spiral starts again, so a cut cell in view has its rest first
            finishing_ = true;
            pieceStart_ = mainStart_ = g_host->NowMicroseconds();
            MakeModelsForPendingCells();
            finishing_ = false;
        }
        if (!cellMade_.empty()) {   // still cut: the new place's first slice comes at once and holds the picture
            sliceEnded_ = false;
            nextSliceAt_ = 0;
        }
        pendingCells_.clear();
        DropPieces();
        firstSlice_ = true;
        focus_ = focus;
        spiral_.SetClipRect(rect.x0, rect.z0, rect.x1, rect.z1);
        spiral_.Reset(focus.x, focus.z);
        LeadWithPicture();
        return;
    }
}

// Port: a slice in pieces, after a zoom: its cells are the spiral's rings over all that a picture of the view as it is now may show. The view
// may stand up to four cells from the load's focus (the model maker's UpdateFocusOfBackgroundLoad), and one is for the rounding. Asked anew
// each time: the wheel's magnification comes after the load it starts, and may change while it runs.
// Beyond them the old zoom's models still stand, so a tower whose top comes into view from below is there. After a turn nothing stands,
// and in a new place perhaps nothing: there the whole slice, some 35 cells each way, holds the picture.
bool cSC4ModelBackgroundLoader::CoversPicture() const {
    const int view = zoomed_ && g_host ? g_host->PictureReach() : 0, reach = view + 4 + 1;
    if (view <= 0) return false;
    const int across = std::min(spiral_.maxX, focus_.x + reach) - std::max(spiral_.minX, focus_.x - reach) + 1;   // the spiral leaves out what is not in the load
    const int down = std::min(spiral_.maxZ, focus_.z + reach) - std::max(spiral_.minZ, focus_.z - reach) + 1;
    return static_cast<std::size_t>(std::max(across, 0)) * static_cast<std::size_t>(std::max(down, 0)) <= sliceDone_;
}

// Not for a nearer view: its first slice is shown at once, and holds what the picture may be scrolled to.
void cSC4ModelBackgroundLoader::LeadWithPicture() {
    outline_ = turned_ && pieceMicros_ && zoom_ <= 1 ? g_host->Outline() : PictureOutline{};
    pictureWaits_ = outline_.across > 0.0f;
    later_.clear();
    laterTaken_ = 0;
}

// The next cell for the main thread. False: none is left, the budget is spent, or (pictureWaits_) the rest waits until the picture's have their models.
bool cSC4ModelBackgroundLoader::NextCell(int& x, int& z, float& budget) {
    constexpr float kPassedBy = 0.01f;   // a tenth of an empty cell, which is asked for its occupants
    while (pictureWaits_) {
        if (PictureTaken()) {
            if (!pendingCells_.empty()) return false;
            pictureWaits_ = false;
        } else if (spiral_.GetNext(x, z)) {
            if (outline_.Holds(x, z)) return true;
            later_.push_back(SC4Point<int>{x, z});
            if ((budget -= kPassedBy) <= 0.0f) return false;
        }
    }
    if (laterTaken_ == later_.size()) return spiral_.GetNext(x, z);
    x = later_[laterTaken_].x;
    z = later_[laterTaken_++].z;
    return true;
}

// Port (built-in mod "viewmovesim"): StartLoadingForZoomAndRotation queued a hidden pause of the simulator for the load;
// it goes, so the city keeps running while a moving view's buildings load. The previous load's resume, if still queued,
// stays.
void cSC4ModelBackgroundLoader::DropSimulatorPause() {
    commands_.erase(std::remove(commands_.begin(), commands_.end(), kPauseSimulator), commands_.end());
    commandsPending_ = !commands_.empty();
}

// Port: the spiral hands out rings around the focus, so a cell further out than the ring it is on is still to come. The margin of one
// covers the step from ring to ring. The middle cell must be one of the load's own.
bool cSC4ModelBackgroundLoader::StillComesTo(const SC4CellRect& cells) const {
    if (tasks_.empty() || suspended_ || tasks_.front().kind != 0) return false;
    const Task& task = tasks_.front();
    const int x = (cells.x0 + cells.x1) >> 1, z = (cells.z0 + cells.z1) >> 1;
    if (x < task.rect.x0 || x > task.rect.x1 || z < task.rect.z0 || z > task.rect.z1) return false;
    if (task.focus.x < task.rect.x0 || task.focus.x > task.rect.x1 || task.focus.z < task.rect.z0 || task.focus.z > task.rect.z1) return false;
    const int ring = task.state == 0 ? 0 : std::max(std::abs(spiral_.x - task.focus.x), std::abs(spiral_.z - task.focus.z));
    const int outX = std::max({cells.x0 - task.focus.x, task.focus.x - cells.x1, 0});
    const int outZ = std::max({cells.z0 - task.focus.z, task.focus.z - cells.z1, 0});
    const auto passed = [&](const SC4Point<int>& cell) { return std::max(std::abs(cell.x - task.focus.x), std::abs(cell.z - task.focus.z)); };
    return std::max(outX, outZ) > (laterTaken_ < later_.size() && !outline_.Holds(x, z) ? passed(later_[laterTaken_]) : ring) + 1;
}

void cSC4ModelBackgroundLoader::CancelAllLoadTasks() {   // 0x0048cd60
    tasks_.clear();
    pendingCells_.clear();
    DropPieces();
    firstSlice_ = true;   // port: whole-city loads follow, maybe in other rotations: what stands afterwards is not known
    zoomed_ = sliceEnded_ = false;
    if (g_host) g_host->ReleasePreloadedModels();
}

// ---- the load thread (0x0048e460, one pass of its loop) ---------------------------------------------------------------------

std::uint32_t cSC4ModelBackgroundLoader::RunLoadThreadSlice() {
    sliceStart_ = g_host ? g_host->NowMicroseconds() : 0;
    if (!passOpen_) passSpent_ = 0;
    passOpen_ = false;
    float budget = workPerRefill_.GetOutputValue(0.0f);
    bool more = true;
    // port: a far view is not shown before its models are in; the thread slept most of that time, and past the view's width it did little between
    const auto hurries = [&] { return pieceMicros_ && zoom_ <= 1 && (progress_ < 1.0f || (pictureWaits_ && !g_host->ShowsView())); };
    while (!tasks_.empty()) {
        if (suspended_ || !more) break;
        Task& task = tasks_.front();
        if (budget <= 0.0f) {
            const float limit = threadSliceMicros_.GetOutputValue(hurries() ? std::min(task.progress, 1.0f) : task.progress);
            const std::uint64_t at = g_host ? g_host->NowMicroseconds() : 0;
            const std::uint64_t elapsed = passSpent_ + (at - sliceStart_);
            if (limit <= static_cast<float>(elapsed)) break;
            if (PieceOver(at)) {
                passOpen_ = true;
                passSpent_ = elapsed;
                break;
            }
            budget = workPerRefill_.GetOutputValue(task.progress);
        }
        if (task.kind == 0) {
            if (task.state == 0) {   // the spiral starts over the task's rectangle at its focus
                spiral_.SetClipRect(task.rect.x0, task.rect.z0, task.rect.x1, task.rect.z1);
                spiral_.Reset(task.focus.x, task.focus.z);
                LeadWithPicture();
                task.state = 1;
            }
            more = WorkOnTask(task, budget);
            // the spiral's reach less the cells still waiting, against the view's width
            const int reach = spiral_.turns * 2;
            const int loaded = reach * reach - static_cast<int>(pendingCells_.size() + (later_.size() - laterTaken_));
            const int side = loaded > 0 ? static_cast<int>(std::lround(std::sqrt(static_cast<float>(loaded)))) : 0;
            task.progress = static_cast<float>(side) / static_cast<float>(viewCells_ + 1);
            progress_ = task.progress;
        } else if (task.kind == 1) {
            progress_ = 0.0f;
        }
        if (task.state == 2) tasks_.pop_front();
    }
    if (passOpen_) return 0;   // gone on with at the next call
    if (tasks_.empty()) PushCommand(kNoTasks);
    if (simulatorPaused_ && pauseUntilProgress_ < progress_) PushCommand(kResumeSimulator);
    float sleep = kSleepNoTasksMicros;
    if (!tasks_.empty()) {
        sleep = threadSleepMicros_.GetOutputValue(tasks_.front().progress);
        if (sleep > kSleepLongestMicros) sleep = kSleepLongestMicros;
        if (hurries()) sleep *= 0.25f;
    }
    return static_cast<std::uint32_t>(std::lround(sleep));
}

// 0x0048dcd0: cells come off the spiral until the budget is spent or enough cells wait for the main thread. A cell with
// occupants costs more than an empty one. False: the waiting list is full.
bool cSC4ModelBackgroundLoader::WorkOnTask(Task& task, float& budget) {
    bool took = false, finished = false, waits = false;
    cISC4OccupantManager* occupants = owner_ ? owner_->OccupantManager() : nullptr;
    while (0.0f < budget) {
        if (maxPendingCells_ <= pendingCells_.size()) break;
        int x = 0, z = 0;
        if (!NextCell(x, z, budget)) {
            if (budget <= 0.0f) break;
            if ((waits = pictureWaits_)) break;
            task.state = 2;
            finished = true;
            break;
        }
        if (preload_) {
            OccupantList list;
            const int cell[2] = {x, z};
            if (occupants) occupants->GetOccupantsByStandardCityCells(list, cell, cell, filter_, 0xffffffffu);
            if (list.empty()) {
                budget -= costEmptyCell_.GetOutputValue(task.progress);
            } else {
                for (cISC4Occupant* occupant : list)
                    if (g_host) g_host->PreloadOccupantModels(occupant, zoom_, rotation_);
                occupants->ReleaseOccupantList(list);
                budget -= costOccupiedCell_.GetOutputValue(task.progress);
            }
        }
        pendingCells_.push_back(SC4Point<int>{x, z});
        took = true;
    }
    budget = -1.0f;
    if (took) PushCommand(kCellsReady);
    if (finished) {
        PushCommand(kZoomLevelLoaded);
        PushCommand(kResumeSimulator);
    }
    return !waits && pendingCells_.size() < maxPendingCells_;
}

// ---- the main thread (0x0048e170) ---------------------------------------------------------------------------------------------

namespace { double gThreadMicros = 0, gModelMicros = 0; int gCalls = 0, gSlices = 0; }   // debug (SC4_PERFLOG): time in the two halves of the load

void cSC4ModelBackgroundLoader::ProcessBackgroundThreadToMainThreadCommunications() {
    if (!initialized_) return;
    pieceMicros_ = g_host && !whole_ ? g_host->PieceMicroseconds() : 0;
    if (!pieceMicros_) passOpen_ = sliceOpen_ = false;   // a whole call finishes what pieces left
    Communicate();
    if (pieceMicros_) pieceStats_.longestMicros = std::max(pieceStats_.longestMicros, g_host->NowMicroseconds() - pieceStart_);
}

void cSC4ModelBackgroundLoader::Communicate() {
    ++gCalls;
    // the port's load thread: one pass of its loop when its sleep is over and it is not suspended for want of tasks
    const std::uint64_t now = g_host ? g_host->NowMicroseconds() : 0;
    pieceStart_ = now;
    if (platform::PerfLogOn() && !tasks_.empty()) {   // the load's state once a second while it runs
        static std::uint64_t lastNote = 0;
        if (now - lastNote >= 1000000u) {
            lastNote = now;
            const Task& task = tasks_.front();
            platform::PerfNote("model loader: running, task kind %d state %d progress %.2f, %zu cells waiting, thread %d suspended %d, spiral turns %d, "
                               "%zu commands queued, sim paused %d; last second: thread slices %.1f ms, model slices %.1f ms",
                               task.kind, task.state, double(task.progress), pendingCells_.size(), threadState_, int(suspended_), spiral_.turns,
                               commands_.size(), int(simulatorPaused_), gThreadMicros / 1000.0, gModelMicros / 1000.0);
            platform::PerfNote("model loader: curves at progress %.2f: main slice %.0f us, minimum cells %.0f, thread slice %.0f us, thread sleep %.0f us, "
                               "work per refill %.1f, occupied cell %.2f, empty %.2f; max waiting %u, resume past %.2f; %d calls, %d slices",
                               double(task.progress), double(mainSliceMicros_.GetOutputValue(task.progress)),
                               double(mainMinimumCells_.GetOutputValue(task.progress)), double(threadSliceMicros_.GetOutputValue(task.progress)),
                               double(threadSleepMicros_.GetOutputValue(task.progress)), double(workPerRefill_.GetOutputValue(task.progress)),
                               double(costOccupiedCell_.GetOutputValue(task.progress)), double(costEmptyCell_.GetOutputValue(task.progress)),
                               unsigned(maxPendingCells_), double(pauseUntilProgress_), gCalls, gSlices);
            gCalls = gSlices = 0;
            gThreadMicros = gModelMicros = 0;
        }
    }
    if (threadState_ == 1 && !sliceOpen_ && nextSliceAt_ <= now) {   // no pass while a slice is in pieces
        const std::uint64_t t0 = g_host ? g_host->NowMicroseconds() : 0;
        const std::uint32_t sleep = RunLoadThreadSlice();
        if (g_host) gThreadMicros += double(g_host->NowMicroseconds() - t0);
        nextSliceAt_ = passOpen_ ? 0 : (g_host ? g_host->NowMicroseconds() : now) + sleep;
    }
    // (the cells of a cut pass wait until it is through)
    if (passOpen_ || !commandsPending_) return;
    mainStart_ = g_host ? g_host->NowMicroseconds() : 0;
    for (std::size_t i = 0; i < commands_.size(); ++i) {
        switch (commands_[i]) {
            case kCellsReady:
                // the cells that could not be finished in this slice keep the commands for the next call
                if (!pendingCells_.empty()) {
                    const std::uint64_t t0 = g_host ? g_host->NowMicroseconds() : 0;
                    ++gSlices;
                    const bool all = MakeModelsForPendingCells();
                    if (g_host) gModelMicros += double(g_host->NowMicroseconds() - t0);
                    if (!all) return;
                }
                break;
            case kZoomLevelLoaded:
                if (owner_) owner_->LoadForZoomLevelCompleted(zoom_);
                platform::PerfNote("model loader: zoom %d rotation %d loaded", zoom_, rotation_);
                break;
            case kNoTasks:
                if (tasks_.empty() && threadState_ != 2) threadState_ = 2;
                break;
            case kPauseSimulator:
                if (!simulatorPaused_) {
                    if (g_host) g_host->SimulatorHiddenPause();
                    simulatorPaused_ = true;
                }
                break;
            case kResumeSimulator:
                if (simulatorPaused_) {
                    if (g_host) g_host->SimulatorHiddenResume();
                    simulatorPaused_ = false;
                }
                break;
            default:
                break;
        }
    }
    commands_.clear();
    commandsPending_ = false;
    sliceOpen_ = false;
}

void cSC4ModelBackgroundLoader::CoverViewNow() {
    whole_ = true;
    // each turn queues a slice of cells and makes their models; a view is a few thousand cells at most
    for (int turn = 0; turn < 0x10000 && !ViewCovered(); ++turn) {
        const float progress = progress_;
        const std::size_t waiting = pendingCells_.size(), tasks = tasks_.size();
        nextSliceAt_ = 0;
        ProcessBackgroundThreadToMainThreadCommunications();
        // a turn that moved nothing (loading is suspended): the frames' ticks take over
        if (progress == progress_ && waiting == pendingCells_.size() && tasks == tasks_.size() && !commandsPending_) break;
    }
    whole_ = false;
}

// 0x0048d800: the models of the waiting cells' occupants, cell by cell. After the minimum number of cells the slice ends
// when its time is up; both limits follow the first task's progress. True: no cell is left waiting. In pieces (port) a call
// also ends when its piece is over, and the slice's cells and time add up over its calls.
bool cSC4ModelBackgroundLoader::MakeModelsForPendingCells() {
    if (pieceMicros_ && !sliceOpen_) {
        sliceOpen_ = true;
        sliceSpent_ = 0;
        sliceDone_ = 0;
    }
    std::size_t done = 0;
    while (done < pendingCells_.size()) {
        const SC4Point<int> point = pendingCells_[done];
        OccupantList list;
        const int cell[2] = {point.x, point.z};
        if (g_host) g_host->CellOccupants(owner_, cell, filter_, list);
        bool made = false, cut = false;
        if (!list.empty()) {
            for (cISC4Occupant* occupant : list) {
                if (std::find(cellMade_.begin(), cellMade_.end(), occupant) != cellMade_.end()) continue;
                // a cell that alone takes longer than a piece is cut between two of its objects
                if (made && PieceOver(g_host->NowMicroseconds())) {
                    cut = true;
                    break;
                }
                g_host->LoadOccupantModels(owner_, occupant, zoom_, rotation_);
                if (pieceMicros_) {
                    cellMade_.push_back(occupant);
                    made = true;
                }
            }
            g_host->ReleaseCellOccupants(owner_, list);
        }
        if (cut) break;
        cellMade_.clear();
        ++done;
        const float progress = tasks_.empty() ? 0.0f : tasks_.front().progress;
        const float limit = mainSliceMicros_.GetOutputValue(progress);
        const float minimum = mainMinimumCells_.GetOutputValue(progress);
        if (pieceMicros_) {
            const std::uint64_t at = g_host->NowMicroseconds();
            if (minimum < static_cast<float>(sliceDone_ + done) && limit < static_cast<float>(sliceSpent_ + (at - mainStart_))) {
                sliceOpen_ = false;
                break;
            }
            if (finishing_ || PieceOver(at)) break;
        } else if (minimum < static_cast<float>(done)) {
            const std::uint64_t elapsed = (g_host ? g_host->NowMicroseconds() : 0) - mainStart_;
            if (limit < static_cast<float>(elapsed)) break;
        }
    }
    pendingCells_.erase(pendingCells_.begin(), pendingCells_.begin() + static_cast<std::ptrdiff_t>(done));
    if (pieceMicros_) {
        sliceDone_ += done;
        sliceSpent_ += g_host->NowMicroseconds() - mainStart_;
        pieceStats_.cells += static_cast<std::uint32_t>(done);
        if (pendingCells_.empty()) sliceOpen_ = false;
    }
    if (pictureWaits_ && pendingCells_.empty() && PictureTaken()) pictureWaits_ = false;
    if (!sliceOpen_) firstSlice_ = false, sliceEnded_ = true;
    return pendingCells_.empty();
}

}  // namespace sc4
