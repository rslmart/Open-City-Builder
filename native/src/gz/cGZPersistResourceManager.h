// cGZPersistResourceManager — the persistence resource manager service (id 0x056b906e,
// iid 0x656b8efc): an ordered set of database segments, per-type resource factories, and cache
// strategies. Plus the small classes it is built from: cGZPersistResource (key + refcount base of
// resources), cGZPersistResourceFactory (locked base of factories), cGZPersistBinaryResource /
// Factory (raw blobs, type 0xca63e2a3) and cGZPersistCacheStrategyBasic.
// Recovered from Sim City 4 Deluxe Editionsub 1.2.1 (vtable 0x100aae8b0 and friends).
//
// Behaviour kept: GetResource consults the cache strategies in order, then loads through the
// factory registered for the key's type from the first segment (front to back) holding the key,
// and caches the result; SaveResource reports success even when no factory exists for the
// resource; segments registered at the front shadow later ones.
// Deviations: the garbage collector erases collected cache entries (the original leaves a null
// entry that makes later lookups of that key fail or crash).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "gz/cGZPersistDBSegment.h"
#include "gz/cIGZPersistResourceManager.h"
#include "platform/HandOver.h"
#include "platform/PerfLog.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZSystemService.h"

// ---- resource base ---------------------------------------------------------------------------
class cGZPersistResource : public cIGZPersistResource {
public:
    cGZPersistResource() = default;
    bool QueryInterface(std::uint32_t iid, void** out) override;   // 1 or 0x456b8f1d
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount_); }   // atomic
    std::uint32_t Release() override;                               // deletes at 0

    cGZPersistResourceKey GetKey() const override { return key_; }
    bool SetKey(const cGZPersistResourceKey& key) override { key_ = key; return true; }
    std::uint32_t GetType() const override { return key_.type; }
    std::uint32_t GetGroup() const override { return key_.group; }
    std::uint32_t GetInstance() const override { return key_.instance; }
    bool SetType(std::uint32_t type) override { key_.type = type; return true; }
    bool SetGroup(std::uint32_t group) override { key_.group = group; return true; }
    bool SetInstance(std::uint32_t instance) override { key_.instance = instance; return true; }
    std::uint32_t GetRefCount() const override { return static_cast<std::uint32_t>(refCount_.load()); }

protected:
    ~cGZPersistResource() override = default;

private:
    std::atomic<std::int32_t> refCount_{0};
    cGZPersistResourceKey key_{};
};

// ---- factory base ----------------------------------------------------------------------------
class cGZPersistResourceFactory : public cIGZPersistResourceFactory {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override;   // 1 or 0xa56b8f17
    std::uint32_t AddRef() override { return ++refCount_; }
    std::uint32_t Release() override;                               // destroys at <= 1

    // The original holds the factory's lock over all of CreateInstance and Read. The port does not: two threads read two records side by
    // side. What a factory keeps for itself does not change after it is registered; CreateInstance makes a new object, and SerialRead
    // changes only that one.
    bool CreateInstance(std::uint32_t type, std::uint32_t iid, void** out, std::uint32_t, cIGZUnknown*) override {
        return CreateInstance(type, iid, out);
    }
    bool CreateInstance(cIGZPersistDBRecord& record, std::uint32_t iid, void** out, std::uint32_t flags,
                        cIGZUnknown* owner) override;
    bool Read(cIGZPersistResource& resource, cIGZPersistDBRecord& record) override;
    bool Write(const cIGZPersistResource& resource, cIGZPersistDBRecord& record) override;
    using cIGZPersistResourceFactory::CreateInstance;
    // [10]: builds the instance for the record's key (default: by type only).
    bool CreateInstance(cIGZPersistDBRecord& record, std::uint32_t iid, void** out) override {
        return CreateInstance(record.GetKey().type, iid, out);
    }

private:
    std::recursive_mutex writeMutex_;   // one Write at a time
    std::atomic<std::uint32_t> refCount_{0};
};

// ---- binary blobs ----------------------------------------------------------------------------
constexpr std::uint32_t kGZResourceTypeBinary = 0xca63e2a3;
constexpr std::uint32_t kGZIID_cIGZPersistBinaryResource = 0xca63d8e9;

class cIGZPersistBinaryResource : public cIGZUnknown {
public:
    virtual bool SetData(const void* data, std::uint32_t length) = 0;   // [3] copies; (null,0) clears
    virtual void* GetData() const = 0;                                  // [4]
    virtual std::uint32_t GetDataLength() const = 0;                    // [5]
};

class cGZPersistBinaryResource final : public cGZPersistResource, public cIGZPersistBinaryResource {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override;   // + 0xca63d8e9
    std::uint32_t AddRef() override { return cGZPersistResource::AddRef(); }
    std::uint32_t Release() override { return cGZPersistResource::Release(); }
    bool SetData(const void* data, std::uint32_t length) override;
    void* GetData() const override { return const_cast<std::uint8_t*>(data_.data()); }
    std::uint32_t GetDataLength() const override { return static_cast<std::uint32_t>(data_.size()); }

private:
    std::vector<std::uint8_t> data_;
};

class cGZPersistBinaryResourceFactory final : public cGZPersistResourceFactory {
public:
    using cGZPersistResourceFactory::CreateInstance;
    bool CreateInstance(std::uint32_t type, std::uint32_t iid, void** out) override;   // only 0xca63e2a3
    bool SerialRead(cIGZPersistResource& resource, cIGZPersistDBSerialRecord& record) override;
    bool SerialWrite(cIGZPersistResource& resource, cIGZPersistDBSerialRecord& record) override;
};

// ---- what the simulation thread lets go ------------------------------------------------------
// port (simthread): a reference that may be the last is let go on the main thread. An image's buffers hold driver textures and a cursor is the
// window system's: the simulation thread may free neither. A collection after the view has moved lets go of thousands, and the picture that freed them
// all took 14 ms: each picture does about a millisecond of it. The cache has forgotten them: a key asked for again is loaded anew.
class cGZLateReleases {
public:
    void Add(cIGZPersistResource* resource) { waiting_.Push(resource); }
    // Main thread, in every picture. At least one goes.
    void Run(double ms = 1.0, bool all = false) {
        const double end = platform::PerfNowMs() + ms;
        do {
            if (taken_.empty()) {
                for (cIGZPersistResource* const resource : waiting_.Take()) taken_.push_back(resource);
                if (taken_.empty()) return;
            }
            cIGZPersistResource* resource = taken_.front();
            taken_.pop_front();
            resource->Release();
        } while (all || platform::PerfNowMs() < end);
    }
    void Drop() { Run(0, true); }   // the city view goes: all of them, while the driver is there

private:
    platform::HandOver<cIGZPersistResource*> waiting_;
    std::deque<cIGZPersistResource*> taken_;   // main thread only
};

inline cGZLateReleases& LateReleases() {
    static auto& releases = *new cGZLateReleases;   // never destroyed: a thread that loads may still add at the end
    return releases;
}

// ---- cache strategy --------------------------------------------------------------------------
// port: a collection of the manager: its hold of the cache lock, and what it did, for the perf log. On the simulation thread (built-in mod
// "simthread") it is made in pieces, so that a picture that wants a resource never waits for all of it.
struct cGZCollection {
    std::unique_lock<cGZResourceMutex> lock;
    const bool pieces;
    std::uint32_t passes = 0, looks = 0, released = 0;
    double longestMs = 0, since = platform::PerfNowMs();   // the longest hold that is over; the start of this one
    bool PieceOver() const { return pieces && platform::PerfNowMs() - since >= 0.5; }
    void EndHold() { longestMs = std::max(longestMs, platform::PerfNowMs() - since); }
    void LetOthers();   // with no other lock held, and no place in a cache kept
};

class cGZPersistCacheStrategyBasic final : public cIGZPersistCacheStrategy {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override;   // 1 or 0x6bb923e4
    std::uint32_t AddRef() override;
    std::uint32_t Release() override;
    void Init() override {}
    void Shutdown() override;
    void SetKeyFilter(cIGZPersistResourceKeyFilter* filter) override;
    cIGZPersistResourceKeyFilter* GetKeyFilter() override { return filter_.get(); }
    bool GetResource(const cGZPersistResourceKey& key, cIGZPersistResource** out) override;
    bool CacheResource(const cGZPersistResourceKey& key, cIGZPersistResource& resource) override;
    bool UncacheResource(const cGZPersistResourceKey& key) override;
    bool HasCachedResource(const cGZPersistResourceKey& key) override;
    bool CanCacheResource(const cGZPersistResourceKey& key) override;
    std::uint32_t GetCachedResourceList(cIGZPersistResourceKeyList* list, cIGZPersistResourceKeyFilter* filter) override;
    std::uint32_t GetCachedResourceListForType(cIGZPersistResourceKeyList* list, std::uint32_t type) override;
    bool OnIdle(std::uint32_t elapsed) override;                    // every 129th idle tick collects
    bool IsGarbageCollectionActive() override;
    void SetGarbageCollectionActive(bool active) override;
    bool ForceGarbageCollection(cGZCollection* collection = nullptr) override;   // up to 8 passes
    void FlushCache() override;
    bool GarbageCollect(cGZCollection* collection = nullptr);        // drops entries only the cache holds

private:
    cGZResourceMutex cacheMutex_, stateMutex_;
    std::map<cGZPersistResourceKey, cIGZPersistResource*, cGZPersistResourceKeyOrder> cache_;
    std::int32_t idleCounter_ = 0;
    bool gcActive_ = false;
    cRZAutoRefCount<cIGZPersistResourceKeyFilter> filter_;
    std::int32_t refCount_ = 0;
};

// ---- manager ---------------------------------------------------------------------------------
class cGZPersistResourceManager final : public cRZSystemService, public cIGZPersistResourceManager {
public:
    cGZPersistResourceManager();     // adds a cGZPersistCacheStrategyBasic

    bool QueryInterface(std::uint32_t iid, void** out) override;   // 0x656b8efc, else the service base
    std::uint32_t AddRef() override { return cRZSystemService::AddRef(); }
    std::uint32_t Release() override { return cRZSystemService::Release(); }

    bool Init() override { return true; }
    bool Shutdown() override;
    bool OnIdle(std::uint32_t elapsed) override;

    bool GetResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags,
                     cIGZUnknown* owner) override;
    bool GetPrivateResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags,
                            cIGZUnknown* owner) override;
    bool GetNewResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags,
                        cIGZUnknown* owner) override;
    bool GetNewResource(std::uint32_t type, std::uint32_t iid, void** out, std::uint32_t flags,
                        cIGZUnknown* owner) override;
    void RegisterResource(const cGZPersistResourceKey& key, cIGZPersistResource& resource) override;
    bool RegisterResource(cIGZPersistResource* resource) override;
    bool UnregisterResource(const cGZPersistResourceKey& key) override;
    bool HasRegisteredResource(const cGZPersistResourceKey& key) override;
    bool Save(const cGZPersistResourceKey& key, cIGZPersistDBSegment& segment) override;
    bool Save(cIGZPersistResourceKeyList& keys, cIGZPersistDBSegment& segment) override;
    bool SaveResource(cIGZPersistResource* resource, const cGZPersistResourceKey& key,
                      cIGZPersistDBSegment& segment) override;
    bool TestForKey(cGZPersistResourceKey& key) override;
    std::uint32_t GetResourceList(cIGZPersistResourceKeyList** list, cIGZPersistResourceKeyFilter* filter) override;
    std::uint32_t GetResourceListForType(cIGZPersistResourceKeyList** list, std::uint32_t type) override;
    std::uint32_t GetAvailableResourceList(cIGZPersistResourceKeyList** list,
                                           cIGZPersistResourceKeyFilter* filter) override;
    std::uint32_t GetAvailableResourceListForType(cIGZPersistResourceKeyList** list, std::uint32_t type) override;
    bool RegisterObjectFactory(std::uint32_t classId, std::uint32_t type, cIGZPersistResourceFactory* factory) override;
    // The COM director the original asks for a factory registered by class id alone (null factory): returns the
    // object with one reference, queried for `iid`.
    using ClassCreator = bool (*)(std::uint32_t classId, std::uint32_t iid, void** out);
    static void SetClassCreator(ClassCreator creator);
    bool UnregisterObjectFactory(std::uint32_t classId) override;
    void FindObjectFactory(cIGZPersistResource& resource, cIGZPersistResourceFactory** out) override;
    void FindObjectFactory(const cGZPersistResourceKey& key, cIGZPersistResourceFactory** out) override;
    bool FindObjectFactory(std::uint32_t type, cIGZPersistResourceFactory** out) override;
    std::uint32_t GetFactoryCount() override;
    cIGZPersistResourceFactory* GetFactoryByIndex(std::uint32_t index) override;
    bool RegisterDBSegment(cIGZPersistDBSegment& segment) override { return RegisterDBSegmentFront(segment); }
    bool RegisterDBSegmentFront(cIGZPersistDBSegment& segment) override;
    bool RegisterDBSegmentBack(cIGZPersistDBSegment& segment) override;
    bool UnregisterDBSegment(cIGZPersistDBSegment& segment) override;
    bool TestDBSegment(cIGZPersistDBSegment& segment) override;
    bool FindDBSegment(const cGZPersistResourceKey& key, cIGZPersistDBSegment** out) override;
    bool FindDBSegment(std::uint32_t segmentId, cIGZPersistDBSegment** out) override;
    std::uint32_t GetSegmentCount() override;
    cIGZPersistDBSegment* GetSegmentByIndex(std::uint32_t index) override;
    std::uint32_t EnumerateDBSegments(cIGZPersistDBSegment** out, std::uint32_t& count) override;
    void EnumerateDBSegments(bool (*callback)(cIGZPersistDBSegment*, void*), void* context) override;
    bool OpenDBRecord(const cGZPersistResourceKey& key, cIGZPersistDBRecord** record, bool write) override;
    bool CloseDBRecord(const cGZPersistResourceKey& key, cIGZPersistDBRecord** record) override;
    bool AddCacheStrategy(cIGZPersistCacheStrategy* strategy) override;
    bool RemoveCacheStrategy(cIGZPersistCacheStrategy* strategy) override;
    bool IsGarbageCollectionActive() override;
    void SetGarbageCollectionActive(bool active) override;
    bool ForceGarbageCollection() override;

private:
    bool FindCached(const cGZPersistResourceKey& key, cIGZPersistResource** out);   // with cacheMutex_; one reference
    bool GetForTheDrawing(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags, cIGZUnknown* owner);
    void DropUnheld();
    bool AddResourceToCache(const cGZPersistResourceKey& key, cIGZPersistResource* resource);
    bool CreateNewResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags,
                           cIGZUnknown* owner);
    bool CreateAndSerialize(const cGZPersistResourceKey& key, std::uint32_t iid, void** out, std::uint32_t flags,
                            cIGZUnknown* owner);
    bool ReadRecord(const cGZPersistResourceKey& key, cIGZPersistResourceFactory* factory,
                    cIGZPersistDBSegment* segment, std::uint32_t iid, void** out, std::uint32_t flags,
                    cIGZUnknown* owner);

    // The order of the locks: cacheMutex_, then a strategy's own; segmentMutex_, then a segment's own (a folder's, then its files') only
    // where a segment leaves the list: a look-up asks the segments without the list's lock (Segments). No other two are held together
    // (Shutdown takes all three of the manager's at once), and nobody loads while holding one: whoever waits for a lock here waits for a
    // look-up or a change of a list, never for a file, an unpacking, a parse or the records that a load asks for in turn (an exemplar's
    // parent cohort, its patches). There is no mark "is being loaded" to wait for either: two threads that want one key at once both load
    // it, and the first one's object stays. Known limits: a record that asks for itself while it is read (a cohort that names itself as its
    // parent) is not noticed; segments are closed and the manager is shut down only by the city's owner, with nobody loading.
    // The factories and the list of segments are looked up without their lock (Published), which only who changes them takes: where the game starts and a
    // city comes, goes or is saved.
    cGZResourceMutex factoryMutex_, segmentMutex_, cacheMutex_, counterMutex_;
    // The main thread without the city (built-in mod "simthread") has a cache of its own, with its own copy of what it asks for: neither it nor the
    // simulation waits for the other's look-up, nor for a collection. After each collection it drops there what nobody holds. Only a key that no file
    // has, of a type that somebody registered or made a resource of, is looked for in the city's cache.
    // Main thread only. Known limit: a resource a plug-in registers under a key that a file has too is seen by the simulation, while the drawing keeps
    // the file's. The game itself registers none like that.
    std::map<cGZPersistResourceKey, cIGZPersistResource*, cGZPersistResourceKeyOrder> drawings_;
    std::atomic<std::uint32_t> collections_{0};
    std::uint32_t droppedAt_ = 0;   // main thread only: the collection after which it last dropped
    std::atomic<std::uint64_t> registeredTypes_{0};   // a bit per type, shared by types
    // Known limit: a type that shares a registered one's bit of 64 and cannot be read reaches the cache's lock too; the drawing asks for none.
    static std::uint64_t TypeBit(std::uint32_t type) { return std::uint64_t{1} << (type * 0x9e3779b1u >> 26); }
    struct Factories {
        std::unordered_map<std::uint32_t, std::uint32_t> typeToClass;        // resource type -> class id
        std::map<std::uint32_t, cRZAutoRefCount<cIGZPersistResourceFactory>> byClass;   // class id -> factory
    };
    platform::Published<Factories> factories_;
    friend struct platform::CountedLocksTest;
    std::deque<cIGZPersistDBSegment*> segments_;                              // front shadows back
    using SegmentList = std::vector<cRZAutoRefCount<cIGZPersistDBSegment>>;
    std::shared_ptr<const SegmentList> Segments(const cGZPersistResourceKey& key = {});   // as they are now, to ask without the lock
    platform::Published<std::shared_ptr<const SegmentList>> asked_;           // null after a change: the next look-up makes it
    void SegmentsChanged();                                                   // these two with segmentMutex_
    bool TakeOut(cIGZPersistDBSegment& segment);
    std::list<cRZAutoRefCount<cIGZPersistCacheStrategy>> strategies_;
    std::uint32_t newResourceGroup_ = 0;
    std::uint32_t newResourceCounter_ = 0xffff;
};
