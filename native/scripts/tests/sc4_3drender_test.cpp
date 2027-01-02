// cSC43DRender (src/sc4/Render3D.*): lifecycle, reference counting, interface queries, static driver plumbing, Init /
// Shutdown, render properties, clip / camera wiring, view-object lists, dirty rectangles, backing-store flags, screen
// shake and the stream round trip, against a recording driver and host.
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <sstream>
#include <set>
#include <string>
#include <thread>
#include <typeinfo>
#include <utility>
#include <vector>

#include <unistd.h>

#include "app/PlotWindows.h"
#include "city_owner.h"
#include "app/ToolDialog.h"
#include "fake_gdriver.h"
#include "app/InputQueue.h"
#include "gz/Buffer.h"
#include "jobs/ParallelRunner.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CellTextureModel.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/ModelBackgroundLoader.h"
#include "sc4/ModernCamera.h"
#include "sc4/OccupantManager.h"
#include "platform/PictureCount.h"
#include "render/gd/CityCards.h"
#include "render/scene/CityBase.h"
#include "render/gd/TextureTable.h"
#include "render/scene/GroundDrawing.h"
#include "sc4/MotionLog.h"
#include "sc4/Render3D.h"
#include "sc4/StaticScene.h"
#include "sc4/SCProperty.h"
#include "sc4/ViewUtilities.h"
#include "rz/cRZString.h"
#include "rz/cRZVariant.h"
#include "s3d/Camera.h"
#include "sc4/CameraControl.h"

using namespace sc4;
// The model maker's side of the loader is the test's own (FakeLoaderHost); the loader's link needs the names.
void sc4::cSC4ModelMaker::LoadOccupantModelsForZoomAndRotation(sc4::cISC4Occupant*, int, int) {}
std::uint32_t sc4::cSC4ModelMaker::AddRef() { return 1; }
std::uint32_t sc4::cSC4ModelMaker::Release() { return 1; }

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct sc4::HoldsMail {   // the camera's mail, by this thread while the work is done: as where it is put aside in the middle of it
    static void While(cSC43DRender& render, const std::function<void()>& work) { CHECK(render.mail_.Try([&](auto&) { work(); })); }
};

namespace {
bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

int gLiveViewObjects = 0;

struct FakeStore final : gd::IBackingStore {
    bool exists = false, none = false;   // none: there is no room for it
    std::uint32_t width = 0, height = 0;
    int creates = 0, destroys = 0;
    int saves = 0, restores = 0;
    int lastSaveSrcX = 0, lastSaveSrcY = 0, lastSaveWidth = 0, lastSaveHeight = 0, lastSaveDstX = 0, lastSaveDstY = 0;
    int lastRestoreSrcX = 0, lastRestoreSrcY = 0, lastRestoreWidth = 0, lastRestoreHeight = 0;
    int lastRestoreDstX = 0, lastRestoreDstY = 0;
    bool Create(std::uint32_t w, std::uint32_t h) override {
        width = w;
        height = h;
        exists = !none;
        ++creates;
        return exists;
    }
    void Destroy() override {
        exists = false;
        ++destroys;
    }
    bool Exists() const override { return exists; }
    std::function<void(int w, int h)> shifted;   // a restore that is not at its own place
    std::function<void(bool save, bool whole)> copied;
    std::vector<int> frame, stored;           // the pixels, where a test looks at them
    std::array<std::vector<int>, kSeconds> others;
    std::array<bool, kSeconds> has{};
    int scale = 1;                            // of them to the view's own; 1: the store moves by those
    bool MovesByFramePixels() const override { return scale != 1; }
    void RestoreMovedByFramePixels(int x, int y) override {
        const int wide = int(width) * scale, high = 480 * scale, w = wide - std::abs(x), h = high - std::abs(y);
        const int from[2] = {std::max(0, -x), std::max(0, -y)}, to[2] = {std::max(0, x), std::max(0, y)};
        for (int row = 0; row < h; ++row) std::copy_n(&stored[(from[1] + row) * wide + from[0]], w, &frame[(to[1] + row) * wide + to[0]]);
        if (out > 0) farAt = {x, y}, ++fars;
        else restoreLog.push_back({from[0], from[1], w, h, to[0], to[1]});
    }
    bool room = true, &seconds = has[0];      // for a second picture; there is one
    int most = 1;                             // there is room for so many of them
    int makes = 0;                            // calls of MakeSecond for the first
    int out = 0, fars = 0;                    // the number of the one that is in the stored one's place; so many restores were a kept picture's,
    std::array<int, 2> farAt{};               // ... the last one moved so
    bool CanMakeSecond() const override { return room; }
    std::function<void(bool exchange)> beside;
    bool MakeSecond(int number, bool copies) override {
        makes += number == 0;
        if (!room || number >= most) return false;
        if (!has[number]) others[number].assign(stored.size(), -1);
        if (copies) others[number] = stored;
        if (copies && beside) beside(false);
        return has[number] = true;
    }
    void ExchangeSecond(int number) override {
        CHECK(has[number]);
        std::swap(stored, others[number]);
        out = out == number ? 0 : number;
        if (number == 0 && beside) beside(true);
    }
    void DropSecond(int number) override { has[number] = false; }
    void Copy(const std::vector<int>& from, std::vector<int>& to, int srcX, int srcY, int w, int h, int dstX, int dstY) {
        for (int y = 0; y < h * scale && !frame.empty(); ++y)
            for (int x = 0; x < w * scale; ++x) to[(dstY * scale + y) * int(width) * scale + dstX * scale + x] = from[(srcY * scale + y) * int(width) * scale + srcX * scale + x];
    }
    void SaveFromFrame(int srcX, int srcY, int w, int h, int dstX, int dstY) override {
        if (!exists) return;
        Copy(frame, stored, srcX, srcY, w, h, dstX, dstY);
        if (copied) copied(true, w == 640 && h == 480 && srcX == 0 && srcY == 0 && dstX == 0 && dstY == 0);
        ++saves;
        lastSaveSrcX = srcX;
        lastSaveSrcY = srcY;
        lastSaveWidth = w;
        lastSaveHeight = h;
        lastSaveDstX = dstX;
        lastSaveDstY = dstY;
    }
    std::vector<std::array<int, 6>> restoreLog;   // every restore: source x, y, width, height, destination x, y
    void RestoreToFrame(int srcX, int srcY, int w, int h, int dstX, int dstY) override {
        if (!exists) return;
        Copy(stored, frame, srcX, srcY, w, h, dstX, dstY);
        if (shifted && (srcX != dstX || srcY != dstY)) shifted(w, h);
        if (copied) copied(false, w == 640 && h == 480 && srcX == 0 && srcY == 0 && dstX == 0 && dstY == 0);
        ++restores;
        restoreLog.push_back({srcX, srcY, w, h, dstX, dstY});
        lastRestoreSrcX = srcX;
        lastRestoreSrcY = srcY;
        lastRestoreWidth = w;
        lastRestoreHeight = h;
        lastRestoreDstX = dstX;
        lastRestoreDstY = dstY;
    }
};

struct FakeViewObject final : cISC4ViewObject3D {
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override {
        if (refs > 1) return --refs;
        --gLiveViewObjects;
        refs = 0;
        return 0;
    }
    std::function<void(SC4DrawContext&)> draw;
    void DrawViewObject(SC4DrawContext& context) override { if (draw) draw(context); }
    static FakeViewObject* Make() {
        ++gLiveViewObjects;
        return new FakeViewObject();
    }
};

struct FakeModel final : s3d::cIS3DModelInstance, IKeptDraw {
    std::uint32_t refs = 1;
    std::int32_t properties = 0;
    cS3DBoundingBox worldBox;
    cS3DTransform transform;
    int transformWrites = 0, passesDrawn = 0;
    bool transformBox = false;   // worldBox is the model's own box; its world box is worked out from the transform
    void* customData = nullptr;
    s3d::SC4DrawAttributes attributes;
    bool follows = false;   // its box follows the view, and it tells nobody (an animated sprite's)
    bool onlyReads = false;
    int asks = 0, partAsks = 0;   // for its world box, and those of them in a part of a parallel pass
    bool OnlyReads() const override { return onlyReads; }
    int draws = 0;
    int highlightDraws = 0;
    int drawResult = 1;
    bool zoomed = false;           // kKept: another texture at each zoom
    std::function<void()> drawn;   // its draw calls it
    // what its draw does with the context (the moving models' test)
    enum Look { kSilent, kPlain, kSprite, kCalls, kKept } look = kSilent;
    int id = 0, passes = 1;
    std::uint32_t texture = 0, sortValue = 0;
    const void* binding = &texture;
    cS3DVector3 light{1, 1, 1};
    s3d::cS3DMeshAndMaterial records;
    void SetLook(Look value) {
        look = value;
        texture = static_cast<std::uint32_t>(id);
        records.Meshes().resize(1);
        records.Materials().resize(1);
        s3d::cS3DMaterial material;
        material.flags = 0x20 | 0x100 | 0x2;
        material.layerCount = 1;
        material.layers[0].texture = reinterpret_cast<std::uint64_t>(&binding);
        std::memcpy(records.Material(0).data(), &material, sizeof material);
    }
    scene::Sprite SpriteNow() const {
        scene::Sprite sprite;
        for (int i = 0; i < 4; ++i) sprite.vertices[i] = {transform.translation[0], static_cast<float>(i), 0.0f, 0xffffffffu, 0.0f, 0.0f};
        sprite.texture = texture;
        sprite.attributes = attributes;
        return sprite;
    }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return refs > 1 ? --refs : 0; }
    cIGZUnknown* owner = nullptr;
    cIGZUnknown* GetOwner() override { return owner; }
    void SetOwner(cIGZUnknown*) override {}
    void* GetCustomData() override { return customData; }
    void SetCustomData(void* data) override { customData = data; }
    void GetBounds(cS3DBoundingBox& out) override { out = worldBox; }
    void GetWorldBounds(cS3DBoundingBox& out) override {
        ++asks;
        if (jobs::InParallelChunk()) ++partAsks;
        out = worldBox;
        if (transformBox) SC4ViewUtilities::TransformBoundingBox(transform, out);
    }
    void GetTransform(cS3DTransform& out) override { out = transform; }
    void SetTransform(const cS3DTransform& value) override { transform = value; ++transformWrites; }
    bool pickHit = false;
    int picks = 0;
    float pickDistance = 0.0f;   // the context's distance when the renderer asked
    float radius = 0.0f;         // over 0: a ray that comes so near to where it stands hits it
    float behind = 0.0f;         // ... or, a sprite, so far from there along x (IMoverModels::SpriteBehind)
    cS3DVector3 pickDirection{};
    bool Pick(cSC4PickContext* context) override {
        ++picks;
        if (context) pickDistance = context->maxDistance, pickDirection = context->direction;
        if (radius <= 0.0f) return pickHit;
        const float *const at = transform.translation, *const from = &context->origin.x, *const to = &context->direction.x;
        double along = 0.0, length = 0.0, far = 0.0;
        for (int i = 0; i < 3; ++i) {
            const double d = static_cast<double>(at[i]) + static_cast<double>(i == 0 ? behind : 0.0f) - static_cast<double>(from[i]), u = static_cast<double>(to[i]);
            along += d * u, length += u * u, far += d * d;
        }
        along /= std::sqrt(length);
        if (far - along * along > static_cast<double>(radius * radius) || along >= static_cast<double>(context->maxDistance)) return false;
        context->maxDistance = static_cast<float>(along);
        return true;
    }
    std::vector<const FakeModel*>* drawOrder = nullptr;   // where the draws without highlight are written down
    int Draw(SC4DrawContext* context, bool highlight) override {
        ++draws;
        if (drawn) drawn();
        if (highlight) ++highlightDraws;
        else if (drawOrder) drawOrder->push_back(this);
        if (look == kPlain) {
            context->RenderModelInstance(this, &records, &attributes, highlight);
            return 1;
        }
        if (look == kSprite) {
            if (highlight) return 1;
            scene::Sprite sprite = SpriteNow();
            sprite.light = context->LightOf(this);
            context->SubmitSprite(sprite);
            return 1;
        }
        if (look == kCalls) {
            const float vertices[3][4] = {{static_cast<float>(id)}, {1.0f}, {2.0f}};   // gone when the draw is over
            context->SetModelTransform(transform);
            context->SetTexture((highlight ? 50000 : 10000) + id * 20 + context->RenderPass(), 0);
            context->DrawPrims(0, 1, 3, vertices);
            return !highlight && ++passesDrawn % passes != 0 ? 2 : 1;
        }
        if (look == kKept) {   // lit where it stands, under a texture laid over the screen
            const cS3DVector3 up{0.0f, 1.0f, 0.0f}, tint{1.0f, 0.5f, 1.0f};
            float at[3] = {transform.translation[0], 3.0f, transform.translation[2]};
            const cS3DVector3 place{at[0], at[1], at[2]};
            if (!context->ShadeAhead(up, &place, tint)) {
                const cS3DVector3 l = lightAt ? lightAt(up, place) : cS3DVector3{1.0f, 1.0f, 1.0f};
                context->SetShade(cS3DVector3{l.x * tint.x, l.y * tint.y, l.z * tint.z});
            }
            if (!context->ProjectAhead(at, 0.1f)) {
                project(at);
                context->SetTexTransform4(scene::ProjectedTexture(at, 0.1f), 0);
            }
            context->SetModelTransform(transform);
            context->SetTexture(static_cast<int>(30000 + texture * 20) + context->RenderPass() + (zoomed ? 1000000 * (1 + context->Zoom()) : 0), 0);
            context->DrawPrims(0, 1, 1, transform.translation);
            context->ClearTexTransform(0);
            return ++passesDrawn % passes != 0 ? 2 : 1;
        }
        return drawResult;
    }
    std::int32_t GetProperties() override { return properties; }
    void SetProperties(std::int32_t value) override { properties = value; }
    s3d::SC4DrawAttributes GetDrawAttributes() const override { return attributes; }
    void SetDrawAttributes(const s3d::SC4DrawAttributes&) override {}
    void GetSortValue(std::uint32_t& out) const override { out = sortValue; }
    s3d::cIS3DResModel* GetResModel() const override { return nullptr; }
    static inline std::function<cS3DVector3(const cS3DVector3&, const cS3DVector3&)> lightAt;   // as the city gives them
    static inline std::function<void(float*)> project;
    bool AddDrawState(const SC4DrawContext& context, DrawState& state) override {
        if (zoomed) state.Add(context.Zoom());
        state.Add(transform);
        state.Add(texture);
        return look == kKept;
    }
};

struct FakeCar final : cIGZUnknown {   // an automaton
    scene::MovingMark mark;
    FakeModel *model = nullptr, *copy = nullptr;
    std::uint8_t flags = 0;
    float heading[3] = {};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
};

struct FakeBuilding final : cIGZUnknown {   // an owner that is no automaton
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
} g_building;

// The model maker's part of the dynamic view's scene: the records of the fake models, and how many copies are out.
struct FakeMovers final : IMoverModels {
    int out = 0;
    bool drives = false;
    bool Drives() override { return drives; }
    static FakeModel& Model(s3d::cIS3DModelInstance* model) { return *dynamic_cast<FakeModel*>(model); }
    const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) override {
        return !IsCell(model) && Model(model).look == FakeModel::kPlain ? &Model(model).records : nullptr;
    }
    scene::MoverResource* Take(s3d::cIS3DModelInstance*, const s3d::cS3DMeshAndMaterial& r) override {
        ++out;
        auto* copy = new scene::MoverResource;
        copy->meshes.push_back(r.Mesh(0));
        copy->materials.push_back(r.Material(0));
        return copy;
    }
    void Free(scene::MoverResource* copy) override { --out; delete copy; }
    scene::MovingMark* ReadPlace(cIGZUnknown* owner, scene::MovingPlace& out, const s3d::cIS3DModelInstance*& copy) override {
        if (owner == &g_building) return nullptr;
        FakeCar& car = *dynamic_cast<FakeCar*>(owner);
        out.type = static_cast<std::uint32_t>(car.model->id);
        out.flags = car.flags;
        std::copy_n(car.model->transform.translation, 3, out.place);
        std::copy_n(car.heading, 3, out.heading);
        copy = car.copy;
        return &car.mark;
    }
    bool IsSprite(s3d::cIS3DModelInstance* model) override { return !IsCell(model) && Model(model).look == FakeModel::kSprite; }
    cS3DVector3 SpriteBehind(s3d::cIS3DModelInstance* model) override { return {Model(model).behind, 0.0f, 0.0f}; }
    bool ReadSprite(s3d::cIS3DModelInstance* model, SC4DrawContext&, bool, scene::Sprite& out) override {
        out = Model(model).SpriteNow();
        return true;
    }
    bool IsCell(s3d::cIS3DModelInstance* model) override { return typeid(*model) == typeid(sc4::cSC4CellTextureModel); }
    bool ReadCell(s3d::cIS3DModelInstance* model, bool again, std::uint32_t& told, bool liveToo, scene::GroundCell& out) override {
        return dynamic_cast<sc4::cSC4CellTextureModel&>(*model).ReadRecord(again, told, liveToo, out);
    }
    void CellDrawn(s3d::cIS3DModelInstance* model, const scene::GroundCell& cell) override { dynamic_cast<sc4::cSC4CellTextureModel*>(model)->DrawnFromRecord(cell); }
    void ReadyCell(scene::GroundCell& cell, int zoom) override { sc4::cSC4CellTextureModel::ReadyRecord(cell, zoom); }
    int DrawCell(SC4DrawContext& context, scene::GroundCell& cell) override { return sc4::cSC4CellTextureModel::DrawRecord(context, cell); }
};

// What the motion log holds after the moving view's test: read back from its file. In the last two pictures `silent` draws nothing, and
// `copy`, which has no owner, is the see-through copy of the last car.
// How far along x from its packet's place the last picture drew each type.
std::vector<std::vector<sc4::MotionLog::Thing>> LoggedThings(const sc4::MotionLog& log) {   // by picture
    using Log = sc4::MotionLog;
    const std::string path = (std::filesystem::temp_directory_path() / ("motionlog-" + std::to_string(getpid()))).string();
    CHECK(log.Write(path));
    std::ifstream in(path, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    std::filesystem::remove(path);
    std::vector<std::vector<Log::Thing>> out(log.Pictures());
    const std::size_t pictures = 24 + log.Packets() * sizeof(Log::Packet), things = pictures + log.Pictures() * sizeof(Log::Picture);
    for (std::size_t i = 0; i < out.size(); ++i) {
        Log::Picture picture;
        std::memcpy(&picture, bytes.data() + pictures + i * sizeof picture, sizeof picture);
        out[i].resize(picture.count);
        if (picture.count != 0) std::memcpy(out[i].data(), bytes.data() + things + picture.first * sizeof(Log::Thing), picture.count * sizeof(Log::Thing));
    }
    return out;
}
std::map<std::uint32_t, float> DrawnMoves(const sc4::MotionLog& log) {   // of the last picture
    std::map<std::uint32_t, float> moves;
    const auto things = LoggedThings(log);
    for (const sc4::MotionLog::Thing& thing : things.back()) moves[thing.type] = thing.drawn[0] - thing.packet[0];
    return moves;
}

void CheckMotionFile(const sc4::MotionLog& log, std::size_t inView, const std::vector<FakeCar>& cars, const FakeModel& silent, const FakeModel& copy) {
    using Log = sc4::MotionLog;
    const std::string path = (std::filesystem::temp_directory_path() / ("motionlog-" + std::to_string(getpid()))).string();
    CHECK(log.Write(path));
    std::ifstream in(path, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    std::filesystem::remove(path);
    std::uint32_t counts[4] = {};
    CHECK(bytes.size() > 24 && bytes.starts_with("OCBMOTN2"));
    std::memcpy(counts, bytes.data() + 8, 16);
    std::vector<Log::Packet> packets(counts[0]);
    std::vector<Log::Picture> pictures(counts[1]);
    std::vector<Log::Thing> things(counts[2]);
    const std::size_t sizes[3] = {counts[0] * sizeof(Log::Packet), counts[1] * sizeof(Log::Picture), counts[2] * sizeof(Log::Thing)};
    CHECK(bytes.size() == 24 + sizes[0] + sizes[1] + sizes[2] && counts[3] == 0 && counts[0] == 5 && counts[1] == 5);
    if (bytes.size() == 24 + sizes[0] + sizes[1] + sizes[2] && counts[0] == 5 && counts[1] == 5) {
        std::memcpy(packets.data(), bytes.data() + 24, sizes[0]);
        std::memcpy(pictures.data(), bytes.data() + 24 + sizes[0], sizes[1]);
        std::memcpy(things.data(), bytes.data() + 24 + sizes[0] + sizes[1], sizes[2]);
        const std::uint32_t kinds[5] = {Log::Packet::kStep, 0, Log::Packet::kStep | Log::Packet::kLeftOut, Log::Packet::kStep, 0};
        for (int i = 0; i < 5; ++i) CHECK(packets[i].kind == kinds[i] && packets[i].rows == 80 && (i == 0 || packets[i].number > packets[i - 1].number));
        const std::uint32_t from[5] = {0, 0, 1, 1, 3};   // the packet each picture was drawn from: not the one that was left out
        for (int i = 0; i < 5; ++i) CHECK(pictures[i].packet == from[i] && (i == 0 || pictures[i].at > pictures[i - 1].at));
        for (int i = 0; i < 5; i += 2) CHECK(pictures[i].at == packets[from[i]].taken);   // it took that one, and says the time it is drawn for
        const Log::Picture& first = pictures[0];
        CHECK(first.first == 0 && first.count > 0 && first.others > 0 && pictures[1].first == first.count);
        std::set<int> looks;
        std::set<std::uint32_t> highlighted;
        const auto check = [&](const Log::Picture& picture) {
            std::set<std::uint32_t> models;
            const Log::Thing* itsCopy = nullptr;
            for (std::uint32_t i = 0; i < picture.count; ++i) {
                const Log::Thing& thing = things[picture.first + i];
                const FakeCar& car = cars[thing.type - 1];
                const float* place = car.model->transform.translation;
                CHECK(thing.number == car.mark.number && std::equal(thing.newest, thing.newest + 3, place));
                if (thing.extra == Log::Thing::kHighlight) {   // written down, as every highlight: where, is not known
                    CHECK(highlighted.insert(thing.type).second && std::isnan(thing.drawn[0]) && std::isnan(thing.packet[2]));
                    continue;
                }
                if (thing.extra == Log::Thing::kCopy) {
                    CHECK(!itsCopy && &car == &cars.back());
                    itsCopy = &thing;
                    continue;
                }
                CHECK(thing.extra == 0 && models.insert(thing.type).second);   // once a picture, however many passes it has
                if (car.model == &silent) continue;   // by now
                const float corners[3] = {place[0], 1.5f, 0.0f};   // of SpriteNow: their middle, not the car's place
                const auto look = car.model->look;
                if (look == FakeModel::kPlain || look == FakeModel::kSprite) CHECK(std::equal(thing.drawn, thing.drawn + 3, look == FakeModel::kPlain ? place : corners));
                else CHECK(std::isnan(thing.drawn[0]) && std::isnan(thing.packet[0]));
                looks.insert(look);
            }
            return std::pair{models, itsCopy};
        };
        const auto [before, none] = check(first);
        CHECK(looks == std::set<int>({FakeModel::kPlain, FakeModel::kSprite, FakeModel::kCalls, FakeModel::kKept}) && !none);
        CHECK(highlighted == std::set<std::uint32_t>({3}));   // of the four one has a mesh with nothing in it, and two are sprites: not drawn highlighted
        CHECK(first.count + first.others == inView + 1);
        highlighted.clear();
        const auto [after, itsCopy] = check(pictures[4]);
        CHECK(before.contains(static_cast<std::uint32_t>(silent.id)) && !after.contains(static_cast<std::uint32_t>(silent.id)) && after.size() + 1 == before.size());
        CHECK(itsCopy && itsCopy->drawn[0] == copy.transform.translation[0] && pictures[4].others + 1 == first.others);
    }
    CHECK(!log.Write(path + "-no/such"));
}

// The ground textures' city: a texture per zoom for some, every third lot locked, the light of the drawing's own copy.
struct FakeCells final : sc4::ICellTextureModelHost {
    const scene::GroundDrawing* light = nullptr;
    std::map<std::uint32_t, std::pair<std::uint32_t, sc4::CellTextureBinding>> bindings;
    bool LockedLotAltitude(int x, int z, float& altitude) override { altitude = 3.0f; return (x + z) % 3 == 0; }
    void CellCornerAltitudes(int, int, float out[4]) override { out[0] = out[1] = out[2] = out[3] = 0.0f; }
    void DrawTerrainQuad(SC4DrawContext& context, int x, int z, const float uvs[8], float alpha, bool) override {
        const float all[4] = {static_cast<float>(x * 1000 + z), uvs[0], uvs[1], alpha};
        context.DrawPrims(0, 1, 1, all);
    }
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t instance) override {
        if (instance % 16 == 2) return nullptr;
        auto& [id, binding] = bindings[instance];
        id = 70000 + instance;
        binding = {&id, 1, instance % 32 >= 16};
        return &binding;
    }
    bool late = false;   // the drawing's table has none of them yet
    bool DrawnTexture(std::uint32_t instance, sc4::CellTextureBinding& out) override {
        out.late = late;
        return !late && ICellTextureModelHost::DrawnTexture(instance, out);
    }
    bool LightColor(const cS3DVector3& at, const cS3DVector3& normal, std::uint8_t rgb[3]) override {
        const cS3DVector3 colour = light->LightColorAt(normal, at);
        rgb[0] = scene::LightByte(colour.x); rgb[1] = scene::LightByte(colour.y); rgb[2] = scene::LightByte(colour.z);
        return true;
    }
};

// Writes down what reaches the driver, and can hold a draw until a tick of the simulation thread is over.
struct LogDriver final : sc4test::FakeGDriver {
    std::string log;
    const float* vertices = nullptr;
    int waitTexture = -1;
    std::function<bool()> done;
    std::function<void()> meanwhile;   // once, in the middle of the part of the picture that is drawn without the city
    void Add(const char* name, const float* values, int count) {
        log += name;
        char text[32];
        for (int i = 0; i < count; ++i) {
            std::snprintf(text, sizeof text, " %.9g", static_cast<double>(values[i]));
            log += text;
        }
        log += '\n';
    }
    int VertexFormatStride(gd::eGDVertexFormat) const override { return 16; }
    void InterleavedArrays(gd::eGDVertexFormat, int, const void* data) override { vertices = static_cast<const float*>(data); }
    void DrawArrays(gd::eGDPrimType, int first, int) override { Add("draw", vertices + first * 4, 1); }
    void SetTexture(std::uint32_t texture, std::uint32_t) override {
        if (static_cast<int>(texture) == waitTexture && done)
            for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const float value = static_cast<float>(texture);
        Add("texture", &value, 1);
        if (!platform::tPreparingPicture || !meanwhile) return;
        platform::tPreparingPicture = false;   // as the simulation thread
        std::exchange(meanwhile, nullptr)();
        platform::tPreparingPicture = true;
    }
    void ColorMultiplier(float r, float g, float b) override { const float v[3] = {r, g, b}; Add("colour", v, 3); }
    void AlphaMultiplier(float a) override { Add("alpha", &a, 1); }
    void LoadMatrix(const float* matrix) override { Add("matrix", matrix, 16); }
    void TexStageMatrix(const float* matrix, std::uint32_t, std::uint32_t, gd::eGDTexMatFlags) override { Add("texmatrix", matrix, matrix ? 16 : 0); }
    gd::cTextureQueue* textures = nullptr;   // the real table, as cGLGDriver has it
    std::uint32_t CreateTexture(gd::eGDInternalTextureFormat format, std::uint32_t width, std::uint32_t height, std::uint32_t mips, gd::eGDTextureHintFlags hint) override {
        if (!textures) return FakeGDriver::CreateTexture(format, width, height, mips, hint);
        const std::uint32_t id = textures->NewTexture();
        return textures->CreateTexture(id, hint, format, width, height, mips, !platform::OnMainThread()) ? id : 0;
    }
    void DeleteTextures(int count, const std::uint32_t* ids) override {
        for (int i = 0; textures && i < count; ++i) textures->FreeTexture(ids[i], !platform::OnMainThread());
    }
};
// A driver whose card keeps corners (gd::ICityCards), and how often it was asked for that, and what it was given.
struct CardDriver final : sc4test::FakeGDriver, gd::ICityCards {
    bool offers = true;
    int asked = 0, plain = 0, cardDraws = 0, drops = 0;   // plain: draws that are not written down
    std::size_t put = 0;
    gd::CardBytes held;          // what the card says it holds
    float moved[2] = {}, day[3] = {};
    bool Punt(std::uint32_t iid, void* data) override {
        if (iid != gd::kCityCardsExtension) return FakeGDriver::Punt(iid, data);
        ++asked;
        *static_cast<gd::ICityCards**>(data) = this;
        return offers;
    }
    int VertexFormatStride(gd::eGDVertexFormat) const override { return 16; }
    void DrawArrays(gd::eGDPrimType, int, int count) override {
        gd::CardTape* const tape = gd::cardTape;
        if (!tape) return void(++plain);
        if (tape->states.empty()) tape->states.push_back({});
        const auto first = static_cast<std::uint32_t>(tape->indices.size());
        for (int i = 0; i < count; ++i) tape->indices.push_back(static_cast<std::uint32_t>(tape->corners.size())), tape->corners.push_back({});
        tape->runs.push_back({0, first, static_cast<std::uint32_t>(count)});
    }
    std::uint64_t Serial() const override { return 1; }
    void Record(gd::CardTape* tape) override { gd::cardTape = tape; }
    bool Full() const override { return false; }
    void BeginPictures() override {}
    bool Put(std::size_t, const gd::CardCorner*, std::size_t count) override { put += count; return true; }
    std::size_t List(const std::vector<std::uint32_t>& indices, const gd::CardRanges&) override { return indices.size() * sizeof indices[0]; }
    void Look(const gd::CardMove& m, const float (&d)[3]) override { moved[0] = m.add[0][3], moved[1] = m.add[1][3], std::copy_n(d, 3, day); }
    void Draw(const gd::CardRun*, std::size_t, const std::vector<gd::CardState>&) override { ++cardDraws; }
    void Drop() override { ++drops; }
    gd::CardBytes Bytes() const override { return held; }
};
struct NoSurfaces final : gd::ITextureBackend {
    bool CreateSurface(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return true; }
    void DestroySurface(std::uint32_t) override {}
    bool UploadLevel(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*, bool) override { return true; }
};

struct FakeLighting final : IS4LightingManager {
    bool hills = false;
    bool HillShadows() const override { return hills; }
    int globals = 0, asked = 0;
    std::uint64_t revision = 0;
    const scene::GroundDrawing* scene = nullptr;   // the light the drawing has a copy of: this one gives the same
    cS3DVector3 global{1, 1, 1};
    int* deleted = nullptr;
    ~FakeLighting() override {
        if (deleted) ++*deleted;
    }
    void GetGlobalLight(cS3DVector3& out) override {
        out = global;
        ++globals;
    }
    bool GetModelLight(s3d::cIS3DModelInstance* instance, cS3DVector3& out) override {
        ++asked;
        auto* model = dynamic_cast<FakeModel*>(instance);
        out = model ? model->light : cS3DVector3{1, 1, 1};
        if (model && scene) {
            cS3DBoundingBox box;
            model->GetWorldBounds(box);   // as the scene has it, an icon's too
            out = scene->ModelLight(box, scene::ModelShadow::Model);
        }
        return true;
    }
    std::uint64_t ModelLightRevision() const override { return revision; }
};

struct FakeSettings final : IRender3DSettings {
    bool disablePartialWrites = false;
    bool clipSupported = true;
    bool staticRedraw = true;
    bool dynamicView = true;
    bool viewCleanup = true;
    bool clearPreservesLighting = false;
    bool translatedRebuildsFrustum = true;
    bool shakeEnabled = true;
    int shakeOffsetX = 0;
    int shakeOffsetY = 0;
    int dirtyMaxAge = 10000;
    bool DisablePartialRegionWrites() const override { return disablePartialWrites; }
    bool ClipRectSupported() const override { return clipSupported; }
    int maxZoomAll = 3, maxZoomTerrain = 3, maxZoomBuildings = 3, maxZoomFlora = 3;
    int BackingStoreMaxZoom() const override { return maxZoomAll; }
    int BackingStoreMaxZoomTerrain() const override { return maxZoomTerrain; }
    int BackingStoreMaxZoomBuildingsProps() const override { return maxZoomBuildings; }
    int BackingStoreMaxZoomFlora() const override { return maxZoomFlora; }
    bool StaticViewRedrawOnViewportChange() const override { return staticRedraw; }
    bool DrawDynamicViewEnabled() const override { return dynamicView; }
    bool ViewCleanupEnabled() const override { return viewCleanup; }
    bool ClearViewportPreservesLighting() const override { return clearPreservesLighting; }
    bool TranslatedUpdateRebuildsDrawFrustum() const override { return translatedRebuildsFrustum; }
    bool ScreenShakeEnabled() const override { return shakeEnabled; }
    int ScreenShakeOffsetX() const override { return shakeOffsetX; }
    int ScreenShakeOffsetY() const override { return shakeOffsetY; }
    int DirtyRectangleMaxAgeFrames() const override { return dirtyMaxAge; }
};

struct FakeHost final : IRender3DHost {
    sc4::cSCPropertyHolder properties;
    FakeSettings settings;
    FakeLighting* lighting = nullptr;   // created on demand, owned by the renderer
    int lightingDeleted = 0;
    bool (*shutdownHook)(void*) = nullptr;
    int shutdownRegistrations = 0;
    int lightingCreated = 0;
    void RegisterStaticShutdown(bool (*function)(void*), void*) override {
        shutdownHook = function;
        ++shutdownRegistrations;
    }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
    cISCPropertyHolder* RenderPropertyHolder() override { return &properties; }
    IS4LightingManager* CreateLightingManager() override {
        ++lightingCreated;
        lighting = new FakeLighting();
        lighting->deleted = &lightingDeleted;
        return lighting;
    }
    std::function<void()> ready;
    bool terrainReady = true;   // false: the picture draws its static view with the city
    bool follows = true;        // as the terrain view: not while it is drawn from the terrain itself, and that goes on until it is told
    bool ReadyTerrainForPicture(cSC43DRender&) override { if (ready) std::exchange(ready, nullptr)(); return follows = terrainReady; }
    void FollowGroundCopy() override { follows = true; }
    std::function<void()> finishViews;
    void FinishViewModels() override { if (finishViews) finishViews(); }
    s3d::cIS3DModelInstance* old = nullptr;   // a turn's old models are still going, and this is one of them
    bool TurnWaits() override { return old != nullptr; }
    bool IsOldModel(s3d::cIS3DModelInstance* model) override { return model == old; }
    bool modelsIn = true;
    bool ViewModelsIn() override { return modelsIn; }
    int walksFinished = 0;
    void FinishModelWalks() override { ++walksFinished; }
    int groundBuilds = 0;
    void BuildDrawnGround() override { ++groundBuilds; }
    std::function<void()> viewChanged;
    void DrawnViewChanged() override { if (viewChanged) viewChanged(); }
    IRender3DSettings* Settings() override { return &settings; }
    cSC4RenderProperties* RenderProperties() override { return nullptr; }
    float low = 0.0f, high = 0.0f;
    bool TerrainHeights(float& lowest, float& highest) override { lowest = low, highest = high; return true; }
    float citySize = 0.0f;   // 0: no city
    bool CitySize(float& x, float& z) override {
        if (citySize == 0.0f) return false;
        x = z = citySize;
        return true;
    }
};

// The model loader's side in pieces (sc4/ModelBackgroundLoader.h), as on the simulation thread: one occupant in each cell, and
// making its models takes longer than a piece.
struct FakeLoaderHost final : sc4::IModelBackgroundLoaderHost {
    std::uint64_t clock = 1;
    std::function<void(int)> load;   // the models of the occupant of this cell
    int HardwareLevel() override { return 0; }
    sc4::cISCPropertyHolder* TunablesExemplar(int) override { return nullptr; }
    bool PhysicalMemoryMegabytes(std::uint32_t&, std::uint32_t&) override { return false; }
    std::uint32_t ViewWidth() override { return 1024; }
    bool HasViewUtilities() override { return true; }
    void CitySize(int& x, int& z) override { x = 64; z = 64; }
    void SimulatorHiddenPause() override {}
    void SimulatorHiddenResume() override {}
    void PreloadOccupantModels(sc4::cISC4Occupant*, int, int) override {}
    void ReleasePreloadedModels() override {}
    std::uint64_t NowMicroseconds() override { return clock; }
    std::uint64_t PieceMicroseconds() override { return platform::OnMainThread() ? 0 : 5000; }
    bool CutsSlices() override { return true; }
    void CellOccupants(sc4::cSC4ModelMaker*, const int* cell, sc4::cISC4OccupantFilter*, std::list<sc4::cISC4Occupant*>& out) override {
        out.push_back(reinterpret_cast<sc4::cISC4Occupant*>(static_cast<std::uintptr_t>(cell[0] + 1)));
    }
    void ReleaseCellOccupants(sc4::cSC4ModelMaker*, std::list<sc4::cISC4Occupant*>& list) override { list.clear(); }
    void LoadOccupantModels(sc4::cSC4ModelMaker*, sc4::cISC4Occupant* occupant, int, int) override {
        clock += 6000;
        load(static_cast<int>(reinterpret_cast<std::uintptr_t>(occupant)) - 1);
    }
};

// A recording cIGZOStream: enough for cSC43DRender::Write.
struct FakeOStream final : cIGZOStream {
    std::vector<std::int64_t> ints;
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    int sint16s = 0;
    std::int16_t lastSint16 = 0;
    bool error = false;
    void Flush() override {}
    bool SetSint8(std::int8_t) override { return true; }
    bool SetUint8(std::uint8_t) override { return true; }
    bool SetSint16(std::int16_t value) override {
        ++sint16s;
        lastSint16 = value;
        return true;
    }
    bool SetUint16(std::uint16_t) override { return true; }
    bool SetSint32(std::int32_t value) override {
        ints.push_back(value);
        return true;
    }
    bool SetUint32(std::uint32_t value) override {
        ints.push_back(value);
        return true;
    }
    bool SetSint64(std::int64_t) override { return true; }
    bool SetUint64(std::uint64_t) override { return true; }
    bool SetFloat32(float) override { return true; }
    bool SetFloat64(double) override { return true; }
    bool SetRZCharStr(const char*) override { return true; }
    bool SetGZStr(const cIGZString&) override { return true; }
    bool SetGZSerializable(const cIGZSerializable& object) override { return object.Write(*this); }
    bool SetVoid(const void*, std::uint32_t) override { return true; }
    bool GetError() const override { return error; }
    void SetUserData(cIGZVariant*) override {}
    cIGZVariant* GetUserData() override { return nullptr; }
};

// A cIGZIStream that replays the fixed record cSC43DRender::Read expects.
struct FakeIStream final : cIGZIStream {
    std::vector<std::int32_t> ints;
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    std::size_t next = 0;
    std::int16_t version = 2;
    bool error = false;
    bool Skip(std::uint32_t) override { return true; }
    bool GetSint8(std::int8_t&) override { return false; }
    bool GetUint8(std::uint8_t&) override { return false; }
    bool GetSint16(std::int16_t& value) override {
        value = version;
        return true;
    }
    bool GetUint16(std::uint16_t& value) override {
        value = static_cast<std::uint16_t>(version);
        return true;
    }
    bool GetSint32(std::int32_t& value) override {
        if (next >= ints.size()) return false;
        value = ints[next++];
        return true;
    }
    bool GetUint32(std::uint32_t& value) override {
        std::int32_t raw = 0;
        if (!GetSint32(raw)) return false;
        value = static_cast<std::uint32_t>(raw);
        return true;
    }
    bool GetSint64(std::int64_t&) override { return false; }
    bool GetUint64(std::uint64_t&) override { return false; }
    bool GetFloat32(float&) override { return false; }
    bool GetFloat64(double&) override { return false; }
    bool GetRZCharStr(char*, std::uint32_t) override { return false; }
    bool GetGZStr(cIGZString&) override { return false; }
    bool GetGZSerializable(cIGZSerializable&) override { return false; }
    bool GetVoid(void*, std::uint32_t) override { return false; }
    bool GetError() const override { return error; }
    void SetUserData(cIGZVariant*) override {}
    cIGZVariant* GetUserData() override { return nullptr; }
};

void AddColour(sc4::cSCPropertyHolder& holder, std::uint32_t id, float r, float g, float b, float a) {
    cRZVariant value;
    const float data[4] = {r, g, b, a};
    value.RefFloat32(data, 4);
    holder.AddProperty(id, &value, false);
}

// The model sort's oracle, transcribed register by register from cModelSort<cSortModelsFrontToBack>::sort @ 0x100765366
// (`jbe` skips the swap) and cModelSort<cSortModelsBackToFront>::sort @ 0x10076547c (`jae` skips it).
void ReferenceModelSort(cSC4ModelSortElement* rdi, int esi, bool backToFront) {
    for (;;) {
        if (esi < 2) return;                                      // cmp esi, 2; jl ret
        const int r14d = esi - 1;                                 // lea r14d, [rsi - 1]
        std::swap(rdi[0], rdi[(esi - 1) / 2]);                    // shr/lea/sar: signed (n - 1) / 2; 16-byte swap
        const std::uint32_t r8d = rdi[0].key;                     // mov r8d, [rdi + 8]
        cSC4ModelSortElement* rdx = rdi + 1;                      // lea rdx, [rdi + 0x10]
        int r9d = 0;                                              // xor r9d, r9d
        for (std::uint64_t rcx = static_cast<std::uint32_t>(esi) - 1; rcx != 0; --rcx, ++rdx) {   // add rdx; dec rcx; jne
            if (backToFront ? rdx->key >= r8d : rdx->key <= r8d) continue;   // cmp [rdx + 8], r8d; jae / jbe
            const int rbx = r9d++;                                // movsxd rbx, r9d; inc r9d
            std::swap(rdi[rbx + 1], *rdx);                        // [rdi + rbx*16 + 0x10] <-> [rdx]
        }
        const int r15 = r9d;                                      // movsxd r15, r9d
        cSC4ModelSortElement* rbx = rdi + r15 + 1;                // lea rbx, [rdi + r15*16 + 0x10]
        std::swap(rdi[0], rbx[-1]);
        ReferenceModelSort(rdi, r15, backToFront);                // call sort(rdi, r15d)
        esi = r14d - r15;                                         // sub r14d, r15d
        rdi = rbx;                                                // jmp sort(rbx, r14d)
    }
}

// SortModelList against the oracle: the same permutation (each element's model pointer is its input index, so equal keys
// are told apart) and the order the pass needs (front-to-back = `ascending` = keys high to low).
bool SortsLikeOriginal(const std::vector<std::uint32_t>& keys, bool ascending) {
    std::vector<cSC4ModelSortElement> actual(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
        actual[i].model = reinterpret_cast<s3d::cIS3DModelInstance*>(i + 1);
        actual[i].key = keys[i];
    }
    std::vector<cSC4ModelSortElement> expected = actual;
    SortModelList(actual.data(), static_cast<int>(actual.size()), ascending);
    ReferenceModelSort(expected.data(), static_cast<int>(expected.size()), !ascending);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (actual[i].model != expected[i].model || actual[i].key != expected[i].key) return false;
        if (i > 0 && (ascending ? actual[i - 1].key < actual[i].key : actual[i - 1].key > actual[i].key)) return false;
    }
    return true;
}

// What a picture shows: every draw with the state it was made in, also of those that come out of the backing store.
struct PictureDriver final : sc4test::FakeGDriver {
    std::vector<std::string> frame, stored, second;
    int clip[4] = {0, 0, 640, 480};   // left, top, right, bottom
    void SetViewport() override { FakeGDriver::SetViewport(); std::ranges::copy(std::array{0, 0, 640, 480}, clip); }
    void SetViewport(std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) override {
        FakeGDriver::SetViewport(x, y, w, h);
        std::ranges::copy(std::array{int(x), 480 - int(y + h), int(x + w), 480 - int(y)}, clip);
    }
    std::vector<int>* pixels = nullptr;   // the store's `frame`, where a test looks at it
    void Clear(std::uint32_t mask) override {
        FakeGDriver::Clear(mask);
        if (pixels && clip[2] - clip[0] == 640 && clip[3] - clip[1] == 480) frame.clear();
        for (int y = clip[1]; pixels && !pixels->empty() && (mask & 0x4000) && y < clip[3]; ++y) std::fill(&(*pixels)[y * 640 + clip[0]], &(*pixels)[y * 640] + clip[2], 0);
    }
    int parts = 0;   // copies to or from the store of less than the whole view
    int mode = 0;
    float matrix[2][16] = {};   // modelview, projection
    std::uint32_t texture = 0;
    float colour[4] = {1, 1, 1, 1};
    const float* vertices = nullptr;
    int VertexFormatStride(gd::eGDVertexFormat) const override { return 16; }
    void InterleavedArrays(gd::eGDVertexFormat, int, const void* data) override { vertices = static_cast<const float*>(data); }
    void MatrixMode(gd::eGDMatrixTarget target) override { mode = static_cast<int>(target) == 1; }
    void LoadMatrix(const float* values) override { std::copy(values, values + 16, matrix[mode]); }
    void LoadIdentity() override { for (int i = 0; i < 16; ++i) matrix[mode][i] = i % 5 == 0 ? 1.0f : 0.0f; }
    void SetTexture(std::uint32_t id, std::uint32_t) override { texture = id; }
    void ColorMultiplier(float r, float g, float b) override { colour[0] = r, colour[1] = g, colour[2] = b; }
    void AlphaMultiplier(float a) override { colour[3] = a; }
    void DrawArrays(gd::eGDPrimType, int first, int) override {
        std::string call = "texture " + std::to_string(texture);
        const auto add = [&call](const char* name, const float* values, int count) {
            char text[32];
            call += name;
            for (int i = 0; i < count; ++i) std::snprintf(text, sizeof text, " %.9g", static_cast<double>(values[i])), call += text;
        };
        add(" at", vertices + first * 4, 1);
        add(" colour", colour, 4);
        add(" view", matrix[0], 16);
        add(" projection", matrix[1], 16);
        frame.push_back(call);
    }
};

// One picture is one step's (OCB-P5): a thing of the static view, a moving one and a terrain cell all change in one step. Until the drawing
// takes that step it shows the scene before, whole, and then the new one, whole: as the original's own draw shows them. step: runs its
// argument on the simulation thread; none: that original, the mod off. Returns the pictures: the scene before, after, three of a
// shake that ends, and at another zoom; then in each of kAskedViews, which the steps bring while the simulation thread has the city.
// The ground's copy with its surface, one tile of each grid.
constexpr scene::GroundResource::Kind kSurface[] = {scene::GroundResource::Kind::Heights, scene::GroundResource::Kind::Splits, scene::GroundResource::Kind::Water};
scene::Handle InsertTile(scene::GroundDrawing& ground, scene::GroundResource::Kind kind) {
    auto* tile = new scene::TileResource(kind);
    tile->tilesX = tile->tilesZ = 1;
    return ground.link.Insert(tile, sizeof *tile);
}
void FreeGround(scene::GroundDrawing& ground) {
    ground.Drop();
    ground.link.FreeReturned([](scene::GroundResource* r) {
        if (std::find(std::begin(kSurface), std::end(kSurface), r->kind) != std::end(kSurface)) delete static_cast<scene::TileResource*>(r);
        else if (r->kind == scene::GroundResource::Kind::Terrain) delete static_cast<scene::TerrainResource*>(r);
        else delete static_cast<scene::LightResource*>(r);
    });
}
std::function<void()> g_besideStep;   // the main thread, again and again while a step runs
constexpr sc4::CameraZoomRotation kAskedViews[] = {{2, 0}, {2, 1}, {5, 1}, {4, 1}, {0, 3}, {1, 0}};   // 5 is 4, magnified
std::vector<std::vector<std::string>> KeptPictures(FakeStore& store, bool withStore, const std::function<void(std::function<void()>)>& step) {
    scene::GroundDrawing ground(1u << 20);
    ground.link.BeginEpoch(1);
    scene::Handle lightHandle, terrainHandle, heights;
    std::uint64_t lit = 0;
    int scenes = 1;   // each has another light
    cS3DVector3 lightGlobal;
    const auto shine = [&] {   // the ground's packet
        ++lit;
        const bool anew = ground.link.WantsBaseline();   // as cGroundScene::Extract
        if (anew) ground.link.BeginBaseline(), lightHandle = {};
        if (!lightHandle) {
            heights = InsertTile(ground, kSurface[0]);
            for (const int i : {1, 2}) InsertTile(ground, kSurface[i]);
        }
        auto* light = new scene::LightResource;
        light->light.global = light->day.global = lightGlobal = {1.0f, 1.0f / static_cast<float>(scenes), 0.5f};
        auto* night = new scene::TerrainResource;   // the clock's other half
        night->state.night = static_cast<float>(scenes);
        if (lightHandle) ground.link.Change(lightHandle, light, sizeof *light), ground.link.Change(terrainHandle, night, sizeof *night);
        else lightHandle = ground.link.Insert(light, sizeof *light), terrainHandle = ground.link.Insert(night, sizeof *night);
        if (anew) ground.link.EndBaseline();
        ground.link.PacketBody().light = ground.link.PacketBody().serial = lit;
        ground.link.PacketBody().vertsX = ground.link.PacketBody().vertsZ = 2;
        ground.sentLight = ground.link.Lost() ? 0 : lit;
        if (!ground.link.Lost()) ground.sent = lit;
        ground.link.Publish();
    };
    FakeCells cellHost;
    cellHost.light = &ground;
    sc4::SetCellTextureModelHost(&cellHost);
    PictureDriver driver;
    driver.store = &store;
    store.copied = [&driver](bool save, bool whole) {
        driver.parts += !whole;
        (save ? driver.stored : driver.frame) = save ? driver.frame : driver.stored;
    };
    store.beside = [&driver](bool exchange) { exchange ? std::swap(driver.stored, driver.second) : void(driver.second = driver.stored); };
    cSC43DRender::StaticSetGDriver(&driver);
    FakeHost host;
    host.citySize = 4096.0f;
    host.settings.maxZoomAll = withStore ? 3 : 0;
    host.settings.viewCleanup = false;
    SetRender3DHost(&host);
    auto* render = new cSC43DRender();
    render->AddRef();
    render->SetViewportSize(640, 480);
    CHECK(render->Init());
    auto* camera = new s3d::cS3DCamera();
    auto* control = new sc4::cSC4CameraControl();
    control->AddRef();
    control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
    control->SetViewportSize(640, 480);
    control->SetCitySize(4096.0f, 4096.0f);
    render->SetCamera(camera);
    render->SetCameraControl(control);
    render->SetBackingStoreEnabled(withStore);
    FakeMovers movers;
    if (step) render->EnableMovers(movers);
    host.lighting->scene = &ground;
    const auto cityGround = [&] {
        shine();
        ground.Prepare();
        host.lighting->revision = lit;
        host.lighting->global = lightGlobal;
        render->SetSceneLight(&ground);
    };
    FakeViewObject flat[2];   // over the static view, and over everything: with the flat camera and back, as the dispatch arrows
    bool region = false;   // a save's picture, which writes nothing down
    for (int i = 0; i < 2; ++i)
        flat[i].draw = [&, i](SC4DrawContext& context) {
            const float vertex[4] = {static_cast<float>(i)};
            const bool here = step && i == 1 && context.Renderer() && !region;   // written down with the city
            const int view = here ? render->CameraView() : 0;
            context.Renderer() ? render->Set2DCameraView() : render->SetStepCameraView(context, true);
            context.SetTexture(static_cast<std::uint32_t>(801 + i), 0);
            context.DrawPrims(0, 1, 1, vertex);
            context.Renderer() ? render->Set3DCameraView() : render->SetStepCameraView(context, false);
            const auto own = here ? render->GetCamera()->GetProjectionState() : 0;
            context.SetDepthOffset(2);
            context.DrawPrims(0, 1, 1, vertex);
            // the driver has not seen it, and the renderer's camera is not touched
            if (here) CHECK(render->CameraView() == view && render->GetCamera()->GetProjectionState() == own);
            context.SetDepthOffset(0);
        };
    render->AddViewObject(&flat[0], 0, 1);
    render->AddViewObject(&flat[1], 5, 1);
    FakeViewObject terrain;   // app/NativeTerrainView.cpp's, before the static view
    int terrainDraws = 0;     // without the city
    std::function<void(SC4DrawContext&)> paint;
    terrain.draw = [&](SC4DrawContext& context) {
        if (paint) paint(context);
        if (platform::OwnsCityLock()) return void(host.follows = host.terrainReady);
        ++terrainDraws;
        CHECK(host.follows);
    };
    render->AddViewObject(&terrain, 2, 1);

    FakeModel fixed, moving;
    for (FakeModel* m : {&fixed, &moving}) {
        m->id = m == &fixed ? 1 : 2;
        m->properties = m == &fixed ? 2 : 0;
        m->SetLook(FakeModel::kCalls);
    }
    const auto put = [](FakeModel& m, float x) {
        m.worldBox.min[0] = x - 4.0f; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = 2044.0f;
        m.worldBox.max[0] = x + 4.0f; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = 2052.0f;
    };
    put(fixed, 2040.0f);
    put(moving, 2060.0f);
    sc4::LotBaseTextureSpecification spec;
    spec.textureId = 0x1000;
    spec.cellX = 128;
    spec.cellZ = 129;   // no locked lot
    spec.red = 200;
    spec.alpha = 0xff;
    spec.combineMode = 0xff;
    auto* cell = new sc4::cSC4CellTextureModel;
    cell->AddRef();
    cell->Init(spec);
    CHECK(render->InsertModel(&fixed) && render->InsertModel(&moving) && render->InsertModel(cell));
    const auto change = [&] {   // every one of them another id
        ++scenes;
        CHECK(render->RemoveModel(&fixed));
        fixed.id = 3;
        put(fixed, 2030.0f);
        CHECK(render->InsertModel(&fixed));
        moving.id = 4;
        put(moving, 2070.0f);
        CHECK(render->MoveModel(&moving));
        spec.textureId = 0x1010;
        cell->UpdateTextures(render->GetViewUtilities()->Zoom(), spec);
        cell->SetupVertices(true, true, nullptr, nullptr);
        CHECK(render->MoveModel(cell));
        render->ForceFullRedraw();   // the original draws a changed place a few pictures later
    };
    const auto zoom = [&] {
        control->SetZoomAndRotation(1, 0);
        control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
        render->SetCameraControl(nullptr);
        render->SetCameraControl(control);
        render->DoViewZoomChange3(0, 0, 1, 0);
    };
    struct ViewHost final : sc4::ICameraControlHost {   // the renderer hears of the views as in the game
        cSC43DRender* render = nullptr;
        cIGZMessageServer2* MessageServer() override { return nullptr; }
        cIGZMessage2Standard* CreateMessage() override {
            auto* message = new cRZMessage2Standard();
            message->AddRef();
            return message;
        }
        void Send(cIGZMessage2Standard* message) override {
            const std::uint32_t type = message->GetType();
            if (type != sc4::kMsgCameraChangedBy) render->DoMessage(message);
        }
        bool HasViewUtilities() override { return true; }
        void UpdateViewUtilities(sc4::cSC4CameraControl* moved) override { render->ViewUtilitiesOf(moved)->UpdateCameraPosition(moved); }
        void GetCityCornerPosition(int corner, cS3DVector3& out) override { render->GetViewUtilities()->GetCityCornerPosition(corner, &out.x); }
        bool PickTerrain(const cS3DVector3&, const cS3DVector3&, cS3DVector3&) override { return false; }
    } viewHost;
    viewHost.render = render;
    const auto magnify = [&](float tilted, float notches) {   // a middle-button drag and the wheel, as the window has them with the city
        sc4::moderncamera::AddPitch(control->PitchAngle(), tilted);
        const sc4::moderncamera::ZoomTarget to = sc4::moderncamera::ZoomInView(control->Zoom(), control->GetCustomMagnification(), notches, 0, 5);
        control->SetZoom(static_cast<float>(to.zoom));
        control->SetCustomMagnification(to.magnification);
        control->SettleModernCamera();
    };
    const auto tilt = [&](bool on) {   // the mod "moderncamera" goes on and the player tilts the view to a steep pitch; and it goes off
        cRZMessage2Standard ready;   // the city's size, by which a steep grid is laid out
        ready.SetType(0x26d31ec1);
        render->DoMessage(&ready);
        sc4::moderncamera::SetOn(on);
        if (on) sc4::moderncamera::AddPitch(control->PitchAngle(), 0.8f);
        control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
        control->UpdateCameraPosition(sc4::kCameraUpdateTarget);
    };
    sc4::ICameraControlHost* const hostBefore = sc4::CameraControlHost();
    std::vector<std::vector<std::string>> pictures;
    std::uint32_t shaking = 0;
    const auto shake = [&](int i) {   // a shake of two pictures, by these many pixels, and the first one after it
        if (i == 0) shaking = render->StartScreenShake(0.0f, 1000.0f);
        if (i == 2) render->StopScreenShake(shaking);
        host.settings.shakeOffsetX = i == 0 ? -4 : i == 1 ? 6 : 0;
        host.settings.shakeOffsetY = i == 0 ? 37 : i == 1 ? -5 : 0;
    };
    const auto frame = [&](bool wants) {   // wants: with the city, taken by name; else without, and it takes nothing
        std::optional<platform::CityExclusive> whole;
        if (step && wants) whole.emplace(platform::CityName("picture")), cityGround();
        const std::uint64_t takes = platform::CityLockData().mainTakes;
        render->SetFreeDraw(step != nullptr);
        driver.frame.clear();
        render->Draw();
        render->SetFreeDraw(false);
        CHECK(!step || (platform::OwnsCityLock() == wants && platform::CityLockData().mainTakes == takes));
        return driver.frame;
    };
    const auto city = [&](const std::function<void()>& work) {   // on the main thread, no picture after it
        const platform::CityExclusive whole("script");
        work();
    };
    if (!step) {
        cityGround();
        pictures.push_back(frame(false));
        change();
        cityGround();
        pictures.push_back(frame(false));
        for (int i = 0; i < 3; ++i) {
            shake(i);
            frame(false);   // the next one has it
            render->GetViewUtilities()->UpdateCameraPosition(control);
            pictures.push_back(frame(false));
        }
        driver.parts = 0;
        zoom();
        cityGround();
        pictures.push_back(frame(false));
        sc4::SetCameraControlHost(&viewHost);
        for (const sc4::CameraZoomRotation& view : kAskedViews) {
            control->SetZoomAndRotation(view.zoom, view.rotation);
            cityGround();
            pictures.push_back(frame(false));
        }
        for (const bool on : {true, false}) {
            tilt(on);
            cityGround();
            pictures.push_back(frame(false));
            if (!on) break;
            magnify(-0.1f, 11.0f);
            magnify(-0.2f, 13.0f);
            cityGround();
            pictures.push_back(frame(false));
            control->SetZoomAndRotation(1, 0);
        }
    } else {
        const auto takes = [&] { return render->TakesStep() && (ground.Prepare(), true); };   // PlotFrame
        const auto publish = [&] {
            CHECK(render->StepContext() != nullptr);
            shine();
            host.lighting->revision = lit;
            host.lighting->global = lightGlobal;
            render->PublishPicture();
            CHECK(render->StepContext() == nullptr);
        };
        const auto& lock = platform::CityLockData();
        int plots = 0;
        const auto plot = [&] {   // PlotFrame
            const platform::CityFrameCheck check(true);
            CHECK(!platform::OwnsCityLock());
            driver.frame.clear();
            const bool shown = native::PlotWindows([&] { return render; }, true, [&](cSC43DRender&) { takes(); }, [&] { ++plots; render->Draw(); }) != nullptr;
            check.Ends();
            return shown;
        };
        const auto load = [&] {   // its end: the city goes, and the next step makes the first picture
            {
                const platform::CityExclusive whole("load");
                platform::SetCityUp(false);
                platform::SetCityUp(true);
            }
            CHECK(platform::CityHandOver([&] { CHECK(render->AwaitStep(ground)); }) && !platform::OwnsCityLock() && render->AwaitsStep());
        };
        // From the load's end to the first picture the main thread draws nothing and never has the city; that picture is the original's.
        load();
        const std::uint64_t took = lock.mainTakes, frames = lock.unnamedFrames;
        CHECK(!plot() && !plot() && plots == 0);
        step(publish);
        CHECK(render->AwaitsStep() && platform::Pictures().taken != platform::PictureCounts::kNone);
        CHECK(plot() && plots == 1 && !render->AwaitsStep() && lock.mainTakes == took && lock.unnamedFrames == frames);
        pictures.push_back(driver.frame);
        CHECK(plot() && driver.frame == pictures[0] && lock.mainTakes == took);
        frame(true);
        CHECK(frame(true) == pictures[0]);
        const int draws = fixed.draws + moving.draws;
        CHECK(frame(false) == pictures[0] && render->PictureKept());
        CHECK(fixed.draws + moving.draws == draws);
        step([&] { change(); publish(); });
        CHECK(frame(false) == pictures[0] && frame(false) == pictures[0]);   // it is there and not taken
        step([&] { CHECK(render->RemoveModel(&fixed) && render->StepContext() == nullptr); });   // nor is there another one
        CHECK(frame(false) == pictures[0] && takes());
        pictures.push_back(frame(false));
        CHECK(frame(false) == pictures[1] && render->PictureKept());
        // The ground's link runs over: no picture is made, and what changed goes with the next one that is whole, a step after the drawing
        // has read on.
        std::vector<std::string> without = pictures[1];
        std::erase_if(without, [&](const std::string& call) { return call.starts_with("texture " + std::to_string(10000 + fixed.id * 20) + " "); });
        CHECK(without.size() + 1 == pictures[1].size());
        const auto redraws = [&] { render->ForceFullRedraw(); publish(); };
        step([&] {
            for (const std::size_t bytes : {1u, 2u << 20}) ground.link.Remove(ground.link.Insert(new scene::LightResource, bytes));   // one that is not read yet, and one too many
            redraws();
            CHECK(ground.link.Lost());
        });
        CHECK(!takes() && frame(false) == pictures[1] && frame(false) == pictures[1] && render->Statics()->deferred == 1);
        step(publish);
        CHECK(!ground.link.Lost() && takes() && frame(false) == without && render->Statics()->deferred == 1);
        // a thing with neither records nor kept calls is written down for each picture
        step([&] { CHECK(render->InsertModel(&fixed)); redraws(); });
        for (int i = 0; i < 3; ++i) {
            CHECK(takes() && frame(false) == pictures[1]);
            const int written = fixed.draws;
            step(redraws);
            CHECK(fixed.draws == written + 1);
        }
        CHECK(takes() && frame(false) == pictures[1]);
        {   // a place whose look the ground's packet changed (the pipes) is drawn again without the city, in the frame that takes the packet
            const unsigned drawn = render->Statics()->stepped;
            const int age = std::exchange(host.settings.dirtyMaxAge, 4);   // the game's
            step([&] { render->RedrawPlace({{2030.0f, 0.0f, 2040.0f}, {2060.0f, 8.0f, 2060.0f}}); publish(); });
            CHECK(takes());
            frame(false);
            CHECK(render->Statics()->stepped == drawn + 1 && render->PictureKept());
            host.settings.dirtyMaxAge = age;
            step(redraws);
            CHECK(takes() && frame(false) == pictures[1]);
        }
        if (withStore) {   // A load's step at a far view: many places that the view does not show, and behind them one that it does. Only that one is drawn again.
            const int zoomNow = render->GetViewUtilities()->Zoom(), age = std::exchange(host.settings.dirtyMaxAge, 0);
            const unsigned drawn = render->Statics()->stepped;
            step([&] {
                for (int i = 0; i < 20000; ++i) render->RedrawPlace({{16.0f, 0.0f, 16.0f}, {24.0f, 8.0f, 24.0f}});
                fixed.id = 9;
                CHECK(render->ChangeModel(&fixed, 2));
                publish();
            });
            render->wholeMs[zoomNow] = 0.0;   // a whole one notes its time
            CHECK(takes() && frame(false) == pictures[1] && render->DirtyRectangleCount() == 1);
            step(publish);   // the place is due
            CHECK(takes() && std::ranges::any_of(frame(false), [](const std::string& call) { return call.starts_with("texture 10180 "); }));
            CHECK(render->wholeMs[zoomNow] == 0.0 && render->Statics()->stepped == drawn + 1 && render->DirtyRectangleCount() == 0 && render->PictureKept());
            fixed.id = 3;
            host.settings.dirtyMaxAge = age;
            step([&] { CHECK(render->ChangeModel(&fixed, 2)); redraws(); });
            CHECK(takes() && frame(false) == pictures[1] && render->wholeMs[zoomNow] > 0.0);
        }
        {   // The green copy of a hidden car (cSC4Automaton::InitGhostModel), static by its properties, moves by one step and goes by the next,
            // each redraw due alone: every picture has the copy of its own step only, and the kept static view never has one.
            FakeModel green;
            green.id = 6;
            green.properties = 2;
            green.attributes.flags = 0x20;
            green.SetLook(FakeModel::kCalls);
            put(green, 2040.0f);
            const int age = std::exchange(host.settings.dirtyMaxAge, 0);
            const auto copies = [](const std::vector<std::string>& calls) {
                std::vector<int> ids;
                for (const std::string& call : calls)
                    for (const int id : {6, 7})
                        if (call.starts_with("texture " + std::to_string(10000 + id * 20) + " ")) ids.push_back(id);
                return ids;
            };
            const auto shows = [&](const std::vector<int>& ids) {
                CHECK(takes());
                for (int i = 0; i < 3; ++i) CHECK(copies(frame(false)) == ids && copies(driver.stored).empty() && render->PictureKept());
            };
            step([&] { CHECK(render->InsertModel(&green)); publish(); });
            shows({6});
            step([&] { green.id = 7; put(green, 2060.0f); CHECK(render->MoveModel(&green)); publish(); });
            shows({7});
            step([&] { CHECK(render->RemoveModel(&green)); publish(); });
            shows({});
            CHECK(frame(false) == pictures[1]);
            host.settings.dirtyMaxAge = age;
        }
        if (withStore) {
            // A new daylight comes in parts, over several pictures: each is all of the old light until one is all of the new, and each has what
            // the steps changed and what the view uncovered. The pixels tell their light, their place and whether that was changed.
            constexpr int kLight = 10000000, kChanged = 1000000, kMixed = 2000000;
            int wide = 640, high = 480;
            const int age = std::exchange(host.settings.dirtyMaxAge, 0), sceneNow = scenes;
            const double from = std::exchange(cSC43DRender::sweepFromMs, 0.0), most = std::exchange(cSC43DRender::sweepPictureMs, 0.0);   // one part a picture,
            const double busy = std::exchange(cSC43DRender::sweepBusyMs, 1.0e9), late = std::exchange(cSC43DRender::sweepLateMs, 1.0e9),
                         soon = std::exchange(cSC43DRender::sweepSoonMs, 1.0e9);   // however slow this is
            const cS3DVector3 target = control->ViewTarget();
            int movedX = 0, movedY = 0;   // the view's pixels, in all pictures before this one
            std::size_t restored = 0;     // of the log, before this one
            std::array<int, 4> changed{};
            int changes = 0;              // the changed place is drawn after so many parts, itself counted
            const auto moved = [&] {
                std::array<int, 2> by{movedX, movedY};
                for (std::size_t i = store.restoreLog.size(); i-- > restored;)
                    if (const auto& r = store.restoreLog[i]; r[0] != r[4] || r[1] != r[5]) return by[0] += r[4] - r[0], by[1] += r[5] - r[1], by;
                return by;
            };
            const auto pixel = [&](int x, int y, const std::array<int, 2>& by, int light) {
                x -= by[0], y -= by[1];
                const bool in = x >= changed[0] && y >= changed[1] && x < changed[2] && y < changed[3];
                return light * kLight + in * kChanged + (x & 511) * 512 + (y & 511);
            };
            paint = [&](SC4DrawContext& context) {
                context.SetSelfLitShade({0.0f, 0.0f, 0.0f});
                context.ResetShade();
                const int light = static_cast<int>(std::lround(1.0f / driver.colour[1]));
                CHECK(driver.colour[1] == ground.GlobalLight().y);
                const std::array<int, 2> by = moved();
                const bool mixed = ground.Day().night != static_cast<float>(light);   // two lights
                std::array<int, 4> clip;
                std::ranges::transform(driver.clip, clip.begin(), [&](int at) { return at * store.scale; });
                if (changes > 0 && --changes == 0) changed = {clip[0] - by[0], clip[1] - by[1], clip[2] - by[0], clip[3] - by[1]};
                for (int y = clip[1]; y < clip[3]; ++y)
                    for (int x = clip[0]; x < clip[2]; ++x) store.frame[y * wide + x] = pixel(x, y, by, light) + mixed * kMixed;
            };
            const std::uint32_t widthBefore = std::exchange(store.width, 640);   // of the store of the test before
            store.frame.assign(wide * high, 0);
            store.stored = store.frame;
            int drawn = 0;   // parts of the view, by the last picture
            const auto shows = [&] {   // the light of all of it; 0: a pixel is wrong
                restored = store.restoreLog.size();
                const int before = terrainDraws;
                frame(false);
                drawn = terrainDraws - before;
                const std::array<int, 2> by = moved();
                movedX = by[0], movedY = by[1];
                const int light = store.frame[0] / kLight;
                for (int y = 0; y < high; ++y)
                    for (int x = 0; x < wide; ++x)
                        if (store.frame[y * wide + x] != pixel(x, y, by, light)) return 0;
                CHECK(render->PictureKept());
                return light;
            };
            const auto dusk = [&](const std::function<void()>& also = {}) {   // a step's
                step([&] {
                    render->TakeCameraMail();
                    render->TakeViewMail();
                    ++scenes;
                    render->RedrawForLight();
                    if (also) also();
                    publish();
                });
                CHECK(takes());
                return scenes;
            };
            const auto until = [&](int old, int light) {   // the pictures up to the one with this light
                int pictures = 1, now = 0;
                while ((now = shows()) == old && pictures < 100) ++pictures;
                CHECK(now == light);
                return pictures;
            };
            step(redraws);
            CHECK(takes() && shows() == sceneNow && !store.seconds && !render->RedrawSwept());
            const auto model = [&] { return ground.ModelLight({{2030.0f, 0.0f, 2040.0f}, {2060.0f, 8.0f, 2060.0f}}, {}).y; };
            const scene::Daylight day = ground.Day();
            const float lit = model();
            int light = dusk();
            CHECK(model() != lit);   // a model's light goes by the held one, too
            ground.HoldDaylight(&day);
            CHECK(model() == lit);
            ground.HoldDaylight(nullptr);
            CHECK(until(sceneNow, light) == 30 && store.seconds && shows() == light && drawn == 0);   // 2 by 15 parts
            // One comes while a place changes, the view scrolls both ways and another light comes: that one is next.
            int old = light;
            light = dusk();
            for (int i = 0; i < 9; ++i) CHECK(shows() == old && drawn == 1);
            const auto change = [&](const cS3DBoundingBox& box) {
                changed = {};
                step([&] { changes = 1; render->RedrawPlace(box); publish(); });
                CHECK(takes() && shows() == old && !changes && changed[2] > changed[0]);
            };
            change({{2030.0f, 0.0f, 2040.0f}, {2060.0f, 8.0f, 2060.0f}});
            CHECK(drawn == 2);   // the second store's part of there is still to come
            for (const float way : {0.0f, 1.5f, 3.0f, 4.5f}) {
                const int wasX = movedX, wasY = movedY;
                render->ScrollView(way, 0.2f);
                CHECK(shows() == old && (movedX != wasX || movedY != wasY));
            }
            const int next = dusk();
            CHECK(shows() == old && until(old, light) > 5 && until(light, next) == 30 && shows() == next);
            // Where the second store has its part already it is drawn into both; a large place goes into that one in parts, too. A picture that has
            // drawn for long leaves it alone, and what takes too long is drawn at once.
            old = next;
            light = dusk();
            for (int i = 0; i < 25; ++i) CHECK(shows() == old && drawn == 1);
            change({{2020.0f, 0.0f, 2030.0f}, {2070.0f, 9.0f, 2070.0f}});
            CHECK(drawn == 3);
            change({{1500.0f, 0.0f, 1500.0f}, {2600.0f, 60.0f, 2600.0f}});
            CHECK((changed[2] - changed[0]) * (changed[3] - changed[1]) > 640 * 480 / 3 && drawn == 2);
            for (int i = 0; i < 9; ++i) CHECK(shows() == old && drawn == 1);
            cSC43DRender::sweepBusyMs = -1.0;
            for (int i = 0; i < 3; ++i) CHECK(shows() == old && drawn == 0);
            cSC43DRender::sweepSoonMs = -1.0;   // nor when it is to be over soon
            CHECK(shows() == old && drawn == 0);
            cSC43DRender::sweepSoonMs = cSC43DRender::sweepBusyMs = 1.0e9;
            until(old, light);
            old = light;
            light = dusk();
            CHECK(shows() == old);
            cSC43DRender::sweepLateMs = -1.0;
            changed = {};
            CHECK(shows() == light && drawn == 1);   // also without a step
            cSC43DRender::sweepLateMs = 1.0e9;
            // The clock's light goes on a little and nothing is drawn for it: the shown store keeps its own, for all that the next sweep draws into it.
            old = light;
            step([&] { ++scenes; publish(); });
            CHECK(takes() && shows() == old && drawn == 0);
            light = dusk();
            CHECK(shows() == old);
            render->ScrollView(1.5f, 0.2f);
            CHECK(shows() == old && drawn > 1);
            // A place changes where the second store has its part, and waits: that one has it when it is shown, and it is not drawn again.
            until(old, light);
            old = light;
            light = dusk();
            for (int i = 0; i < 29; ++i) CHECK(shows() == old && drawn == 1);
            host.settings.dirtyMaxAge = 1000;
            step([&] { changes = 2; render->RedrawPlace({{2010.0f, 0.0f, 2020.0f}, {2080.0f, 9.0f, 2080.0f}}); publish(); });
            CHECK(takes() && shows() == light && drawn == 2 && !changes && changed[2] > changed[0]);
            host.settings.dirtyMaxAge = 0;
            CHECK(shows() == light && drawn == 0);
            const int last = light;
            // A script's picture, all of the view drawn anew, another store, one light with no room for a second store or where all of it takes no
            // time: the newest light at once, as ever.
            old = last;
            light = dusk();
            CHECK(shows() == old && render->RedrawSwept() && shows() == light && drawn == 1 && !render->RedrawSwept());
            CHECK(until(light, old = dusk()) == 30 && render->RedrawSwept() && shows() == old && drawn == 1);
            light = dusk();
            CHECK(shows() == old);
            step(redraws);
            CHECK(takes() && shows() == light && drawn == 1 && shows() == light && drawn == 0);
            store.room = false;
            CHECK(shows() == light && dusk() == light + 1 && shows() == light + 1 && drawn == 1);
            store.room = true;
            cSC43DRender::sweepFromMs = 1.0e9;
            light = dusk();
            CHECK(shows() == light && drawn == 1);
            cSC43DRender::sweepFromMs = 0.0;
            old = light;
            light = dusk();
            CHECK(shows() == old);
            frame(true);   // the main thread has the city by a name: all of it, too
            CHECK(shows() == light && drawn == 0 && store.seconds);
            const double room = std::exchange(cSC43DRender::sweepRoomMs, 0.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            CHECK(shows() == light && !store.seconds);
            cSC43DRender::sweepRoomMs = room;
            // Two frame pixels to one of the view's: it goes one of them at a time, all ways, and no edge of what is still to be drawn is left behind.
            store.scale = 2;
            wide = 1280, high = 960, movedX = movedY = 0, changed = {};
            store.frame.assign(static_cast<std::size_t>(wide) * high, 0);
            store.stored = store.frame;
            cSC4CameraControl::SetDevicePixelScale(2.0f);
            step(redraws);
            CHECK(takes() && shows() == light);
            old = light;
            light = dusk();
            CHECK(shows() == old);
            int ones = 0;
            for (int i = 0; i < 24; ++i) {
                const int wasX = movedX, wasY = movedY;
                render->ScrollView(static_cast<float>(i % 4) * 1.5f, 0.01f);
                CHECK(shows() == old);
                ones += std::abs(movedX - wasX) == 1 || std::abs(movedY - wasY) == 1;
            }
            CHECK(ones > 10);
            until(old, light);
            // A place that waits goes along with the view, and nothing of it is left as it was: drawn when it is due, or into the second store.
            for (const bool sweeps : {false, true}) {
                for (const float way : {0.8f, 3.9f}) {
                    old = light;
                    const auto place = [&](int marks) {
                        changes = marks;
                        step([&] { render->RedrawPlace({{2010.0f, 0.0f, 2020.0f}, {2080.0f, 9.0f, 2080.0f}}); publish(); });
                        CHECK(takes());
                        return shows();
                    };
                    changed = {};
                    CHECK(place(1) == old && changed[2] > changed[0]);
                    if (sweeps) {
                        light = dusk();
                        for (int i = 0; i < 28; ++i) CHECK(shows() == old);
                    }
                    host.settings.dirtyMaxAge = 1000;
                    changed = {};   // it was
                    CHECK(place(0) == 0);
                    const int wasX = movedX, wasY = movedY;
                    for (int i = 0; i < 9 && (movedX == wasX || movedY == wasY); ++i) render->ScrollView(way, 0.004f), shows();
                    CHECK(std::abs(movedX - wasX) == 1 && std::abs(movedY - wasY) == 1);
                    if (!sweeps) host.settings.dirtyMaxAge = 0;
                    step([&] { publish(); });
                    CHECK(takes());
                    for (int i = 0; i < 5 && shows() != light; ++i) {}
                    CHECK(shows() == light && drawn == 0);
                    host.settings.dirtyMaxAge = 0;
                }
            }
            store.scale = 1;
            cSC4CameraControl::SetDevicePixelScale(1.0f);
            paint = nullptr;
            store.frame.clear();
            store.width = widthBefore;
            render->LookFreely(target);
            scenes = sceneNow;
            step([&] { render->TakeCameraMail(); redraws(); });
            CHECK(takes() && frame(false) == pictures[1]);
            cSC43DRender::sweepFromMs = from;
            cSC43DRender::sweepPictureMs = most;
            cSC43DRender::sweepBusyMs = busy;
            cSC43DRender::sweepLateMs = late;
            cSC43DRender::sweepSoonMs = soon;
            host.settings.dirtyMaxAge = age;
        }
        // the screen shakes: each step's picture has its own shake, and the last stands still again
        for (int i = 0; i < 3; ++i) {
            step([&] { shake(i); publish(); });
            CHECK(frame(false) == pictures.back() && takes());
            driver.parts = 0;
            pictures.push_back(frame(false));
            CHECK((driver.parts != 0) == (withStore && i < 2) && frame(false) == pictures.back() && render->PictureKept());
            if (withStore) CHECK(store.lastRestoreDstX - store.lastRestoreSrcX == host.settings.shakeOffsetX && store.lastRestoreDstY - store.lastRestoreSrcY == host.settings.shakeOffsetY);
        }
        driver.parts = 0;
        // a zoom is asked for while a step's picture of the old view waits: that one is left out, the kept one stays
        step([&] { moving.id = 5; CHECK(render->ChangeModel(&moving, 5)); publish(); moving.id = 4; });
        city(zoom);
        CHECK(!takes() && frame(false) == pictures[4] && frame(false) == pictures[4]);
        CHECK(!render->PictureKept() && native::WantsWhole(render) && !native::WantsCity(render));
        step([&] { CHECK(render->StepContext() == nullptr); });
        pictures.push_back(frame(true));
        CHECK(frame(false) == pictures[5] && render->PictureKept());
        CHECK(render->Statics()->missing == 0 && render->Statics()->broken == 0 && render->Statics()->stepped > 0);
        // A tile of the ground's copy is missing: the rest is drawn, without the city. For a debugging switch each picture is drawn with it.
        step([&] { ground.link.Remove(heights); publish(); });
        CHECK(takes() && !ground.HasSurface(0) && frame(false) == pictures[5] && render->PictureKept());
        step([&] { heights = InsertTile(ground, kSurface[0]); publish(); });
        CHECK(takes() && ground.HasSurface(0) && frame(false) == pictures[5] && render->PictureKept() && !native::WantsCity(render));
        cSC43DRender::sceneCheck = true;
        CHECK(!render->PictureKept() && native::WantsWhole(render) && native::WantsCity(render) && !render->AsksWhole());
        cSC43DRender::sceneCheck = false;
        CHECK(!native::WantsWhole(render) && !native::WantsCity(render));
        // A zoom and a rotation without the city: the old view's picture goes on until the step's of the new one is whole.
        sc4::SetCameraControlHost(&viewHost);
        const auto ask = [&](const sc4::CameraZoomRotation& view, const std::function<void()>& meanwhile = {}) {
            const std::vector<std::string> old = frame(false);
            CHECK(render->AsksFreely());
            int heading = -1;   // the compass's: what a query without the city finds when it is told of another view
            host.viewChanged = [&] { heading = render->GetCameraControl()->Rotation(); };
            render->AskView(view);
            const auto asked = [&] { return render->AskedView().zoom == view.zoom && render->AskedView().rotation == view.rotation; };
            CHECK(asked() && frame(false) == old && render->ViewWaits(false));
            step([&] {
                render->TakeCameraMail();
                render->TakeViewMail();
                CHECK(control->GetVirtualZoom() == view.zoom && control->Rotation() == view.rotation);
                publish();
            });
            CHECK(asked() && render->PictureKept() && frame(false) == old);
            if (meanwhile) meanwhile();
            CHECK(heading == -1 && takes() && heading == view.rotation);
            host.viewChanged = nullptr;
            const std::vector<std::string> now = frame(false);
            CHECK(asked() && render->PictureKept() && frame(false) == now && !render->ViewWaits(false));
            return now;
        };
        for (const sc4::CameraZoomRotation& view : kAskedViews) pictures.push_back(ask(view));
        {   // A zoom that no step has made after 0.15 s is shown ahead of it: the kept scene, seen by the camera that the zoom will have.
            using Picture = std::vector<std::string>;
            const std::vector<std::string> scene = {"texture " + std::to_string(10000 + fixed.id * 20) + " ", "texture " + std::to_string(10000 + moving.id * 20) + " ", "texture 802 "};
            const auto rest = [&] { step(publish); CHECK(takes()); return frame(false); };   // all of the static view is sent
            const auto shown = [&] { return render->GetCameraControl()->GetVirtualZoom(); };
            const auto late = [] { std::this_thread::sleep_for(std::chrono::milliseconds(160)); };
            const auto draws = [&](const Picture& picture, const std::string& thing) {
                Picture found;
                std::ranges::copy_if(picture, std::back_inserter(found), [&](const std::string& call) { return call.starts_with(thing); });
                return found;
            };
            // the same draws by the same camera as in the real picture, but for the flat one, which is off the screen
            const auto seenAs = [&](const Picture& ahead, const Picture& real) {
                for (const std::string& thing : scene) {
                    const Picture a = draws(ahead, thing), b = draws(real, thing);
                    CHECK(!a.empty() && a.size() == b.size() && a.back() == b.back());
                }
            };
            const auto made = [&] { step([&] { render->TakeViewMail(); publish(); }); };
            const cS3DVector3 target = control->ViewTarget();
            const float pitch = control->PitchAngle();
            const Picture real4 = ask({4, 0});
            render->AskView({0, 0});
            late();
            CHECK(frame(false) == real4 && shown() == 4 && render->ShowsCityView());   // the farther part is not sent yet: the old picture stays
            render->AskView({4, 0});
            const Picture real0 = (rest(), ask({0, 0}));
            rest();
            ask({1, 0});
            const Picture kept = rest();
            cSC43DRender::zoomAheadMs = 150.0;
            for (const int to : {4, 0}) {
                const double asked = platform::PerfNowMs();
                render->AskView({to, 0});
                const bool old = frame(false) == kept;
                CHECK(old || platform::PerfNowMs() - asked >= 150.0);
                late();
                const std::uint32_t stepped = render->Statics()->stepped;
                const Picture ahead = frame(false);
                CHECK(shown() == to && render->GetViewUtilities()->Zoom() == 1);   // the textures' zoom is the scene's
                seenAs(ahead, to == 4 ? real4 : real0);
                CHECK(frame(false) == ahead && render->Statics()->stepped == stepped + (withStore ? 1 : 0));   // it stands still: the store has it
                CHECK(!render->ShowsCityView() && render->ViewWaits(false) && render->ViewPlace().second == ~0u);
                CHECK(render->AskedView().zoom == to);
                step([&] {
                    CHECK(control->GetVirtualZoom() == 1 && control->PitchAngle() == pitch && control->ViewTarget().x == target.x && control->ViewTarget().z == target.z);
                    CHECK(render->ViewPlace().second != ~0u);
                });
                if (to == 4) step([&] { render->TakeViewMail(); });   // a step has it, and makes no picture yet
                CHECK(frame(false) == ahead);
                made();
                CHECK(frame(false) == ahead && takes() && frame(false) == (to == 4 ? real4 : real0) && render->ShowsCityView());
                rest();
                ask({1, 0});
                CHECK(rest() == kept);
            }
            render->AskView({4, 1});   // a turn too: the old picture stays
            late();
            CHECK(frame(false) == kept && shown() == 1);
            render->AskView({2, 0});
            CHECK(frame(false) != kept && shown() == 2);
            render->AskView({4, 0});   // another one: at once
            seenAs(frame(false), real4);
            CHECK(shown() == 4);
            render->AskView({1, 0});   // back at where the city is: nothing is to come
            CHECK(frame(false) == kept && shown() == 1 && render->ShowsCityView());
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(takes() && frame(false) == kept && !render->ViewWaits(false));
            render->AskView({4, 0});   // the main thread has the city by a name meanwhile: its picture is of the city's view, and then it is shown ahead again
            late();
            seenAs(frame(false), real4);
            CHECK(frame(true) == kept);
            city([&] { render->LeaveView(); });
            seenAs(frame(false), real4);
            render->AskView({1, 0});
            CHECK(frame(false) == kept);
            made();
            CHECK(takes() && frame(false) == kept);
            ask({4, 0});   // the farther part is not sent yet: a zoom in is shown ahead, and one far out after it brings the old picture back, not that one
            render->AskView({5, 0});
            late();
            CHECK(frame(false) != real4 && shown() == 5);
            render->AskView({0, 0});
            CHECK(frame(false) == real4 && shown() == 4 && frame(false) == real4);
            render->AskView({4, 0});
            made();
            CHECK(takes() && frame(false) == real4);
            rest();
            ask({1, 0});
            CHECK(rest() == kept);
            {   // At the city's corner both zooms have the view at the same pixels: only the preview's end says that the store is another camera's.
                FakeModel corner;
                corner.id = 8, corner.properties = 2;
                corner.SetLook(FakeModel::kCalls);
                put(corner, 4.0f);
                corner.worldBox.min[2] = 0.0f, corner.worldBox.max[2] = 8.0f;
                const auto look = [&](const cS3DVector3& at) {
                    render->LookFreely(at);
                    step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                    CHECK(takes());
                    frame(false);
                    return rest();
                };
                const auto itself = [&](const Picture& picture) { return draws(picture, "texture " + std::to_string(10000 + corner.id * 20) + " "); };
                step([&] { CHECK(render->InsertModel(&corner)); });
                const Picture here = look({0.0f, 0.0f, 0.0f});
                render->AskView({4, 0});
                late();
                const Picture ahead = frame(false);
                CHECK(shown() == 4 && !itself(here).empty() && itself(ahead).size() == itself(here).size() && itself(ahead) != itself(here));
                render->AskView({1, 0});
                CHECK(frame(false) == here && frame(false) == here);
                step([&] { CHECK(render->RemoveModel(&corner)); });
                CHECK(look(target) == kept);
            }
            {   // One whose picture would take too long is left out, and the old picture stays. The costs are given: zoom 0's, 1's (the kept one) and 4's.
                const double any = std::exchange(cSC43DRender::zoomAheadCostMs, 50.0);
                const auto stays = [&](int to, double cost0, double cost1, double cost4) {
                    const auto next = [&] {   // (a picture that draws all of the view notes its own time)
                        const double costs[5] = {cost0, cost1, 0.0, 0.0, cost4};
                        std::ranges::copy(costs, render->wholeMs);
                        return frame(false);
                    };
                    if (render->ShowsCityView()) {   // else one is shown, and the next is at once
                        render->AskView({1, 0});
                        CHECK(frame(false) == kept);
                    }
                    render->AskView({to, 0});
                    late();
                    const Picture picture = next();
                    CHECK(picture == kept ? shown() == 1 && render->ShowsCityView() && (std::ranges::fill(render->wholeMs, 1.0), frame(false)) == kept : shown() == to);   // (left out for good)
                    if (picture != kept) seenAs(picture, to == 4 ? real4 : real0);
                    return picture == kept;
                };
                CHECK(stays(0, 0.0, 0.0, 0.0));     // nothing is known yet
                CHECK(stays(0, 0.0, 20.0, 1.0));    // 80 ms by the next zoom
                CHECK(stays(0, 60.0, 10.0, 1.0));   // its own last one counts, not the 40 ms by the next
                CHECK(!stays(4, 60.0, 10.0, 1.0));
                CHECK(stays(0, 60.0, 10.0, 1.0));   // the one shown is of a zoom that is not asked for any longer: it goes
                CHECK(!stays(4, 60.0, 10.0, 1.0));
                CHECK(!stays(0, 60.0, 100.0, 1.0));   // but where the way back takes longer than the next one, that one comes
                CHECK(stays(1, 60.0, 10.0, 1.0));
                CHECK(!stays(0, 0.0, 10.0, 1.0));   // 40 ms
                CHECK(stays(1, 60.0, 10.0, 1.0));
                cSC43DRender::zoomAheadCostMs = any;
                std::ranges::fill(render->wholeMs, 0.0);   // a far jump draws all of the view, too: noted
                render->LookFreely({0.0f, 0.0f, 0.0f});
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                CHECK(takes());
                frame(false);
                CHECK(render->wholeMs[1] > 0.0);
                render->LookFreely(target);
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                CHECK(takes());
                frame(false);
                CHECK(rest() == kept);
            }
            cSC43DRender::zoomAheadMs = 1.0e9;
        }
        // A step that cannot make the view, for the last picture is not taken or a mouse event waits, leaves it: it is asked for again when one can, and
        // that one still may come at once (platform::CityPace::left). The other way it is back at the view of before.
        for (const bool mouse : {false, true}) {
            platform::CityLockState& city = platform::CityLockData();
            const int zoom = mouse ? 1 : 2;
            if (mouse) platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Move});
            step([&] {
                if (!mouse) publish();
                render->AskView({zoom, 0});
                CHECK(city.stepAsked == mouse);
                city.stepAsked = city.pace.left = false;   // a step begins
                render->TakeViewMail();
                CHECK(city.pace.left && city.stepAsked == mouse && control->GetVirtualZoom() != zoom);
                platform::ToolEventQueue().Drain([](const platform::ToolEvent&) {});
                city.asking = true;   // no other step until this has looked
            });
            CHECK(mouse || (takes() && !frame(false).empty()));
            CHECK(city.stepAsked);
            city.asking = false;
            step([&] { render->TakeViewMail(); CHECK(control->GetVirtualZoom() == zoom); publish(); });
            CHECK(takes() && !frame(false).empty() && !render->ViewWaits(false));
        }
        step([&] {   // one that only tilts waits for its time
            render->AskCamera({.settle = true});
            CHECK(!platform::CityLockData().stepAsked);
            render->AskCamera({.level = 1});
            CHECK(platform::CityLockData().stepAsked);
            render->TakeViewMail();
            publish();
        });
        CHECK(takes() && !frame(false).empty());
        for (const bool on : {true, false}) {   // another pitch is another view: the old picture until the step's whole one of it
            const double any = std::exchange(cSC43DRender::zoomAheadCostMs, 0.0);   // (none is shown ahead: the next block)
            const std::vector<std::string> old = frame(false);
            const float offset = render->FixedViewToContainerY(0);
            // The step makes the grid of what stands still anew while the main thread draws the picture before it (for SAN=thread).
            std::atomic<bool> tilted{false};
            std::atomic<int> beside{0};
            g_besideStep = [&] {
                if (!tilted) return;
                CHECK(frame(false) == old);
                beside.fetch_add(1, std::memory_order_relaxed);
            };
            step([&] {
                tilt(on);
                tilted = true;
                render->TakeViewMail();
                const int drawn = beside.load(std::memory_order_relaxed);
                for (int i = 0; i < 5000 && beside.load(std::memory_order_relaxed) < drawn + 2; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                tilted = false;
                CHECK(render->FixedViewToContainerY(0) != offset);
                publish();
            });
            g_besideStep = nullptr;
            CHECK(beside >= 2);
            render->GetCameraControl()->UpdateCameraPosition(sc4::kCameraUpdateTweak);   // worked out again meanwhile, it keeps its own pitch
            CHECK(render->GetCameraControl()->PitchAngle() != control->PitchAngle() && render->PictureKept());
            CHECK(frame(false) == old && takes());
            cSC43DRender::zoomAheadCostMs = any;
            pictures.push_back(frame(false));
            CHECK(render->GetCameraControl()->PitchAngle() == control->PitchAngle() && render->PictureKept() && frame(false) == pictures.back());
            if (!on) break;
            // the player tilts and zooms on without the city: what was asked for by the next step adds up, across a zoom stage too
            cSC43DRender::zoomAheadCostMs = 0.0;
            render->AskCamera({.tilt = -0.1f, .notches = 11.0f});
            render->AskCamera({.tilt = -0.2f, .notches = 13.0f});
            CHECK(render->ViewWaits(false) && render->AsksFreely() && frame(false) == pictures.back());
            step([&] { render->TakeViewMail(); publish(); CHECK(render->AsksFreely()); });
            CHECK(control->Zoom() == 2 && control->GetCustomMagnification() > 1.2f && control->GetCustomMagnification() < 1.4f && render->PictureKept());
            CHECK(frame(false) == pictures.back() && takes());
            cSC43DRender::zoomAheadCostMs = any;
            pictures.push_back(frame(false));
            CHECK(!render->ViewWaits(false) && render->AskedView().zoom == control->GetVirtualZoom());
            // The wheel and the keys keep their order: a step that takes several asks ends where steps that take one each do. A key has the
            // last word over the notches before it (its zoom puts the magnification back to 1), and steps from the zoom they came to.
            using Asks = std::vector<sc4::moderncamera::Ask>;
            float pitches[2] = {};
            const auto ends = [&](const Asks& asks, bool together) {
                render->AskCamera({.level = 2});
                step([&] { render->TakeViewMail(); });
                for (const sc4::moderncamera::Ask& ask : asks) {
                    render->AskCamera(ask);
                    if (!together) step([&] { render->TakeViewMail(); });
                }
                step([&] { render->TakeViewMail(); });
                pitches[together] = sc4::moderncamera::g_state.pitch;
                return std::pair{control->Zoom(), control->GetCustomMagnification()};
            };
            sc4::moderncamera::ZoomTarget wheel{0, 1.0f};   // two turns of the wheel in the mod's own way (cSC4View3DWin::ModernCameraZoom)
            for (int i = 0; i < 2; ++i) wheel = sc4::moderncamera::ZoomInView(wheel.zoom, wheel.magnification, 30.0f, 0, 5);
            const std::pair<int, float> wheeled{wheel.zoom, wheel.magnification};
            CHECK(wheel.zoom == 3 && std::fabs(wheel.magnification - 1.315f) < 0.001f);
            const std::pair<Asks, std::pair<int, float>> orders[] = {
                {{{.notches = 1.0f}, {.zoomBy = 1}}, {3, 1.0f}},                    // stage 2, one notch, Zoom In
                {{{.notches = 20.0f}, {.zoomBy = 1}}, {4, 1.0f}},                   // the notches reach stage 3: the key steps from there
                {{{.notches = 2.0f}, {.level = 2}}, {2, 1.0f}},                     // a shipped level and its magnification, in one piece
                {{{.level = 0}, {.notches = 30.0f}, {.notches = 30.0f}}, wheeled},   // each held at the largest magnification by itself
                {{{.tilt = 9.0f}, {.tilt = -0.1f}, {.level = 2}}, {2, 1.0f}},         // ... and at the steepest pitch
                {{{.notches = 30.0f}, {.zoomBy = -1}, {.notches = -3.0f}, {.turnBy = 1}, {.turnBy = -1}}, {3, 0.0f}},
            };
            for (const auto& [asks, end] : orders) {
                const std::pair<int, float> together = ends(asks, true), each = ends(asks, false);
                CHECK(together == each && pitches[0] == pitches[1] && together.first == end.first && (end.second == 0.0f || together.second == end.second));
            }
            CHECK(control->GetCustomMagnification() < 1.0f && control->Rotation() == render->AskedView().rotation);
            // The first picture of a view looks no further than PictureReach says: its quadrants laid on the ground, at a shipped level and where the
            // wheel has just come to a stage, which shows more of it. (One that is tilted has more, for the angles to come: first a step with the last tilt.)
            step(publish);
            CHECK(takes() && !frame(false).empty());
            for (const sc4::moderncamera::Ask& ask : Asks{{.level = 3}, {.notches = 9.5f}}) {
                render->AskCamera(ask);
                step([&] { render->TakeViewMail(); publish(); });
                CHECK(takes() && !frame(false).empty() && render->PictureKept());
                const scene::MoverPicture& made = render->Movers()->drawing.link.Current().body;
                const cS3DVector3& middle = control->ViewTarget();
                SC4RectFloat at;   // the view's middle on the grid, widened alike on every side
                render->WorldToContainerRect(&middle.x, &middle.x, at, control->Rotation());
                const float x = (at.x0 + at.x1) / 2.0f, z = (at.z0 + at.z1) / 2.0f;
                const float across = std::max(x - static_cast<float>(made.madeX0) * made.pitch, static_cast<float>(made.madeX1 + 1) * made.pitch - x) / 16.0f;
                const float down = std::max(z - static_cast<float>(made.madeZ0) * made.pitch, static_cast<float>(made.madeZ1 + 1) * made.pitch - z) / 16.0f / std::sin(control->PitchAngle());
                const float cells = std::max(across * 0.9239f + down * 0.3827f, across * 0.3827f + down * 0.9239f);
                CHECK(cells <= static_cast<float>(render->PictureReach()) && static_cast<float>(render->PictureReach()) < cells + 5.0f);
            }
            CHECK(control->Zoom() == 4 && control->GetCustomMagnification() < 0.75f);
            {   // a key's step at the end of the range, alone, is no other view; turns that wait are in the view that is asked for
                step(publish);
                CHECK(takes() && !frame(false).empty() && !render->ViewWaits(false));
                const int turned = control->Rotation();
                render->AskCamera({.zoomBy = -1, .zoomMin = control->GetVirtualZoom()});
                step([&] { render->TakeViewMail(); });
                CHECK(!render->ViewWaits(false));
                render->AskCamera({.turnBy = 1});
                render->AskCamera({.turnBy = 1});
                CHECK(render->AskedView().rotation == ((turned + 2) & 3));
                const sc4::moderncamera::State state = sc4::moderncamera::g_state;
                sc4::moderncamera::SetOn(false);   // turns that were asked of the mod before it went off count no more
                CHECK(render->AskedView().rotation == turned);
                sc4::moderncamera::SetOn(true);
                CHECK(render->AskedView().rotation == turned);
                sc4::moderncamera::g_state = state;   // (the player's pitch as it was: the grid stays)
            }
            {   // what was asked of the mod before it went off is not done once it is on again
                const sc4::moderncamera::State state = sc4::moderncamera::g_state;
                render->AskCamera({.level = 2});
                step([&] { render->TakeViewMail(); });
                for (const bool asksOn : {false, true}) {
                    render->AskCamera({.notches = 9.0f});
                    sc4::moderncamera::SetOn(false);
                    sc4::moderncamera::SetOn(true);
                    sc4::moderncamera::g_state = state;   // (the player's pitch as it was: the grid stays)
                    if (asksOn) render->AskCamera({.notches = 1.0f});
                    step([&] { render->TakeViewMail(); });
                    CHECK(control->Zoom() == 2 && control->GetCustomMagnification() == (asksOn ? sc4::moderncamera::kMagnificationScalePerWheelNotch : 1.0f));
                }
            }
            {   // the Mods window: a step switches the mod off, back to the nearest shipped zoom, and what was asked of it before counts no more
                const sc4::moderncamera::State state = sc4::moderncamera::g_state;
                const auto goes = [&](bool mod) {
                    render->AskCamera({.notches = 9.0f});
                    render->AskCamera({.on = !mod});   // the last one counts
                    render->AskCamera({.on = mod});
                    CHECK(sc4::moderncamera::On() != mod && render->ViewWaits(false) && render->PictureKept());
                    step([&] { render->TakeViewMail(); publish(); });
                    CHECK(sc4::moderncamera::On() == mod && takes() && !frame(false).empty() && !render->ViewWaits(false) && render->PictureKept());
                };
                render->AskCamera({.level = 2});
                render->AskCamera({.notches = 6.0f});
                step([&] { render->TakeViewMail(); });
                const float tilted = control->PitchAngle();
                goes(false);
                CHECK(control->Zoom() == 2 && control->GetCustomMagnification() == 1.0f && control->PitchAngle() != tilted);
                goes(true);
                CHECK(control->Zoom() == 2 && control->GetCustomMagnification() == 1.0f && !sc4::moderncamera::g_state.synced);
                render->AskCamera({.settle = true});   // the view as it is: no pitch of the player's comes of it
                step([&] { render->TakeViewMail(); publish(); });
                CHECK(takes() && !frame(false).empty() && !sc4::moderncamera::g_state.synced);
                sc4::moderncamera::g_state = state;
            }
            {   // A tilt is shown at once, ahead of its step, and the picture never goes back to an older angle (cSC43DRender::ShowAskedZoom).
                using Picture = std::vector<std::string>;
                const sc4::moderncamera::State state = sc4::moderncamera::g_state;
                const auto things = [&](const Picture& picture) {   // the two models' last draws, with their camera: in parts or not
                    Picture found;
                    for (const FakeModel* m : {&fixed, &moving}) {
                        const auto last = std::find_if(picture.rbegin(), picture.rend(), [&](const std::string& call) { return call.starts_with("texture " + std::to_string(10000 + m->id * 20) + " "); });
                        CHECK(last != picture.rend());
                        if (last != picture.rend()) found.push_back(*last);
                    }
                    return found;
                };
                const auto tilts = [&](float by) { render->AskCamera({.tilt = by}); };
                const auto takesMail = [&] { step([&] { render->TakeViewMail(); }); };
                const auto made = [&] { step([&] { render->TakeViewMail(); publish(); }); };
                const auto comes = [&] { CHECK(takes()); return frame(false); };
                const auto settles = [&] { made(), comes(), step(publish); return comes(); };   // all of the static view is sent
                const auto shows = [&](float pitch, int zoom = 1) { return render->ShownPitch() == pitch && render->GetCameraControl()->Zoom() == zoom; };
                render->AskCamera({.level = 1});
                tilts(-9.0f);
                tilts(0.25f);
                const Picture kept = settles();
                const float at = control->PitchAngle();   // the sums of it are exact
                const auto returns = [&](int zoom = 1) {
                    tilts(-9.0f);
                    tilts(0.25f);
                    settles();
                    CHECK(shows(at, zoom) && render->ShowsCityView() && !render->ViewWaits(false));
                };
                tilts(0.125f);
                const Picture ahead = frame(false);
                CHECK(shows(at + 0.125f) && things(ahead) != things(kept) && control->PitchAngle() == at && render->ShowsTiltAhead());
                CHECK(!render->ShowsCityView() && render->ViewWaits(false) && render->ViewPlace().second == ~0u);   // no tool hears of the pointer
                CHECK(frame(false) == ahead);
                tilts(-0.125f);   // back at the angle there is
                CHECK(frame(false) == kept && render->ShowsCityView());
                tilts(0.125f);   // and so when a step has taken the other one and it was not shown yet
                takesMail();
                tilts(-0.125f);
                CHECK(frame(false) == kept);
                // The drag goes on while a step is late: its picture has an older angle than the one shown, which is not seen, not even while the
                // simulation thread has the mail.
                tilts(0.0625f);
                made();
                tilts(0.0625f);
                CHECK(frame(false) == ahead);
                CHECK(takes());
                HoldsMail::While(*render, [&] { CHECK(things(frame(false)) == things(ahead) && shows(at + 0.125f) && !render->ShowsCityView()); });
                made();
                CHECK(things(comes()) == things(ahead) && shows(at + 0.125f) && render->ShowsCityView());   // the step's own is the same
                returns();
                // A zoom that is asked for after it waits for its time as any does, and the tilt stays meanwhile; so with a turn.
                cSC43DRender::zoomAheadMs = 150.0;
                double clicked = platform::PerfNowMs();
                const auto waits = [&](float pitch) {
                    frame(false);
                    CHECK(shows(pitch) || platform::PerfNowMs() - clicked >= 150.0);
                };
                tilts(0.125f);
                frame(false);
                render->AskCamera({.level = 4});
                waits(at + 0.125f);
                render->AskCamera({.level = 1});
                returns();
                tilts(0.125f);
                frame(false);
                made();
                clicked = platform::PerfNowMs();
                render->AskCamera({.level = 4});
                CHECK(takes());
                waits(at + 0.125f);
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
                CHECK(!frame(false).empty() && shows(at + 0.125f, 4));
                cSC43DRender::zoomAheadMs = 1.0e9;
                render->AskCamera({.level = 1});
                returns();
                tilts(0.125f);
                frame(false);
                render->AskCamera({.turnBy = 1});
                CHECK(!frame(false).empty() && shows(at + 0.125f));
                render->AskCamera({.turnBy = -1});
                returns();
                // One that is asked for in mid-drag, while a step with an older angle is on its way: that angle is not seen.
                for (const sc4::moderncamera::Ask& other : {sc4::moderncamera::Ask{.level = 4}, sc4::moderncamera::Ask{.turnBy = 1}}) {
                    tilts(0.0625f);
                    frame(false);
                    made();
                    tilts(0.0625f);
                    render->AskCamera(other);
                    CHECK(!frame(false).empty() && shows(at + 0.125f));
                    CHECK(takes() && !frame(false).empty() && shows(at + 0.125f) && render->ShowsTiltAhead());
                    made();
                    CHECK(!comes().empty() && shows(at + 0.125f, other.level == 4 ? 4 : 1) && render->ShowsCityView() && !render->ShowsTiltAhead());
                    render->AskCamera({.level = 1});
                    if (other.turnBy) render->AskCamera({.turnBy = -1});
                    returns();
                }
                {   // None is shown whose picture takes too long: the last one stays, also where a step comes with an older angle.
                    const double any = std::exchange(cSC43DRender::zoomAheadCostMs, 50.0);
                    const auto costs = [&](double ms) {   // (a picture that draws all of the view notes its own time)
                        std::ranges::fill(render->wholeMs, ms);
                        return frame(false);
                    };
                    tilts(0.03125f);
                    CHECK(costs(51.0) == kept && shows(at));
                    tilts(0.03125f);
                    CHECK(!costs(49.0).empty() && shows(at + 0.0625f));
                    tilts(0.03125f);
                    CHECK(!costs(51.0).empty() && shows(at + 0.0625f));
                    made();
                    tilts(0.03125f);
                    CHECK(!costs(49.0).empty() && shows(at + 0.125f));
                    std::ranges::fill(render->wholeMs, 51.0);
                    CHECK(!takes() && !costs(51.0).empty() && shows(at + 0.125f));   // the step's is left out, for the next one
                    tilts(0.03125f);
                    CHECK(!costs(49.0).empty() && shows(at + 0.125f));   // that would be older again
                    made();
                    std::ranges::fill(render->wholeMs, 51.0);
                    CHECK(takes() && !costs(51.0).empty() && shows(at + 0.15625f) && render->ShowsCityView());
                    tilts(-0.03125f);
                    CHECK(!costs(49.0).empty() && shows(at + 0.125f));
                    cSC43DRender::zoomAheadMs = 0.0;   // a dear zoom after it is left out, and the tilt stays
                    render->AskCamera({.level = 4});
                    render->wholeMs[1] = 60.0, render->wholeMs[4] = 55.0;   // (nor is the way back dearer: the picture is of that zoom)
                    CHECK(!frame(false).empty() && shows(at + 0.125f));
                    render->AskCamera({.level = 1});
                    returns();
                    std::ranges::fill(render->wholeMs, 49.0);   // the zoom that is shown ahead is tilted on in the same way
                    render->AskCamera({.level = 4});
                    CHECK(!frame(false).empty() && shows(at, 4) && !render->ShowsTiltAhead());
                    tilts(0.03125f);
                    CHECK(!costs(49.0).empty() && shows(at + 0.03125f, 4));
                    tilts(0.03125f);
                    CHECK(!costs(51.0).empty() && shows(at + 0.03125f, 4));
                    std::ranges::fill(render->wholeMs, 51.0);
                    render->wholeMs[1] = 49.0;   // nor does the kept zoom come back for the angle
                    CHECK(!frame(false).empty() && shows(at + 0.03125f, 4));
                    render->AskCamera({.level = 1});
                    cSC43DRender::zoomAheadMs = 1.0e9;
                    cSC43DRender::zoomAheadCostMs = any;
                    std::ranges::fill(render->wholeMs, 0.0);
                    returns();
                }
                {   // The first picture of a tilted view reaches as far as the next tilt shows of it, over hills too, and that goes no further.
                    host.low = 100.0f, host.high = 600.0f;
                    FakeModel far;   // out of it: something is left to send
                    far.id = 9, far.properties = 2;
                    far.SetLook(FakeModel::kCalls);
                    put(far, 3600.0f);
                    step([&] { CHECK(render->InsertModel(&far)); });
                    render->AskCamera({.level = 4});
                    settles();
                    for (const float by : {0.15f, -0.15f}) {
                        tilts(0.125f);
                        made();
                        comes();
                        CHECK(shows(at + 0.125f, 4) && render->ShowsCityView());
                        tilts(2.0f * by);
                        CHECK(!frame(false).empty() && shows(at + 0.125f + by, 4));
                        returns(4);
                    }
                    for (const bool with : {true, false}) {   // a zoom's step, with a part of the tilt or before it: that one looks no further, and the next one is shown
                        if (with) tilts(0.0625f);
                        render->AskCamera({.level = 3});
                        made();
                        const float shown = at + 0.125f;
                        tilts(with ? 0.0625f : 0.125f);
                        CHECK(!frame(false).empty() && shows(shown, 4));
                        CHECK(takes() == with && !frame(false).empty() && shows(shown, with ? 3 : 4));
                        made();
                        CHECK(takes() && !frame(false).empty() && shows(shown, 3) && render->ShowsCityView());
                        render->AskCamera({.level = 4});
                        returns(4);
                    }
                    host.low = host.high = 0.0f;
                    step([&] { CHECK(render->RemoveModel(&far)); });
                    render->AskCamera({.level = 1});
                    returns();
                }
                render->AskCamera({.on = false});   // the mod goes off: no tilt
                takesMail();
                CHECK(!sc4::moderncamera::On() && frame(false) == kept && control->PitchAngle() != at);
                render->AskCamera({.on = true});
                takesMail();
                sc4::moderncamera::g_state = state;
                render->AskCamera({.level = 2});   // (tilted again)
                takesMail();
            }
            render->AskView({1, 0});
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(takes() && !frame(false).empty());
        }
        // The view scrolls while the other one is on its way: that one shows the place where the scroll has come to, and so does the city.
        cS3DVector3 target;
        ask({2, 0}, [&] {
            render->ScrollView(0.0f, 0.2f);   // as far as a scroll comes while a picture is made: the step looked at that
            target = render->GetCameraControl()->ViewTarget();
            CHECK(target.x != control->ViewTarget().x);
        });
        CHECK(render->GetCameraControl()->ViewTarget().x == target.x && render->GetCameraControl()->Zoom() == 2);
        CHECK(render->ViewWaits() && !render->ViewWaits(false));   // the zoom is there; the place is in the mail
        {   // a click on this picture, for whoever has the city, whose camera is not there yet
            cS3DVector3 seen, there;
            const auto place = render->ViewPlace();
            CHECK(render->GetCamera()->Project(target, seen));
            step([&] {
                const auto now = render->ViewPlace();
                const float dx = std::round(now.first.x - place.first.x), dy = std::round(now.first.y - place.first.y);   // as ToolsHandle
                CHECK(now.second == place.second && dx != 0 && render->GetCamera()->Project(target, there));
                CHECK(std::fabs(there.x - (seen.x - dx)) <= 1.0f && std::fabs(there.y - (seen.y + dy)) <= 1.0f);
            });
        }
        step([&] { render->TakeCameraMail(); publish(); });
        CHECK(!render->ViewWaits());
        CHECK(takes() && control->ViewTarget().x == target.x && control->ViewTarget().z == target.z);
        frame(false);
        {   // One side is put aside while it has the camera's mail: the other goes on, the newest scroll comes at once, and what was asked with the next.
            const auto askedZoom = [&] { return render->AskedView().zoom; };
            for (const float by : {40.0f, 80.0f}) render->LookFreely({target.x + by, target.y, target.z});
            render->AskView({3, 0});
            HoldsMail::While(*render, [&] {   // the main thread
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                CHECK(control->ViewTarget().x == target.x + 80.0f && control->GetVirtualZoom() == 2);
            });
            CHECK(takes() && !frame(false).empty() && askedZoom() == 3 && render->GetCameraControl()->Zoom() == 2);
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(control->GetVirtualZoom() == 3);
            std::atomic<bool> has{false}, over{false};
            std::thread sim([&] { step([&] { HoldsMail::While(*render, [&] { for (has = true; !over;) std::this_thread::yield(); }); }); });
            while (!has) std::this_thread::yield();
            CHECK(!takes() && !frame(false).empty() && render->GetCameraControl()->Zoom() == 2);   // the step's picture of the zoom comes with the next
            render->LookFreely({target.x + 60.0f, target.y, target.z});
            render->AskView({2, 0});
            CHECK(askedZoom() == 2 && render->ViewWaits());
            over = true;
            sim.join();
            CHECK(takes() && render->GetCameraControl()->Zoom() == 3 && render->GetCameraControl()->ViewTarget().x == target.x + 60.0f && askedZoom() == 2);
            frame(false);
            step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            CHECK(takes() && control->GetVirtualZoom() == 2 && control->ViewTarget().x == target.x + 60.0f && !render->ViewWaits(false));
            frame(false);
            render->LookFreely(target);
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(takes());
            frame(false);
        }
        {   // It scrolls further than the step looked for the other view's picture: the old view stays, scrolls on and takes no click, until a
            // step's picture is there that was made where the scroll has come to.
            platform::ToolEvents& events = platform::ToolEventQueue();
            const auto click = [&] { return events.Push({.kind = platform::ToolEventKind::DownL, .x = 100, .y = 100}, [&] { return render->ShowsCityView(); }); };
            const auto zoomTo = [&](int zoom) {
                render->AskView({zoom, 0});
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            };
            const cS3DVector3 made = control->ViewTarget();
            cS3DVector3 far = made;
            far.x += 1500.0f;
            zoomTo(4);
            render->LookFreely(far);   // (a script's `look` goes the scroll's way)
            CHECK(!takes() && !frame(false).empty() && !click() && render->ViewWaits(false));
            CHECK(render->GetCameraControl()->Zoom() == 2 && render->GetCameraControl()->ViewTarget().x == far.x);
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(control->ViewTarget().x == far.x && takes());
            const std::uint64_t beyond = render->movingStats.beyond;
            CHECK(!frame(false).empty() && render->movingStats.beyond == beyond && render->Statics()->missing == 0);
            CHECK(render->GetCameraControl()->Zoom() == 4 && render->GetCameraControl()->ViewTarget().x == far.x && click());
            step([&] {   // the ground under the click is the shown one
                render->TakeCameraMail();
                events.Drain([&](const platform::ToolEvent&) { CHECK(control->ViewTarget().x == far.x); });
            });
            // It always scrolls further than a step looked: the fourth picture is shown where it was made, the rest of the scroll given up.
            zoomTo(3);
            for (int i = 0; i < 3; ++i) {
                render->LookFreely(i == 1 ? far : made);
                CHECK(!takes() && render->GetCameraControl()->Zoom() == 4);
                step([&] { render->TakeCameraMail(); publish(); });
            }
            render->LookFreely(far);
            CHECK(takes() && !frame(false).empty() && render->GetCameraControl()->Zoom() == 3 && render->GetCameraControl()->ViewTarget().x == made.x);
            step([&] { render->TakeCameraMail(); CHECK(control->ViewTarget().x == made.x); });
            zoomTo(2);   // back, for what follows
            CHECK(takes() && !frame(false).empty());
            render->LookFreely(made);
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(takes() && !frame(false).empty() && !render->ViewWaits());
        }
        {   // In a city larger than the game's largest a picture has what moves as far as a scroll comes in four seconds (CopyReach): all of that is
            // there on the way. A view that goes further stays where it was for the next picture; what has left comes back as it was.
            const float whole = std::exchange(cSC43DRender::wholeCopyMetres, 0.0f);
            const cS3DVector3 middle = control->ViewTarget();
            const auto comes = [&] {
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                CHECK(takes());
                return frame(false);
            };
            const auto goes = [&](int way, float seconds) {   // at full speed (cSC4View3DWin::ScrollStep), from the middle, in one of eight directions
                render->LookFreely(middle);
                render->ScrollView(static_cast<float>(way) * 0.7853982f, seconds * 25.0f);
                return render->GetCameraControl()->ViewTarget();
            };
            render->AskView({4, 0});
            comes();
            std::vector<FakeModel> cars(9);   // where the scrolls end, and one far away
            for (int i = 0; i < 9; ++i) {
                const cS3DVector3 at = goes(i % 8, i < 8 ? 4.0f : 12.0f);
                cars[i].id = 60 + i;
                cars[i].properties = 0;
                cars[i].SetLook(FakeModel::kPlain);
                put(cars[i], at.x);
                cars[i].worldBox.min[2] = at.z - 4.0f, cars[i].worldBox.max[2] = at.z + 4.0f;
            }
            scene::MoverDrawing& drawing = render->Movers()->drawing;
            const auto sees = [&](const FakeModel& car) {   // the last picture, and as it was at its time
                drawing.Walk(drawing.at);
                return std::ranges::any_of(drawing.lists[0], [&](const auto& e) { return e.model->kind == scene::Moving::Kind::Plain && e.model->box.min[0] == car.worldBox.min[0] && e.model->box.min[2] == car.worldBox.min[2]; });
            };
            const auto seen = [&](int car) { return sees(cars[car]); };
            const auto waits = [&] { return render->ViewWaits(false); };
            step([&] { for (FakeModel& car : cars) CHECK(render->InsertModel(&car)); });
            render->LookFreely(middle);
            const std::vector<std::string> near = comes();
            const std::size_t count = render->Movers()->Count();
            for (int i = 0; i < 8; ++i) {
                goes(i, 4.0f);
                CHECK(!frame(false).empty() && seen(i) && !seen((i + 4) % 8) && !waits());
            }
            render->LookFreely(middle);
            CHECK(frame(false) == near && !waits());
            {   // The view has gone as far as it may, and there a car is on its way out of what it may look at: its newest place is behind the edge.
                float seconds = 4.0f;
                while (seconds < 8.0f && (goes(0, seconds + 0.05f), frame(false), !waits())) seconds += 0.05f;
                CHECK(seconds < 5.0f);
                const cS3DVector3 end = goes(0, 4.0f);
                const float length = std::hypot(end.x - middle.x, end.z - middle.z);
                FakeModel model;
                FakeCar car;
                model.id = 70;
                model.properties = 0;
                model.SetLook(FakeModel::kPlain);
                model.owner = &car;
                car.model = &model;
                const auto stands = [&](float metres) {   // so far from the middle; returns its first column
                    const float x = middle.x + (end.x - middle.x) * metres / length, z = middle.z + (end.z - middle.z) * metres / length;
                    put(model, x);
                    model.worldBox.min[2] = z - 4.0f, model.worldBox.max[2] = z + 4.0f;
                    model.transform.translation[0] = x, model.transform.translation[2] = z;
                    SC4RectFloat rect;
                    render->WorldToContainerRect(model.worldBox.min, model.worldBox.max, rect, 0);
                    return static_cast<int>(rect.x0 / drawing.link.Current().body.pitch);
                };
                float behind = length;
                while (behind < 2.0f * length && stands(behind) <= drawing.link.Current().body.copied.x1) behind += 1.0f;
                const auto moves = [&](float metres, bool first) {
                    render->LookFreely(middle);
                    step([&] {
                        stands(metres);
                        CHECK(first ? render->InsertModel(&model) : render->MoveModel(&model));
                        scene::movingTicks = {scene::movingTicks.count + 1, platform::PerfNowMs()};
                        render->TakeCameraMail();
                        publish();
                    });
                    CHECK(takes());
                    goes(0, seconds);
                    return frame(false);
                };
                CHECK(!moves(behind - 40.0f, true).empty() && sees(model) && !waits());
                CHECK(!moves(behind, false).empty() && drawing.fraction < 1.0f && sees(model) && !waits());
                step([&] { CHECK(render->RemoveModel(&model)); });
                render->LookFreely(middle);
                CHECK(comes() == near);
            }
            const cS3DVector3 far = goes(8, 12.0f);
            CHECK(frame(false) == near && waits() && render->GetCameraControl()->ViewTarget().x == far.x);
            const std::vector<std::string> there = comes();
            CHECK(there != near && seen(8) && !waits() && render->Movers()->Count() == 1 && count > 8);   // the eight and what the middle has; now the last one
            render->LookFreely(middle);
            CHECK(frame(false) == there && waits());
            CHECK(comes() == near && !waits() && render->Movers()->Count() == count);
            // it jumps on before the picture of the first jump comes: that shows the first place, never one without what moves there
            goes(8, 12.0f);
            step([&] { render->TakeCameraMail(); publish(); });
            goes(4, 12.0f);
            CHECK(takes() && frame(false) == there && seen(8) && waits());
            comes();
            CHECK(!waits());
            // The city jumps in a step, and before that picture is taken a zoom is shown ahead at the old place: the picture has neither that nor all
            // that the zoom looks at, so it is shown as it was made.
            cSC43DRender::wholeCopyMetres = whole;   // (the old place's has all of it)
            render->LookFreely(middle);
            comes();
            cSC43DRender::wholeCopyMetres = 0.0f;
            step([&] { control->SetViewTargetPosition(far); render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            const double ahead = std::exchange(cSC43DRender::zoomAheadMs, 0.0);
            render->AskView({0, 0});
            CHECK(!frame(false).empty() && render->GetCameraControl()->Zoom() == 0 && render->GetCameraControl()->ViewTarget().x == middle.x);
            CHECK(takes());
            for (int i = 0; i < 2; ++i) {
                CHECK(frame(false) == there && seen(8));
                CHECK(render->GetCameraControl()->Zoom() == 4 && render->GetCameraControl()->ViewTarget().x == far.x);
            }
            cSC43DRender::zoomAheadMs = ahead;
            comes();
            CHECK(render->GetCameraControl()->Zoom() == 0);
            step([&] { for (FakeModel& car : cars) CHECK(render->RemoveModel(&car)); });
            cSC43DRender::wholeCopyMetres = whole;
            render->LookFreely(middle);
            comes();
            render->AskView({2, 0});
            comes();
        }
        {   // The city moves its camera itself, in a step or a tick: the drawing follows with the step's picture.
            const cS3DVector3 from = control->ViewTarget();
            const auto shown = [&] { return render->GetCameraControl()->ViewTarget().x - from.x; };
            const auto there = [&] { return control->ViewTarget().x - from.x; };
            const auto moves = [&](float x, float speed) {
                control->SetViewTargetPosition({from.x + x, from.y, from.z});
                if (speed != 0.0f) control->SetViewTargetVelocity({speed, 0.0f, 0.0f});
            };
            const auto near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
            const auto draws = [&] { return takes() && !frame(false).empty(); };
            const auto waits = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
            // it follows what the player drives: on with its speed between two pictures, no longer than a step may last
            movers.drives = true;
            step([&] { moves(8.0f, 40.0f); render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            CHECK(shown() == 0.0f && draws() && near(shown(), 8.0f));
            waits(20);
            CHECK(!takes() && !frame(false).empty() && shown() > 8.5f && shown() <= 12.01f);
            waits(150);
            CHECK(!takes() && near(shown(), 12.0f));
            // a click on the picture as it is shown has the city's ground at the point that ToolsHandle gives the tools
            {
                const auto ground = [&](int x, int y) {
                    float point[3] = {static_cast<float>(x), static_cast<float>(y), 0.0f};
                    render->GetViewUtilities()->UnProjectPointFromViewportCoordinatesToWorldCoordinates(point);
                    return std::pair{point[0], point[2]};
                };
                const auto clicked = ground(100, 100), pixel = ground(101, 101);
                const auto place = render->ViewPlace();
                step([&] {
                    const auto now = render->ViewPlace();
                    const int dx = static_cast<int>(std::lround(now.first.x - place.first.x)), dy = static_cast<int>(std::lround(now.first.y - place.first.y));
                    const auto got = ground(100 - dx, 100 + dy), unmoved = ground(100, 100);
                    const auto off = [&](const std::pair<float, float>& at) { return std::hypot(at.first - clicked.first, at.second - clicked.second); };
                    CHECK(now.second == place.second && (dx != 0 || dy != 0) && off(got) <= off(pixel) && off(unmoved) > off(got));
                });
            }
            step(publish);   // the follow ends: the camera stays, the drawing with it
            CHECK(draws() && near(shown(), 8.0f) && near(there(), 8.0f));
            waits(20);
            CHECK(!takes() && near(shown(), 8.0f));
            // the player's scroll, made while a picture of the follow waits, wins
            step([&] { moves(16.0f, 40.0f); publish(); });
            render->LookFreely({from.x - 30.0f, from.y, from.z});
            CHECK(draws() && near(shown(), -30.0f));
            waits(20);
            CHECK(!takes() && near(shown(), -30.0f));
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(near(there(), -30.0f) && draws() && near(shown(), -30.0f));
            // a jump is made whatever the player does, and a scroll goes on from there: in the mail, or on its way to the city
            step([&] { moves(60.0f, 0.0f); publish(); });
            render->LookFreely({from.x - 40.0f, from.y, from.z});
            CHECK(draws() && near(shown(), 60.0f));
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(near(there(), 60.0f) && draws() && near(shown(), 60.0f));
            render->LookFreely({from.x - 40.0f, from.y, from.z});
            step([&] { moves(20.0f, 0.0f); render->TakeCameraMail(); publish(); });
            CHECK(near(there(), 20.0f) && draws() && near(shown(), 20.0f));
            render->ScrollView(0.0f, 0.01f);
            const float on = shown();
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(on != 20.0f && near(there(), on) && draws() && near(shown(), on));
            // ... and also when the city takes that scroll before the drawing has seen the jump (a take by name comes before the next picture)
            step([&] { moves(60.0f, 0.0f); publish(); });
            render->LookFreely({from.x - 40.0f, from.y, from.z});
            step([&] { render->TakeCameraMail(); CHECK(near(there(), 60.0f)); });
            CHECK(draws() && near(shown(), 60.0f));
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(near(there(), 60.0f) && draws() && near(shown(), 60.0f));
            // ... while a view is on its way, too
            const sc4::CameraZoomRotation was = render->AskedView();
            render->AskView({4, was.rotation});
            step([&] { render->TakeViewMail(); moves(500.0f, 0.0f); publish(); });
            render->ScrollView(0.0f, 0.01f);
            CHECK(draws() && near(shown(), 500.0f) && render->GetCameraControl()->Zoom() == 4);
            step([&] { render->TakeCameraMail(); publish(); });
            CHECK(near(there(), 500.0f) && draws() && near(shown(), 500.0f));
            // a tick zooms and jumps while a picture of the step before is not taken, and the main thread draws beside it (for SAN=thread)
            step([&] { moves(8.0f, 40.0f); publish(); });
            std::atomic<bool> zooms{false};
            std::atomic<int> beside{0};
            g_besideStep = [&] {
                if (!zooms) return;
                CHECK(!frame(false).empty());
                beside.fetch_add(1, std::memory_order_relaxed);
            };
            step([&] {
                zooms = true;
                control->SetZoom(static_cast<float>(was.zoom));
                moves(0.0f, 0.0f);
                for (int i = 0; i < 5000 && beside.load(std::memory_order_relaxed) < 2; ++i) waits(1);
                zooms = false;
                CHECK(render->StepContext() == nullptr);
            });
            g_besideStep = nullptr;
            CHECK(draws() && near(shown(), 8.0f) && render->GetCameraControl()->Zoom() == 4 && !render->ShowsCityView());
            step(publish);
            CHECK(draws() && near(shown(), 0.0f) && near(there(), 0.0f) && render->GetCameraControl()->Zoom() == was.zoom);
            CHECK(render->ShowsCityView() && render->PictureKept() && render->Statics()->missing == 0);
            movers.drives = false;
            {   // It follows a car on a straight road, 10 m ahead of the view: both go the same way in the same time, so the car stands on the screen.
                const cS3DVector3 start = control->ViewTarget();
                FakeCar car;
                float way = 0.0f;
                car.model = &moving;
                car.flags = scene::MovingPlace::kFollowed;
                sc4::MotionLog& motion = sc4::motionLog;
                const auto drive = [&](float metres, const std::function<void()>& more = {}) {
                    step([&] {
                        moving.owner = &car;
                        way += metres;
                        moving.transform.translation[0] = start.x + way + 10.0f, moving.transform.translation[1] = start.y, moving.transform.translation[2] = start.z;
                        put(moving, start.x + way + 10.0f);
                        render->MoveModel(&moving);
                        if (metres != 0.0f) control->SetViewTargetPosition({start.x + way, start.y, start.z}), control->SetViewTargetVelocity({40.0f, 0.0f, 0.0f});
                        scene::movingTicks = {scene::movingTicks.count + 1, platform::PerfNowMs()};
                        if (more) more();
                        render->TakeCameraMail();
                        render->TakeViewMail();
                        publish();
                    });
                };
                const auto carAt = [&] {   // where the last picture has it
                    const scene::MoverDrawing& drawing = render->Movers()->drawing;
                    const auto& rows = drawing.link.Current().body.places;
                    CHECK(!rows.empty() && rows[0].number == car.mark.number);
                    const auto pose = drawing.places.At(0, drawing.fraction);
                    return cS3DVector3{pose.place[0], pose.place[1], pose.place[2]};
                };
                const auto view = [&] { return render->GetCameraControl()->ViewTarget().x - start.x; };
                const auto onScreen = [&] {
                    cS3DVector3 out;
                    CHECK(render->GetCamera()->Project(carAt(), out));
                    return out;
                };
                int between = 0;
                float most = 0.0f, was = 0.0f;   // the car's longest way on the screen from picture to picture; the view's place
                std::set<float> places;
                std::optional<cS3DVector3> before;
                const auto shows = [&](int pictures) {
                    for (int i = 0; i < pictures; ++i) {
                        CHECK(!frame(false).empty());
                        const cS3DVector3 now = onScreen();
                        if (before) most = std::max({most, std::fabs(now.x - before->x), std::fabs(now.y - before->y)});
                        before = now;
                        CHECK(near(carAt().x - start.x - view(), 10.0f) && view() >= was - 0.01f && view() <= way + 0.01f);   // and the view goes on, never back
                        was = view();
                        places.insert(was);
                        between += render->Movers()->drawing.fraction < 1.0f;
                        waits(4);
                    }
                };
                drive(4.0f);
                CHECK(takes() && !frame(false).empty() && near(view(), way));   // it begins: there at once, as the original
                was = view();
                shows(2);
                for (int k = 0; k < 6; ++k) {
                    drive(8.0f);
                    CHECK(takes());
                    if (k == 5) motion.Start(8, 1000);
                    shows(8);
                    CHECK(near(view(), way) || render->Movers()->drawing.fraction < 1.0f);
                }
                std::printf("a followed car: at most %.2f pixels on the screen from picture to picture, %d of them between two steps, %zu places of the view\n", static_cast<double>(most), between, places.size());
                CHECK(most <= 1.01f && between > 24 && places.size() > 24);
                {   // the log says the same: once a picture the view, and what a metre is on the screen
                    const auto things = LoggedThings(motion);
                    int views = 0;
                    for (const auto& picture : things)
                        for (const auto& thing : picture) {
                            if (thing.extra != sc4::MotionLog::Thing::kView) continue;
                            ++views;
                            CHECK(&thing == &picture.front() && thing.number == scene::kTheView && near(thing.newest[0] - start.x, way));
                            const float metre = std::hypot(thing.heading[0], thing.packet[0]);
                            cS3DVector3 one, two;
                            CHECK(render->GetCamera()->Project(cS3DVector3{start.x, start.y, start.z}, one) && render->GetCamera()->Project(cS3DVector3{start.x + 64.0f, start.y, start.z}, two));
                            CHECK(std::fabs(metre * 64.0f - std::hypot(two.x - one.x, two.y - one.y)) < 0.5f);
                        }
                    CHECK(views == 8 && things.size() == 8 && near(things.back().front().drawn[0] - start.x, view()));
                    motion.Stop();
                }
                {   // what was put over a place in the city's view (a callout) is drawn over it, by what is between the two views
                    cS3DVector3 there, drawn;
                    std::pair<cS3DVector2, std::uint32_t> city;
                    const cS3DVector3 house{start.x + 20.0f, start.y, start.z + 30.0f};
                    drive(8.0f, [&] { city = render->ViewPlace(); CHECK(render->GetCamera()->Project(house, there)); });
                    CHECK(takes());
                    float apart = 0.0f;
                    for (int i = 0; i < 6; ++i) {
                        shows(1);
                        const auto now = render->ViewPlace();
                        CHECK(now.second == city.second && render->GetCamera()->Project(house, drawn));
                        const float dx = std::round(now.first.x - city.first.x), dy = std::round(now.first.y - city.first.y);
                        CHECK(std::fabs(there.x - dx - drawn.x) <= 1.0f && std::fabs(there.y + dy - drawn.y) <= 1.0f);
                        apart = std::max(apart, std::fabs(dx) + std::fabs(dy));
                    }
                    CHECK(apart > 1.0f);
                }
                {   // A press in a follow, the ordinary way: made on the picture's view, handled on the city's, which is further on as the cars are.
                    FakeModel other, house;
                    FakeCar second;
                    second.model = &other, other.owner = &second;
                    const auto stand = [](FakeModel& m, float x, float y, float z) {
                        const float at[3] = {x, y, z};
                        for (int i = 0; i < 3; ++i) m.transform.translation[i] = at[i], m.worldBox.min[i] = at[i] - 4.0f, m.worldBox.max[i] = at[i] + 4.0f;
                    };
                    float ahead = start.x + way + 20.0f;
                    const auto goes = [&] {
                        drive(16.0f, [&] { stand(other, ahead += 12.0f, start.y, start.z + 30.0f), render->MoveModel(&other); });
                        CHECK(takes());
                        shows(1);
                    };
                    step([&] {
                        for (FakeModel* m : {&other, &house}) m->id = m == &other ? 3 : 4, m->properties = m == &other ? 0 : 2, m->SetLook(FakeModel::kCalls);
                        stand(other, ahead, start.y, start.z + 30.0f), stand(house, start.x + way + 30.0f, start.y, start.z - 30.0f);
                        house.owner = &g_building;
                        CHECK(render->InsertModel(&other) && render->InsertModel(&house));
                    });
                    goes(), goes();
                    for (FakeModel* m : {&moving, &other, &house}) m->radius = 2.5f;
                    const scene::MovingPlaces& drawn = render->Movers()->drawing.places;
                    const auto place = [&](platform::ToolEvent& event) {   // as the window's host
                        const auto [at, view] = render->ViewPlace();
                        event.view = view, event.viewX = at.x, event.viewY = at.y;
                    };
                    for (FakeModel* m : {&moving, &other, &house}) {
                        cS3DVector3 at{m->transform.translation[0], m->transform.translation[1], m->transform.translation[2]};
                        for (std::size_t row = 0; row < drawn.Count(); ++row)
                            if (m != &house && drawn.Number(row) == (m == &moving ? car : second).mark.number) at.x = drawn.At(row, render->Movers()->drawing.fraction).place[0];
                        CHECK(m == &house || m->transform.translation[0] - at.x > 5.0f);
                        render->GetViewUtilities()->ProjectPointToViewportCoordinates2D(&at.x);
                        platform::ToolEvent press{.kind = platform::ToolEventKind::DownL, .x = static_cast<int>(std::lround(at.x)), .y = static_cast<int>(std::lround(at.y))};
                        place(press);
                        press.drawn = render->DrawnNear(press.x, press.y);
                        platform::ToolEventQueue().Push(press);
                    }
                    std::vector<s3d::cIS3DModelInstance*> hits;
                    step([&] {
                        platform::ToolEventQueue().Drain([&](const platform::ToolEvent& press) {
                            platform::ToolEvent now;
                            place(now);
                            const auto on = press.On(now);
                            CHECK(on && *on != std::pair(press.x, press.y));
                            s3d::cIS3DModelInstance*& hit = hits.emplace_back();
                            if (on && render->Pick(on->first, on->second, nullptr, hit)) hit->Release();
                        });
                        moving.radius = 0.0f;
                        CHECK(render->RemoveModel(&other) && render->RemoveModel(&house));
                        publish();
                    });
                    CHECK((hits == std::vector<s3d::cIS3DModelInstance*>{&moving, &other, &house}));
                    CHECK(takes());
                    shows(1);
                }
                {   // a named take without a picture leaves the view where it is, and one with a picture has both at their newest place
                    drive(8.0f);
                    CHECK(takes());
                    shows(2);
                    const float at = view();
                    city([&] { render->LeaveView(); });
                    CHECK(near(view(), at));
                    shows(1);
                    drive(8.0f);
                    CHECK(takes());
                    shows(1);
                    frame(true);
                    city([&] { render->LeaveView(); });
                    CHECK(near(view(), way) && near(carAt().x - start.x, way + 10.0f));
                    shows(2);
                }
                // a zoom in the middle: the new view has both on their way, too
                const sc4::CameraZoomRotation zoomed = render->AskedView();
                for (const int to : {4, zoomed.zoom}) {
                    drive(8.0f);
                    CHECK(takes());
                    shows(2);
                    render->AskView({to, zoomed.rotation});
                    cSC43DRender::zoomAheadMs = 0.0;   // (shown ahead of its step, the car stays as far from the view's middle)
                    before.reset();
                    shows(2);
                    CHECK(render->GetCameraControl()->GetVirtualZoom() == to && render->GetViewUtilities()->Zoom() != render->GetCameraControl()->Zoom());
                    cSC43DRender::zoomAheadMs = 1.0e9;
                    drive(8.0f);
                    CHECK(takes() && render->GetCameraControl()->GetVirtualZoom() == to);
                    before.reset();
                    shows(3);
                }
                // The follow ends as the car goes, or in a pause: the view comes to where the city's stands, and stays.
                drive(8.0f);
                CHECK(takes());
                shows(1);
                drive(0.0f);
                CHECK(takes());
                shows(1);
                CHECK(view() < way - 0.5f);
                waits(260);
                shows(2);
                CHECK(near(view(), way) && near(there() + from.x - start.x, way));
                // A scroll in the middle ends it: the view stays where the player has it while the car goes on, before the city hears of it and after.
                drive(8.0f);
                CHECK(takes());
                shows(2);
                render->LookFreely({start.x - 30.0f, start.y, start.z});
                waits(5);
                CHECK(!frame(false).empty() && near(view(), -30.0f));
                step([&] { way += 8.0f; control->SetViewTargetPosition({start.x + way, start.y, start.z}); control->SetViewTargetVelocity({40.0f, 0.0f, 0.0f}); publish(); });   // it has not
                CHECK(takes() && !frame(false).empty() && near(view(), -30.0f));
                step([&] { render->TakeCameraMail(); publish(); });
                CHECK(takes() && !frame(false).empty() && near(view(), -30.0f) && near(there() + from.x - start.x, -30.0f));
                CHECK(!render->Movers()->drawing.link.Current().body.ViewRow());
                was = way = -30.0f;
                for (int k = 0; k < 2; ++k) {
                    drive(8.0f);
                    CHECK(takes());
                    shows(1);
                }
                // a scroll and another follow in one step: the view starts there, not from where the last follow had it
                render->LookFreely({start.x + way - 12.0f, start.y, start.z});
                step([&] {
                    render->TakeCameraMail();
                    way += 8.0f;
                    control->SetViewTargetPosition({start.x + way, start.y, start.z}), control->SetViewTargetVelocity({40.0f, 0.0f, 0.0f});
                    scene::movingTicks = {scene::movingTicks.count + 1, platform::PerfNowMs()};
                    publish();
                });
                CHECK(takes() && !frame(false).empty() && near(view(), way));
                // a jump out of a follow is made at once
                step([&] { control->SetViewTargetPosition({start.x + 40.0f, start.y, start.z}); publish(); });
                CHECK(takes() && near(view(), 40.0f) && !frame(false).empty() && near(view(), 40.0f));
                step([&] { control->SetViewTargetPosition(start); moving.owner = nullptr; put(moving, 2070.0f); render->MoveModel(&moving); publish(); });
                CHECK(takes() && !frame(false).empty() && near(view(), 0.0f));
            }
            driver.parts = 0;
        }
        if (withStore) {
            // A new view that takes long is drawn in parts: the old picture stands still, with what moves in it, until the new one is whole. That is as if
            // drawn at once, for all that was built, scrolled and asked for meanwhile. A pixel tells its view, light and place, and whether the house stands there.
            constexpr int wide = 640, high = 480, kChanged = 1000000;
            const int age = std::exchange(host.settings.dirtyMaxAge, 0);
            const double busy = std::exchange(cSC43DRender::sweepBusyMs, 1.0e9), late = std::exchange(cSC43DRender::sweepLateMs, 1.0e9), soon = std::exchange(cSC43DRender::sweepSoonMs, 1.0e9),
                         most = std::exchange(cSC43DRender::sweepPictureMs, 0.0), from = std::exchange(cSC43DRender::sweepFromMs, 0.0);   // however slow this is
            int movedX = 0, movedY = 0, drawn = 0;   // as above
            std::size_t restored = 0;
            const auto moved = [&] {
                for (std::size_t i = store.restoreLog.size(); i-- > restored;)
                    if (const auto& r = store.restoreLog[i]; r[0] != r[4] || r[1] != r[5]) return std::array{movedX + r[4] - r[0], movedY + r[5] - r[1]};
                return std::array{movedX, movedY};
            };
            const std::uint32_t widthBefore = std::exchange(store.width, 640);
            store.frame.assign(wide * high, 0);
            store.stored = store.frame;
            const cS3DBoundingBox house{{2010.0f, 0.0f, 2010.0f}, {2080.0f, 30.0f, 2080.0f}};
            bool stands = true;
            int lotView = -1;
            std::array<int, 4> lot{};   // the house's in that view
            const auto viewOf = [](const sc4::cSC4CameraControl& of) { return of.GetVirtualZoom() * 4 + of.Rotation(); };
            driver.pixels = &store.frame;
            paint = [&](SC4DrawContext& context) {
                context.SetSelfLitShade({0.0f, 0.0f, 0.0f});
                context.ResetShade();
                const int now = static_cast<int>(std::lround(1.0f / driver.colour[1])) % 16, view = viewOf(*render->GetCameraControl());
                const std::array<int, 2> by = moved();
                if (std::exchange(lotView, view) != view) {
                    render->GetViewUtilities()->ProjectBoundingBoxToViewportRectangle(house.min, house.max, &lot[0], &lot[2]);
                    for (int i = 0; i < 4; ++i) lot[i] += (i < 2 ? 3 : -3) - by[i % 2];
                }
                for (int y = driver.clip[1]; y < driver.clip[3]; ++y)
                    for (int x = driver.clip[0]; x < driver.clip[2]; ++x) {
                        const int atX = x - by[0], atY = y - by[1];
                        const bool in = stands && atX >= lot[0] && atY >= lot[1] && atX < lot[2] && atY < lot[3];
                        store.frame[y * wide + x] = now * 100000000 + view * 4000000 + in * kChanged + (atX & 511) * 512 + (atY & 511);
                    }
            };
            const auto picture = [&] {
                restored = store.restoreLog.size();
                const int before = terrainDraws;
                frame(false);
                drawn = terrainDraws - before;
                const std::array<int, 2> by = moved();
                movedX = by[0], movedY = by[1];
                return store.frame;
            };
            std::vector<int> old;
            std::vector<std::string> calls;   // what moves is in these
            const auto still = [&](int count) {
                for (int i = 0; i < count; ++i) CHECK(picture() == old && driver.frame == calls && !render->ShowsCityView() && render->ViewWaits(false));
            };
            const auto ask = [&](int zoomTo, int turnTo) {
                render->AskView({zoomTo, turnTo});
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            };
            const auto begin = [&](int zoomTo, int turnTo) {   // the step's picture waits for one more of the old view
                old = picture();
                cSC43DRender::partsFromMs = 0.0;
                ask(zoomTo, turnTo);
                CHECK(!takes() && picture() == old);
                calls = driver.frame;
                CHECK(takes());
                const int grounds = host.groundBuilds;
                const bool far = zoomTo <= 1;
                still(1);
                CHECK(host.groundBuilds == grounds + !far);   // what lies on the ground: by the second picture of a far view alone, else by every one
                still(2);
                CHECK(drawn == 1 && host.groundBuilds == grounds + (far ? 1 : 3));
                const double most = std::exchange(cSC43DRender::sweepBusyMs, -1.0);   // a picture that is long already: only a far view waits
                still(1);
                CHECK(drawn == !far);
                cSC43DRender::sweepBusyMs = most;
            };
            const auto builds = [&](bool there) {   // or bulldozes it
                cSC43DRender::partsFromMs = std::numeric_limits<double>::infinity();   // (a small place)
                step([&] { stands = there; render->RedrawPlace(house); publish(); });
                CHECK(takes());
            };
            const auto whole = [&](float scroll = 0.0f) {   // the pictures until the new one, which is as one drawn at once
                int count = 1;
                for (; picture() == old && count < 100; ++count) {
                    CHECK(!render->ShowsCityView());
                    if (scroll > 0.0f) render->ScrollView(2.0f, scroll);
                }
                const std::vector<int> inParts = store.frame;
                const int grounds = host.groundBuilds;
                CHECK(!render->ShowsCityView());   // this picture is not on the screen yet
                CHECK(count < 100 && std::ranges::any_of(inParts, [&](int p) { return p / kChanged % 4 == 1; }) == stands);
                CHECK(picture() == inParts && drawn == 0 && render->ShowsCityView() && !render->ViewWaits(false));
                CHECK(host.groundBuilds == grounds + 1);   // without a step
                const double fromMs = std::exchange(cSC43DRender::partsFromMs, std::numeric_limits<double>::infinity());
                CHECK(render->RedrawSwept() && picture() == inParts && drawn == 1);
                cSC43DRender::partsFromMs = fromMs;
                return count;
            };
            platform::ToolEvents& events = platform::ToolEventQueue();
            const auto click = [&] {   // in the middle of the house
                return events.Push({.kind = platform::ToolEventKind::DownL, .x = (lot[0] + lot[2]) / 2 + movedX, .y = (lot[1] + lot[3]) / 2 + movedY}, [&] { return render->ShowsCityView(); });
            };
            int clicks = 0;
            const auto hand = [&] {
                step([&] {
                    events.Drain([&](const platform::ToolEvent& e) {
                        ++clicks;
                        const int seen = store.frame[e.y * wide + e.x];
                        CHECK(seen / 4000000 % 25 == viewOf(*control) && (seen / kChanged % 4 == 1) == stands);   // the city has what the picture shows there
                    });
                    publish();
                });
                CHECK(takes());
            };
            ask(1, 0);
            CHECK(takes());
            picture();
            step(redraws);
            CHECK(takes());
            picture();
            begin(2, 0);
            const int grounds = host.groundBuilds;
            still(17);
            CHECK(host.groundBuilds == grounds + 17);
            builds(false);   // its part has been drawn
            still(1);
            CHECK(drawn == 2 && !click());
            for (const float way : {0.0f, 1.5f, 3.0f, 4.5f}) {
                const int wasX = movedX, wasY = movedY;
                render->ScrollView(way, 0.2f);
                still(1);
                CHECK(movedX != wasX || movedY != wasY);
            }
            CHECK(!click() && whole() > 3 && click());
            hand();
            CHECK(clicks == 1);
            // a second zoom and turn in the middle begins again, from the same old picture; it is built anew where nothing is drawn yet, and scrolled
            begin(0, 0);
            cSC43DRender::partsFromMs = 0.0;
            ask(1, 1);
            CHECK(takes());
            still(4);
            builds(true);
            still(1);
            CHECK(drawn == 1);   // with its part
            render->ScrollView(2.0f, 0.3f);
            still(14);
            CHECK(whole() > 3 && click());
            hand();
            CHECK(clicks == 2);
            // a scroll that goes on in every picture does not hold the new view up; the second store is there, and nothing is copied into it first
            const int makes = store.makes, atX = movedX, atY = movedY;
            begin(2, 0);
            const int count = whole(0.05f);
            CHECK(count > 15 && count < 40 && std::abs(movedX - atX) + std::abs(movedY - atY) > count && store.makes == makes);
            // a new light in the middle comes after it, in parts of its own
            begin(1, 1);
            const int was = store.frame[0] / 100000000, next = (scenes + 1) % 16;
            step([&] { ++scenes; render->RedrawForLight(); publish(); });
            CHECK(takes());
            std::vector<int> inOld = old;
            for (int i = 0; i < 60 && inOld == old; ++i) inOld = picture();
            CHECK(inOld != old && inOld[0] / 100000000 == was);
            for (int i = 0; i < 60 && picture() == inOld; ++i) {}
            inOld = store.frame;
            CHECK(inOld[0] / 100000000 == next && render->RedrawSwept() && picture() == inOld);
            // Places that take long, and all of the same view: they come together, and clicks need not wait.
            for (const bool all : {false, true}) {
                old = picture();
                cSC43DRender::partsFromMs = 0.0;
                step([&] { stands = !stands; all ? render->ForceFullRedraw() : render->RedrawPlace({{1500.0f, 0.0f, 1500.0f}, {2600.0f, 60.0f, 2600.0f}}); publish(); });
                CHECK(takes() && picture() == old && drawn == 1 && render->ShowsCityView());
                if (!all) {   // while another view is asked for they stand still; it is given up, and they go on
                    render->AskView({2, 1});
                    CHECK(picture() == old && drawn == 0);
                    render->AskView({1, 1});
                    step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                    CHECK(takes() && picture() == old && drawn == 1);
                }
                int count = 1;
                while (picture() == old && count < 100) ++count;
                const std::vector<int> inParts = store.frame;
                CHECK(count > 5 && count < 100 && render->RedrawSwept() && picture() == inParts && inParts != old);
            }
            // The main thread takes the city by a name (a save, a data view), or the store is another one (the window's size): at once, as ever.
            for (const bool size : {false, true}) {
                begin(size ? 1 : 2, 0);
                CHECK(render->DrawsInParts());
                if (size) city([&] { CHECK(render->CreateBackingStore()); }), store.width = 640, store.seconds = false;
                restored = store.restoreLog.size();
                frame(true);
                const std::vector<int> atOnce = store.frame;
                CHECK(atOnce != old && render->ShowsCityView() && picture() == atOnce && drawn == 0 && !render->RedrawSwept());
                city([&] { render->ForceFullRedraw(); });   // the script's word redrawcheck: all of it, in one picture
                store.frame.assign(wide * high, 0);
                store.stored = store.frame;
                frame(true);
                CHECK(store.frame == atOnce && !render->DrawsInParts());
            }
            // without room for a second store (Vulkan and Metal have none), and a view that costs little: with the step's first picture, as ever
            const double room = std::exchange(cSC43DRender::sweepRoomMs, 0.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            old = picture();
            CHECK(!store.seconds);
            store.room = false;
            const int asked = store.makes;
            ask(2, 0);
            CHECK(takes() && picture() != old && drawn == 1);
            step([&] { render->RedrawPlace({{1500.0f, 0.0f, 1500.0f}, {2600.0f, 60.0f, 2600.0f}}); publish(); });
            CHECK(takes() && picture() == store.stored && drawn == 1 && store.makes == asked);   // it is not even tried
            cSC43DRender::sweepRoomMs = room;
            old = store.frame;
            store.room = true;
            cSC43DRender::partsFromMs = std::numeric_limits<double>::infinity();
            ask(1, 0);
            CHECK(takes() && picture() != old && drawn == 1);
            // The two farthest zooms: a finished picture of one is kept when it is left. (Until here there was no room for any: then all is as above.)
            cSC43DRender::partsFromMs = 0.0;
            store.most = store.kSeconds;
            const double farLate = std::exchange(cSC43DRender::farLateMs, 1.0e9);   // however slow this is
            const auto answer = [&] {
                step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
                while (!takes()) picture();
                const int fars = store.fars, grounds = host.groundBuilds;
                picture();
                if (store.fars == fars) return;
                picture();
                CHECK(driver.frame.empty() && host.groundBuilds == grounds + 1);   // the kept picture alone until what lies on the ground is built
                picture();
            };
            const auto go = [&](int zoomTo, int turnTo) {   // and wait until it is there
                picture();
                render->AskView({zoomTo, turnTo});
                answer();
                for (int i = 0; i < 200 && !render->ShowsCityView(); ++i) picture();
                const int grounds = host.groundBuilds;
                CHECK(render->ShowsCityView() && picture() == store.stored && host.groundBuilds == grounds + 1);
                return store.frame;
            };
            const auto back = [&](int zoomTo, int turnTo) {   // asked for, and one picture before any step: whether that is a kept one
                const int fars = store.fars;
                render->AskView({zoomTo, turnTo});
                picture();
                const bool shown = store.fars > fars;   // else the city has what the old picture shows, until the step's take
                CHECK(render->ShowsCityView() != shown && render->ViewWaits(false) && (render->ViewPlace().second == ~0u) == shown);
                return shown;
            };
            const auto corner = [&] {   // the house's
                std::array<int, 2> at{wide, high};
                for (int i = 0; i < wide * high; ++i)
                    if (store.frame[i] / kChanged % 4 == 1) at = {std::min(at[0], i % wide), std::min(at[1], i / wide)};
                return at;
            };
            const cS3DVector3 target = control->ViewTarget();
            enum { kBulldozed, kBuilt, kScrolled, kFarAway, kDataView, kNight };
            for (const int away : {kBulldozed, kBuilt, kScrolled, kFarAway, kDataView, kNight}) {
                const std::vector<int> far = go(0, 0);
                go(2, 0);
                if (away == kScrolled || away == kFarAway) away == kScrolled ? render->ScrollView(1.0f, 12.0f) : render->ScrollView(4.14f, 27.0f);
                const int light = scenes;
                step([&] {
                    render->TakeCameraMail();
                    if (away == kBuilt || away == kBulldozed) stands = away == kBuilt, render->RedrawPlace(house);
                    if (away == kDataView) render->ForceFullRedraw();
                    if (away == kNight) scenes = 1, render->RedrawForLight();
                    publish();
                });
                CHECK(takes());
                for (int i = 0; i < 80; ++i) picture();   // the near view has it
                old = store.frame;
                const bool fits = away <= kScrolled;
                CHECK(back(0, 0) == fits && driver.frame.empty() == fits);   // nothing moves in it yet
                CHECK(store.frame == (fits ? far : old) || away == kScrolled);
                answer();
                CHECK(!click() && !driver.frame.empty());
                old = store.frame;
                calls = driver.frame;
                const std::array<int, 2> stood = corner();
                still(2);
                CHECK(whole() > 3 && click());
                if (fits) CHECK(driver.frame.size() > calls.size() && std::equal(calls.rbegin(), calls.rend(), driver.frame.rbegin()));   // the same moved over it
                if (away == kScrolled) CHECK(stood == corner() && (store.farAt[0] != 0 || store.farAt[1] != 0));
                hand();
                picture();
                if (away != kNight) continue;
                step([&] { scenes = light; render->RedrawForLight(); publish(); });
                CHECK(takes());
                for (int i = 0; i < 80; ++i) picture();
            }
            // The view itself waits for its models, but not for ever; then it is drawn once. And it ends: what is left at the limit goes in large parts.
            const double latePicture = std::exchange(cSC43DRender::farLatePictureMs, 1.0e9);
            enum { kModelsCome, kLimit, kLimitAmid };
            for (const int how : {kModelsCome, kLimit, kLimitAmid}) {
                go(2, 0);
                step([&] { stands = !stands; render->RedrawPlace(house); publish(); });
                CHECK(takes());
                host.modelsIn = how == kLimitAmid;
                CHECK(back(0, 0));
                answer();
                old = store.frame;
                for (int i = 0; i < 5; ++i) CHECK(picture() == old && drawn == (how == kLimitAmid));
                cSC43DRender::farLateMs = how == kModelsCome ? 1.0e9 : 0.0;
                host.modelsIn = how != kLimit;
                step(publish);
                CHECK(takes());
                const int count = whole();
                CHECK(how == kModelsCome ? count > 3 : count == 1);
                host.modelsIn = true, cSC43DRender::farLateMs = 1.0e9;
            }
            cSC43DRender::farLatePictureMs = latePicture;
            // One that is on the screen goes when it no longer fits, before the step's picture or behind it: as if there had been none.
            for (const bool answered : {false, true})
                for (const int change : {kDataView, kNight, kFarAway}) {
                    if (change == kFarAway && !answered) continue;   // (the near view would not reach there)
                    go(0, 0);
                    const std::vector<int> near = go(2, 0);
                    const int light = scenes;
                    CHECK(back(0, 0));
                    if (answered) answer();
                    CHECK(store.frame != near);
                    if (change == kFarAway) {
                        render->ScrollView(1.0f, 27.0f);
                    } else {
                        step([&] {
                            if (change == kDataView) render->ForceFullRedraw();
                            else scenes = 1, render->RedrawForLight();
                            publish();
                        });
                        CHECK(takes());
                    }
                    const int fars = store.fars;
                    picture();
                    CHECK(store.fars == fars && render->ShowsCityView() != answered && (!answered || store.frame == near));
                    if (!answered) answer();
                    int count = 0;
                    while ((picture(), !render->ShowsCityView() || drawn > 0) && count < 200) ++count;   // what changed amid the parts comes after them
                    const std::vector<int> inParts = store.frame;
                    cSC43DRender::partsFromMs = std::numeric_limits<double>::infinity();
                    CHECK(count > 3 && count < 200 && store.fars == fars && render->RedrawSwept() && picture() == inParts && drawn == 1);
                    cSC43DRender::partsFromMs = 0.0;
                    if (change != kNight) continue;
                    step([&] { scenes = light; render->RedrawForLight(); publish(); });
                    CHECK(takes());
                    for (int i = 0; i < 80; ++i) picture();
                }
            go(2, 0);   // the same without room for the old picture: all of the view at once
            store.most = 0;
            CHECK(back(0, 0));
            answer();
            step([&] { render->ForceFullRedraw(); publish(); });
            CHECK(takes() && picture() == store.stored && drawn == 1 && picture() == store.stored && drawn == 0 && render->ShowsCityView());
            store.most = store.kSeconds;
            // Another view is asked for behind one, a kept one and a new one, and then the first again.
            go(1, 0), go(2, 0);
            CHECK(back(0, 0));
            answer();
            const std::vector<int> first = store.frame;
            CHECK(back(1, 0) && store.frame != first && back(0, 0) && store.frame == first);
            CHECK(back(0, 1) && store.frame == first);   // (it stays)
            old = first;
            answer();
            calls = driver.frame;
            still(3);
            CHECK(whole() > 3);
            // Five were left: the one that was left first is gone.
            for (const int turn : {0, 1, 2, 3}) go(0, turn);
            go(1, 0), go(2, 0);
            CHECK(std::ranges::count(store.has, true) == store.kSeconds && !back(0, 0));
            go(0, 0), go(2, 0);
            CHECK(!back(0, 1) && back(0, 2) && back(0, 3) && back(1, 0) && back(0, 0));
            go(2, 0);
            city([&] { CHECK(render->CreateBackingStore()); }), store.width = 640;   // the window's size
            CHECK(std::ranges::count(store.has.begin() + 1, store.has.end(), true) == 0);
            store.seconds = false;
            frame(true);
            CHECK(!back(0, 0));
            render->LookFreely(target);
            go(1, 0);
            cSC43DRender::farLateMs = farLate;
            cSC43DRender::partsFromMs = std::numeric_limits<double>::infinity();
            store.most = 1;
            driver.pixels = nullptr;
            paint = nullptr;
            store.frame.clear();
            store.width = widthBefore;
            host.settings.dirtyMaxAge = age;
            cSC43DRender::sweepBusyMs = busy, cSC43DRender::sweepLateMs = late, cSC43DRender::sweepSoonMs = soon, cSC43DRender::sweepPictureMs = most, cSC43DRender::sweepFromMs = from;
        }
        // the simulation thread asks for one itself (a key that came with the tools' events)
        step([&] {
            CHECK(render->AsksFreely());
            render->AskView({3, 1});
            CHECK(render->AskedView().zoom == 3 && render->AskedView().rotation == 1);
            render->TakeViewMail();
            publish();
        });
        CHECK(takes() && render->GetCameraControl()->Zoom() == 3 && !frame(false).empty() && render->PictureKept());
        // the simulation zooms by itself
        step([&] { control->SetZoom(1.0f); publish(); });
        CHECK(takes() && render->GetCameraControl()->Zoom() == 1 && !frame(false).empty() && render->PictureKept());
        {   // the tools' clicks while a zoom is on its way: one queued before it is picked with the view it was made on, which the city keeps
            // until then; one made on the old picture after the city has the new view is not sent
            platform::ToolEvents& events = platform::ToolEventQueue();
            const auto click = [&] {
                return events.Push({.kind = platform::ToolEventKind::DownL, .x = 100, .y = 100}, [&] { return render->ShowsCityView(); });
            };
            std::vector<std::pair<float, float>> picked;   // the ground under each click that the tools get
            const auto hand = [&] {
                step([&] {
                    events.Drain([&](const platform::ToolEvent& e) {
                        float point[3] = {static_cast<float>(e.x), static_cast<float>(e.y), 0.0f};
                        render->GetViewUtilities()->UnProjectPointFromViewportCoordinatesToWorldCoordinates(point);
                        picked.emplace_back(point[0], point[2]);
                    });
                });
            };
            CHECK(click());
            hand();
            const sc4::CameraZoomRotation was = render->AskedView();
            CHECK(click());
            render->AskView({3, was.rotation});
            step([&] { render->TakeViewMail(); });
            CHECK(control->GetVirtualZoom() == was.zoom && render->ShowsCityView());   // the click waits: not yet
            hand();
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(control->GetVirtualZoom() == 3 && !render->ShowsCityView() && !click() && events.Empty());
            CHECK(takes() && !frame(false).empty() && render->ShowsCityView() && click());
            hand();
            CHECK(picked.size() == 3 && picked[1] == picked[0] && picked[2] != picked[0]);
            // a press and its drag and release behind the zoom's key are held (native::InputQueue) until the new view is shown: they have its ground
            native::InputQueue<platform::ToolEvent> line;
            const auto pump = [&] {
                line.Release([&](const auto& held) { return held.event.kind != platform::ToolEventKind::DownL || !render->ViewWaits(false); },
                             [&](auto& held) { CHECK(events.Push(held.event, [&] { return render->ShowsCityView(); })); });
                return line.Empty();
            };
            render->AskView({was.zoom, was.rotation});
            using enum platform::ToolEventKind;
            for (const auto kind : {DownL, Move, UpL}) line.Hold({.kind = kind, .x = 100, .y = 100, .mods = kind == UpL ? 0u : 0x10u}, {});
            CHECK(!pump());   // asked for
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(!render->ShowsCityView() && !pump() && events.Empty());   // the city's, and not shown
            CHECK(takes() && !frame(false).empty() && pump());
            hand();
            CHECK(picked.size() == 6 && picked[3] == picked[0] && picked[4] == picked[0] && picked[5] == picked[0]);
            render->AskView({3, was.rotation});   // back, for what follows
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(takes() && !frame(false).empty());
        }
        // a picture with the city comes between the city's zoom and the step's picture of it: it has the new view
        render->AskView({2, 1});
        step([&] { render->TakeViewMail(); });
        int heading = -1;   // the compass's, told of it here too
        host.viewChanged = [&] { heading = render->GetCameraControl()->Rotation(); };
        const std::vector<std::string> turned = frame(true);
        host.viewChanged = nullptr;
        CHECK(heading == 1);
        CHECK(render->GetCameraControl()->Zoom() == 2 && frame(false) == turned && render->PictureKept());
        step(publish);
        CHECK(takes() && frame(false) == turned);
        {   // Nothing kept will do any longer, and no picture was drawn with the city: the next step makes a whole one of the view as it is, and until
            // then the old one is drawn, or none, and what is on the screen stays (AsksWhole). Never the city (frame).
            const auto whole = [&](const std::function<void()>& lose, bool shown) {
                const std::vector<std::string> old = frame(false);
                lose();
                for (int i = 0; i < 2; ++i) CHECK(frame(false) == (shown ? old : std::vector<std::string>()) && !render->PictureKept() && render->AsksWhole() == !shown);
                CHECK(platform::Pictures().taken != platform::PictureCounts::kNone);   // the textures of the one that comes stay
                step([&] { render->TakeViewMail(); publish(); });
                CHECK(takes());
                const int drawn = terrainDraws;
                const std::vector<std::string> now = frame(false);
                CHECK(terrainDraws > drawn);
                step([&] { const std::uint32_t view = render->ViewPlace().second; render->TakeViewMail(); CHECK(render->ViewPlace().second == view); });   // once: also a step that comes at once
                CHECK(frame(false) == now && render->PictureKept() && render->ScrollsFreely() && !render->ViewWaits(false));
                city([&] { render->ForceFullRedraw(); });
                CHECK(frame(true) == now);   // as one with the city shows it
                return now;
            };
            const auto uses = [&](bool stored) {   // the graphics options' message, which comes to the renderer without the city
                host.settings.maxZoomAll = stored ? 3 : 0;
                cRZMessage2Standard changed;
                changed.SetType(0xc9f775bb);
                render->DoMessage(&changed);
            };
            CHECK(whole([&] { uses(!withStore); }, true) == turned);
            CHECK(whole([&] { uses(withStore); }, true) == turned);
            CHECK(whole([] { cSC43DRender::CreateBackingStore(); }, false) == turned);
            if (withStore) {   // no room for the new store after a change of the anti-aliasing: every picture draws all of the view, until there is one
                const auto antiAliases = [&](bool room) {   // the driver makes the store anew only where it has one
                    store.none = !room;
                    if (store.exists) store.Destroy(), store.Create(640, 480);
                    store.width = 0;
                    const int calls = driver.resetViewportCalls;
                    const bool missing = !store.exists;
                    render->StoreIsNew();
                    CHECK((driver.resetViewportCalls > calls) == missing);   // it is made for all of the screen
                };
                driver.viewport[2] = 640, driver.viewport[3] = 480;
                CHECK(whole([&] { antiAliases(false); }, false) == turned && !render->GetBackingStoreEnabled());
                const int drawn = terrainDraws;
                CHECK(frame(false) == turned && frame(false) == turned && terrainDraws == drawn + 2);
                uses(true);   // a zoom asks for the store again
                CHECK(!render->GetBackingStoreEnabled() && frame(false) == turned && !render->SaveBackingStore());
                CHECK(whole([&] { antiAliases(true); }, false) == turned && render->GetBackingStoreEnabled() && store.width == 640 && store.height == 480);
            }
            uses(!withStore);   // the switch goes back between the answer's coming and its picture: that is asked for as well
            CHECK(frame(false) == turned);
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(takes());
            uses(withStore);
            CHECK(whole([] {}, true) == turned);
            if (withStore) CHECK(whole([&] { uses(false); }, true) == turned);
            CHECK(whole([&] {   // no light for the kept picture, which has no store: not drawn, and not from the city either
                render->GetDrawContext()->SetSceneLight(nullptr);
                CHECK(render->PictureKept() && frame(false).empty());
                render->GetDrawContext()->SetSceneLight(&ground);
            }, false) == turned);
            if (withStore) CHECK(whole([&] { uses(true); }, true) == turned);
            const auto looks = [&](int zoom, int rotation) { return [&, zoom, rotation] { city([&] { control->SetZoomAndRotation(zoom, rotation); }); }; };
            CHECK(whole(looks(2, 0), true) != turned);   // a turn and a zoom by the main thread, inside a take
            const std::vector<std::string> far = whole(looks(1, 1), true);
            CHECK(whole(looks(2, 1), true) == turned && far != turned);
            CHECK(whole([&] {   // a save's region pictures
                cRZAutoRefCount<sc4::cSC4RenderProperties> properties(new sc4::cSC4RenderProperties);
                properties->SetBoolValue(28, true);
                city([&] {
                    region = true;
                    render->GetDrawContext()->SetRenderProperties(&*properties);
                    render->ForceFullRedraw();
                    render->Draw();
                    render->GetDrawContext()->SetRenderProperties(nullptr);
                    region = false;
                });
            }, false) == turned);
            CHECK(whole([&] {   // a picture with the city that found no whole copy of the terrain
                host.terrainReady = false;
                city([&] { render->AddDirtyRectangle(0, {100, 100, 140, 140}, &fixed, 0); });
                CHECK(frame(true) == turned);
                const auto& places = render->DirtyRectangles();   // none keeps a model of the city's: the drawing drops them without it
                CHECK(places.empty() != withStore && std::none_of(places.begin(), places.end(), [](const auto& place) { return place.model != nullptr; }));
                host.terrainReady = true;
            }, withStore) == turned);
            // The store goes while a step's picture for the old one waits: that one is left out.
            CHECK(frame(false) == turned);
            step(publish);
            CHECK(whole([&] { cSC43DRender::CreateBackingStore(); CHECK(!takes()); }, false) == turned);
            // The step's ground is not whole: it sends nothing, and the one after it, when the drawing has read on, all of it.
            looks(1, 1)();
            CHECK(frame(false) == turned);
            step([&] {
                for (const std::size_t bytes : {1u, 2u << 20}) ground.link.Remove(ground.link.Insert(new scene::LightResource, bytes));
                render->TakeViewMail();
                publish();
                CHECK(ground.link.Lost());
            });
            CHECK(!takes() && frame(false) == turned && !render->PictureKept());
            step([&] { render->TakeViewMail(); publish(); });
            CHECK(takes() && frame(false) == far && render->PictureKept());
            CHECK(whole(looks(2, 1), true) == turned);
            driver.parts = 0;
        }
        CHECK(render->Statics()->missing == 0 && render->Statics()->broken == 0);
        {   // a zoom with models still to load, the loader in pieces: the old picture until the whole new one, none in between, and it does arrive
            std::vector<FakeModel> built(4);
            for (int i = 0; i < 4; ++i) {
                built[i].id = 11 + i;
                built[i].properties = 2;
                built[i].SetLook(FakeModel::kCalls);
                put(built[i], 2036.0f + 8.0f * static_cast<float>(i));
            }
            const auto shows = [&](const std::vector<std::string>& picture) {   // how many of them it has
                return std::count_if(built.begin(), built.end(), [&](const FakeModel& m) {
                    const std::string texture = "texture " + std::to_string(10000 + m.id * 20) + " ";
                    return std::any_of(picture.begin(), picture.end(), [&](const std::string& call) { return call.starts_with(texture); });
                });
            };
            FakeLoaderHost loading;
            loading.load = [&](int i) { CHECK(render->InsertModel(&built[static_cast<std::size_t>(i)])); };
            sc4::SetModelBackgroundLoaderHost(&loading);
            auto* loader = new sc4::cSC4ModelBackgroundLoader();
            loader->AddRef();
            loader->Init(nullptr);
            // a step as the simulation thread's (app/NativeSimThread.cpp): the view, the model maker's load for it, a picture unless one is held
            const auto publishWhole = [&] { if (!loader->HoldsPicture()) publish(); };
            const auto zoomTo = [&](const sc4::CameraZoomRotation& view) {
                render->AskView(view);
                step([&] {
                    render->TakeViewMail();
                    loader->StartLoadingForZoomAndRotation(view.zoom, view.rotation, sc4::SC4RectT<int>{0, 0, 3, 0}, sc4::SC4Point<int>{0, 0});
                    CHECK(loader->PiecesWaiting() && loader->HoldsPicture());   // before its first call
                    publishWhole();
                });
            };
            const std::vector<std::string> old = frame(false);
            CHECK(shows(old) == 0);
            zoomTo({1, 1});
            int pieces = 0;
            for (; loader->HoldsPicture() && pieces < 20; ++pieces) {
                CHECK(!takes() && frame(false) == old);
                step([&] {
                    loader->ProcessBackgroundThreadToMainThreadCommunications();
                    publishWhole();
                });
            }
            CHECK(pieces == 4 && takes());
            const std::vector<std::string> whole = frame(false);
            CHECK(shows(whole) == 4 && whole != old && render->PictureKept());
            // a picture with the city meanwhile, of the new view, loads the rest first
            city([&] { for (FakeModel& m : built) CHECK(render->RemoveModel(&m)); });
            host.finishViews = [&] { if (loader->HoldsPicture()) loader->ProcessBackgroundThreadToMainThreadCommunications(); };
            zoomTo({2, 1});
            CHECK(loader->HoldsPicture());
            CHECK(shows(frame(true)) == 4 && !loader->HoldsPicture());
            // the view that is shown, as the maker loads it anew: a picture with the city leaves that to the steps; a dialog's has all of it at once
            step([&] {
                for (FakeModel& m : built) CHECK(render->RemoveModel(&m));
                loader->StartLoadingForZoomAndRotation(2, 1, sc4::SC4RectT<int>{0, 0, 3, 0}, sc4::SC4Point<int>{0, 0});
            });
            city([&] {
                render->TakeCityView();
                CHECK(loader->HoldsPicture());
                render->TakeCityView(true);
                CHECK(!loader->HoldsPicture());
                render->ForceFullRedraw();
            });
            CHECK(shows(frame(true)) == 4);
            host.finishViews = nullptr;
            step(publish);
            CHECK(takes() && shows(frame(false)) == 4);
            city([&] { for (FakeModel& m : built) CHECK(render->RemoveModel(&m)); });
            step(redraws);   // the original draws a changed place a few pictures later
            CHECK(takes() && shows(frame(false)) == 0);
            loader->Shutdown();
            loader->Release();
            sc4::SetModelBackgroundLoaderHost(nullptr);
        }
        {   // A zoom and a turn while no picture is kept and no step brings the static view (as after a save's region pictures) are asked for all the
            // same, by either thread and in their order; the picture that is due anyway shows them.
            city([&] { render->SetSceneLight(nullptr); });
            CHECK(!render->ScrollsFreely() && render->AsksFreely() && !render->PictureKept());
            render->AskView({4, 3});
            CHECK(render->AskedView().zoom == 4 && render->AskedView().rotation == 3 && render->ViewWaits(false));
            step([&] {
                render->TakeViewMail();
                CHECK(control->GetVirtualZoom() == 4 && control->Rotation() == 3 && render->StepContext() == nullptr);
                CHECK(render->AsksFreely());
                render->AskView({1, 3});   // a key's, that came with the tools' events
                CHECK(render->AskedView().zoom == 1);
                render->TakeViewMail();
                CHECK(control->GetVirtualZoom() == 1 && render->StepContext() == nullptr);
            });
            CHECK(render->AskedView().zoom == 1 && render->AskedView().rotation == 3);
            const std::vector<std::string> due = frame(true);
            CHECK(!render->ViewWaits(false) && render->GetCameraControl()->Zoom() == 1 && render->GetCameraControl()->Rotation() == 3);
            CHECK(frame(false) == due && render->PictureKept() && render->ScrollsFreely());
            step(publish);
            CHECK(takes() && frame(false) == due);
        }
        {   // The first picture of a view is sent with what it may look at of the static view; the rest follows in pieces, for the next one. Until
            // that is taken a view that goes further is shown where it was, and nothing is ever drawn as for the view before.
            cStaticScene& statics = *render->Statics();
            const unsigned stayed = statics.stayed;
            step([&] { CHECK(render->RemoveModel(&fixed)); publish(); });   // its calls are written down each time: then a packet has always something
            CHECK(takes());
            frame(false);
            ask({2, 0});
            const int maxZoom = std::exchange(host.settings.maxZoomBuildings, 5);   // the game's; with 3 they leave the static view at the nearest zooms
            const cS3DVector3 here = render->GetCameraControl()->ViewTarget(), there{here.x + (here.x > 2048.0f ? -1500.0f : 1500.0f), here.y, here.z};
            std::vector<FakeModel> models(28);   // 12 here, 12 there, one more for each, and two here that report each other
            const auto at = [&](std::size_t i, const cS3DVector3& middle) {
                FakeModel& m = models[i];
                m.id = 100 + static_cast<int>(i);
                m.properties = 2;
                m.SetLook(FakeModel::kKept);
                m.zoomed = true;
                const float x = middle.x + 3.0f * static_cast<float>(i % 12) - 18.0f;
                m.transform.translation[0] = x, m.transform.translation[1] = middle.y, m.transform.translation[2] = middle.z;
                m.worldBox.min[0] = x, m.worldBox.min[1] = middle.y, m.worldBox.min[2] = middle.z;
                m.worldBox.max[0] = x + 2.0f, m.worldBox.max[1] = middle.y + 2.0f, m.worldBox.max[2] = middle.z + 2.0f;
            };
            for (std::size_t i = 0; i < models.size(); ++i) at(i, i < 12 || i == 24 || i > 25 ? here : there);
            using Things = std::set<std::pair<int, int>>;   // a model and the zoom it is drawn for
            const auto things = [](const std::vector<std::string>& picture) {
                Things found;
                for (const std::string& call : picture)
                    if (const int texture = std::atoi(call.c_str() + 8); call.starts_with("texture ") && texture >= 1000000) found.insert({(texture % 1000000 - 30000) / 20, texture / 1000000 - 1});
                return found;
            };
            const auto all = [](int first, int last, int zoom) {
                Things wanted;
                for (int i = first; i < last; ++i) wanted.insert({100 + i, zoom});
                return wanted;
            };
            const auto draws = [&] { int sum = 0; for (const FakeModel& m : models) sum += m.draws; return sum; };
            const auto zoomTo = [&](int zoom) {   // sent, not taken: what is left then
                std::size_t left = 0;
                render->AskView({zoom, 0});
                step([&] {
                    render->TakeCameraMail();
                    render->TakeViewMail();
                    CHECK(!render->RestWaits());   // the last view's rest is over; what is left goes with this one's
                    publish();
                    CHECK(render->RestWaits());
                    left = statics.Rest();
                });
                return left;
            };
            const auto piece = [&](std::size_t most) { step([&] { render->SendRest(1e9, most); }); };
            const auto next = [&] { step([&] { render->TakeCameraMail(); publish(); CHECK(!render->RestWaits()); }); };
            const auto held = [&] { return !render->ShowsCityView() && render->ViewWaits(false); };
            step([&] { for (std::size_t i = 0; i < 24; ++i) CHECK(render->InsertModel(&models[i])); render->ForceFullRedraw(); publish(); });
            CHECK(takes() && things(frame(false)) == all(0, 12, 2) && draws() == 24);

            // what is near at once, the rest in pieces that are counted, each thing once
            const std::size_t left = zoomTo(4);
            CHECK(left >= 12 && draws() == 36 && takes());
            const std::vector<std::string> close = frame(false);
            CHECK(things(close) == all(0, 12, 4) && !held());
            piece(3);
            step([&] {
                CHECK(statics.Rest() == left - 3 && render->RestWaits());
                ++host.lighting->revision;   // another light, which is not sent yet: the pieces wait for the step that sends it
                CHECK(!render->RestWaits());
                --host.lighting->revision;
            });
            render->LookFreely(there);   // a jump: the picture stays, the view does not
            CHECK(!takes() && frame(false) == close && frame(false) == close && held() && render->GetCameraControl()->ViewTarget().x == there.x);
            step([&] {
                for (int pieces = 0; render->RestWaits() && pieces < 100; ++pieces) render->SendRest(1e9, 2);
            });
            CHECK(!takes() && frame(false) == close && held());   // sent, but no picture's yet
            CHECK(draws() == 48);
            next();   // nothing else has changed: the packet comes all the same
            CHECK(takes());
            const std::vector<std::string> distant = frame(false);
            CHECK(things(distant) == all(12, 24, 4) && !held() && draws() == 48);
            city([&] { render->ForceFullRedraw(); });
            const std::vector<std::string> whole = frame(true);   // the same as one that is sent whole (these come first)
            CHECK(whole.size() == distant.size() && std::equal(whole.begin(), whole.begin() + 12, distant.begin()) && draws() == 48);
            step(publish);
            CHECK(takes() && frame(false) == distant);

            step([&] {   // these two write their calls down each time, and would go on for ever
                for (const std::size_t i : {26u, 27u}) {
                    models[i].SetLook(FakeModel::kCalls);
                    models[i].drawn = [&, i] { render->SceneModelChanged(&models[53 - i]); };
                    CHECK(render->InsertModel(&models[i]));
                }
            });
            // a second zoom, and a scroll out of it, before the rest of the first one is sent; the step sends what is left. These come into the static view.
            host.settings.maxZoomBuildings = 3;
            zoomTo(3);
            CHECK(takes() && things(frame(false)) == all(12, 24, 3));
            piece(2);
            zoomTo(2);
            CHECK(takes());
            const std::vector<std::string> second = frame(false);
            CHECK(things(second) == all(12, 24, 2));
            render->LookFreely(here);
            CHECK(frame(false) == second && held());
            step([&] {
                int pieces = 0;
                for (; render->RestWaits() && pieces < 100; ++pieces) render->SendRest(1e9, 2);
                CHECK(pieces > 5 && pieces < 100);
                for (const std::size_t i : {26u, 27u}) CHECK(render->RemoveModel(&models[i]));
            });
            next();
            CHECK(takes() && things(frame(false)) == all(0, 12, 2) && !held());

            // one is taken out and another comes between two pieces, sent before or not, here and there
            host.settings.maxZoomBuildings = 5;
            const int last = models[13].draws;
            zoomTo(4);
            CHECK(takes() && things(frame(false)) == all(0, 12, 4));
            step([&] { while (render->RestWaits() && models[12].draws == last) render->SendRest(1e9, 1); });
            CHECK(models[12].draws == last + 1 && models[13].draws == last);
            step([&] {
                for (const std::size_t i : {0u, 12u, 13u}) CHECK(render->RemoveModel(&models[i]));
                for (const std::size_t i : {24u, 25u}) CHECK(render->InsertModel(&models[i]));
            });
            piece(~std::size_t{0});
            CHECK(models[13].draws == last);   // what is out is not drawn any more
            next();
            CHECK(takes());
            frame(false);
            Things wanted = all(1, 12, 4);
            wanted.insert({124, 4});
            city([&] { render->ForceFullRedraw(); });
            CHECK(things(frame(true)) == wanted);
            step(publish);
            CHECK(takes() && things(frame(false)) == wanted);
            render->LookFreely(there);
            wanted = all(14, 24, 4);
            wanted.insert({125, 4});
            CHECK(things(frame(false)) == wanted && !held());
            CHECK(statics.unsent == 0 && statics.missing == 0 && statics.stayed == stayed + 4);
            // A view scrolls too far for its first picture, which is left out, and more of the rest than may wait is sent behind it, before the
            // drawing comes for that picture or after: the next step makes one all the same.
            for (const bool after : {false, true}) {
                const int zoom = after ? 4 : 3;
                const unsigned deferred = statics.deferred;
                zoomTo(zoom);
                render->LookFreely(after ? there : here);
                if (after) CHECK(!takes());
                step([&] {
                    render->SendRest(1e9);
                    statics.drawing.link.Remove(statics.drawing.link.Insert(new scene::StaticRedraws, 9u << 20));   // a large city's
                });
                if (!after) CHECK(!takes());
                CHECK(!frame(false).empty() && held());
                int steps = 1;
                for (next(); !takes() && steps < 20; ++steps) next();
                CHECK(steps == 1 && statics.deferred == deferred && render->GetCameraControl()->Zoom() == zoom);
                wanted = after ? all(14, 24, zoom) : all(1, 12, zoom);
                wanted.insert({after ? 125 : 124, zoom});
                CHECK(things(frame(false)) == wanted && !held());
            }
            host.settings.maxZoomBuildings = maxZoom;
            city([&] {
                for (FakeModel& m : models)
                    if (m.customData) CHECK(render->RemoveModel(&m));
                CHECK(render->InsertModel(&fixed));
            });
            frame(true);
            step(publish);
            CHECK(takes() && !frame(false).empty());
        }
        // the city goes while one waits: nothing of it is drawn again, nor is a picture of it kept
        store.most = store.kSeconds;
        for (const int zoomTo : {1, 2}) {
            render->AskView({zoomTo, 0});
            step([&] { render->TakeCameraMail(); render->TakeViewMail(); publish(); });
            CHECK(takes() && !frame(false).empty());
        }
        CHECK(store.has[1] == withStore);
        step(publish);
        city([&] {
            cRZMessage2Standard shutdown;
            shutdown.SetType(0x26d31ec2);
            render->DoMessage(&shutdown);
            CHECK(!render->TakesStep() && movers.out == 0 && !render->PictureKept() && !store.has[1]);
        });
        store.most = 1;
        for (const bool made : {false, true}) {   // ... and so it does before the first picture after a load is made, or taken
            load();
            if (made) step(publish);
            city([&] {
                cRZMessage2Standard shutdown;
                shutdown.SetType(0x26d31ec2);
                render->DoMessage(&shutdown);
                CHECK(!render->AwaitsStep() && !render->TakesStep() && !render->StepContext() && movers.out == 0);
            });
        }
        { const platform::CityNamedScope named; platform::citylock::AcquireMain(platform::CityLockData()); }   // the renderers come and go with the city
    }
    sc4::SetCameraControlHost(hostBefore);
    CHECK(driver.parts == 0);
    for (FakeViewObject& object : flat) render->RemoveViewObject(&object);
    CHECK(render->Shutdown());
    CHECK(render->Release() == 0);
    cell->Release();
    control->Shutdown();
    control->Release();
    store.copied = nullptr;
    store.beside = nullptr;
    cSC43DRender::StaticSetGDriver(nullptr);   // it and the host end here
    SetRender3DHost(nullptr);
    sc4::SetCellTextureModelHost(nullptr);
    FreeGround(ground);
    return pictures;
}
}  // namespace

// The driver's color-buffer extension: records the rect and answers a new w x h buffer.
struct FakeColorBuffer final : IWinAnimationColorBuffer {
    int x = -1, y = -1, w = -1, h = -1, calls = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    cIGZBuffer* CopyColorBuffer(int px, int py, int pw, int ph, cIGZBuffer* destination) override {
        x = px; y = py; w = pw; h = ph; ++calls;
        if (destination) return destination;
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        buffer->Init(pw, ph, cGZBufferColorType{kBufferColorARGB8888, 32});
        return buffer;
    }
};

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // the waits are counted (the stall tests)
    const double aheadMs = std::exchange(cSC43DRender::zoomAheadMs, 1.0e9);   // however long a test takes to its step
    CHECK(aheadMs == 150.0 && std::exchange(cSC43DRender::zoomAheadCostMs, 1.0e9) == 50.0);   // nor how long its pictures take
    CHECK(std::exchange(cSC43DRender::partsFromMs, std::numeric_limits<double>::infinity()) == 50.0 && std::exchange(cSC43DRender::partsPictureMs, 0.0) == 20.0);   // only where a test asks for parts: one a picture
    // ---- construction defaults -----------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        CHECK(!render->IsInitialized());
        CHECK(render->GetViewUtilities() != nullptr);
        CHECK(render->GetDrawContext() != nullptr);
        CHECK(render->GetCamera() == nullptr);
        CHECK(render->GetCameraControl() == nullptr);
        CHECK(render->GetLightingManager() == nullptr);
        CHECK(render->GetProjectionMatrixEntries() == nullptr);   // quirk: the binary returns 0
        CHECK(render->GetViewMatrixEntries() == nullptr);
        CHECK(render->GetGZCLSID() == 0xe9c622d8);
        CHECK(render->MapScaleFactor() == 1);
        CHECK(render->GetViewFogEnabled() == false);
        CHECK(render->GetLightingEnabled() == true);
        CHECK(render->CameraView() == 0);
        CHECK(render->GetViewUtilities()->CitySizeX() == 0.0f);   // Init has not run yet
        CHECK(render->Shutdown());                                // no-op before Init
        CHECK(render->Release() == 0);
    }

    // ---- reference counting / QueryInterface ---------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        CHECK(render->Release() == 0);   // count 0 -> Shutdown + delete this
        auto* object = new cSC43DRender();
        object->AddRef();   // 1
        CHECK(object->AddRef() == 2);
        void* primary = nullptr;
        CHECK(object->QueryInterface(1, &primary) && primary == static_cast<cISC43DRender*>(object));   // 2 -> 3
        CHECK(object->Release() == 2);                                     // back to 2
        void* target = nullptr;
        CHECK(object->QueryInterface(0x452294aa, &target) && target != nullptr);
        CHECK(object->Release() == 2);
        CHECK(object->QueryInterface(0x681bd529, &primary));
        CHECK(object->Release() == 2);
        void* serializable = nullptr;
        CHECK(object->QueryInterface(0xe4fda3d4, &serializable) && serializable != nullptr);
        CHECK(object->Release() == 2);
        void* untouched = reinterpret_cast<void*>(0x1234);
        CHECK(!object->QueryInterface(0xdeadbeef, &untouched));
        CHECK(untouched == reinterpret_cast<void*>(0x1234));
        CHECK(object->Release() == 1);
        // The last Release shuts the object down and frees it.
        CHECK(object->Release() == 0);
    }

    FakeStore store;
    sc4test::FakeGDriver driver;
    driver.viewport[0] = 0;
    driver.viewport[1] = 0;
    driver.viewport[2] = 640;
    driver.viewport[3] = 480;
    driver.store = &store;

    // ---- statics -------------------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        CHECK(!cSC43DRender::StaticInitialized());
        CHECK(cSC43DRender::StaticInit(nullptr));
        CHECK(cSC43DRender::StaticInitialized());
        CHECK(host.shutdownRegistrations == 1);
        CHECK(host.shutdownHook != nullptr);
        CHECK(host.shutdownHook(nullptr) == true);
        CHECK(!cSC43DRender::StaticInitialized());
        // A second shutdown is a no-op.
        CHECK(host.shutdownHook(nullptr) == true);

        cSC43DRender::StaticSetGDriver(&driver);
        CHECK(cSC43DRender::Driver() == &driver);
        CHECK(driver.addRefs == 1);
        CHECK(cSC43DRender::BackingStoreService() == &store);
        CHECK(store.creates == 1 && store.exists);
        CHECK(store.width == 640 && store.height == 480);
        // Setting the same driver changes nothing.
        cSC43DRender::StaticSetGDriver(&driver);
        CHECK(driver.addRefs == 1);
        // A different (null) driver releases the old one and destroys the store.
        cSC43DRender::StaticSetGDriver(nullptr);
        CHECK(cSC43DRender::Driver() == nullptr);
        CHECK(driver.releases == 1);
        CHECK(store.destroys == 1 && !store.exists);
        CHECK(!cSC43DRender::HasBackingStore());
        // Restore for the following blocks.
        cSC43DRender::StaticSetGDriver(&driver);
        CHECK(cSC43DRender::BackingStoreService() == &store);
    }

    // ---- Init / Shutdown -----------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        AddColour(host.properties, 0xea639fb1, 0.1f, 0.2f, 0.3f, 0.4f);
        AddColour(host.properties, 0xea639fb5, 1.0f, 0.0f, 0.0f, 1.0f);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(800, 600);
        CHECK(render->Init());
        CHECK(render->IsInitialized());
        CHECK(render->GetCamera() == nullptr);          // +0xd8 comes from SetCamera, not Init
        CHECK(render->GetLightingManager() == host.lighting);
        CHECK(host.lighting != nullptr);
        CHECK(host.lightingCreated == 1);
        CHECK(render->GetDrawContext()->IsInitialized());
        CHECK(render->GetDrawContext()->Driver() == &driver);
        CHECK(render->GetViewUtilities()->CitySizeX() == 4096.0f);
        CHECK(render->GetViewUtilities()->CitySizeZ() == 4096.0f);
        CHECK(render->PartialWritesAllowed());
        // The 11 highlight colours: only the two supplied ones differ from the defaults.
        const auto& colours = render->GetDrawContext()->HighlightColors();
        CHECK(colours.size() == 11);
        CHECK(colours[0].x == 0.1f && colours[0].y == 0.2f && colours[0].z == 0.3f && colours[0].w == 0.4f);
        CHECK(colours[4].x == 1.0f && colours[4].y == 0.0f);
        CHECK(colours[1].x == 0.0f && colours[1].y == 1.0f);   // untouched default
        // Init is idempotent: a second call creates nothing and keeps the lighting manager.
        const int created = host.lightingCreated;
        CHECK(render->Init());
        CHECK(render->GetLightingManager() == host.lighting);
        CHECK(host.lightingCreated == created);
        // Shutdown releases the owned subsystems and drops the camera.
        CHECK(render->Shutdown());
        CHECK(!render->IsInitialized());
        CHECK(render->GetCamera() == nullptr);
        CHECK(render->GetLightingManager() == nullptr);
        CHECK(render->Release() == 0);
    }

    // ---- viewport / clip rect ------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(800, 600);
        CHECK(render->Init());
        std::uint32_t width = 0, height = 0;
        render->GetViewportSize(width, height);
        CHECK(width == 800 && height == 600);

        cRZRect rect{10, 20, 210, 140};
        render->SetClipRect(rect);
        // SetViewport(x, viewportHeight - bottom, right - left, bottom - top)
        CHECK(driver.setViewportCalls == 1);
        CHECK(driver.setViewport[0] == 10);
        CHECK(driver.setViewport[1] == 460);
        CHECK(driver.setViewport[2] == 200);
        CHECK(driver.setViewport[3] == 120);
        CHECK(render->CameraView() == 0);
        const int resets = driver.resetViewportCalls;   // the store was made with one
        render->UnsetClipRect();
        CHECK(driver.resetViewportCalls == resets + 1);

        // The settings seam can disable clipping entirely.
        host.settings.clipSupported = false;
        render->SetClipRect(rect);
        CHECK(driver.setViewportCalls == 1);
        host.settings.clipSupported = true;
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- camera views --------------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        CHECK(render->GetCamera() == nullptr);
        render->Set3DCameraView();
        CHECK(render->CameraView() == 2);
        CHECK(render->GetDrawContext()->Camera() == nullptr);
        render->Set2DCameraView();
        CHECK(render->CameraView() == 1);
        CHECK(render->GetDrawContext()->Camera() != nullptr);   // the ortho camera +0x130
        render->SetUICameraView();
        CHECK(render->CameraView() == 3);
        CHECK(render->BorrowRenderSystem());
        CHECK(render->RenderSystemBorrowed());
        CHECK(render->ReturnRenderSystem());
        CHECK(!render->RenderSystemBorrowed());
        CHECK(render->CameraView() == 3);   // Returning restores the borrowed view
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- view-object lists ---------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        FakeViewObject* a = FakeViewObject::Make();
        FakeViewObject* b = FakeViewObject::Make();
        FakeViewObject* c = FakeViewObject::Make();
        CHECK(!render->AddViewObject(a, 1, 0));   // unknown list
        CHECK(render->AddViewObject(a, 3, 10));
        CHECK(render->AddViewObject(b, 3, 5));
        CHECK(render->AddViewObject(c, 5, 0));
        CHECK(render->FindViewObject(a));
        CHECK(render->FindViewObject(c));
        // The dynamic list is sorted ascending by priority: b (5) before a (10).
        const auto& dynamic = render->ViewObjects(0);
        CHECK(dynamic.size() == 2);
        CHECK(dynamic.front().object == b);
        CHECK(dynamic.back().object == a);
        CHECK(render->ViewObjects(1).size() == 1);
        CHECK(a->refs == 2 && b->refs == 2 && c->refs == 2);
        CHECK(render->RemoveViewObject(a));
        CHECK(!render->FindViewObject(a));
        CHECK(a->refs == 1);
        CHECK(!render->RemoveViewObject(a));
        CHECK(render->Shutdown());   // clears the remaining lists
        CHECK(b->refs == 1 && c->refs == 1);
        CHECK(gLiveViewObjects == 3);
        a->Release();
        b->Release();
        c->Release();
        CHECK(gLiveViewObjects == 0);
        delete a; delete b; delete c;   // Release only counts down
        CHECK(render->Release() == 0);
    }

    // ---- dirty rectangles / full-update invalidation -------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(400, 300);
        CHECK(render->Init());
        render->AddDirtyRectangle(0, cRZRect{10, 10, 60, 40}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        CHECK(render->DirtyRectangleAccumulatedArea() == 50 * 30);
        // Fully off-screen rectangles are dropped, partially visible ones are clipped.
        render->AddDirtyRectangle(0, cRZRect{500, 500, 600, 600}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        for (const cRZRect& off : {cRZRect{-50, 10, -5, 40}, cRZRect{-50, 10, 0, 40}, cRZRect{10, -50, 60, -5}, cRZRect{10, -50, 60, 0}})
            render->AddDirtyRectangle(0, off, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1 && render->DirtyRectangleAccumulatedArea() == 50 * 30);
        render->AddDirtyRectangle(0, cRZRect{-10, -10, 10, 10}, nullptr, -100);
        // The merge heuristic (0x100769cca) absorbs the clipped rectangle into the queued one instead of
        // appending a second item while the cost stays above -2501.
        CHECK(render->DirtyRectangleCount() == 1);
        CHECK(render->DirtyRectangles().front().rect.left == 0);
        CHECK(render->DirtyRectangles().front().rect.top == 0);
        CHECK(render->DirtyRectangles().front().rect.right == 60);
        CHECK(render->DirtyRectangles().front().rect.bottom == 40);
        // Queue order (0x100769eb5): new rectangles go to the back and the merge scan walks oldest first, so of two
        // equally cheap merges the older rectangle wins. a and b stay apart (cost -7200); c costs 0 against either.
        render->ClearDirtyRectangleQueue();
        render->AddDirtyRectangle(2, cRZRect{0, 60, 60, 120}, nullptr, 0);    // a
        render->AddDirtyRectangle(2, cRZRect{60, 0, 120, 60}, nullptr, 0);    // b
        render->AddDirtyRectangle(2, cRZRect{60, 60, 120, 120}, nullptr, 0);  // c: merges into a, the union requeued last
        CHECK(render->DirtyRectangleCount() == 2);
        CHECK(render->DirtyRectangles().front().rect.left == 60 && render->DirtyRectangles().front().rect.bottom == 60);
        CHECK(render->DirtyRectangles().back().rect.left == 0 && render->DirtyRectangles().back().rect.right == 120);
        // A lighting change forces a full update, which clears the queue.
        CHECK(render->SetLightingEnabled(false));
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(render->DirtyRectangleAccumulatedArea() == 0);
        CHECK(!render->GetLightingEnabled());
        // While a full update is pending, rectangle capture is suppressed (quirk of +0x165).
        render->AddDirtyRectangle(0, cRZRect{0, 0, 10, 10}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(render->SetViewFogEnabled(true));
        CHECK(render->GetViewFogEnabled());
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- dirty rectangles entirely off the left or top (0x100769c69, 0x100769c7a: right <= 0, bottom <= 0) ----
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(400, 300);
        CHECK(render->Init());
        render->AddDirtyRectangle(0, cRZRect{-50, 10, -20, 40}, nullptr, 0);   // right < 0
        render->AddDirtyRectangle(0, cRZRect{-50, 10, 0, 40}, nullptr, 0);     // right == 0
        render->AddDirtyRectangle(0, cRZRect{10, -50, 60, -20}, nullptr, 0);   // bottom < 0
        render->AddDirtyRectangle(0, cRZRect{10, -50, 60, 0}, nullptr, 0);     // bottom == 0
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(render->DirtyRectangleAccumulatedArea() == 0);
        // Straddling the left edge or the top edge is still queued and clipped to the viewport.
        render->AddDirtyRectangle(0, cRZRect{-20, 10, 30, 40}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        CHECK(render->DirtyRectangles().front().rect.left == 0 && render->DirtyRectangles().front().rect.right == 30);
        render->ClearDirtyRectangleQueue();
        render->AddDirtyRectangle(0, cRZRect{10, -20, 60, 30}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        CHECK(render->DirtyRectangles().front().rect.top == 0 && render->DirtyRectangles().front().rect.bottom == 30);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- screen shake (render3d.md 6.3 and 10) ------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        // S1: two shakes from the overload: handles 0 and 1
        CHECK(render->StartScreenShake(5.0f, 2.0f) == 0);
        CHECK(render->StartScreenShake(5.0f, 2.0f) == 1);
        CHECK(render->ShakeCount() == 2);
        // the overload's shakes have no fade-out: stopping one removes it at once; an unknown handle does nothing
        render->StopScreenShake(0);
        CHECK(render->ShakeCount() == 1);
        render->StopScreenShake(1234);
        CHECK(render->ShakeCount() == 1);
        render->StopScreenShake(1);
        CHECK(render->ShakeCount() == 0);
        float x = 5, y = 5;
        render->SetShakeOffsetsAt(1.0f);
        render->GetShakeOffsets(x, y);
        CHECK(x == 0.0f && y == 0.0f);

        // The sine pattern at a constant rate 16 for 1 s: phase 16, a quarter of the table (x = 63 * 0.25 = 15.75): y =
        // sin(15.75 * 2 pi / 64) * 10 = 9.997, x = 0. At zoom 5 the scale is 1 (y rounds to 10), at zoom 3 it is 0.6 (6).
        cSC4ShakeDescription sine;
        sine.duration = 10.0f;
        sine.fadeOut = 2.0f;
        sine.amplitudeCurve = {1.0f};
        sine.rateCurve = {16.0f};
        sine.aspect = 1.0f;
        sine.pattern = 1;
        const std::uint32_t handle = render->StartScreenShake(sine, nullptr);
        render->GetDrawContext()->SetZoomAndRotation(5, 0);
        render->SetShakeOffsetsAt(1.0f);
        render->GetShakeOffsets(x, y);
        CHECK(x == 0.0f && y == 10.0f);
        render->StopScreenShake(handle);   // a fade-out of 2: the shake now ends 2 s from now instead of 10
        CHECK(render->ShakeCount() == 1);
        render->SetShakeOffsetsAt(2.5f);   // older than its duration: removed, no offset
        CHECK(render->ShakeCount() == 0);
        render->GetShakeOffsets(x, y);
        CHECK(x == 0.0f && y == 0.0f);

        // S4 (zoom 3 scales by 0.6) and the aspect: x amplitude / k, y amplitude * k
        sine.aspect = 2.0f;
        sine.fadeOut = 0.0f;
        render->StartScreenShake(sine, nullptr);
        render->GetDrawContext()->SetZoomAndRotation(3, 0);
        render->SetShakeOffsetsAt(1.0f);
        render->GetShakeOffsets(x, y);
        CHECK(y == 12.0f);   // 9.997 * 2 * 0.6 = 11.996
        // S3: a positioned shake beyond R (640 x metres per pixel = 640) neither adds nor stays out of the list
        const cS3DVector2 far{1000.0f, 0.0f};
        sine.aspect = 1.0f;
        render->StartScreenShake(sine, &far);
        CHECK(render->ShakeCount() == 2);
        render->SetShakeOffsetsAt(1.0f);
        render->GetShakeOffsets(x, y);
        CHECK(y == 12.0f && render->ShakeCount() == 2);
        CHECK(render->Release() == 0);
    }

    // ---- backing-store flags -------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        CHECK(render->GetBackingStoreEnabled() == true);
        CHECK(render->HasBackingStore());
        render->SetBackingStoreEnabled(false);
        CHECK(!render->GetBackingStoreEnabled());
        render->SetBackingStoreEnabled(true);
        CHECK(render->GetBackingStoreEnabled());
        // The store went while there was no city: the next one's renderer takes the same driver, and makes it where there is room.
        store.none = true, store.Destroy();
        cSC43DRender::StaticSetGDriver(&driver);
        render->SetBackingStoreEnabled(true);
        CHECK(!render->GetBackingStoreEnabled());
        store.none = false;
        cSC43DRender::StaticSetGDriver(&driver);
        CHECK(render->GetBackingStoreEnabled() && store.exists);
        CHECK(render->Release() == 0);
    }

    // ---- background picture --------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        CHECK(render->GetBackgroundPicture(nullptr) == nullptr);
        CHECK(render->SetBackgroundPicture(0x1234, 64, 32, true));
        CHECK(render->BackgroundTexture() == 0x1234);
        CHECK(render->BackgroundTextureWidth() == 64);
        CHECK(render->BackgroundTextureHeight() == 32);
        CHECK(render->BackgroundPictureVisible());
        bool visible = false;
        CHECK(render->GetBackgroundPicture(&visible) == nullptr);
        CHECK(visible);
        render->EnableBackgroundPicture(false);
        CHECK(!render->BackgroundPictureEnabled());
        render->EnableTransparentBackground(true);
        CHECK(render->TransparentBackground());
        render->SetViewportClearColor(nullptr);   // null is ignored
        CHECK(!render->ViewportClearColorValid());
        const float clear[4] = {0.1f, 0.2f, 0.3f, 0.4f};
        render->SetViewportClearColor(clear);
        CHECK(render->ViewportClearColor()[0] == 0.1f && render->ViewportClearColor()[3] == 0.4f);
        CHECK(!render->ViewportClearColorValid());   // SetViewportClearColor clears the valid byte
        CHECK(render->Release() == 0);
    }

    // ---- map scale / stats / queries -----------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetMapScaleFactor(2);
        CHECK(render->MapScaleFactor() == 2);
        cRZString stats;
        render->GetStatsString1(stats);
        CHECK(std::strncmp(stats.ToChar(), "SPS:", 4) == 0);
        render->GetStatsString2(stats);
        CHECK(std::strncmp(stats.ToChar(), "QGT:", 4) == 0);
        std::uint32_t capacity = 0;
        CHECK(!render->GetModelsInVolume(cS3DBoundingBox{}, nullptr, capacity));
        CHECK(render->DoMessage(nullptr));   // partial: accepts and ignores
        CHECK(render->Release() == 0);
    }

    // ---- stream round trip ---------------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(320, 200);
        FakeOStream out;
        CHECK(render->Write(out));
        CHECK(out.sint16s == 1 && out.lastSint16 == 2);
        CHECK(out.ints.size() == 9);   // width, height, 4 x draw frustum, projection state, view state, camera view
        CHECK(out.ints[0] == 320 && out.ints[1] == 200);
        CHECK(out.ints[2] == 0 && out.ints[3] == 0 && out.ints[4] == 320 && out.ints[5] == 200);

        FakeIStream in;
        in.ints = {320, 200, 0, 0, 320, 200, 4, 5, 1};
        CHECK(render->Read(in));
        CHECK(render->CameraView() == 1);
        // A version other than 2 is rejected and leaves the object alone.
        FakeIStream bad;
        bad.version = 1;
        CHECK(!render->Read(bad));
        {   // port: the simulation thread writes a save while this one draws (SAN=thread sees what they share)
            bool written = true;
            std::thread saves([&] {
                for (int i = 0; i < 200; ++i) {
                    FakeOStream beside;
                    written = render->Write(beside) && written;
                }
            });
            for (int i = 0; i < 200; ++i) {
                render->Set3DCameraView();
                render->Set2DCameraView();
            }
            saves.join();
            CHECK(written);
        }
        CHECK(render->Release() == 0);
    }

    // ---- the draw pass: frame start, viewport rectangles, clear ------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        // A fresh renderer has no valid backing store and no clear colour yet: Draw clears the driver colour/depth
        // once, then ClearViewport issues the depth-only clear (the background picture is disabled by its 0 texture).
        const int clearColourBefore = driver.clearColourCalls;
        const int clearDepthBefore = driver.clearDepthCalls;
        const int clearBefore = driver.clearCalls;
        render->Draw();
        CHECK(driver.clearColourCalls == clearColourBefore + 1);
        CHECK(driver.lastClearColour[0] == 0.0f && driver.lastClearColour[3] == 0.0f);
        CHECK(driver.clearDepthCalls == clearDepthBefore + 1);
        CHECK(driver.lastClearDepth == 1.0);        // +0x2b0
        CHECK(driver.clearCalls == clearBefore + 1);
        CHECK(driver.lastClearMask == 0x1000);      // depth only: the ground area is not fully inside the city
        CHECK(render->ViewportClearColorValid());
        // The second frame does not repeat the colour / depth clear.
        render->Draw();
        CHECK(driver.clearColourCalls == clearColourBefore + 1);
        CHECK(driver.clearDepthCalls == clearDepthBefore + 1);
        CHECK(render->GetDrawContext()->ViewUpdateReason() == 0);   // Draw clears the reason
        CHECK(render->GetDrawContext()->ViewPass() == 5);           // the last list of the dynamic view

        // ClearViewportWithSolidColor: the colour clear restores the viewport clear colour afterwards.
        const float solid[4] = {0.25f, 0.5f, 0.75f, 1.0f};
        const int clearBefore2 = driver.clearCalls;
        render->ClearViewportWithSolidColor(solid, true, true);
        CHECK(driver.clearColourCalls == clearColourBefore + 3);   // the solid colour, then the restore
        CHECK(driver.lastClearColour[0] == 0.0f);
        CHECK(driver.clearDepthCalls == clearDepthBefore + 2);
        CHECK(driver.clearCalls == clearBefore2 + 1);
        CHECK(driver.lastClearMask == 0x5000);
        render->ClearViewportWithSolidColor(solid, false, false);
        CHECK(driver.lastClearMask == 0x4000);                     // colour only

        // DrawViewportRectangle: one V3F_C4UB quad (format 1, 4 vertices, triangle strip).
        const int interleavedBefore = driver.interleavedCalls;
        const int drawBefore = driver.drawArrayCalls;
        render->DrawViewportRectangle(cRZRect{10, 20, 110, 70}, solid, true, true);
        CHECK(driver.interleavedCalls == interleavedBefore + 1);
        CHECK(driver.lastInterleavedFormat == 1);
        CHECK(driver.drawArrayCalls == drawBefore + 1);
        CHECK(driver.lastPrimitive == 1);
        CHECK(driver.lastDrawCount == 4);
        CHECK(render->CameraView() == 1);                          // Set2DCameraView

        // DrawTexturedViewportRectangle: one V3F_T2F quad (format 2) with the texture bound.
        const int textureBefore = driver.textureCalls;
        render->DrawTexturedViewportRectangle(cRZRect{0, 0, 32, 32}, 0xabc, 0.5f, false, true);
        CHECK(driver.interleavedCalls == interleavedBefore + 2);
        CHECK(driver.lastInterleavedFormat == 2);
        CHECK(driver.drawArrayCalls == drawBefore + 2);
        CHECK(driver.textureCalls > textureBefore);
        CHECK(driver.lastTexture == 0xabc);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- the draw pass: dirty queue, partial / translated updates, view cleanup ---------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(400, 300);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        render->SetViewportClearColor(nullptr);
        const int savesBeforeFrame = store.saves;
        render->Draw();                                   // establishes the clear colour
        // Draw's fallback branch redraws the static view and then saves the frame into the store.
        CHECK(render->BackingStoreValid());
        CHECK(store.saves == savesBeforeFrame + 1);

        // Without a store (no memory for it) every frame is drawn whole: nothing counts as saved and nothing is restored.
        store.exists = false;
        render->ForceFullRedraw();
        const int savesWithout = store.saves, restoresWithout = store.restores;
        for (int frame = 0; frame < 2; ++frame) { render->Draw(); CHECK(!render->BackingStoreValid()); }
        CHECK(store.saves == savesWithout && store.restores == restoresWithout);
        store.exists = true;
        render->Draw();
        CHECK(render->BackingStoreValid());

        // One dirty rectangle with a model: ProcessDirtyRectangleQueue draws that model once and saves its rectangle.
        FakeModel model;
        model.drawResult = 1;
        render->AddDirtyRectangle(0, cRZRect{10, 10, 60, 40}, &model, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        const int savesBefore = store.saves;
        render->ProcessDirtyRectangleQueue();
        CHECK(model.draws == 1);
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(store.saves == savesBefore + 1);
        CHECK(store.lastSaveWidth == 50 && store.lastSaveHeight == 30);
        CHECK(store.lastSaveSrcX == 10 && store.lastSaveSrcY == 10);

        // A kind 2 rectangle takes the partial-update path instead: clip + clear + static redraw + save.
        render->AddDirtyRectangle(2, cRZRect{0, 0, 20, 20}, nullptr, 0);
        const int viewportBefore = driver.setViewportCalls;
        const int savesBefore2 = store.saves;
        render->ProcessDirtyRectangleQueue();
        CHECK(driver.setViewportCalls == viewportBefore + 1);   // SetClipRect
        CHECK(store.saves == savesBefore2 + 1);
        CHECK(store.lastSaveWidth == 20 && store.lastSaveHeight == 20);

        // Rectangles wait until they are more than the maximum age old, counted in frames from the first (Windows 0x007cb7d1),
        // `extra` frames less when their sender asks for it; the queue keeps them in the order they came.
        host.settings.dirtyMaxAge = 4;
        render->AddDirtyRectangle(2, cRZRect{0, 0, 20, 20}, nullptr, 0);
        render->AddDirtyRectangle(2, cRZRect{300, 200, 390, 290}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 2 && render->DirtyRectangles().front().rect.right == 20);
        for (int frame = 1; frame <= 4; ++frame) { render->Draw(); CHECK(render->DirtyRectangleCount() == 2); }
        render->Draw();
        CHECK(render->DirtyRectangleCount() == 0);
        render->AddDirtyRectangle(2, cRZRect{0, 0, 20, 20}, nullptr, 8);
        render->Draw();
        CHECK(render->DirtyRectangleCount() == 0);
        host.settings.dirtyMaxAge = 10000;

        // DoPartialViewUpdate on its own.
        const int savesBefore3 = store.saves;
        render->DoPartialViewUpdate(cRZRect{5, 5, 25, 35}, cSC43DRender::kViewUpdateDirtyRectPartial);
        CHECK(store.saves == savesBefore3 + 1);
        CHECK(store.lastSaveWidth == 20 && store.lastSaveHeight == 30);

        // During a shake the stored view is shown where the shaken camera draws, and no pixel of the frame is left out.
        const std::uint32_t storeWidth = std::exchange(store.width, 400u);
        for (const auto& [shakeX, shakeY] : {std::pair{-4, 37}, std::pair{4, -37}, std::pair{0, 1}, std::pair{-1, 0}}) {
            s3d::cS3DCamera camera;
            camera.SetViewport(400.0f, 300.0f);
            cS3DVector3 still, moved;
            camera.Project({0.0f, 0.0f, -10.0f}, still);
            camera.SetViewportOffset({static_cast<float>(-shakeX), static_cast<float>(shakeY)});   // SetCameraPositionTweakAdd's
            camera.Project({0.0f, 0.0f, -10.0f}, moved);
            CHECK(std::lround(moved.x - still.x) == shakeX && std::lround(moved.y - still.y) == shakeY);
            const auto drawn = [&](int x, int y) { return (y - shakeY + 100) * 1000 + x - shakeX + 100; };   // the city's pixel there
            constexpr int width = 400, height = 300;
            store.frame.assign(static_cast<std::size_t>(width) * height, 0);
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x) store.frame[y * width + x] = (y + 100) * 1000 + x + 100;
            store.stored = store.frame;
            host.settings.shakeOffsetX = shakeX;
            host.settings.shakeOffsetY = shakeY;
            render->SettleShake();
            for (const bool saved : {false, true}) {   // the view from before the shake, then one that was drawn during it
                if (saved) {
                    for (int y = 0; y < height; ++y)
                        for (int x = 0; x < width; ++x) store.frame[y * width + x] = drawn(x, y);
                    render->SaveBackingStore();
                }
                store.frame.assign(store.frame.size(), 0);   // the clear before every picture
                render->RestoreBackingStore();
                int wrong = 0, bare = 0;
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x) {
                        const int pixel = store.frame[y * width + x];
                        if (pixel == 0) ++bare;
                        const bool inside = x - shakeX >= 0 && x - shakeX < width && y - shakeY >= 0 && y - shakeY < height;
                        if (inside && pixel != drawn(x, y)) ++wrong;
                    }
                CHECK(bare == 0 && wrong == 0);
            }
        }
        host.settings.shakeOffsetX = host.settings.shakeOffsetY = 0;
        render->SettleShake();
        store.frame.clear();
        store.width = storeWidth;

        // DoTranslatedViewUpdate: the store is restored shifted, the two uncovered strips redrawn and the shifted
        // region saved again; the cleanup band is queued for the following frames.
        render->ClearViewport(true);                       // make the store valid
        render->ForceFullRedraw();
        render->Draw();
        CHECK(render->BackingStoreValid());
        const int restoresBefore = store.restores;
        const int viewportBefore2 = driver.setViewportCalls;
        render->DoTranslatedViewUpdate(8, -4);
        CHECK(store.restores == restoresBefore + 1);
        CHECK(store.lastRestoreSrcX == 8 && store.lastRestoreSrcY == 4);
        CHECK(store.lastRestoreDstX == 0 && store.lastRestoreDstY == 0);
        CHECK(store.lastRestoreWidth == 392 && store.lastRestoreHeight == 296);
        CHECK(driver.setViewportCalls == viewportBefore2 + 2);   // the two strip clip rectangles
        CHECK(render->ViewCleanupPending());
        CHECK(render->CleanupRect()[0] == 0 && render->CleanupRect()[1] == 0);
        CHECK(render->CleanupRect()[2] == 392 && render->CleanupRect()[3] == 296);
        // The first DoViewCleanup only starts the trickle clock, so nothing is redrawn yet.
        const int savesBefore4 = store.saves;
        render->DoViewCleanup();
        CHECK(store.saves == savesBefore4);
        CHECK(render->ViewCleanupPending());

        // AttemptTranslatedViewUpdate: below 14/16 of the viewport it translates, and moves the queued rectangles.
        render->AddDirtyRectangle(2, cRZRect{100, 100, 140, 140}, nullptr, 0);
        const int restoresBefore2 = store.restores;
        CHECK(render->AttemptTranslatedViewUpdate(4, 6));
        CHECK(store.restores == restoresBefore2 + 1);
        CHECK(render->DirtyRectangleCount() == 1);
        CHECK(render->DirtyRectangles().front().rect.left == 96);
        CHECK(render->DirtyRectangles().front().rect.top == 106);
        // A translation of more than 14/16 of the viewport gives up and forces a full redraw.
        CHECK(!render->AttemptTranslatedViewUpdate(400, 0));
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(!render->BackingStoreValid());
        // A picture tiled over the screen is not drawn into the strips a scroll uncovers: the stored view goes down where it
        // was first, then the moved block over it.
        CHECK(render->SetBackgroundPicture(0x1234, 64, 64, false));
        render->EnableBackgroundPicture(true);
        store.restoreLog.clear();
        render->DoTranslatedViewUpdate(8, -4);
        CHECK(store.restoreLog.size() == 2);
        if (store.restoreLog.size() == 2) {
            CHECK((store.restoreLog[0] == std::array<int, 6>{0, 0, 400, 300, 0, 0}));
            CHECK((store.restoreLog[1] == std::array<int, 6>{8, 4, 392, 296, 0, 0}));
        }
        CHECK(render->SetBackgroundPicture(0u, 0, 0, false));
        // A screen shake of 10 pixels down (Windows 0x007c38d0): the stored view where it was, then its top 290 rows
        // written 10 rows down.
        {
            cSC4ShakeDescription sine;
            sine.duration = 10.0f;
            sine.fadeOut = 2.0f;
            sine.amplitudeCurve = {1.0f};
            sine.rateCurve = {16.0f};
            sine.aspect = 1.0f;
            sine.pattern = 1;
            render->StartScreenShake(sine, nullptr);
            render->GetDrawContext()->SetZoomAndRotation(5, 0);
            render->SetShakeOffsetsAt(1.0f);
            float x = 0, y = 0;
            render->GetShakeOffsets(x, y);
            CHECK(x == 0.0f && y == 10.0f);
            store.restoreLog.clear();
            render->RestoreBackingStore();
            CHECK(store.restoreLog.size() == 2);
            if (store.restoreLog.size() == 2) {
                CHECK((store.restoreLog[0] == std::array<int, 6>{0, 0, 400, 300, 0, 0}));
                CHECK((store.restoreLog[1] == std::array<int, 6>{0, 0, 400, 290, 0, 10}));
            }
        }
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- port: how far a step's picture may look, in cells (PictureReach): worked out apart from it, for a 1024 x 768 view ----
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(1024, 768);
        CHECK(render->Init());
        auto* camera = new s3d::cS3DCamera();
        auto* control = new cSC4CameraControl();
        control->AddRef();
        CHECK(control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera));
        control->SetViewportSize(1024, 768);
        control->SetCitySize(4096.0f, 4096.0f);
        render->SetCamera(camera);
        // a wheel's magnification, a UI scale of 2, the farther stages' lower pitch, and a hillside: a hill or a valley 320 m from the view's middle
        struct { int zoom; float magnification, scale; int cells; float low = 270.0f, high = 270.0f; } const views[] = {
            {2, 1.0f, 1.0f, 42}, {4, 0.7071f, 1.0f, 15}, {4, 1.0f, 2.0f, 19},
            {4, 1.0f, 1.0f, 30, 270.0f, 590.0f}, {4, 1.0f, 1.0f, 30, -50.0f, 300.0f}, {2, 1.0f, 1.0f, 64, 250.0f, 590.0f}};
        for (const auto& view : views) {
            cSC4CameraControl::SetDevicePixelScale(view.scale);
            control->SetZoomAndRotation(view.zoom, 0);
            control->SetCustomMagnification(view.magnification);
            control->UpdateCameraPosition(kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
            host.low = view.low, host.high = view.high;
            render->GetViewUtilities()->MutableTerrainCenter()[1] = 270.0f;
            CHECK(render->PictureReach() == view.cells);
            // Outline: the window's corners on the ground, with 5 cells around them and a tower below; and at the city's edge, wherever the terrain centre is
            for (int turn = 0; turn < 8 && view.low == view.high; ++turn) {
                control->SetZoomAndRotation(view.zoom, turn % 4);
                control->SetViewTargetPosition(turn < 4 ? cS3DVector3{2048.0f, 0.0f, 2048.0f} : cS3DVector3{100.0f, 0.0f, 100.0f});
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                const SC4ViewUtilities& at = *render->GetViewUtilities();
                const PictureOutline outline = render->Outline();
                const auto shows = [&](float x, float y, float cells) {   // the place `cells` further down the screen's way than a window's
                    float a[3] = {x, y, 0.0f}, b[3] = {x, y, 1.0f};
                    at.UnProjectPointFromViewportCoordinatesToWorldCoordinates(a);
                    at.UnProjectPointFromViewportCoordinatesToWorldCoordinates(b);
                    const float t = (view.low - a[1]) / (b[1] - a[1]);
                    return outline.Holds(static_cast<int>(std::floor((a[0] + (b[0] - a[0]) * t) / 16.0f + at.Projection().sinYaw * cells)),
                                         static_cast<int>(std::floor((a[2] + (b[2] - a[2]) * t) / 16.0f + at.Projection().cosYaw * cells)));
                };
                for (const float x : {0.0f, 1024.0f}) CHECK(shows(x, 0.0f, -3.0f) && !shows(x, 0.0f, -8.0f) && shows(x, 768.0f, 19.0f) && !shows(x, 768.0f, 40.0f));
                CHECK(shows(0.0f, 400.0f, 0.0f) && !shows(-1024.0f, 400.0f, 0.0f));
                CHECK(at.Rotation() == turn % 4 && std::fabs(at.LookAtPosition().x - (turn < 4 ? 2048.0f : 100.0f)) < 1.0f);
            }
        }
        cSC4CameraControl::SetDevicePixelScale(1.0f);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
        control->Shutdown();
        control->Release();
    }

    // ---- the dirty-rectangle age (0x100765e7d): Draw holds the queue until its first rectangle is max-age frames old ----
    {
        FakeHost host;
        host.settings.dirtyMaxAge = 4;   // kDirtyRectMergeFrames' default
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        // A camera over the city centre, so that a model's box projects into the viewport.
        auto* camera = new s3d::cS3DCamera();
        auto* control = new cSC4CameraControl();
        control->AddRef();
        CHECK(control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera));
        control->SetViewportSize(640, 480);
        control->SetCitySize(4096.0f, 4096.0f);
        control->SetZoomAndRotation(2, 0);
        render->SetCamera(camera);
        render->SetCameraControl(control);
        render->Draw();                                   // saves the store; later frames restore it
        CHECK(render->BackingStoreValid());
        // Queued between two Draws: it survives four Draws and drains on the fifth.
        FakeModel queued;
        render->AddDirtyRectangle(0, cRZRect{10, 10, 60, 40}, &queued, 0);
        for (int frame = 0; frame < 4; ++frame) {
            render->Draw();
            CHECK(render->DirtyRectangleCount() == 1);
        }
        render->Draw();
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(queued.draws == 1);
        // Queued by Draw's own model-change drain (after the frame counter moved): it drains one Draw later, on the sixth.
        FakeModel model;
        model.properties = 2;
        model.worldBox.min[0] = model.worldBox.min[2] = 2040.0f;
        model.worldBox.max[0] = model.worldBox.max[2] = 2056.0f;
        model.worldBox.max[1] = 16.0f;
        CHECK(render->InsertModel(&model));
        for (int frame = 0; frame < 5; ++frame) {
            render->Draw();
            CHECK(render->DirtyRectangleCount() == 1);
        }
        render->Draw();
        CHECK(render->DirtyRectangleCount() == 0);
        // extra 8 (the terrain's redisplay) pulls the stamp back past the max age: the next Draw drains it.
        render->AddDirtyRectangle(2, cRZRect{10, 10, 60, 40}, nullptr, 8);
        render->Draw();
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
        control->Shutdown();
        control->Release();
    }

    // ---- the 200-item model-change cap: a full update on a retail city, a drain on a city over 4096 m (OCB-only), and on the simulation thread ----
    for (const auto& [size, beside] : {std::pair{4096.0f, false}, std::pair{8192.0f, false}, std::pair{4096.0f, true}}) {
        FakeHost host;
        host.citySize = size;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        cRZMessage2Standard ready;
        ready.SetType(0x26d31ec1);
        CHECK(render->DoMessage(&ready));
        auto* camera = new s3d::cS3DCamera();
        auto* control = new cSC4CameraControl();
        control->AddRef();
        CHECK(control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera));
        control->SetViewportSize(640, 480);
        control->SetCitySize(size, size);
        control->SetZoomAndRotation(2, 0);
        render->SetCamera(camera);
        render->SetCameraControl(control);
        render->Draw();
        CHECK(render->BackingStoreValid());
        std::vector<FakeModel> models(200);
        const auto fill = [&] {
            for (std::size_t i = 0; i < models.size(); ++i) {
                FakeModel& model = models[i];
                model.properties = 2;   // static: each insert queues change 0
                model.worldBox.min[0] = model.worldBox.min[2] = 2040.0f + static_cast<float>(i % 10);
                model.worldBox.max[0] = model.worldBox.max[2] = 2056.0f + static_cast<float>(i % 10);
                model.worldBox.max[1] = 16.0f;
                CHECK(render->InsertModel(&model));
                if (i < 199) CHECK(render->ModelChanges().size() == i + 1);
            }
        };
        if (beside) {
            platform::MarkMainThread();
            auto& lock = platform::CityLockData();   // a thread that has the city, as in a step
            lock.mode = platform::SimThreadMode::Normal;
            std::thread([&] {
                lock.owner = std::this_thread::get_id(), lock.worker = true;
                fill();
                lock.worker = false, lock.owner = std::thread::id{};
            }).join();
            lock.mode = platform::SimThreadMode::Off;
        } else {
            fill();
        }
        if (size == 4096.0f && !beside) {   // the original: the 200th change forces a full update (reason 4)
            CHECK(render->ModelChanges().size() == 200);
            CHECK(!render->BackingStoreValid());
        } else {                 // drained into dirty rectangles, the store kept
            CHECK(render->ModelChanges().empty());
            CHECK(render->BackingStoreValid());
            CHECK(render->DirtyRectangleCount() >= 1);
            CHECK((static_cast<SC43DGridElement*>(models[0].customData)->flags & 0x18) == 0x8);
        }
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
        control->Shutdown();
        control->Release();
    }

    // ---- the draw pass: the two quad-grid views ---------------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        CHECK(render->QuadGrid() != nullptr);
        // The visible container rectangle the passes scan (the zeroed view utilities project the viewport corners
        // onto the fixed-view origin, so it is the rotation-0 fixed-view offset). The elements go into the one
        // quadrant it covers.
        SC4RectFloat visible{};
        render->GetVisibleContainerRect(visible, cISC43DRender::kFrustumDraw);
        CHECK(visible.x0 == 3000.0f && visible.z0 == 4500.0f);
        CHECK(visible.x1 == visible.x0 && visible.z1 == visible.z0);

        // A static element (flag 8).
        FakeModel staticModel;
        staticModel.drawResult = 1;
        auto* staticElement = new SC43DGridElement();
        staticElement->model = &staticModel;
        staticElement->flags = 8;
        staticElement->boundsMinX = 0.0f;
        staticElement->boundsMinY = 0.0f;
        staticElement->boundsMinZ = 0.0f;
        staticElement->boundsMaxX = 10.0f;
        staticElement->boundsMaxY = 10.0f;
        staticElement->boundsMaxZ = 10.0f;
        render->QuadGrid()->SetGridRectForElement(visible, staticElement);
        CHECK(render->QuadGrid()->AddElement(staticElement, 1));
        render->DrawStaticView();
        CHECK(staticModel.draws == 1);
        CHECK(render->ModelSortCount(0) == 0);   // the lists are cleared after the pass
        CHECK(render->GetDrawContext()->ViewPass() == 1);
        CHECK(render->CameraView() == 0);        // the pass itself does not switch the camera

        // A dynamic element (no static flag) takes the dynamic pass; flag 0x80 also collects it for the highlight
        // pass, which is the only place a model is drawn with highlight = true.
        FakeModel dynamicModel;
        dynamicModel.drawResult = 1;
        auto* dynamicElement = new SC43DGridElement();
        dynamicElement->model = &dynamicModel;
        dynamicElement->flags = 0x80;
        render->QuadGrid()->SetGridRectForElement(visible, dynamicElement);
        CHECK(render->QuadGrid()->AddElement(dynamicElement, 1));
        render->DrawDynamicView();
        CHECK(dynamicModel.draws == 2);          // once in the sorted list, once in the highlight pass
        CHECK(dynamicModel.highlightDraws == 1);
        CHECK(render->ModelSortCount(0) == 0);
        CHECK(render->ModelSortCount(1) == 0);
        CHECK(render->ModelSortCount(2) == 0);
        // The highlight list keeps the last pass's elements until the next DrawDynamicView clears it (quirk of
        // +0x198: only the pass that fills it empties it).
        CHECK(render->HighlightElements().size() == 1);
        CHECK(render->HighlightElements().front() == dynamicElement);
        CHECK(render->GetDrawContext()->ViewPass() == 4);   // the dynamic view's own pass
        // The walk keeps the bit of a quadrant with a dynamic element and takes it from one with static elements only.
        SC4QuadGridQuadrant* filled = nullptr;
        const int dimension = render->QuadGrid()->Dimension();
        for (int x = 0; x < dimension && !filled; ++x)
            for (int z = 0; z < dimension && !filled; ++z)
                if (!render->QuadGrid()->Quadrant(x, z).elements.empty()) filled = &render->QuadGrid()->Quadrant(x, z);
        CHECK(filled && filled->elements.size() == 2 && (filled->flags & 1) != 0);
        dynamicElement->flags = 8;                          // static, not highlighted
        render->DrawDynamicView();
        CHECK(filled && (filled->flags & 1) == 0);
        dynamicElement->flags = 0x80;                       // dynamic again, but nobody marks the quadrant: not walked
        render->DrawDynamicView();
        CHECK(dynamicModel.draws == 2 && render->HighlightElements().empty());
        render->QuadGrid()->SetQuadrantFlagsForElement(dynamicElement, 1);
        render->DrawDynamicView();
        CHECK(dynamicModel.draws == 4 && filled && (filled->flags & 1) != 0);

        // The three dynamic lists under a real camera (Windows 0x007c7830). A model's depth is the greatest viewport Z of its
        // box (0x007c2eb0); the greater it is, the nearer the model. The plain models come first, the nearest first, and a
        // model's own sort value counts there; then the ones that go behind them (element flag 0x100) and then the ones of the
        // third list (flag 0x1), each the farthest first and by depth alone.
        {
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            const SC4ViewUtilities* utilities = render->GetViewUtilities();
            // a rotation with an axis along which the viewport Z falls: there a box's size must still count as a positive amount
            int falling = -1;
            for (int rotation = 0; rotation < 4 && falling < 0; ++rotation) {
                control->SetRotation(rotation);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                const float origin[3] = {0.0f, 0.0f, 0.0f};
                for (int axis = 0; axis < 3; axis += 2) {
                    float point[3] = {0.0f, 0.0f, 0.0f};
                    point[axis] = 1.0f;
                    if (utilities->ProjectPointToViewportZ(point) < utilities->ProjectPointToViewportZ(origin)) falling = axis;
                }
            }
            CHECK(falling >= 0);
            if (falling < 0) falling = 0;
            SC4RectFloat seen{};
            render->GetVisibleContainerRect(seen, cISC43DRender::kFrustumView);
            std::vector<const FakeModel*> order;
            FakeModel models[7];
            SC43DGridElement* elements[7] = {};
            // where each box starts along that axis, its size along it, its element flags and its model's sort value
            struct Row { float at, size; std::uint16_t flags; std::uint32_t sortValue; };
            const Row rows[7] = {
                {2000.0f, 4.0f, 0x000, 0},   {2100.0f, 4.0f, 0x000, 0},  {2050.0f, 4.0f, 0x000, 1},
                {2000.0f, 4.0f, 0x100, 0},   {2100.0f, 4.0f, 0x100, 1},
                {2000.0f, 4.0f, 0x101, 0},   {1990.0f, 40.0f, 0x101, 0},   // the long box reaches past the short one at both ends
            };
            float depth[7] = {};
            for (int i = 0; i < 7; ++i) {
                models[i].drawOrder = &order;
                models[i].sortValue = rows[i].sortValue;
                auto* element = new SC43DGridElement();     // the grid deletes it when it is removed
                element->model = &models[i];
                element->flags = rows[i].flags;
                float low[3] = {2048.0f, 0.0f, 2048.0f}, high[3] = {2052.0f, 4.0f, 2052.0f};
                low[falling] = rows[i].at;
                high[falling] = rows[i].at + rows[i].size;
                element->boundsMinX = low[0]; element->boundsMinY = low[1]; element->boundsMinZ = low[2];
                element->boundsMaxX = high[0]; element->boundsMaxY = high[1]; element->boundsMaxZ = high[2];
                depth[i] = -1.0e9f;
                for (int corner = 0; corner < 8; ++corner) {
                    const float point[3] = {(corner & 1) ? high[0] : low[0], (corner & 2) ? high[1] : low[1], (corner & 4) ? high[2] : low[2]};
                    depth[i] = std::max(depth[i], utilities->ProjectPointToViewportZ(point));
                }
                render->QuadGrid()->SetGridRectForElement(seen, element);
                CHECK(render->QuadGrid()->AddElement(element, 1));
                elements[i] = element;
            }
            render->DrawDynamicView();
            std::vector<const FakeModel*> mine;
            for (const FakeModel* model : order)
                if (model >= models && model < models + 7) mine.push_back(model);
            const int nearPlain = depth[0] > depth[1] ? 0 : 1;      // model 2's sort value puts it before both
            const int farBehind = depth[3] < depth[4] ? 3 : 4;      // model 4's sort value does not count: it is the farther one
            // the long box of the third list is the nearer one: its end towards the eye is 10 closer. Were its size taken off
            // along the falling axis instead of added, it would count as the farther one and be drawn first.
            CHECK(depth[6] > depth[5]);
            const std::vector<const FakeModel*> expected{&models[2], &models[nearPlain], &models[1 - nearPlain],
                                                         &models[farBehind], &models[7 - farBehind], &models[5], &models[6]};
            CHECK(mine == expected);
            if (mine != expected) {
                std::printf("  drawn:");
                for (const FakeModel* model : mine) std::printf(" %d", static_cast<int>(model - models));
                std::printf("\n");
            }
            CHECK(render->ModelSortCount(0) == 0 && render->ModelSortCount(1) == 0 && render->ModelSortCount(2) == 0);
            for (SC43DGridElement* element : elements) CHECK(render->QuadGrid()->RemoveElement(element));
            render->SetCameraControl(nullptr);
            render->SetCamera(nullptr);
            control->Shutdown();
            control->Release();
        }
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- the dynamic view's third list (Windows 0x007c7830): a self-lit model that was hidden and shown again, as the traffic
    // lights are at every save, is drawn, after the two other lists and back to front by depth alone -----------------------
    {
        FakeHost host;
        host.citySize = 4096.0f;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        auto* camera = new s3d::cS3DCamera();
        auto* control = new sc4::cSC4CameraControl();
        control->AddRef();
        control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
        control->SetViewportSize(640, 480);
        control->SetCitySize(4096.0f, 4096.0f);
        render->SetCamera(camera);
        render->SetCameraControl(control);
        std::vector<const FakeModel*> order;
        FakeModel plain, glass, lights[4];
        const auto place = [&](FakeModel& model, float z) {
            model.drawOrder = &order;
            for (int i = 0; i < 3; ++i) {
                const float at = i == 1 ? 0.0f : (i == 0 ? 2048.0f : z);
                model.worldBox.min[i] = at;
                model.worldBox.max[i] = at + 4.0f;
            }
            CHECK(render->InsertModel(&model));
        };
        place(plain, 2048.0f);
        glass.attributes.flags = 2;                        // translucent: the second list
        place(glass, 2048.0f);
        const float depths[4] = {2060.0f, 2040.0f, 2070.0f, 2050.0f};
        for (int i = 0; i < 4; ++i) place(lights[i], depths[i]);
        const auto flagsOf = [](const FakeModel& model) { return static_cast<SC43DGridElement*>(model.customData)->flags; };
        for (FakeModel& light : lights) {
            CHECK((flagsOf(light) & 0x101) == 0);
            light.attributes.flags = 4;                    // LoadModelsCommon: the exemplar's 0xe9f0fa86, after the insertion
            light.sortValue = static_cast<std::uint32_t>(3 - (&light - lights));   // it would turn the order round
            CHECK(render->RemoveModel(&light));            // hidden
        }
        render->DrawDynamicView();
        CHECK((order == std::vector<const FakeModel*>{&plain, &glass}));   // what is hidden is in no list
        for (FakeModel& light : lights) {
            CHECK(render->InsertModel(&light));            // and shown again
            CHECK((flagsOf(light) & 0x101) == 0x101);
        }
        order.clear();
        lights[1].drawResult = 2;                          // asks for all twelve passes: only the highlighted ones come after them
        render->DrawDynamicView();
        const auto depth = [&](const FakeModel& model) { return render->GetViewUtilities()->ProjectPointToViewportZ(model.worldBox.min); };
        std::vector<const FakeModel*> expected{&lights[0], &lights[1], &lights[2], &lights[3]};
        std::sort(expected.begin(), expected.end(), [&](const FakeModel* a, const FakeModel* b) { return depth(*a) < depth(*b); });
        CHECK(depth(*expected[0]) < depth(*expected[3]));
        expected.insert(expected.begin(), {&plain, &glass});
        CHECK(order.size() == 6 + 9);                      // the passes count on from the lists before: two, and ten for this one
        order.resize(6);
        CHECK(order == expected);
        lights[1].drawResult = 1;
        render->DrawDynamicView();
        CHECK(render->ModelSortCount(2) == 0);
        for (FakeModel* model : {&plain, &glass, &lights[0], &lights[1], &lights[2], &lights[3]}) CHECK(render->RemoveModel(model));
        render->SetCameraControl(nullptr);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
        control->Shutdown();
        control->Release();
    }

    // ---- the world -> container rectangle (0x1007620c4) -------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        // Before Init the cached grid size (+0x190) is 0 and the fixed-view offsets are 0, so both projected corners
        // are (0, 0): the clamp path runs and the degenerate size is repaired. The two projected corners are 2 units
        // outside the box, get clamped to 0.5 and to gridSize - 0.5 = -0.5, then the 0.1 pull-back and the "wider than
        // half the grid" cap give a 1.0 x 1.0 rectangle.
        auto* render = new cSC43DRender();
        render->AddRef();
        const float boxMin[3] = {0.0f, 0.0f, 0.0f};
        const float boxMax[3] = {10.0f, 10.0f, 10.0f};
        for (int rotation = 0; rotation < 4; ++rotation) {
            SC4RectFloat rect;
            render->WorldToContainerRect(boxMin, boxMax, rect, rotation);
            // The zeroed view utilities flatten every 3D point to (0, 0), so all four rotations land on the same
            // clamped rectangle; what is asserted here is the clamp / repair, which the rotations do not change.
            CHECK(Near(rect.x0, -0.6f) && Near(rect.z0, -0.6f));
            CHECK(Near(rect.x1, 0.4f) && Near(rect.z1, 0.4f));
        }
        // GetViewportRayContainerRect: the 2 x 2 window around the (0, 0) container point, pulled to gridSize - 2
        // = -2 here because the grid has not been created yet, then repaired to the one-unit minimum.
        SC4RectFloat rayRect;
        render->GetViewportRayContainerRect(10, 20, rayRect);
        CHECK(Near(rayRect.x0, -2.0f) && Near(rayRect.z0, -2.0f));
        CHECK(Near(rayRect.x1, 2.0f) && Near(rayRect.z1, 2.0f));
        CHECK(render->Release() == 0);
    }

    // ---- the model change queue: an inserted model reaches the static draw pass --------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        CHECK(render->QuadGrid() != nullptr);

        FakeModel model;
        model.properties = 2;   // cS3DModelInstanceBasic's default: bit 2 is "static model"
        model.worldBox.min[0] = model.worldBox.min[1] = model.worldBox.min[2] = 0.0f;
        model.worldBox.max[0] = model.worldBox.max[1] = model.worldBox.max[2] = 10.0f;
        CHECK(!render->IsModelInserted(&model));
        CHECK(render->InsertModel(&model));

        // InsertModel built the grid element, registered it at the model's custom data and put it in the grid.
        auto* element = static_cast<SC43DGridElement*>(model.customData);
        CHECK(element != nullptr);
        CHECK(element->model == &model);
        CHECK(render->QuadGrid()->ElementCount() == 1);
        // The zeroed view utilities map the world box onto the single visible container cell (the same (3000, 4500)
        // corner GetVisibleContainerRect reports), so the element covers the quadrant (93, 140) only.
        CHECK(element->x0 == 93 && element->z0 == 140 && element->x1 == 93 && element->z1 == 140);
        CHECK(render->QuadGrid()->Quadrant(93, 140).flags & 1);
        // Flag 4 is "in the grid"; the element is static-capable (0x40 draw bit + the 0x800 zoom group) but only the
        // drain turns it into a static (0x8) element.
        CHECK((element->flags & 0x4) != 0);
        CHECK((element->flags & 0x40) != 0);
        CHECK((element->flags & 0x800) != 0);
        CHECK((element->flags & 0x8) == 0);
        CHECK((element->flags & 0x10) != 0);   // queued
        CHECK(render->ModelChanges().size() == 1);
        CHECK(render->ModelChanges().front().model == &model);
        CHECK(render->ModelChanges().front().change == 0);
        CHECK(render->IsModelInserted(&model));

        // Pick (render3d.md 11.5): the grid's model under the point is asked once with the full distance (no terrain view);
        // a hit is the answer with a reference, a miss leaves it null; the collection mark (flag 2) is cleared again.
        {
            const float origin[3] = {0.0f, 100.0f, 0.0f}, direction[3] = {0.0f, -1.0f, 0.0f};
            s3d::cIS3DModelInstance* picked = nullptr;
            const std::uint32_t refsBefore = model.refs;
            CHECK(!render->Pick(320, 240, origin, direction, nullptr, picked) && picked == nullptr);
            CHECK(model.picks == 1 && model.pickDistance == 3.4028235e38f);
            CHECK((element->flags & 2) == 0);
            model.pickHit = true;
            CHECK(render->Pick(320, 240, origin, direction, nullptr, picked) && picked == &model);
            CHECK(model.picks == 2 && model.refs == refsBefore + 1);
            picked->Release();
            picked = nullptr;
            model.SetProperties(model.GetProperties() | s3d::kModelNotPicked);   // built-in mod "lotfill": the pointer goes through it
            CHECK(!render->Pick(320, 240, origin, direction, nullptr, picked) && picked == nullptr && model.picks == 2 && (element->flags & 2) == 0);
            model.SetProperties(model.GetProperties() & ~s3d::kModelNotPicked);
            // a filter only sees occupants: a model without an occupant owner is never asked
            struct AnyOccupant final : sc4::cISC4OccupantFilter {
                bool QueryInterface(std::uint32_t, void**) override { return false; }
                std::uint32_t AddRef() override { return 1; }
                std::uint32_t Release() override { return 1; }
                bool IsOccupantIncluded(sc4::cISC4Occupant*) override { return true; }
                bool IsOccupantTypeIncluded(std::uint32_t) override { return true; }
                bool IsPropertyHolderIncluded(cISCPropertyHolder*) override { return true; }
            } filter;
            picked = nullptr;
            CHECK(!render->Pick(320, 240, origin, direction, &filter, picked) && picked == nullptr && model.picks == 2);
            model.pickHit = false;
        }

        // Draw drains the queue before the static pass: the element becomes static and the model is drawn by
        // DrawStaticView. This is the whole point of the queue (RENDER3D-2).
        render->Draw();
        CHECK(render->ModelChanges().empty());
        CHECK((element->flags & 0x10) == 0);
        CHECK((element->flags & 0x8) != 0);
        CHECK(model.draws == 1);   // once, by the front-to-back static list
        CHECK(render->ModelSortCount(0) == 0);
        CHECK(render->BackingStoreValid());   // the pass was saved into the store

        // The next frame restores the store instead of redrawing the static view, so the model is not drawn again
        // (the insert's dirty rectangle projects to nothing here: the view utilities are zeroed).
        render->Draw();
        CHECK(render->ModelChanges().empty());
        CHECK(model.draws == 1);

        // ---- MoveModel: a static element is queued with the box it is leaving ---------------------------------
        model.worldBox.max[0] = 20.0f;
        CHECK(render->MoveModel(&model));
        CHECK(render->ModelChanges().size() == 1);
        CHECK(render->ModelChanges().front().change == 2);
        CHECK(Near(render->ModelChanges().front().boundsMin[0], 1.0f) == false);   // an element box, not the empty one
        CHECK(Near(render->ModelChanges().front().boundsMax[0], 10.0f));           // the box before the move
        CHECK(render->IsModelInserted(&model));
        render->ProcessModelChangeQueue();
        CHECK(render->ModelChanges().empty());
        CHECK(Near(element->boundsMaxX, 20.0f));   // MoveGridElement refreshed the element's box
        render->DrawStaticView();
        CHECK(model.draws == 2);

        // ---- ChangeModel: 1 toggles the 0x80 draw-attribute bit, 2/3/5 queue a changed element -----------------
        model.attributes.flags = 0x0500;               // a non-zero byte at +1 of the draw attributes
        CHECK(render->ChangeModel(&model, 1));
        CHECK(render->ModelChanges().empty());        // no dirty rectangle for this one
        CHECK((element->flags & 0x80) != 0);          // set: the dynamic pass draws it too
        CHECK(render->QuadGrid()->Quadrant(93, 140).flags & 1);
        model.attributes.flags = 0;
        CHECK(render->ChangeModel(&model, 1));
        CHECK((element->flags & 0x80) == 0);          // cleared again
        CHECK(render->ChangeModel(&model, 3));
        CHECK(render->ModelChanges().size() == 1);
        CHECK(render->ModelChanges().front().change == 4);   // the 0x05050403 table maps 3 -> 4
        render->ProcessModelChangeQueue();
        CHECK(render->ModelChanges().empty());
        render->DrawStaticView();
        CHECK(model.draws == 3);
        CHECK(render->ChangeModel(&model, 5));
        CHECK(render->ModelChanges().size() == 1);
        CHECK(render->ModelChanges().front().change == 5);
        render->ProcessModelChangeQueue();
        CHECK(render->ModelChanges().empty());
        CHECK((element->flags & 0x8) != 0);           // still static after the property refresh
        render->DrawStaticView();
        CHECK(model.draws == 4);

        // ---- IsModelInserted drains a queue longer than eight items ------------------------------------------
        for (int i = 0; i < 9; ++i) CHECK(render->MoveModel(&model));
        CHECK(render->ModelChanges().size() == 9);
        CHECK(render->IsModelInserted(&model));
        CHECK(render->ModelChanges().empty());
        CHECK((element->flags & 0x10) == 0);

        // ---- RemoveModel: a static element leaves through the queue -------------------------------------------
        CHECK(render->RemoveModel(&model));
        CHECK(render->ModelChanges().size() == 1);
        CHECK(render->ModelChanges().front().change == 1);
        CHECK(model.customData == element);           // still in the grid, flagged 0x10
        render->ProcessModelChangeQueue();             // the drain removes it
        CHECK(render->ModelChanges().empty());
        CHECK(model.customData == nullptr);
        CHECK(render->QuadGrid()->ElementCount() == 0);
        CHECK(!render->IsModelInserted(&model));
        render->DrawStaticView();                      // nothing left to collect
        CHECK(model.draws == 4);

        // ---- the InsertModel quirk: an already-queued model gets a second element -----------------------------
        CHECK(render->InsertModel(&model));
        CHECK(render->ModelChanges().size() == 1);
        auto* firstElement = static_cast<SC43DGridElement*>(model.customData);
        CHECK(firstElement != nullptr);
        CHECK(render->InsertModel(&model));             // drains the queue, then builds another element
        CHECK((firstElement->flags & 0x8) != 0);         // the drain turned the first element static
        CHECK((firstElement->flags & 0x10) == 0);
        CHECK(render->ModelChanges().size() == 1);       // and the second insert queued itself
        CHECK(render->ModelChanges().front().change == 0);
        CHECK(model.customData != static_cast<void*>(firstElement));
        CHECK(render->QuadGrid()->ElementCount() == 2);  // the drained element is still in the grid (leak kept)
        CHECK(render->Shutdown());                       // ...which the grid teardown releases
        CHECK(render->Release() == 0);
    }

    // ---- a move the grid rejects: the element is freed inside MoveElement, so MoveGridElement must not touch it ---
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        FakeModel model;
        model.properties = 2;
        model.worldBox.min[0] = model.worldBox.min[1] = model.worldBox.min[2] = 0.0f;
        model.worldBox.max[0] = model.worldBox.max[1] = model.worldBox.max[2] = 10.0f;
        CHECK(render->InsertModel(&model));
        render->ProcessModelChangeQueue();
        auto* element = static_cast<SC43DGridElement*>(model.customData);
        CHECK(element != nullptr);
        SC4QuadGrid* grid = render->QuadGrid();
        // park the element in cell (0, 0), then shrink the grid to 64 cells: the box's cell (93, 140) is now outside it
        ++element->refCount;
        CHECK(grid->RemoveElement(element));
        element->x0 = element->z0 = element->x1 = element->z1 = 0;
        CHECK(grid->AddElement(element, 1));
        --element->refCount;
        CHECK(grid->SetSize(2048.0f, 32.0f));
        // the removal succeeds, the insert at the new cells fails, and the temporary reference released last frees the element
        CHECK(!render->MoveGridElement(element, &model));   // (ASan: a use after free here without the guard)
        CHECK(model.customData == nullptr);
        CHECK(grid->ElementCount() == 0);
        CHECK(render->Release() == 0);
    }

    // ---- a city over 4096 m (512x512 tiles): the container grows, the cells stay 32 units, models move along -----
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        CHECK(render->QuadGrid()->Dimension() == 256);
        FakeModel model;
        model.properties = 2;
        model.worldBox.min[0] = model.worldBox.min[1] = model.worldBox.min[2] = 0.0f;
        model.worldBox.max[0] = model.worldBox.max[1] = model.worldBox.max[2] = 10.0f;
        CHECK(render->InsertModel(&model));
        auto* ready = new cRZMessage2Standard();
        ready->AddRef();
        ready->SetType(0x26d31ec1);
        host.citySize = 4096.0f;                       // a retail city: nothing changes
        CHECK(render->DoMessage(ready));
        CHECK(render->QuadGrid()->Dimension() == 256);
        auto* element = static_cast<SC43DGridElement*>(model.customData);
        CHECK(element && element->x0 == 93 && element->z0 == 140);
        host.citySize = 8192.0f;                       // a 512-cell city: twice the container, the same cells
        CHECK(render->DoMessage(ready));
        CHECK(render->QuadGrid()->Dimension() == 512);
        CHECK(render->QuadGrid()->ElementCount() == 1);
        element = static_cast<SC43DGridElement*>(model.customData);
        // the (3000, 4500) fixed-view corner is now (6000, 9000): cells (187, 281)
        CHECK(element && element->model == &model && element->x0 == 187 && element->z0 == 281 &&
              element->x1 == 187 && element->z1 == 281);
        CHECK(render->QuadGrid()->Quadrant(187, 281).flags & 1);
        host.citySize = 4096.0f;                       // back to a retail city in the same renderer
        CHECK(render->DoMessage(ready));
        CHECK(render->QuadGrid()->Dimension() == 256);
        element = static_cast<SC43DGridElement*>(model.customData);
        CHECK(element && element->x0 == 93 && element->z0 == 140);
        ready->Release();
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- the model change queue: dynamic models, the zoom groups and the grid rebuild -------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);

        // properties 0 leaves the 0x40 bit clear, so ModelShouldGoIntoBackingStore is false and nothing is queued.
        FakeModel dynamicModel;
        dynamicModel.worldBox.max[0] = dynamicModel.worldBox.max[1] = dynamicModel.worldBox.max[2] = 4.0f;
        CHECK(render->InsertModel(&dynamicModel));
        auto* dynamicElement = static_cast<SC43DGridElement*>(dynamicModel.customData);
        CHECK(dynamicElement != nullptr);
        CHECK((dynamicElement->flags & 0x40) == 0);
        CHECK((dynamicElement->flags & 0x800) != 0);   // no property zoom bit -> the 0x800 group
        CHECK((dynamicElement->flags & 0x8) == 0);
        CHECK(render->ModelChanges().empty());          // no backing-store work for a dynamic element
        CHECK(render->MoveModel(&dynamicModel));        // moves in place, no queue item
        CHECK(render->ModelChanges().empty());
        CHECK(render->ChangeModel(&dynamicModel, 3));   // dynamic: only change 5 is queued
        CHECK(render->ModelChanges().empty());

        FakeModel staticModel;
        staticModel.properties = 2;
        staticModel.worldBox.max[0] = staticModel.worldBox.max[1] = staticModel.worldBox.max[2] = 8.0f;
        CHECK(render->InsertModel(&staticModel));
        auto* staticElement = static_cast<SC43DGridElement*>(staticModel.customData);
        CHECK(staticElement != nullptr);
        CHECK(render->QuadGrid()->ElementCount() == 2);
        render->Draw();
        CHECK(render->ModelChanges().empty());
        CHECK((staticElement->flags & 0x8) != 0);
        // The dynamic element is drawn by the dynamic pass, the static one by the static pass.
        CHECK(dynamicModel.draws == 1);
        CHECK(staticModel.draws == 1);

        // ReevaluateBackingStoreObjectFlags: at zoom 3 (the fake's threshold for the 0x1800 group) the static
        // element no longer belongs in the store; every quadrant is marked filled either way.
        const int dimension = render->QuadGrid()->Dimension();
        render->GetDrawContext()->SetZoomAndRotation(3, 0);
        render->ReevaluateBackingStoreObjectFlags();
        CHECK((staticElement->flags & 0x8) == 0);
        CHECK((dynamicElement->flags & 0x8) == 0);
        CHECK(render->QuadGrid()->Quadrant(0, 0).flags & 1);
        CHECK(render->QuadGrid()->Quadrant(dimension - 1, dimension - 1).flags & 1);
        render->GetDrawContext()->SetZoomAndRotation(0, 0);
        render->ReevaluateBackingStoreObjectFlags();
        CHECK((staticElement->flags & 0x8) != 0);
        CHECK((dynamicElement->flags & 0x8) == 0);

        // RebuildQuadGrid: no zoom / rotation change does nothing; a zoom change re-creates the grid and every
        // element (the models' custom data moves to the new elements, the old ones die with the old grid).
        SC4QuadGrid* const oldGrid = render->QuadGrid();
        render->RebuildQuadGrid(0, 0, 0, 0);
        CHECK(render->QuadGrid() == oldGrid);
        render->RebuildQuadGrid(0, 0, 2, 0);
        CHECK(render->QuadGrid() != oldGrid);
        CHECK(render->QuadGrid()->ElementCount() == 2);
        CHECK(staticModel.customData != static_cast<void*>(staticElement));
        CHECK(dynamicModel.customData != static_cast<void*>(dynamicElement));
        auto* rebuiltStatic = static_cast<SC43DGridElement*>(staticModel.customData);
        CHECK(rebuiltStatic != nullptr && rebuiltStatic->model == &staticModel);
        CHECK((rebuiltStatic->flags & 0x8) != 0);
        CHECK(Near(rebuiltStatic->boundsMaxX, 8.0f));
        // The rebuilt elements are drawn by the next static pass.
        const int staticDraws = staticModel.draws;
        render->DrawStaticView();
        CHECK(staticModel.draws == staticDraws + 1);

        // Removing a dynamic model takes the immediate path: no queue item, the element goes at once.
        CHECK(render->RemoveModel(&dynamicModel));
        CHECK(render->ModelChanges().empty());
        CHECK(dynamicModel.customData == nullptr);
        CHECK(render->QuadGrid()->ElementCount() == 1);
        CHECK(render->RemoveModel(&staticModel));
        CHECK(render->ModelChanges().size() == 1);
        render->Draw();
        CHECK(render->QuadGrid()->ElementCount() == 0);
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- the dynamic pass walks a quadrant only while it holds a dynamic or highlighted element (0x100764240) --
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        FakeModel model;
        model.properties = 2;
        model.worldBox.max[0] = model.worldBox.max[1] = model.worldBox.max[2] = 6.0f;
        CHECK(render->InsertModel(&model));
        const auto walked = [&] { return (render->QuadGrid()->Quadrant(93, 140).flags & 1) != 0; };
        CHECK(walked());
        render->Draw();                              // the model is static now: the walk finds nothing to draw
        CHECK(!walked());                            // so the second frame skips the quadrant
        render->Draw();
        CHECK(!walked() && model.draws == 1);

        model.attributes.flags = 0x0100;             // highlighted: drawn over the store in every frame
        CHECK(render->ChangeModel(&model, 1));
        render->Draw();
        render->Draw();
        CHECK(walked() && model.highlightDraws == 2 && model.draws == 3);
        model.attributes.flags = 0;
        CHECK(render->ChangeModel(&model, 1));
        render->Draw();
        CHECK(!walked() && model.draws == 3);

        model.attributes.flags = 2;                  // it turns dynamic in a quadrant that is skipped
        CHECK(render->ChangeModel(&model, 5));
        render->Draw();
        render->Draw();
        CHECK(walked() && model.draws == 5);
        model.attributes.flags = 0;                  // static again: one draw into the store
        CHECK(render->ChangeModel(&model, 5));
        render->ForceFullRedraw();
        render->Draw();
        CHECK(!walked() && model.draws == 6);
        model.attributes.flags = 2;                  // the same with a full redraw pending
        render->ForceFullRedraw();
        CHECK(render->ChangeModel(&model, 5));
        render->Draw();
        render->Draw();
        CHECK(walked() && model.draws == 8);

        CHECK(render->RemoveModel(&model));
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- the camera notifications that rebuild the grid -------------------------------------------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        render->SetBackingStoreEnabled(true);
        FakeModel model;
        model.properties = 2;
        model.worldBox.max[0] = model.worldBox.max[1] = model.worldBox.max[2] = 6.0f;
        CHECK(render->InsertModel(&model));
        render->Draw();
        CHECK(render->BackingStoreValid());
        auto* element = static_cast<SC43DGridElement*>(model.customData);
        CHECK(element != nullptr);

        // DoViewRotationChange2: the grid is rebuilt for the new rotation, the store and the dirty rectangles go.
        render->AddDirtyRectangle(0, cRZRect{0, 0, 10, 10}, nullptr, 0);
        CHECK(render->DirtyRectangleCount() == 1);
        render->DoViewRotationChange2(0, 0, 0, 1);
        CHECK(render->GetDrawContext()->ViewRotation() == 1);
        CHECK(!render->BackingStoreValid());
        CHECK(render->DirtyRectangleCount() == 0);
        CHECK(render->QuadGrid()->ElementCount() == 1);
        CHECK(model.customData != static_cast<void*>(element));   // the element was re-created
        // Rotation 1 moves the container origin to (1400, 6400): (1400 / 32 - 0.5) = 43.25 -> cell 43 and
        // (6400 / 32 - 0.5) = 199.5 -> cell 199 (the cell size stays 32 at map scale 1).
        auto* rotated = static_cast<SC43DGridElement*>(model.customData);
        CHECK(rotated != nullptr);
        CHECK(rotated->x0 == 43 && rotated->z0 == 199);
        CHECK((rotated->flags & 0x8) != 0);

        // The same rotation again is a no-op (the handler compares the two rotations).
        render->DoViewRotationChange2(0, 1, 0, 1);
        CHECK(model.customData == static_cast<void*>(rotated));

        // DoViewZoomChange3: below the +0x278 threshold (the fake answers 3) the backing store stays enabled, and
        // every element's static flag is re-evaluated at the new zoom.
        render->DoViewZoomChange3(0, 1, 2, 1);
        CHECK(render->GetDrawContext()->Zoom() == 2);
        CHECK(render->GetBackingStoreEnabled());
        CHECK(render->QuadGrid()->ElementCount() == 1);
        CHECK((static_cast<SC43DGridElement*>(model.customData)->flags & 0x8) != 0);
        // At zoom 3 the 0x1800 group reaches its threshold (the fake answers 3 for +0x2c0): the store is disabled
        // and the element stops being static.
        render->DoViewZoomChange3(2, 1, 3, 1);
        CHECK(!render->GetBackingStoreEnabled());
        CHECK((static_cast<SC43DGridElement*>(model.customData)->flags & 0x8) == 0);
        // Back to zoom 0: the store is enabled again and the element is static again.
        render->DoViewZoomChange3(3, 1, 0, 1);
        CHECK(render->GetBackingStoreEnabled());
        CHECK((static_cast<SC43DGridElement*>(model.customData)->flags & 0x8) != 0);

        // ModelShouldGoIntoBackingStore (Windows 0x007c5540): a static element goes in when the zoom is under the limit
        // of ONE of its groups (terrain 0x400, buildings and props 0x1800, flora 0x2000); with no group it stays out.
        host.settings.maxZoomTerrain = 1;
        host.settings.maxZoomBuildings = 3;
        host.settings.maxZoomFlora = 5;
        render->DoViewZoomChange3(0, 1, 2, 1);
        const auto goesIn = [&](std::uint16_t flags) {
            SC43DGridElement element{};
            element.flags = flags;
            return render->ModelShouldGoIntoBackingStore(&element);
        };
        CHECK(!goesIn(0x40 | 0x400));             // terrain: zoom 2 is not under 1
        CHECK(goesIn(0x40 | 0x800));              // buildings: under 3
        CHECK(goesIn(0x40 | 0x1000));
        CHECK(goesIn(0x40 | 0x2000));             // flora: under 5
        CHECK(goesIn(0x40 | 0x400 | 0x800));      // one group under its limit is enough
        CHECK(!goesIn(0x40));                     // no group
        CHECK(!goesIn(0x60 | 0x800));             // not plainly static
        CHECK(!goesIn(0x140 | 0x800));            // always dynamic
        // The render properties changed (message 0xc9f775bb, Windows 0x007cb0b0): the store follows
        // kBackingStoreMaxZoomAll at the current zoom at once.
        CHECK(render->GetBackingStoreEnabled());                 // zoom 2 under 3
        auto* changed = new cRZMessage2Standard();
        changed->AddRef();
        changed->SetType(0xc9f775bb);
        host.settings.maxZoomAll = 2;
        CHECK(render->DoMessage(changed));
        CHECK(!render->GetBackingStoreEnabled());
        host.settings.maxZoomAll = 5;
        CHECK(render->DoMessage(changed));
        CHECK(render->GetBackingStoreEnabled());
        changed->Release();
        host.settings = FakeSettings{};
        {   // the green copy of a hidden automaton (draw flag 0x20) is static as in the original, but not beside the simulation thread
            FakeModel green;
            green.attributes.flags = 0x20;
            SC43DGridElement element{};
            element.flags = 0x40 | 0x800;
            element.model = &green;
            const auto stays = [&] { return render->ModelShouldGoIntoBackingStore(&element); };
            auto& mode = platform::CityLockData().mode;
            CHECK(stays());
            FakeMovers movers;
            render->EnableMovers(movers);
            mode = platform::SimThreadMode::Lockstep;
            CHECK(stays());
            mode = platform::SimThreadMode::Normal;
            CHECK(!stays());
            green.attributes.flags = 0x10;   // another look
            CHECK(stays());
            mode = platform::SimThreadMode::Off;
        }
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
    }

    // ---- built-in mod "modernbase": a corner that was written down before the view scrolled lies where one of now does, to a thousandth of a point, in a
    // window whose points are no whole ones of the view, at the largest city's other end. (Without the turn it is up to two of them off) ------
    {
        const float scale = sc4::cSC4CameraControl::DevicePixelScale(), size = 8192.0f, half[2] = {1850.0f, 1161.0f};
        sc4::cSC4CameraControl::SetDevicePixelScale(1.935f);
        auto* camera = new s3d::cS3DCamera();
        auto* control = new sc4::cSC4CameraControl();
        control->AddRef();
        control->Init(cS3DVector3{4096.0f, 270.0f, 4096.0f}, camera);
        control->SetViewportSize(1912, 1200);
        control->SetCitySize(size, size);
        control->SetZoomAndRotation(0, 0);
        control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
        const s3d::cS3DCamera before = *camera;
        const auto place = [](const s3d::cS3DCamera& by, const float (&at)[3], int axis) {   // as the card works it out
            const cS3DTransform& v = by.ViewXform();
            const float* const p = by.ProjectionMatrix() + axis * 4;
            float out = p[3];
            for (int k = 0; k < 3; ++k) out += p[k] * (v.rotation[k][0] * at[0] + v.rotation[k][1] * at[1] + v.rotation[k][2] * at[2] + v.translation[k]);
            return out;
        };
        for (const cS3DVector3 target : {cS3DVector3{5814.0f, 270.0f, 8243.0f}, cS3DVector3{2048.0f, 270.0f, 2560.0f}, cS3DVector3{3840.0f, 270.0f, 4352.0f}}) {
            control->SetViewTargetPosition(target);
            gd::CardMove move;
            CHECK(scene::MoveOf(before, *camera, move));
            CHECK(std::fabs(move.add[0][3]) + std::fabs(move.add[1][3]) > 0.01f);
            float most = 0.0f;
            for (int i = 0; i < 81 * 81; ++i) {
                const float at[3] = {static_cast<float>(i % 81) * size / 80.0f + 0.3f, 250.0f + static_cast<float>(i % 7) * 20.0f, static_cast<float>(i / 81) * size / 80.0f + 0.7f};
                const float was[2] = {place(before, at, 0), place(before, at, 1)}, now[2] = {place(*camera, at, 0), place(*camera, at, 1)}, deep = place(before, at, 2);
                if (std::fabs(now[0]) > 1.0f || std::fabs(now[1]) > 1.0f) continue;
                for (int a = 0; a < 2; ++a)
                    most = std::max(most, half[a] * std::fabs(was[a] + (move.add[a][0] * was[0] + move.add[a][1] * was[1] + move.add[a][2] * deep + move.add[a][3]) - now[a]));
            }
            std::printf("a corner of before the scroll is up to %.5f points off\n", most);
            CHECK(most < 0.001f);
        }
        control->Release();
        sc4::cSC4CameraControl::SetDevicePixelScale(scale);
    }

    // ---- built-in mod "modernbase": the static view of the two farthest zooms comes from the card, and a block of it is written down again only
    // when it is stale; every other view is drawn as ever. Off: the driver is not even asked. Without and beside the simulation thread ------
    for (const int way : {0, 1, 2}) {   // off, on, on with the thread's scene
        platform::MarkMainThread();
        CardDriver driver;
        driver.store = &store;
        store.exists = false;
        cSC43DRender::StaticSetGDriver(&driver);
        FakeHost host;
        host.citySize = 1024.0f;
        host.settings.dirtyMaxAge = 1;
        host.settings.maxZoomAll = host.settings.maxZoomTerrain = host.settings.maxZoomBuildings = host.settings.maxZoomFlora = 6;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        auto* camera = new s3d::cS3DCamera();
        auto* control = new sc4::cSC4CameraControl();
        control->AddRef();
        control->Init(cS3DVector3{512.0f, 0.0f, 512.0f}, camera);
        control->SetViewportSize(640, 480);
        control->SetCitySize(1024.0f, 1024.0f);
        render->SetCamera(camera);
        render->SetCameraControl(control);
        render->SetBackingStoreEnabled(true);
        FakeMovers movers;
        if (way == 2) render->EnableMovers(movers);
        if (way != 0) render->EnableBase(movers);
        FakeModel models[4];   // each in a block of its own
        const auto put = [&](int i, float shift) {
            const float x = (i % 2 ? 700.0f : 200.0f) + shift, z = i / 2 ? 700.0f : 200.0f;
            const float box[2][3] = {{x - 4.0f, 0.0f, z - 4.0f}, {x + 4.0f, 8.0f, z + 4.0f}};
            std::copy_n(box[0], 3, models[i].worldBox.min), std::copy_n(box[1], 3, models[i].worldBox.max);
        };
        for (int i = 0; i < 4; ++i) {
            models[i].id = i + 1, models[i].properties = 2;
            models[i].SetLook(FakeModel::kCalls);
            put(i, 0.0f);
            CHECK(render->InsertModel(&models[i]));
        }
        struct Seen { unsigned draws; std::size_t corners; bool card, plain; };
        const auto look = [&](bool whole) {
            render->baseWork = {}, driver.put = 0, driver.plain = driver.cardDraws = 0;
            if (whole) render->ForceFullRedraw();
            render->Draw();
            return Seen{render->baseWork.draws, driver.put, driver.cardDraws != 0, driver.plain != 0};
        };
        const auto view = [&](int zoom, int rotation) {
            const int before[2] = {control->Zoom(), control->Rotation()};
            control->SetZoomAndRotation(zoom, rotation);
            control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
            if (rotation != before[1]) render->DoViewRotationChange2(before[0], before[1], zoom, rotation);
            if (zoom != before[0]) render->DoViewZoomChange3(before[0], before[1], zoom, rotation);
        };
        view(0, 0);
        if (way == 0) {
            const Seen seen = look(true);
            CHECK(driver.asked == 0 && !render->Base() && !render->Statics() && seen.plain && !seen.card && seen.draws == 0);
        } else {
            const auto fromCard = [](const Seen& seen, std::size_t corners) { return seen.card && !seen.plain && seen.corners == corners; };
            CHECK(render->Base() && fromCard(look(true), 12));
            CHECK(fromCard(look(true), 0));                             // nothing is stale
            put(1, 9.0f);
            CHECK(render->MoveModel(&models[1]) && fromCard(look(true), 3));
            CHECK(render->RemoveModel(&models[1]) && look(true).corners == 0 && render->Base()->Count().things == 3);
            CHECK(render->InsertModel(&models[1]) && fromCard(look(true), 3));
            control->SetViewTargetPosition({532.0f, 0.0f, 512.0f});     // the view moves, and what is on the card with it
            render->GetViewUtilities()->UpdateCameraPosition(control);
            CHECK(fromCard(look(true), 0) && (driver.moved[0] != 0.0f || driver.moved[1] != 0.0f));
            put(0, 5.0f), put(3, 5.0f);                                 // two places wait: one draw has both
            CHECK(render->MoveModel(&models[0]) && render->MoveModel(&models[3]));
            Seen places = look(false);
            for (int i = 0; i < 5 && places.draws == 0; ++i) places = look(false);
            CHECK(places.draws == 1 && places.card && places.corners == 6);
            view(0, 1);
            CHECK(fromCard(look(true), 12) && driver.moved[0] == 0.0f && driver.moved[1] == 0.0f);   // by the camera of this view
            view(1, 1);
            CHECK(fromCard(look(true), 12));
            view(2, 1);
            CHECK(look(true).draws == 0 && driver.cardDraws == 0);      // not this zoom
            view(1, 1);
            CHECK(look(true).card);
            host.lighting->global = {0.5f, 0.5f, 0.75f};
            CHECK(fromCard(look(true), 0) && driver.day[0] == 0.5f && driver.day[2] == 0.75f);   // the light changes: nothing is written down
            put(2, 5.0f);
            CHECK(render->MoveModel(&models[2]) && fromCard(look(true), 3));
            host.lighting->global = {1.0f, 1.0f, 1.0f};
            CHECK(fromCard(look(true), 0) && driver.day[0] == 1.0f);
            host.lighting->global.y = 0.0f;
            CHECK(look(true).draws == 0 && driver.plain != 0);          // no light to tell it from
            host.lighting->global.y = 1.0f;
            host.lighting->hills = true;                                // the models have another shade of their own
            CHECK(fromCard(look(true), 12) && fromCard(look(true), 0));
            driver.offers = false;
            CHECK(look(true).draws == 0 && driver.plain != 0);          // another driver
            driver.offers = true;
            // more on the card than it may hold: this city is drawn as ever, all of it in that same picture, and the card's part goes back
            host.lighting->global.y = 0.0f;
            look(true);
            const int all = driver.plain;   // the draws of all of it
            host.lighting->global.y = 1.0f;
            driver.held = {scene::CityBase::kMostCardBytes / 2, 0, scene::CityBase::kMostCardBytes / 2};
            CHECK(look(true).card);   // just within it
            driver.held.indices = 1;
            put(2, 9.0f);
            CHECK(render->MoveModel(&models[2]));
            const int drops = driver.drops;
            Seen over = look(true);
            CHECK(over.draws == 0 && !over.card && driver.plain == all && all != 0 && driver.drops == drops + 1);
            driver.held = {};
            over = look(true);
            CHECK(over.draws == 0 && over.corners == 0 && !over.card && driver.plain == all);
        }
        CHECK(render->Shutdown());
        CHECK(render->Release() == 0);
        CHECK(way == 0 ? driver.asked == 0 : driver.drops != 0);
        cSC43DRender::StaticSetGDriver(nullptr);
    }

    // ---- built-in mods "simthread" and "moderncamera": at a zoom, a turn or a tilt the grid is refilled in place (ReorderQuadGrid), and is as
    // a rebuilt grid: the same lists, cells, flags, boxes, numbers, picks and pictures as in lockstep, where every new view rebuilds. Without
    // the thread it is so while the camera is tilted ------
    {
        platform::MarkMainThread();
        scene::GroundDrawing ground(1u << 20);
        auto* sceneLight = new scene::LightResource;
        sceneLight->tuning.testTerrainShadowing = true;
        ground.link.BeginEpoch(1);
        ground.link.Insert(sceneLight, sizeof *sceneLight);
        ground.link.PacketBody().light = 7;
        ground.link.Publish();
        ground.Prepare();
        // step: the views are heard as in a step, from another thread than the main one, by the two messages a zoom with a turn sends.
        const auto run = [&](platform::SimThreadMode mode, bool step) {
            const bool on = mode == platform::SimThreadMode::Normal;
            LogDriver log;
            log.store = &store;
            store.exists = false;
            cSC43DRender::StaticSetGDriver(&log);
            platform::CityLockData().mode = mode;   // no simulation thread
            FakeHost host;
            host.citySize = 4096.0f;
            host.settings.maxZoomAll = host.settings.maxZoomTerrain = host.settings.maxZoomBuildings = host.settings.maxZoomFlora = 6;
            host.settings.maxZoomFlora = 3;   // flora is static below this zoom: a zoom across it changes its bit 0x8, in both directions
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            render->SetBackingStoreEnabled(true);
            FakeMovers movers;
            if (on) render->EnableMovers(movers);
            host.lighting->scene = &ground;
            host.lighting->revision = 7;
            render->SetSceneLight(&ground);
            FakeModel::lightAt = [&](const cS3DVector3& normal, const cS3DVector3& at) { return ground.LightColorAt(normal, at); };
            FakeModel::project = [render](float* point) { render->GetViewUtilities()->ProjectPointToViewCoordinates(point); };

            std::vector<FakeModel> models(344);   // the last ones are flora
            for (std::size_t i = 0; i < models.size(); ++i) models[i].onlyReads = i % 3 != 1;   // icons, flora and followers of both kinds
            std::uint32_t seed = 11;
            const auto random = [&seed](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
            const auto place = [&](FakeModel& m) {   // often where another one stands: equal keys; some cover several quadrants
                const float x = 1900.0f + 12.0f * static_cast<float>(random(25)), z = 1900.0f + 12.0f * static_cast<float>(random(25));
                const float half = random(5) == 0 ? 40.0f : 4.0f;
                m.worldBox.min[0] = x - half; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = z - half;
                m.worldBox.max[0] = x + half; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = z + half;
            };
            for (std::size_t i = 0; i < 320; ++i) {
                FakeModel& m = models[i];
                m.id = static_cast<int>(i) + 1;
                m.properties = i % 5 == 4 ? 0 : 2;
                m.follows = i % 7 == 3;
                m.pickHit = true;
                m.owner = &g_building;
                if (i % 11 == 5) m.properties |= sc4::moderncamera::kStatusIconModel;
                m.SetLook(i % 2 == 0 ? FakeModel::kPlain : FakeModel::kCalls);
                place(m);
                if (i < 260) CHECK(render->InsertModel(&m));
            }
            // Flora is put in once and left: a change that is heard between a view's camera and its handlers takes that zoom with the mod on,
            // and the one before with it off, and then the two runs' elements would not be the same.
            for (std::size_t i = 320; i < models.size(); ++i) {
                FakeModel& m = models[i];
                const float x = 1900.0f + 12.0f * static_cast<float>(i % 25), z = 1900.0f + 12.0f * static_cast<float>(i * 7 % 25);
                m.id = static_cast<int>(i) + 1;
                m.properties = 2 | 0x80;
                m.pickHit = true;
                m.owner = &g_building;
                m.SetLook(i % 2 == 0 ? FakeModel::kPlain : FakeModel::kCalls);
                m.worldBox.min[0] = x - 4.0f; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = z - 4.0f;
                m.worldBox.max[0] = x + 4.0f; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = z + 4.0f;
                CHECK(render->InsertModel(&m));
            }
            const auto element = [](const FakeModel& m) { return static_cast<SC43DGridElement*>(m.customData); };
            const auto elements = [&] {
                std::vector<const void*> all;
                for (const FakeModel& m : models) all.push_back(m.customData);
                return all;
            };
            const auto grid = [&](bool empties = false) {   // empties: their flags too, before a drawing has taken bits
                std::string all;
                SC4QuadGrid& g = *render->QuadGrid();
                for (int x = 0; x < g.Dimension(); ++x)
                    for (int z = 0; z < g.Dimension(); ++z) {
                        const SC4QuadGridQuadrant& q = g.Quadrant(x, z);
                        if (q.elements.empty() && (!empties || q.flags == 0)) continue;
                        all += std::to_string(x) + "," + std::to_string(z) + " " + std::to_string(q.flags & 0xffff) + ":";
                        for (SC4GridElement* e : q.elements) all += " " + std::to_string(static_cast<FakeModel*>(static_cast<SC43DGridElement*>(e)->model)->id);
                        all += "\n";
                    }
                for (const FakeModel& m : models)
                    if (const SC43DGridElement* e = element(m)) {
                        char text[240];
                        std::snprintf(text, sizeof text, "%d: %d %d %d %d flags %d order %u refs %d box %g %g %g %g %g %g\n", m.id, e->x0, e->z0, e->x1,
                                      e->z1, e->flags, e->order, e->refCount, e->boundsMinX, e->boundsMinY, e->boundsMinZ, e->boundsMaxX, e->boundsMaxY,
                                      e->boundsMaxZ);
                        all += text;
                    }
                return all;
            };
            std::vector<std::string> seen;
            const auto look = [&] {
                log.log.clear();
                render->Draw();
                seen.push_back(log.log);
                seen.push_back(grid());
                std::string picks;
                for (int y = 20; y < 480; y += 40)
                    for (int x = 20; x < 640; x += 40) {
                        s3d::cIS3DModelInstance* picked = nullptr;
                        render->Pick(x, y, nullptr, picked);
                        picks += std::to_string(picked ? static_cast<FakeModel*>(picked)->id : 0) + " ";
                    }
                seen.push_back(picks);
            };
            const auto change = [&](bool drain = true) {
                for (int n = 0; n < 40; ++n) {
                    FakeModel& m = models[random(320)];
                    if (!m.customData) { place(m); CHECK(render->InsertModel(&m)); }
                    else if (random(2)) { place(m); CHECK(render->MoveModel(&m)); }
                    else CHECK(render->RemoveModel(&m));
                }
                for (FakeModel& m : models) {   // those whose boxes follow the view grow or shrink, which nobody hears of
                    if (!m.follows || random(2)) continue;
                    const float grow = m.worldBox.max[0] - m.worldBox.min[0] > 60.0f ? -36.0f : 36.0f;
                    for (int axis = 0; axis < 3; axis += 2) m.worldBox.min[axis] -= grow, m.worldBox.max[axis] += grow;
                }
                if (!drain) return;   // what is queued is there when the refill comes
                render->ProcessModelChangeQueue();
                seen.push_back(grid());   // with the numbers the elements that came in have
            };
            // What the next new view finds, one row for each view: a lot at a new height that the renderer is told of and one that it
            // is not (SC4_BACKGROUNDLOAD=off turns models so), an icon that turns, an element outside the grid.
            const auto next = [&](FakeModel*& from, std::size_t wanted, auto fits) {
                for (std::size_t n = 0; n < 320; ++n) {
                    FakeModel& m = models[(wanted + n) % 320];
                    if (m.customData && !m.follows && fits(m)) return from = &m, true;
                }
                return false;
            };
            const auto told = [&](FakeModel& m) {
                if (on) render->Statics()->Changed(*element(m));
            };
            const auto height = [](FakeModel& m, float y) { m.worldBox.min[1] = y, m.worldBox.max[1] = y + 8.0f; };
            FakeModel* outside = nullptr;
            float outsideWas = 0.0f;
            const auto back = [&] {   // the box outside the grid is one only the refill sees: there is no light to take there
                if (outside) outside->worldBox.min[0] = outsideWas, outside = nullptr;
            };
            const auto prepare = [&](std::size_t row) {
                const auto plain = [](const FakeModel& m) { return (m.properties & sc4::moderncamera::kStatusIconModel) == 0; };
                FakeModel* m = nullptr;
                if (next(m, row * 13, plain)) {
                    height(*m, row % 2 == 0 ? 160.0f : 0.0f);
                    CHECK(render->MoveModel(m));
                }
                if (next(m, row * 17 + 1, plain)) height(*m, row % 2 == 0 ? 0.0f : 200.0f), told(*m);
                if (next(m, row * 19 + 2, [&](const FakeModel& f) { return !plain(f); })) {
                    m->transformBox = true;
                    m->transform.rotation[0][1] = 0.5f;   // tilted: the rebuild puts it upright and takes its box anew
                    height(*m, row % 2 == 0 ? 96.0f : 0.0f);
                    told(*m);
                }
                if (row % 3 == 1 && next(m, row * 23 + 3, plain)) {
                    outside = m, outsideWas = m->worldBox.min[0];
                    m->worldBox.min[0] = std::numeric_limits<float>::quiet_NaN();
                }
                if (row % 4 == 3) change(false);
            };
            int zoom = 0, rotation = 0;
            bool tilted = false;
            // inPlace, with the thread: the elements stay the same objects (a rebuild makes others)
            const auto staysAs = [&](const std::vector<const void*>& before, bool inPlace) {
                const std::vector<const void*> after = elements();
                bool kept = true;   // what was there and still is
                for (std::size_t i = 0; i < after.size(); ++i) kept = kept && (!before[i] || !after[i] || before[i] == after[i]);
                return kept == (on ? inPlace : mode == platform::SimThreadMode::Off && tilted);
            };
            // Between the turn and the zoom that are heard for one change of the view, the model maker may turn models in place.
            const auto between = [&](int toZoom, int toRotation) {
                if (zoom == toZoom || rotation == toRotation) return;
                for (FakeModel& m : models)
                    if (!m.follows && m.customData && m.id % 9 == 0) {
                        for (float* x : {&m.worldBox.min[0], &m.worldBox.max[0]}) *x += m.worldBox.min[2] > 2000.0f ? 48.0f : -48.0f;
                        if (on) render->Statics()->Changed(*element(m));   // s3d::LookChanged, as SetTransform says it
                    }
            };
            const auto view = [&](int toZoom, int toRotation, bool inPlace, bool prepared = false) {
                control->SetZoomAndRotation(toZoom, toRotation);
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                if (prepared) prepare(static_cast<std::size_t>(toZoom * 7 + toRotation + static_cast<int>(seen.size())));
                if (prepared && toZoom != zoom)   // static flags that are wrong before the zoom, which nobody hears of
                    for (FakeModel& m : models)
                        if (m.customData && m.id % 13 == 6) element(m)->flags ^= 0x8;
                const std::vector<const void*> before = elements();
                if (!step) {
                    render->DoViewRotationChange2(zoom, rotation, toZoom, toRotation);
                    between(toZoom, toRotation);
                    render->DoViewZoomChange3(zoom, rotation, toZoom, toRotation);
                } else {
                    int from[2] = {zoom, rotation}, to[2] = {toZoom, toRotation};
                    std::thread([&] {
                        auto& lock = platform::CityLockData();   // the step has the city
                        lock.owner = std::this_thread::get_id(), lock.worker = true;
                        for (const std::uint32_t type : {0xa6b79601u, 0xa6b79602u}) {
                            if (type == 0xa6b79602u) between(toZoom, toRotation);
                            cRZMessage2Standard message;
                            message.SetType(type);
                            message.SetVoid1(from);
                            message.SetVoid2(to);
                            render->DoMessage(&message);
                        }
                        lock.worker = false, lock.owner = std::thread::id{};
                    }).join();
                }
                CHECK(staysAs(before, inPlace));
                zoom = toZoom;
                rotation = toRotation;
                back();
                seen.push_back(grid(true));
                look();
            };
            look();
            // {zoom, rotation}: every pair of zooms, then every pair of turns, then both at once
            constexpr int kViews[][2] = {
                {1, 0}, {0, 0}, {2, 0}, {0, 0}, {3, 0}, {0, 0}, {4, 0}, {1, 0}, {2, 0}, {1, 0}, {3, 0}, {1, 0}, {4, 0}, {2, 0}, {3, 0},
                {2, 0}, {4, 0}, {3, 0}, {4, 0}, {0, 0},
                {3, 0}, {3, 1}, {3, 0}, {3, 2}, {3, 0}, {3, 3}, {3, 1}, {3, 2}, {3, 1}, {3, 3}, {3, 2}, {3, 3}, {3, 0},
                {4, 1}, {2, 3}, {3, 2}, {1, 0}, {0, 2}, {4, 3}, {3, 1}, {2, 0}, {4, 2}, {3, 3}, {4, 3}};
            for (const auto& [z, r] : kViews) view(z, r, true, true);
            view(3, 3, true);
            view(4, 3, true);
            // The mod "moderncamera": tilts, turns and zooms while tilted, models that go, come and move in between.
            const float tablePitch = control->PitchAngle();
            const auto pitch = [&](bool inPlace) {   // the camera has another one, or the mod went off
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                prepare(seen.size());
                const std::vector<const void*> before = elements();
                CHECK(render->PitchTurned());
                render->DoViewPitchChange();
                CHECK(!render->PitchTurned() && staysAs(before, inPlace));
                back();
                seen.push_back(grid(true));
                look();
            };
            const auto tiltTo = [&](float to) {
                sc4::moderncamera::AddPitch(control->PitchAngle(), to - control->PitchAngle());
                pitch(true);
                change();
            };
            sc4::moderncamera::SetOn(true);
            tilted = true;
            for (const float to : {1.2f, 0.5f, 1.4f}) tiltTo(to);
            view(4, 1, true, true);
            view(2, 1, true, true);
            if (mode == platform::SimThreadMode::Lockstep)   // the other one that rebuilds: a tutorial city, whose thread is hidden
                platform::CityLockData().mode = platform::SimThreadMode::Off, platform::CityLockData().hidden = platform::SimThreadMode::Normal;
            view(3, 0, true, true);
            tiltTo(0.9f);
            tiltTo(tablePitch);
            CHECK(control->PitchAngle() == tablePitch);
            sc4::moderncamera::SetOn(false);   // at the table's pitch, over a grid in a tilted one's order: rebuilt in that of the last untilted grid
            tilted = false;
            pitch(false);
            CHECK(sc4::moderncamera::PitchGeneration() == 0);
            view(3, 3, true);
            view(4, 3, true);
            if (on) {
                CHECK(render->Statics()->sent.quadrants > 0 && movers.out > 0);
                // The mod switched off while its pitch wait has not ended: the next view rebuilds, those after it are in place again.
                setenv("SC4_CAMPITCH", "0.7853982", 1);   // the table's pitch of these zooms
                sc4::moderncamera::SetOn(true);
                view(3, 3, true);
                view(4, 3, true);
                sc4::moderncamera::SetOn(false);
                unsetenv("SC4_CAMPITCH");
                CHECK(sc4::moderncamera::PitchGeneration() != 0);
                view(3, 3, false);
                CHECK(sc4::moderncamera::PitchGeneration() == 0);
                view(4, 3, true);
                view(3, 3, true);

                // What is reported to the static drawing has at least the quadrants whose list is another one, and those a box that follows
                // the view leaves or enters (their lists say for each thing whether it starts there).
                change();
                std::vector<std::uint32_t> told;
                SC4QuadGrid& g = *render->QuadGrid();
                const auto n = static_cast<std::uint32_t>(g.Dimension());
                const auto lists = [&] {
                    std::vector<std::vector<SC4GridElement*>> all;
                    for (std::uint32_t at = 0; at < n * n; ++at) all.push_back(g.Quadrant(static_cast<int>(at / n), static_cast<int>(at % n)).elements);
                    return all;
                };
                FakeModel* grown = nullptr;
                for (FakeModel& m : models)
                    if (m.follows && m.customData) grown = &m;
                CHECK(grown != nullptr);
                for (int axis = 0; axis < 3; axis += 2) { grown->worldBox.min[axis] -= 90.0f; grown->worldBox.max[axis] += 90.0f; }
                std::vector<bool> expected(n * n);
                std::vector<std::array<int, 4>> followed;
                const auto where = [&](const SC43DGridElement* e) { return std::array<int, 4>{e->x0, e->z0, e->x1, e->z1}; };
                for (const FakeModel& m : models) followed.push_back(m.customData ? where(element(m)) : std::array<int, 4>{});
                const auto before = lists();
                std::vector<std::uint32_t>* const changes = g.changes;
                for (std::uint32_t at = 0; at < n * n; ++at) g.Quadrant(static_cast<int>(at / n), static_cast<int>(at % n)).changed = 0;
                g.changes = &told;
                const std::vector<const void*> were = elements();
                // where the moved followers were, before and after
                const auto mark = [&](const std::array<int, 4>& c) {
                    for (int x = c[0]; x <= c[2]; ++x)
                        for (int z = c[1]; z <= c[3]; ++z) expected[static_cast<std::uint32_t>(x) * n + static_cast<std::uint32_t>(z)] = true;
                };
                render->RebuildQuadGrid(3, 3, 4, 3);
                CHECK(elements() == were);
                int moved = 0;
                for (std::size_t i = 0; i < models.size(); ++i) {
                    if (!models[i].customData || where(element(models[i])) == followed[i]) continue;
                    CHECK(models[i].follows);
                    ++moved;
                    mark(followed[i]);
                    mark(where(element(models[i])));
                }
                const auto after = lists();
                int reordered = 0;
                for (std::uint32_t at = 0; at < n * n; ++at)
                    if (before[at] != after[at]) expected[at] = true, ++reordered;
                std::sort(told.begin(), told.end());
                for (std::uint32_t at = 0; at < n * n; ++at)
                    if (expected[at]) {
                        CHECK(std::binary_search(told.begin(), told.end(), at));
                        CHECK(g.Quadrant(static_cast<int>(at / n), static_cast<int>(at % n)).changed & 1);   // the dynamic view's lists
                    }
                CHECK(moved > 1 && reordered > 0 && std::adjacent_find(told.begin(), told.end()) == told.end());
                g.changes = changes;

                // Each model is asked once for its box: in the parts those that only read, but no icon, which may turn first.
                for (FakeModel& m : models) m.asks = m.partAsks = 0;
                render->RebuildQuadGrid(3, 3, 4, 3, true);
                int inParts = 0, alone = 0;
                for (const FakeModel& m : models) {
                    if (!m.customData) continue;
                    const bool part = m.onlyReads && (m.properties & sc4::moderncamera::kStatusIconModel) == 0;
                    CHECK(m.asks == 1 && m.partAsks == (part ? 1 : 0));
                    ++(part ? inParts : alone);
                }
                CHECK(inParts > 100 && alone > 50);
            }
            CHECK(render->Shutdown());
            CHECK(render->Release() == 0);
            CHECK(movers.out == 0);
            control->Shutdown();
            control->Release();
            cSC43DRender::StaticSetGDriver(&driver);
            platform::CityLockData().mode = platform::CityLockData().hidden = platform::SimThreadMode::Off;
            return seen;
        };
        jobs::JobSystem pool(4);   // the refill's arithmetic on several threads
        const std::size_t part = std::exchange(sc4::stepCopyPart, std::size_t{7});
        jobs::SetParallelPool(&pool);
        using platform::SimThreadMode;
        const std::vector<std::string> rebuilt = run(SimThreadMode::Lockstep, false);
        for (const auto& [mode, step] : {std::pair{SimThreadMode::Off, false}, {SimThreadMode::Normal, false}, {SimThreadMode::Normal, true}}) {
            const std::vector<std::string> seen = run(mode, step);
            CHECK(rebuilt.size() > 180 && (mode == SimThreadMode::Off ? seen.size() == rebuilt.size() : seen.size() > rebuilt.size()));   // the thread's runs go on with views of their own
            for (std::size_t i = 0; i < rebuilt.size(); ++i) {
                if (seen[i] == rebuilt[i]) continue;
                ++failures;
                std::printf("FAIL grid in place (mode %d, step %d): entry %zu differs\n", static_cast<int>(mode), step, i);
                break;
            }
        }
        jobs::SetParallelPool(nullptr);
        pool.WaitIdle();
        sc4::stepCopyPart = part;
        FreeGround(ground);
    }

    // ---- TakeSnapshot: the driver extension copies the whole viewport; none -> false ------------------
    {
        FakeHost host;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(320, 200);
        sc4test::FakeGDriver plain;
        cSC43DRender::StaticSetGDriver(&plain);   // no extension
        CHECK(!render->GetBackingStoreEnabled());
        cIGZBuffer* picture = reinterpret_cast<cIGZBuffer*>(1);
        CHECK(!render->TakeSnapshot(&picture, false));
        CHECK(picture == nullptr);
        FakeColorBuffer extension;
        sc4test::FakeGDriver withExtension;
        withExtension.colorBuffer = static_cast<IWinAnimationColorBuffer*>(&extension);
        cSC43DRender::StaticSetGDriver(&withExtension);
        CHECK(render->TakeSnapshot(&picture, false));
        CHECK(extension.calls == 1 && extension.x == 0 && extension.y == 0 && extension.w == 320 && extension.h == 200);
        CHECK(picture != nullptr && picture->GetBufferArea()->right == 320 && picture->GetBufferArea()->bottom == 200);
        if (picture) picture->Release();
        cSC43DRender::StaticSetGDriver(nullptr);
        CHECK(render->Release() == 0);
    }

    // ---- port: a 1024-cell city (the 1024x1024 Cities mod): the container fitted before any model goes in ----
    // A loaded city's container is fitted before the city's Init inserts its save's models (app/NativeCityView.cpp); a model
    // past the original's 8192-unit container would be refused and never drawn. 16384 m needs four times the container,
    // with the same 32-unit cells; the "init done" message after it changes nothing.
    {
        FakeHost host;
        host.citySize = 16384.0f;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(800, 600);
        CHECK(render->Init());
        render->FitContainerToCity(16384.0f, 16384.0f);
        SC4QuadGrid* const grid = render->QuadGrid();
        CHECK(grid && grid->Dimension() == 1024 && grid->CellSize() == 32.0f && render->MapScaleFactor() == 1);
        FakeModel far;   // the city's far corner
        far.properties = 2;
        far.worldBox.min[0] = far.worldBox.min[2] = 16384.0f - 16.0f;
        far.worldBox.min[1] = 0.0f;
        far.worldBox.max[0] = far.worldBox.max[2] = 16384.0f;
        far.worldBox.max[1] = 10.0f;
        CHECK(render->InsertModel(&far));
        const auto* element = static_cast<SC43DGridElement*>(far.customData);
        CHECK(element && element->x0 > 0 && element->z0 > 0 && element->x1 < 1023 && element->z1 < 1023);
        cRZMessage2Standard initDone;
        initDone.SetType(0x26d31ec1);
        render->DoMessage(&initDone);
        CHECK(render->QuadGrid() == grid && grid->Dimension() == 1024 && grid->ElementCount() == 1);
        CHECK(render->Shutdown());
        cSC43DRender::StaticSetGDriver(nullptr);
        CHECK(render->Release() == 0);
    }

    // SortModelList (cModelSort<FrontToBack / BackToFront>::sort): every list of up to 3 keys over a 3-value alphabet (with
    // an unsigned-only value), one random and one few-distinct list of 5,000, both directions.
    {
        const std::uint32_t alphabet[3] = {1, 2, 0x80000000u};
        for (int size = 0; size <= 3; ++size) {
            int combos = 1;
            for (int i = 0; i < size; ++i) combos *= 3;
            for (int code = 0; code < combos; ++code) {
                std::vector<std::uint32_t> keys;
                for (int i = 0, c = code; i < size; ++i, c /= 3) keys.push_back(alphabet[c % 3]);
                CHECK(SortsLikeOriginal(keys, true));
                CHECK(SortsLikeOriginal(keys, false));
            }
        }
        std::uint32_t seed = 12345;
        auto next = [&seed] { seed = seed * 1664525u + 1013904223u; return seed; };
        std::vector<std::uint32_t> random, fewDistinct;
        for (int i = 0; i < 5000; ++i) {
            random.push_back(next());
            fewDistinct.push_back(alphabet[(next() >> 16) % 3] + ((next() >> 16) % 3));
        }
        CHECK(SortsLikeOriginal(random, true));
        CHECK(SortsLikeOriginal(random, false));
        CHECK(SortsLikeOriginal(fewDistinct, true));
        CHECK(SortsLikeOriginal(fewDistinct, false));
    }

    // ---- the draw lists' sort (GOG 0x007c3950 / 0x007c3a10): the order, and the order of equal keys --------------
    {
        auto model = [](std::uintptr_t id) { return reinterpret_cast<s3d::cIS3DModelInstance*>(id); };
        // worked by hand from the original's loop: the middle element is the pivot, later elements that sort before it
        // are swapped down; equal keys end up C, B, A here where a stable sort would give C, A, B
        cSC4ModelSortElement front[3] = {{model(1), 5}, {model(2), 5}, {model(3), 7}};
        SortModelList(front, 3, true);
        CHECK(front[0].model == model(3) && front[1].model == model(2) && front[2].model == model(1));
        cSC4ModelSortElement back[3] = {{model(1), 5}, {model(2), 5}, {model(3), 3}};
        SortModelList(back, 3, false);
        CHECK(back[0].model == model(3) && back[1].model == model(2) && back[2].model == model(1));
        // longer lists come out in order both ways, with every element kept
        std::vector<cSC4ModelSortElement> list;
        std::uint32_t seed = 12345;
        for (int i = 0; i < 5000; ++i) {
            seed = seed * 1103515245u + 12345u;
            list.push_back({model(static_cast<std::uintptr_t>(i + 1)), (seed >> 16) % 64});
        }
        for (const bool frontToBack : {true, false}) {
            std::vector<cSC4ModelSortElement> sorted = list;
            SortModelList(sorted.data(), static_cast<int>(sorted.size()), frontToBack);
            bool ordered = true;
            for (std::size_t i = 1; i < sorted.size(); ++i)
                if (frontToBack ? sorted[i - 1].key < sorted[i].key : sorted[i].key < sorted[i - 1].key) ordered = false;
            CHECK(ordered);
            std::uintptr_t sum = 0;
            for (const cSC4ModelSortElement& e : sorted) sum += reinterpret_cast<std::uintptr_t>(e.model);
            CHECK(sum == 5000u * 5001u / 2u);
        }
    }

    // ---- Modern Camera: the city fit does not undo the tilt's grid offsets --------------------------------------------------
    // City setup tilts the view (a rebuild that moves the grid's Y offsets up by the pitch's excess) and then calls
    // FitContainerToCity, which resets them to the classic ones; the next frame must fit them to the pitch again.
    {
        cSC43DRender::StaticSetGDriver(&driver);   // the block before leaves none
        setenv("SC4_CAMPITCH", "1.483", 1);
        sc4::moderncamera::SetOn(true);   // Reset: the pitch is forced, so the view is tilted
        const auto frame = [&](bool fitAfterTilt, float offsets[4]) {
            FakeHost host;
            host.citySize = 8192.0f;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{4096.0f, 0.0f, 4096.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(8192.0f, 8192.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            if (!fitAfterTilt) render->FitContainerToCity(8192.0f, 8192.0f);
            render->Draw();   // the tilted rebuild
            if (fitAfterTilt) {
                render->FitContainerToCity(8192.0f, 8192.0f);   // as the city-ready handler does, after the view's rebuild
                render->Draw();
            }
            for (int i = 0; i < 4; ++i) offsets[i] = render->FixedViewToContainerY(i);
            CHECK(render->Release() == 0);
            control->Shutdown();
            control->Release();
        };
        float fitFirst[4], fitAfter[4];
        frame(false, fitFirst);   // the order that always worked
        frame(true, fitAfter);
        for (int i = 0; i < 4; ++i) CHECK(Near(fitAfter[i], fitFirst[i]));
        sc4::moderncamera::SetOn(false);
        unsetenv("SC4_CAMPITCH");
    }

    // ---- Modern Camera: turned off, the grid lists its elements as in a run where it never was on ------------------------
    // Two models share their first quadrant at the table's pitch; at a steep pitch the later one's comes first. A grid
    // rebuilt from the tilted one kept that order, and equal draw keys follow it (I4: 25 pixels after the toggle).
    {
        cSC43DRender::StaticSetGDriver(&driver);
        const auto run = [&](bool toggle, int cells[2][2], std::uint32_t& generation, bool dragBack = false) {
            FakeHost host;
            host.citySize = 4096.0f;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            FakeModel near, far;   // one quadrant apart in depth when tilted, the same quadrant at the table's pitch
            near.worldBox.min[0] = 2000.0f; near.worldBox.min[1] = 0.0f; near.worldBox.min[2] = 2016.0f;
            far.worldBox = near.worldBox;
            far.worldBox.min[0] -= 10.0f;
            far.worldBox.min[2] -= 10.0f;
            for (FakeModel* m : {&near, &far})
                for (int i = 0; i < 3; ++i) m->worldBox.max[i] = m->worldBox.min[i] + 4.0f;
            CHECK(render->InsertModel(&near));
            CHECK(render->InsertModel(&far));
            render->Draw();
            const float tablePitch = control->PitchAngle();
            const auto reread = [&] {   // the renderer's view utilities take the camera's pitch up again
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
            };
            if (toggle) {
                setenv("SC4_CAMPITCH", "1.483", 1);
                sc4::moderncamera::SetOn(true);
                reread();
                render->Draw();   // the tilted rebuild
                const auto* n = static_cast<SC43DGridElement*>(near.customData);
                const auto* f = static_cast<SC43DGridElement*>(far.customData);
                cells[0][0] = n->x0 * 1000 + n->z0;
                cells[0][1] = f->x0 * 1000 + f->z0;
                if (dragBack) {   // the tilt dragged back to the table's pitch: that rebuild keeps the tilted grid's order
                    sc4::moderncamera::AddPitch(0.0f, tablePitch - control->PitchAngle());
                    reread();
                    CHECK(control->PitchAngle() == tablePitch);
                    render->Draw();
                    const auto* grid = render->QuadGrid();
                    render->Draw();
                    CHECK(render->QuadGrid() == grid);   // the mod on: no rebuild without a pitch change
                }
                sc4::moderncamera::SetOn(false);
                unsetenv("SC4_CAMPITCH");
                reread();
                const auto* before = render->QuadGrid();
                render->Draw();   // the classic rebuild
                const auto* classic = render->QuadGrid();
                CHECK(classic != before);
                render->Draw();
                CHECK(render->QuadGrid() == classic);   // once
            }
            const auto* n = static_cast<SC43DGridElement*>(near.customData);
            const auto* f = static_cast<SC43DGridElement*>(far.customData);
            cells[1][0] = n->x0 * 1000 + n->z0;
            cells[1][1] = f->x0 * 1000 + f->z0;
            generation = sc4::moderncamera::PitchGeneration();
            SC4GridElement* all[2] = {nullptr, nullptr};
            int count = 2;
            render->QuadGrid()->GetAllElements(all, count);
            const bool nearFirst = count == 2 && all[0] == n;
            CHECK(render->Release() == 0);
            control->Shutdown();
            control->Release();
            return nearFirst;
        };
        int never[2][2] = {}, toggled[2][2] = {};
        std::uint32_t generation = 1;
        CHECK(run(false, never, generation));
        const bool nearFirst = run(true, toggled, generation);
        std::printf("modern camera toggle: tilted cells %d %d, classic %d %d (never on %d %d)\n", toggled[0][0], toggled[0][1],
                    toggled[1][0], toggled[1][1], never[1][0], never[1][1]);
        CHECK(toggled[0][1] < toggled[0][0]);                                           // tilted: far's quadrant first
        CHECK(toggled[1][0] == toggled[1][1] && never[1][0] == toggled[1][0]);         // classic: one quadrant
        CHECK(nearFirst);                       // the order of a never-on run: near, put in first
        CHECK(generation == 0);                 // the renderer is back on the classic path
        CHECK(run(true, toggled, generation, true));   // the same when the pitch was dragged back before the mod went off
        CHECK(generation == 0);
    }

    // ---- Modern Camera: on, a grid rebuilt from a tilted one lists its elements as the reference build does ------------
    // The order of the last table-pitch grid is taken up again only once the mod is off; a tilted -> tilted rebuild
    // re-inserts the old grid's elements in that grid's order (far first, as the steep grid lists it), so models with
    // equal draw keys keep the reference build's draw order (the far-corner shots at pitch 0.48 and 1.483).
    {
        cSC43DRender::StaticSetGDriver(&driver);
        FakeHost host;
        host.citySize = 4096.0f;
        SetRender3DHost(&host);
        auto* render = new cSC43DRender();
        render->AddRef();
        render->SetViewportSize(640, 480);
        CHECK(render->Init());
        auto* camera = new s3d::cS3DCamera();
        auto* control = new sc4::cSC4CameraControl();
        control->AddRef();
        control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
        control->SetViewportSize(640, 480);
        control->SetCitySize(4096.0f, 4096.0f);
        render->SetCamera(camera);
        render->SetCameraControl(control);
        FakeModel near, far;   // as above: one quadrant at the table's pitch, far's first at 1.483
        near.worldBox.min[0] = 2000.0f; near.worldBox.min[1] = 0.0f; near.worldBox.min[2] = 2016.0f;
        far.worldBox = near.worldBox;
        far.worldBox.min[0] -= 10.0f;
        far.worldBox.min[2] -= 10.0f;
        for (FakeModel* m : {&near, &far})
            for (int i = 0; i < 3; ++i) m->worldBox.max[i] = m->worldBox.min[i] + 4.0f;
        CHECK(render->InsertModel(&near));
        CHECK(render->InsertModel(&far));
        render->Draw();
        const auto reread = [&] {
            control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
        };
        const auto cell = [](FakeModel& m) {
            const auto* e = static_cast<SC43DGridElement*>(m.customData);
            return e->x0 * 1000 + e->z0;
        };
        setenv("SC4_CAMPITCH", "1.483", 1);
        sc4::moderncamera::SetOn(true);
        reread();
        render->Draw();   // table -> tilted
        const int steep[2] = {cell(near), cell(far)};
        sc4::moderncamera::AddPitch(0.0f, 1.40f - 1.483f);
        reread();
        render->Draw();   // tilted -> tilted: one quadrant again
        SC4GridElement* all[2] = {nullptr, nullptr};
        int count = 2;
        render->QuadGrid()->GetAllElements(all, count);
        std::printf("modern camera tilted rebuild: steep cells %d %d, at 1.40 %d %d\n", steep[0], steep[1], cell(near), cell(far));
        CHECK(steep[1] < steep[0]);           // 1.483: far's quadrant first
        CHECK(cell(near) == cell(far));       // 1.40: one quadrant, the order the elements went in decides
        CHECK(count == 2 && all[0] == far.customData);   // the steep grid's order (far, near), not the table grid's
        sc4::moderncamera::SetOn(false);
        unsetenv("SC4_CAMPITCH");
        CHECK(render->Release() == 0);
        control->Shutdown();
        control->Release();
    }

    // ---- Modern Camera: a grid that was empty when the tilt began or ended still gives the never-on order --------------
    // An empty grid's rebuild returned before it noted the pitch: models put in after a tilt of an empty city kept the
    // tilted order once the mod was off, and models put in after a tilted grid was emptied were sorted at the next turn.
    {
        cSC43DRender::StaticSetGDriver(&driver);
        enum Mode { kNever, kEmptyAtTiltStart, kEmptyAtTiltEnd };
        const auto run = [&](Mode mode) {   // the models' order in the grid, before and after a turn of the view
            FakeHost host;
            host.citySize = 4096.0f;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            const auto redraw = [&] {
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                render->Draw();
            };
            std::vector<FakeModel> models(64);
            for (std::size_t i = 0; i < models.size(); ++i) {
                const std::size_t place = i * 37 % 64;   // an 8 x 8 block, 10 m apart, put in out of order
                models[i].worldBox.min[0] = 2000.0f + 10.0f * static_cast<float>(place % 8);
                models[i].worldBox.min[1] = 0.0f;
                models[i].worldBox.min[2] = 2000.0f + 10.0f * static_cast<float>(place / 8);
                for (int a = 0; a < 3; ++a) models[i].worldBox.max[a] = models[i].worldBox.min[a] + 4.0f;
            }
            const auto insertAll = [&] { for (FakeModel& m : models) CHECK(render->InsertModel(&m)); };
            render->Draw();
            if (mode != kNever) {
                FakeModel first;
                first.worldBox = models[0].worldBox;
                if (mode == kEmptyAtTiltEnd) CHECK(render->InsertModel(&first));
                setenv("SC4_CAMPITCH", "1.483", 1);
                sc4::moderncamera::SetOn(true);
                redraw();
                if (mode == kEmptyAtTiltEnd) CHECK(render->RemoveModel(&first));
                else insertAll();
                CHECK(render->QuadGrid()->ElementCount() == (mode == kEmptyAtTiltEnd ? 0 : 64));
                sc4::moderncamera::SetOn(false);
                unsetenv("SC4_CAMPITCH");
                redraw();
                CHECK(sc4::moderncamera::PitchGeneration() == 0);
            }
            if (mode != kEmptyAtTiltStart) insertAll();
            std::vector<int> order;
            const auto note = [&] {
                SC4GridElement* all[64] = {};
                int count = 64;
                render->QuadGrid()->GetAllElements(all, count);
                CHECK(count == 64);
                for (int i = 0; i < count; ++i)
                    order.push_back(static_cast<int>(static_cast<FakeModel*>(static_cast<SC43DGridElement*>(all[i])->model) - models.data()));
            };
            note();
            const int zoom = render->GetViewUtilities()->Zoom(), rotation = render->GetViewUtilities()->Rotation();
            control->SetZoomAndRotation(zoom, (rotation + 1) & 3);
            control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
            render->DoViewRotationChange2(zoom, rotation, zoom, (rotation + 1) & 3);
            note();
            CHECK(render->Release() == 0);
            control->Shutdown();
            control->Release();
            return order;
        };
        const std::vector<int> never = run(kNever);
        CHECK(run(kEmptyAtTiltStart) == never);
        CHECK(run(kEmptyAtTiltEnd) == never);
    }

    // ---- Modern Camera: a status icon keeps its classic shape when tilted, and its classic rotation when the mod goes off ----
    {
        cSC43DRender::StaticSetGDriver(&driver);
        const float kPoints[4][3] = {{-6.0f, 0.0f, 2.0f}, {6.0f, 0.0f, 2.0f}, {-5.0f, 11.0f, -3.0f}, {4.0f, 12.0f, 1.0f}};
        const auto check = [&](int zoom, int rotation, float pitch) {
            FakeHost host;
            host.citySize = 4096.0f;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            const auto view = [&](int z, int r) {   // the camera moves, the renderer reads it again and draws
                control->SetZoomAndRotation(z, r);
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                const int oldZoom = render->GetViewUtilities()->Zoom(), oldRotation = render->GetViewUtilities()->Rotation();
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                render->DoViewRotationChange2(oldZoom, oldRotation, z, r);
                render->DoViewZoomChange3(oldZoom, r, z, r);
                render->Draw();
            };
            render->SetCamera(camera);
            render->SetCameraControl(control);
            view(zoom, 0);
            FakeModel icon, plain, hidden;
            for (FakeModel* m : {&icon, &plain, &hidden}) {
                m->properties = m == &plain ? 2 : 0x102;
                m->transformBox = true;
                m->worldBox.min[0] = -6.0f; m->worldBox.min[1] = 0.0f; m->worldBox.min[2] = -3.0f;
                m->worldBox.max[0] = 6.0f; m->worldBox.max[1] = 12.0f; m->worldBox.max[2] = 2.0f;
                for (int i = 0; i < 3; ++i) m->transform.translation[i] = i == 1 ? 20.0f : 2048.0f;
            }
            const auto faceCamera = [&](FakeModel& m, int r) {   // as cSC4ModelMaker::FindModelTransform
                const float angle = -(static_cast<float>(r) * 1.5707964f);
                const float rows[3][3] = {{std::cos(angle), 0, std::sin(angle)}, {0, 1, 0}, {-std::sin(angle), 0, std::cos(angle)}};
                std::memcpy(m.transform.rotation, rows, sizeof(rows));
            };
            const auto shape = [&](const FakeModel& m, float out[4][2]) {   // the points in the view, from the model's anchor
                const cS3DTransform& t = m.transform;
                float anchor[3] = {t.translation[0], t.translation[1], t.translation[2]};
                render->GetViewUtilities()->ProjectPointToViewCoordinates(anchor);
                for (int p = 0; p < 4; ++p) {
                    float v[3];
                    for (int i = 0; i < 3; ++i)
                        v[i] = t.translation[i] + t.rotation[i][0] * kPoints[p][0] + t.rotation[i][1] * kPoints[p][1] + t.rotation[i][2] * kPoints[p][2];
                    render->GetViewUtilities()->ProjectPointToViewCoordinates(v);
                    out[p][0] = v[0] - anchor[0];
                    out[p][1] = v[1] - anchor[1];
                }
            };
            const auto worst = [&](const FakeModel& m, const float classic[4][2]) {
                float now[4][2], most = 0.0f;
                shape(m, now);
                for (int p = 0; p < 4; ++p)
                    for (int i = 0; i < 2; ++i) most = std::fmax(most, std::fabs(now[p][i] - classic[p][i]));
                return most;
            };
            CHECK(render->InsertModel(&icon));
            CHECK(render->InsertModel(&plain));
            render->Draw();
            for (FakeModel* m : {&icon, &plain, &hidden}) faceCamera(*m, rotation);
            view(zoom, rotation);
            float classic[4][2];
            shape(icon, classic);
            CHECK(icon.transformWrites == 0 && plain.transformWrites == 0);   // the mod never on: nothing is written
            const cS3DTransform original = icon.transform;

            setenv("SC4_CAMPITCH", std::to_string(pitch).c_str(), 1);
            sc4::moderncamera::SetOn(true);
            view(zoom, rotation);   // the tilted rebuild
            CHECK(render->InsertModel(&hidden));   // and an icon that appears while tilted
            const float rebuilt = worst(icon, classic), inserted = worst(hidden, classic);
            std::printf("modern camera icon: zoom %d rotation %d pitch %.7f: off by %.6f, inserted %.6f\n", zoom, rotation,
                        static_cast<double>(pitch), static_cast<double>(rebuilt), static_cast<double>(inserted));
            CHECK(rebuilt < 0.01f && inserted < 0.01f);
            CHECK(plain.transformWrites == 0);
            CHECK(icon.transformWrites > 0);
            for (FakeModel* m : {&icon, &hidden}) {   // the element's box is the turned model's
                cS3DBoundingBox box;
                m->GetWorldBounds(box);
                CHECK(m->customData && std::memcmp(&static_cast<SC43DGridElement*>(m->customData)->boundsMinX, box.min, sizeof(box.min)) == 0);
                CHECK(m->customData && std::memcmp(&static_cast<SC43DGridElement*>(m->customData)->boundsMaxX, box.max, sizeof(box.max)) == 0);
            }
            CHECK(render->RemoveModel(&hidden));   // hidden while the mod goes off, shown again after
            render->Draw();
            sc4::moderncamera::SetOn(false);
            unsetenv("SC4_CAMPITCH");
            view(zoom, rotation);
            CHECK(sc4::moderncamera::PitchGeneration() == 0);
            CHECK(render->InsertModel(&hidden));
            for (const FakeModel* m : {&icon, &hidden}) {   // the whole placement is the classic one again
                for (int i = 0; i < 9; ++i) CHECK(m->transform.rotation[i / 3][i % 3] == original.rotation[i / 3][i % 3]);
                for (int i = 0; i < 3; ++i) CHECK(m->transform.translation[i] == original.translation[i]);
                CHECK(m->transform.scale == original.scale && m->transform.flags == original.flags);
            }
            CHECK(render->Release() == 0);
            control->Shutdown();
            control->Release();
        };
        check(0, 0, 1.483f);
        check(4, 1, 1.483f);
        check(0, 0, 0.5236f);   // 1.2e-6 from the table's angle: the tilt's cosine rounds to 1
    }

    // ---- the dynamic view from its scene (built-in mod "simthread"): what reaches the driver is the same, call by call, as from the
    // original pass; also while the simulation thread changes the city in the middle of the draw ----
    {
        platform::MarkMainThread();
        enum Mode { kOff, kOn, kParts, kThreaded };   // kParts: the models are looked at on several threads (sc4/StepCopy.h), as with kThreaded
        struct ChangeTick final : platform::CityWorkerHooks {
            std::function<void()> work, everyStep;   // everyStep, goesOn: the stall tests', ticks at their own rate and steps as the game's
            std::atomic<bool> done{false}, goesOn{false}, paused{false};
            std::atomic<int> ticks{0};
            double last = 0;
            bool CanTick() override { return !paused && (!done || goesOn); }
            double MsUntilTick() override { return done ? std::max(0.0, last + 5.0 - platform::PerfNowMs()) : 0.0; }
            std::uint32_t Tick(std::uint32_t) override {
                last = platform::PerfNowMs();
                ++ticks;
                if (!done) work(), done = true;
                return 1;
            }
            void Step() override { if (everyStep) everyStep(); }
            void HandleToolEvents() override {
                if (!goesOn) return;
                platform::ToolEventQueue().Drain([](const platform::ToolEvent& event) { event.call(); });
            }
        };
        // the drawing's own light: another colour for every place
        scene::GroundDrawing ground(1u << 20);
        auto* sceneLight = new scene::LightResource;
        sceneLight->tuning.testTerrainShadowing = true;
        ground.link.BeginEpoch(1);
        ground.link.Insert(sceneLight, sizeof *sceneLight);
        for (const auto kind : kSurface) InsertTile(ground, kind);
        ground.link.PacketBody().light = 7;
        ground.link.PacketBody().vertsX = ground.link.PacketBody().vertsZ = 2;
        ground.link.Publish();
        ground.Prepare();
        std::vector<std::string> packets;
        const auto run = [&](Mode mode, bool endless, bool ownLight) {
            LogDriver log;
            log.store = &store;
            cSC43DRender::StaticSetGDriver(&log);
            FakeHost host;
            host.citySize = 4096.0f;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            FakeMovers movers;
            if (mode != kOff) render->EnableMovers(movers);
            if (ownLight) {
                host.lighting->scene = &ground;
                host.lighting->revision = 7;
            }
            render->SetSceneLight(&ground);
            FakeModel::lightAt = [&](const cS3DVector3& normal, const cS3DVector3& at) { return ownLight ? ground.LightColorAt(normal, at) : cS3DVector3{0.5f, 0.6f, 0.7f}; };
            FakeModel::project = [render](float* point) { render->GetViewUtilities()->ProjectPointToViewCoordinates(point); };
            FakeViewObject under, over;
            under.draw = [](SC4DrawContext& c) { c.SetTexture(901, 0); };
            over.draw = [&](SC4DrawContext& c) {
                const float vertices[2][4] = {{77.0f}, {78.0f}};
                const std::uint32_t camera = render->GetCamera()->GetProjectionState();
                c.SetDepthOffset(2);
                CHECK(mode == kOff || render->GetCamera()->GetProjectionState() == camera);   // written to the picture's own camera
                c.SetTexture(902, 0);
                c.DrawPrims(0, 1, 2, vertices);
                c.SetDepthOffset(0);
                render->DrawViewportRectangle(cRZRect{0, 0, 10, 10}, render->ViewportClearColor(), false, true);
            };
            render->AddViewObject(&under, 3, 1);
            render->AddViewObject(&over, 5, 1);

            std::vector<FakeModel> models(120);
            const auto place = [](FakeModel& m, float x, float z) {
                m.transform.translation[0] = x;
                m.transform.translation[2] = z;
                m.transform.flags = nS3D::kTransformTranslation;
                m.worldBox.min[0] = x - 3.0f; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = z - 3.0f;
                m.worldBox.max[0] = x + 3.0f; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = z + 3.0f;
            };
            const auto lit = [](std::size_t i) { return i % 11 == 6 || i % 11 == 9; };   // of every look, for some the only one left for a pass
            const auto insert = [&](std::size_t i) {
                CHECK(render->InsertModel(&models[i]));
                auto* element = static_cast<SC43DGridElement*>(models[i].customData);
                if (element && i % 5 == 4) element->flags |= 0x100;   // the second list
                CHECK(!element || ((element->flags & 0x101) == 0x101) == lit(i));   // the third
            };
            for (std::size_t i = 0; i < models.size(); ++i) {
                FakeModel& m = models[i];
                m.id = static_cast<int>(i) + 1;
                m.properties = 0;   // outside the static view
                m.SetLook(static_cast<FakeModel::Look>(1 + i % 3));
                if (i % 6 == 5) m.SetLook(FakeModel::kKept);
                m.passes = i % 9 == 2 ? 3 : 1;
                if (endless && i == 2) m.passes = 1000;
                m.sortValue = static_cast<std::uint32_t>(i % 4);
                m.light = cS3DVector3{0.01f * static_cast<float>(i), 0.5f, 1.0f};
                m.attributes.shade[1] = 0.5f;
                if (i % 7 == 3) m.attributes.flags |= 2u;
                if (lit(i)) m.attributes.flags |= 4u;
                // every fourth stands where the one before does: equal keys; the wide ones are out of the view
                const std::size_t spot = i % 4 == 3 ? i - 1 : i;
                const float spread = spot % 3 == 0 ? 60.0f : 9.0f;
                place(m, 2048.0f + spread * (static_cast<float>(spot * 37 % 23) - 11.0f), 2048.0f + spread * (static_cast<float>(spot * 53 % 29) - 14.0f));
                if (i < 100) insert(i);
            }
            for (const std::size_t i : {0u, 1u, 2u, 7u}) {
                models[i].attributes.flags |= 0x200;
                CHECK(render->ChangeModel(&models[i], 1));
            }
            models[0].worldBox = models[1].worldBox;   // in view for sure: the draw waits at it
            models[0].transform = models[1].transform;
            CHECK(render->MoveModel(&models[0]));

            const auto change = [&] {
                for (std::size_t i = 10; i < 40; ++i) {
                    place(models[i], 2048.0f + static_cast<float>(i), 2020.0f + 2.0f * static_cast<float>(i));
                    render->MoveModel(&models[i]);
                }
                for (std::size_t i = 40; i < 60; ++i) {
                    CHECK(render->RemoveModel(&models[i]));
                    models[i].SetLook(FakeModel::kSilent);
                    models[i].texture = 0;
                }
                for (std::size_t i = 60; i < 70; ++i) models[i].texture += 3000;   // another texture behind the same records
                for (std::size_t i = 70; i < 80; ++i) reinterpret_cast<s3d::cS3DMaterial*>(models[i].records.Material(0).data())->b9 = 4;
                for (std::size_t i = 100; i < 120; ++i) insert(i);
                for (const std::size_t i : {6u, 17u, 20u}) {   // hidden and shown again, as at a save
                    CHECK(lit(i) && render->RemoveModel(&models[i]));
                    insert(i);
                }
                for (std::size_t i = 0; i < 120; ++i) {   // nothing recorded is left in the second list: its render pass counts all the same
                    const auto* element = static_cast<const SC43DGridElement*>(models[i].customData);
                    if (!element || (element->flags & 0x101) != 0x100 || (models[i].look != FakeModel::kCalls && models[i].look != FakeModel::kKept)) continue;
                    CHECK(render->RemoveModel(&models[i]));
                    models[i].SetLook(FakeModel::kPlain);
                    insert(i);
                }
            };
            std::vector<std::string> pictures;
            const auto packet = [&] {   // every value of the models in it, in its order
                std::string bytes;
                const auto put = [&](const auto& value) { bytes.append(reinterpret_cast<const char*>(&value), sizeof value); };
                const scene::MoverPicture& picture = render->Movers()->drawing.link.Current().body;
                for (std::uint32_t at : picture.order) put(at);
                for (const scene::Moving& m : picture.moving) put(m.kind), put(m.list), put(m.at), put(m.x0), put(m.z0), put(m.sortValue), put(m.box);
                const auto handle = [&](const scene::Handle& h) { put(h.index), put(h.generation); };   // the epoch counts all renderers
                const auto light = [&](const scene::TakenLight& l) { put(l.from), put(l.shadow), put(l.color), put(l.box); };
                for (const scene::Mover& m : picture.movers) {
                    handle(m.handle), put(m.transform.changeCounter), put(m.transform.flags), put(m.transform.rotation), put(m.transform.translation), put(m.transform.scale);
                    put(m.attributes.flags), put(m.attributes.shade), put(m.largestExtent), light(m.light);
                }
                for (const scene::Sprite& s : picture.sprites) light(s.light);
                for (const scene::Handle& h : picture.kept) handle(h);
                return bytes;
            };
            const auto draw = [&] {
                log.log.clear();
                render->Draw();
                pictures.push_back(log.log);
                if (mode == kOn || mode == kParts) packets.push_back(packet());
            };
            ChangeTick tick;
            tick.work = change;
            draw();
            const auto keptDraws = [&] {
                int draws = 0;
                for (const FakeModel& m : models) draws += m.look == FakeModel::kKept ? m.draws : 0;
                return draws;
            };
            const int first = keptDraws();
            if (mode == kThreaded) {
                platform::CityStartWorker(platform::SimThreadMode::Normal, &tick);
                render->SetFreeDraw(true);
                draw();
                CHECK(!render->movingStats.open && LetTheOwner([&] { return tick.done.load(); }));
                draw();
                render->SetFreeDraw(false);
            } else {
                draw();
                if (mode == kOn && ownLight) {   // the unchanged ones are drawn from what is kept
                    CHECK(first > 0 && keptDraws() == first && render->movingStats.kept > 0 && render->movingStats.written == 0);
                }
                change();
                control->SetViewTargetVelocity({40.0f, 0.0f, 0.0f});   // a follow: the view has a row where the simulation has its own thread, and nowhere else
                draw();
                if (mode != kOff) CHECK((render->Movers()->drawing.link.Current().body.ViewRow() != nullptr) == platform::CitySimBeside());
                if (mode == kOn && ownLight) CHECK(keptDraws() > first && render->movingStats.written > 0);
                if (mode == kOn) {   // the three lists against DrawDynamicView's own (SC4_SCENECHECK)
                    cSC43DRender::sceneCheck = true;
                    render->Draw();
                    cSC43DRender::sceneCheck = false;
                    CHECK(render->movingStats.differences == 0 && !render->Movers()->drawing.lists[2].empty());
                }
            }
            control->SetViewTargetPosition(cS3DVector3{2060.0f, 0.0f, 2040.0f});   // a small move: they are laid out for the new view
            control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
            draw();
            CHECK((render->movingStats.kept > 0) == (ownLight && mode != kOff));
            // with the drawing's own light the manager is not asked, until its light is another one
            CHECK((host.lighting->asked == 0) == (ownLight && mode != kOff) && (render->movingStats.lit > 0) == (ownLight && mode != kOff));
            if (ownLight) host.lighting->revision = 8;
            // the camera moves: things at the edge it uncovers
            control->SetViewTargetPosition(cS3DVector3{2300.0f, 0.0f, 2200.0f});
            control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
            render->SetCameraControl(nullptr);
            render->SetCameraControl(control);
            draw();
            CHECK(host.lighting->asked > 0);
            if (mode != kOff) {
                CHECK(render->Movers()->Count() == 100 && render->movingStats.models > 0 && render->movingStats.recorded > 0);
                CHECK(render->Movers()->drawing.link.Resets() == 0 && movers.out > 0);
                // the city goes: its copies are freed at once and nothing of it is drawn again
                cRZMessage2Standard shutdown;
                shutdown.SetType(0x26d31ec2);
                render->DoMessage(&shutdown);
                CHECK(movers.out == 0 && render->Movers()->Count() == 0 && render->Movers()->drawing.link.Current().body.moving.empty());
                render->Draw();   // the models that are still there join again
                CHECK(render->Movers()->Count() == 100 && movers.out > 0);
            }
            CHECK(mode == kThreaded || render->DrawnNear(320, 240).empty());   // no automaton has a row there
            if (mode == kThreaded) {
                {   // an advisor's head painted without the city leaves the city's camera alone; the drawing gets its state back
                    cS3DVector3 before{}, after{};
                    control->Camera()->SetPosition(cS3DVector3{1.0f, 2.0f, 3.0f});   // a place that an update leaves
                    control->Camera()->GetPosition(before);
                    render->Set2DCameraView();
                    const auto borrow = [&] {
                        render->BorrowRenderSystem();
                        render->GetDrawContext()->SetCamera(nullptr);
                        CHECK(render->ReturnRenderSystem() && render->CameraView() == 1 && render->GetDrawContext()->Camera());
                        control->Camera()->GetPosition(after);
                    };
                    {
                        const WithoutCity window;
                        CHECK(!platform::OwnsCityLock());
                        borrow();
                    }
                    CHECK(after.x == before.x && after.y == before.y && after.z == before.z);
                    borrow();   // with it, as the original
                    CHECK(after.x != before.x);
                    render->Set3DCameraView();
                }
                // a picture without the city is the last one again, whatever the simulation changed since
                {
                    const WithoutCity loop;
                    std::optional<platform::CityExclusive> whole;   // from the work for a picture with the city to that picture's end
                    const auto take = [&] { if (!whole) whole.emplace(platform::CityName("script")); };
                    const auto frame = [&](bool wants) {   // true: it had the city, by `take` or as nothing that is kept will do
                        if (wants) take();
                        CHECK(platform::OwnsCityLock() == wants);
                        const std::uint64_t takes = platform::CityLockData().mainTakes;
                        render->SetFreeDraw(true);
                        log.log.clear();
                        render->Draw();
                        render->SetFreeDraw(false);
                        whole.reset();
                        CHECK(!platform::OwnsCityLock());
                        return wants || platform::CityLockData().mainTakes != takes;
                    };
                    const auto shown = [&] {   // the calls behind the setting up, which another state may make shorter
                        const std::size_t at = log.log.find("texture 901");
                        if (at == std::string::npos) return std::string();
                        std::string calls = log.log.substr(at);
                        const std::size_t line = calls.find('\n') + 1;   // the camera's matrix, when it is not loaded before that already
                        if (calls.compare(line, 7, "matrix ") == 0) calls.erase(line, calls.find('\n', line) + 1 - line);
                        return calls;
                    };
                    render->SetBackingStoreEnabled(true);
                    // the simulation thread publishes the next picture: the same calls as that of one with the city, and none while the last one waits
                    over.draw = [&](SC4DrawContext& c) {   // with the flat camera and back, as the dispatch arrows
                        const float vertices[2][4] = {{77.0f}, {78.0f}};
                        c.SetTexture(902, 0);
                        CHECK((c.Renderer() != nullptr) == platform::OnMainThread());
                        c.Renderer() ? c.Renderer()->Set2DCameraView() : render->SetStepCameraView(c, true);
                        c.DrawPrims(0, 1, 2, vertices);
                        c.Renderer() ? c.Renderer()->Set3DCameraView() : render->SetStepCameraView(c, false);
                        c.DrawPrims(0, 1, 2, vertices);
                    };
                    const auto step = [&](std::function<void()> work) {
                        tick.work = std::move(work);
                        tick.done = false;
                        platform::citylock::Wake(platform::CityLockData());
                        for (int i = 0; i < 5000 && !tick.done; ++i) {
                            if (g_besideStep) g_besideStep();
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                        CHECK(tick.done);
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    };
                    if (ownLight) {   // the simulation thread goes by the light that was sent, not by the one that the drawing has
                        host.lighting->revision = ground.sentLight = 7;
                        render->SetSceneLight(&ground);
                    }
                    {   // where the drawing of what moves is switched off no step's picture can be the first after a load (else: KeptPictures)
                        const platform::CityExclusive load("load");
                        host.settings.dynamicView = false;
                        CHECK(!render->AwaitStep(ground) && !render->AwaitsStep());
                        host.settings.dynamicView = true;
                    }
                    // A kept picture names its textures by number, and the queue frees none that it may name (platform/PictureCount.h):
                    // the renderer says which picture is kept. The app begins one where it copies the ground.
                    const auto& counts = platform::Pictures();
                    const auto keptIsLast = [&] { return counts.taken == counts.begun; };
                    platform::PictureBegins();
                    CHECK(frame(true) && keptIsLast());
                    const std::string before = shown();
                    const int asked = host.lighting->asked;
                    int published = 0;
                    const auto publish = [&] {
                        for (int i = 0; i < 2; ++i) {
                            if (!render->StepContext()) continue;
                            platform::PictureBegins();
                            render->PublishPicture();
                            ++published;
                        }
                    };
                    step([&] {
                        for (std::size_t i = 10; i < 30; ++i) place(models[i], 2300.0f + static_cast<float>(i), 2200.0f), render->MoveModel(&models[i]);
                        publish();
                    });
                    CHECK((host.lighting->asked == asked) == ownLight);
                    CHECK(published == 1 && !frame(false) && shown() == before);   // not taken yet
                    CHECK(counts.taken + 1 == counts.begun);
                    CHECK(render->TakesStep() && !frame(false) && keptIsLast());
                    const std::string stepped = shown();
                    CHECK(stepped != before && frame(true) && shown() == stepped);
                    const int walks = host.walksFinished;   // the model maker's, before each picture with the city and no other
                    CHECK(!frame(false) && host.walksFinished == walks && frame(true) && host.walksFinished > walks);
                    host.terrainReady = false;
                    platform::PictureBegins();
                    CHECK(frame(true) && keptIsLast() && shown() == stepped && !render->PictureKept());   // no whole copy of the terrain: it draws with the city, and so does the next
                    host.terrainReady = true;
                    // The motion log: which packets were taken, and every automaton that was drawn from them, once a picture.
                    sc4::MotionLog& motion = sc4::motionLog;
                    std::vector<FakeCar> cars(models.size());
                    const auto drawnNow = [&] {   // the models of the last picture, by the walk over its packet
                        scene::MoverDrawing& drawing = render->Movers()->drawing;
                        drawing.Walk();
                        std::size_t count = 0;
                        for (const auto& list : drawing.lists)
                            for (const auto& entry : list) count += entry.model->kind != scene::Moving::Kind::Nothing;
                        return count;
                    };
                    const auto tickAndPublish = [&] {
                        scene::movingTicks = {scene::movingTicks.count + 1, platform::PerfNowMs()};
                        publish();
                    };
                    motion.Start(5, 1000);
                    CHECK(!frame(false) && motion.Pictures() == 0);   // its packet was taken before
                    step([&] {
                        for (std::size_t i = 0; i < models.size(); ++i)
                            if (i % 5 != 0) cars[i].model = &models[i], models[i].owner = &cars[i];
                        tickAndPublish();
                    });
                    CHECK(motion.Packets() == 0 && render->TakesStep() && !frame(false) && motion.Packets() == 1 && motion.Pictures() == 1);
                    CHECK(shown() == stepped);   // nothing is drawn otherwise
                    CHECK(!frame(false) && motion.Packets() == 1 && motion.Pictures() == 2);
                    const std::size_t inView = drawnNow();
                    step(publish);   // no tick: for the view alone
                    CHECK(render->TakesStep() && !frame(false) && motion.Packets() == 2);
                    // More waits than the stream holds: calls written down then come back unread, and the next step must not go by them.
                    auto& link = render->Movers()->drawing.link;
                    step([&] {
                        for (const std::size_t bytes : {1u, 9u << 20}) {   // one that is taken and not read yet, and one too many
                            auto* resource = new scene::MoverResource;
                            resource->passes.emplace_back();
                            link.Insert(resource, bytes);
                        }
                        for (std::size_t i = 5; i < models.size(); i += 6) models[i].texture += 1000;
                        models[8].SetLook(FakeModel::kSilent);
                        cars.back().copy = &models[10];
                        tickAndPublish();
                    });
                    CHECK(link.Lost() && !render->TakesStep() && !frame(false) && shown() == stepped);
                    step(publish);
                    CHECK(!link.Lost() && render->TakesStep() && !frame(false));
                    const std::string recovered = shown();
                    CHECK(recovered != stepped && frame(true) && shown() == recovered);
                    CHECK(motion.Packets() == 5 && motion.Pictures() == 5 && motion.Things() > 50 && !motion.Full());   // the one left out, the next, the main thread's own
                    CheckMotionFile(motion, inView, cars, models[8], models[10]);
                    motion.Stop();
                    CHECK(!motion.On() && motion.Packets() == 0);
                    {   // between two steps: pictures without a new packet move the cars that are on their way, and stand when they are there
                        cars.back().copy = nullptr;
                        FakeModel *car = nullptr, *walker = nullptr;
                        for (std::size_t i = 10; i < 30; ++i) {   // those in view
                            if (i % 5 == 0 || !models[i].customData) continue;
                            if (models[i].look == FakeModel::kPlain && models[i].attributes.flags == 0) car = &models[i];
                            if (models[i].look == FakeModel::kSprite && models[i].attributes.flags == 0) walker = &models[i];
                        }
                        CHECK(car && walker);
                        const auto drive = [&](float metres) {
                            for (FakeModel* m : {car, walker}) place(*m, m->transform.translation[0] + metres, m->transform.translation[2]), render->MoveModel(m);
                        };
                        const auto edge = [&](const FakeModel& m) {   // the driver's place of its models (a log line has it), and whether it is what the packet has
                            const scene::MoverDrawing& drawing = render->Movers()->drawing;
                            const scene::MoverPicture& in = drawing.link.Current().body;
                            for (const scene::Moving& moving : in.moving) {
                                if (moving.row == 0 || in.places[moving.row - 1].type != static_cast<std::uint32_t>(m.id)) continue;
                                const scene::MovingShift* shift = drawing.ShiftOf(moving);
                                return shift ? shift->to[0] : in.places[moving.row - 1].place[0];
                            }
                            return -1.0f;
                        };
                        step([&] { drive(1.0f), tickAndPublish(); });
                        CHECK(render->TakesStep() && !frame(false));
                        while (render->Movers()->drawing.fraction < 1.0f) {
                            CHECK(!frame(false));
                            std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        }
                        CHECK(!frame(false));
                        const std::string stood = shown();
                        const float from[2] = {edge(*car), edge(*walker)};
                        motion.Start(5, 1000);
                        step([&] { drive(8.0f), tickAndPublish(); });
                        CHECK(render->TakesStep() && !frame(false));   // they had arrived and waited: they go on by the time since the picture before
                        const float gone = edge(*car) - from[0];
                        CHECK(gone > 0.1f && gone < 7.9f && std::fabs(edge(*walker) - from[1] - gone) < 1e-2f);
                        std::map<std::uint32_t, float> moves = DrawnMoves(motion);   // what the graphics card was handed
                        CHECK(moves.size() > 2 && std::erase_if(moves, [&](const auto& m) { return std::fabs(m.second + 8.0f - gone) < 1e-2f; }) == 2);
                        CHECK(!moves.contains(static_cast<std::uint32_t>(car->id)) && !moves.contains(static_cast<std::uint32_t>(walker->id)));
                        motion.Stop();
                        std::set<std::string> on;
                        float was = edge(*car);
                        bool turned = false;
                        while (render->Movers()->drawing.fraction < 1.0f) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(3));
                            CHECK(!frame(false) && edge(*car) > was && std::fabs(edge(*car) - from[0] - (edge(*walker) - from[1])) < 1e-2f);
                            was = edge(*car);
                            on.insert(shown());
                            if (!std::exchange(turned, true)) {   // a packet for the view alone in the middle: nothing starts again
                                step(publish);
                                CHECK(render->TakesStep());
                            }
                        }
                        CHECK(on.size() >= 4 && was == car->transform.translation[0] && !on.contains(stood));   // each picture was another one
                        const std::string there = shown();
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        CHECK(!frame(false) && shown() == there);   // and no more
                        CHECK(frame(true) && shown() == there);     // what the city itself shows
                        {   // A click hits what the player sees (platform::ToolEvent::drawn).
                            using Models = std::vector<s3d::cIS3DModelInstance*>;
                            float(&heading)[3] = cars[static_cast<std::size_t>(car - models.data())].heading;
                            FakeModel& still = models[10];   // no automaton's
                            const cS3DTransform stood = still.transform;
                            still.owner = &g_building;
                            const auto click = [&](const FakeModel& m, float back) {   // on where it was so far back
                                float at[3] = {m.transform.translation[0] - back, m.transform.translation[1], m.transform.translation[2]};
                                render->GetViewUtilities()->ProjectPointToViewportCoordinates2D(at);
                                platform::ToolEvent event{.x = static_cast<int>(std::lround(at[0])), .y = static_cast<int>(std::lround(at[1]))};
                                event.drawn = render->DrawnNear(event.x, event.y);
                                return event;
                            };
                            const auto hits = [&](const std::vector<platform::ToolEvent>& events, std::function<void()> first = {}) {   // by the simulation thread, after `first`
                                Models out;
                                for (const platform::ToolEvent& event : events) platform::ToolEventQueue().Push(event);
                                step([&] {
                                    if (first) first();
                                    platform::ToolEventQueue().Drain([&](const platform::ToolEvent& event) {
                                        s3d::cIS3DModelInstance*& hit = out.emplace_back();
                                        if (render->Pick(event.x, event.y, nullptr, hit)) hit->Release();
                                    });
                                });
                                return out;
                            };
                            const auto shows = [&](float metres) {
                                step([&] { drive(metres), tickAndPublish(); });
                                CHECK(render->TakesStep() && !frame(false));
                            };
                            heading[0] = 1.0f;
                            shows(0.0f);
                            shows(20.0f);   // drawn 20 m back
                            platform::ToolEvent seen = click(*car, 20.0f), newest = click(*car, 0.0f), plain = seen, sprite = click(*walker, 20.0f);
                            CHECK(!seen.drawn.empty() && seen.drawn.size() <= scene::MoverDrawing::kDrawnNear && !newest.drawn.empty());
                            plain.drawn.clear();
                            car->radius = 4.0f;
                            CHECK((hits({seen, newest, plain}) == Models{car, nullptr, nullptr}));
                            const cS3DVector3 straight = car->pickDirection;
                            // It turns: so does the ray. And the press waits while it drives on, out of the quadrants there and back into them.
                            CHECK((hits({seen}, [&] { heading[0] = 0.8f, heading[2] = 0.6f; }) == Models{car}));
                            CHECK(std::fabs(car->pickDirection.x - (0.8f * straight.x - 0.6f * straight.z)) < 1e-3f && std::fabs(car->pickDirection.z - (0.6f * straight.x + 0.8f * straight.z)) < 1e-3f);
                            CHECK((hits({seen}, [&] { heading[0] = 1.0f, heading[2] = 0.0f, drive(60.0f), publish(), drive(60.0f), publish(); }) == Models{car}));
                            // What stands is hit where it is, in front of the car and behind it.
                            still.radius = 4.0f;
                            const auto stands = [&](float nearer) {
                                const float length = std::hypot(straight.x, straight.y, straight.z), by = nearer / length;
                                still.transform.translation[1] = seen.drawn[0].place[1] - by * straight.y;
                                const float x = car->transform.translation[0] - 140.0f - by * straight.x, z = car->transform.translation[2] - by * straight.z;
                                return hits({seen, plain}, [&] { place(still, x, z), render->MoveModel(&still); });
                            };
                            CHECK((stands(10.0f) == Models{&still, &still} && still.pickDirection.x == straight.x && still.pickDirection.z == straight.z));
                            CHECK((stands(-10.0f) == Models{car, &still}));
                            // One that a turn has made old is still the click's until it goes; without an owner it has gone, though the grid has it.
                            CHECK((hits({plain}, [&] { host.old = &still; }) == Models{&still}));
                            CHECK((hits({plain}, [&] { still.owner = nullptr; }) == Models{nullptr}));
                            still.owner = &g_building, host.old = nullptr;
                            // It went away meanwhile.
                            CHECK((hits({seen}, [&] { render->RemoveModel(car); }) == Models{&still}));
                            // A sprite is where its last look has it.
                            car->radius = still.radius = 0.0f, walker->radius = 4.0f, walker->behind = -30.0f;
                            CHECK((hits({sprite}, [&] { CHECK(render->InsertModel(car)); }) == Models{walker}));
                            walker->radius = walker->behind = 0.0f;
                            {   // Another leaves after the last picture, and the car's entry, the last now, takes its place: a late click finds it all the same.
                                car->radius = 4.0f;
                                shows(-140.0f), shows(0.0f), shows(20.0f);
                                const auto entry = [](const FakeModel& m) { return static_cast<const SC43DGridElement*>(m.customData)->mover; };
                                FakeModel& leaves = models[12];
                                CHECK((hits({click(*car, 20.0f)}, [&] {
                                    drive(60.0f), publish(), drive(60.0f), publish();
                                    const std::uint32_t place = entry(leaves);
                                    CHECK(place != 0 && entry(*car) == render->Movers()->Count());
                                    render->RemoveModel(&leaves);
                                    CHECK(entry(*car) == place);
                                }) == Models{car}));
                                step([&] { CHECK(render->InsertModel(&leaves)); });
                                car->radius = 0.0f;
                            }
                            still.transform = stood, still.owner = nullptr;
                            step([&] { place(still, stood.translation[0], stood.translation[2]), render->MoveModel(&still), heading[0] = 0.0f; });
                            shows(-140.0f);
                        }
                        {   // While a turn's old models go, one that counts as moving is not in the picture, though it stands in the grid.
                            const auto withOld = [&](FakeModel* old) {
                                step([&] { host.old = old, publish(), host.old = nullptr; });
                                CHECK(render->TakesStep() && !frame(false));
                                return drawnNow();
                            };
                            const std::size_t all = withOld(nullptr);
                            CHECK(withOld(car) == all - 1 && car->customData && withOld(nullptr) == all);
                        }
                        {   // What is written down as calls goes with its car: its own draw in each pass, its outline, an effect on it. Nothing else does.
                            const auto usual = over.draw;
                            FakeModel &outlined = models[2], &kept = models[11], &next = models[23], &sprite = models[22];   // the last two are drawn right after a pass of `kept` and of `outlined`: that one's shift is over
                            const auto& mark = cars[2].mark;
                            over.draw = [&](SC4DrawContext& c) {
                                const float vertices[2][4] = {{77.0f}, {78.0f}};
                                scene::MovingRide ride;
                                ride.number = mark.number;
                                ride.ticks = scene::movingTicks.count;
                                for (int i = 0; i < 3; ++i) ride.place[i] = ride.anchor[i] = outlined.transform.translation[i];
                                ride.anchor[1] += 2.0f;
                                c.ResetModelViewTransform();
                                c.Ride(ride);
                                c.SetTexture(903, 0);
                                c.DrawPrims(0, 1, 2, vertices);
                                c.EndRide(ride);
                                c.SetTexture(904, 0);
                                c.DrawPrims(0, 1, 2, vertices);
                            };
                            using Places = std::map<int, std::array<float, 3>>;
                            const auto drawnAt = [&] {   // by texture: the place in the matrix that it is drawn with
                                Places out;
                                std::istringstream lines(log.log);
                                std::array<float, 3> now{};
                                for (std::string line; std::getline(lines, line);) {
                                    std::istringstream words(line);
                                    std::string name;
                                    words >> name;
                                    std::vector<float> values{std::istream_iterator<float>(words), {}};
                                    if (name == "matrix") now = {values[12], values[13], values[14]};
                                    if (name == "texture") out[static_cast<int>(values[0])] = now;
                                }
                                return out;
                            };
                            const auto go = [&](float metres) {
                                for (FakeModel* m : {&outlined, &kept, &next, &sprite, car}) place(*m, m->transform.translation[0] + metres, m->transform.translation[2]), render->MoveModel(m);
                                tickAndPublish();
                            };
                            const auto there = [&] {
                                while (render->Movers()->drawing.fraction < 1.0f) {
                                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                    CHECK(!frame(false));
                                }
                            };
                            place(next, kept.transform.translation[0] - 0.25f, kept.transform.translation[2] - 0.25f);
                            place(sprite, outlined.transform.translation[0] - 0.25f, outlined.transform.translation[2] - 0.25f);
                            step([&] { go(1.0f); });
                            CHECK(render->TakesStep() && !frame(false));
                            there();
                            {
                                scene::MoverDrawing& drawing = render->Movers()->drawing;
                                const scene::MoverPicture& in = drawing.link.Current().body;
                                const auto is = [&](const scene::MoverDrawing::Entry& e, const FakeModel& m) { return e.model->row != 0 && in.places[e.model->row - 1].type == static_cast<std::uint32_t>(m.id); };
                                drawing.Walk();
                                const auto& list = drawing.lists[0];
                                for (const auto& [first, second] : {std::pair{&kept, &next}, std::pair{&outlined, &sprite}}) {
                                    const auto at = std::find_if(list.begin(), list.end(), [&](const auto& e) { return is(e, *first); });
                                    CHECK(at != list.end() && at + 1 != list.end() && is(at[1], *second));
                                }
                            }
                            step([&] { go(8.0f); });
                            motion.Start(5, 1000);
                            CHECK(render->TakesStep() && !frame(false));
                            std::map<std::uint32_t, float> moves = DrawnMoves(motion);   // the log has the effect's anchor: moved as the car's model
                            CHECK(moves.contains(0) && moves[0] < -7.0f && std::fabs(moves[0] - moves[static_cast<std::uint32_t>(car->id)]) < 0.05f);
                            motion.Stop();
                            std::vector<Places> on;
                            while (render->Movers()->drawing.fraction < 1.0f) {
                                on.push_back(drawnAt());
                                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                                CHECK(!frame(false));
                            }
                            const Places end = drawnAt();
                            const int own = 10000 + outlined.id * 20, outline = 50000 + outlined.id * 20, keeps = 30000 + static_cast<int>(kept.texture) * 20, keepsNext = 30000 + static_cast<int>(next.texture) * 20;
                            const auto ofCar = [&](int texture) { return texture == static_cast<int>(car->texture) || (texture >= keepsNext && texture < keepsNext + 20) || (texture >= own && texture < own + 20) || (texture >= outline && texture < outline + 20) || (texture >= keeps && texture < keeps + 20) || texture == 903; };
                            const auto away = [&](const Places& at, int texture) {   // from where it stands in the end
                                float d[3];
                                for (int i = 0; i < 3; ++i) d[i] = at.at(texture)[static_cast<std::size_t>(i)] - end.at(texture)[static_cast<std::size_t>(i)];
                                return std::array<float, 3>{d[0], d[1], d[2]};
                            };
                            int moving = 0, standing = 0;
                            CHECK(on.size() > 3 && std::count_if(end.begin(), end.end(), [&](const auto& t) { return ofCar(t.first); }) >= 6);
                            for (const Places& at : on) {
                                const std::array<float, 3> effect = away(at, 903);
                                CHECK(std::hypot(effect[0], effect[1], effect[2]) < 8.05f);
                                for (const auto& [texture, unused] : end) {
                                    const std::array<float, 3> d = away(at, texture);
                                    const std::array<float, 3> goes = ofCar(texture) ? effect : std::array<float, 3>{};
                                    CHECK(std::hypot(d[0] - goes[0], d[1] - goes[1], d[2] - goes[2]) < (ofCar(texture) ? 0.05f : 1e-6f));
                                    ++(ofCar(texture) ? moving : standing);
                                }
                            }
                            CHECK(moving > 0 && standing > 0 && std::hypot(away(on.front(), 903)[0], away(on.front(), 903)[1], away(on.front(), 903)[2]) > 7.0f);
                            over.draw = usual;
                        }
                        // The driven car has no delay.
                        cars[static_cast<std::size_t>(car - models.data())].flags = scene::MovingPlace::kDriven;
                        step([&] { drive(-8.0f), tickAndPublish(); });
                        CHECK(render->TakesStep() && !frame(false) && edge(*car) == car->transform.translation[0] && edge(*walker) != walker->transform.translation[0]);
                        // One that has just left the view is lit: it is drawn on its way out. So is one as far out as the longest way
                        // may bring it, 64 m: three quadrants of 32 m, begun ones counted. Further out none is.
                        step([&] {
                            std::size_t n = 0;
                            for (std::size_t i = 60; i < 100; ++i)
                                if (models[i].owner && models[i].customData) place(models[i], 2900.0f + 28.0f * static_cast<float>(n++), 2200.0f), render->MoveModel(&models[i]);
                            tickAndPublish();
                        });
                        CHECK(render->TakesStep() && !frame(false));
                        const scene::MoverPicture& in = render->Movers()->drawing.link.Current().body;
                        constexpr int kFurther = 3;
                        int near = 0, second = 0, far = 0, wrong = 0;
                        for (const scene::Moving& m : in.moving) {
                            const auto* element = m.kind == scene::Moving::Kind::Plain && m.row != 0 ? cars[in.places[m.row - 1].type - 1].model->customData : nullptr;
                            if (!element || (in.movers[m.at].attributes.flags & 4u) != 0) continue;
                            const auto& e = *static_cast<const SC43DGridElement*>(element);
                            const auto within = [&](int by) { return e.x0 <= in.madeX1 + by && e.x1 >= in.madeX0 - by && e.z0 <= in.madeZ1 + by && e.z1 >= in.madeZ0 - by; };
                            const bool isLit = in.movers[m.at].light.from != scene::TakenLight::From::Global;
                            near += !within(0) && within(1), second += !within(1) && within(2), far += !within(kFurther), wrong += isLit != within(kFurther);
                        }
                        CHECK(near > 0 && second > 0 && far > 0 && wrong == 0 && in.pitch == 32.0f);
                    }
                    for (FakeModel& m : models) m.owner = nullptr;
                    published = 1;
                    // ... and the city closes before it is taken
                    step(publish);
                    CHECK(published == 2 && render->TakesStep() && !frame(false));
                    step(publish);
                    {
                        const platform::CityExclusive leave("leave");
                        cRZMessage2Standard shutdown;
                        shutdown.SetType(0x26d31ec2);
                        render->DoMessage(&shutdown);
                        CHECK(published == 3 && !render->TakesStep() && movers.out == 0 && !render->StepContext());
                        CHECK(counts.taken == platform::PictureCounts::kNone);   // the city's go: nothing is kept
                        CHECK(!render->PictureKept());
                    }
                    const std::uint64_t kept = render->movingStats.again;
                    const auto shake = render->StartScreenShake(20.0f, 1000.0f);
                    CHECK(frame(true));
                    const std::string picture = shown();
                    tick.work = [&] {
                        for (std::size_t i = 0; i < 40; ++i) render->RemoveModel(&models[i]);
                    };
                    CHECK(!frame(false) && !picture.empty() && shown() == picture);
                    tick.done = false;
                    platform::citylock::Wake(platform::CityLockData());
                    for (int i = 0; i < 5000 && !tick.done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    CHECK(tick.done && !frame(false) && shown() == picture && render->movingStats.again == kept + 2);
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    CHECK(frame(true) && shown() != picture);
                    // a step brings the static view's changes, and the pictures without the city draw them
                    step([] {});
                    take();
                    render->StopScreenShake(shake);
                    host.lighting->revision = ground.sentLight = 7;
                    render->SetSceneLight(&ground);   // it went with the city
                    std::vector<FakeModel> built(12);
                    const auto build = [&](std::size_t i) {
                        built[i].id = 700 + static_cast<int>(i);
                        built[i].properties = 2;
                        built[i].SetLook(i % 3 == 0 ? FakeModel::kPlain : i % 3 == 1 ? FakeModel::kCalls : FakeModel::kKept);
                        place(built[i], 2280.0f + 4.0f * static_cast<float>(i), 2205.0f);
                        CHECK(render->InsertModel(&built[i]));
                    };
                    for (std::size_t i = 0; i < 6; ++i) build(i);
                    render->ForceFullRedraw();
                    CHECK(frame(true) && frame(true));
                    const auto go = [&](int count) {   // steps, and pictures without the city
                        std::string all;
                        for (int i = 0; i < count; ++i) {
                            step(publish);
                            CHECK(render->TakesStep() && !frame(false));
                            all += log.log;
                        }
                        return all;
                    };
                    const auto drawnTimes = [&](const std::string& text, std::size_t i) {
                        const FakeModel& m = built[i];
                        const std::uint32_t texture = m.look == FakeModel::kPlain ? m.texture : m.look == FakeModel::kCalls ? 10000u + static_cast<std::uint32_t>(m.id) * 20 : 30000 + m.texture * 20;
                        const std::string call = "texture " + std::to_string(texture) + "\n";
                        int times = 0;
                        for (std::size_t at = text.find(call); at != std::string::npos; at = text.find(call, at + 1)) ++times;
                        return times;
                    };
                    const auto staticPart = [&] {   // from its first texture (the camera may be loaded before that already) to its last draw
                        const std::size_t from = log.log.find("texture "), to = log.log.find("texture 901");
                        const std::string part = from < to ? log.log.substr(from, to - from) : std::string();
                        return part.substr(0, part.rfind("draw"));
                    };
                    host.settings.dirtyMaxAge = 2;
                    const int settled = host.settings.dirtyMaxAge + 3;
                    const std::string quiet = go(settled);
                    for (std::size_t i = 0; i < 6; ++i) CHECK(drawnTimes(quiet, i) == 0);   // nothing of them is drawn anew
                    // one goes, its successors come; one that came goes before its turn to be drawn, and its number is another's
                    step([&] {
                        CHECK(render->RemoveModel(&built[1]));
                        build(6), build(7), build(8), build(9);
                        publish();
                    });
                    CHECK(render->TakesStep() && !frame(false) && render->PictureKept());
                    std::string all = log.log;
                    std::uint32_t number = 0;
                    step([&] {
                        number = static_cast<SC43DGridElement*>(built[7].customData)->thing;
                        CHECK(number != 0 && render->RemoveModel(&built[7]));
                        publish();
                    });
                    CHECK(render->TakesStep() && !frame(false));
                    all += log.log;
                    step([&] {
                        build(10);
                        publish();
                        CHECK(static_cast<SC43DGridElement*>(built[10].customData)->thing == number);
                    });
                    CHECK(render->TakesStep() && !frame(false));
                    all += log.log + go(settled);
                    CHECK(drawnTimes(all, 1) == 0 && drawnTimes(all, 7) == 0);
                    for (const std::size_t i : {6u, 8u, 9u, 10u}) CHECK(drawnTimes(all, i) > 0);
                    // The city moves the view and no picture with it follows: the next step's picture is of the new view, all of it, and the drawing's
                    // own view goes there with it.
                    {
                        const s3d::cS3DCamera old = *control->Camera();
                        const cS3DVector3 target = control->ViewTarget();
                        const auto put = [&](const cS3DVector3& to) {
                            const platform::CityExclusive moves("script");
                            control->SetViewTargetPosition(to);
                            render->GetViewUtilities()->UpdateCameraPosition(control);
                        };
                        put({target.x + 90.0f, target.y, target.z - 40.0f});
                        go(1);
                        const scene::MoverPicture& body = render->Movers()->drawing.link.Current().body;
                        const s3d::cS3DCamera& now = *control->Camera();
                        CHECK(body.at[0] == control->LevelOffset().x && body.at[1] == control->LevelOffset().y);
                        CHECK(std::memcmp(&body.view.transform, &now.ViewXform(), offsetof(cS3DTransform, changeCounter)) == 0);
                        cS3DVector3 before, after;
                        const cS3DVector3 spot{2300.0f, 20.0f, 2210.0f};
                        CHECK(old.Project(spot, before) && now.Project(spot, after) && std::fabs(before.x - after.x) > 5.0f);
                        float matrix[16];
                        for (int i = 0; i < 16; ++i) matrix[i] = now.ProjectionMatrix()[(i % 4) * 4 + i / 4];
                        CHECK(render->GetCamera() != control->Camera() && render->GetCameraControl()->ViewTarget().x == control->ViewTarget().x);
                        LogDriver wanted;
                        wanted.LoadMatrix(matrix);
                        CHECK(log.log.find(wanted.log) != std::string::npos);
                        put(target);
                        go(1);
                        // The drawing scrolls its own view without the city: the store's shift, the uncovered strips and the whole of a far
                        // jump are those of a picture with it, and the city's camera is there with its next step.
                        struct CameraHost final : sc4::ICameraControlHost {
                            cSC43DRender* render;
                            explicit CameraHost(cSC43DRender* of) : render(of) {}
                            cIGZMessageServer2* MessageServer() override { return nullptr; }
                            cIGZMessage2Standard* CreateMessage() override { return nullptr; }
                            bool HasViewUtilities() override { return true; }
                            void UpdateViewUtilities(sc4::cSC4CameraControl* moved) override { render->ViewUtilitiesOf(moved)->UpdateCameraPosition(moved); }
                            void GetCityCornerPosition(int corner, cS3DVector3& out) override { render->GetViewUtilities()->GetCityCornerPosition(corner, &out.x); }
                            bool PickTerrain(const cS3DVector3&, const cS3DVector3&, cS3DVector3&) override { return false; }
                        } cameraHost(render);
                        sc4::ICameraControlHost* const hostBefore = sc4::CameraControlHost();
                        sc4::SetCameraControlHost(&cameraHost);
                        const auto same = [](const cS3DVector3& a, const cS3DVector3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
                        const auto back = [&] {
                            put(target);
                            CHECK(frame(true));
                            step(publish);
                            CHECK(render->TakesStep() && !frame(false));
                        };
                        std::vector<FakeModel> wide(200);   // all over the view
                        {
                            const platform::CityExclusive builds("script");
                            for (std::size_t i = 0; i < wide.size(); ++i) {
                                wide[i].id = 800;
                                wide[i].texture = 5000 + static_cast<std::uint32_t>(i);
                                wide[i].properties = 2;
                                wide[i].SetLook(FakeModel::kPlain);
                                place(wide[i], target.x + 90.0f * (static_cast<float>(i % 20) - 9.5f), target.z + 180.0f * (static_cast<float>(i / 20) - 4.5f));
                                CHECK(render->InsertModel(&wide[i]));
                            }
                            render->ForceFullRedraw();
                        }
                        back();
                        const unsigned missing = render->Statics()->missing;
                        const auto things = [&] {   // without the moving view's camera, which another picture's packet sets
                            const std::string part = staticPart();
                            const std::size_t last = part.rfind("texture 800");
                            return part.substr(0, std::min(part.find("draw", last), part.find("texmatrix", last)));
                        };
                        std::size_t drawnAnew = 0;
                        for (int way = 0; way < 9; ++way) {
                            const unsigned moved = render->Statics()->moved;
                            CHECK(render->ScrollsFreely());
                            render->ScrollView(static_cast<float>(way) * 0.7853982f, way == 8 ? 40.0f : 1.5f);
                            const cS3DVector3 to = render->GetCameraControl()->ViewTarget();
                            CHECK(!same(to, target) && same(control->ViewTarget(), target) && render->GetCamera() != control->Camera());
                            CHECK(!frame(false) && render->PictureKept() && render->Statics()->moved == moved + (way < 8));
                            const std::string freely = things();
                            CHECK(!frame(false) && render->Statics()->moved == moved + (way < 8));   // it stands
                            step([&] { render->TakeCameraMail(); publish(); });
                            CHECK(same(control->ViewTarget(), to) && render->TakesStep() && !frame(false));
                            CHECK(render->PictureKept());
                            back();
                            put(to);
                            CHECK(frame(true));
                            CHECK(things() == freely);
                            drawnAnew += freely.size();
                            back();
                        }
                        CHECK(drawnAnew > 1000 && render->Statics()->missing == missing);
                        {   // The city changes what is outside the view, and a picture with it finds the stored static view whole, as after a save:
                            // it draws nothing of that anew, and a scroll there, before any step's picture, shows what changed.
                            const auto shows = [&] { return log.log.find("texture 900\n") != std::string::npos; };
                            take();
                            for (FakeModel& m : wide) {
                                cS3DVector3 at;
                                CHECK(control->Camera()->Project({m.worldBox.min[0], 0.0f, m.worldBox.min[2]}, at));
                                if (at.x > -80.0f && at.x < 720.0f && at.y > -80.0f && at.y < 560.0f) continue;
                                CHECK(render->RemoveModel(&m));
                                m.id = 900;
                                m.SetLook(FakeModel::kPlain);
                                CHECK(render->InsertModel(&m));
                            }
                            CHECK(frame(true) && !shows());
                            render->ScrollView(0.0f, 12.0f);
                            CHECK(!frame(false) && shows() && render->Statics()->missing == missing);
                            back();
                        }
                        // The two stall tests (OCB-P5 slice 8, section 4), with the real simulation thread, tool queue, links and pictures from
                        // copies. One side stands until the other has done its part and the waits have been read. One that waits for it never
                        // gets there: then the side goes on after 10 s, and the test fails.
                        {
                            const auto until = [](const std::function<bool()>& there) {
                                for (const double end = platform::PerfNowMs() + 10000; !there(); std::this_thread::sleep_for(std::chrono::milliseconds(1)))
                                    if (platform::PerfNowMs() > end) return false;
                                return true;
                            };
                            const auto picture = [&] { render->TakesStep(); return frame(false); };   // a step's, if there is a new one
                            const auto quiet = [] {   // since the last call: no wait for the city by any name, none for a small lock above section 4's bound
                                bool is = true;
                                for (int id = 0; id < static_cast<int>(platform::CountedLockId::Count); ++id)
                                    for (const bool mainSide : {true, false}) {
                                        const platform::LockWait wait = platform::TakeLockWait(static_cast<platform::CountedLockId>(id), mainSide);
                                        is = is && (id < static_cast<int>(platform::CountedLockId::Messages) ? wait.count == 0 : wait.longestMs <= 0.1);
                                    }
                                return is;
                            };
                            struct Seen {   // what the simulation thread's calls use: theirs too, so it is there whenever they come
                                std::atomic<int> steps{0}, sent{0}, answers{0};
                                std::atomic<bool> stands{false}, drawn{false}, wentOn{false};
                            };
                            const auto seen = std::make_shared<Seen>();
                            step([seen, render, &tick] {
                                tick.everyStep = [seen, render] {
                                    ++seen->steps;
                                    render->TakeCameraMail();
                                    render->TakeViewMail();
                                    if (render->StepContext()) ++seen->sent, render->PublishPicture();   // else the drawing has not confirmed the last one
                                };
                                tick.goesOn = true;
                            });
                            const platform::CityLockState& city = platform::CityLockData();
                            const std::uint64_t takes = city.mainTakes;
                            // 1. The simulation stands in a step, with the city: whole pictures and a scroll go on, a click waits in the tool queue.
                            // The same picture each time; that they end while it stands is the proof that none waits for it. The run before it, which does not
                            // stand, is timed beside it, for the log only.
                            std::string whole;
                            int others = 0;
                            const auto run = [&](bool stands) {   // 60 pictures, 2 ms from one to the next: the time they took
                                const double began = platform::PerfNowMs();
                                for (int i = 0; i < 60; ++i) {
                                    picture();
                                    if (!stands) whole = log.log;
                                    else others += log.log != whole || !render->PictureKept();
                                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                                }
                                return platform::PerfNowMs() - began;
                            };
                            const double freeMs = run(false);
                            platform::StallArm(platform::StallAt::Sim, [seen, until] {
                                seen->stands = true;
                                seen->wentOn = until([&] { return seen->drawn.load(); });
                            });
                            CHECK(until([&] { picture(); return seen->stands.load(); }));
                            picture(), picture();   // what was sent before is taken
                            const int ticks = tick.ticks;
                            quiet();
                            platform::ToolEvent click;
                            click.kind = platform::ToolEventKind::Call;
                            click.call = [seen] { ++seen->answers; };
                            platform::ToolEventQueue().Push(click);
                            const double stoodMs = run(true);
                            std::printf("stall sim: 60 pictures in %.0f ms as it is, in %.0f ms while it stood\n", freeMs, stoodMs);
                            CHECK(others == 0 && !whole.empty() && render->ScrollsFreely());
                            render->ScrollView(0.0f, 3.0f);
                            CHECK(!picture() && log.log != whole && tick.ticks == ticks && seen->answers == 0);
                            CHECK(quiet());
                            seen->drawn = true;
                            CHECK(until([&] { picture(); return seen->answers == 1; }) && seen->wentOn);
                            // 2. The drawing stands between taking a step's picture and confirming it: ticks and steps go on and send nothing (C1).
                            // Three more of each must come; how many come in 400 ms, and in the same time before, is for the log only.
                            constexpr double kMs = 400;
                            const auto progress = [&](const auto& meanwhile) {
                                const int tick0 = tick.ticks, step0 = seen->steps;
                                for (const double end = platform::PerfNowMs() + kMs; platform::PerfNowMs() < end; std::this_thread::sleep_for(std::chrono::milliseconds(2))) meanwhile();
                                return std::pair{tick.ticks - tick0, seen->steps - step0};
                            };
                            const auto goesOn = [&](const auto& meanwhile) {   // three more ticks and steps, however long they take (10 s: they do not come)
                                const int tick0 = tick.ticks, step0 = seen->steps;
                                return until([&] { meanwhile(); return tick.ticks - tick0 >= 3 && seen->steps - step0 >= 3; });
                            };
                            const auto goes = progress(picture);
                            bool stood = false;
                            platform::StallArm(platform::StallAt::Draw, [&] {   // on this thread, inside picture()
                                quiet();
                                const int sent0 = seen->sent;
                                const auto [ticks, steps] = progress([] {});
                                std::printf("stall draw: %d ticks and %d steps in %.0f ms while it stood, %d and %d before\n", ticks, steps, kMs, goes.first, goes.second);
                                CHECK(goesOn([] {}) && seen->sent == sent0);
                                CHECK(quiet());
                                stood = true;
                            });
                            CHECK(until([&] { picture(); return stood; }));
                            platform::StallDisarm(platform::StallAt::Draw);   // it uses what is here
                            const int sent1 = seen->sent;
                            CHECK(until([&] { picture(); return seen->sent > sent1; }));
                            {   // the city's "init done" is heard inside the load: no take of its own, the check stops a sender without the city
                                std::fflush(nullptr);
                                const pid_t child = fork();
                                if (child == 0) {
                                    cRZMessage2Standard ready;
                                    ready.SetType(0x26d31ec1);
                                    render->DoMessage(&ready);
                                    _exit(0);
                                }
                                int status = 0;
                                CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
                            }
                            {   // the player's own picture behind the city changes as the zoom is heard, in a frame without the city, while the simulation goes on
                                NoSurfaces surfaces;
                                gd::cTextureTable table(&surfaces);
                                table.Init();   // number 0 is no picture
                                gd::cTextureQueue textures(table);
                                log.textures = &textures;
                                const auto show = [&] {
                                    auto* image = new cGZBuffer();
                                    image->AddRef();
                                    CHECK(image->Init(4, 4, cGZBufferColorType{kBufferColorARGB8888, 32}) && !platform::OwnsCityLock());
                                    CHECK(render->SetBackgroundPicture(image, true) && render->GetBackgroundPicture(nullptr) == image);
                                    image->Release();
                                    return render->BackgroundTexture();
                                };
                                const std::uint32_t first = show(), second = show();
                                CHECK(first != 0 && second != 0 && first != second && textures.HasTexture(second));
                                CHECK(textures.HasTexture(first));   // the picture that is kept was begun before
                                platform::PictureBegins();
                                platform::PictureTaken(true);
                                textures.Run();
                                CHECK(!textures.IsValid(first) && textures.HasTexture(second));
                                CHECK(render->SetBackgroundPicture(static_cast<cIGZBuffer*>(nullptr), true) && render->BackgroundTexture() == 0);
                                log.textures = nullptr;
                            }
                            CHECK(city.mainTakes == takes);
                            {   // 3. The kept picture will not do any longer while the simulation stands in a step: the main thread draws on and takes nothing,
                                // and the steps after it bring a whole one, also of a paused city.
                                const int most = std::exchange(host.settings.maxZoomAll, 6);
                                const auto uses = [&](int zooms) {
                                    host.settings.maxZoomAll = zooms;
                                    cRZMessage2Standard changed;
                                    changed.SetType(0xc9f775bb);
                                    render->DoMessage(&changed);
                                };
                                const int zoom = control->Zoom(), other = zoom == 1 ? 2 : 1;
                                const auto zooms = [&](int from, int to) {
                                    control->SetZoomAndRotation(to, 0);
                                    control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                                    render->SetCameraControl(nullptr);
                                    render->SetCameraControl(control);
                                    render->DoViewZoomChange3(from, 0, to, 0);
                                };
                                struct Way { bool city; std::function<void()> lose; };   // city: in a named take, just before the step
                                const Way ways[] = {
                                    {false, [&] { uses(0); }}, {false, [&] { uses(6); }}, {false, [] { cSC43DRender::CreateBackingStore(); }},
                                    {true, [&] { zooms(zoom, other); }}, {true, [&] { zooms(other, zoom); }},
                                };
                                tick.paused = true;
                                for (const Way& way : ways) {
                                    CHECK(until([&] { picture(); return render->PictureKept(); }));
                                    seen->stands = seen->drawn = seen->wentOn = false;
                                    {
                                        const platform::CityExclusive whole("script");
                                        if (way.city) way.lose();
                                        platform::StallArm(platform::StallAt::Sim, [seen, until] {
                                            seen->stands = true;
                                            seen->wentOn = until([&] { return seen->drawn.load(); });
                                        });
                                    }
                                    CHECK(until([&] { return seen->stands.load(); }));
                                    if (!way.city) way.lose();
                                    const int stood = tick.ticks;
                                    const std::uint64_t took = city.mainTakes;
                                    quiet();
                                    for (int i = 0; i < 20; ++i) CHECK(!picture() && !render->PictureKept());
                                    CHECK(quiet() && city.mainTakes == took);
                                    seen->drawn = true;
                                    CHECK(until([&] { picture(); return render->PictureKept(); }) && seen->wentOn && city.mainTakes == took && tick.ticks == stood);
                                }
                                tick.paused = false;
                                host.settings.maxZoomAll = most;
                            }
                            step([&] { tick.goesOn = false, tick.everyStep = nullptr; });
                            picture();   // the last one that was sent
                            // A dialog's loop draws as a frame does (app/PlotWindows.h): the first frame after it draws the last one again and needs no city.
                            {
                                const platform::CityExclusive dialog("dialog");
                                for (int i = 0; i < 2; ++i) {
                                    log.log.clear();
                                    CHECK(native::PlotWindows([&] { return render; }, true, [&](cSC43DRender& r) { CHECK(&r == render); }, [&] { render->Draw(); }) == render);
                                    CHECK(platform::OwnsCityLock());
                                }
                            }
                            CHECK(!log.log.empty() && render->PictureKept());
                            const std::uint64_t took = city.mainTakes, again = render->movingStats.again;
                            CHECK(!frame(false) && render->movingStats.again == again + 1 && city.mainTakes == took);
                            {   // A save draws the region's pictures and leaves none to draw again: one is drawn before the city goes. Nothing else that has the city does.
                                cRZAutoRefCount<sc4::cSC4RenderProperties> properties(new sc4::cSC4RenderProperties);
                                int whole = 0;
                                const auto plots = [&] {
                                    native::PlotWhole(render, [&] {
                                        ++whole;
                                        native::PlotWindows([&] { return render; }, true, [](cSC43DRender&) {}, [&] { render->Draw(); });
                                    });
                                };
                                {
                                    const platform::CityExclusive save("save");
                                    plots();
                                    CHECK(whole == 0);
                                    render->GetDrawContext()->SetRenderProperties(&*properties);
                                    properties->SetBoolValue(28, true);
                                    render->ForceFullRedraw();
                                    render->Draw();
                                    render->GetDrawContext()->SetRenderProperties(nullptr);
                                    CHECK(!render->PictureKept());
                                    plots();
                                    CHECK(whole == 1 && platform::OwnsCityLock());
                                }
                                const std::uint64_t last = city.mainTakes;
                                CHECK(render->PictureKept() && render->ScrollsFreely() && !frame(false) && city.mainTakes == last);
                            }
                            {   // The city asks while a scroll is in the mail: the question finds the city at the place that is shown, and the drawing stays there.
                                step([] { platform::ToolEventQueue().Ask([]() -> platform::ToolEvents::Answer { return [] {}; }); });
                                const auto shows = [&] { return render->GetCameraControl()->ViewTarget(); };
                                render->ScrollView(0.0f, 3.0f);
                                const cS3DVector3 shown = shows();
                                CHECK(shown.x != control->ViewTarget().x);
                                CHECK(native::ShowAskedDialogs([&] { render->TakeCameraMail(); }, nullptr, [&] {
                                    CHECK(control->ViewTarget().x == shown.x && control->ViewTarget().z == shown.z);
                                    render->LeaveView();
                                }));
                                CHECK(shows().x == shown.x && shows().z == shown.z && !render->ViewWaits());
                                step([] { platform::ToolEventQueue().Drain([](const platform::ToolEvent&) {}); });
                            }
                            back();
                        }
                        sc4::SetCameraControlHost(hostBefore);
                        const platform::CityExclusive goes("script");
                        for (FakeModel& m : wide) CHECK(render->RemoveModel(&m));
                        render->ProcessModelChangeQueue();   // the queue holds them
                    }
                    // all of it again, by a step and with the city: the same calls
                    step([&] { render->ForceFullRedraw(); publish(); });
                    CHECK(render->TakesStep() && !frame(false));
                    const std::string bySteps = staticPart();
                    take();
                    render->ForceFullRedraw();
                    CHECK(frame(true) && staticPart() == bySteps && bySteps.size() > 1000);
                    // the city changes in the middle of such a picture, held by the simulation thread all the time: the picture is that of the step
                    step([&] { render->ForceFullRedraw(); publish(); });
                    CHECK(render->TakesStep());
                    std::atomic<bool> inPicture{false};
                    bool offered = true;
                    tick.work = [&] {
                        for (int i = 0; i < 5000 && !inPicture; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        CHECK(render->RemoveModel(&built[0]) && render->RemoveModel(&built[6]));
                        place(built[3], 2300.0f, 2210.0f);
                        CHECK(render->MoveModel(&built[3]));
                        render->ProcessModelChangeQueue();
                        offered = render->StepContext() != nullptr;   // the packet of this picture is not taken yet: no other one
                    };
                    log.waitTexture = static_cast<int>(built[0].texture);
                    log.done = [&] { inPicture = true; return tick.done.load(); };
                    tick.done = false;
                    platform::citylock::Wake(platform::CityLockData());
                    CHECK(!frame(false) && inPicture && tick.done && !offered && staticPart() == bySteps);
                    log.done = nullptr;
                    all = go(settled);
                    CHECK(drawnTimes(all, 0) == 0 && drawnTimes(all, 6) == 0 && drawnTimes(all, 3) > 0);
                    CHECK(render->Statics()->missing == 0 && render->Statics()->stepped >= 4);
                    std::printf("static view by steps: %u pictures\n", render->Statics()->stepped);
                    take();
                    for (FakeModel& m : built)
                        if (m.customData) CHECK(render->RemoveModel(&m));
                    CHECK(frame(true));
                    host.settings.dirtyMaxAge = 10000;
                    // for a debugging switch a picture takes the city, by its own name
                    const std::uint64_t named = platform::CityLockData().pictures;
                    host.settings.dynamicView = false;
                    cSC43DRender::CreateBackingStore();
                    CHECK(frame(false) && platform::CityLockData().pictures == named + 1);
                    host.settings.dynamicView = true;
                    { const platform::CityNamedScope named; platform::citylock::AcquireMain(platform::CityLockData()); }   // the renderers come and go with the city
                    for (const bool withStore : {true, false}) {
                        const auto original = KeptPictures(store, withStore, nullptr), shown = KeptPictures(store, withStore, step);
                        const char* const names[] = {"before", "after", "shaken", "shaken on", "after the shake", "zoomed", "2/0", "2/1", "5/1", "4/1", "0/3", "1/0", "tilted", "tilted and magnified", "level again"};
                        CHECK(original.size() == std::size(names) && shown.size() == std::size(names));
                        for (std::size_t i = 0; i < std::size(names); ++i) {
                            CHECK(original[i].size() >= 5 && (i == 0 || original[i] != original[i - 1]));
                            if (shown[i] == original[i]) continue;
                            ++failures;
                            std::printf("FAIL kept picture %s, store %d: %zu draws, the original has %zu\n", names[i], int(withStore), shown[i].size(), original[i].size());
                            for (std::size_t n = 0; n < std::max(shown[i].size(), original[i].size()); ++n)
                                if (n >= shown[i].size() || n >= original[i].size() || shown[i][n] != original[i][n])
                                    std::printf("  %s\n  %s\n", n < shown[i].size() ? shown[i][n].c_str() : "-", n < original[i].size() ? original[i][n].c_str() : "-");
                        }
                    }
                    cSC43DRender::StaticSetGDriver(&log);
                    SetRender3DHost(&host);
                }
                platform::CityShutdownRelease();
            }
            render->RemoveViewObject(&under);
            render->RemoveViewObject(&over);
            CHECK(render->Shutdown());
            CHECK(movers.out == 0);
            CHECK(render->Release() == 0);
            control->Shutdown();
            control->Release();
            cSC43DRender::StaticSetGDriver(&driver);
            return pictures;
        };
        for (const bool endless : {false, true}) {   // the endless one with the manager's light, the other with the drawing's own
            const std::vector<std::string> off = run(kOff, endless, !endless);
            CHECK(off.size() == 5 && off[0].size() > 5000 && off[1] == off[0] && off[2] != off[1] && off[3] != off[2]);
            CHECK(off[0].find("texture 10060") != std::string::npos);   // a model with calls of its own
            CHECK(off[0].find("texmatrix") != std::string::npos);
            std::vector<std::string> alone;   // the packets of kOn
            for (const Mode mode : {kOn, kParts, kThreaded}) {
                if (mode == kThreaded && endless) continue;   // a process has one simulation thread
                jobs::JobSystem pool(4);
                const std::size_t part = std::exchange(sc4::stepCopyPart, std::size_t{8});
                if (mode != kOn) jobs::SetParallelPool(&pool);
                packets.clear();
                const std::vector<std::string> on = run(mode, endless, !endless);
                jobs::SetParallelPool(nullptr);
                pool.WaitIdle();
                sc4::stepCopyPart = part;
                if (mode == kOn) alone = packets;
                if (mode == kParts) CHECK(packets == alone && alone.size() == 5 && alone[0].size() > 5000);
                for (std::size_t i = 0; i < off.size(); ++i) {
                    if (on[i] == off[i]) continue;
                    ++failures;
                    const auto at = static_cast<std::size_t>(std::mismatch(on[i].begin(), on[i].end(), off[i].begin(), off[i].end()).first - on[i].begin());
                    const std::size_t from = at > 200 ? at - 200 : 0;
                    std::printf("FAIL mode %d endless %d picture %zu differs at %zu (%zu / %zu bytes)\n--- drawn\n%s\n--- original\n%s\n", mode, endless, i, at,
                                on[i].size(), off[i].size(), on[i].substr(from, 400).c_str(), off[i].substr(from, 400).c_str());
                }
            }
        }
        FreeGround(ground);
    }

    // ---- the static view from the drawing's own lists (built-in mod "simthread"): the same calls to the driver and the store, picture by
    // picture, and the same list as the original walk's at every redraw, while the city builds, bulldozes, moves, zooms and rotates ----
    {
        scene::GroundDrawing ground(1u << 20);
        ground.link.BeginEpoch(1);
        scene::Handle lightHandle;
        const auto shine = [&](std::uint64_t revision) {   // another light
            auto* light = new scene::LightResource;
            light->tuning.testTerrainShadowing = true;
            light->light.global = {1.0f, 1.0f / static_cast<float>(revision), 0.5f};
            if (lightHandle) ground.link.Change(lightHandle, light, sizeof *light);
            else lightHandle = ground.link.Insert(light, sizeof *light);
            ground.link.PacketBody().light = revision;
            ground.link.Publish();
            ground.Prepare();
        };
        FakeCells cellHost;
        cellHost.light = &ground;
        sc4::SetCellTextureModelHost(&cellHost);
        // free: the static view is drawn without the city, and what the city does before the next picture it does in the middle of this one
        // shaken: while the screen shakes, nothing of which is in the static view's own calls. The place where the moving view starts goes to `cuts`.
        std::vector<std::size_t> cuts;
        std::vector<std::string> saves;
        const auto run = [&](bool on, bool check, bool free = false, bool shaken = false) {
            platform::CityLockState& lock = platform::CityLockData();   // free: as with a simulation thread, and there is none
            lock.mode = free ? platform::SimThreadMode::Normal : platform::SimThreadMode::Off;
            lock.owner = std::this_thread::get_id();
            lock.worker = lock.cityUp = free;
            LogDriver log;
            log.store = &store;
            store.exists = false;
            store.saves = store.restores = 0;
            cSC43DRender::StaticSetGDriver(&log);
            cSC43DRender::sceneCheck = check;
            FakeHost host;
            host.citySize = 4096.0f;
            host.settings.dirtyMaxAge = 2;
            if (shaken) host.settings.shakeOffsetX = -4, host.settings.shakeOffsetY = 37;
            SetRender3DHost(&host);
            auto* render = new cSC43DRender();
            render->AddRef();
            render->SetViewportSize(640, 480);
            CHECK(render->Init());
            auto* camera = new s3d::cS3DCamera();
            auto* control = new sc4::cSC4CameraControl();
            control->AddRef();
            control->Init(cS3DVector3{2048.0f, 0.0f, 2048.0f}, camera);
            control->SetViewportSize(640, 480);
            control->SetCitySize(4096.0f, 4096.0f);
            render->SetCamera(camera);
            render->SetCameraControl(control);
            render->SetBackingStoreEnabled(true);
            FakeMovers movers;
            if (on) render->EnableMovers(movers);
            render->SetFreeDraw(free);
            FakeViewObject pictures2D;   // over everything, with the flat camera, as the dispatch view: it sets the cameras by way of the renderer
            pictures2D.draw = [](SC4DrawContext& context) {
                context.Renderer()->Set2DCameraView();
                context.SetTexture(903, 0);
                context.Renderer()->Set3DCameraView();
            };
            render->AddViewObject(&pictures2D, 5, 1);
            cuts.clear();
            saves.clear();
            shine(1);
            host.lighting->scene = &ground;
            host.lighting->revision = 1;
            render->SetSceneLight(&ground);
            FakeModel::lightAt = [&](const cS3DVector3& normal, const cS3DVector3& at) { return ground.LightColorAt(normal, at); };
            FakeModel::project = [render](float* point) { render->GetViewUtilities()->ProjectPointToViewCoordinates(point); };

            std::vector<FakeModel> models(400);
            std::vector<sc4::cSC4CellTextureModel*> cells(120);
            std::uint32_t seed = 7;
            const auto random = [&seed](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
            const auto place = [&](FakeModel& m) {   // often where another one stands: equal keys; some cover several quadrants
                const float x = 1900.0f + 12.0f * static_cast<float>(random(25)), z = 1900.0f + 12.0f * static_cast<float>(random(25));
                const float half = random(5) == 0 ? 40.0f : 4.0f;
                m.worldBox.min[0] = x - half; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = z - half;
                m.worldBox.max[0] = x + half; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = z + half;
            };
            std::vector<std::string> pictures;
            const auto draw = [&] {
                log.log.clear();
                cuts.push_back(0);
                if (shaken) store.shifted = [&](int w, int h) { if (w == 636 && h == 443) cuts.back() = log.log.size(); };
                render->Draw();
                store.shifted = nullptr;
                char text[160];
                std::snprintf(text, sizeof text, "store %d %d save %d %d %d %d restore %d %d dirty %zu\n", store.saves, store.restores, store.lastSaveSrcX, store.lastSaveSrcY,
                              store.lastSaveWidth, store.lastSaveHeight, store.lastRestoreSrcX, store.lastRestoreSrcY, render->DirtyRectangleCount());
                pictures.push_back(log.log + text);
                std::snprintf(text, sizeof text, "%d: %d %d %d %d to %d %d", store.saves, store.lastSaveSrcX, store.lastSaveSrcY, store.lastSaveWidth, store.lastSaveHeight, store.lastSaveDstX, store.lastSaveDstY);
                saves.push_back(text);
            };
            const auto view = [&](int zoom, int rotation) {
                const int oldZoom = render->GetViewUtilities()->Zoom(), oldRotation = render->GetViewUtilities()->Rotation();
                control->SetZoomAndRotation(zoom, rotation);
                control->UpdateCameraPosition(sc4::kCameraUpdateCitySize);
                render->SetCameraControl(nullptr);
                render->SetCameraControl(control);
                render->DoViewRotationChange2(oldZoom, oldRotation, zoom, rotation);
                render->DoViewZoomChange3(oldZoom, rotation, zoom, rotation);
            };
            for (std::size_t i = 0; i < models.size(); ++i) {
                FakeModel& m = models[i];
                m.id = static_cast<int>(i) + 1;
                m.properties = i % 10 == 9 ? 0 : 2;   // every tenth outside the static view
                m.SetLook(i % 10 == 9 ? FakeModel::kCalls : i % 3 == 0 ? FakeModel::kPlain : i % 3 == 1 ? FakeModel::kKept : FakeModel::kCalls);
                m.passes = i % 11 == 2 ? 3 : 1;
                m.sortValue = static_cast<std::uint32_t>(i % 4);
                place(m);
                if (i < 300) CHECK(render->InsertModel(&m));
            }
            const auto specification = [&] {
                sc4::LotBaseTextureSpecification spec;
                spec.textureId = 0x1000 + 16 * random(6);
                spec.cellX = static_cast<std::uint16_t>(119 + random(18));
                spec.cellZ = static_cast<std::uint16_t>(119 + random(18));
                spec.rotation = static_cast<std::uint8_t>(random(4));
                spec.frame = 0;
                spec.red = 200;
                spec.alpha = random(3) == 0 ? 0x80 : 0xff;
                spec.combineMode = random(4) == 0 ? 2 : 0xff;
                return spec;
            };
            for (auto*& cell : cells) {
                cell = new sc4::cSC4CellTextureModel;
                cell->AddRef();
                cell->Init(specification());
                CHECK(render->InsertModel(cell));
            }
            draw();
            draw();
            if (check) CHECK(render->Statics()->redrawsChecked > 0);
            if (on) CHECK(render->Statics()->sent.pages == (render->Statics()->Count() + 63) / 64);   // each thing once
            int early = 0;
            std::vector<int> touched(400, -10);
            const auto change = [&](int step) {
                for (std::uint32_t n = random(6); n > 0; --n) {
                    const std::uint32_t which = random(400);
                    FakeModel& m = models[which];
                    // One that was to be drawn alone and leaves first is not drawn with the mod's thread: that case has its own check.
                    const bool waits = step < std::exchange(touched[which], step) + 7;
                    if (!m.customData) {
                        place(m);
                        CHECK(render->InsertModel(&m));
                        continue;
                    }
                    switch (random(waits ? 2 : 4) + (waits ? 2 : 0)) {
                    case 0: CHECK(render->RemoveModel(&m)); break;
                    case 1: m.properties ^= 2; CHECK(render->ChangeModel(&m, 5)); break;   // into the static view or out of it
                    case 2:
                        m.worldBox.min[0] += 2.0f;   // mostly in the same quadrants
                        m.worldBox.max[0] += 2.0f;
                        CHECK(render->MoveModel(&m));
                        break;
                    default: place(m); CHECK(render->MoveModel(&m));
                    }
                }
                if (step % 9 == 4) {
                    cRZMessage2Standard terrain;
                    terrain.SetType(0x870bc918);
                    terrain.SetData1(126 << 16 | 130);
                    terrain.SetData2(126 << 16 | 129);
                    terrain.SetData3(20);
                    terrain.SetData4(1);
                    // with the statics' scene it is noted on the simulation thread; nothing else of the renderer's is
                    CHECK(render->Needs(&terrain) == (render->Statics() ? platform::ListenerNeeds::Need::City : platform::ListenerNeeds::Need::Free));
                    cRZMessage2Standard other;
                    other.SetType(0x6acb92a9);   // a full redraw (0xa6b79621 is also the magnification's: heard in the send)
                    CHECK(render->Needs(&other) == platform::ListenerNeeds::Need::Free);
                    render->DoMessage(&terrain);
                }
                if (step % 5 == 2) {   // a cell gets another texture (UpdateExistingModels); a building another material, a highlight
                    sc4::cSC4CellTextureModel& cell = *cells[random(120)];
                    cell.UpdateTextures(render->GetViewUtilities()->Zoom(), specification());
                    cell.SetupVertices(true, true, nullptr, nullptr);
                    CHECK(render->MoveModel(&cell));
                    const std::uint32_t which = random(100) * 3;
                    FakeModel& m = models[which];
                    touched[which] = step;
                    m.texture += 1000;
                    m.attributes.shade[1] *= 0.5f;
                    m.transform.translation[0] += 1.0f;
                    if (m.customData) CHECK(render->ChangeModel(&m, step % 2 == 0 ? 2 : 5));
                    m.attributes.flags ^= 0x100;
                    if (m.customData) CHECK(render->ChangeModel(&m, 1));
                    FakeModel& kept = models[random(100) * 3 + 1];
                    kept.texture += 1000;
                    kept.sortValue = kept.texture % 5;
                    if (kept.customData) CHECK(render->ChangeModel(&kept, 2));
                }
                if (step % 17 == 9) {
                    sc4::cSC4CellTextureModel* cell = cells[random(120)];
                    if (cell->GetCustomData()) CHECK(render->RemoveModel(cell));
                    else CHECK(render->InsertModel(cell));
                }
            };
            change(0);
            for (int step = 0; step < 120; ++step) {
                if (step % 10 == 5 || step % 20 == 11) {   // also with another zoom, at which the locked lots' corners are lit anew
                    host.lighting->revision = static_cast<std::uint64_t>(step);
                    const auto lit = [&shine, step] { shine(static_cast<std::uint64_t>(step)); };
                    if (free) host.ready = lit;   // the drawing's light is behind until the picture asks for it
                    else lit();
                }
                if (step % 13 == 6) render->ForceFullRedraw();
                if (step % 7 == 3) {   // the view slides
                    control->SetViewTargetPosition(cS3DVector3{2048.0f + static_cast<float>(random(60)), 0.0f, 2048.0f + static_cast<float>(random(60))});
                    render->GetViewUtilities()->UpdateCameraPosition(control);
                    render->DoViewTranslationChange3();
                }
                if (step % 20 == 11) view(step / 20 % 3, step / 40 % 4);
                if (free && step < 119) log.meanwhile = [&change, step] { change(step + 1); };
                draw();
                if (step < 119 && (!free || log.meanwhile)) change(step + 1);
                early += free && !log.meanwhile;
                log.meanwhile = nullptr;
            }
            if (free) {
                const cStaticScene& statics = *render->Statics();
                std::printf("static view without the city: %u pictures, %u / %u with it, %d changes meanwhile\n", statics.free, statics.held[0], statics.held[1], early);
                CHECK(statics.free > 30 && statics.held[0] + statics.held[1] == 0 && statics.missing == 0 && early > 100);
            }
            view(3, 1);   // nothing is static so near
            draw();
            view(1, 1);
            draw();
            if (on) {
                const cStaticScene& statics = *render->Statics();
                CHECK(statics.drawn > 1000 && statics.live == 0 && movers.out > 0);
                CHECK(statics.sent.cells > 120 && statics.sent.cells < 400 && statics.sent.models > 100 && statics.sent.models < 1000);   // not all of them at a zoom
                std::printf("static records: %u draws from them, %u live, %u checked; %u models, %u shapes, %u cells, %u calls sent\n", statics.drawn, statics.live,
                            statics.drawsChecked, statics.sent.models, statics.sent.shapes, statics.sent.cells, statics.sent.calls);
            }
            // moving things inserted again while a change of theirs waits: each is in the view twice, until others go
            std::vector<FakeModel> twice(8);
            for (std::size_t i = 0; i < twice.size(); ++i) {
                FakeModel& m = twice[i];
                m.id = 950 + static_cast<int>(i);
                m.SetLook(FakeModel::kCalls);
                place(m);
                CHECK(render->InsertModel(&m));
            }
            draw();
            for (FakeModel& m : twice) {
                CHECK(render->ChangeModel(&m, 5));
                CHECK(render->InsertModel(&m));
            }
            draw();
            for (std::size_t i = 0; i < 6; ++i) {
                CHECK(render->RemoveModel(&twice[i]));
                draw();
            }
            // a save's region pictures: the calls of the mod off, no packet, and the ordinary pictures after them are right again
            cRZAutoRefCount<sc4::cSC4RenderProperties> properties(new sc4::cSC4RenderProperties);
            render->GetDrawContext()->SetRenderProperties(&*properties);
            draw();
            const auto packet = [&] { return on ? render->Movers()->drawing.link.Current().mark + 1 : 0; };
            const void* const moving = on ? render->Movers()->drawing.link.Current().body.moving.data() : nullptr;
            const std::uint64_t before = packet();
            properties->SetBoolValue(28, true);
            view(0, 0);
            for (int step = 121; step < 125; ++step) {
                change(step);
                render->ForceFullRedraw();
                draw();
            }
            if (on) CHECK(render->Movers()->drawing.link.Current().body.moving.data() == moving && packet() == before && !render->StepContext());
            properties->SetBoolValue(28, false);
            view(1, 1);
            draw();
            if (on) CHECK(render->Movers()->drawing.link.Current().body.moving.data() != moving);
            for (int step = 125; step < 130; ++step) {
                change(step);
                draw();
            }
            render->GetDrawContext()->SetRenderProperties(nullptr);
            if (check) {
                cStaticScene& statics = *render->Statics();
                CHECK(statics.redrawsChecked > 60 && statics.differences == 0);
                CHECK(statics.drawsChecked > 1000 && statics.drawDifferences == 0);
                std::printf("static view: %u redraws checked, %u pages and %u lists sent for %zu things\n", statics.redrawsChecked, statics.sent.pages, statics.sent.quadrants, statics.Count());
                CHECK(statics.sent.calls > 100 && statics.sent.calls < 400);   // not at every zoom: these draws do not depend on it
                // a change that nobody reports shows as a difference; a reported one does not
                auto shown = std::find_if(models.begin(), models.end(), [&](const FakeModel& m) {
                    const auto* element = static_cast<const SC43DGridElement*>(m.customData);
                    return m.look == FakeModel::kKept && element && (element->flags & 0x8) != 0 && element->thing != 0;
                });
                CHECK(shown != models.end());
                shown->texture += 1000;
                render->ForceFullRedraw();
                render->Draw();
                CHECK(statics.drawDifferences == 1);
                render->SceneModelChanged(&*shown);
                render->ForceFullRedraw();
                render->Draw();
                CHECK(statics.drawDifferences == 1);
                cRZMessage2Standard shutdown;
                shutdown.SetType(0x26d31ec2);
                render->DoMessage(&shutdown);
                CHECK(render->Statics()->Count() == 0);
                render->ForceFullRedraw();
                render->Draw();   // the things that are still there come again
                CHECK(render->Statics()->Count() > 100 && render->Statics()->redrawsChecked > 0 && render->Statics()->differences == 0);
            }
            if (free) {   // two notices that wait for the next picture while other things happen
                std::vector<FakeModel> fixed(4);   // the first, one in the same place, and two that come later
                const auto settle = [&] {
                    std::string all;
                    for (int i = 0; i < 6; ++i) {
                        log.log.clear();
                        render->Draw();
                        all += log.log;
                    }
                    CHECK(render->DirtyRectangleCount() == 0);
                    return all;
                };
                const auto stand = [&](std::size_t i, float x) {
                    FakeModel& m = fixed[i];
                    m.id = 900 + static_cast<int>(i);
                    m.properties = 2;
                    m.SetLook(FakeModel::kCalls);
                    m.worldBox.min[0] = x - 8.0f; m.worldBox.min[1] = 0.0f; m.worldBox.min[2] = 2040.0f;
                    m.worldBox.max[0] = x + 8.0f; m.worldBox.max[1] = 8.0f; m.worldBox.max[2] = 2056.0f;
                    CHECK(render->InsertModel(&m));
                };
                const auto drawn = [](const std::string& text, int id) {
                    const std::string call = "texture " + std::to_string(10000 + id * 20) + "\n";
                    int times = 0;
                    for (std::size_t at = text.find(call); at != std::string::npos; at = text.find(call, at + 1)) ++times;
                    return times;
                };
                const auto slide = [&](float x, float z) {
                    control->SetViewTargetPosition(cS3DVector3{x, 0.0f, z});
                    render->GetViewUtilities()->UpdateCameraPosition(control);
                    render->DoViewTranslationChange3();
                    render->Draw();
                };
                slide(2048.0f, 2048.0f);
                stand(0, 2048.0f);
                stand(1, 2048.0f);
                settle();
                // the view moves between the notice and its redraw: before the renderer had the notice, and after
                for (const bool taken : {false, true}) {
                    int before[4], after[4];
                    const auto where = [&](int* rect) { render->GetViewUtilities()->ProjectBoundingBoxToViewportRectangle(fixed[0].worldBox.min, fixed[0].worldBox.max, rect, rect + 2); };
                    where(before);
                    CHECK(render->ChangeModel(&fixed[0], 3));
                    render->ProcessModelChangeQueue();
                    CHECK(render->DirtyRectangleCount() == 0);
                    if (taken) render->Draw();
                    CHECK(render->DirtyRectangleCount() == (taken ? 1u : 0u));
                    taken ? slide(2048.0f, 2048.0f) : slide(2150.0f, 2090.0f);
                    where(after);
                    const std::string text = settle();
                    CHECK(drawn(text, 900) > 0 && drawn(text, 901) > 0);
                    CHECK(std::abs(after[0] - before[0]) > 3 && after[0] > 0 && after[1] > 0);
                    CHECK(std::abs(store.lastSaveSrcX - after[0]) <= 1 && std::abs(store.lastSaveSrcY - after[1]) <= 1);
                    CHECK(std::abs(store.lastSaveWidth - (after[2] - after[0])) <= 1 && std::abs(store.lastSaveHeight - (after[3] - after[1])) <= 1);
                }
                // a thing that was to be drawn alone goes, and its number is another's by then
                CHECK(render->ChangeModel(&fixed[0], 2));
                render->ProcessModelChangeQueue();
                const std::uint32_t number = static_cast<SC43DGridElement*>(fixed[0].customData)->thing;
                CHECK(render->RemoveModel(&fixed[0]));
                render->ProcessModelChangeQueue();
                slide(2060.0f, 2050.0f);   // a moved picture does not come to the notice
                for (const std::size_t i : {2u, 3u}) stand(i, 2100.0f + 30.0f * static_cast<float>(i));
                render->ProcessModelChangeQueue();
                slide(2070.0f, 2050.0f);
                CHECK(number != 0 && (static_cast<SC43DGridElement*>(fixed[2].customData)->thing == number || static_cast<SC43DGridElement*>(fixed[3].customData)->thing == number));
                const std::string text = settle();
                CHECK(drawn(text, 900) == 0 && drawn(text, 901) > 0 && drawn(text, 902) == 1 && drawn(text, 903) == 1);
                CHECK(render->Statics()->missing == 0);
                // ground textures that are not there yet at a new zoom: their places are drawn again until they are
                cellHost.late = true;
                view(2, 1);
                CHECK(render->DirtyRectangleCount() == 0 && log.log.find("texture 74") == std::string::npos);
                log.log.clear();
                for (int i = 0; i < 4; ++i) render->Draw();
                CHECK(log.log.find("texture 74") == std::string::npos);
                cellHost.late = false;
                CHECK(settle().find("texture 74") != std::string::npos);
                view(1, 1);
                for (const std::size_t i : {1u, 2u, 3u}) CHECK(render->RemoveModel(&fixed[i]));
                render->Draw();   // they are not in its lists any more
            }
            render->RemoveViewObject(&pictures2D);
            CHECK(render->Shutdown());
            CHECK(render->Release() == 0);
            CHECK(movers.out == 0);
            for (sc4::cSC4CellTextureModel* cell : cells) cell->Release();
            control->Shutdown();
            control->Release();
            cSC43DRender::StaticSetGDriver(&driver);
            cSC43DRender::sceneCheck = false;
            lock.mode = platform::SimThreadMode::Off;
            lock.worker = lock.cityUp = false;
            return pictures;
        };
        const std::vector<std::string> off = run(false, false);
        for (const int kind : {0, 1, 2}) {
            const std::vector<std::string> on = run(true, kind == 1, kind == 2);
            CHECK(off.size() == 143 && off[0].size() > 5000 && on.size() == off.size());
            for (std::size_t i = 0; i < off.size(); ++i) {
                if (on[i] == off[i]) continue;
                ++failures;
                const auto at = static_cast<std::size_t>(std::mismatch(on[i].begin(), on[i].end(), off[i].begin(), off[i].end()).first - on[i].begin());
                const std::size_t from = at > 200 ? at - 200 : 0;
                std::printf("FAIL static view %d: picture %zu differs at %zu (%zu / %zu bytes)\n--- drawn\n%s\n--- original\n%s\n", kind, i, at, on[i].size(), off[i].size(),
                            on[i].substr(from, 400).c_str(), off[i].substr(from, 400).c_str());
                break;   // the later ones follow from it
            }
        }
        // The screen shakes: the static view is drawn and saved as in the run without the mod in which it does not, up to the place where it
        // is shown shifted. Only a slide's own picture, which does not shake, has no such place.
        run(false, false);
        const std::vector<std::string> stillSaves = saves;
        const std::vector<std::string> shaken = run(true, false, true, true);
        constexpr std::size_t kOrdinary = 133;   // the region pictures that follow shake as without the mod
        CHECK(shaken.size() == off.size() && std::equal(saves.begin(), saves.begin() + kOrdinary, stillSaves.begin()));
        for (std::size_t i = 0; i < kOrdinary; ++i)
            if (saves[i] != stillSaves[i]) { std::printf("saves %zu: %s, %s\n", i, saves[i].c_str(), stillSaves[i].c_str()); break; }
        int shown = 0, wrong = 0;
        for (std::size_t i = 1; i < 122; ++i) {   // the first is not shaken yet; the last ones are not kept
            const std::size_t cut = cuts[i] != 0 ? cuts[i] : off[i].find("store ");
            shown += cuts[i] != 0;
            if (shaken[i].compare(0, cut, off[i], 0, cut) == 0 || ++wrong != 1) continue;
            const auto at = static_cast<std::size_t>(std::mismatch(shaken[i].begin(), shaken[i].end(), off[i].begin(), off[i].end()).first - shaken[i].begin());
            const std::size_t from = at > 200 ? at - 200 : 0;
            std::printf("FAIL shaken picture %zu differs at %zu of %zu\n--- drawn\n%s\n--- original\n%s\n", i, at, cut, shaken[i].substr(from, 400).c_str(), off[i].substr(from, 400).c_str());
        }
        CHECK(wrong == 0);
        if (shown <= 80) std::printf("shaken pictures: %d\n", shown);
        CHECK(shown > 80);
        sc4::SetCellTextureModelHost(nullptr);
        FreeGround(ground);
    }

    (void)driver;
    if (failures == 0) std::printf("sc4_3drender: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
