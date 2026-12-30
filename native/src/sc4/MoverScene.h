// The city's side of the dynamic view's scene (built-in mod "simthread", port; the drawing's side is render/scene/MoverDrawing.h).
// cSC43DRender owns one while the mod is on and calls it from its entry points and its extraction (ExtractMovingView); every call
// here is made with the city lock held, by the main thread or the simulation thread.
//
// A model joins when an extraction meets it in the dynamic view for the first time, and leaves when it leaves the grid or an
// extraction does not meet it any more (it went into the static view). SC43DGridElement::mover is its place in the list, plus one.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <typeinfo>
#include <utility>
#include <vector>

#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "render/scene/MoverDrawing.h"
#include "s3d/ModelInstance.h"
#include "sc4/DrawContext.h"
#include "sc4/KeptDraw.h"
#include "sc4/StepCopy.h"

class cMoverScene {
public:
    explicit cMoverScene(IMoverModels& models) : drawing(kByteLimit), models_(models) { BeginEpoch(); }
    ~cMoverScene() { Drop(); }

    // The element with this number left. The last one takes the free place.
    void Remove(std::uint32_t mover) {
        platform::AssertCityOwner("cMoverScene::Remove");
        if (mover == 0 || mover > entries_.size()) return;
        if (entries_[mover - 1].handle) drawing.link.Remove(entries_[mover - 1].handle);
        *entries_[mover - 1].number = 0;
        entries_[mover - 1] = entries_.back();
        entries_.pop_back();
        if (mover <= entries_.size()) *entries_[mover - 1].number = mover;
    }
    void Replaced(std::uint32_t& mover) {   // another element took over the number
        if (mover != 0) entries_[mover - 1].number = &mover;
    }
    // Another city, or the end of this one: nothing sent before is drawn again, and no reference of it stays.
    void BeginEpoch() {
        static std::uint32_t epochs = 0;   // over all renderers
        Drop();
        drawing.link.BeginEpoch(++epochs);
    }
    void Drop() {
        platform::AssertCityOwner("cMoverScene::Drop");
        for (Entry& entry : entries_) *entry.number = 0;
        entries_.clear();
        drawing.Drop();
        FreeReturned();
    }

    std::size_t Count() const { return entries_.size(); }

    // ---- one picture: Begin, Meet for each model of the dynamic view, ReadMet, Publish ----
    // allRecorded: no model has its usual draw (the debug view of the bounding boxes).
    scene::MoverPicture& Begin(bool allRecorded) {
        platform::AssertCityOwner("cMoverScene::Begin");
        if (drawing.link.Lost())   // calls that came back unread are freed now: they are written down again
            for (Entry& entry : entries_)
                if (std::exchange(entry.refused, false)) entry.sent = nullptr;
        FreeReturned();
        ++picture_;
        allRecorded_ = allRecorded;
        asks_.clear();
        scene::MoverPicture& picture = drawing.link.PacketBody();
        picture.Clear();
        picture.number = picture_;
        return picture;
    }
    // The model of the element whose `mover` this is; a new one gets its place there. Returns its place in picture.moving, and
    // whether it is met for the first time in this picture (then ReadMet fills the rest; inView: some of it is in the view).
    std::uint32_t Meet(std::uint32_t& mover, s3d::cIS3DModelInstance* model, bool inView, scene::MoverPicture& picture, bool& first) {
        if (mover == 0) {
            entries_.push_back({&mover, model, nullptr, {}, nullptr, models_.IsSprite(model), dynamic_cast<IKeptDraw*>(model)});
            Entry& made = entries_.back();
            made.mayBePlain = !made.sprite && models_.PlainClass(model, made.instance);
            mover = static_cast<std::uint32_t>(entries_.size());
        }
        Entry& entry = entries_[mover - 1];
        first = entry.picture != picture_;
        if (first) {
            entry.picture = picture_;
            entry.place = static_cast<std::uint32_t>(picture.moving.size());
            picture.moving.emplace_back();
            asks_.push_back({mover, inView});
        }
        return entry.place;
    }
    // The model that was met last for the first time: whether it was an automaton's before; it counts as in the view.
    bool MetAutomaton() const { return entries_[asks_.back().mover - 1].automaton; }
    void MetInView() { asks_.back().inView = true; }
    // What the models met draw. Those of the plain classes (nearly all: the traffic) are looked at on several threads (sc4/StepCopy.h), then
    // all are taken in the order they were met. record(model, place): it is Recorded,
    // the caller writes its calls down.
    template <class Record>
    void ReadMet(SC4DrawContext& context, scene::MoverPicture& picture, Record&& record) {
        const bool lost = drawing.link.Lost();   // then `sent` may be freed by now
        const bool lightAhead = context.LightAhead() && !SC4DrawContext::LightChecked();
        const bool places = platform::CitySimBeside();
        picture.movers.resize(asks_.size());
        sc4::CopyInParts(asks_.size(), [&](std::size_t begin, std::size_t end) {
            for (std::size_t n = begin; n < end; ++n) {
                Ask& ask = asks_[n];
                const Entry& entry = entries_[ask.mover - 1];
                if (places) {
                    const cIGZUnknown* owner = entry.model->GetOwner();
                    ask.placed = owner && owner != entry.noAutomaton;
                }
                ask.records = allRecorded_ || !entry.mayBePlain ? nullptr
                              : entry.instance ? IMoverModels::InstanceRecords(*entry.instance) : models_.PlainRecords(entry.model);
                if (!ask.records) continue;
                ask.same = entry.records && !lost && SameRecords(*ask.records, *entry.sent);
                entry.model->GetSortValue(picture.moving[entry.place].sortValue);
                scene::Mover& out = picture.movers[n];
                entry.model->GetTransform(out.transform);
                out.attributes = entry.model->GetDrawAttributes();
                if (picture.view.cullSmall) {
                    cS3DBoundingBox box;
                    entry.model->GetWorldBounds(box);
                    out.largestExtent = scene::LargestExtent(box);
                }
                if (!ask.inView || (out.attributes.flags & 4u) != 0) continue;
                ask.owner = entry.model->GetOwner();
                if (lightAhead) out.light = SC4DrawContext::PlacedLight(*entry.model);
            }
        });
        std::size_t plain = 0;
        for (std::size_t n = 0; n < asks_.size(); ++n) {
            const Ask& ask = asks_[n];
            Entry& entry = entries_[ask.mover - 1];
            if (entry.records && !ask.records) {
                drawing.link.Remove(entry.handle);
                entry.handle = {};
                entry.sent = nullptr;
            }
            const bool joins = ask.records && !entry.records;
            entry.records = ask.records;
            entry.row = 0;   // until WritePlaces
            if (!ask.records) {
                ReadOther(entry, context, ask.inView, picture);
                if (picture.moving[entry.place].kind == scene::Moving::Kind::Recorded) record(entry.model, entry.place);
            } else {
                if (joins || (!drawing.link.Lost() && !ask.same)) Send(entry, joins);
                if (plain != n) picture.movers[plain] = picture.movers[n];   // no gaps
                scene::Mover& out = picture.movers[plain];
                out.handle = entry.handle;
                if (ask.inView && (out.attributes.flags & 4u) == 0) {
                    if (lightAhead) {
                        out.light.shadow = Shadow(entry, context, ask.owner);
                        ++SC4DrawContext::lightCount.ahead;
                    } else {
                        out.light = Light(entry, context, out.attributes);
                    }
                }
                scene::Moving& moving = picture.moving[entry.place];
                moving.kind = scene::Moving::Kind::Plain;
                moving.at = static_cast<std::uint32_t>(plain++);
            }
        }
        picture.movers.resize(plain);
        WritePlaces(picture);
        asks_.clear();
    }
    bool Drives() { return models_.Drives(); }   // the player, the one that the view follows
    // The calls of a model ReadMet left to the caller, of all its render passes from `first` on: kept by the drawing, and written down
    // again (its draw run) only when what it draws from has changed. Returns the number of passes; 0: the caller writes them down for
    // this picture. The context records on the picture's tape.
    int Keep(std::uint32_t mover, SC4DrawContext& context, int first, bool check, scene::MoverPicture& picture) {
        const Entry before = entries_[mover - 1];
        if (!before.keeps || allRecorded_ || first > kLastPass || !context.LightAhead()) return 0;   // a kept call never holds a light
        std::uint64_t state = 0;
        if (!StateOf(before, context, first, state)) return 0;
        const bool same = before.sent && state == before.state;
        if (!same || check) {
            std::vector<scene::DrawTape<SC4DrawContext>::Range> passes;
            scratch_.Clear();
            scratch_.summing = check;
            context.RecordOn(&scratch_, false);
            for (int pass = first; pass <= kLastPass; ++pass) {
                context.SetRenderPass(pass);
                const std::size_t begin = scratch_.End();
                const bool again = before.model->Draw(&context, false) == 2;
                passes.push_back({begin, scratch_.End()});
                if (!again) break;
            }
            context.RecordOn(&picture.tape, false);
            if (mover > entries_.size() || entries_[mover - 1].model != before.model) return 0;   // the draw put it elsewhere
            if (same) {
                if (scratch_.sum != before.sent->calls.sum && ++keptDifferences <= 20)
                    std::fprintf(stderr, "scenecheck: kept draw: a model of type %s draws something else than what is kept of it\n", typeid(*before.model).name());
            } else {
                if (!StateOf(before, context, first, state)) return 0;   // as the draw left it: it may bring the model up to date
                auto* resource = new scene::MoverResource;
                resource->calls = scratch_.Trimmed();
                resource->passes = std::move(passes);
                Entry& entry = entries_[mover - 1];
                entry.state = state;
                SendCalls(entry, resource);
                ++keptWritten;
            }
        }
        const Entry& entry = entries_[mover - 1];
        scene::Moving& moving = picture.moving[entry.place];
        moving.kind = scene::Moving::Kind::Kept;
        moving.shapes = entry.sent->calls.shapes;
        moving.at = static_cast<std::uint32_t>(picture.kept.size());
        picture.kept.push_back(entry.handle);
        return static_cast<int>(entry.sent->passes.size());
    }
    // A click, by the city's owner (cSC43DRender::Pick). The models of these automata, as the last picture met them, but for those that left;
    template <class Found>
    void ModelsOf(const std::vector<scene::MovingPlace>& automata, Found&& found) const {
        for (const Entry& entry : entries_) {
            const auto is = [&](const scene::MovingPlace& a) { return a.number == entry.row; };
            if (entry.row != 0 && std::any_of(automata.begin(), automata.end(), is)) found(entry.model);
        }
    }
    // and for one of an automaton in `drawn`, the way from where it was drawn to where it is now. As its drawing: a sprite only moves.
    scene::MovingShift SinceDrawn(s3d::cIS3DModelInstance* model, const std::vector<scene::MovingPlace>& drawn) const {
        cIGZUnknown* const owner = model->GetOwner();
        scene::MovingPlace now;
        const s3d::cIS3DModelInstance* copy = nullptr;
        const scene::MovingMark* const mark = owner ? models_.ReadPlace(owner, now, copy) : nullptr;
        const auto was = std::find_if(drawn.begin(), drawn.end(), [&](const scene::MovingPlace& a) { return mark && a.number == mark->number; });
        if (was == drawn.end()) return {};
        if (models_.IsSprite(model)) {
            const cS3DVector3 behind = models_.SpriteBehind(model);
            now.place[0] += behind.x, now.place[1] += behind.y, now.place[2] += behind.z;
            std::copy(was->heading, was->heading + 3, now.heading);
        }
        return scene::MovingPlaces::Way(*was, now);
    }
    static constexpr int kLastPass = 11;
    unsigned keptWritten = 0, keptDifferences = 0;   // over all pictures; the second one SC4_SCENECHECK's

    bool Met(std::size_t i) const { return entries_[i].picture == picture_; }
    std::uint32_t Place(std::uint32_t mover) const { return entries_[mover - 1].place; }   // of one that is met
    void Publish() {
        // Over the limit of what may wait: everything is sent again. With the city at once: the drawing is this same thread, so what it has not
        // read is read here, and no earlier baseline waits when this one is sent. The simulation thread sends it once the drawing has read
        // all that waits; until then its packets are not whole, and the drawing keeps the picture it has.
        if (drawing.link.Lost() && platform::OnMainThread()) drawing.link.HoldBack();
        if (drawing.link.WantsBaseline()) {
            drawing.link.BeginBaseline();
            for (Entry& entry : entries_) {
                if (entry.records) Send(entry, false);
                else if (entry.sent) SendCalls(entry, new scene::MoverResource(*entry.sent));
            }
            drawing.link.EndBaseline();
        }
        drawing.link.Publish();
    }

    scene::MoverDrawing drawing;

private:
    static constexpr std::size_t kByteLimit = 8u << 20;   // tens of thousands of changes that nobody has read
    struct Entry {
        std::uint32_t* number;                     // the element's `mover`: a model can have two elements (cSC43DRender::InsertModel)
        s3d::cIS3DModelInstance* model;
        const s3d::cS3DMeshAndMaterial* records;   // the model's own, live; null while it is not drawn from a resource
        scene::Handle handle;
        const scene::MoverResource* sent;          // what the drawing has or will read; alive until it is replaced or removed
        bool sprite;
        IKeptDraw* keeps;                          // null: its calls are written down for every picture
        bool refused = false;                      // `sent` are calls that the stream over its limit did not take: they live until the next Begin
        std::uint64_t state = 0;                   // the DrawState `sent` was written down with
        std::uint64_t picture = 0;                 // the last one it was met in,
        std::uint32_t place = 0;                   // and its place there
        cIGZUnknown* owner = nullptr;              // when its shadow was asked for; only compared
        scene::ModelShadow shadow = scene::ModelShadow::Model;
        const cIGZUnknown* noAutomaton = nullptr;  // an owner that was found to be none; only compared
        bool automaton = false;                    // it has had a row
        std::uint32_t row = 0;                     // the number of its automaton, which has one in the last picture; 0: none
        // PlainClass, asked when the mover was met for the first time: with the city, as ReadMet reads it. No picture holds either.
        const s3d::cS3DModelInstance* instance = nullptr;
        bool mayBePlain = false;
    };

    struct Ask {   // a model met in this picture, and what the threads saw of it
        std::uint32_t mover;
        bool inView;
        bool same = false;                                     // its records are those in `sent`
        const s3d::cS3DMeshAndMaterial* records = nullptr;     // null: not of a plain class
        cIGZUnknown* owner = nullptr;                          // of those that are lit
        bool placed = false;                                   // its owner is an automaton, or not known yet (WritePlaces)
    };

    // One row per automaton met, whose models name it; an automaton gets its number here, when it is met for the first time. Only where the
    // simulation has its own thread: in lockstep nothing is drawn between two steps, and in a tutorial city there are none.
    void WritePlaces(scene::MoverPicture& picture) {
        if (!platform::CitySimBeside()) return;
        const bool measured = scene::movingMeasured.load(std::memory_order_relaxed);
        const double begin = measured ? platform::PerfNowMs() : 0.0;
        copies_.clear();
        for (const Ask& ask : asks_) {
            if (!ask.placed) continue;   // nearly all: a big city has tens of thousands of models
            Entry& entry = entries_[ask.mover - 1];
            cIGZUnknown* owner = entry.model->GetOwner();
            scene::MovingPlace place;
            const s3d::cIS3DModelInstance* copy = nullptr;
            scene::MovingMark* mark = models_.ReadPlace(owner, place, copy);
            if (!mark) {
                entry.noAutomaton = owner;
                continue;
            }
            if (mark->number == 0) {
                static std::uint32_t numbers = 0;   // over all renderers and cities
                mark->number = ++numbers;
            }
            if (mark->row >= picture.places.size() || picture.places[mark->row].number != mark->number) {   // its first model here
                mark->row = static_cast<std::uint32_t>(picture.places.size());
                place.number = mark->number;
                place.relocations = mark->relocations;
                picture.places.push_back(place);
                if (copy) copies_.push_back({copy, mark->row + 1});
            }
            picture.moving[entry.place].row = mark->row + 1;
            entry.automaton = true;
            entry.row = mark->number;
        }
        for (const Copy& copy : copies_) {   // a few, while somebody drives
            for (const Ask& ask : asks_) {
                const Entry& entry = entries_[ask.mover - 1];
                if (entry.model != copy.model) continue;
                picture.moving[entry.place].row = copy.row;
                picture.moving[entry.place].copy = true;
            }
        }
        picture.ticks = scene::movingTicks;
        if (measured) picture.rowsMs = static_cast<float>(platform::PerfNowMs() - begin);
    }
    struct Copy { const s3d::cIS3DModelInstance* model; std::uint32_t row; };
    std::vector<Copy> copies_;   // WritePlaces' own
    void ReadOther(Entry& entry, SC4DrawContext& context, bool inView, scene::MoverPicture& picture) {
        scene::Moving& moving = picture.moving[entry.place];
        entry.model->GetSortValue(moving.sortValue);   // before a sprite's refresh
        if (entry.sprite && !allRecorded_) {
            scene::Sprite sprite;
            if (!models_.ReadSprite(entry.model, context, inView, sprite)) return;
            if (inView) sprite.light = Light(entry, context, sprite.attributes);
            moving.kind = scene::Moving::Kind::Sprite;
            moving.at = static_cast<std::uint32_t>(picture.sprites.size());
            picture.sprites.push_back(sprite);
        } else if (inView) {
            moving.kind = scene::Moving::Kind::Recorded;
        }
    }
    static const scene::ModelShadow& Shadow(Entry& entry, const SC4DrawContext& context, cIGZUnknown* owner) {
        if (owner != entry.owner && context.LightingManager()) {   // which shadow it takes is its owner's for good
            entry.owner = owner;
            entry.shadow = context.LightingManager()->ShadowOf(owner);
        }
        return entry.shadow;
    }
    static scene::TakenLight Light(Entry& entry, const SC4DrawContext& context, const s3d::SC4DrawAttributes& attributes) {
        if ((attributes.flags & 4u) != 0) return {};   // self-lit
        return context.LightOf(entry.model, &Shadow(entry, context, entry.model->GetOwner()));
    }
public:   // the static view's scene has such records too
    static std::size_t Bytes(const scene::MoverResource& r) {
        return sizeof r + r.meshes.size() * (sizeof(s3d::MeshRecord) + sizeof(s3d::MaterialRecord) + sizeof(scene::MaterialTextures));
    }
    static scene::MaterialTextures Textures(const s3d::cS3DMeshAndMaterial& records, unsigned i) {
        s3d::cS3DMaterial material;
        std::memcpy(&material, records.Material(i).data(), sizeof material);
        return s3d::BoundTextures(material, false);
    }
    static bool SameRecords(const s3d::cS3DMeshAndMaterial& live, const scene::MoverResource& r) {
        const std::size_t count = r.meshes.size();
        if (static_cast<std::size_t>(live.MeshCount()) != count) return false;
        if (count == 0) return true;
        if (std::memcmp(&live.Mesh(0), r.meshes.data(), count * sizeof(s3d::MeshRecord)) != 0 ||
            std::memcmp(&live.Material(0), r.materials.data(), count * sizeof(s3d::MaterialRecord)) != 0)
            return false;
        for (unsigned i = 0; i < count; ++i) {
            const scene::MaterialTextures now = Textures(live, i);
            if (std::memcmp(&now, &r.textures[i], sizeof now) != 0) return false;
        }
        return true;
    }
    static scene::MoverResource* Take(IMoverModels& models, s3d::cIS3DModelInstance* model, const s3d::cS3DMeshAndMaterial& records) {
        scene::MoverResource* resource = models.Take(model, records);
        resource->textures.clear();
        for (unsigned i = 0; i < resource->materials.size(); ++i) {
            const scene::MaterialTextures& textures = resource->textures.emplace_back(Textures(records, i));
            for (const std::uint32_t id : textures.id) resource->uses.Add(id);
        }
        return resource;
    }

private:
    void Send(Entry& entry, bool joins) {
        scene::MoverResource* resource = Take(models_, entry.model, *entry.records);
        entry.sent = resource;   // over the limit it is on its way back: not looked at until the baseline sent another
        if (joins) entry.handle = drawing.link.Insert(resource, Bytes(*resource));
        else drawing.link.Change(entry.handle, resource, Bytes(*resource));
    }
    bool StateOf(const Entry& entry, const SC4DrawContext& context, int first, std::uint64_t& out) {
        DrawState state(models_);
        state.Add(first);
        if (!entry.keeps->AddDrawState(context, state)) return false;
        out = state.Value();
        return true;
    }
    void SendCalls(Entry& entry, scene::MoverResource* resource) {
        const std::size_t bytes = sizeof *resource + resource->calls.Bytes();
        entry.sent = resource;
        if (entry.handle) drawing.link.Change(entry.handle, resource, bytes);
        else entry.handle = drawing.link.Insert(resource, bytes);
        entry.refused = drawing.link.Lost();
    }
    void FreeReturned() {
        drawing.link.FreeReturned([this](scene::MoverResource* resource) {
            if (resource->passes.empty()) models_.Free(resource);
            else delete resource;   // values only
        });
    }

    IMoverModels& models_;
    std::vector<Entry> entries_;
    std::vector<Ask> asks_;   // this picture's, in the order they were met
    std::uint64_t picture_ = 0;
    bool allRecorded_ = false;
    scene::DrawTape<SC4DrawContext> scratch_;
};
