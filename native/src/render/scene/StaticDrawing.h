// The static view as the drawing keeps it (built-in mod "simthread", port; the city's side is sc4/StaticScene.h): a box for every
// static thing, and for every quadrant of the renderer's grid the list of the static things in it. The lists are copies of the grid's
// own, so a redraw meets the things in the original's order, whatever came, went and moved before (a removal puts the last one of a
// list in the free place: no order of insertions gives that again). A plain model, a ground texture and a model with a kept draw
// (sc4/KeptDraw.h) also have a record here, which is all their draw needs.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "render/scene/MoverDrawing.h"
#include "render/scene/PagedTable.h"
#include "render/scene/SceneLink.h"
#include "render/scene/TextureUses.h"
#include "s3d/S3DMath.h"

namespace scene {

constexpr std::uint32_t kThingsPerPage = 64;

struct StaticResource : Returnable {
    enum class Kind : std::uint8_t { Page, Quadrant, Model, Calls, Cells, Redraws };
    StaticResource(Kind k, std::uint32_t place) : kind(k), at(place) {}
    const Kind kind;
    const std::uint32_t at;   // the page's, the quadrant's or the thing's number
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
// The mesh and material records of a plain model. Most models of a city are the same few: they share one of these, which the city's
// side counts and frees.
struct StaticShape {
    MoverResource* records = nullptr;
    const void* model = nullptr;   // the city's, as `uses`: its model resource
    std::uint32_t uses = 0;
};
struct StaticModel : StaticResource {
    explicit StaticModel(std::uint32_t thing) : StaticResource(Kind::Model, thing) {}
    StaticShape* shape = nullptr;
    cS3DTransform transform;
    s3d::SC4DrawAttributes attributes;
    TakenLight light;   // From::Scene with its world box, or Global: it is self-lit
    std::uint32_t sortValue = 0;
};
// The calls of a model with a draw of its own, by render pass from the first one on: values only.
struct StaticCalls : StaticResource {
    explicit StaticCalls(std::uint32_t thing) : StaticResource(Kind::Calls, thing) {}
    mutable DrawTape<SC4DrawContext> calls;   // playing it changes nothing
    std::vector<DrawTape<SC4DrawContext>::Range> passes;
    std::uint32_t sortValue = 0;
    std::uint64_t state = 0;                  // the city's: what they were written down with
};
// A ground texture (sc4::cSC4CellTextureModel). Its draw brings the last part up to date, as the original's does, so the drawing's copy
// goes its own way; the ids are those of the lot textures, which go once no cell has them (StaticDrawing::Names).
struct GroundCell {
    static constexpr std::uint8_t kNoView = 0xfe;   // no zoom or rotation: the next draw looks the texture up and lights the corners
    std::uint32_t specification[4] = {};            // sc4::LotBaseTextureSpecification
    float altitude = 0.0f;                          // of a locked lot
    bool present = false;                           // false: the thing has no such record (any more)
    bool locked = false;
    bool keeps = false;                             // the view it was last drawn in is the drawing's own, not this one's
    bool keepsTexture = false;                      // so is its texture: only its place or light changed
    // ---- as of its last draw ----
    bool hasAlpha = false;
    std::uint8_t zoom = kNoView, rotation = kNoView;
    std::uint8_t corners[4][3] = {};                // a locked lot's light
    std::uint32_t texture = 0;                      // 0: none
    bool late = false;                              // it was not there: the last draw did nothing, and is to be made again
    std::uint32_t sortValue = 0;
    // A step's: the texture at the picture's zoom, for a first draw at it without the city.
    struct {
        std::uint8_t zoom = kNoView;
        bool hasAlpha = false;
        std::uint32_t texture = 0, sortValue = 0;
    } ready;

    void KeepOf(const GroundCell& last) {
        if (!keeps) return;
        zoom = last.zoom;
        rotation = last.rotation;
        if (!keepsTexture) return;
        hasAlpha = last.hasAlpha;
        texture = last.texture;
        sortValue = last.sortValue;
    }
};
struct StaticCells : StaticResource {   // read once: it is taken out again by the same packet
    StaticCells() : StaticResource(Kind::Cells, 0) {}
    std::vector<std::pair<std::uint32_t, GroundCell>> cells;   // by thing
    TextureUses uses;
};
// What a step's picture is to draw anew of the static view, its packet's changes being there: read once, as StaticCells.
struct StaticRedraw {
    int kind = 0, extra = 0;   // as in the renderer's queue of rectangles (cSC43DRender::QueueDirtyRectangleForBox)
    std::uint32_t thing = 0;   // that is drawn alone: its number plus one; 0: the whole place
    cS3DBoundingBox box;
};
struct StaticRedraws : StaticResource {
    StaticRedraws() : StaticResource(Kind::Redraws, 0) {}
    bool all = false;
    bool light = false;                // all of it for the daylight alone: in parts, if the drawing likes
    std::vector<StaticRedraw> places;
    std::vector<std::uint32_t> gone;   // the numbers that lost their thing: they may be another's from the next packet on
};
struct StaticPicture {
    std::uint32_t dimension = 0;  // of the grid
    std::uint32_t sentPages = 0, sentLists = 0;   // over the whole city up to this packet, for the perf log
    std::uint64_t sentBytes = 0;
    StaticReach reach;            // out of it the lists and the records are still those of a view before (cStaticScene::SendRest)
};
using StaticLink = SceneLink<StaticResource, StaticPicture>;

// Why a block of the kept view is written down again, for the perf log. The listener is told the first three; the last is their number.
enum class Stale { Box, Record, Cell, List, Ground, Reach, Late, All, Count };
// Hears what a packet brings that is another than before (CityBase.h).
class IStaticListener {
public:
    virtual ~IStaticListener() = default;
    virtual void ThingChanged(std::uint32_t thing, Stale by = Stale::Record) = 0;   // its box or what it draws
    virtual void ListChanged(std::uint32_t quadrant, bool sameThings = false) = 0;   // sameThings: in another order, at most
};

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
    // The redraws up to the last packet are drawn: what it replaced goes back. The driver copies the vertices in each draw call.
    void Finish() { link.FinishPicture(picture_); }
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
    const cS3DBoundingBox& Box(std::uint32_t thing) const { return pages_[thing / kThingsPerPage]->boxes[thing % kThingsPerPage]; }
    const StaticQuadrant* Quadrant(std::size_t at) const { return at < quadrants_.size() ? quadrants_[at] : nullptr; }
    // The thing's record, if it has one.
    const StaticModel* Model(std::uint32_t thing) const { return thing < models_.size() ? models_[thing] : nullptr; }
    const StaticCalls* Calls(std::uint32_t thing) const { return thing < calls_.size() ? calls_[thing] : nullptr; }
    const GroundCell* Cell(std::uint32_t thing) const { return thing < cells_.size() && cells_[thing].present ? &cells_[thing] : nullptr; }
    // draw(cell), of a thing that has one: it may bring the cell's last part up to date.
    template <class Fn>
    auto DrawCell(std::uint32_t thing, Fn&& draw) {
        GroundCell& cell = cells_[thing];
        const std::uint32_t before = cell.texture;
        const auto result = draw(cell);
        if (cell.texture != before) Count(cell.texture, 1), Count(before, -1);
        return result;
    }
    // A ground texture has this one, or it is ready for it: at any zoom, until KeepZoom comes by.
    bool Names(std::uint32_t texture) const { return texture < names_.size() && names_[texture] != 0; }
    std::size_t TableBytes() const {
        return pages_.capacity() * sizeof pages_[0] + quadrants_.capacity() * sizeof quadrants_[0] + models_.capacity() * sizeof models_[0] +
               calls_.capacity() * sizeof calls_[0] + cells_.Bytes() + names_.capacity() * sizeof names_[0];
    }
    // The ground textures from `at` on that were drawn at another zoom, or are ready for one, forget theirs: their next draw looks it up
    // anyway. more() is asked now and then; false: it is over for now and `at` is where to go on. True: the end is reached. The count is
    // right at any time, so whatever is drawn or comes between two calls does no harm.
    template <class More>
    bool KeepZoom(int zoom, std::size_t& at, More&& more) {
        for (; at < cells_.size(); ++at) {
            if (at % kCellsAtOnce == 0 && !more()) return false;
            GroundCell& cell = cells_[at];
            if (static_cast<int>(cell.ready.zoom) != zoom) {
                Count(std::exchange(cell.ready.texture, 0), -1);
                cell.ready.zoom = GroundCell::kNoView;
            }
            if (cell.texture == 0 || static_cast<int>(cell.zoom) == zoom) continue;
            Count(std::exchange(cell.texture, 0), -1);
            cell.zoom = GroundCell::kNoView;
            cell.sortValue = SortValueWithout(cell.sortValue, cell.specification[0]);
        }
        at = 0;
        return true;
    }
    static constexpr std::size_t kCellsAtOnce = 4096;
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        link.Drop();
        models_.clear();
        calls_.clear();
        cells_.clear();
        names_.clear();
        pages_.clear();
        quadrants_.clear();
        redraws.clear();
        gone.clear();
        redrawAll = redrawLight = false;
    }

    StaticLink link;
    // Taken with the packets and not drawn yet.
    std::vector<StaticRedraw> redraws;
    bool redrawAll = false, redrawLight = false;
    std::vector<std::uint32_t> gone;   // since the renderer last looked
    IStaticListener* listener = nullptr;   // the built-in mod "modernbase"

private:
    // In whatever order. By sorted copies: a dense quadrant has thousands, too many to look each up.
    static bool SameThings(std::vector<std::uint32_t> one, std::vector<std::uint32_t> other) {
        if (one.size() != other.size()) return false;
        std::ranges::sort(one), std::ranges::sort(other);
        return one == other;
    }
    void Tell(const StaticResource* before, const StaticResource* now) {
        const StaticResource& any = now ? *now : *before;
        switch (any.kind) {
            case StaticResource::Kind::Page:
                for (std::uint32_t i = 0; i < kThingsPerPage; ++i)
                    if (!before || !now || std::memcmp(&static_cast<const StaticPage*>(before)->boxes[i], &static_cast<const StaticPage*>(now)->boxes[i], sizeof(cS3DBoundingBox)) != 0)
                        listener->ThingChanged(any.at * kThingsPerPage + i, Stale::Box);
                return;
            case StaticResource::Kind::Quadrant:
                return listener->ListChanged(any.at, before && now && SameThings(static_cast<const StaticQuadrant*>(before)->things, static_cast<const StaticQuadrant*>(now)->things));
            case StaticResource::Kind::Model:
            case StaticResource::Kind::Calls: return listener->ThingChanged(any.at);
            case StaticResource::Kind::Cells:
                if (now)
                    for (const auto& [thing, cell] : static_cast<const StaticCells*>(now)->cells) listener->ThingChanged(thing, Stale::Cell);
                return;
            case StaticResource::Kind::Redraws: return;
        }
    }
    void Apply(const StaticResource* before, const StaticResource* now) {
        const StaticResource& any = now ? *now : *before;
        if (listener) Tell(before, now);
        switch (any.kind) {
            case StaticResource::Kind::Page: return Put(pages_, any.at, static_cast<const StaticPage*>(now));
            case StaticResource::Kind::Quadrant: return Put(quadrants_, any.at, static_cast<const StaticQuadrant*>(now));
            case StaticResource::Kind::Model: return Put(models_, any.at, static_cast<const StaticModel*>(now));
            case StaticResource::Kind::Calls: return Put(calls_, any.at, static_cast<const StaticCalls*>(now));
            case StaticResource::Kind::Redraws: return now ? Take(*static_cast<const StaticRedraws*>(now)) : void();
            case StaticResource::Kind::Cells: break;
        }
        if (!now) return;
        for (const auto& [thing, cell] : static_cast<const StaticCells*>(now)->cells) {
            cells_.grow(thing + 1);
            GroundCell& own = cells_[thing];
            const GroundCell last = std::exchange(own, cell);
            own.KeepOf(last);
            Count(own, 1);
            Count(last, -1);
        }
    }
    void Count(std::uint32_t texture, int by) {   // 0: none
        if (texture == 0) return;
        if (texture >= names_.size()) names_.resize(texture + 1 + texture / 2);
        names_[texture] += static_cast<std::uint32_t>(by);
    }
    void Count(const GroundCell& cell, int by) {
        Count(cell.texture, by);
        Count(cell.ready.texture, by);
    }
    void Take(const StaticRedraws& news) {
        constexpr std::size_t kMost = 4096;   // that wait from the packets before: nothing is drawn. One packet's own are any number
        redrawAll |= news.all || redraws.size() > kMost;
        redrawLight |= news.light;
        if (redrawAll) redraws.clear();
        for (const std::uint32_t thing : news.gone) {
            if (thing < cells_.size()) Count(std::exchange(cells_[thing], {}), -1);   // it names no texture any more
            for (StaticRedraw& redraw : redraws)
                if (redraw.thing == thing + 1) redraw.thing = 0;
        }
        gone.insert(gone.end(), news.gone.begin(), news.gone.end());
        if (!redrawAll) redraws.insert(redraws.end(), news.places.begin(), news.places.end());
    }
    template <class T>
    static void Put(std::vector<const T*>& list, std::uint32_t at, const T* now) {
        if (at >= list.size()) list.resize(at + 1);
        list[at] = now;
    }

    std::vector<const StaticPage*> pages_;
    std::vector<const StaticQuadrant*> quadrants_;
    std::vector<const StaticModel*> models_;   // by thing
    std::vector<const StaticCalls*> calls_;    // by thing
    PagedTable<GroundCell> cells_;             // by thing; in pages, as it is the largest: a vector jumps by tens of megabytes
    std::vector<std::uint32_t> names_;         // by texture: how often a cell has it. This side's own, no lock guards it
    std::uint64_t picture_ = 0;
};

}  // namespace scene
