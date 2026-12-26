// The copying of a picture's data out of the city on several threads (built-in mod "simthread", port): the ground's overlays
// (sc4/GroundScene.h) and the moving models (sc4/MoverScene.h); and a new view's grid (cSC43DRender::ReorderQuadGrid) and
// ground textures (cSTETerrain::DecideSurfaceCover).
//
// The caller holds the city lock and waits for the pass, so the city stands still: the threads may read live objects, against
// ParallelFor's rule, but write only their own items' places and take no reference. What has an order or is shared (references, handles,
// the stream to the drawing, a label's texture) the caller does afterwards, item by item; so the result is the same with any number of
// threads. A save may be compressed on the pool at the same moment: each caller does its own parts that no thread has begun, and waits for
// its own only (jobs/ParallelRunner.cpp).
//
// With fewer than three workers (a machine with up to four cores: the main thread and the driver need theirs) the caller does it alone.
#pragma once

#include <cstddef>

#include "jobs/ParallelFor.h"

namespace sc4 {

inline std::size_t stepCopyPart = 512;   // items a part, a tenth of a millisecond or two; the tests use less

template <class Fn>   // fn(begin, end)
void CopyInParts(std::size_t count, Fn&& fn, std::size_t part = stepCopyPart) {
    if (jobs::ParallelWidth() < 3) return fn(std::size_t{0}, count);
    jobs::ParallelFor(count, part, [&](std::size_t begin, std::size_t end, std::size_t) { fn(begin, end); });
}

}  // namespace sc4
