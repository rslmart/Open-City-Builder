// Painting the windows: what a paint shows comes from the windows' own state and the drawing's copies, not from the city (OCB-P5).
#pragma once
#include <utility>

namespace platform {

inline thread_local bool tPainting = false;
inline bool Painting() { return tPainting; }
// WinMgr::Plot paints; the frames of a dialog that a paint opened, and city work done inside a paint, do not.
class PaintScope {
public:
    explicit PaintScope(bool painting) : outer_(std::exchange(tPainting, painting)) {}
    ~PaintScope() { tPainting = outer_; }
    PaintScope(const PaintScope&) = delete;
    PaintScope& operator=(const PaintScope&) = delete;

private:
    bool outer_;
};

}  // namespace platform
