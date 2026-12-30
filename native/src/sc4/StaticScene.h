// The city's side of the static view (built-in mod "simthread", port; the drawing's side is render/scene/StaticDrawing.h): which
// things of the renderer's grid are in the static view, where, and what the plain models, the ground textures and the models with a kept
// draw among them draw. Made with the dynamic view's scene (cSC43DRender::EnableMovers); every call is made with the city lock held.
//
// The reports (a model inserted, removed, moved, changed) only mark what they touch: a quadrant whose list or whose things' static
// flag changed (SC4QuadGrid::changes), a thing whose box or look did. Extract sends the marked ones as they are then. However many reports
// come between two pictures, and in a city that is just loading, a thing is sent once; and while the drawing has much to read
// and has not taken the last packet, nothing is sent and the marks stay. So there is no overflow and no copy of the whole city to get over one. Another grid (zoom,
// rotation) sends all the lists, not the boxes. A kept draw is written down for one view: another zoom or rotation marks them all.
// The first packet of another view has the lists and records of the quadrants its picture may look at; the others stay marked and follow in
// pieces (SendRest), and the next packet has whatever is left. Until that one is taken no picture looks further (cSC43DRender::StaysInReach).
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numeric>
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
            things_.grow(element.thing);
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
    void Anew(const SC43DGridElement& element) {   // a ground texture that a new view shows: its record comes again, with the image at the step's zoom
        if (element.thing == 0 || !things_[element.thing - 1].cell) return;
        things_[element.thing - 1].told = false;
        Changed(element);
    }
    void Left(const SC43DGridElement& element) {   // the static view, not the grid: it draws itself from now on. The thread that draws, with the city
        platform::AssertMainSide("cStaticScene::Left");
        const scene::GroundCell* cell = element.thing != 0 && things_[element.thing - 1].cell ? drawing.Cell(element.thing - 1) : nullptr;
        if (cell) models_.CellDrawn(element.model, *cell);
    }
    void Replaced(SC43DGridElement& element) {   // it took over the number of the one before
        if (element.thing != 0) things_[element.thing - 1].element = &element;
    }
    void Gone(std::uint32_t thing) {   // the element with this number left the grid
        platform::AssertCityOwner("cStaticScene::Gone");
        if (thing == 0) return;
        things_[thing - 1].element = nullptr;
        things_[thing - 1].bare = false;
        ForgetModel(things_[thing - 1]);
        left_.push_back(thing - 1);
    }
    s3d::cIS3DModelInstance* Model(std::uint32_t thing) const { return things_[thing].element ? things_[thing].element->model : nullptr; }
    void AllLists() {   // before its grid goes: the next one's are all sent
        if (grid_) grid_->changes = nullptr;
        grid_ = nullptr;
        rest_ = 0;
    }

    // The drawing has much to read still and has not taken the last packet.
    bool Waits() const { return drawing.link.Unread() && drawing.link.WaitingBytes() > kWaitingLimit; }
    // Sends what is marked and publishes it. False: nothing new, or it Waits.
    // step: for a picture that is drawn without the city: what it is to draw anew goes along (null: nothing), and what its draws need.
    // liveToo: the models go on drawing themselves (SC4_SCENECHECK). recorder: stands in for the drawing's context while the kept draws
    // are written down; null: there is no light of the drawing's own, and they stay marked.
    // reach: of a packet that is to have no more than that; what else is marked waits.
    bool Extract(SC4QuadGrid& grid, IS4LightingManager* lighting, bool liveToo, SC4DrawContext* recorder = nullptr, bool step = false,
                 std::unique_ptr<scene::StaticRedraws> redraws = nullptr, const scene::StaticReach& reach = {}) {
        platform::AssertCityOwner("cStaticScene::Extract");
        const bool all = grid_ == nullptr;
        if (recorder) {
            MarkKept(*recorder);
            for (const std::uint32_t at : std::exchange(bare_, {}))
                if (std::exchange(things_[at].bare, false)) Changed(*things_[at].element);
        }
        using Parts = platform::PerfParts<sc4::PublishPart>;   // SC4_PERFLOG: a step's publish (app/NativeModelMaker.cpp)
        Parts::Skip();
        FreeReturned();   // whether there is news or not: what the drawing gave back waits for no change
        Parts::Lap(sc4::PublishPart::Free);
        if (!all && !redraws && !partial_ && marked_.empty() && markedPages_.empty() && changed_.empty()) return false;
        // Only a packet that the drawing has not taken yet may hold back the next one: what else waits (the removals since) is read with
        // this one, however much it is. A camera turn after a data view takes hundreds of thousands of models out at once.
        if (Waits()) return false;
        const auto dimension = static_cast<std::uint32_t>(grid.Dimension());
        Parts::Skip();
        if (Parts::open) Parts::open->count[0] = all ? std::size_t{dimension} * dimension : marked_.size();
        if (all) {
            for (const scene::StaticQuadrant*& last : quadrants_)
                if (last && quadrants_.size() != std::size_t{dimension} * dimension) Remove(last);   // the numbers mean other quadrants
            quadrants_.resize(std::size_t{dimension} * dimension);
            grid_ = &grid;
            grid.changes = &marked_;
            marked_.resize(quadrants_.size());
            std::iota(marked_.begin(), marked_.end(), 0u);
            for (const std::uint32_t at : marked_) grid.Quadrant(static_cast<int>(at / dimension), static_cast<int>(at % dimension)).changed |= 2;
        }
        const auto goes = [&reach](int x0, int z0, int x1, int z1) { return reach.Meets(x0, z0, x1, z1); };
        SendLists(goes);
        if (Parts::open) Parts::open->count[0] -= marked_.size();   // what waits is not among them
        Parts::Lap(sc4::PublishPart::Lists);
        for (const std::uint32_t page : markedPages_) SendPage(page);
        markedPages_.clear();
        Parts::Lap(sc4::PublishPart::Pages);
        const std::size_t draws = changed_.size();
        SendRecords(lighting, liveToo, recorder, step, goes);
        if (Parts::open) Parts::open->count[1] = draws - std::min(draws, changed_.size());
        Parts::Lap(sc4::PublishPart::Draws);
        rest_ = marked_.size() + changed_.size();
        partial_ = reach.x1 < static_cast<int>(dimension) && rest_ != 0;
        if (!partial_) rest_ = 0;   // (a draw may have reported something: for the next step)
        if (!left_.empty() && !redraws) redraws = std::make_unique<scene::StaticRedraws>();
        if (redraws) {
            redraws->gone = left_;
            const std::size_t bytes = sizeof *redraws + redraws->places.size() * sizeof(scene::StaticRedraw) + left_.size() * sizeof left_[0];
            redraws->linkSpare = static_cast<std::uint32_t>((redraws->places.capacity() - redraws->places.size()) * sizeof(scene::StaticRedraw) +
                                                            (redraws->gone.capacity() - redraws->gone.size()) * sizeof left_[0]);
            sent.bytes += bytes;
            drawing.link.Remove(drawing.link.Insert(redraws.release(), bytes));
        }
        free_.insert(free_.end(), left_.begin(), left_.end());   // not before: no list that is sent names one of them
        left_.clear();
        drawing.link.PacketBody() = {dimension, sent.pages, sent.quadrants, sent.bytes, partial_ ? reach : scene::StaticReach{}};
        drawing.link.Publish();
        return true;
    }

    // A piece of what the last packet left out, for the next one. more() is asked before each thing, until it says no. Only what was left then, and the things it
    // brings: draws that report each other would go on for ever.
    std::size_t Rest() const { return rest_; }
    template <class More>
    void SendRest(IS4LightingManager* lighting, SC4DrawContext& recorder, More more) {
        platform::AssertCityOwner("cStaticScene::SendRest");
        bool on = true;
        const auto goes = [&](int, int, int, int) { return (on = on && rest_ != 0 && more()) && rest_-- != 0; };
        const std::size_t before = changed_.size();
        SendLists(goes);
        rest_ += changed_.size() - before;
        SendRecords(lighting, false, &recorder, true, goes);
        if (marked_.empty() && changed_.empty()) rest_ = 0;
    }

    // What a packet replaced is named by no picture once the one that took it is drawn (the textures it names by number wait by their own
    // rule: platform/PictureCount.h). A step's picture gives it back then (cSC43DRender::DrawKept) and the next Extract frees it. One
    // that is drawn from the city by the thread that has it calls this right after it took the packet, so that it is freed now, not when the next change
    // is sent: after another zoom that is all the kept draws there were.
    // more, and the result: SceneLink::FreeReturned.
    template <class More = bool (*)()>
    bool FreeReplaced(More more = [] { return true; }) {
        platform::AssertMainSide("cStaticScene::FreeReplaced");
        drawing.Finish();
        return FreeReturned(more);
    }

    // SC4_SCENECHECK: the thing's plain model against its record.
    bool SameModel(std::uint32_t thing, IS4LightingManager* lighting) const {
        const scene::StaticModel* kept = drawing.Model(thing);
        const s3d::cS3DMeshAndMaterial* records = models_.PlainRecords(Model(thing));
        return records && SameLook(*kept, Look(thing, lighting)) && cMoverScene::SameRecords(*records, *kept->shape->records);
    }

    // The same for calls. It writes them down again, so the model's draw runs.
    bool SameCalls(std::uint32_t thing, SC4DrawContext& recorder) {
        const scene::StaticCalls& kept = *drawing.Calls(thing);
        std::vector<scene::DrawTape<SC4DrawContext>::Range> passes;
        Record(*Model(thing), recorder, true, passes);
        std::uint32_t sortValue = 0;
        Model(thing)->GetSortValue(sortValue);
        return SameCalls(kept, passes.size(), sortValue);
    }
    // It drew itself. If its calls can be kept, the next Extract tries again.
    void DrewItself(std::uint32_t thing) {
        if (things_[thing].keeps) Changed(*things_[thing].element);
    }

    std::size_t Count() const {
        platform::AssertCityOwner("cStaticScene::Count");
        return things_.size() - free_.size() - left_.size();
    }
    std::size_t TableBytes() const {   // this side's; the drawing's grow with the things there are too
        return things_.Bytes() + pages_.capacity() * sizeof(Page) + quadrants_.capacity() * sizeof(void*) +
               (changed_.capacity() + work_.capacity() + free_.capacity() + left_.capacity() + bare_.capacity() + markedPages_.capacity() + marked_.capacity()) * sizeof(std::uint32_t);
    }
    struct Sent {
        std::uint64_t bytes = 0;
        std::uint32_t pages = 0, quadrants = 0, models = 0, shapes = 0, cells = 0, calls = 0;
    } sent;   // over the whole city; the city's side counts, a picture has its own copy (scene::StaticPicture)
    unsigned redrawsChecked = 0, differences = 0;   // SC4_SCENECHECK's: static redraws, and those whose list was not the original walk's
    unsigned drawsChecked = 0, drawDifferences = 0;   // draws from a record, and those that were not the model's own
    unsigned drawn = 0, live = 0;                     // draws from a record; of models without one (or without the drawing's light)
    unsigned missing = 0;                             // things without a record in a picture without the city (none)
    unsigned unsent = 0;                              // redraws without the city that looked further than their view was sent (none)
    unsigned stayed = 0;                              // pictures whose view was kept where all of it was sent (cSC43DRender::StaysInReach)
    unsigned broken = 0;                              // steps' pictures whose parts were not of one step (none)
    std::atomic<unsigned> deferred{0}, deferredMs{0};   // steps that made no picture, as a part of it was not whole; the longest time without one
    unsigned moved = 0;                               // pictures that shifted the store for a view that moved without the city
    unsigned stepped = 0;                             // pictures that drew places anew for a step, without the city
    std::vector<scene::StaticDrawing::Entry> order, again;   // the redraw's things as they are drawn, and those with a further pass
    std::vector<cS3DBoundingBox> late;   // places of ground textures that were not there yet: they are drawn anew with a next step
    scene::StaticDrawing drawing;
    // The mod "modernbase" without "simthread": the models draw themselves, no record of them is sent, and this one hears who draws something else now.
    scene::IStaticListener* tells = nullptr;

    enum Hold { kTerrain, kLight, kHolds };
    unsigned free = 0, held[kHolds] = {};   // turns whose static redraws were made without the city, and with it: why

private:
    static constexpr std::size_t kWaitingLimit = 8u << 20;
    struct Page {
        std::uint64_t marked = 0;                  // by place
        const scene::StaticPage* last = nullptr;   // what the drawing has or will read; alive until it is replaced
    };
    struct Thing {
        SC43DGridElement* element = nullptr;       // null: none
        const scene::StaticResource* record = nullptr;   // as Page::last: a StaticModel or StaticCalls
        std::uint32_t cellChanges = 0;             // IMoverModels::ReadCell's `told`
        bool marked = false;
        bool cell = false;                         // the drawing has a ground texture under this number
        bool told = false;                         // of this very model
        bool keeps = false;                        // the element's model has a kept draw
        bool bare = false;                         // nobody can tell when its calls change: they are written down at every Extract
    };
    template <class T>
    static const T* As(const scene::StaticResource* record, scene::StaticResource::Kind kind) {
        return record && record->kind == kind ? static_cast<const T*>(record) : nullptr;
    }

    void Drop() {
        platform::AssertCityOwner("cStaticScene::Drop");
        for (std::size_t at = 0; at < things_.size(); ++at)
            if (SC43DGridElement* element = things_[at].element) element->thing = 0;
        AllLists();
        things_.clear();
        changed_.clear();
        bare_.clear();
        states_.clear();
        free_.clear();
        left_.clear();
        pages_.clear();
        markedPages_.clear();
        marked_.clear();
        quadrants_.clear();
        order.clear();
        again.clear();
        drawing.Drop();
        FreeReturned();
        sent = {};
        partial_ = false;
    }
    void Remove(const scene::StaticQuadrant*& last) {
        drawing.link.Remove(last->handle);
        last = nullptr;
    }
    template <class Last, class Copy>
    void Send(const Last*& last, Copy* copy, std::size_t bytes) {
        sent.bytes += bytes;
        if (last) copy->handle = last->handle;
        const scene::Handle handle = copy->handle;
        last = copy;
        if (handle) drawing.link.Change(handle, copy, bytes);
        else copy->handle = drawing.link.Insert(copy, bytes);
    }
    // goes(x0, z0, x1, z1), of its quadrants: it is sent now; else it stays marked. So for the records.
    template <class Goes>
    void SendLists(Goes&& goes) {
        const auto dimension = static_cast<std::uint32_t>(grid_->Dimension());
        std::erase_if(marked_, [&](std::uint32_t at) {
            const int x = static_cast<int>(at / dimension), z = static_cast<int>(at % dimension);
            if (!goes(x, z, x, z)) return false;
            SendQuadrant(*grid_, dimension, at);
            return true;
        });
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
        if (thing.record) drawing.link.Remove(thing.record->handle);
        thing.record = nullptr;
    }
    void MarkKept(const SC4DrawContext& context) {   // all of them, if they were written down for another view
        const scene::ModelView v = context.ModelDrawView();
        const float view[5] = {static_cast<float>(context.Zoom()), static_cast<float>(context.ViewRotation()), v.cullSmall ? 1.0f : 0.0f,
                               v.cullSmall ? v.unitsPerWorld : 0.0f, v.cullSmall ? v.smallest : 0.0f};
        if (std::memcmp(view, keptView_, sizeof view) == 0) return;
        std::memcpy(keptView_, view, sizeof view);
        for (std::size_t at = 0; at < things_.size(); ++at)
            if (const Thing& thing = things_[at]; thing.keeps && thing.element) Changed(*thing.element);
    }
    void Record(s3d::cIS3DModelInstance& model, SC4DrawContext& recorder, bool summing, std::vector<scene::DrawTape<SC4DrawContext>::Range>& passes) {
        scratch_.Clear();
        scratch_.summing = summing;
        recorder.RecordOn(&scratch_, false);
        for (int pass = 0; pass <= cMoverScene::kLastPass; ++pass) {
            recorder.SetRenderPass(pass);
            const std::size_t begin = scratch_.End();
            const bool again = model.Draw(&recorder, false) == 2;
            passes.push_back({begin, scratch_.End()});
            if (!again) break;
        }
        recorder.RecordOn(nullptr);
    }
    bool StateOf(s3d::cIS3DModelInstance& model, IKeptDraw& keeps, const SC4DrawContext& context, std::uint64_t& out) {
        DrawState state(models_);
        if (!keeps.AddDrawState(context, state)) return false;
        std::uint32_t sortValue = 0;
        model.GetSortValue(sortValue);
        state.Add(sortValue);
        out = state.Value();
        return true;
    }
    bool SameCalls(const scene::StaticCalls& kept, std::size_t passes, std::uint32_t sortValue) const {   // as those written down last
        return scratch_.sum == kept.calls.sum && passes == kept.passes.size() && sortValue == kept.sortValue;
    }
    // The calls are written down again (the model's draw runs) only when what they are made from has changed; at once where nobody can
    // tell (keeps: null, or it does not say), and then they are sent when they are others.
    void SendCalls(std::uint32_t at, IKeptDraw* keeps, SC4DrawContext& recorder, bool summing) {
        using Kind = scene::StaticResource::Kind;
        s3d::cIS3DModelInstance* model = Model(at);
        const auto* last = As<scene::StaticCalls>(things_[at].record, Kind::Calls);
        std::uint64_t state = 0;
        const bool known = keeps && StateOf(*model, *keeps, recorder, state);
        if (last && known && state == last->state) return;
        auto copy = std::make_unique<scene::StaticCalls>(at);
        Record(*model, recorder, summing || !known, copy->passes);
        if (Model(at) != model) return;   // its draw took it out
        Thing& thing = things_[at];
        model->GetSortValue(copy->sortValue);
        if (!keeps || !StateOf(*model, *keeps, recorder, copy->state)) {   // as the draw left it: it may bring the model up to date
            if (!std::exchange(thing.bare, true)) bare_.push_back(at);
            if (last && SameCalls(*last, copy->passes.size(), copy->sortValue)) return;
        }
        copy->calls = scratch_.Trimmed();
        copy->linkSpare = static_cast<std::uint32_t>(copy->calls.Held() - copy->calls.Bytes() + copy->passes.capacity() * sizeof copy->passes[0]);
        if (!As<scene::StaticCalls>(thing.record, Kind::Calls)) ForgetModel(thing);
        ++sent.calls;
        const std::size_t bytes = sizeof *copy + copy->calls.Bytes();
        Send(thing.record, copy.release(), bytes);
    }
    template <class Goes>
    void SendRecords(IS4LightingManager* lighting, bool liveToo, SC4DrawContext* recorder, bool step, Goes&& goes) {
        std::unique_ptr<scene::StaticCells> cells;
        const auto add = [&](std::uint32_t at, const scene::GroundCell& cell) {
            constexpr std::size_t kMost = 4096;   // in one, so that each is freed in a moment (FreeReplaced)
            if (cells && cells->cells.size() == kMost) SendCells(std::move(cells));
            if (!cells) {
                cells = std::make_unique<scene::StaticCells>();
                cells->cells.reserve(std::min(work_.size(), kMost));   // nearly all of a city that is just loaded
            }
            cells->cells.emplace_back(at, cell);
            cells->uses.Add(cell.texture);
            cells->uses.Add(cell.ready.texture);
        };
        work_.swap(changed_);   // a draw may report changes, also of its own model: that one is still marked
        for (const std::uint32_t at : work_) {
            Thing& thing = things_[at];
            if (const SC43DGridElement* e = thing.element; e && !goes(e->x0, e->z0, e->x1, e->z1)) {
                changed_.push_back(at);
                continue;
            }
            s3d::cIS3DModelInstance* model = Model(at);
            thing.marked = false;
            if (!model) continue;
            const bool again = std::exchange(thing.told, true);
            if (tells) {
                if (DrawsAnother(at, *model, again, *recorder)) tells->ThingChanged(at);
                continue;
            }
            if (models_.IsCell(model)) {
                scene::GroundCell cell;
                if (models_.ReadCell(model, again, thing.cellChanges, liveToo, cell)) {
                    if (step) models_.ReadyCell(cell, recorder->Zoom());
                    add(at, cell);
                }
                thing.cell = true;
                continue;
            }
            if (std::exchange(thing.cell, false)) add(at, {});   // the number was a ground texture's
            const s3d::cS3DMeshAndMaterial* records = models_.IsAnimated(model) ? nullptr : models_.PlainRecords(model);
            IKeptDraw* const keeps = records ? nullptr : dynamic_cast<IKeptDraw*>(model);
            thing.keeps = keeps != nullptr;
            if (records) {
                SendModel(thing, Look(at, lighting), *records);
            } else {
                thing.marked = true;
                if (recorder) SendCalls(at, keeps, *recorder, liveToo);
                else changed_.push_back(at);
                things_[at].marked = recorder == nullptr;
            }
        }
        work_.clear();
        if (cells) SendCells(std::move(cells));
    }
    // The same question where no record is kept (tells).
    bool DrawsAnother(std::uint32_t at, s3d::cIS3DModelInstance& model, bool again, SC4DrawContext& recorder) {
        if (scene::GroundCell cell; models_.IsCell(&model)) return models_.ReadCell(&model, again, things_[at].cellChanges, true, cell);
        if (!models_.IsAnimated(&model) && models_.PlainRecords(&model)) return true;
        auto* const keeps = dynamic_cast<IKeptDraw*>(&model);
        std::uint64_t state = 0;
        if (!keeps || !StateOf(model, *keeps, recorder, state)) {   // nobody can tell: by its calls
            std::vector<scene::DrawTape<SC4DrawContext>::Range> passes;
            Record(model, recorder, true, passes);
            state = scratch_.sum;
            if (Model(at) != &model) return true;   // its draw took it out
            if (!std::exchange(things_[at].bare, true)) bare_.push_back(at);
        }
        const auto [known, first] = states_.try_emplace(at, state);
        return std::exchange(known->second, state) != state || first || !again;
    }
    void SendCells(std::unique_ptr<scene::StaticCells> cells) {
        sent.cells += static_cast<std::uint32_t>(cells->cells.size());
        const std::size_t bytes = sizeof *cells + cells->cells.size() * sizeof cells->cells[0];
        sent.bytes += bytes;
        cells->linkSpare = static_cast<std::uint32_t>((cells->cells.capacity() - cells->cells.size()) * sizeof cells->cells[0]);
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
        const auto* last = As<scene::StaticModel>(thing.record, scene::StaticResource::Kind::Model);
        const bool sameShape = last && cMoverScene::SameRecords(records, *last->shape->records);
        if (sameShape && SameLook(*last, look)) return;
        auto* copy = new scene::StaticModel(look);
        copy->shape = sameShape ? last->shape : Shape(Model(look.at), records);
        ++copy->shape->uses;
        ++sent.models;
        if (!last) ForgetModel(thing);
        Send(thing.record, copy, sizeof *copy);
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
    template <class More = bool (*)()>
    bool FreeReturned(More more = [] { return true; }) {
        return drawing.link.FreeReturned([this](scene::StaticResource* resource) {
            using Kind = scene::StaticResource::Kind;
            switch (resource->kind) {
                case Kind::Page: delete static_cast<scene::StaticPage*>(resource); break;
                case Kind::Quadrant: delete static_cast<scene::StaticQuadrant*>(resource); break;
                case Kind::Model: FreeModel(static_cast<scene::StaticModel*>(resource)); break;
                case Kind::Calls: delete static_cast<scene::StaticCalls*>(resource); break;
                case Kind::Cells: delete static_cast<scene::StaticCells*>(resource); break;
                case Kind::Redraws: delete static_cast<scene::StaticRedraws*>(resource); break;
            }
        }, more);
    }

    SC4QuadGrid* grid_ = nullptr;                  // whose lists were sent; null: all are to be sent
    IMoverModels& models_;
    scene::PagedTable<Thing> things_;              // by number
    std::vector<std::uint32_t> changed_, work_, bare_;
    std::unordered_map<std::uint32_t, std::uint64_t> states_;   // DrawsAnother's, by number
    float keptView_[5] = {-1.0f};                  // the view the kept draws are written down for (MarkKept)
    scene::DrawTape<SC4DrawContext> scratch_;
    std::unordered_multimap<const void*, std::unique_ptr<scene::StaticShape>> shapes_;   // by model resource
    std::vector<std::uint32_t> free_, left_;       // numbers without a thing; those that lost theirs since the last Extract
    std::vector<Page> pages_;
    std::vector<std::uint32_t> markedPages_, marked_, list_;
    std::vector<const scene::StaticQuadrant*> quadrants_;   // as Page::last
    std::size_t rest_ = 0;                         // of marked_ and changed_, for SendRest
    bool partial_ = false;                         // the last packet had a reach: the next one is sent in any case
};
