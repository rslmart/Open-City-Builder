// The static view as the drawing keeps it (built-in mod "simthread", port; the city's side is sc4/StaticScene.h): a box for every
// static thing, and for every quadrant of the renderer's grid the list of the static things in it. The lists are copies of the grid's
// own, so a redraw meets the things in the original's order, whatever came, went and moved before (a removal puts the last one of a
// list in the free place: no order of insertions gives that again). Also what has to be redrawn: boxes in the world, or everything.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "render/scene/SceneLink.h"
#include "s3d/S3DMath.h"

namespace scene {

constexpr std::uint32_t kThingsPerPage = 64;

struct StaticResource : Returnable {
    enum class Kind : std::uint8_t { Page, Quadrant, Redraws };
    StaticResource(Kind k, std::uint32_t place) : kind(k), at(place) {}
    const Kind kind;
    const std::uint32_t at;   // the page's or the quadrant's number
    Handle handle;            // the city's: the reader does not look at it
};
struct StaticPage : StaticResource {   // things at * 64 and on; a place without a thing holds anything
    explicit StaticPage(std::uint32_t page) : StaticResource(Kind::Page, page) {}
    cS3DBoundingBox boxes[kThingsPerPage];
};
// Its things, in the grid's order: number << 2, bit 0: the quadrant is in the first column the thing covers (in the grid), bit 1: in
// its first row.
struct StaticQuadrant : StaticResource {
    StaticQuadrant(std::uint32_t quadrant, const std::vector<std::uint32_t>& list) : StaticResource(Kind::Quadrant, quadrant), things(list) {}
    const std::vector<std::uint32_t> things;
};
struct Redraw {
    cS3DBoundingBox box;
    int kind = 0, extra = 0;      // as cSC43DRender::AddDirtyRectangle takes them
    int frame = 0;                // the renderer's frame count when it was reported
    std::uint32_t thing = 0;      // the only one to be drawn (kind 0), plus one
};
struct StaticRedraws : StaticResource {
    StaticRedraws() : StaticResource(Kind::Redraws, 0) {}
    std::vector<Redraw> boxes;
    bool everything = false;      // the boxes do not matter then
};
struct StaticPicture {
    std::uint32_t dimension = 0;  // of the grid
};
using StaticLink = SceneLink<StaticResource, StaticPicture>;

class StaticDrawing {
public:
    struct Entry {
        std::uint32_t thing = 0, key = 0;
    };

    // No limit: the city's side sends states, not a log, and none while much waits (cStaticScene::Extract). So nothing is ever lost.
    StaticDrawing() : link(~std::size_t{0}) {}

    // Takes the newest packet, if there is one. The redraw before is drawn by now.
    bool Acquire() {
        link.FinishPicture(picture_);
        return link.Acquire(++picture_, [this](const StaticResource* before, const StaticResource* now) { Apply(before, now); });
    }
    // The static view's walk (0x100764c54): each thing of the quadrants x0..x1, z0..z1 once, at the first of its quadrants there.
    template <class Fn>
    void Walk(int x0, int z0, int x1, int z1, Fn&& fn) {
        const std::size_t dimension = link.Current().body.dimension;
        for (int x = x0; x <= x1; ++x)
            for (int z = z0; z <= z1; ++z) {
                const std::size_t at = static_cast<std::size_t>(x) * dimension + static_cast<std::size_t>(z);
                const StaticQuadrant* quadrant = at < quadrants_.size() ? quadrants_[at] : nullptr;
                if (!quadrant) continue;
                for (const std::uint32_t entry : quadrant->things) {
                    if ((x > x0 && (entry & 1) == 0) || (z > z0 && (entry & 2) == 0)) continue;
                    const std::uint32_t thing = entry >> 2;
                    fn(thing, pages_[thing / kThingsPerPage]->boxes[thing % kThingsPerPage]);
                }
            }
    }
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        link.Drop();
        pages_.clear();
        quadrants_.clear();
        redraws.clear();
        redrawEverything = false;
    }

    StaticLink link;
    std::vector<Redraw> redraws;      // read and not yet seen to
    bool redrawEverything = false;

private:
    void Apply(const StaticResource* before, const StaticResource* now) {
        const StaticResource& any = now ? *now : *before;
        if (any.kind == StaticResource::Kind::Page) Put(pages_, any.at, static_cast<const StaticPage*>(now));
        else if (any.kind == StaticResource::Kind::Quadrant) Put(quadrants_, any.at, static_cast<const StaticQuadrant*>(now));
        else if (now) {
            const auto& sent = static_cast<const StaticRedraws&>(*now);
            redraws.insert(redraws.end(), sent.boxes.begin(), sent.boxes.end());
            redrawEverything |= sent.everything;
        }
    }
    template <class T>
    static void Put(std::vector<const T*>& list, std::uint32_t at, const T* now) {
        if (at >= list.size()) list.resize(at + 1);
        list[at] = now;
    }

    std::vector<const StaticPage*> pages_;
    std::vector<const StaticQuadrant*> quadrants_;
    std::uint64_t picture_ = 0;
};

}  // namespace scene
