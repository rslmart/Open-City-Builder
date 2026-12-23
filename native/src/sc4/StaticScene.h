// The city's side of the static view (built-in mod "simthread", port; the drawing's side is render/scene/StaticDrawing.h): which
// things of the renderer's grid are in the static view, where, and what the plain models and the ground textures among them draw. Made
// with the dynamic view's scene
// (cSC43DRender::EnableMovers); every call is made with the city lock held.
//
// The reports (a model inserted, removed, moved, changed) only mark what they touch: a quadrant whose list or whose things' static
// flag changed (SC4QuadGrid::changes), a thing whose box or look did. Extract sends the marked ones as they are then. However many reports
// come between two pictures, and in a city that is just loading, a thing is sent once; and while the drawing has much to read,
// nothing is sent and the marks stay. So there is no overflow and no copy of the whole city to get over one. Another grid (zoom,
// rotation) sends all the lists, not the boxes.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/CityLock.h"
#include "render/scene/StaticDrawing.h"
#include "sc4/MoverScene.h"
#include "sc4/Render3D.h"

class cStaticScene {
public:
    explicit cStaticScene(IMoverModels& models) : models_(models) { BeginEpoch(); }
    ~cStaticScene() { Drop(); }

    // Another city, or the end of this one: no element keeps a number, nothing sent before is drawn again.
    void BeginEpoch() {
        static std::uint32_t epochs = 0;   // over all renderers
        Drop();
        drawing.link.BeginEpoch(++epochs);
    }
    // The element's number (SC43DGridElement::thing), plus one; a static one gets it when it is first met.
    std::uint32_t Number(SC43DGridElement& element) {
        platform::AssertCityOwner("cStaticScene::Number");
        if (element.thing != 0) return element.thing;
        if (free_.empty()) {
            element.thing = static_cast<std::uint32_t>(things_.size()) + 1;
            things_.emplace_back();
        } else {
            element.thing = free_.back() + 1;
            free_.pop_back();
        }
        things_[element.thing - 1].element = &element;
        things_[element.thing - 1].told = false;
        Moved(element);
        return element.thing;
    }
    void Moved(const SC43DGridElement& element) {   // its box is another one
        if (element.thing == 0) return;
        const std::uint32_t page = (element.thing - 1) / scene::kThingsPerPage;
        if (page >= pages_.size()) pages_.resize(page + 1);
        if (pages_[page].marked == 0) markedPages_.push_back(page);
        pages_[page].marked |= std::uint64_t{1} << ((element.thing - 1) % scene::kThingsPerPage);
        Changed(element);
    }
    void Changed(const SC43DGridElement& element) {   // it may draw something else now
        if (element.thing == 0 || std::exchange(things_[element.thing - 1].marked, true)) return;
        changed_.push_back(element.thing - 1);
    }
    void Left(const SC43DGridElement& element) {   // the static view, not the grid: it draws itself from now on
        const scene::GroundCell* cell = element.thing != 0 && things_[element.thing - 1].cell ? drawing.Cell(element.thing - 1) : nullptr;
        if (cell) models_.CellDrawn(element.model, things_[element.thing - 1].cellChanges, *cell);
    }
    void Replaced(SC43DGridElement& element) {   // it took over the number of the one before
        if (element.thing != 0) things_[element.thing - 1].element = &element;
    }
    void Gone(std::uint32_t thing) {   // the element with this number left the grid
        platform::AssertCityOwner("cStaticScene::Gone");
        if (thing == 0) return;
        things_[thing - 1].element = nullptr;
        ForgetModel(things_[thing - 1]);
        left_.push_back(thing - 1);
    }
    s3d::cIS3DModelInstance* Model(std::uint32_t thing) const { return things_[thing].element ? things_[thing].element->model : nullptr; }
    void AllLists() {   // before its grid goes: the next one's are all sent
        if (grid_) grid_->changes = nullptr;
        grid_ = nullptr;
    }

    // Sends what is marked and publishes it. False: nothing new, or the drawing has too much to read still.
    // liveToo: the models go on drawing themselves (SC4_SCENECHECK).
    bool Extract(SC4QuadGrid& grid, IS4LightingManager* lighting, bool liveToo) {
        platform::AssertCityOwner("cStaticScene::Extract");
        const bool all = grid_ == nullptr;
        if (!all && marked_.empty() && markedPages_.empty() && changed_.empty()) return false;
        FreeReturned();
        if (drawing.link.WaitingBytes() > kWaitingLimit) return false;
        const auto dimension = static_cast<std::uint32_t>(grid.Dimension());
        if (all) {
            for (const scene::StaticQuadrant*& last : quadrants_)
                if (last && quadrants_.size() != std::size_t{dimension} * dimension) Remove(last);   // the numbers mean other quadrants
            quadrants_.resize(std::size_t{dimension} * dimension);
            grid_ = &grid;
            grid.changes = &marked_;
            for (std::uint32_t at = 0; at < quadrants_.size(); ++at) SendQuadrant(grid, dimension, at);
        } else {
            for (const std::uint32_t at : marked_) SendQuadrant(grid, dimension, at);
        }
        marked_.clear();
        for (const std::uint32_t page : markedPages_) SendPage(page);
        markedPages_.clear();
        SendRecords(lighting, liveToo);
        free_.insert(free_.end(), left_.begin(), left_.end());   // not before: no list that is sent names one of them
        left_.clear();
        drawing.link.PacketBody().dimension = dimension;
        drawing.link.Publish();
        return true;
    }

    // SC4_SCENECHECK: the thing's plain model against its record.
    bool SameModel(std::uint32_t thing, IS4LightingManager* lighting) const {
        const scene::StaticModel* kept = drawing.Model(thing);
        const s3d::cS3DMeshAndMaterial* records = models_.PlainRecords(Model(thing));
        return records && SameLook(*kept, Look(thing, lighting)) && cMoverScene::SameRecords(*records, *kept->shape->records);
    }

    std::size_t Count() const { return things_.size() - free_.size() - left_.size(); }
    struct Sent {
        std::uint64_t bytes = 0;
        std::uint32_t pages = 0, quadrants = 0, models = 0, shapes = 0, cells = 0;
    } sent;   // over the whole city
    unsigned redrawsChecked = 0, differences = 0;   // SC4_SCENECHECK's: static redraws, and those whose list was not the original walk's
    unsigned drawsChecked = 0, drawDifferences = 0;   // draws from a record, and those that were not the model's own
    unsigned drawn = 0, live = 0;                     // draws from a record; of models without one (or without the drawing's light)
    std::vector<scene::StaticDrawing::Entry> order, again;   // the redraw's things as they are drawn, and those with a further pass
    scene::StaticDrawing drawing;

    // The draws of the things that have no record, written down for one picture that is drawn without the city.
    struct Written {
        std::uint32_t first = 0, passes = 0, sortValue = 0;   // in `passes`
    };
    scene::DrawTape<SC4DrawContext> tape;
    std::vector<scene::DrawTape<SC4DrawContext>::Range> passes;
    std::unordered_map<std::uint32_t, Written> written;   // by thing
    enum Hold { kTerrain, kLight, kShake, kHolds };
    unsigned free = 0, held[kHolds] = {}, missing = 0;    // pictures whose static redraws were made without the city, and with it: why.
                                                          // missing: things that were met there and not foreseen (none)

private:
    static constexpr std::size_t kWaitingLimit = 8u << 20;
    struct Page {
        std::uint64_t marked = 0;                  // by place
        const scene::StaticPage* last = nullptr;   // what the drawing has or will read; alive until it is replaced
    };
    struct Thing {
        SC43DGridElement* element = nullptr;       // null: none
        const scene::StaticModel* model = nullptr; // as Page::last
        std::uint32_t cellChanges = 0;             // IMoverModels::ReadCell's `told`
        bool marked = false;
        bool cell = false;                         // the drawing has a ground texture under this number
        bool told = false;                         // of this very model
    };

    void Drop() {
        platform::AssertCityOwner("cStaticScene::Drop");
        for (const Thing& thing : things_)
            if (thing.element) thing.element->thing = 0;
        AllLists();
        things_.clear();
        changed_.clear();
        free_.clear();
        left_.clear();
        pages_.clear();
        markedPages_.clear();
        marked_.clear();
        quadrants_.clear();
        order.clear();
        again.clear();
        written.clear();
        drawing.Drop();
        FreeReturned();
        sent = {};
    }
    void Remove(const scene::StaticQuadrant*& last) {
        drawing.link.Remove(last->handle);
        last = nullptr;
    }
    template <class Copy>
    void Send(const Copy*& last, Copy* copy, std::size_t bytes) {
        sent.bytes += bytes;
        if (last) copy->handle = last->handle;
        const scene::Handle handle = copy->handle;
        last = copy;
        if (handle) drawing.link.Change(handle, copy, bytes);
        else copy->handle = drawing.link.Insert(copy, bytes);
    }
    void SendQuadrant(SC4QuadGrid& grid, std::uint32_t dimension, std::uint32_t at) {
        const int x = static_cast<int>(at / dimension), z = static_cast<int>(at % dimension);
        SC4QuadGridQuadrant& quadrant = grid.Quadrant(x, z);
        quadrant.changed &= 1;
        list_.clear();
        for (SC4GridElement* base : quadrant.elements) {
            auto& element = static_cast<SC43DGridElement&>(*base);
            if ((element.flags & 0x8) == 0) continue;
            list_.push_back((Number(element) - 1) << 2 | (x <= element.x0 ? 1u : 0u) | (z <= element.z0 ? 2u : 0u));
        }
        const scene::StaticQuadrant*& last = quadrants_[at];
        if (last ? last->things == list_ : list_.empty()) return;   // only what moves came or went
        if (list_.empty()) return Remove(last);
        ++sent.quadrants;
        Send(last, new scene::StaticQuadrant(at, list_), sizeof(scene::StaticQuadrant) + list_.size() * sizeof(std::uint32_t));
    }
    void SendPage(std::uint32_t number) {
        Page& page = pages_[number];
        auto* copy = page.last ? new scene::StaticPage(*page.last) : new scene::StaticPage(number);
        for (std::uint64_t marked = std::exchange(page.marked, 0); marked != 0; marked &= marked - 1) {
            const auto place = static_cast<std::uint32_t>(std::countr_zero(marked));
            if (const SC43DGridElement* element = things_[number * scene::kThingsPerPage + place].element) copy->boxes[place] = element->Box();
        }
        ++sent.pages;
        Send(page.last, copy, sizeof *copy);
    }
    void ForgetModel(Thing& thing) {
        if (thing.model) drawing.link.Remove(thing.model->handle);
        thing.model = nullptr;
    }
    void SendRecords(IS4LightingManager* lighting, bool liveToo) {
        std::unique_ptr<scene::StaticCells> cells;
        const auto add = [&](std::uint32_t at, const scene::GroundCell& cell) {
            if (!cells) {
                cells = std::make_unique<scene::StaticCells>();
                cells->cells.reserve(changed_.size());   // nearly all of a city that is just loaded
            }
            cells->cells.emplace_back(at, cell);
        };
        for (const std::uint32_t at : changed_) {
            Thing& thing = things_[at];
            thing.marked = false;
            s3d::cIS3DModelInstance* model = Model(at);
            if (!model) continue;
            const bool again = std::exchange(thing.told, true);
            if (models_.IsCell(model)) {
                scene::GroundCell cell;
                if (models_.ReadCell(model, again, thing.cellChanges, liveToo, cell)) add(at, cell);
                thing.cell = true;
                continue;
            }
            if (std::exchange(thing.cell, false)) add(at, {});   // the number was a ground texture's
            const s3d::cS3DMeshAndMaterial* records = models_.IsAnimated(model) ? nullptr : models_.PlainRecords(model);
            if (records) SendModel(thing, Look(at, lighting), *records);
            else ForgetModel(thing);
        }
        changed_.clear();
        if (!cells) return;
        sent.cells += static_cast<std::uint32_t>(cells->cells.size());
        const std::size_t bytes = sizeof *cells + cells->cells.size() * sizeof cells->cells[0];
        sent.bytes += bytes;
        drawing.link.Remove(drawing.link.Insert(cells.release(), bytes));
    }
    scene::StaticModel Look(std::uint32_t at, IS4LightingManager* lighting) const {
        s3d::cIS3DModelInstance* model = Model(at);
        scene::StaticModel look(at);
        model->GetTransform(look.transform);
        look.attributes = model->GetDrawAttributes();
        model->GetSortValue(look.sortValue);
        look.light.box = {{1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        model->GetWorldBounds(look.light.box);
        if ((look.attributes.flags & 4u) != 0) return look;
        look.light.from = scene::TakenLight::From::Scene;
        if (lighting) look.light.shadow = lighting->ShadowOf(model->GetOwner());
        return look;
    }
    static bool SameLook(const scene::StaticModel& a, const scene::StaticModel& b) {
        return scene::SameTransform(a.transform, b.transform) && std::memcmp(&a.attributes, &b.attributes, sizeof a.attributes) == 0 && a.sortValue == b.sortValue &&
               a.light.from == b.light.from && a.light.shadow == b.light.shadow && std::memcmp(&a.light.box, &b.light.box, sizeof a.light.box) == 0;
    }
    void SendModel(Thing& thing, const scene::StaticModel& look, const s3d::cS3DMeshAndMaterial& records) {
        const bool sameShape = thing.model && cMoverScene::SameRecords(records, *thing.model->shape->records);
        if (sameShape && SameLook(*thing.model, look)) return;
        auto* copy = new scene::StaticModel(look);
        copy->shape = sameShape ? thing.model->shape : Shape(Model(look.at), records);
        ++copy->shape->uses;
        ++sent.models;
        Send(thing.model, copy, sizeof *copy);
    }
    scene::StaticShape* Shape(s3d::cIS3DModelInstance* model, const s3d::cS3DMeshAndMaterial& records) {
        const void* key = model->GetResModel();
        const auto [first, last] = shapes_.equal_range(key);
        for (auto at = first; at != last; ++at)
            if (cMoverScene::SameRecords(records, *at->second->records)) return at->second.get();
        auto shape = std::make_unique<scene::StaticShape>();
        shape->records = cMoverScene::Take(models_, model, records);
        shape->model = key;
        ++sent.shapes;
        sent.bytes += cMoverScene::Bytes(*shape->records);
        return shapes_.emplace(key, std::move(shape))->second.get();
    }
    void FreeModel(scene::StaticModel* model) {
        scene::StaticShape* shape = model->shape;
        delete model;
        if (--shape->uses != 0) return;
        models_.Free(shape->records);
        auto at = shapes_.equal_range(shape->model).first;
        while (at->second.get() != shape) ++at;
        shapes_.erase(at);
    }
    void FreeReturned() {
        drawing.link.FreeReturned([this](scene::StaticResource* resource) {
            using Kind = scene::StaticResource::Kind;
            switch (resource->kind) {
                case Kind::Page: delete static_cast<scene::StaticPage*>(resource); break;
                case Kind::Quadrant: delete static_cast<scene::StaticQuadrant*>(resource); break;
                case Kind::Model: FreeModel(static_cast<scene::StaticModel*>(resource)); break;
                case Kind::Cells: delete static_cast<scene::StaticCells*>(resource); break;
            }
        });
    }

    SC4QuadGrid* grid_ = nullptr;                  // whose lists were sent; null: all are to be sent
    IMoverModels& models_;
    std::vector<Thing> things_;                    // by number
    std::vector<std::uint32_t> changed_;
    std::unordered_multimap<const void*, std::unique_ptr<scene::StaticShape>> shapes_;   // by model resource
    std::vector<std::uint32_t> free_, left_;       // numbers without a thing; those that lost theirs since the last Extract
    std::vector<Page> pages_;
    std::vector<std::uint32_t> markedPages_, marked_, list_;
    std::vector<const scene::StaticQuadrant*> quadrants_;   // as Page::last
};
