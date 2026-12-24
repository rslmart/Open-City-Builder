#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "gz/cGZDBSegmentPackedFile.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "gz/cGZPersistResourceManager.h"
#include "platform/ToolEvents.h"
#include "render/scene/SceneLink.h"
#include "rz/cRZString.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static cGZDBSegmentPackedFile* OpenSegment(const std::string& path, bool write, std::uint32_t id) {
    auto* seg = new cGZDBSegmentPackedFile();
    seg->AddRef();
    seg->Init();
    cRZString p(path.c_str());
    seg->SetPath(p);
    seg->SetSegmentID(id);
    CHECK(seg->Open(true, write));
    return seg;
}

int main() {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "sc4_manager_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string pathA = (dir / "a.dat").string(), pathB = (dir / "b.dat").string();
    const cGZPersistResourceKey keyA{kGZResourceTypeBinary, 1, 100}, keyB{kGZResourceTypeBinary, 2, 200};

    // --- save two blobs through the manager into two packages
    {
        auto* mgr = new cGZPersistResourceManager();
        mgr->AddRef();
        auto* factory = new cGZPersistBinaryResourceFactory();
        factory->AddRef();
        CHECK(mgr->RegisterObjectFactory(0x1234, kGZResourceTypeBinary, factory));
        CHECK(mgr->GetFactoryCount() == 1 && mgr->GetFactoryByIndex(0) == factory);
        cIGZPersistResourceFactory* found = nullptr;
        CHECK(mgr->FindObjectFactory(kGZResourceTypeBinary, &found) && found == factory);
        found->Release();
        CHECK(!mgr->FindObjectFactory(0x77, &found));

        // a factory registered by class id alone comes from the class creator (the COM director); without one the
        // registration is refused, and a second type of the same class shares the created factory
        CHECK(!mgr->RegisterObjectFactory(0x5678, 0x66, nullptr) && !mgr->FindObjectFactory(0x66, &found));
        static int created = 0;
        cGZPersistResourceManager::SetClassCreator([](std::uint32_t classId, std::uint32_t, void** out) {
            if (classId != 0x5678) return false;
            auto* made = new cGZPersistBinaryResourceFactory();
            made->AddRef();
            *out = static_cast<cIGZPersistResourceFactory*>(made);
            ++created;
            return true;
        });
        CHECK(mgr->RegisterObjectFactory(0x5678, 0x66, nullptr) && mgr->RegisterObjectFactory(0x5678, 0x67, nullptr) && created == 1);
        CHECK(!mgr->RegisterObjectFactory(0x9999, 0x68, nullptr));
        cIGZPersistResourceFactory* first = nullptr;
        cIGZPersistResourceFactory* second = nullptr;
        CHECK(mgr->FindObjectFactory(0x66, &first) && mgr->FindObjectFactory(0x67, &second) && first && first == second);
        if (first) first->Release();
        if (second) second->Release();
        cGZPersistResourceManager::SetClassCreator(nullptr);
        CHECK(mgr->UnregisterObjectFactory(0x5678));

        auto* segA = OpenSegment(pathA, true, 11);
        auto* segB = OpenSegment(pathB, true, 22);
        CHECK(mgr->RegisterDBSegment(*segA) && mgr->RegisterDBSegmentBack(*segB));
        CHECK(mgr->GetSegmentCount() == 2 && mgr->TestDBSegment(*segA));

        void* raw = nullptr;
        CHECK(mgr->GetNewResource(keyA, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        auto* blobA = static_cast<cIGZPersistBinaryResource*>(raw);
        const char text[] = "hello persistence";
        CHECK(blobA->SetData(text, sizeof text));
        CHECK(mgr->HasRegisteredResource(keyA));
        blobA->Release();
        // saving by key goes through GetResource -> cache
        CHECK(mgr->Save(keyA, *segA));

        std::vector<std::uint8_t> big(5000);
        for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<std::uint8_t>(i % 9);
        CHECK(mgr->GetNewResource(keyB, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        auto* blobB = static_cast<cIGZPersistBinaryResource*>(raw);
        blobB->SetData(big.data(), static_cast<std::uint32_t>(big.size()));
        blobB->Release();
        CHECK(mgr->Save(keyB, *segB));

        CHECK(segA->Close() && segB->Close());
        mgr->Shutdown();
        segA->Release();
        segB->Release();
        factory->Release();
        mgr->Release();
    }

    // --- fresh manager: load from the packages
    {
        auto* mgr = new cGZPersistResourceManager();
        mgr->AddRef();
        auto* factory = new cGZPersistBinaryResourceFactory();
        factory->AddRef();
        mgr->RegisterObjectFactory(0x1234, kGZResourceTypeBinary, factory);
        auto* segA = OpenSegment(pathA, false, 11);
        auto* segB = OpenSegment(pathB, false, 22);
        mgr->RegisterDBSegment(*segA);
        mgr->RegisterDBSegment(*segB);   // front: segB shadows
        CHECK(mgr->GetSegmentByIndex(0) == segB);
        CHECK(mgr->TestForKey(const_cast<cGZPersistResourceKey&>(keyA)));
        cIGZPersistDBSegment* owner = nullptr;
        CHECK(mgr->FindDBSegment(keyB, &owner) && owner == segB);
        owner->Release();
        CHECK(mgr->FindDBSegment(22u, &owner) && owner == segB);
        owner->Release();

        void* raw = nullptr;
        CHECK(mgr->GetResource(keyA, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        auto* blob = static_cast<cIGZPersistBinaryResource*>(raw);
        CHECK(blob->GetDataLength() == 18 && !std::strcmp(static_cast<char*>(blob->GetData()), "hello persistence"));
        // second request is served from the cache: same object
        void* again = nullptr;
        CHECK(mgr->GetResource(keyA, kGZIID_cIGZPersistBinaryResource, &again, 0, nullptr) && again == raw);
        static_cast<cIGZUnknown*>(again)->Release();
        // a private copy is a different object
        void* priv = nullptr;
        CHECK(mgr->GetPrivateResource(keyA, kGZIID_cIGZPersistBinaryResource, &priv, 0, nullptr) && priv != raw);
        static_cast<cIGZUnknown*>(priv)->Release();
        blob->Release();

        CHECK(mgr->GetResource(keyB, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        auto* blobB = static_cast<cIGZPersistBinaryResource*>(raw);
        CHECK(blobB->GetDataLength() == 5000 && static_cast<std::uint8_t*>(blobB->GetData())[4999] == 4999 % 9);
        blobB->Release();
        CHECK(!mgr->GetResource({kGZResourceTypeBinary, 9, 9}, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        CHECK(!mgr->GetResource({0x55555555, 1, 1}, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));  // no factory

        // listings
        cIGZPersistResourceKeyList* list = nullptr;
        CHECK(mgr->GetResourceList(&list, nullptr) == 2);   // both are cached now
        list->Release();
        CHECK(mgr->GetAvailableResourceListForType(&list, kGZResourceTypeBinary) == 2);
        list->Release();

        // garbage collection drops cached resources nobody else holds, and the key is reloadable
        mgr->SetGarbageCollectionActive(true);
        CHECK(mgr->IsGarbageCollectionActive());
        CHECK(mgr->ForceGarbageCollection());
        CHECK(!mgr->HasRegisteredResource(keyA));
        CHECK(mgr->GetResource(keyA, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
        static_cast<cIGZUnknown*>(raw)->Release();

        {   // a collection in the city's turn while the drawing is at work: what a picture still shows is held by the link's own reference
            // (as app/NativeMoverModels.h does) until the drawing gave it back, however often the city lets it go
            struct Held : scene::Returnable {
                cIGZPersistBinaryResource* blob = nullptr;
                std::uint32_t length = 0;
            };
            scene::SceneLink<Held, std::vector<scene::Handle>> link(64 * 1024);
            link.BeginEpoch(1);
            const auto free = [&] { link.FreeReturned([](Held* held) { held->blob->Release(); delete held; }); };
            std::atomic<bool> done{false};
            std::atomic<int> drawn{0};
            int bad = 0;
            std::thread drawing([&] {
                std::uint64_t picture = 0;
                while (!done) {
                    if (!link.Acquire(++picture)) continue;
                    for (const scene::Handle& handle : link.Current().body) {
                        const Held* held = link.Find(handle);
                        if (!held) { ++bad; continue; }
                        const auto* bytes = static_cast<const std::uint8_t*>(held->blob->GetData());
                        bad += held->length == 5000 ? bytes[4999] != 4999 % 9 : std::strcmp(reinterpret_cast<const char*>(bytes), "hello persistence") != 0;
                    }
                    ++drawn;
                    link.FinishPicture(picture - 1);
                }
            });
            int collected = 0;
            for (int i = 0; i < 2000 || (drawn == 0 && i < 200000); ++i) {
                if (link.WantsBaseline()) {   // nothing lives between two rounds
                    link.BeginBaseline();
                    link.EndBaseline();
                }
                auto* held = new Held;
                CHECK(mgr->GetResource(i % 2 ? keyA : keyB, kGZIID_cIGZPersistBinaryResource, &raw, 0, nullptr));
                held->blob = static_cast<cIGZPersistBinaryResource*>(raw);
                held->length = held->blob->GetDataLength();
                const scene::Handle handle = link.Insert(held, 100);
                link.PacketBody().clear();
                if (!link.Lost()) link.PacketBody().push_back(handle);   // else it was not sent: the drawing may start this late on a busy machine
                link.Publish();
                link.Remove(handle);
                link.PacketBody().clear();
                if (i % 3 == 0) link.Publish();
                free();
                collected += mgr->ForceGarbageCollection();
            }
            done = true;
            drawing.join();
            CHECK(bad == 0 && drawn > 0 && collected > 0);
            link.Drop();
            free();
        }

        // new-resource keys are unique and start at 0xffff
        void* n1 = nullptr; void* n2 = nullptr;
        CHECK(mgr->GetNewResource(kGZResourceTypeBinary, kGZIID_cIGZPersistResource, &n1, 0, nullptr));
        CHECK(mgr->GetNewResource(kGZResourceTypeBinary, kGZIID_cIGZPersistResource, &n2, 0, nullptr));
        CHECK(static_cast<cIGZPersistResource*>(n1)->GetInstance() == 0xffff &&
              static_cast<cIGZPersistResource*>(n2)->GetInstance() == 0x10000);
        static_cast<cIGZUnknown*>(n1)->Release();
        static_cast<cIGZUnknown*>(n2)->Release();

        CHECK(mgr->UnregisterDBSegment(*segA) && !mgr->UnregisterDBSegment(*segA));
        CHECK(mgr->UnregisterObjectFactory(0x1234) && mgr->GetFactoryCount() == 0);

        mgr->Shutdown();
        segA->Close(); segB->Close();
        segA->Release(); segB->Release();
        factory->Release();
        mgr->Release();
    }

    {   // port (simthread): a collection on the simulation thread frees nothing there: an image's driver textures and a cursor are the main thread's
        struct Probe final : cGZPersistResource {
            std::thread::id* diedOn;
            explicit Probe(std::thread::id* on) : diedOn(on) {}
            ~Probe() override { *diedOn = std::this_thread::get_id(); }
        };
        struct Owner final : platform::CityWorkerHooks {
            void HandleToolEvents() override {
                platform::ToolEventQueue().Drain([](const platform::ToolEvent&) { return true; }, [](const platform::ToolEvent& event) { event.call(); });
            }
            bool CanTick() override { return false; }
            double MsUntilTick() override { return 0.0; }
            std::uint32_t Tick(std::uint32_t) override { return 0; }
        } owner;
        platform::MarkMainThread();
        auto* cache = new cGZPersistCacheStrategyBasic();
        cache->AddRef();
        std::thread::id diedOn;
        CHECK(cache->CacheResource(keyA, *new Probe(&diedOn)));
        CHECK(cache->ForceGarbageCollection() && diedOn == std::this_thread::get_id());   // the mod off: at once
        platform::CityStartWorker(platform::SimThreadMode::Normal, &owner);
        diedOn = {};
        CHECK(cache->CacheResource(keyA, *new Probe(&diedOn)));
        platform::CityCall([&] { CHECK(!platform::OnMainThread() && cache->ForceGarbageCollection()); }, true);
        {
            platform::CityReleaseWindow window;
            for (int i = 0; i < 2000 && !platform::ToolEventQueue().Empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!cache->HasCachedResource(keyA) && diedOn == std::thread::id{});
        platform::ToolReplyQueue().Run();   // the main thread's next frame
        CHECK(diedOn == std::this_thread::get_id());
        platform::CityShutdownRelease();
        cache->Release();
    }

    std::filesystem::remove_all(dir);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("gz_resourcemanager: all tests passed");
    return 0;
}
