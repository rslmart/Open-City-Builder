// The dynamic view as the drawing keeps it (built-in mod "simthread", port): one resource per moving plain model (its mesh and
// material records), and in each picture's packet what else moves: every such model's transform, attributes and light, every
// animated sprite with its vertices, and the recorded draw calls (DrawTape.h) of the other models in view and of the view objects
// drawn before and after the models. The packet also has the quadrants the models stand in, so that the walk over them (which are
// in view, in what order) needs no city either. The city's side is sc4/MoverScene.h.
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "render/scene/DrawOrder.h"
#include "render/scene/DrawTape.h"
#include "render/scene/ModelDraw.h"
#include "render/scene/MovingPlaces.h"
#include "render/scene/MovingRow.h"
#include "render/scene/SceneLink.h"
#include "render/scene/TextureUses.h"
#include "s3d/MeshAndMaterial.h"

class SC4DrawContext;   // the tapes are played on it; nothing here looks inside

namespace scene {

struct MoverResource : Returnable {
    std::vector<s3d::MeshRecord> meshes;
    std::vector<s3d::MaterialRecord> materials;
    std::vector<MaterialTextures> textures;   // by material, as they were when it was sent
    TextureUses uses;                         // of these
    void* cityReference = nullptr;            // the city's: what keeps the records' pointers alive (only its side looks at it)
    // Instead of all these, the calls of a draw of its own (sc4/KeptDraw.h), by render pass from its first one on: values only.
    DrawTape<SC4DrawContext> calls;
    std::vector<DrawTape<SC4DrawContext>::Range> passes;
};

struct Mover {
    Handle handle;
    cS3DTransform transform;
    s3d::SC4DrawAttributes attributes;
    float largestExtent = 0.0f;   // of its world bounds; 0 while small models are not left out
    TakenLight light;             // of those in view; the others have the global one
};

// A model of the dynamic view, as the walk sees it. A further kind needs a record here, its city side in cMoverScene and
// cSC43DRender::ExtractMovingView, and its draw in cSC43DRender::DrawMovingModel.
struct Moving {
    // Nothing: it draws nothing now, but has its place in the order. Kept, Recorded: any other class, while it is in view;
    // its calls are the drawing's own (MoverResource::calls), or this picture's (on its tape).
    enum class Kind : std::uint8_t { Nothing, Plain, Sprite, Kept, Recorded };
    Kind kind = Kind::Nothing;
    std::uint8_t list = 0;           // of the walk's three: front to back, back to front, the self-lit ones back to front by depth alone
    bool shapes = false;             // Kept, Recorded: its calls draw something, in whichever render pass
    bool copy = false;               // the see-through copy of its automaton, which stands nearer to the camera
    std::uint32_t at = 0;            // in the packet's list of its kind
    std::int32_t x0 = 0, z0 = 0;     // its first quadrant
    std::uint32_t sortValue = 0;
    std::uint32_t row = 0;           // 1 + its automaton's place in the packet's `places`; 0: of no automaton
    cS3DBoundingBox box;
};
struct RecordedPass {   // a recorded model's calls of one render pass
    DrawTape<SC4DrawContext>::Range calls;
    std::uint32_t next = 0;   // 1 + the place of its next pass; 0: it wants none
};
struct Quadrant {
    std::int32_t x = 0, z = 0;
    std::uint32_t begin = 0, end = 0;   // in `order`
};

// What a picture is made for besides the place of the view: a picture with another key cannot be drawn by shifting it.
struct ViewKey {
    std::int32_t zoom = -1, rotation = 0;
    std::uint32_t epoch = 0;   // the city's number (SceneLink's epoch). The data view is not asked for: a picture shows the one it was made
                               // with, and what it hides or shows comes as changes of things
    friend bool operator==(const ViewKey&, const ViewKey&) = default;
};

// Quadrants of the grid, the last ones included. By itself: all.
struct StaticReach {
    int x0 = 0, z0 = 0, x1 = std::numeric_limits<int>::max(), z1 = std::numeric_limits<int>::max();
    bool Holds(int left, int top, int right, int bottom) const { return left >= x0 && top >= z0 && right <= x1 && bottom <= z1; }
    bool Meets(int left, int top, int right, int bottom) const { return left <= x1 && top <= z1 && right >= x0 && bottom >= z0; }
};

struct PictureView {   // the city's camera when a picture was made
    float at[2] = {};               // where its view stands (cSC4CameraControl::LevelOffset), without
    std::int32_t shake[2] = {};     // the screen's shake, in pixels
    ModelView view;
    ViewProjection viewProjection;
    float projection[4] = {};                        // DepthKey's
};

struct MoverPicture : PictureView {
    // The packets that this picture is made of besides this one, which is published last: the static view's mark, the ground's serial.
    std::uint64_t statics = 0, ground = 0;
    ViewKey key;
    std::uint32_t looks = 0;                         // cSC43DRender::NoteLook's count
    bool modelsIn = true;                            // the view's models were made
    std::int32_t x0 = 0, z0 = 0, x1 = -1, z1 = -1;   // the quadrants in view of the picture that is drawn,
    std::int32_t madeX0 = 0, madeZ0 = 0, madeX1 = -1, madeZ1 = -1;   // and those that the city's side looked at
    StaticReach copied;                              // no picture of it may look further (cSC43DRender::InReach): the packet has that and what may come out of it on its way
    cS3DVector3 target;                              // of the view that it was made for
    float pitch = 1.0f;                              // a quadrant's side
    std::vector<Quadrant> quadrants;                 // by x, then z
    std::vector<std::uint32_t> order;                // places in `moving`, in the quadrants' own order (equal keys depend on it)
    std::vector<Moving> moving;
    std::vector<Mover> movers;
    std::vector<Sprite> sprites;
    std::vector<Handle> kept;
    std::vector<RecordedPass> passes;
    std::vector<std::uint32_t> highlighted;   // places in `moving`: what `highlights` draws once more
    std::vector<MovingPlace> places;          // the automata of `moving`, and the view's row
    std::uint64_t number = 0;                 // of the packet, from 1 on
    MovingTicks ticks;                        // when it was made
    float rowsMs = 0.0f;                      // what writing `places` took, while it is measured (movingMeasured)
    DrawTape<SC4DrawContext> tape;
    DrawTape<SC4DrawContext>::Range again;   // the state it starts with: only played when the picture is drawn again
    DrawTape<SC4DrawContext>::Range before, highlights, after;   // the view objects under the models, the highlighted models, the view objects over them

    const MovingPlace* ViewRow() const { return !places.empty() && places.back().number == kTheView ? &places.back() : nullptr; }
    // For calls that draw this model once more.
    MovingRide RideOf(const Moving& m) const {
        MovingRide ride;
        if (m.row == 0) return ride;
        const MovingPlace& row = places[m.row - 1];
        ride.number = row.number;
        ride.ticks = ticks.count;
        for (int i = 0; i < 3; ++i) ride.place[i] = ride.anchor[i] = row.place[i], ride.heading[i] = row.heading[i];
        ride.turns = m.kind != Moving::Kind::Sprite;
        return ride;
    }

    void Clear() {
        x1 = z1 = -1;
        copied = {};
        quadrants.clear();
        order.clear();
        moving.clear();
        movers.clear();
        sprites.clear();
        kept.clear();
        passes.clear();
        highlighted.clear();
        places.clear();
        number = 0;
        ticks = {};
        rowsMs = 0.0f;
        tape.Clear();
        again = before = highlights = after = {};
    }
};
using MoverLink = SceneLink<MoverResource, MoverPicture>;

// A model of an automaton that is on its way (MovingPlaces.h), where it is drawn: a plain one moves and turns with it, a sprite only moves.
inline cS3DTransform Shifted(const cS3DTransform& from, const MovingShift& by) {
    cS3DTransform out = from;
    by.Apply(from.translation, out.translation);
    for (int column = 0; column < 3; ++column) {
        const float axis[3] = {from.rotation[0][column], from.rotation[1][column], from.rotation[2][column]};
        float turned[3];
        by.Turn(axis, turned);
        for (int row = 0; row < 3; ++row) out.rotation[row][column] = turned[row];
    }
    out.flags |= nS3D::kTransformTranslation | nS3D::kTransformRotation;
    return out;
}
inline Sprite Shifted(const Sprite& from, const MovingShift& by) {
    Sprite out = from;
    for (Sprite::Vertex& v : out.vertices) v.x += by.to[0] - by.pivot[0], v.y += by.to[1] - by.pivot[1], v.z += by.to[2] - by.pivot[2];
    return out;
}
inline cS3DBoundingBox Shifted(const cS3DBoundingBox& from, const MovingShift& by) {
    cS3DBoundingBox out = from;
    for (int i = 0; i < 3; ++i) out.min[i] += by.to[i] - by.pivot[i], out.max[i] += by.to[i] - by.pivot[i];
    return out;
}

// How many quadrants from its own ones a model may be in view that is drawn `metres` from where its packet has it. The grid lies in the view's plane
// (cSC43DRender::WorldToContainerRect): no way is longer there. At least one: a model that turns on its place reaches a little further, too.
inline int QuadrantsFurther(float metres, float pitch) { return static_cast<int>(metres / pitch) + 1; }

class MoverDrawing {
public:
    struct Entry {
        const Moving* model = nullptr;
        std::uint32_t key = 0;
        std::uint32_t pass = 0;   // a recorded model's next one, as in RecordedPass::next
    };

    explicit MoverDrawing(std::size_t byteLimit) : link(byteLimit) {}

    // Takes the newest packet at `now` (platform::PerfNowMs), if there is one. The picture before is drawn by now.
    bool Acquire(double now, std::uint8_t atOnce = MovingPlace::kDriven) {
        link.FinishPicture(picture_);
        if (!link.Acquire(++picture_)) return false;
        const MoverPicture& in = link.Current().body;
        places.Take(in.places, now, in.ticks.at, in.ticks.count, at, atOnce);
        return true;
    }
    static constexpr double kNewest = std::numeric_limits<double>::infinity();
    // The dynamic view's walk (0x100764240): the models of the quadrants in view, each once, in its three lists. The picture is of `now`: what is
    // on its way then is put in order where it is drawn (ShiftOf), and looked for further out, as far as its newest place may be.
    void Walk(double now = kNewest) {
        for (std::vector<Entry>& list : lists) list.clear();
        const MoverPicture& in = link.Current().body;
        at = now;
        fraction = places.Fraction(now);
        const int further = QuadrantsFurther(places.Shifts(fraction, shifts_), in.pitch);
        const auto looks = [&](const Quadrant& q, int by) {
            return q.x >= in.x0 - by && q.x <= in.x1 + by && q.z >= in.z0 - by && q.z <= in.z1 + by;
        };
        for (const Quadrant& q : in.quadrants) {
            const bool inView = looks(q, 0);
            if (!inView && (shifts_.empty() || !looks(q, further))) continue;
            for (std::uint32_t n = q.begin; n < q.end; ++n) {
                const Moving& m = in.moving[in.order[n]];
                const MovingShift* const shift = ShiftOf(m);
                if (!inView && !shift) continue;
                // drawn from the first of its quadrants that is looked at
                const int x0 = in.x0 - (shift ? further : 0), z0 = in.z0 - (shift ? further : 0);
                if (q.x > (m.x0 > x0 ? m.x0 : x0) || q.z > (m.z0 > z0 ? m.z0 : z0)) continue;
                lists[m.list].push_back({&m, DepthKey(shift ? Shifted(m.box, *shift) : m.box, in.projection, m.list != 0 ? 0 : m.sortValue),
                                         m.kind == Moving::Kind::Recorded ? m.at + 1 : 0});
            }
        }
        for (std::vector<Entry>& list : lists) SortByKey(list.data(), static_cast<int>(list.size()), &list == lists);
    }
    // How a model of the picture that was walked last is drawn elsewhere than its packet says; null: it is not.
    const MovingShift* ShiftOf(const Moving& m) const {
        if (shifts_.empty() || m.row == 0) return nullptr;
        const MovingShift& shift = shifts_[m.row - 1];
        return shift.moves ? &shift : nullptr;
    }
    MovingShift ShiftOf(const MovingRide& ride) const { return places.Shift(ride, fraction); }   // the same of calls on a tape
    // Where the last picture has the automata on their way that are within `reach` metres of a ray (its direction of length 1): the nearest.
    static constexpr std::size_t kDrawnNear = 8;
    std::vector<MovingPlace> DrawnNear(const float* origin, const float* direction, float reach) const {
        std::vector<std::pair<float, std::size_t>> near;
        for (std::size_t row = 0; row < places.Count(); ++row) {
            if (!places.OnItsWay(row) || places.Number(row) == kTheView) continue;
            const MovingPlaces::Pose at = places.At(row, fraction);
            float r[3], away = 0.0f;   // squared
            for (int i = 0; i < 3; ++i) r[i] = at.place[i] - origin[i];
            for (int i = 0; i < 3; ++i) {
                const int j = (i + 1) % 3, k = (i + 2) % 3;
                const float side = r[j] * direction[k] - r[k] * direction[j];
                away += side * side;
            }
            if (away <= reach * reach) near.push_back({away, row});
        }
        std::sort(near.begin(), near.end());
        near.resize(std::min(near.size(), kDrawnNear));
        std::vector<MovingPlace> out;
        for (const auto& [away, row] : near) {
            const MovingPlaces::Pose at = places.At(row, fraction);
            MovingPlace& place = out.emplace_back();
            place.number = places.Number(row);
            std::copy(at.place, at.place + 3, place.place);
            std::copy(at.heading, at.heading + 3, place.heading);
        }
        return out;
    }
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        for (std::vector<Entry>& list : lists) list.clear();
        link.Drop();
        link.Current().body.Clear();
        places.Clear();
        shifts_.clear();
    }

    MoverLink link;
    std::vector<Entry> lists[3];   // in the order they are drawn in
    MovingPlaces places;           // of the packet's automata
    double at = kNewest;           // the time of the picture that was walked last,
    float fraction = 1.0f;         // and how much of their way is drawn in it

private:
    std::uint64_t picture_ = 0;
    std::vector<MovingShift> shifts_;   // by row, of the picture that was walked last
};

}  // namespace scene
