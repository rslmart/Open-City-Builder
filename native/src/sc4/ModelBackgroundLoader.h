// cSC4ModelBackgroundLoader — the model maker's loader for a new zoom, rotation or view position (Windows 1.1.641: constructor
// 0x0048e2b0, Init 0x0048e900, Shutdown 0x0048cc90, ReadTunableValues 0x0048cf10, ExpandLoadRect 0x0048ca40,
// StartLoadingForZoomAndRotation 0x0048dae0, RefocusLoadToNewViewLocation 0x0048cb40, CancelAllLoadTasks 0x0048cd60, the load
// thread 0x0048e460 with its work on one task 0x0048dcd0 and its preload of one occupant 0x0048d630, the main thread's side
// ProcessBackgroundThreadToMainThreadCommunications 0x0048e170 with its model creation 0x0048d800).
//
// What it does: instead of making the models of every occupant of the city at once, a load task walks the cells of the load
// rectangle in a spiral from the view's focus. The load thread takes cells off the spiral (and loads the model resources of
// their occupants ahead of time); the cells it has finished wait in a list, and the main thread makes their occupants' models
// a time-limited slice at a time. The limits are response curves over the task's progress (0 = nothing loaded, 1 = the view is
// covered, 2 = twice the view): long slices while the view itself is still empty, short ones for what lies beyond it. The
// simulator is hidden-paused from the start of a load until the progress passes a threshold.
//
// The port has no load thread: the thread's slice (cells off the spiral, at the thread's pace and limits) runs on the main
// thread at the start of ProcessBackgroundThreadToMainThreadCommunications, because the occupant manager and the occupants are
// not safe to reach from another thread here. Loading resources ahead of time is the host's (PreloadOccupantModels), which can
// hand the file reading and decoding to workers.
//
// Port (built-in mod "simthread"): on the simulation thread a slice is cut into pieces of a few milliseconds
// (PieceMicroseconds), so that input and the main thread's turns get between them. The host runs the pieces left over with
// further calls (PiecesWaiting); the slice, its limits and the order of the cells stay the original's. The load thread's next pass
// is such a call too once its sleep is over (MsUntilPass says when), so the loader goes at its own rate, not at the steps'.
//
// Tunables: exemplar {0x6534284a, 0x7a4a8458, 0x0b579c20 + hardware level}, properties 0x0b579c20..0x0b579c2b.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <list>
#include <utility>
#include <vector>

#include "sc4/ModelMaker.h"
#include "sc4/SpiralIterator.h"
#include "sc4/cSC4ResponseCurve.h"

namespace sc4 {

class cSC4ZoomRotationModelChangeOccupantFilter;

// Port: the ground that a picture of the view shows, with the towers in front that reach into it: the city's cell in its middle, and half its width
// and depth in cells. The view's yaw turns it. across 0: not known.
struct PictureOutline {
    float across = 0.0f, deep = 0.0f, x = 0.0f, z = 0.0f, cosYaw = 1.0f, sinYaw = 0.0f;
    bool Holds(int cellX, int cellZ) const {
        const float dx = static_cast<float>(cellX) - x, dz = static_cast<float>(cellZ) - z;
        return std::fabs(dx * cosYaw - dz * sinYaw) <= across && std::fabs(dx * sinYaw + dz * cosYaw) <= deep;
    }
    int Rings(const SC4Point<int>& focus) const {   // around the focus, that hold all of it: near the city's edge that is not in its middle
        const float c = std::fabs(cosYaw), s = std::fabs(sinYaw);
        return static_cast<int>(std::max(across * c + deep * s + std::fabs(x - static_cast<float>(focus.x)), across * s + deep * c + std::fabs(z - static_cast<float>(focus.z)))) + 1;
    }
};

// What the loader reaches outside the model maker.
class IModelBackgroundLoaderHost {
public:
    virtual ~IModelBackgroundLoaderHost() = default;
    // SL::spVehicleManager vslot 0x34 ? 3 : SL::spRenderProperties vslot 0x1c (property 0x15)
    virtual int HardwareLevel() = 0;
    // The tunables exemplar of a hardware level through the resource manager (one reference; null when it is missing).
    virtual cISCPropertyHolder* TunablesExemplar(int level) = 0;
    // GlobalMemoryStatus as 0x0089157c reads it: megabytes, each rounded up to a multiple of 4. False: unknown.
    virtual bool PhysicalMemoryMegabytes(std::uint32_t& total, std::uint32_t& available) = 0;
    // SL::spRenderer vslot 0x2c: the view's width in pixels (1024 when there is no renderer).
    virtual std::uint32_t ViewWidth() = 0;
    virtual bool HasViewUtilities() = 0;
    // SL::spCity vslots 0x174 / 0x178: the city's size in cells.
    virtual void CitySize(int& x, int& z) = 0;
    // SL::spSimulator vslot 0x28 HiddenPause / vslot 0x34 HiddenResume.
    virtual void SimulatorHiddenPause() = 0;
    virtual void SimulatorHiddenResume() = 0;
    // The load thread's work on one occupant (0x0048d630): its model resources for the zoom and rotation are loaded ahead of
    // the main thread's model creation, unless the occupant has models for them already.
    virtual void PreloadOccupantModels(cISC4Occupant* occupant, int zoom, int rotation) = 0;
    // The preloaded resources are let go (0x0048cc30).
    virtual void ReleasePreloadedModels() = 0;
    // The clock, in microseconds.
    virtual std::uint64_t NowMicroseconds() = 0;
    // Port: the longest one call may work for, in microseconds; 0: the whole slice, as the original. And whether input or the
    // main thread waits for the city, which ends a call's work early.
    virtual std::uint64_t PieceMicroseconds() { return 0; }
    virtual bool InputWaiting() { return false; }
    // ... and whether some caller's calls are in pieces at all: a new load is then to be waited for before its first call, and pauses no simulator.
    virtual bool CutsSlices() { return PieceMicroseconds() != 0; }
    // ... and how far from its middle the view's next picture may look, in cells (cSC43DRender::PictureReach); 0: not known.
    virtual int PictureReach() { return 0; }
    virtual PictureOutline Outline() { return {}; }   // ... and which cells it shows (cSC43DRender::Outline)
    // ... and whether the picture that is shown has the city's zoom and rotation, and no old models of a turn are left to be taken away.
    virtual bool ShowsView() { return true; }
    // The model maker's side of a waiting cell: its occupants, each with a reference, their release, and one's models.
    virtual void CellOccupants(cSC4ModelMaker* owner, const int* cell, cISC4OccupantFilter* filter, std::list<cISC4Occupant*>& out);
    virtual void ReleaseCellOccupants(cSC4ModelMaker* owner, std::list<cISC4Occupant*>& list);
    virtual void LoadOccupantModels(cSC4ModelMaker* owner, cISC4Occupant* occupant, int zoom, int rotation);
};
IModelBackgroundLoaderHost* ModelBackgroundLoaderHost();
void SetModelBackgroundLoaderHost(IModelBackgroundLoaderHost* host);

class cSC4ModelBackgroundLoader final : public IModelBackgroundLoader {
public:
    cSC4ModelBackgroundLoader();
    virtual ~cSC4ModelBackgroundLoader();

    bool QueryInterface(std::uint32_t iid, void** out) override;
    std::uint32_t AddRef() override { return ++refCount_; }
    std::uint32_t Release() override;

    void Shutdown() override;
    bool Init(cSC4ModelMaker* owner) override;
    void ExpandLoadRect(SC4RectT<int>& rect, int zoom) override;
    void StartLoadingForZoomAndRotation(int zoom, int rotation, const SC4RectT<int>& rect, const SC4Point<int>& focus) override;
    void RefocusLoadToNewViewLocation(const SC4RectT<int>& rect, const SC4Point<int>& focus) override;
    void CancelAllLoadTasks() override;
    void SuspendLoading() override { suspended_ = true; }
    void ResumeLoading() override { suspended_ = false; }
    void DropSimulatorPause() override;
    bool StillComesTo(const SC4CellRect& cells) const override;
    void ProcessBackgroundThreadToMainThreadCommunications() override;

    void ReadTunableValues();
    // One pass of the load thread's loop (0x0048e460 without its sleep); returns the sleep it asks for, in microseconds.
    std::uint32_t RunLoadThreadSlice();

    // inspection
    struct Task {
        int kind = 0;        // +0x08 (0 = a load)
        int state = 0;       // +0x0c 0 new, 1 running, 2 finished
        float progress = 0;  // +0x10
        SC4RectT<int> rect{0, 0, 0, 0};   // +0x14
        SC4Point<int> focus{0, 0};        // +0x24
    };
    enum Command { kCellsReady = 0, kZoomLevelLoaded = 1, kNoTasks = 2, kPauseSimulator = 3, kResumeSimulator = 4 };
    const std::list<Task>& Tasks() const { return tasks_; }
    std::size_t PendingCellCount() const { return pendingCells_.size(); }
    float Progress() const { return progress_; }
    // The view's models are in: nothing is loading, or the load has reached the edge of the view and no cell waits.
    bool ViewCovered() const { return Idle() || (progress_ >= 1.0f && pendingCells_.empty()); }
    // Port: ... and so are those at the corners of its picture. Progress 1 is a square of cells as wide as the view; the view stands askew over the
    // cells and is longer than wide on the ground, so its corners are further out. After a turn they are bare until the load comes there: it takes
    // the picture's cells first, and those beside it, half of all in its rings, after them (NextCell).
    bool PictureCovered() const { return outline_.across > 0.0f ? !pictureWaits_ : ViewCovered(); }
    // Port: the loader's two halves in turn, without the load thread's sleeps, until the view's models are in. The frames
    // after a view change do the same work a slice per tick; a caller that must draw the view before the next tick (the
    // save's thumbnail pass, when it puts the player's view back) runs it here.
    void CoverViewNow();
    // Port: a slice in pieces is not through, or the load thread's next pass is due: another call goes on.
    bool PiecesWaiting() const { return passOpen_ || sliceOpen_ || MsUntilPass() == 0.0; }
    // ... the time until that pass, in milliseconds; 0: due; negative: none comes by the clock (a slice is in pieces, nothing loads,
    // loading is suspended, or no caller's calls are in pieces: then the game's own ticks call).
    double MsUntilPass() const {
        IModelBackgroundLoaderHost* host = ModelBackgroundLoaderHost();
        if (passOpen_ || sliceOpen_ || threadState_ != 1 || suspended_ || tasks_.empty() || !host || !host->CutsSlices()) return -1.0;
        if (nextSliceAt_ == 0) return 0.0;   // at once: no look at the clock
        const std::uint64_t now = host->NowMicroseconds();
        return nextSliceAt_ > now ? static_cast<double>(nextSliceAt_ - now) / 1000.0 : 0.0;
    }
    // ... and a picture now would show it half done: the first slice of a load, which fills the view, or a cell that is cut
    // between its objects. The picture from before stays meanwhile, as it did while the slice was one call. A pass that is only
    // due holds nothing. After a zoom the first slice holds it only until its cells cover the view (CoversPicture). A view that has only
    // moved since the load's first slice was shown (a scroll) holds nothing: the picture from before has scrolled there and shows no more.
    bool HoldsPicture() const { return !cellMade_.empty() || HoldsView(); }
    // ... and whether one that may stay for long (a dialog's) should have the rest first: there after a scroll too.
    bool HalfMade() const { return !cellMade_.empty() || FillsView(); }
    // ... before a step's picture: the rest of a cut cell, and nothing after it. A turn that is waited for comes first; then the picture stays.
    void FinishCell() {
        if (cellMade_.empty() || HoldsView()) return;
        finishing_ = true;
        ProcessBackgroundThreadToMainThreadCommunications();
        finishing_ = false;
    }
    struct PieceStats { std::uint64_t longestMicros = 0; std::uint32_t cells = 0; };   // of the calls in pieces
    PieceStats TakePieceStats() { return std::exchange(pieceStats_, {}); }
    bool SimulatorPaused() const { return simulatorPaused_; }
    bool Idle() const { return tasks_.empty() && pendingCells_.empty() && commands_.empty(); }
    int HardwareLevel() const { return hardwareLevel_; }
    std::uint32_t MaxPendingCells() const { return maxPendingCells_; }
    float PauseUntilProgress() const { return pauseUntilProgress_; }
    const std::vector<std::uint32_t>& RadiusPerZoom() const { return radiusPerZoom_; }

private:
    bool WorkOnTask(Task& task, float& budget);   // 0x0048dcd0
    bool MakeModelsForPendingCells();             // 0x0048d800
    void Communicate();                           // 0x0048e170
    bool PieceOver(std::uint64_t now) const {
        return pieceMicros_ && ((!finishing_ && now - pieceStart_ >= pieceMicros_) || ModelBackgroundLoaderHost()->InputWaiting());
    }
    bool FillsView() const { return firstSlice_ && (passOpen_ || (sliceOpen_ && !CoversPicture()) || NewLoad()); }
    bool HoldsView() const { return FillsView() && !(sliceEnded_ && ModelBackgroundLoaderHost()->ShowsView()); }
    bool CoversPicture() const;
    bool PictureTaken() const { return spiral_.state == 2 || spiral_.turns > outline_.Rings(focus_); }   // all its cells came off the spiral
    void LeadWithPicture();                       // the spiral starts
    bool NextCell(int& x, int& z, float& budget);
    void DropPieces() {
        passOpen_ = sliceOpen_ = pictureWaits_ = false;
        cellMade_.clear();
        outline_ = {};
        later_.clear();
        laterTaken_ = 0;
    }
    bool NewLoad() const {   // started, and no pass of the thread since: the next call runs one (port)
        return firstSlice_ && nextSliceAt_ == 0 && MsUntilPass() == 0.0;
    }
    void PushCommand(Command command);            // 0x0048da50

    std::uint32_t refCount_ = 0;                  // +0x08
    bool initialized_ = false;                    // +0x04
    int cityMaxX_ = 0, cityMaxZ_ = 0;             // +0x0c, +0x10
    int threadState_ = 1;                         // +0x14 (1 running, 2 suspended: no tasks)
    cSC4ModelMaker* owner_ = nullptr;             // +0x18
    bool suspended_ = false;                      // +0x28
    bool simulatorPaused_ = false;                // +0x29
    std::uint64_t sliceStart_ = 0;                // +0x30 the thread's timer
    std::uint64_t mainStart_ = 0;                 // +0x48 the main thread's timer
    std::list<Task> tasks_;                       // +0x74
    float progress_ = 0;                          // +0x78
    std::vector<int> commands_;                   // +0x7c
    bool commandsPending_ = false;                // +0x88
    int zoom_ = 0, rotation_ = 0;                 // +0x8c, +0x90
    int viewCells_ = 0;                           // +0x94 the view's width in cells
    SpiralIterator spiral_;                       // +0x98
    std::vector<SC4Point<int>> pendingCells_;     // +0xc8
    cSC4ZoomRotationModelChangeOccupantFilter* filter_ = nullptr;   // +0xec
    bool preload_ = true;                         // +0xf0
    cSC4ResponseCurve threadSliceMicros_;         // +0xf4
    cSC4ResponseCurve threadSleepMicros_;         // +0x104
    cSC4ResponseCurve mainSliceMicros_;           // +0x114
    cSC4ResponseCurve mainMinimumCells_;          // +0x124
    cSC4ResponseCurve costOccupiedCell_;          // +0x134
    cSC4ResponseCurve costEmptyCell_;             // +0x144
    cSC4ResponseCurve workPerRefill_;             // +0x154
    std::vector<std::uint32_t> radiusPerZoom_;    // +0x164 (5)
    std::vector<float> memoryFractionPerZoom_;    // +0x170 (5)
    std::uint32_t maxPendingCells_ = 1000;        // +0x17c
    float pauseUntilProgress_ = 0.7f;             // +0x180
    int hardwareLevel_ = 0;                       // +0x184
    std::uint64_t nextSliceAt_ = 0;               // the port's stand-in for the thread's sleep
    // the port's pieces; all idle while PieceMicroseconds is 0
    std::uint64_t pieceMicros_ = 0, pieceStart_ = 0;   // this call's
    bool finishing_ = false;                      // FinishCell
    bool whole_ = false;                          // CoverViewNow
    bool passOpen_ = false, sliceOpen_ = false;   // the thread's pass, the main thread's slice: cut, to be gone on with
    bool firstSlice_ = true;                      // no slice of this load has ended since it began or its view moved
    bool sliceEnded_ = false;                     // one has since it began
    bool zoomed_ = false;                         // this load is for a zoom, and the old zoom's models stand around the view
    bool turned_ = true;                          // no models of an older zoom stand where this load has not come to: there was a turn, and no load has ended since
    PictureOutline outline_;                      // after a turn, at the two farthest zooms: what the load takes first. (It stays: a kept picture is for one look, and stands for no other)
    bool pictureWaits_ = false;                   // ... and is not through with
    std::vector<SC4Point<int>> later_;            // the cells it passed by for that, in the spiral's order
    std::size_t laterTaken_ = 0;                  // ... so many of them were taken since
    SC4Point<int> focus_{0, 0};                   // this load's
    std::uint64_t passSpent_ = 0, sliceSpent_ = 0;   // their time so far
    std::size_t sliceDone_ = 0;                   // the slice's cells so far
    std::vector<const cISC4Occupant*> cellMade_;  // of a cut cell, those that have their models (compared only)
    PieceStats pieceStats_;
};

}  // namespace sc4
