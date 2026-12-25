// When a cached texture of the models, networks and lots goes (app/TextureRelease.h). The original counts the
// bindings: the last release deletes the texture (Windows 0x008090e0 -> 0x0080a4d0), a network texture is released by the first draw in
// another zoom (0x0061c5f0), and a free pool of 2 to 8 MB softens it (texBindMaxFree). Port: the rule of the unused models takes the
// pool's place. A pass goes over the caches when the application says that what is unused may go (message 0xba44eb51, cSC4App::OnIdle:
// after 30 s without input, then every 5 s, and every 300 s at the latest), so that a zoom or a turn and back loads nothing again.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <utility>

namespace native {

struct TextureHold {
    static constexpr int kByUses = -1;
    // Material layers of model resources, lot cells, shadows, the texture this is the lit twin of. Counted up by the city's owner; a model
    // resource that goes counts down on the main thread, without the city (cGZPersistResourceManager.cpp, ReleaseOnMainSide): the count
    // is the last thing of it that it touches, as the pass may erase it at once on the simulation thread.
    std::atomic<int> uses = 0;
    int zoom = kByUses;    // a network texture: the view's zoom when it was last looked up; it stays while that is the zoom
    bool pinned = false;   // its number was given away: it stays for the process
    bool used = true;      // since the last pass: it was looked up, or the pass found it in use

    // Once a pass. named: by a record of the drawing. True: unused now, and since the pass before.
    bool Gone(bool named, int viewZoom) {
        const bool inUse = pinned || uses > 0 || named || (zoom != kByUses && zoom == viewZoom);
        const bool before = std::exchange(used, inUse);
        return !inUse && !before;
    }
};

// The part of a pass for one picture: some 2 ms, and no more textures than a later picture can delete in that time (with the
// simulation thread the driver deletes them then: platform/PictureCount.h).
class TexturePiece {
public:
    explicit TexturePiece(double ms = 2.0, std::size_t textures = 32) : ms_(ms), most_(textures) {}
    // Before each entry of a cache; the first is always taken.
    bool Over() { return std::exchange(begun_, true) && (taken_ >= most_ || Ms() >= ms_); }
    void Took(std::size_t textures) { taken_ += textures; }
    double Ms() const { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count(); }

private:
    double ms_;
    std::size_t most_, taken_ = 0;
    bool begun_ = false;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

// A pass: its parts one after the other, each in as many pieces as it takes.
struct TexturePass {
    // What the drawing gave back (it names textures too), the caches of models and networks, the drawing's ground textures of other
    // zooms, the cache of the lots.
    enum Part { kRecords, kModels, kCells, kLots, kParts };
    int part = kParts;             // under way; kParts: none
    double longest[kParts] = {};   // piece of each, ms
    // The part's next piece, if it is its turn. sweep() goes on until it is done (true) or the piece is over.
    template <class Sweep>
    void Go(Part which, const TexturePiece& piece, Sweep&& sweep) {
        if (part != which) return;
        const double begin = piece.Ms();
        if (sweep()) ++part;
        longest[which] = std::max(longest[which], piece.Ms() - begin);
    }
};

// Goes over a cache of the pointers to what it holds, from the key `at` on, and erases what gone(key, value) lets go.
// False: the piece is over and `at` is the next one's start. True: the end is reached.
template <class Map, class Gone>
bool SweepTextures(Map& cache, typename Map::key_type& at, TexturePiece& piece, Gone&& gone) {
    for (auto next = cache.lower_bound(at); next != cache.end();) {
        if (piece.Over()) {
            at = next->first;
            return false;
        }
        next = gone(next->first, *next->second) ? cache.erase(next) : std::next(next);
    }
    at = {};
    return true;
}

}  // namespace native
