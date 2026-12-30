// The moving models' copies (app/NativeMoverModels.h): a copy the drawing still holds keeps the model resource and the vertex
// arrays through the model's end, a frame change and the resource manager's garbage collection; once it is given back they go.
#include <cstdio>

#include "app/NativeMoverModels.h"
#include "gz/cGZPersistResourceManager.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
int gResources = 0;
struct Resource final : cGZPersistResource, s3d::cIS3DResModel {
    Resource() { ++gResources; }
    bool QueryInterface(std::uint32_t iid, void** out) override { return cGZPersistResource::QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return cGZPersistResource::AddRef(); }
    std::uint32_t Release() override { return cGZPersistResource::Release(); }
    bool CreateModelInstance(std::uint32_t, s3d::cIS3DModelInstance**) override { return false; }
    void ComputeBounds(cS3DBoundingBox&) override {}

protected:
    ~Resource() override { --gResources; }
};
struct OwnDraw final : s3d::cS3DModelInstance {};   // a model with more than the plain draw
}  // namespace
// Only to link: no automaton is read here (sc4_movingrows does that, with the real one).
sc4::tAutomataState* sc4::cSC4Automaton::FindState(std::uint32_t) const { return nullptr; }

int main() {
    platform::MarkMainThread();
    native::MoverModels models;
    cGZPersistCacheStrategyBasic cache;
    auto* resource = new Resource;
    const cGZPersistResourceKey key{1, 2, 3};
    resource->SetKey(key);
    CHECK(cache.CacheResource(key, *resource));
    auto* vertices = new s3d::cS3DVertexArray;
    vertices->AddRef();   // the test's own, to look at the count
    auto* model = new s3d::cS3DModelInstance;
    model->AddRef();
    model->Meshes().resize(1);
    model->Materials().resize(1);
    s3d::AssignMeshVertexArray(s3d::MeshRecordAt(*model, 0).vertexArray, vertices);
    CHECK(!models.PlainRecords(model));   // not yet: its vertex arrays are not counted
    model->SetCountedVertexArrays(true);
    model->SetModelResource(resource);
    CHECK(models.PlainRecords(model) == model);
    const s3d::cS3DModelInstance* instance = nullptr;
    CHECK(models.PlainClass(model, instance) && instance == model);
    {
        OwnDraw own;
        own.SetModelResource(resource);
        CHECK(!models.PlainRecords(&own) && !models.PlainClass(&own, instance) && !instance);
    }
    CHECK(!models.IsSprite(model));
    CHECK(static_cast<s3d::cIS3DModelInstance*>(model)->AsMeshInstance() == model);
    {
        s3d::cS3DModelInstanceAnimatedSprite sprite;
        CHECK(models.IsSprite(&sprite) && !models.PlainRecords(&sprite));
        CHECK(!static_cast<s3d::cIS3DModelInstance&>(sprite).AsMeshInstance());
        cS3DTransform moved;   // its corners, which a click is tried on, stay behind until it is looked at
        for (int i = 0; i < 3; ++i) moved.translation[i] = static_cast<float>(5 + i);
        moved.flags = nS3D::kTransformTranslation;
        sprite.SetTransform(moved);
        const cS3DVector3 behind = models.SpriteBehind(&sprite);
        CHECK(behind.x == -5.0f && behind.y == -6.0f && behind.z == -7.0f);
    }
    scene::MoverResource* copy = models.Take(model, *model);
    s3d::AssignMeshVertexArray(s3d::MeshRecordAt(*model, 0).vertexArray, nullptr);   // another frame
    model->Release();
    cache.ForceGarbageCollection();
    CHECK(gResources == 1 && cache.HasCachedResource(key) && vertices->refCount == 2);
    models.Free(copy);
    CHECK(vertices->refCount == 1);
    cache.ForceGarbageCollection();
    CHECK(gResources == 0 && !cache.HasCachedResource(key));
    vertices->Release();
    std::printf("%s\n", failures ? "FAILED" : "mover models: all checks passed");
    return failures ? 1 : 0;
}
