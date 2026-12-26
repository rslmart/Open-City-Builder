#include "gz/cGZPersistResourceManager.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

#include "gz/NotedLock.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"

// =============================================================================== resource base

bool cGZPersistResource::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZPersistResource) {
        *out = static_cast<cIGZPersistResource*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cGZPersistResource::Release() {
    std::int32_t now = --refCount_;
    if (now == 0) {
        delete this;
        return 0;
    }
    return static_cast<std::uint32_t>(now);
}

// ============================================================================== factory base

bool cGZPersistResourceFactory::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZPersistResourceFactory) {
        *out = static_cast<cIGZPersistResourceFactory*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cGZPersistResourceFactory::Release() {
    if (const std::uint32_t before = refCount_.fetch_sub(1); before > 1) return before - 1;
    delete this;
    return 0;
}

bool cGZPersistResourceFactory::Read(cIGZPersistResource& resource, cIGZPersistDBRecord& record) {
    void* raw = nullptr;
    if (!record.QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw)) return false;
    auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
    bool ok = SerialRead(resource, *serial);
    serial->Release();
    return ok;
}

bool cGZPersistResourceFactory::Write(const cIGZPersistResource& resource, cIGZPersistDBRecord& record) {
    std::lock_guard<std::recursive_mutex> guard(writeMutex_);
    void* raw = nullptr;
    if (!record.QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw)) return false;
    auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
    bool ok = SerialWrite(const_cast<cIGZPersistResource&>(resource), *serial);
    serial->Release();
    return ok;
}

bool cGZPersistResourceFactory::CreateInstance(cIGZPersistDBRecord& record, std::uint32_t iid, void** out,
                                               std::uint32_t flags, cIGZUnknown* owner) {
    void* raw = nullptr;
    bool created;
    if (flags == 0 && owner == nullptr)
        created = CreateInstance(record.GetKey().type, kGZIID_cIGZPersistResource, &raw);
    else
        created = CreateInstance(record.GetKey().type, kGZIID_cIGZPersistResource, &raw, flags, owner);
    if (!created) return false;
    auto* resource = static_cast<cIGZPersistResource*>(raw);
    resource->SetKey(record.GetKey());
    bool ok = Read(*resource, record) && resource->QueryInterface(iid, out);
    resource->Release();
    return ok;
}

// ================================================================================ binary blob

bool cGZPersistBinaryResource::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZPersistBinaryResource) {
        *out = static_cast<cIGZPersistBinaryResource*>(this);
        AddRef();
        return true;
    }
    return cGZPersistResource::QueryInterface(iid, out);
}

bool cGZPersistBinaryResource::SetData(const void* data, std::uint32_t length) {
    data_.clear();
    if (data && length) data_.assign(static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + length);
    return true;
}

bool cGZPersistBinaryResourceFactory::CreateInstance(std::uint32_t type, std::uint32_t iid, void** out) {
    if (type != kGZResourceTypeBinary) return false;
    auto* resource = new cGZPersistBinaryResource();
    resource->AddRef();
    bool ok = resource->QueryInterface(iid, out);
    resource->Release();
    return ok;
}

bool cGZPersistBinaryResourceFactory::SerialRead(cIGZPersistResource& resource, cIGZPersistDBSerialRecord& record) {
    if (resource.GetType() != kGZResourceTypeBinary) return false;
    void* raw = nullptr;
    if (!resource.QueryInterface(kGZIID_cIGZPersistBinaryResource, &raw)) return false;
    auto* blob = static_cast<cIGZPersistBinaryResource*>(raw);
    std::uint32_t size = record.GetSize();
    bool ok;
    if (size == 0) {
        ok = blob->SetData(nullptr, 0);
    } else {
        std::vector<std::uint8_t> bytes(size);
        ok = record.GetFieldVoid(bytes.data(), size) && blob->SetData(bytes.data(), size);
    }
    blob->Release();
    return ok;
}

bool cGZPersistBinaryResourceFactory::SerialWrite(cIGZPersistResource& resource, cIGZPersistDBSerialRecord& record) {
    if (resource.GetType() != kGZResourceTypeBinary) return false;
    void* raw = nullptr;
    if (!resource.QueryInterface(kGZIID_cIGZPersistBinaryResource, &raw)) return false;
    auto* blob = static_cast<cIGZPersistBinaryResource*>(raw);
    void* data = blob->GetData();
    std::uint32_t length = blob->GetDataLength();
    bool ok = false;
    if (data && length) ok = record.SetFieldVoid(data, length);
    else if (!data && !length) ok = true;               // an empty blob writes an empty record
    // (data xor length set: the original reports failure)
    blob->Release();
    return ok;
}

// ============================================================================= cache strategy

bool cGZPersistCacheStrategyBasic::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZPersistCacheStrategy) {
        *out = static_cast<cIGZPersistCacheStrategy*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cGZPersistCacheStrategyBasic::AddRef() {
    const std::lock_guard guard(stateMutex_);
    return static_cast<std::uint32_t>(++refCount_);
}

std::uint32_t cGZPersistCacheStrategyBasic::Release() {
    std::unique_lock guard(stateMutex_);
    if (refCount_ < 2) {
        guard.unlock();
        delete this;
        return 0;
    }
    return static_cast<std::uint32_t>(--refCount_);
}

void cGZPersistCacheStrategyBasic::Shutdown() {
    const std::lock_guard guard(cacheMutex_);
    FlushCache();
}

void cGZPersistCacheStrategyBasic::FlushCache() {
    for (auto& [key, resource] : cache_) {
        (void)key;
        if (resource) resource->Release();
    }
    cache_.clear();
}

void cGZPersistCacheStrategyBasic::SetKeyFilter(cIGZPersistResourceKeyFilter* filter) { filter_ = filter; }

bool cGZPersistCacheStrategyBasic::GetResource(const cGZPersistResourceKey& key, cIGZPersistResource** out) {
    const std::lock_guard guard(cacheMutex_);
    auto it = cache_.find(key);
    if (it == cache_.end() || !it->second) return false;
    *out = it->second;
    it->second->AddRef();
    return true;
}

bool cGZPersistCacheStrategyBasic::CacheResource(const cGZPersistResourceKey& key, cIGZPersistResource& resource) {
    const std::lock_guard guard(cacheMutex_);
    if (cache_.find(key) != cache_.end()) return false;
    resource.AddRef();
    resource.SetKey(key);
    cache_.emplace(key, &resource);
    return true;
}

bool cGZPersistCacheStrategyBasic::UncacheResource(const cGZPersistResourceKey& key) {
    const std::lock_guard guard(cacheMutex_);
    auto it = cache_.find(key);
    if (it == cache_.end()) return false;
    cIGZPersistResource* resource = it->second;
    cache_.erase(it);
    if (resource) resource->Release();
    return true;
}

bool cGZPersistCacheStrategyBasic::HasCachedResource(const cGZPersistResourceKey& key) {
    const std::lock_guard guard(cacheMutex_);
    return cache_.find(key) != cache_.end();
}

bool cGZPersistCacheStrategyBasic::CanCacheResource(const cGZPersistResourceKey& key) {
    return filter_ ? filter_->IsKeyIncluded(key) : true;
}

std::uint32_t cGZPersistCacheStrategyBasic::GetCachedResourceList(cIGZPersistResourceKeyList* list,
                                                                  cIGZPersistResourceKeyFilter* filter) {
    const std::lock_guard guard(cacheMutex_);
    std::uint32_t count = 0;
    for (const auto& [key, resource] : cache_) {
        (void)resource;
        if (filter_ && !filter_->IsKeyIncluded(key)) continue;
        if (filter && !filter->IsKeyIncluded(key)) continue;
        if (list) list->Insert(key);
        ++count;
    }
    return count;
}

std::uint32_t cGZPersistCacheStrategyBasic::GetCachedResourceListForType(cIGZPersistResourceKeyList* list,
                                                                         std::uint32_t type) {
    cGZPersistResourceKeyFilterByType filter(type);
    filter.AddRef();
    return GetCachedResourceList(list, &filter);
}

bool cGZPersistCacheStrategyBasic::IsGarbageCollectionActive() {
    const std::lock_guard guard(stateMutex_);
    return gcActive_;
}

void cGZPersistCacheStrategyBasic::SetGarbageCollectionActive(bool active) {
    const std::lock_guard guard(stateMutex_);
    gcActive_ = active;
}

bool cGZPersistCacheStrategyBasic::OnIdle(std::uint32_t) {
    if (gcActive_) {
        std::int32_t previous = idleCounter_++;
        if (previous > 0x7f) {
            idleCounter_ = 0;
            GarbageCollect();
        }
    }
    return true;
}

bool cGZPersistCacheStrategyBasic::ForceGarbageCollection(cGZCollection* collection) {
    std::uint32_t passes = 0;
    for (; passes < 8; ++passes)
        if (!GarbageCollect(collection)) return passes != 0;
    return true;
}

// The pause is for whoever waits: a lock taken again at once may never reach them.
void cGZCollection::LetOthers() {
    EndHold();
    lock.unlock();
    std::this_thread::sleep_for(std::chrono::microseconds(100));
    lock.lock();
    since = platform::PerfNowMs();
}

static void ReleaseOnMainSide(cIGZPersistResource* resource) {
    if (!platform::OnSimThread()) resource->Release();
    else LateReleases().Add(resource);
}

// A cached resource whose only reference is the cache's own is dropped. Between two pieces (cGZCollection) the cache may change: the pass goes
// on behind the last key it looked at, there or not. What was asked for meanwhile and is still held stays; what was added behind it is looked
// at, what was added before it waits for the next pass. No second collection comes meanwhile: only the city's owner collects, and it is here.
bool cGZPersistCacheStrategyBasic::GarbageCollect(cGZCollection* collection) {
    std::unique_lock guard(cacheMutex_);
    std::uint32_t released = 0, looks = 0;
    for (auto it = cache_.begin(); it != cache_.end();) {
        const cGZPersistResourceKey key = it->first;
        cIGZPersistResource* resource = it->second;
        ++looks;
        if (resource && resource->GetRefCount() < 2) {
            ReleaseOnMainSide(resource);
            ++released;
            it = cache_.erase(it);
        } else {
            ++it;
        }
        if (collection && collection->PieceOver()) {
            guard.unlock();
            collection->LetOthers();
            guard.lock();
            it = cache_.upper_bound(key);
        }
    }
    if (collection) {
        ++collection->passes;
        collection->looks += looks;
        collection->released += released;
    }
    return released != 0;
}

// ===================================================================================== manager

cGZPersistResourceManager::cGZPersistResourceManager() : cRZSystemService(0x056b906e, 1000000) {
    AddCacheStrategy(new cGZPersistCacheStrategyBasic());   // the list holds the only reference
}

bool cGZPersistResourceManager::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_PersistResourceManager) {
        *out = static_cast<cIGZPersistResourceManager*>(this);
        AddRef();
        return true;
    }
    return cRZSystemService::QueryInterface(iid, out);
}

bool cGZPersistResourceManager::Shutdown() {
    std::scoped_lock guard(cacheMutex_, factoryMutex_, segmentMutex_);
    const platform::LookUps::Change change(lookUps_);
    for (auto& strategy : strategies_) strategy->Shutdown();
    factories_.clear();
    typeToClass_.clear();
    for (cIGZPersistDBSegment* segment : segments_) segment->Release();
    segments_.clear();
    asked_.reset();
    for (const auto& [key, resource] : drawings_) resource->Release();
    drawings_.clear();
    return true;
}

bool cGZPersistResourceManager::OnIdle(std::uint32_t elapsed) {
    const std::lock_guard guard(cacheMutex_);
    bool any = false;
    for (auto& strategy : strategies_) any |= strategy->OnIdle(elapsed);
    return any;
}

// ------------------------------------------------------------------------------- segments

// The next look-up makes the new list: a start registers many in a row. With the simulation thread it is ready at once, so no picture and no step
// comes for it to the lock (a save closes the city's file and registers it again).
void cGZPersistResourceManager::SegmentsChanged() {
    std::shared_ptr<const SegmentList> next;
    if (platform::CitySimBeside()) next = std::make_shared<const SegmentList>(segments_.begin(), segments_.end());
    const platform::LookUps::Change change(lookUps_);
    asked_.swap(next);
}

bool cGZPersistResourceManager::TakeOut(cIGZPersistDBSegment& segment) {
    const auto it = std::find(segments_.begin(), segments_.end(), &segment);
    if (it == segments_.end()) return false;
    segments_.erase(it);
    segment.Release();
    return true;
}

bool cGZPersistResourceManager::RegisterDBSegmentFront(cIGZPersistDBSegment& segment) {
    const std::lock_guard guard(segmentMutex_);
    segment.AddRef();
    TakeOut(segment);   // never twice
    segments_.push_front(&segment);
    SegmentsChanged();
    return true;
}

bool cGZPersistResourceManager::RegisterDBSegmentBack(cIGZPersistDBSegment& segment) {
    const std::lock_guard guard(segmentMutex_);
    segment.AddRef();
    TakeOut(segment);
    segments_.push_back(&segment);
    SegmentsChanged();
    return true;
}

bool cGZPersistResourceManager::UnregisterDBSegment(cIGZPersistDBSegment& segment) {
    const std::lock_guard guard(segmentMutex_);
    if (!TakeOut(segment)) return false;
    SegmentsChanged();
    return true;
}

bool cGZPersistResourceManager::TestDBSegment(cIGZPersistDBSegment& segment) {
    const std::lock_guard guard(segmentMutex_);
    return std::find(segments_.begin(), segments_.end(), &segment) != segments_.end();
}

std::shared_ptr<const cGZPersistResourceManager::SegmentList> cGZPersistResourceManager::Segments(const cGZPersistResourceKey& key) {
    std::shared_ptr<const SegmentList> now;
    lookUps_.Look([&] { now = asked_; });
    if (now) return now;
    const NotedLock guard(segmentMutex_, "the segments", key);
    if (!asked_) {
        now = std::make_shared<const SegmentList>(segments_.begin(), segments_.end());
        const platform::LookUps::Change change(lookUps_);
        asked_ = now;
    }
    return asked_;
}

bool cGZPersistResourceManager::FindDBSegment(const cGZPersistResourceKey& key, cIGZPersistDBSegment** out) {
    const auto segments = Segments(key);
    *out = nullptr;
    for (const auto& segment : *segments) {
        if (segment->TestForRecord(key)) {
            *out = segment;
            segment->AddRef();
            return true;
        }
    }
    return false;
}

bool cGZPersistResourceManager::FindDBSegment(std::uint32_t segmentId, cIGZPersistDBSegment** out) {
    const std::lock_guard guard(segmentMutex_);
    *out = nullptr;
    for (cIGZPersistDBSegment* segment : segments_) {
        if (segment->GetSegmentID() == segmentId) {
            *out = segment;
            segment->AddRef();
            return true;
        }
    }
    return false;
}

std::uint32_t cGZPersistResourceManager::GetSegmentCount() {
    const std::lock_guard guard(segmentMutex_);
    return static_cast<std::uint32_t>(segments_.size());
}

cIGZPersistDBSegment* cGZPersistResourceManager::GetSegmentByIndex(std::uint32_t index) {
    const std::lock_guard guard(segmentMutex_);
    return index < segments_.size() ? segments_[index] : nullptr;
}

std::uint32_t cGZPersistResourceManager::EnumerateDBSegments(cIGZPersistDBSegment** out, std::uint32_t& count) {
    std::uint32_t total = static_cast<std::uint32_t>(segments_.size());
    if (out && count != 0) {
        std::uint32_t n = std::min(count, total);
        count = 0;
        for (std::uint32_t i = 0; i < n; ++i) {
            out[i] = segments_[i];
            out[i]->AddRef();
            ++count;
        }
    }
    return total;
}

void cGZPersistResourceManager::EnumerateDBSegments(bool (*callback)(cIGZPersistDBSegment*, void*), void* context) {
    if (!callback) return;
    for (cIGZPersistDBSegment* segment : segments_)
        if (!callback(segment, context)) return;
}

bool cGZPersistResourceManager::OpenDBRecord(const cGZPersistResourceKey& key, cIGZPersistDBRecord** record,
                                             bool write) {
    cIGZPersistDBSegment* segment = nullptr;
    if (!FindDBSegment(key, &segment)) return false;
    bool ok = segment->OpenRecord(key, record, write ? 3u : 1u);
    segment->Release();
    return ok;
}

bool cGZPersistResourceManager::CloseDBRecord(const cGZPersistResourceKey&, cIGZPersistDBRecord** record) {
    bool ok = (*record)->Close();
    (*record)->Release();
    return ok;
}

// ------------------------------------------------------------------------------- factories

namespace {
cGZPersistResourceManager::ClassCreator g_classCreator = nullptr;
}

void cGZPersistResourceManager::SetClassCreator(ClassCreator creator) { g_classCreator = creator; }

// Without a factory the class id is asked of the COM director; a class already registered keeps its factory, so
// one factory serves every type registered under its class.
bool cGZPersistResourceManager::RegisterObjectFactory(std::uint32_t classId, std::uint32_t type,
                                                      cIGZPersistResourceFactory* factory) {
    const std::lock_guard guard(factoryMutex_);
    const platform::LookUps::Change change(lookUps_);
    if (!factory) {
        if (factories_.find(classId) == factories_.end()) {
            void* raw = nullptr;
            if (!g_classCreator || !g_classCreator(classId, kGZIID_cIGZPersistResourceFactory, &raw) || !raw) return false;
            auto* created = static_cast<cIGZPersistResourceFactory*>(raw);
            factories_[classId] = cRZAutoRefCount<cIGZPersistResourceFactory>(created);
            created->Release();   // the creator's reference
        }
        typeToClass_[type] = classId;
        return true;
    }
    typeToClass_[type] = classId;
    factories_[classId] = cRZAutoRefCount<cIGZPersistResourceFactory>(factory);
    return true;
}

bool cGZPersistResourceManager::UnregisterObjectFactory(std::uint32_t classId) {
    const std::lock_guard guard(factoryMutex_);
    const platform::LookUps::Change change(lookUps_);
    auto it = factories_.find(classId);
    if (it == factories_.end()) return false;
    factories_.erase(it);
    for (auto t = typeToClass_.begin(); t != typeToClass_.end();)
        t = (t->second == classId) ? typeToClass_.erase(t) : std::next(t);
    return true;
}

bool cGZPersistResourceManager::FindObjectFactory(std::uint32_t type, cIGZPersistResourceFactory** out) {
    bool found = false;
    const auto look = [&] {
        const auto t = typeToClass_.find(type);
        if (t == typeToClass_.end()) return;
        const auto f = factories_.find(t->second);
        if (f == factories_.end()) return;
        *out = f->second.get();
        (*out)->AddRef();
        found = true;
    };
    if (!lookUps_.Look(look)) {
        const std::lock_guard guard(factoryMutex_);
        look();
    }
    return found;
}

void cGZPersistResourceManager::FindObjectFactory(cIGZPersistResource& resource, cIGZPersistResourceFactory** out) {
    FindObjectFactory(resource.GetType(), out);
}

void cGZPersistResourceManager::FindObjectFactory(const cGZPersistResourceKey& key, cIGZPersistResourceFactory** out) {
    FindObjectFactory(key.type, out);
}

std::uint32_t cGZPersistResourceManager::GetFactoryCount() {
    const std::lock_guard guard(factoryMutex_);
    return static_cast<std::uint32_t>(factories_.size());
}

cIGZPersistResourceFactory* cGZPersistResourceManager::GetFactoryByIndex(std::uint32_t index) {
    const std::lock_guard guard(factoryMutex_);
    if (index >= factories_.size()) return nullptr;
    auto it = factories_.begin();
    std::advance(it, index);
    return it->second.get();
}

// ------------------------------------------------------------------------------- resources

bool cGZPersistResourceManager::FindCached(const cGZPersistResourceKey& key, cIGZPersistResource** out) {
    for (auto& strategy : strategies_)
        if (strategy->GetResource(key, out)) return true;
    return false;
}

bool cGZPersistResourceManager::AddResourceToCache(const cGZPersistResourceKey& key, cIGZPersistResource* resource) {
    for (auto& strategy : strategies_) {
        if (strategy->CanCacheResource(key)) {
            strategy->CacheResource(key, *resource);
            return true;
        }
    }
    return false;
}

bool cGZPersistResourceManager::ReadRecord(const cGZPersistResourceKey& key, cIGZPersistResourceFactory* factory,
                                           cIGZPersistDBSegment* segment, std::uint32_t iid, void** out,
                                           std::uint32_t flags, cIGZUnknown* owner) {
    cIGZPersistDBRecord* record = nullptr;
    if (!segment->OpenRecord(key, &record, 1)) {
        if (record) segment->CloseRecord(&record);
        return false;
    }
    void* raw = nullptr;
    if (factory->CreateInstance(*record, kGZIID_cIGZPersistResource, &raw, flags, owner)) {
        auto* resource = static_cast<cIGZPersistResource*>(raw);
        resource->SetKey(key);
        bool ok = resource->QueryInterface(iid, out);
        segment->CloseRecord(record);
        record->Release();
        resource->Release();
        return ok;
    }
    segment->CloseRecord(record);
    record->Release();   // port: whatever the close says: a package closed meanwhile knows no record
    return false;
}

bool cGZPersistResourceManager::CreateAndSerialize(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                                   std::uint32_t flags, cIGZUnknown* owner) {
    cIGZPersistResourceFactory* factory = nullptr;
    if (!FindObjectFactory(key.type, &factory)) return false;
    cIGZPersistDBSegment* segment = nullptr;
    bool ok = false;
    if (FindDBSegment(key, &segment)) {
        ok = ReadRecord(key, factory, segment, iid, out, flags, owner);
        segment->Release();
    }
    factory->Release();
    return ok;
}

bool cGZPersistResourceManager::CreateNewResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                                  std::uint32_t flags, cIGZUnknown* owner) {
    cIGZPersistResourceFactory* factory = nullptr;
    if (!FindObjectFactory(key.type, &factory)) return false;
    bool ok = factory->CreateInstance(key.type, iid, out, flags, owner);
    factory->Release();
    return ok;
}

bool cGZPersistResourceManager::GetResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                            std::uint32_t flags, cIGZUnknown* owner) {
    if (platform::OnMainThread() && !platform::OwnsCityLock()) return GetForTheDrawing(key, iid, out, flags, owner);
    cIGZPersistResource* resource = nullptr;
    cIGZPersistResource* loaded = nullptr;
    const auto handOut = [&] {   // with cacheMutex_: not every resource counts its references for two threads
        const bool ok = resource->QueryInterface(iid, out);
        resource->Release();
        return ok;
    };
    {
        const NotedLock guard(cacheMutex_, "the resource cache", key);
        if (FindCached(key, &resource)) return handOut();
    }
    void* raw = nullptr;
    if (!CreateAndSerialize(key, kGZIID_cIGZPersistResource, &raw, flags, owner)) return false;
    loaded = static_cast<cIGZPersistResource*>(raw);
    bool ok;
    {
        const NotedLock guard(cacheMutex_, "the resource cache", key);
        if (!FindCached(key, &resource)) {
            AddResourceToCache(key, loaded);
            std::swap(resource, loaded);
        }
        ok = handOut();
    }
    if (loaded) ReleaseOnMainSide(loaded);   // another thread had loaded the key meanwhile
    return ok;
}

bool cGZPersistResourceManager::GetForTheDrawing(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                                 std::uint32_t flags, cIGZUnknown* owner) {
    if (droppedAt_ != collections_) DropUnheld();
    auto it = drawings_.find(key);
    if (it == drawings_.end()) {
        void* raw = nullptr;
        if (!CreateAndSerialize(key, kGZIID_cIGZPersistResource, &raw, flags, owner)) {
            if (!(registeredTypes_ & TypeBit(key.type))) return false;
            const NotedLock guard(cacheMutex_, "the resource cache", key);
            cIGZPersistResource* resource = nullptr;
            if (!FindCached(key, &resource)) return false;
            const bool ok = resource->QueryInterface(iid, out);
            resource->Release();
            return ok;
        }
        auto* resource = static_cast<cIGZPersistResource*>(raw);
        const auto placed = drawings_.emplace(key, resource);
        if (!placed.second) resource->Release();   // a record that asks for itself
        it = placed.first;
    }
    return it->second->QueryInterface(iid, out);
}

void cGZPersistResourceManager::DropUnheld() {   // main thread; again while something goes: an exemplar holds its parent
    droppedAt_ = collections_;
    for (std::size_t before = drawings_.size() + 1; drawings_.size() < before;) {
        before = drawings_.size();
        for (auto it = drawings_.begin(); it != drawings_.end();) {
            if (it->second->GetRefCount() > 1) { ++it; continue; }
            it->second->Release();
            it = drawings_.erase(it);
        }
    }
}

bool cGZPersistResourceManager::GetPrivateResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                                   std::uint32_t flags, cIGZUnknown* owner) {
    void* raw = nullptr;
    if (!CreateAndSerialize(key, kGZIID_cIGZPersistResource, &raw, flags, owner)) return false;
    auto* resource = static_cast<cIGZPersistResource*>(raw);
    bool ok = resource->QueryInterface(iid, out);
    resource->Release();
    return ok;
}

bool cGZPersistResourceManager::GetNewResource(const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                               std::uint32_t flags, cIGZUnknown* owner) {
    void* raw = nullptr;
    if (!CreateNewResource(key, kGZIID_cIGZPersistResource, &raw, flags, owner)) return false;
    auto* resource = static_cast<cIGZPersistResource*>(raw);
    resource->SetKey(key);
    registeredTypes_ |= TypeBit(key.type);
    const std::lock_guard guard(cacheMutex_);
    bool ok = resource->QueryInterface(iid, out);
    if (ok) AddResourceToCache(key, resource);
    resource->Release();
    return ok;
}

bool cGZPersistResourceManager::GetNewResource(std::uint32_t type, std::uint32_t iid, void** out,
                                               std::uint32_t flags, cIGZUnknown* owner) {
    cGZPersistResourceKey key;
    {
        const std::lock_guard counterGuard(counterMutex_);
        key = {type, newResourceGroup_, newResourceCounter_++};
    }
    return GetNewResource(key, iid, out, flags, owner);
}

void cGZPersistResourceManager::RegisterResource(const cGZPersistResourceKey& key, cIGZPersistResource& resource) {
    resource.SetKey(key);
    RegisterResource(&resource);
}

bool cGZPersistResourceManager::RegisterResource(cIGZPersistResource* resource) {
    if (!resource) return false;
    registeredTypes_ |= TypeBit(resource->GetType());
    const std::lock_guard guard(cacheMutex_);
    cGZPersistResourceKey key = resource->GetKey();
    if (HasRegisteredResource(key)) return true;
    return AddResourceToCache(key, resource);
}

bool cGZPersistResourceManager::UnregisterResource(const cGZPersistResourceKey& key) {
    const std::lock_guard guard(cacheMutex_);
    bool removed = false;
    for (auto& strategy : strategies_) {
        if (strategy->HasCachedResource(key)) removed = strategy->UncacheResource(key);
        if (removed) break;
    }
    return removed;
}

bool cGZPersistResourceManager::HasRegisteredResource(const cGZPersistResourceKey& key) {
    const std::lock_guard guard(cacheMutex_);
    for (auto& strategy : strategies_)
        if (strategy->HasCachedResource(key)) return true;
    return false;
}

bool cGZPersistResourceManager::Save(const cGZPersistResourceKey& key, cIGZPersistDBSegment& segment) {
    void* raw = nullptr;
    if (!GetResource(key, kGZIID_cIGZPersistResource, &raw, 0, nullptr)) return false;
    auto* resource = static_cast<cIGZPersistResource*>(raw);
    bool ok = SaveResource(resource, key, segment);
    resource->Release();
    return ok;
}

bool cGZPersistResourceManager::Save(cIGZPersistResourceKeyList& keys, cIGZPersistDBSegment& segment) {
    bool all = true;
    for (std::uint32_t i = 0, n = keys.Size(); i < n; ++i)
        if (!Save(*keys.GetKey(i), segment)) all = false;
    return all;
}

bool cGZPersistResourceManager::SaveResource(cIGZPersistResource* resource, const cGZPersistResourceKey& key,
                                             cIGZPersistDBSegment& segment) {
    cIGZPersistDBRecord* record = nullptr;
    bool opened;
    if (segment.TestForRecord(resource->GetKey())) opened = segment.OpenRecord(resource->GetKey(), &record, 3);
    else opened = segment.CreateNewRecord(key, &record);
    bool result = false;
    if (opened) {
        result = true;   // (sic) success is reported even when no factory can write the resource
        cIGZPersistResourceFactory* factory = nullptr;
        if (FindObjectFactory(resource->GetType(), &factory)) {
            if (factory->Write(*resource, *record)) {
                if (segment.CloseRecord(&record)) record = nullptr;
            }
            factory->Release();
        }
    }
    if (record) segment.AbortRecord(&record);
    return result;
}

bool cGZPersistResourceManager::TestForKey(cGZPersistResourceKey& key) {
    const auto segments = Segments(key);
    for (const auto& segment : *segments)
        if (segment->TestForRecord(key)) return true;
    return false;
}

std::uint32_t cGZPersistResourceManager::GetResourceList(cIGZPersistResourceKeyList** list,
                                                         cIGZPersistResourceKeyFilter* filter) {
    const std::lock_guard guard(cacheMutex_);
    auto* keys = new cGZPersistResourceKeyList();
    keys->AddRef();
    *list = keys;
    std::uint32_t total = 0;
    for (auto& strategy : strategies_) total += strategy->GetCachedResourceList(keys, filter);
    return total;
}

std::uint32_t cGZPersistResourceManager::GetResourceListForType(cIGZPersistResourceKeyList** list,
                                                                std::uint32_t type) {
    cGZPersistResourceKeyFilterByType filter(type);
    filter.AddRef();
    return GetResourceList(list, &filter);
}

std::uint32_t cGZPersistResourceManager::GetAvailableResourceList(cIGZPersistResourceKeyList** list,
                                                                  cIGZPersistResourceKeyFilter* filter) {
    const auto segments = Segments();   // the filter is asked without the lock
    auto* keys = new cGZPersistResourceKeyList();
    keys->AddRef();
    *list = keys;
    std::uint32_t total = 0;
    for (const auto& segment : *segments) total += segment->GetResourceKeyList(keys, filter);
    return total;
}

std::uint32_t cGZPersistResourceManager::GetAvailableResourceListForType(cIGZPersistResourceKeyList** list,
                                                                         std::uint32_t type) {
    cGZPersistResourceKeyFilterByType filter(type);
    filter.AddRef();
    return GetAvailableResourceList(list, &filter);
}

// ------------------------------------------------------------------------------- strategies

bool cGZPersistResourceManager::AddCacheStrategy(cIGZPersistCacheStrategy* strategy) {
    const std::lock_guard guard(cacheMutex_);
    for (auto& s : strategies_)
        if (s.get() == strategy) return false;
    strategies_.emplace_back(strategy);
    return true;
}

bool cGZPersistResourceManager::RemoveCacheStrategy(cIGZPersistCacheStrategy* strategy) {
    const std::lock_guard guard(cacheMutex_);
    for (auto it = strategies_.begin(); it != strategies_.end(); ++it) {
        if (it->get() == strategy) {
            strategies_.erase(it);
            return true;
        }
    }
    return false;
}

bool cGZPersistResourceManager::IsGarbageCollectionActive() {
    bool any = false;
    for (auto& strategy : strategies_) any |= strategy->IsGarbageCollectionActive();
    return any;
}

void cGZPersistResourceManager::SetGarbageCollectionActive(bool active) {
    for (auto& strategy : strategies_) strategy->SetGarbageCollectionActive(active);
}

bool cGZPersistResourceManager::ForceGarbageCollection() {
    platform::AssertCityOwner("ForceGarbageCollection");
    const double began = platform::PerfNowMs();
    cGZCollection collection{std::unique_lock(cacheMutex_), platform::OnSimThread()};
    bool any = false;
    for (auto& strategy : std::list(strategies_)) any |= strategy->ForceGarbageCollection(&collection);   // a copy: the lock is let go
    collection.EndHold();
    collection.lock.unlock();
    ++collections_;
    if (platform::OnMainThread()) DropUnheld();
    platform::PerfNote("resource collection: %u looks in %u passes, %u released, %.2f ms, longest hold %.2f ms", collection.looks, collection.passes,
                       collection.released, platform::PerfNowMs() - began, collection.longestMs);
    return any;
}
