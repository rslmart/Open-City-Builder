#include "gz/cGZPersistDBSegment.h"

#include "gz/NotedLock.h"
#include "gz/cGZPersistDBSerialRecord.h"

bool cGZPersistDBSegment::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZPersistDBSegment) {
        *out = static_cast<cIGZPersistDBSegment*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cGZPersistDBSegment::AddRef() { return ++refCount_; }

std::uint32_t cGZPersistDBSegment::Release() {
    std::uint32_t now = refCount_;
    while (now > 1)
        if (refCount_.compare_exchange_weak(now, now - 1)) return now - 1;
    FinalRelease();   // the count stays 1 meanwhile: closing may take and drop references
    return 0;
}

#define LOCKED_FOR(key, call)                                \
    const NotedLock guard(mutex_, "a segment", key);         \
    return call
#define LOCKED(call)                                         \
    const std::lock_guard guard(mutex_);                     \
    return call

bool cGZPersistDBSegment::TestForRecord(const cGZPersistResourceKey& key) { LOCKED_FOR(key, DoTestForRecord(key)); }
std::uint32_t cGZPersistDBSegment::GetRecordSize(const cGZPersistResourceKey& key) { LOCKED(DoGetRecordSize(key)); }
bool cGZPersistDBSegment::OpenRecord(const cGZPersistResourceKey& key, cIGZPersistDBRecord** record, std::uint32_t flags) {
    LOCKED_FOR(key, DoOpenRecord(key, record, flags));
}
bool cGZPersistDBSegment::CreateNewRecord(const cGZPersistResourceKey& key, cIGZPersistDBRecord** record) {
    LOCKED(DoCreateNewRecord(key, record));
}
static bool CloseNotListed(cIGZPersistDBRecord* record) {   // the record's reference to its segment may be the last
    if (!(record->GetAccessFlags() & kGZRecordNotListed)) return false;
    static_cast<cGZPersistDBSerialRecord*>(record)->DoPostClose();
    return true;
}
bool cGZPersistDBSegment::CloseRecord(cIGZPersistDBRecord* record) {
    if (CloseNotListed(record)) return true;
    LOCKED_FOR(record->GetKey(), DoCloseRecord(record));
}
bool cGZPersistDBSegment::AbortRecord(cIGZPersistDBRecord* record) {
    if (CloseNotListed(record)) return true;
    LOCKED(DoAbortRecord(record));
}
bool cGZPersistDBSegment::DeleteRecord(const cGZPersistResourceKey& key) { LOCKED(DoDeleteRecord(key)); }
std::uint32_t cGZPersistDBSegment::ReadRecord(const cGZPersistResourceKey& key, void* buffer, std::uint32_t& size) {
    LOCKED(DoReadRecord(key, buffer, size));
}
bool cGZPersistDBSegment::WriteRecord(const cGZPersistResourceKey& key, void* buffer, std::uint32_t size) {
    LOCKED(DoWriteRecord(key, buffer, size));
}

bool cGZPersistDBSegment::CloseRecord(cIGZPersistDBRecord** record) {
    cIGZPersistDBRecord* r = *record;
    bool ok = CloseRecord(r);
    if (ok) r->Release();
    return ok;
}

bool cGZPersistDBSegment::AbortRecord(cIGZPersistDBRecord** record) {
    cIGZPersistDBRecord* r = *record;
    bool ok = AbortRecord(r);
    if (ok) r->Release();
    return ok;
}

bool cGZPersistDBSegment::GetResourceKeyList(cIGZPersistResourceKeyList& list) {
    return GetResourceKeyList(&list, nullptr) != 0;
}
