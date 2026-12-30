// The automata's rows in the packets of the dynamic view (built-in mod "simthread"; cMoverScene::WritePlaces, app/NativeMoverModels.h,
// render/scene/MovingRow.h) with real automata and models: a number for good, one row for all its models, its flags, and nothing at all
// where the simulation has no thread of its own.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <vector>

#include "app/NativeMoverModels.h"
#include "rz/PortMemoryStreams.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using sc4::cSC4Automaton;
using scene::MovingPlace;

struct Look final : sc4::IAutomatonModel {   // an automaton's hold on a model
    s3d::cS3DModelInstance* model = nullptr;
    void AddRef() override {}
    void Release() override {}
    void GetBounds(float*, float*) override {}
    void GetTransform(cS3DTransform&) override {}
    void SetTransform(const cS3DTransform&) override {}
    void SetOpacity(float, bool) override {}
    void UpdateAnimation(float) override {}
    int GetFrame() const override { return 0; }
    int GetFrameCount() const override { return 0; }
    void SetZoomAndRotation(int, int) override {}
    void SetPlayMode(s3d::PlayMode) override {}
    s3d::cIS3DModelInstance* Instance() const override { return model; }
};
struct Car final : cSC4Automaton {   // a train's car: its engine drives
    void SetGhost(sc4::IAutomatonModel* ghost) { ghost_ = ghost; }
    void SetEffects(sc4::IAutomatonEffects* effects) { effects_ = effects; }
    cSC4Automaton* engine = nullptr;
    bool pulled = true;
    cSC4Automaton* FindDrivingAutomaton() override { return pulled ? engine : nullptr; }
    std::uint32_t GetGZCLSID() const override { return 0x1234; }
};
struct Smoke final : sc4::IAutomatonEffects {   // what the attached effects find when they are placed
    scene::MovingRide on;
    void Update(const cS3DVector3&, const cS3DVector3&, float) override { on = scene::MovingCarrier::now; }
    void SetModel(sc4::IAutomatonModel*) override {}
    bool Init() override { return true; }
    void StartAll() override {}
    void StopAll(bool) override {}
    void StartNamed(const cRZString&, int, bool) override {}
    void StopNamed(const cRZString&, int) override {}
    void ToggleNamed(const cRZString&, int, bool) override {}
    void RecreateNamed(const cRZString&, int, bool) override {}
    bool AddRegEffect(const cRZString&, const cRZString&) override { return false; }
    void* FindRegEffect(const cRZString&) override { return nullptr; }
    void RemoveRegEffect(const cRZString&) override {}
    void Shutdown() override {}
};
struct Tree final : cIGZUnknown {   // an owner that is no automaton
    int asked = 0;
    bool QueryInterface(std::uint32_t, void**) override { ++asked; return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
};

struct Scene {
    native::MoverModels models;
    cMoverScene movers{models};
    SC4DrawContext context;
    struct Thing { s3d::cS3DModelInstance* model; std::uint32_t mover; };
    std::vector<std::unique_ptr<Thing>> things;

    Thing& Add(cIGZUnknown* owner) {
        auto* model = new s3d::cS3DModelInstance;
        model->AddRef();
        model->SetOwner(owner);
        return *things.emplace_back(std::make_unique<Thing>(Thing{model, 0}));
    }
    void Remove(Thing& thing) {
        movers.Remove(thing.mover);
        thing.model->SetOwner(nullptr);
        thing.model->Release();
        std::erase_if(things, [&](const auto& t) { return t.get() == &thing; });
    }
    const scene::MoverPicture& Picture() {   // each model is met, in the order of `things`
        scene::MoverPicture& picture = movers.Begin(false);
        for (const auto& thing : things) {
            bool first = false;
            movers.Meet(thing->mover, thing->model, true, picture, first);
        }
        movers.ReadMet(context, picture, [](s3d::cIS3DModelInstance*, std::uint32_t) {});
        return picture;
    }
    ~Scene() {
        while (!things.empty()) Remove(*things.back());
    }
};
cIGZUnknown* Owner(cSC4Automaton* automaton) { return static_cast<sc4::cISC4Occupant*>(automaton); }
template <class T = cSC4Automaton>
T* Make(float x) {
    T* automaton = new T;
    automaton->AddRef();
    const float at[3] = {x, 2.0f, 3.0f};
    automaton->SetPosition(at);
    return automaton;
}
struct Resource final : s3d::cIS3DResModel {   // the test's own: an instance only counts it
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool CreateModelInstance(std::uint32_t, s3d::cIS3DModelInstance**) override { return false; }
    void ComputeBounds(cS3DBoundingBox&) override {}
};
struct OwnDraw final : s3d::cS3DModelInstance {};   // a model with more than the plain draw
std::vector<unsigned char> Saved(const cSC4Automaton& automaton) {
    PortMemoryOStream stream;
    CHECK(automaton.Write(stream));
    return stream.bytes();
}
}  // namespace

int main() {
    platform::MarkMainThread();
    auto& mode = platform::CityLockData().mode;
    cSC4Automaton* car = Make(10.0f);
    cSC4Automaton* other = Make(20.0f);
    Car* wagon = Make<Car>(30.0f);
    wagon->engine = other;
    Tree tree;
    {
        Scene scene;
        scene.Add(Owner(car));
        scene.Add(&tree);
        scene.Add(Owner(other));
        Scene::Thing* lamps = &scene.Add(Owner(car));
        scene.Add(nullptr);
        scene.Add(Owner(wagon));

        // The mod off, a tutorial city (both: no thread), lockstep: no number, no row, and no question to an owner.
        const std::vector<unsigned char> saved = Saved(*car);
        for (const auto without : {platform::SimThreadMode::Off, platform::SimThreadMode::Lockstep}) {
            mode = without;
            const scene::MoverPicture& picture = scene.Picture();
            CHECK(picture.places.empty() && picture.moving.size() == 6 && car->Mark().number == 0 && tree.asked == 0 && picture.rowsMs == 0.0f);
            for (const scene::Moving& moving : picture.moving) CHECK(moving.row == 0);
        }

        mode = platform::SimThreadMode::Normal;
        scene::movingTicks = {41, 1234.5};
        const scene::MoverPicture* picture = &scene.Picture();
        CHECK(picture->places.size() == 3 && picture->number == 3 && picture->ticks.count == 41 && picture->ticks.at == 1234.5);
        const std::uint32_t rows[6] = {1, 0, 2, 1, 0, 3};
        for (std::size_t i = 0; i < 6; ++i) CHECK(picture->moving[i].row == rows[i] && !picture->moving[i].copy);
        // What the rows took is only measured for the motion log.
        CHECK(picture->rowsMs == 0.0f);
        scene::movingMeasured = true;
        CHECK(scene.Picture().rowsMs > 0.0f);
        scene::movingMeasured = false;
        // The see-through copy in U-Drive has no owner: it goes with the automaton that made it, though it is met before it.
        Look ghost;
        ghost.model = scene.things[4]->model;
        wagon->SetGhost(&ghost);
        picture = &scene.Picture();
        CHECK(picture->places.size() == 3 && picture->moving[4].row == 3 && picture->moving[4].copy && !picture->moving[5].copy);
        wagon->SetGhost(nullptr);
        picture = &scene.Picture();
        CHECK(picture->moving[4].row == 0 && !picture->moving[4].copy);
        const std::uint32_t number = car->Mark().number;
        const std::uint8_t put = car->Mark().relocations;
        CHECK(number != 0 && other->Mark().number > number && wagon->Mark().number > other->Mark().number);
        const MovingPlace row = picture->places[0];
        CHECK(row.number == number && row.place[0] == 10.0f && row.place[1] == 2.0f && row.place[2] == 3.0f && row.heading[0] == 1.0f);
        CHECK(row.flags == 0 && row.relocations == put && picture->places[2].type == 0x1234 && row.type == car->GetGZCLSID());
        CHECK(Saved(*car) == saved);   // the number is not in the save
        {   // A click finds both its models by the number, and the way from where it was drawn to where it is; nothing of any other thing.
            MovingPlace drawn = row;
            drawn.place[0] = 7.0f;
            std::vector<s3d::cIS3DModelInstance*> found;
            scene.movers.ModelsOf({drawn}, [&](s3d::cIS3DModelInstance* model) { found.push_back(model); });
            CHECK((found == std::vector<s3d::cIS3DModelInstance*>{scene.things[0]->model, lamps->model}));
            for (const auto& thing : scene.things) {
                const scene::MovingShift since = scene.movers.SinceDrawn(thing->model, {drawn});
                float at[3] = {};
                if (since.moves) since.Apply(drawn.place, at);
                CHECK(since.moves == (thing->mover == scene.things[0]->mover || thing.get() == lamps) && (!since.moves || (at[0] == 10.0f && at[1] == 2.0f && at[2] == 3.0f)));
            }
            --tree.asked;   // that was the click
        }

        // Its headlights go off and on, and its body is another model: the same automaton.
        scene.Remove(*lamps);
        CHECK(scene.Picture().places.size() == 3 && car->Mark().number == number);
        scene.Remove(*scene.things.front());
        scene.Add(Owner(car));
        lamps = &scene.Add(Owner(car));
        picture = &scene.Picture();
        CHECK(picture->places.size() == 3 && picture->places[2].number == number && picture->moving.back().row == 3 && picture->moving[4].row == 3);
        CHECK(tree.asked == 1);   // what is none is not asked again

        // It is put somewhere else; a move is none.
        const float at[3] = {500.0f, 2.0f, 3.0f};
        car->SetPosition(at);
        CHECK(scene.Picture().places[2].relocations == static_cast<std::uint8_t>(put + 1) && scene.Picture().places[2].place[0] == 500.0f);
        const float on[3] = {501.0f, 2.0f, 3.0f};
        car->MoveTo(on, nullptr);
        CHECK(scene.Picture().places[2].relocations == static_cast<std::uint8_t>(put + 1) && scene.Picture().places[2].place[0] == 501.0f);

        // Its effects are told whose they are while it places them, and where it was; without the thread they are nobody's.
        Smoke smoke;
        wagon->SetEffects(&smoke);
        const float ahead[3] = {31.0f, 2.0f, 4.0f};
        wagon->MoveTo(ahead, nullptr);
        CHECK(smoke.on.number == wagon->Mark().number && smoke.on.ticks == scene::movingTicks.count + 1 && smoke.on.place[0] == 31.0f && smoke.on.place[2] == 4.0f);
        CHECK(smoke.on.heading[0] == wagon->Orientation().x && smoke.on.heading[2] == wagon->Orientation().z && scene::MovingCarrier::now.number == 0);
        mode = platform::SimThreadMode::Lockstep;
        wagon->MoveTo(ahead, nullptr);
        CHECK(smoke.on.number == 0);
        mode = platform::SimThreadMode::Normal;
        wagon->SetEffects(nullptr);

        // Driven and followed; a train's cars go by their engine, if they have one.
        other->SetAutomataFlag(sc4::kAutomataFlagPlayerDrive, true);   // a queue's or a riot's too: not driven by that
        CHECK(scene.Picture().places[0].flags == 0 && scene.Picture().places[1].flags == 0);
        CHECK(other->PushState(sc4::kStatePlayerDrive, nullptr, 0.0f, false, 0, 0, nullptr));
        static cSC4Automaton* target;
        native::MoverModels::followed = [] { return target; };
        target = car;
        picture = &scene.Picture();
        CHECK(picture->places[0].flags == MovingPlace::kDriven && picture->places[1].flags == MovingPlace::kDriven && picture->places[2].flags == MovingPlace::kFollowed);
        CHECK(!scene.movers.Drives());   // somebody drives, but not the followed one
        target = other;
        CHECK(scene.movers.Drives());
        CHECK(other->PopState());
        target = other;
        picture = &scene.Picture();
        CHECK(picture->places[0].flags == MovingPlace::kFollowed && picture->places[1].flags == MovingPlace::kFollowed && picture->places[2].flags == 0);
        wagon->pulled = false;
        CHECK(!scene.movers.Drives());
        target = nullptr;
        CHECK(!scene.movers.Drives());
        for (const MovingPlace& place : scene.Picture().places) CHECK(place.flags == 0);

        // Another renderer goes on with them.
        Scene second;
        second.Add(Owner(car));
        CHECK(second.Picture().places[0].number == number && car->Mark().number == number);
    }
    {   // A click after a picture: the last entry takes the place of one that left, and its number goes with it. One whose owner is no automaton now has none.
        Scene scene;
        Scene::Thing& gone = scene.Add(Owner(car));
        scene.Add(&tree);
        s3d::cS3DModelInstance* const last = scene.Add(Owner(other)).model;
        MovingPlace of[2] = {scene.Picture().places[0], scene.Picture().places[1]};
        const auto models = [&](const MovingPlace& place) {
            std::vector<s3d::cIS3DModelInstance*> found;
            scene.movers.ModelsOf({place}, [&](s3d::cIS3DModelInstance* model) { found.push_back(model); });
            return found;
        };
        scene.Remove(gone);
        CHECK(models(of[0]).empty() && models(of[1]) == std::vector<s3d::cIS3DModelInstance*>{last});
        last->SetOwner(&tree);
        scene.Picture();
        CHECK(models(of[1]).empty());
    }
    {   // What a step pays for the rows of 2,000 automata among the models of a city of 512: 37,000.
        Scene scene;
        std::vector<cSC4Automaton*> many;
        for (int i = 0; i < 37000; ++i) {
            if (i % 18 == 0 && many.size() < 2000) many.push_back(Make(static_cast<float>(i)));
            scene.Add(i % 18 == 0 ? Owner(many.back()) : &tree);
        }
        float least = 1e9f;
        scene::movingMeasured = true;
        for (int i = 0; i < 20; ++i) {
            const scene::MoverPicture& picture = scene.Picture();
            CHECK(picture.places.size() == 2000);
            if (i > 1) least = std::min(least, picture.rowsMs);
        }
        scene::movingMeasured = false;
        std::vector<MovingPlace> near(8);
        for (std::size_t i = 0; i < near.size(); ++i) near[i].number = many[i * 200]->Mark().number;
        std::size_t found = 0;
        double click = 1e9;
        for (int i = 0; i < 20; ++i) {
            const double begin = platform::PerfNowMs();
            scene.movers.ModelsOf(near, [&](s3d::cIS3DModelInstance*) { ++found; });
            click = std::min(click, platform::PerfNowMs() - begin);
        }
        CHECK(found == 160);
        std::printf("2000 automata among 37000 models: writing the rows %.3f ms, a click's or a mouse move's look for eight %.3f ms\n", static_cast<double>(least), click);
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
        CHECK(least <= 0.1f);
#endif
        while (!scene.things.empty()) {   // from the back: Remove looks for it from the front
            scene.movers.Remove(scene.things.back()->mover);
            scene.things.back()->model->SetOwner(nullptr);
            scene.things.back()->model->Release();
            scene.things.pop_back();
        }
        for (cSC4Automaton* automaton : many) CHECK(automaton->Release() == 0);
    }
    // A number is not used again.
    const std::uint32_t last = wagon->Mark().number;
    wagon->Release();
    wagon = Make<Car>(1.0f);
    {
        Scene scene;
        scene.Add(Owner(wagon));
        CHECK(scene.Picture().places[0].number > last);
    }
    mode = platform::SimThreadMode::Off;
    // A model's class is asked once, when it is met first; whether it has records then is asked of the instance in every picture.
    {
        Resource resource;
        {
            Scene scene;
            s3d::cS3DModelInstance* plain = scene.Add(nullptr).model;
            auto* own = new OwnDraw;
            own->AddRef();
            scene.things.emplace_back(std::make_unique<Scene::Thing>(Scene::Thing{own, 0}));
            plain->SetModelResource(&resource);
            own->SetModelResource(&resource);
            own->SetCountedVertexArrays(true);
            using Kind = scene::Moving::Kind;
            const scene::MoverPicture* picture = &scene.Picture();   // its vertex arrays are not counted yet
            CHECK(picture->moving[0].kind != Kind::Plain && picture->moving[1].kind != Kind::Plain);
            plain->SetCountedVertexArrays(true);
            picture = &scene.Picture();
            CHECK(picture->moving[0].kind == Kind::Plain && picture->moving[1].kind != Kind::Plain);
            plain->SetCountedVertexArrays(false);
            CHECK(scene.Picture().moving[0].kind != Kind::Plain);
        }
    }
    for (cSC4Automaton* automaton : {car, other, static_cast<cSC4Automaton*>(wagon)}) CHECK(automaton->Release() == 0);
    std::printf("%s\n", failures ? "FAILED" : "moving rows: all checks passed");
    return failures ? 1 : 0;
}
