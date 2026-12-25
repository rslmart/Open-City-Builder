// The release of unused textures (app/TextureRelease.h) with a real simulation thread and the driver's real queue (render/gd/TextureTable.h):
// in play, where the main thread never has the city; what the city takes back in between; a texture that the kept picture names; a zoom and back;
// a city that goes in the middle of a pass; and the pass of one thread (the mod off). Run it with SAN=thread too.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <thread>
#include <vector>

#include "app/TextureRelease.h"
#include "city_owner.h"
#include "platform/PictureCount.h"
#include "render/scene/StaticDrawing.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Backend final : gd::ITextureBackend {
    std::set<std::uint32_t> alive;
    std::vector<std::uint32_t> destroyed;   // in order
    bool CreateSurface(std::uint32_t id, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return alive.insert(id).second; }
    void DestroySurface(std::uint32_t id) override { alive.erase(id), destroyed.push_back(id); }
    bool UploadLevel(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*, bool) override { return true; }
};
struct Driver {   // as the driver routes them
    gd::cTextureQueue& queue;
    std::uint32_t Create() {
        const std::uint32_t id = queue.NewTexture();
        queue.CreateTexture(id, 0, gd::kFmtARGB8888, 1, 1, 1, !platform::OnMainThread());
        return id;
    }
    void DeleteTextures(int count, const std::uint32_t* ids) {
        for (int i = 0; i < count; ++i) queue.FreeTexture(ids[i], !platform::OnMainThread());
    }
};
// What app/NativeModelMaker.cpp has in its caches.
struct Model {
    std::uint32_t id = 0;
    Model* lit = nullptr;
    native::TextureHold hold;
    std::size_t bytes = 4;
};
struct Lot {
    std::vector<std::uint32_t> ids;
    struct { int uses = 0; bool hasAlpha = false; } binding;
    bool told = false;
    native::TextureHold hold;
    std::size_t bytes = 4;
};
struct Statics {
    scene::StaticDrawing drawing;
    int freed = 0;
    template <class More> bool FreeReplaced(More&&) { return ++freed, true; }
};
constexpr std::uint32_t kLots = 9;

struct Game final : platform::CityWorkerHooks {
    Backend backend;
    gd::cTextureTable textures{&backend};
    gd::cTextureQueue queue{textures};
    Driver driver{queue};
    std::map<int, std::unique_ptr<Model>> models;
    std::map<std::uint32_t, std::unique_ptr<Lot>> lots;
    scene::TextureRequests table;
    native::TextureRelease<decltype(models), decltype(lots)> release{models, lots, table, kLots};
    Statics statics;
    int zoom = 4;       // the city's; the drawing's is `drawn`
    int drawn = 4;
    int loads = 0;      // of lot textures

    // ---- the simulation thread: a step when the test says so ----
    std::function<void()> job;
    std::atomic<bool> wanted{false};
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 1000.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void Step() override {
        if (!wanted) return;
        if (job) job();
        for (const scene::TextureKey& key : table.TakeWanted()) release.Missed(key), LookUp(key.instance);
        statics.drawing.link.FreeReturned([](scene::StaticResource* r) { delete static_cast<scene::StaticCells*>(r); });
        platform::PictureBegins();
        release.InStep(&statics, zoom, driver);
        wanted = false;
    }
    void StepWith(std::function<void()> work = {}) {
        job = std::move(work);
        wanted = true;
        for (int i = 0; i < 5000 && wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (wanted) std::printf("FAIL: no step\n"), std::exit(1);
        CHECK(!platform::OwnsCityLock());   // the main thread has no city anywhere in play
    }
    // ---- the main thread ----
    void Picture() {   // takes the step's, as PlotWindows
        platform::PictureTaken(true);
        table.Acquire([](const scene::Handle&) {});
        statics.drawing.Acquire();
        statics.drawing.Finish();
        queue.Run();
    }
    void Frame() { Picture(), native::ReleaseDrawn(table, &statics, drawn); }
    void Play(int frames = 6) {
        while (frames-- > 0) StepWith(), Frame();
    }
    void Pass() { StepWith([this] { release.Ask(); }), Frame(), Play(); }
    // ---- the city's owner ----
    Lot& LookUp(std::uint32_t instance) {
        auto& slot = lots[instance];
        if (!slot) {
            slot = std::make_unique<Lot>();
            slot->ids = {driver.Create()};
            ++loads;
        }
        slot->hold.used = true;
        if (!slot->told) slot->told = true, table.Set({kLots, instance}, {slot->ids, false});
        return *slot;
    }
    std::uint32_t AddModel(int key) {
        models[key] = std::make_unique<Model>();
        return models[key]->id = driver.Create();
    }
    void SendCell(std::uint32_t thing, std::uint32_t texture, int at) {   // a ground texture for the drawing; 0: nothing there any more
        auto* cells = new scene::StaticCells;
        scene::GroundCell cell;
        cell.present = texture != 0;
        cell.texture = texture;
        cell.zoom = static_cast<std::uint8_t>(at);
        cells->cells.emplace_back(thing, cell);
        cells->uses.Add(texture);
        statics.drawing.link.Remove(statics.drawing.link.Insert(cells, 1));
        statics.drawing.link.Publish();
    }
    bool Alive(std::uint32_t id) const { return backend.alive.count(id) != 0; }
    bool Drawable(std::uint32_t instance) {
        scene::TextureKey last;
        return table.Ask({kLots, instance}, last, {}, [](const scene::TextureKey&) { return false; }) != nullptr;
    }
};

// Textures go in play, and only those that neither side uses.
void TestPlay(Game& game) {
    std::uint32_t model = 0, heldModel = 0, lit = 0, unused = 0, used = 0, shown = 0, otherZoom = 0;
    game.StepWith([&] {
        model = game.AddModel(1), heldModel = game.AddModel(2), lit = game.AddModel(3);
        game.models[2]->hold.uses = 1;
        game.models[1]->lit = game.models[3].get();
        game.models[3]->hold.uses = 1;   // the first one's
        unused = game.LookUp(1).ids[0], used = game.LookUp(2).ids[0], shown = game.LookUp(3).ids[0], otherZoom = game.LookUp(4).ids[0];
        game.lots[2]->binding.uses = 1;
        game.SendCell(3, shown, 4), game.SendCell(4, otherZoom, 2);
    });
    game.Frame();
    game.Pass();
    CHECK(game.backend.destroyed.empty() && game.Drawable(1));   // looked up since the pass before
    game.Pass();
    CHECK(!game.Alive(model) && !game.models.count(1) && game.Alive(heldModel) && game.Alive(lit));
    CHECK(!game.Alive(unused) && !game.lots.count(1) && !game.Alive(otherZoom) && !game.lots.count(4) && !game.statics.drawing.Names(otherZoom));
    CHECK(game.Alive(used) && game.Alive(shown) && game.Drawable(2) && game.Drawable(3));
    CHECK(!game.Drawable(1) && !game.Drawable(4));
    game.Play(2);   // asked for in vain: they are loaded again
    CHECK(game.Drawable(1) && game.Drawable(4) && game.loads == 6);
    CHECK(game.statics.freed == 0);   // the other thread's way
    game.StepWith([&] { game.SendCell(3, 0, 0), game.lots[1]->hold.pinned = game.lots[4]->hold.pinned = true; });
    game.Frame();
    game.Pass();   // the drawing named it in the pass before
    CHECK(game.Alive(shown) && !game.Alive(lit));
    game.Pass();
    CHECK(!game.Alive(shown) && !game.lots.count(3));
}

// Between the two halves the city looks a texture up again: it stays, its number is good, and the drawing hears of it anew.
void TestTakenBack(Game& game) {
    for (const bool answered : {false, true}) {
        std::uint32_t id = 0;
        game.StepWith([&] { id = game.LookUp(10).ids[0]; });
        game.Frame();
        game.Pass();
        const int loads = game.loads;
        game.StepWith([&] { game.release.Ask(); });   // offered in this step
        const auto takes = [&] { CHECK(game.LookUp(10).ids[0] == id); };
        if (answered) {
            game.Frame();   // the drawing lets it go
            CHECK(!game.Drawable(10));
            game.StepWith(takes);
        } else {
            game.Picture();
            CHECK(game.Drawable(10));   // not before it was asked
            game.StepWith(takes);
        }
        game.Frame();
        game.Play();
        CHECK(game.Alive(id) && game.lots.count(10) && game.Drawable(10) && game.loads == loads);
    }
}

// The picture that is kept names a texture by its number: it is deleted with the next one, and until then the number is nobody else's.
void TestKeptPicture(Game& game) {
    std::uint32_t id = 0, next = 0;
    game.StepWith([&] { id = game.LookUp(20).ids[0]; });
    game.Frame();
    game.Pass();
    game.StepWith([&] { game.release.Ask(); });
    game.Frame();
    game.StepWith();   // the answer, and the delete
    game.queue.Run();
    CHECK(game.Alive(id));
    game.StepWith([&] { CHECK(!game.lots.count(20)); next = game.LookUp(20).ids[0]; });
    CHECK(next != id && game.Alive(id));
    game.Frame();
    CHECK(!game.Alive(id) && game.Alive(next) && game.Drawable(20));
}

// Out and in again loads each lot texture once, though a pass comes by at each zoom.
void TestZoomAndBack(Game& game) {
    std::uint32_t near = 0;
    const int before = game.loads;
    const auto look = [&](int zoom) {
        game.StepWith([&, zoom] {
            game.zoom = zoom;
            const std::uint32_t id = game.LookUp(30 + static_cast<std::uint32_t>(zoom)).ids[0];
            game.SendCell(30, id, zoom);
            if (zoom != 4) return;
            CHECK(near == 0 || near == id);
            near = id;
        });
        game.drawn = zoom;
        game.Frame();
    };
    for (int i = 0; i < 3; ++i) {
        look(4), game.Pass();
        look(2), game.Pass();
    }
    look(4);
    CHECK(game.loads == before + 2 && game.Alive(near) && game.Drawable(34));
    game.StepWith([&] { game.SendCell(30, 0, 0); });
    game.Frame();
}

// The city goes while the drawing is asked: that pass ends, and the next one is this thread's alone; with the next city it is the two threads' again.
void TestCityGoes(Game& game, std::optional<WithoutCity>& open) {
    std::uint32_t id = 0;
    game.StepWith([&] { id = game.LookUp(40).ids[0]; });
    game.Frame();
    game.Pass();
    game.StepWith([&] { game.release.Ask(); });
    game.Frame();   // out of the drawing's table; the city has not heard of it
    open.reset();   // by name: a leave
    game.release.Here(&game.statics, game.zoom, game.driver);
    CHECK(game.lots.count(40) && game.statics.freed == 0);   // its thread has a city: it stands still
    platform::SetCityUp(false);
    platform::PictureTaken(false);
    game.release.Here(&game.statics, game.zoom, game.driver);
    CHECK(game.lots.count(40) && game.statics.freed == 0);   // given up
    game.release.Missed({kLots, 40});
    game.LookUp(40);
    game.table.Acquire([](const scene::Handle&) {});
    CHECK(game.Drawable(40));   // told again
    game.release.Ask();
    game.release.Here(&game.statics, game.zoom, game.driver);
    CHECK(game.lots.count(40) && game.statics.freed == 1);
    game.release.Ask();
    game.release.Here(&game.statics, game.zoom, game.driver);
    CHECK(!game.lots.count(40) && !game.Alive(id) && !game.Drawable(40));   // at once: no picture is kept
    platform::SetCityUp(true);
    open.emplace();
    game.StepWith([&] { id = game.LookUp(41).ids[0]; });
    game.Frame();
    game.Pass(), game.Pass();
    CHECK(!game.Alive(id) && game.statics.freed == 2);
}

// The mod off: one call makes the whole pass, in the original order, and nobody is asked.
void TestAlone() {
    Game game;
    game.textures.Init();
    const std::uint32_t lot = game.LookUp(1).ids[0], model = game.AddModel(1);
    game.table.Acquire([](const scene::Handle&) {});
    for (int i = 0; i < 2; ++i) {
        CHECK(game.backend.destroyed.empty() && game.statics.freed == i);
        game.release.Ask();
        game.release.Here(&game.statics, 4, game.driver);
    }
    CHECK((game.backend.destroyed == std::vector<std::uint32_t>{model, lot}) && game.lots.empty() && game.models.empty());
    CHECK(!game.table.Asked() && !game.Drawable(1));
    game.release.Here(&game.statics, 4, game.driver);
    CHECK(game.statics.freed == 2);   // over
}

}  // namespace

int main() {
    platform::MarkMainThread();
    TestAlone();
    {
        Game game;
        game.textures.Init();
        game.statics.drawing.link.BeginEpoch(1);
        platform::CityStartWorker(platform::SimThreadMode::Normal, &game);
        {
            std::optional<WithoutCity> open(std::in_place);
            TestPlay(game);
            TestTakenBack(game);
            TestKeptPicture(game);
            TestZoomAndBack(game);
            TestCityGoes(game, open);
        }
        platform::CityShutdownRelease();
        game.statics.drawing.Drop();
        game.statics.drawing.link.FreeReturned([](scene::StaticResource* r) { delete static_cast<scene::StaticCells*>(r); });
    }
    std::printf("%s\n", failures ? "FAILED" : "texture release: all checks passed");
    return failures ? 1 : 0;
}
