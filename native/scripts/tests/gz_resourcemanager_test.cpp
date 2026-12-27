#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "app/NativeAnimationCoordinator.h"
#include "gz/cGZDBSegmentPackedFile.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "gz/cGZPersistResourceManager.h"
#include "city_owner.h"
#include "held_look.h"
#include "held_read.h"
#include "platform/ToolEvents.h"
#include "render/scene/SceneLink.h"
#include "rz/cRZString.h"
#include "waiting_factory.h"

struct platform::CountedLocksTest {
    static auto& Lock(cGZPersistResourceManager& manager) { return manager.factoryMutex_; }
    static auto& List(cGZPersistResourceManager& manager) { return manager.factories_; }
};
using Locks = platform::CountedLocksTest;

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

static cIGZUnknown* Load(cGZPersistResourceManager* mgr, const cGZPersistResourceKey& key) {
    void* raw = nullptr;
    return mgr->GetResource(key, kGZIID_cIGZPersistResource, &raw, 0, nullptr) ? static_cast<cIGZUnknown*>(raw) : nullptr;
}

// A key filter that is asked with a lock held.
struct SlowFilter final : cIGZPersistResourceKeyFilter {
    std::function<void()> asked;
    explicit SlowFilter(std::function<void()> f) : asked(std::move(f)) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool IsKeyIncluded(const cGZPersistResourceKey&) override { asked(); return false; }
};

// Asked for `waits` it answers only when the test says so.
struct StuckSegment final : cIGZPersistDBSegmentStub {
    static inline std::atomic<int> alive{0};
    std::atomic<int> asked{0};
    std::atomic<bool> go{false}, late{false};
    std::uint32_t refs = 0;
    std::mutex refsLock;
    StuckSegment() { ++alive; }
    ~StuckSegment() { --alive; }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { const std::lock_guard lock(refsLock); return ++refs; }
    std::uint32_t Release() override {
        std::uint32_t left;
        { const std::lock_guard lock(refsLock); left = --refs; }
        if (left == 0) delete this;
        return left;
    }
    bool TestForRecord(const cGZPersistResourceKey&) override {
        if (asked++ == 0 && !WaitUntil([&] { return go.load(); })) late = true;
        return false;
    }
    std::function<void()> onId;
    std::uint32_t GetSegmentID() const override { if (onId) onId(); return 0; }
};

// A load holds no lock that another load waits for (OCB-P5 N11). Leaves the simulation thread running that `startWorker` starts.
static void LoadsSideBySide(const std::string& path, const std::string& log, const std::function<void()>& startWorker) {
    const cGZPersistResourceKey stuck{kWaitingType, 1, 1}, other{kWaitingType, 1, 2}, hit{kWaitingType, 1, 3}, outerA{kWaitingType, 1, 4},
        outerB{kWaitingType, 1, 5}, inner{kWaitingType, 1, 6};
    auto* mgr = new cGZPersistResourceManager();
    mgr->AddRef();
    auto* factory = new WaitingFactory();
    factory->AddRef();
    mgr->RegisterObjectFactory(0x4321, kWaitingType, factory);
    {
        auto* seg = OpenSegment(path, true, 33);
        mgr->RegisterDBSegment(*seg);
        for (const auto& key : {stuck, other, hit, outerA, outerB, inner}) {
            void* raw = nullptr;
            CHECK(mgr->GetNewResource(key, kGZIID_cIGZPersistResource, &raw, 0, nullptr) && mgr->Save(key, *seg));
            static_cast<cIGZUnknown*>(raw)->Release();
        }
        mgr->ForceGarbageCollection();
        CHECK(WaitingBlob::alive == 0);
        mgr->UnregisterDBSegment(*seg);
        seg->Close();
        seg->Release();
    }
    auto* seg = OpenSegment(path, false, 33);
    mgr->RegisterDBSegment(*seg);

    // one load is stuck in its factory: a hit, a load of another key and a second load of the same key go on
    std::atomic<int> reading{0};
    std::atomic<bool> open{false}, late{false};
    std::atomic<std::thread::id> stuckThread{};
    factory->onRead = [&](const cGZPersistResourceKey& key) {
        if (!(key == stuck) || reading++ != 0) return;
        stuckThread = std::this_thread::get_id();
        if (!WaitUntil([&] { return open.load(); })) late = true;
    };
    cIGZUnknown* kept = Load(mgr, hit);
    {
        cIGZUnknown* theirs = nullptr;
        std::thread loader([&] { theirs = Load(mgr, stuck); });
        CHECK(WaitUntil([&] { return reading == 1; }));
        cIGZUnknown* again = Load(mgr, hit);
        cIGZUnknown* second = Load(mgr, other);
        cIGZUnknown* mine = Load(mgr, stuck);
        CHECK(!late && again == kept && second && mine && WaitingBlob::alive == 4);
        open = true;
        loader.join();
        CHECK(theirs == mine && WaitingBlob::alive == 3);   // one object; the later copy is gone
        for (cIGZUnknown* one : {again, second, mine, theirs})
            if (one) one->Release();
        mgr->ForceGarbageCollection();
    }

    // two loads that both ask for a third record while they are read
    std::atomic<int> outer{0};
    std::atomic<bool> together{true};
    factory->onRead = [&](const cGZPersistResourceKey& key) {
        if (key == inner) return;
        ++outer;
        if (!WaitUntil([&] { return outer == 2; })) together = false;
        if (cIGZUnknown* nested = Load(mgr, inner)) nested->Release();
        else together = false;
    };
    std::thread a([&] { if (cIGZUnknown* r = Load(mgr, outerA)) r->Release(); });
    std::thread b([&] { if (cIGZUnknown* r = Load(mgr, outerB)) r->Release(); });
    a.join();
    b.join();
    CHECK(together);
    mgr->ForceGarbageCollection();
    factory->onRead = nullptr;

    // the model of an advisor's head
    const auto model = [&](bool head = false) {
        void* raw = nullptr;
        CHECK(native::ModelResourceForThisThread(*mgr, hit, kGZIID_cIGZPersistResource, &raw, head));
        auto* resource = static_cast<cIGZUnknown*>(raw);
        const bool shared = resource == kept;
        if (resource) resource->Release();
        return shared;
    };
    CHECK(model(true));   // the mod off: the cache's own, a head's too
    startWorker();
    CHECK(model());   // with the city too
    CHECK(!model(true));   // but a head is always a copy of its own

    // the simulation thread's copy that came too late dies on the main thread
    reading = 0;
    open = false;
    factory->onRead = [&](const cGZPersistResourceKey& key) {
        if (key == stuck && reading++ == 0 && !WaitUntil([&] { return open.load(); })) late = true;
    };
    std::atomic<int> done{0};
    platform::CityCall([&] {
        CHECK(model());
        if (cIGZUnknown* r = Load(mgr, stuck)) r->Release();
        ++done;
    }, true);
    {
        WithoutCity window;
        CHECK(WaitUntil([&] { return reading == 1; }));
        CHECK(!model());   // without the city: a copy of its own
        std::thread([&] { if (cIGZUnknown* r = Load(mgr, stuck)) r->Release(); }).join();   // into the city's cache, first
        if (cIGZUnknown* r = Load(mgr, stuck)) r->Release();
        CHECK(!late);
        open = true;
        CHECK(WaitUntil([&] { return done == 1; }));
    }
    const int before = WaitingBlob::alive;
    LateReleases().Run();
    CHECK(WaitingBlob::alive == before - 1 && WaitingBlob::lastDiedOn.load() == std::this_thread::get_id());

    // the main thread's resources without the city are its own: the simulation thread stands in the middle of a look at its cache, or has a
    // segment, and the main thread goes on; and the other way round
    std::atomic<int> held{0};
    std::atomic<bool> letGo{false};
    const auto stand = [&] { if (held++ == 0 && !WaitUntil([&] { return letGo.load(); })) late = true; };
    const auto goesOn = [&](const std::function<void()>& hold, const std::function<void()>& ask) {
        held = 0;
        done = 0;
        letGo = false;
        platform::CityCall([&] { hold(); ++done; }, true);
        WithoutCity window;
        CHECK(WaitUntil([&] { return held > 0; }));
        ask();
        CHECK(!late && done == 0);
        letGo = true;
        CHECK(WaitUntil([&] { return done == 1; }));
    };
    const auto list = [&](cIGZPersistResourceKeyFilter& by) { cIGZPersistResourceKeyList* keys = nullptr; mgr->GetResourceList(&keys, &by); if (keys) keys->Release(); };
    const auto drop = [](cIGZUnknown* one) { if (one) one->Release(); };
    SlowFilter stands(stand);
    cIGZUnknown* own = nullptr;
    goesOn([&] { list(stands); }, [&] {
        own = Load(mgr, hit);
        cIGZUnknown* again = Load(mgr, hit);
        CHECK(own && own != kept && again == own);   // one of its own, once
        drop(again);
        CHECK(!Load(mgr, {0x57a17001, 1, 1}));   // no file has it and nobody registered such a thing
    });
    goesOn([&] { seg->Lock(); stand(); seg->Unlock(); }, [&] { drop(Load(mgr, outerB)); });
    seg->Lock();
    goesOn([&] { cIGZUnknown* theirs = Load(mgr, inner); CHECK(theirs); drop(theirs); stand(); }, [&] { seg->Unlock(); });

    // a save closes the city's file and registers it again: the list is there at once, so the next look-up does not come for it to the lock,
    // which the simulation has here, put aside while it asks the segments for their numbers
    auto* const last = new StuckSegment();
    last->go = true;
    last->onId = stand;
    goesOn([&] {
        mgr->RegisterDBSegmentBack(*last);
        cIGZPersistDBSegment* none = nullptr;
        CHECK(!mgr->FindDBSegment(0xffff, &none));
        CHECK(mgr->UnregisterDBSegment(*last));
    }, [&] { CHECK(mgr->TestForKey(const_cast<cGZPersistResourceKey&>(outerB)) && last->asked == 0); });

    // a collection of the simulation's: what the main thread has of its own and does not hold goes with its next ask
    {
        platform::CityCall([&] { mgr->ForceGarbageCollection(); ++done; }, true);
        WithoutCity window;
        CHECK(WaitUntil([&] { return done == 2; }));
        LateReleases().Drop();
        const int was = WaitingBlob::alive;
        cIGZUnknown* again = Load(mgr, hit);
        CHECK(again == own && was > 2 && WaitingBlob::alive == 2);   // `kept` and `own`
        drop(again);
    }
    drop(own);

    // only a resource that was registered, and that no file has, is asked of the city's cache: that wait is in the perf log, with the key
    auto* const only = new WaitingBlob();
    mgr->RegisterResource({kWaitingType, 1, 9}, *only);
    SlowFilter filter([&] { ++held; std::this_thread::sleep_for(std::chrono::milliseconds(20)); });
    {
        held = 0;
        done = 0;
        platform::CityCall([&] { list(filter); ++done; }, true);
        WithoutCity window;
        CHECK(WaitUntil([&] { return held > 0; }));
        cIGZUnknown* found = Load(mgr, {kWaitingType, 1, 9});
        CHECK(found == static_cast<cIGZPersistResource*>(only));
        drop(found);
        CHECK(WaitUntil([&] { return done == 1; }));
    }
    {   // a listing of the files' keys asks its filter without the lock: a look-up goes on meanwhile
        std::atomic<bool> go{false};
        SlowFilter waits([&] { ++held; if (!WaitUntil([&] { return go.load(); })) late = true; });
        held = 0;
        std::thread lister([&] { cIGZPersistResourceKeyList* list = nullptr; mgr->GetAvailableResourceList(&list, &waits); if (list) list->Release(); });
        CHECK(WaitUntil([&] { return held > 0; }));
        if (cIGZUnknown* r = Load(mgr, outerA)) r->Release();
        CHECK(!late);
        go = true;
        lister.join();
    }
    CHECK(platform::TakeLockWait(platform::CountedLockId::Resources, true).count > 0);   // ... and counted
    platform::PerfLogWrite();
    std::ifstream file(log);
    std::stringstream text;
    text << file.rdbuf();
    const std::string lines = text.str();
    CHECK(lines.find("for the resource cache, 57a17000/00000001/00000009") != std::string::npos);

    kept->Release();
    mgr->Shutdown();
    seg->Close();
    seg->Release();
    factory->Release();
    mgr->Release();
    CHECK(WaitingBlob::alive == 0);
}

// The list of segments is held for a copy of it (OCB-P5 L5): it changes and is asked while one thread asks a segment or reads in it.
static void SegmentsComeAndGo(const std::filesystem::path& dir) {
    const cGZPersistResourceKey read{kWaitingType, 2, 1}, other{kWaitingType, 2, 2}, both{kWaitingType, 2, 3};
    const auto package = [&](const char* name, std::uint32_t id) {
        auto* seg = OpenSegment((dir / name).string(), true, id);
        std::uint8_t byte = 1;
        for (const auto& key : {read, other, both}) CHECK((id == 2 && !(key == both)) || seg->WriteRecord(key, &byte, 1));
        CHECK(seg->Close() && seg->Open(true, false));
        return seg;
    };
    auto* one = package("one.dat", 1);
    auto* two = package("two.dat", 2);
    auto* mgr = new cGZPersistResourceManager();
    mgr->AddRef();
    auto* factory = new WaitingFactory();
    factory->AddRef();
    mgr->RegisterObjectFactory(0x4321, kWaitingType, factory);
    CHECK(NobodyWaits(Locks::Lock(*mgr), Locks::List(*mgr), [&] {
        cIGZPersistResourceFactory* found = nullptr;
        CHECK(mgr->FindObjectFactory(kWaitingType, &found) && found == factory);
        if (found) found->Release();
    }, [&] { CHECK(mgr->UnregisterObjectFactory(0x4321) && mgr->RegisterObjectFactory(0x4321, kWaitingType, factory)); }));
    const auto owner = [&](const cGZPersistResourceKey& key) {
        cIGZPersistDBSegment* seg = nullptr;
        const std::uint32_t id = mgr->FindDBSegment(key, &seg) ? seg->GetSegmentID() : 0;
        if (seg) seg->Release();
        return id;
    };
    mgr->RegisterDBSegment(*one);
    CHECK(owner(both) == 1);   // each change is seen by the next look-up, and the front shadows the back
    mgr->RegisterDBSegmentBack(*two);
    CHECK(owner(both) == 1);
    mgr->RegisterDBSegment(*two);
    CHECK(owner(both) == 2 && owner(read) == 1 && mgr->GetSegmentCount() == 2);

    for (const bool test : {true, false}) {
        auto* stuck = new StuckSegment();
        mgr->RegisterDBSegment(*stuck);
        mgr->RegisterDBSegmentBack(*two);   // the stuck one, `one`, `two`
        std::uint32_t theirs = 0;
        std::thread asker([&] { theirs = test ? mgr->TestForKey(const_cast<cGZPersistResourceKey&>(both)) : owner(both); });
        CHECK(WaitUntil([&] { return stuck->asked > 0; }));
        CHECK(owner(both) == 1 && mgr->TestForKey(const_cast<cGZPersistResourceKey&>(read)));
        mgr->RegisterDBSegment(*two);
        CHECK(owner(both) == 2);
        CHECK(!stuck->late);
        stuck->AddRef();
        CHECK(mgr->UnregisterDBSegment(*stuck));
        stuck->go = true;
        stuck->Release();   // the asker's list has the last one
        asker.join();
        CHECK(theirs == 1 && StuckSegment::alive == 0);   // the list as it was when it asked
    }

    // a segment leaves the list, and is closed, while a load reads a record of it; the load ends well, or its factory refuses the record
    CHECK(mgr->UnregisterDBSegment(*one) && mgr->UnregisterDBSegment(*two));
    for (const bool refuses : {true, false}) {
        auto* seg = package("three.dat", 3);
        mgr->RegisterDBSegment(*seg);
        cIGZUnknown* theirs = nullptr;
        {
            HeldRead held;
            std::thread loader([&] { theirs = Load(mgr, read); });
            CHECK(held.Reading());
            cIGZUnknown* mine = Load(mgr, other);
            CHECK(mine);
            if (mine) mine->Release();
            CHECK(mgr->UnregisterDBSegment(*seg) && seg->Close());
            seg->Shutdown();
            CHECK(owner(other) == 0);
            factory->refuses = refuses;
            CHECK(held.Go());
            loader.join();
        }
        factory->refuses = false;
        CHECK((theirs == nullptr) == refuses && seg->Release() == 0);   // nothing keeps the segment
        if (theirs) theirs->Release();
        mgr->ForceGarbageCollection();
    }
    mgr->Shutdown();
    for (auto* seg : {one, two}) {
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }
    factory->Release();
    mgr->Release();
    CHECK(WaitingBlob::alive == 0);
}

// A resource that says when a collection looks at it.
struct LookedAt final : cGZPersistResource {
    static inline std::atomic<int> alive{0};
    const std::function<void()>& look;
    explicit LookedAt(const std::function<void()>& f) : look(f) { ++alive; }
    ~LookedAt() override { --alive; }
    std::uint32_t GetRefCount() const override { look(); return cGZPersistResource::GetRefCount(); }
};

// A collection on the simulation thread is made in pieces (OCB-P5): the main thread asks for (no file has them), adds and removes resources during it. What is
// left is what one in one go leaves, and what the main thread holds. Every tenth of the resources is held. Until the main thread is through,
// each look puts one more resource behind the first: however late that thread comes, the collection is still there.
static std::set<std::uint32_t> WhatACollectionLeaves(bool inPieces) {
    constexpr std::uint32_t kCount = 200, kAsked = 199;
    const auto key = [](std::uint32_t number, std::uint32_t more = 0) { return cGZPersistResourceKey{0x57a17001, 1, (number << 16) + more}; };
    std::atomic<std::uint32_t> looks{0};
    std::atomic<bool> asking{!inPieces}, through{!inPieces}, over{false};
    auto* mgr = new cGZPersistResourceManager();
    mgr->AddRef();
    std::function<void()> look = [&] {   // with the lock held; until the main thread is through each one is a piece of its own
        const std::uint32_t more = ++looks;
        WaitUntil([&] { return asking.load(); });
        if (through || more > 10000) return;   // the end is for a collection that lets nobody in
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        mgr->RegisterResource(key(1, more), *new LookedAt(look));
    };
    std::vector<cIGZUnknown*> held;
    const auto add = [&](std::uint32_t instance, bool hold) {
        auto* resource = new LookedAt(look);
        if (hold) { resource->AddRef(); held.push_back(resource); }
        mgr->RegisterResource(key(instance), *resource);
    };
    for (std::uint32_t i = 1; i <= kCount; ++i) add(i, i % 10 == 0);
    if (!inPieces) {
        CHECK(mgr->ForceGarbageCollection());
    } else {
        platform::CityCall([&] { CHECK(mgr->ForceGarbageCollection()); over = true; }, true);
        WithoutCity window;
        CHECK(WaitUntil([&] { return looks > 0; }));
        asking = true;
        cIGZUnknown* asked = Load(mgr, key(kAsked));
        CHECK(!over);            // it did not wait for the end
        CHECK(asked);
        if (asked) held.push_back(asked);
        add(0, true);            // before the place where the collection is, and behind it
        add(kCount + 1, true);
        for (std::uint32_t i = 2; i < 50; ++i) if (i % 10 != 0) mgr->UnregisterResource(key(i));   // the next ones to be looked at
        through = true;
        CHECK(WaitUntil([&] { return over.load(); }));
    }
    LateReleases().Drop();
    std::set<std::uint32_t> left;
    cIGZPersistResourceKeyList* list = nullptr;
    mgr->GetResourceList(&list, nullptr);
    for (std::uint32_t i = 0; i < list->Size(); ++i) left.insert(list->GetKey(i)->instance >> 16);
    list->Release();
    CHECK(LookedAt::alive == static_cast<int>(left.size()));
    for (cIGZUnknown* one : held) one->Release();
    mgr->Shutdown();
    mgr->Release();
    CHECK(LookedAt::alive == 0);
    return left;
}

int main() {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "sc4_manager_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string log = (dir / "perf.log").string();
    setenv("SC4_PERFLOG", log.c_str(), 1);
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
                platform::ToolEventQueue().Drain([](const platform::ToolEvent& event) { event.call(); });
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
        SegmentsComeAndGo(dir);
        LoadsSideBySide((dir / "c.dat").string(), log, [&] { platform::CityStartWorker(platform::SimThreadMode::Normal, &owner); });
        std::set<std::uint32_t> left = WhatACollectionLeaves(false);
        CHECK(left.size() == 20);
        left.insert({0, 199, 201});
        CHECK(WhatACollectionLeaves(true) == left);
        platform::PerfLogWrite();
        std::stringstream text;
        text << std::ifstream(log).rdbuf();
        CHECK(text.str().find("resource collection: 220 looks in 2 passes, 180 released, ") != std::string::npos);
        diedOn = {};
        CHECK(cache->CacheResource(keyA, *new Probe(&diedOn)));
        platform::CityCall([&] { CHECK(!platform::OnMainThread() && cache->ForceGarbageCollection()); }, true);
        CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
        CHECK(!cache->HasCachedResource(keyA) && diedOn == std::thread::id{});
        LateReleases().Run();   // the main thread's next frame
        CHECK(diedOn == std::this_thread::get_id());
        // More than one picture's: it does a part, also while the collection goes on, and the end of the view all that is left.
        static std::atomic<int> alive{0};
        struct Slow final : cGZPersistResource {
            Slow() { ++alive; }
            ~Slow() override { std::this_thread::sleep_for(std::chrono::microseconds(100)); --alive; }
        };
        const auto collect = [&] {
            for (std::uint32_t i = 0; i < 200; ++i) CHECK(cache->CacheResource({0x57a17002, 1, i}, *new Slow));
            platform::CityCall([&] { CHECK(cache->ForceGarbageCollection()); }, true);
        };
        for (const bool viewGoes : {false, true}) {
            collect();
            if (!viewGoes) CHECK(LetTheOwner([] { LateReleases().Run(); return alive < 200; }));
            CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
            LateReleases().Run();
            CHECK(alive > 0 && alive < 200);
            if (viewGoes) LateReleases().Drop();
            else for (int pictures = 0; alive > 0 && pictures < 200; ++pictures) LateReleases().Run();
            CHECK(alive == 0);
        }
        platform::CityShutdownRelease();
        cache->Release();
    }

    std::error_code left;   // Windows removes no open file, and perf.log stays open until the end
    std::filesystem::remove_all(dir, left);
    for (std::filesystem::recursive_directory_iterator it(dir, left), end; it != end; it.increment(left))
        std::printf("left behind, not a failure: %s\n", it->path().string().c_str());
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("gz_resourcemanager: all tests passed");
    return 0;
}
