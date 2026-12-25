// Which pictures of the city there are (built-in mod "simthread", port), for what a picture names by number only: its textures. One that
// is given back while picture n is the last one begun may be named by the pictures up to n, so it stays until a later one is taken.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

#include "platform/CityLock.h"

namespace platform {

struct PictureCounts {
    static constexpr std::uint64_t kNone = ~std::uint64_t{0};
    std::atomic<std::uint64_t> begun{0};      // written with the city lock held
    std::atomic<std::uint64_t> taken{kNone};  // the main thread's: the picture that is kept; none
};
inline PictureCounts& Pictures() {
    static PictureCounts counts;
    return counts;
}
inline void PictureBegins() { ++Pictures().begun; }   // before anything of it is read
// The main thread, when no older one is drawn again. One picture at a time is on its way, so the last one begun is this one.
inline void PictureTaken(bool kept) { Pictures().taken = kept ? Pictures().begun.load() : PictureCounts::kNone; }

// The main thread's: how often it drew the windows. A window that posts itself a message a frame (the photo's frame, the animation recorder)
// is due once a drawn frame: without the city, posted messages go more than once in one.
inline std::uint64_t g_windowsDrawn = 0;
inline bool DrawnSince(std::uint64_t& last) { return !CityHasSteps() || std::exchange(last, g_windowsDrawn) != g_windowsDrawn; }

}  // namespace platform
