// The dynamic view as the drawing keeps it (built-in mod "simthread", port): one resource per moving plain model (its mesh and
// material records), and in each picture's packet what else moves: every such model's transform, attributes and light, every
// animated sprite with its vertices, and the recorded draw calls (DrawTape.h) of the other models in view and of the view objects
// drawn before and after the models. The packet also has the quadrants the models stand in, so that the walk over them (which are
// in view, in what order) needs no city either. The city's side is sc4/MoverScene.h.
#pragma once

#include <cstdint>
#include <vector>

#include "render/scene/DrawOrder.h"
#include "render/scene/DrawTape.h"
#include "render/scene/ModelDraw.h"
#include "render/scene/MovingRow.h"
#include "render/scene/SceneLink.h"
#include "s3d/MeshAndMaterial.h"

class SC4DrawContext;   // the tapes are played on it; nothing here looks inside

namespace scene {

struct MoverResource : Returnable {
    std::vector<s3d::MeshRecord> meshes;
    std::vector<s3d::MaterialRecord> materials;
    std::vector<MaterialTextures> textures;   // by material, as they were when it was sent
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

struct MoverPicture {
    // The packets that this picture is made of besides this one, which is published last: the static view's mark, the ground's serial.
    std::uint64_t statics = 0, ground = 0;
    // The city's camera when the picture was made.
    ViewKey key;
    float at[2] = {};               // where its view stands (cSC4CameraControl::LevelOffset), without
    std::int32_t shake[2] = {};     // the screen's shake, in pixels
    ModelView view;
    ViewProjection viewProjection;
    float projection[4] = {};                        // DepthKey's
    std::int32_t x0 = 0, z0 = 0, x1 = -1, z1 = -1;   // the quadrants in view of the picture that is drawn,
    std::int32_t madeX0 = 0, madeZ0 = 0, madeX1 = -1, madeZ1 = -1;   // and those that the city's side looked at
    std::vector<Quadrant> quadrants;                 // by x, then z
    std::vector<std::uint32_t> order;                // places in `moving`, in the quadrants' own order (equal keys depend on it)
    std::vector<Moving> moving;
    std::vector<Mover> movers;
    std::vector<Sprite> sprites;
    std::vector<Handle> kept;
    std::vector<RecordedPass> passes;
    std::vector<std::uint32_t> highlighted;   // places in `moving`: what `highlights` draws once more
    std::vector<MovingPlace> places;          // the automata of `moving`
    std::uint64_t number = 0;                 // of the packet, from 1 on
    MovingTicks ticks;                        // when it was made
    float rowsMs = 0.0f;                      // what writing `places` took, while it is measured (movingMeasured)
    DrawTape<SC4DrawContext> tape;
    DrawTape<SC4DrawContext>::Range again;   // the state it starts with: only played when the picture is drawn again
    DrawTape<SC4DrawContext>::Range before, highlights, after;   // the view objects under the models, the highlighted models, the view objects over them

    void Clear() {
        x1 = z1 = -1;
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

class MoverDrawing {
public:
    struct Entry {
        const Moving* model = nullptr;
        std::uint32_t key = 0;
        std::uint32_t pass = 0;   // a recorded model's next one, as in RecordedPass::next
    };

    explicit MoverDrawing(std::size_t byteLimit) : link(byteLimit) {}

    // Takes the newest packet, if there is one. The picture before is drawn by now.
    bool Acquire() {
        link.FinishPicture(picture_);
        return link.Acquire(++picture_);
    }
    // The dynamic view's walk (0x100764240): the models of the quadrants in view, each once, in its three lists.
    void Walk() {
        for (std::vector<Entry>& list : lists) list.clear();
        const MoverPicture& in = link.Current().body;
        for (const Quadrant& q : in.quadrants) {
            if (q.x < in.x0 || q.x > in.x1 || q.z < in.z0 || q.z > in.z1) continue;
            for (std::uint32_t n = q.begin; n < q.end; ++n) {
                const Moving& m = in.moving[in.order[n]];
                // drawn from the first of its quadrants that is in view
                if (q.x > (m.x0 > in.x0 ? m.x0 : in.x0) || q.z > (m.z0 > in.z0 ? m.z0 : in.z0)) continue;
                lists[m.list].push_back({&m, DepthKey(m.box, in.projection, m.list != 0 ? 0 : m.sortValue), m.kind == Moving::Kind::Recorded ? m.at + 1 : 0});
            }
        }
        for (std::vector<Entry>& list : lists) SortByKey(list.data(), static_cast<int>(list.size()), &list == lists);
    }
    // Nothing is kept: everything goes to the return list (the caller holds the city).
    void Drop() {
        for (std::vector<Entry>& list : lists) list.clear();
        link.Drop();
        link.Current().body.Clear();
    }

    MoverLink link;
    std::vector<Entry> lists[3];   // in the order they are drawn in

private:
    std::uint64_t picture_ = 0;
};

}  // namespace scene
