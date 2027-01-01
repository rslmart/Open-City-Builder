#include <cstdio>
#include <cstdlib>

#include "sc4/DBSegment.h"
#include "sc4/CellKey.h"
#include "platform/CrashLog.h"
#include "platform/LiveCount.h"

#include "platform/DetTrace.h"
#include "platform/PerfLog.h"
#include "platform/SimProfile.h"

#include <algorithm>
#include <new>

#include "gz/cGZDBRecords.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "rz/cRZVariant.h"
#include "rz/nRZHash.h"

namespace sc4 {

namespace {
ISerializableFactory* g_factory = nullptr;
cIGZMessageServer2* g_messageServer = nullptr;
cIGZPersistResourceManager* g_resourceManager = nullptr;
constexpr std::uint32_t kMaxCrcSpan = 250000;
constexpr std::uint32_t kMaxObjectsPerClass = 10000000;
constexpr std::uint32_t kMaxCrcBuffer = 0x3d091;   // GetCRC refuses spans at or above this
std::uint32_t CrcSpan(std::uint32_t objectSize) { return std::min(objectSize - 8, kMaxCrcSpan); }
std::string ClassFault(std::uint32_t classId, const std::string& what) {
    char name[24];
    std::snprintf(name, sizeof name, "class %08x: ", classId);
    return name + what;
}
}  // namespace

ISerializableFactory* SerializableFactory() { return g_factory; }
void SetSerializableFactory(ISerializableFactory* f) { g_factory = f; }
cIGZMessageServer2* DBSegmentMessageServer() { return g_messageServer; }
void SetDBSegmentMessageServer(cIGZMessageServer2* s) { g_messageServer = s; }
cIGZPersistResourceManager* PersistResourceManagerService() { return g_resourceManager; }
void SetPersistResourceManagerService(cIGZPersistResourceManager* m) { g_resourceManager = m; }

// =============================================================================================
// cSC4PackedListRecord
// =============================================================================================
cSC4PackedListRecord::cSC4PackedListRecord(const cGZPersistResourceKey& key, std::vector<std::uint8_t> bytes)
    : cGZPersistDBSerialRecord(key, nullptr, true), bytes_(std::move(bytes)) {
    accessFlags_ = 1 | kGZRecordNotListed;
    list_.Open(bytes_.data(), bytes_.size(), UINT32_MAX, fault_);
}

bool cSC4PackedListRecord::Show(std::uint32_t block) try {
    if (!fault_.empty()) return false;
    if (checked_ != 0 && shown_ == block) return true;
    for (std::uint32_t next = std::min(checked_, block); next <= block; ++next) {
        Unpacked now;
        if (next < checked_) now = Unpack(next);   // a look back
        else {
            for (std::uint32_t more; ahead_.Size() <= kAhead && (more = next + static_cast<std::uint32_t>(ahead_.Size())) < list_.BlockCount();)
                ahead_.Push([this, more] { return Unpack(more); });
            now = ahead_.Take().value_or(Unpacked{{}, "block " + std::to_string(next) + ": there is not enough memory"});
        }
        fault_ = now.fault;
        if (!fault_.empty()) return false;
        plain_ = std::move(now.plain);
        shown_ = next;
        checked_ = std::max(checked_, next + 1);
    }
    return true;
} catch (const std::bad_alloc&) {
    fault_ = "there is not enough memory";
    return false;
}

cSC4PackedListRecord::Unpacked cSC4PackedListRecord::Unpack(std::uint32_t block) const {
    Unpacked out{std::vector<std::uint8_t>(list_.BlockSize(block)), {}};
    list_.Unpack(block, out.plain.data(), out.fault);
    return out;
}

bool cSC4PackedListRecord::CheckAll() { return fault_.empty() && (checked_ == list_.BlockCount() || Show(list_.BlockCount() - 1)); }

bool cSC4PackedListRecord::SeekAbsolute(std::uint32_t position) {
    if (position > GetSize()) return false;
    at_ = position;
    return true;
}

bool cSC4PackedListRecord::GetFieldVoid(void* destination, std::uint32_t byteCount) {
    if (byteCount > GetSize() - at_) return false;
    auto* to = static_cast<std::uint8_t*>(destination);
    while (byteCount != 0) {
        std::uint32_t block = shown_;   // the reads go forward, but for a look back (SC4_DUMPFAIL)
        if (at_ < list_.BlockPlace(block)) block = 0;
        while (at_ - list_.BlockPlace(block) >= list_.BlockSize(block)) ++block;
        if (!Show(block)) return false;
        const std::uint32_t from = at_ - list_.BlockPlace(block), part = std::min(byteCount, list_.BlockSize(block) - from);
        std::memcpy(to, plain_.data() + from, part);
        to += part;
        at_ += part;
        byteCount -= part;
    }
    return true;
}

// =============================================================================================
// cSC4DBSegmentIStream
// =============================================================================================
cSC4DBSegmentIStream::~cSC4DBSegmentIStream() = default;

bool cSC4DBSegmentIStream::QueryInterface(std::uint32_t iid, void** out) {
    *out = nullptr;
    if (iid == kGZIID_cISC4DBSegmentIStreamAlt || iid == kGZIID_cISC4DBSegmentIStream) {
        *out = static_cast<cISC4DBSegmentIStream*>(this);
        AddRef();
        return true;
    }
    if (iid == kGZIID_cIGZUnknown) {
        *out = static_cast<cIGZUnknown*>(static_cast<cIGZIStream*>(this));
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cSC4DBSegmentIStream::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;
    return 0;
}

bool cSC4DBSegmentIStream::Open(cISC4DBSegment* segment, const cGZPersistResourceKey& key) {
    if (!Close()) return false;
    if (segment) {
        segment_ = segment;
        cIGZPersistDBSegment* persist = segment_->AsIGZPersistDBSegment();
        cIGZPersistDBRecord* raw = nullptr;
        if (persist->OpenRecord(key, &raw, 1)) {
            record_ = nullptr;
            void* serial = nullptr;
            if (raw->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &serial)) {
                // the QueryInterface reference becomes the stream's own
                cIGZPersistDBSerialRecord* r = static_cast<cIGZPersistDBSerialRecord*>(serial);
                record_ = r;
                r->Release();
            } else {
                persist->CloseRecord(raw);
            }
        }
        if (raw) raw->Release();
    }
    ok_ = record_.get() != nullptr;
    return ok_;
}

bool cSC4DBSegmentIStream::Close() {
    if (!segment_ || !record_) return ok_;
    cIGZPersistDBSegment* persist = segment_->AsIGZPersistDBSegment();
    if (!persist->CloseRecord(record_->AsIGZPersistDBRecord())) {
        ok_ = false;
        return false;
    }
    record_ = nullptr;
    segment_ = nullptr;
    return true;
}

cSC4PackedListRecord* cSC4DBSegmentIStream::Unpack() {
    std::vector<std::uint8_t> bytes(record_->GetSize());   // no more than the file has, or a compressed record can hold (16 MB)
    if (!GetVoid(bytes.data(), static_cast<std::uint32_t>(bytes.size()))) bytes.clear();
    const cGZPersistResourceKey key = record_->AsIGZPersistDBRecord()->GetKey();
    if (!segment_->AsIGZPersistDBSegment()->CloseRecord(record_->AsIGZPersistDBRecord())) bytes.clear();
    auto* list = new cSC4PackedListRecord(key, std::move(bytes));
    record_ = list;
    return list;
}

bool cSC4DBSegmentIStream::ReadGZSerializable(cIGZSerializable** out, bool loadNow) {
    cISC4COMSerializer* serializer = segment_ ? segment_->GetCOMSerializer() : nullptr;
    if (!serializer) {
        ok_ = false;
        return false;
    }
    ok_ = ok_ && serializer->ReadGZSerializable(*this, out, loadNow);
    return ok_;
}

bool cSC4DBSegmentIStream::ReadResKey(cGZPersistResourceKey& key) {
    ok_ = ok_ && record_->GetFieldResKey(key);
    return ok_;
}

bool cSC4DBSegmentIStream::ReadVariant(cIGZVariant& variant) {
    std::uint32_t tag = 0;
    GetUint32(tag);
    if (tag == kVariantObjectTag) {
        cIGZSerializable* object = nullptr;
        if (!ReadGZSerializable(&object, false)) {
            ok_ = false;
            return false;
        }
        if (!object) return true;
        variant.SetValUnknown(object);
        object->Release();
        return true;
    }
    cIGZVariant* value = nullptr;
    if (!record_ || !record_->GetFieldVariant(&value)) {
        ok_ = false;
        return false;
    }
    variant.CopyFrom(*value);
    value->Release();
    return true;
}

bool cSC4DBSegmentIStream::Skip(std::uint32_t byteCount) {
    unsigned char scratch[0x400];
    while (byteCount >= 0x400) {
        GetVoid(scratch, 0x400);
        byteCount -= 0x400;
    }
    while (byteCount--) {
        std::int8_t b;
        GetSint8(b);
    }
    return ok_;
}

bool cSC4DBSegmentIStream::GetRZCharStr(char* buffer, std::uint32_t maxLength) {
    cRZString text;
    bool ok = ok_ && record_->GetFieldString(text);
    ok_ = ok;
    const char* chars = text.Data();
    const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::strlen(chars)) + 1, maxLength);
    for (std::uint32_t i = 0; i < n; ++i) buffer[i] = chars[i];
    return ok_;
}

bool cSC4DBSegmentIStream::GetGZStr(cIGZString& v) {
    ok_ = ok_ && record_->GetFieldString(v);
    return ok_;
}

bool cSC4DBSegmentIStream::GetGZSerializable(cIGZSerializable& object) {
    ok_ = ok_ && object.Read(*this);
    return ok_;
}

bool cSC4DBSegmentIStream::GetVoid(void* destination, std::uint32_t byteCount) {
    ok_ = ok_ && record_->GetFieldVoid(destination, byteCount);
    return ok_;
}

// =============================================================================================
// cSC4SaveBlock
// =============================================================================================
std::uint32_t cSC4SaveBlock::Start(cIGZPersistDBSerialRecord* record) {
    if (end_ == 0) {
        record_ = record;
        base_ = record->GetPosition();
    }
    return start_ = base_ + at_;
}

std::uint32_t cSC4SaveBlock::Finish() {
    unsigned char* const object = bytes_.get() + (start_ - base_);
    const std::uint32_t size = base_ + at_ - start_, crc = nRZHash::CRC32(object + 8, CrcSpan(size));
    std::memcpy(object, &size, sizeof size);
    std::memcpy(object + 4, &crc, sizeof crc);
    return size;
}

bool cSC4SaveBlock::HandOver() {
    const bool ok = (end_ == 0 || record_->SetFieldVoid(bytes_.get(), end_)) && (at_ == end_ || record_->SeekAbsolute(base_ + at_));
    base_ += at_;
    at_ = end_ = 0;
    return ok;
}

bool cSC4SaveBlock::SetFieldVoid(const void* source, std::uint32_t byteCount) {
    const auto* from = static_cast<const unsigned char*>(source);
    while (kSize - at_ < byteCount) {
        std::uint32_t out = start_ - base_;   // the objects before this one go, and it moves to the front ...
        if (start_ <= base_) {                // ... or it began there, or before: the block is filled up and goes
            const std::uint32_t part = kSize - at_;
            std::memcpy(bytes_.get() + at_, from, part);
            from += part;
            byteCount -= part;
            out = at_ = end_ = kSize;
        }
        if (!record_->SetFieldVoid(bytes_.get(), out)) return false;
        std::memmove(bytes_.get(), bytes_.get() + out, end_ - out);
        base_ += out;
        at_ -= out;
        end_ -= out;
    }
    std::memcpy(bytes_.get() + at_, from, byteCount);
    at_ += byteCount;
    end_ = std::max(end_, at_);
    return true;
}

// =============================================================================================
// cSC4DBSegmentOStream
// =============================================================================================
cSC4DBSegmentOStream::~cSC4DBSegmentOStream() = default;

bool cSC4DBSegmentOStream::QueryInterface(std::uint32_t iid, void** out) {
    *out = nullptr;
    if (iid == kGZIID_cISC4DBSegmentOStreamAlt || iid == kGZIID_cISC4DBSegmentOStream) {
        *out = static_cast<cISC4DBSegmentOStream*>(this);
        AddRef();
        return true;
    }
    if (iid == kGZIID_cIGZUnknown) {
        *out = static_cast<cIGZUnknown*>(static_cast<cIGZOStream*>(this));
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cSC4DBSegmentOStream::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;
    return 0;
}

bool cSC4DBSegmentOStream::Open(cISC4DBSegment* segment, const cGZPersistResourceKey& key, bool fromStart) {
    if (!Close()) return false;
    if (segment) {
        segment_ = segment;
        cIGZPersistDBSegment* persist = segment_->AsIGZPersistDBSegment();
        cIGZPersistDBRecord* raw = nullptr;
        if (!persist->OpenRecord(key, &raw, 2)) {
            if (raw) {
                cIGZPersistDBRecord* stale = raw;
                raw = nullptr;
                stale->Release();
            }
            persist->CreateNewRecord(key, &raw);
        }
        if (!raw) return false;
        record_ = nullptr;
        void* serial = nullptr;
        if (!raw->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &serial)) {
            persist->CloseRecord(raw);
            raw->Release();
            return false;
        }
        cIGZPersistDBSerialRecord* r = static_cast<cIGZPersistDBSerialRecord*>(serial);
        record_ = r;
        r->Release();
        // appending (the default) continues at the end of an existing record
        record_->SeekAbsolute(fromStart ? 0 : record_->GetSize());
        raw->Release();
    }
    ok_ = record_.get() != nullptr;
    if (!ok_ && segment_) segment_ = nullptr;
    return ok_;
}

bool cSC4DBSegmentOStream::OpenLoose(cISC4DBSegment* segment) {
    auto* record = new cGZDBWriteRecordPackedFile(nullptr, 0u, {}, nullptr, true);
    record->SetAccessFlags(3 | kGZRecordNotListed);
    segment_ = segment;
    record_ = record;
    return ok_ = true;
}

cIGZPersistDBSerialRecord* cSC4DBSegmentOStream::GetRecord() {
    if (block_) ok_ = block_->HandOver() && ok_;
    block_ = nullptr;
    return record_.get();
}

bool cSC4DBSegmentOStream::Close() {
    if (!segment_ || !record_) return ok_;
    cIGZPersistDBSegment* persist = segment_->AsIGZPersistDBSegment();
    if (!persist->CloseRecord(record_->AsIGZPersistDBRecord())) {
        ok_ = false;
        return false;
    }
    record_ = nullptr;
    segment_ = nullptr;
    return true;
}

bool cSC4DBSegmentOStream::WriteGZSerializable(const cIGZSerializable* object) {
    if (ok_) {
        cISC4COMSerializer* serializer = segment_->GetCOMSerializer();
        ok_ = serializer->WriteGZSerializable(*this, object);
    }
    return ok_;
}

bool cSC4DBSegmentOStream::WriteResKey(const cGZPersistResourceKey& key) {
    ok_ = ok_ && Target()->SetFieldResKey(key);
    return ok_;
}

bool cSC4DBSegmentOStream::WriteVariant(const cIGZVariant& variant) {
    const std::uint16_t type = variant.GetType();
    const bool isObject = type == cIGZVariant::kTypeUnknown;
    bool ok = SetUint32(isObject ? kVariantObjectTag : 0);
    if (ok) {
        if (isObject) {
            void* raw = nullptr;
            if (const_cast<cIGZVariant&>(variant).GetValUnknown(kGZIID_cIGZSerializable, &raw)) {
                auto* object = static_cast<cIGZSerializable*>(raw);
                ok = WriteGZSerializable(object);
                object->Release();
            } else {
                ok = WriteGZSerializable(nullptr);
            }
        } else {
            ok = Target()->SetFieldVariant(&variant);
        }
        if (ok) return true;
    }
    ok_ = false;
    return false;
}

bool cSC4DBSegmentOStream::SetRZCharStr(const char* value) {
    cRZString text(value);
    return SetGZStr(text);
}

bool cSC4DBSegmentOStream::SetGZStr(const cIGZString& value) {
    ok_ = ok_ && Target()->SetFieldString(value);
    return ok_;
}

bool cSC4DBSegmentOStream::SetGZSerializable(const cIGZSerializable& object) {
    ok_ = ok_ && object.Write(*this);
    return ok_;
}

bool cSC4DBSegmentOStream::SetVoid(const void* source, std::uint32_t byteCount) {
    ok_ = ok_ && Target()->SetFieldVoid(source, byteCount);
    return ok_;
}

// =============================================================================================
// cSC4COMSerializer
// =============================================================================================
cSC4COMSerializer::cSC4COMSerializer(ISerializableFactory* factory) : factory_(factory) { OCB_LIVE_INC("cSC4COMSerializer"); Reset(); }

cSC4COMSerializer::~cSC4COMSerializer() { OCB_LIVE_DEC("cSC4COMSerializer"); Close(); }

bool cSC4COMSerializer::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cISC4COMSerializer || iid == kGZIID_cIGZUnknown) {
        *out = static_cast<cISC4COMSerializer*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cSC4COMSerializer::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;
    return 0;
}

void cSC4COMSerializer::Reset() {
    classes_.clear();
    totalObjects_ = 0;
    classesLoaded_ = false;
    saved_ = false;
    mode_ = 0;
    segment_ = nullptr;
    writeIds_ = {};
    lastId_ = 0;
    plainIds_.clear();
}

cSC4COMSerializer::cWriteId& cSC4COMSerializer::PlaceOf(std::vector<cWriteId>& places, const cIGZSerializable* object) {
    std::size_t at = static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(object) * std::uint64_t{0x9e3779b97f4a7c15}) >> 32);
    for (;; ++at) {
        cWriteId& place = places[at & (places.size() - 1)];
        if (!place.object || place.object == object) return place;
    }
}

std::uint32_t cSC4COMSerializer::WriteIdOf(const cIGZSerializable* object, bool& added) {
    added = false;
    if (!object) return 0;
    std::uint32_t* id = nullptr;
    if (g_saveNumberByNumber) id = &plainIds_[object];
    else {
        if (lastId_ >= writeIds_.size() / 4 * 3) {
            std::vector<cWriteId> larger(std::max<std::size_t>(writeIds_.size() * 2, 64));
            for (const cWriteId& place : writeIds_)
                if (place.object) PlaceOf(larger, place.object) = place;
            writeIds_.swap(larger);
        }
        cWriteId& place = PlaceOf(writeIds_, object);
        place.object = object;
        id = &place.id;
    }
    added = *id == 0;
    if (added) *id = ++lastId_;
    if (added && platform::DetTraceOn()) platform::DetTrace("saveid", (std::uint64_t(object->GetGZCLSID()) << 32) | *id);
    return *id;
}

bool cSC4COMSerializer::Open(cISC4DBSegment* segment, int mode) {
    if (segment_ && mode_ != 0) Close();
    if (!segment) return false;
    cIGZPersistDBSegment* persist = segment->AsIGZPersistDBSegment();
    const bool open = persist->IsOpen();
    if (mode == 0 || !open) return false;
    segment_ = segment;
    mode_ = mode;
    return true;
}

bool cSC4COMSerializer::Close() {
    bool result = true;
    if (mode_ == 2 && !saved_) result = SaveClassObjects();
    const bool note = saved_ && platform::PerfLogOn();
    const double start = platform::PerfNowMs();
    Reset();
    if (note)
        platform::PerfNote("city: save: %d rounds, %d objects, %llu bytes; collected %.1f ms, packed %.1f ms, closed %.1f ms, let go %.1f ms", parts_.rounds,
                           parts_.objects, static_cast<unsigned long long>(parts_.bytes), parts_.collected, parts_.packed, parts_.closed, platform::PerfNowMs() - start);
    return result;
}

bool cSC4COMSerializer::GetCRC(cIGZPersistDBSerialRecord* record, std::uint32_t length, std::uint32_t& crc) {
    if (length >= kMaxCrcBuffer) return false;
    const std::uint32_t position = record->GetPosition();
    if (crcBuffer_.size() <= length) crcBuffer_.resize(static_cast<std::size_t>(length) + 1);   // port: never smaller again, each growth writes zeros
    const bool ok = record->GetFieldVoid(crcBuffer_.data(), length);
    if (ok) {
        crcBuffer_[length] = 0;
        crc = nRZHash::CRC32(crcBuffer_.data(), length);
    }
    record->SeekAbsolute(position);
    return ok;
}

bool cSC4COMSerializer::WriteGZSerializable(cIGZOStream& stream, const cIGZSerializable* object) {
    if (!segment_ || mode_ == 0) return false;
    const std::uint32_t classId = object ? object->GetGZCLSID() : 0;
    bool added = false;
    const std::uint32_t id = WriteIdOf(object, added);   // Windows: the 32-bit address
    stream.SetUint32(id);
    if (object) {
        stream.SetUint32(classId);
        if (added || mode_ != 2) OnSetGZSerializable(object, id, classId);   // in a save one that has its number is registered (its class id never changes)
    }
    return !stream.GetError();
}

bool cSC4COMSerializer::OnSetGZSerializable(const cIGZSerializable* object, std::uint32_t id, std::uint32_t classId) {
    auto classIt = classes_.find(classId);
    if (classIt == classes_.end()) {
        // first object of the class: drop any stale class record so the save starts clean
        const cGZPersistResourceKey key{classId, kClassObjectGroup, 0};
        cIGZPersistDBSegment* persist = segment_->AsIGZPersistDBSegment();
        if (persist->TestForRecord(key)) persist->DeleteRecord(key);
        classIt = classes_.emplace(classId, cClassInfo{}).first;
    }
    cClassInfo& info = classIt->second;
    cRZAutoRefCount<cIGZSerializable> held(const_cast<cIGZSerializable*>(object));
    if (mode_ == 2) info.named.emplace_back(id, std::move(held));
    else if (!info.objects.emplace(id, std::move(held)).second) return true;   // already registered
    ++info.actual;
    ++totalObjects_;
    return true;
}

bool cSC4COMSerializer::OnGetGZSerializable(cIGZSerializable** out, std::uint64_t id, std::uint32_t classId) {
    *out = nullptr;
    auto classIt = classes_.find(classId);
    if (classIt == classes_.end()) return false;
    cClassInfo& info = classIt->second;
    auto objectIt = info.objects.find(id);
    if (objectIt != info.objects.end()) {
        *out = objectIt->second.get();
        (*out)->AddRef();
        return true;
    }
    cIGZSerializable* created = factory_ ? factory_->CreateSerializable(classId) : nullptr;
    if (!created) return false;
    *out = created;
    info.objects[id] = created;       // the map holds its own reference
    ++info.actual;
    ++totalObjects_;
    return true;
}

bool cSC4COMSerializer::ReadGZSerializable(cIGZIStream& stream, cIGZSerializable** out, bool loadNow) {
    if (!segment_ || mode_ != 1) return false;   // port: a save reads none back (nothing asks; the original would add it to the save)
    std::uint64_t id = 0;
    cIGZVariant* userData = stream.GetUserData();
    // 64-bit ids only for a Mac 64-bit save. The Windows build always reads 32 bits (the Mac build dereferenced a missing
    // version); a stream without one reads the format the port writes, 32-bit.
    const bool wide = userData && SaveVersionHasWideIds(userData->AsUint32());
    if (!wide) {
        std::uint32_t narrow = 0;
        stream.GetUint32(narrow);
        id = narrow;
    } else {
        stream.GetUint64(id);
    }
    if (id == 0) {
        *out = nullptr;
    } else {
        std::uint32_t classId = 0;
        stream.GetUint32(classId);
        const bool ok = OnGetGZSerializable(out, id, classId);
        if (ok && loadNow) LoadSingleObject(*out, id, classId);
        if (!ok) return false;
    }
    return !stream.GetError();
}

bool cSC4COMSerializer::LoadSingleObject(cIGZSerializable* object, std::uint64_t id, std::uint32_t classId) {
    cClassInfo& info = classes_[classId];
    const cGZPersistResourceKey key{classId, kClassObjectGroup, 0};
    cISC4DBSegmentIStream* stream = nullptr;
    if (!segment_->OpenIStream(key, &stream)) return false;
    cIGZPersistDBSerialRecord* record = stream->GetRecord();
    bool ok = false;
    std::uint32_t remaining = info.expected;
    if (remaining - 1u < kMaxObjectsPerClass - 1u) {
        ok = true;
        for (; remaining != 0; --remaining) {
            const std::uint32_t position = record->GetPosition();
            std::uint32_t size = 0;
            stream->GetUint32(size);
            if (record->GetSize() + position < size) {
                ok = false;
                break;
            }
            std::uint32_t storedCrc = 0;
            stream->GetUint32(storedCrc);
            std::uint32_t span = size - 8;
            if (span > kMaxCrcSpan - 1) span = kMaxCrcSpan;
            std::uint32_t crc = 0;
            if (!GetCRC(record, span, crc) || storedCrc != crc) {
                record->SeekAbsolute(position + size);
                ok = false;
                break;
            }
            std::uint64_t entryId = 0;
            stream->GetUint64(entryId);
            if (entryId == id) {
                if (!object->Read(*stream)) {
                    ok = false;
                    break;
                }
                record->GetPosition();
                break;
            }
            record->SeekAbsolute(position + size);
        }
    }
    const bool closed = segment_->CloseIStream(stream);
    stream->Release();
    return ok && closed && info.expected == info.actual;
}

bool cSC4COMSerializer::LoadClassObjects(std::uint32_t version) {
    cRZVariant* versionVariant = new cRZVariant(version);
    versionVariant->AddRef();
    cRZAutoRefCount<cIGZVariant> versionRef(versionVariant);
    versionVariant->Release();
    if (mode_ != 1 || classesLoaded_) return false;

    // the debug switches, read once: a large city has hundreds of thousands of objects
    const bool debug = std::getenv("SC4_DEBUG") != nullptr, dumpFail = std::getenv("SC4_DUMPFAIL") != nullptr;
    const char* const dumpFull = std::getenv("SC4_DUMPFULL");   // a directory, or /tmp for any other value
    bool result = false;
    cISC4DBSegmentIStream* table = nullptr;
    const cGZPersistResourceKey tableKey{kClassTableType, kClassObjectGroup, 0};
    if (segment_->OpenIStream(tableKey, &table)) {
        table->SetUserData(versionRef.get());
        std::uint32_t tableVersion = 0, classCount = 0, objectCount = 0;
        table->GetUint32(tableVersion);
        table->GetUint32(classCount);
        table->GetUint32(objectCount);
        // the port's: a packed save's table is checked whole before anything is loaded by it
        const bool packs = SaveVersionPacksLists(version);
        const bool exact = !packs || table->GetRecord()->GetSize() == 12 + std::uint64_t{classCount} * 8;
        std::uint64_t objects = 0;
        if (tableVersion == 1 && exact) {
            for (std::uint32_t i = 0; i < classCount; ++i) {
                std::uint32_t classId = 0;
                table->GetUint32(classId);
                cClassInfo& info = classes_[classId];
                table->GetUint32(info.expected);
                info.actual = 0;
                objects += info.expected;
                if (std::getenv("SC4_CLASSES")) std::fprintf(stderr, "class table: %08x x%u\n", classId, info.expected);
            }
        }
        const bool tableError = table->GetError();
        const bool closed = segment_->CloseIStream(table);
        result = !tableError && tableVersion == 1 && closed && exact && (!packs || (classes_.size() == classCount && objects == objectCount));
        if (!result && debug) std::fprintf(stderr, "LoadClassObjects: class table failed (version %u error %d closed %d)\n", tableVersion, int(tableError), int(closed));
        table->Release();
        if (!result && packs) SetCityLoadFault("the class table is damaged");

        if (result) {
            const float classTotal = static_cast<float>(classes_.size());
            std::uint32_t index = 0;
            for (auto& [classId, info] : classes_) {
                cISC4DBSegmentIStream* stream = nullptr;
                const cGZPersistResourceKey key{classId, kClassObjectGroup, 0};
                const double classStart = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
                std::uint32_t made = info.actual;   // the class's objects that are there
                if (!segment_->OpenIStream(key, &stream)) {
                    if (packs) {   // (an old save's class without a record is passed over, as ever)
                        SetCityLoadFault(ClassFault(classId, "there is no list"));
                        result = false;
                    }
                } else {
                    cSC4PackedListRecord* const packed = packs ? static_cast<cSC4DBSegmentIStream*>(stream)->Unpack() : nullptr;   // the only kind there is
                    const double classOpened = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;   // (the record is read and decompressed)
                    const std::uint32_t classBytes = platform::PerfLogOn() && stream->GetRecord() ? stream->GetRecord()->GetSize() : 0;
                    stream->SetUserData(versionRef.get());
                    cIGZPersistDBSerialRecord* record = stream->GetRecord();
                    std::uint32_t loaded = 0, saidNo = 0, firstNo = 0;
                    if (packed && (!packed->Fault().empty() || packed->ObjectCount() != info.expected)) {
                        if (packed->Fault().empty()) SetCityLoadFault(ClassFault(classId, "not as many objects as the class table says"));
                        result = false;
                    } else if (info.expected < kMaxObjectsPerClass) {
                        for (std::uint32_t n = info.expected; n != 0; --n) {
                            const std::uint32_t position = record->GetPosition();
                            std::uint32_t size = 0;
                            stream->GetUint32(size);
                            if (record->GetSize() + position < size) {
                                if (debug) std::fprintf(stderr, "LoadClassObjects: class %08x object size check failed\n", classId);
                                result = false;
                                break;
                            }
                            std::uint32_t storedCrc = 0;
                            stream->GetUint32(storedCrc);
                            std::uint32_t span = size - 8;
                            if (span > kMaxCrcSpan - 1) span = kMaxCrcSpan;
                            std::uint32_t crc = 0;
                            // (packed: the block's checksum was right, and this one has just been made from it)
                            if (packed ? stream->GetError() : !GetCRC(record, span, crc) || storedCrc != crc) {
                                if (debug) std::fprintf(stderr, "LoadClassObjects: class %08x crc mismatch\n", classId);
                                record->SeekAbsolute(position + size);
                                result = false;
                                break;
                            }
                            // As the original (Windows 0x005d3c10): each object's checksum test sets the result, so a class that
                            // failed refuses the city only when no good object follows it. A packed save keeps every failure.
                            if (!packs) result = true;
                            std::uint64_t id = 0;
                            if (!SaveVersionHasWideIds(version)) {
                                std::uint32_t narrow = 0;
                                stream->GetUint32(narrow);
                                id = narrow;
                            } else {
                                stream->GetUint64(id);
                            }
                            cIGZSerializable* object = nullptr;
                            if (OnGetGZSerializable(&object, id, classId)) {
                                ++loaded;
                                std::string peek;   // SC4_DUMPFAIL: the first payload bytes, taken before the read can put the stream in error
                                if (dumpFail) {
                                    const std::uint32_t at = record->GetPosition();
                                    char text[8];
                                    for (int k = 0; k < 96 && at + k < position + size; ++k) { std::uint8_t b = 0; stream->GetUint8(b); std::snprintf(text, sizeof text, " %02x", b); peek += text; }
                                    record->SeekAbsolute(at);
                                }
                                std::string whole;   // SC4_DUMPFULL: the whole payload, kept to write out when the read fails
                                if (dumpFull) {
                                    const std::uint32_t at = record->GetPosition();
                                    for (std::uint32_t k = at; k < position + size; ++k) { std::uint8_t b = 0; stream->GetUint8(b); whole.push_back(char(b)); }
                                    record->SeekAbsolute(at);
                                }
                                const bool refusedBefore = CityLoadRefused();
                                const bool readOk = object->Read(*stream);
                                if (!readOk && saidNo++ == 0) firstNo = info.expected - n;
                                // port (load validation): the record whose read first refused the load (CellKey.h), by class
                                if (!refusedBefore && CityLoadRefused()) std::fprintf(stderr, "city: load refused by a record of class %08x (object %u)\n", classId, info.expected - n);
                                if (debug && (!readOk || stream->GetError() || record->GetPosition() != position + size))
                                    std::fprintf(stderr, "LoadClassObjects: class %08x object %u read %s, error %d, consumed %d of %u\n", classId, info.expected - n, readOk ? "ok" : "FAILED", int(stream->GetError()), int(record->GetPosition()) - int(position), size);
                                if (!whole.empty() && (!readOk || record->GetPosition() != position + size)) {
                                    char name[512];
                                    std::snprintf(name, sizeof name, "%s/payload_%08x.bin", dumpFull[0] == '/' ? dumpFull : "/tmp", classId);
                                    if (FILE* f = std::fopen(name, "wb")) { std::fwrite(whole.data(), 1, whole.size(), f); std::fclose(f); }
                                }
                                if (!readOk && !peek.empty()) std::fprintf(stderr, "payload %08x:%s\n", classId, peek.c_str());
                                if (record->GetPosition() != position + size) record->SeekAbsolute(position + size);
                            } else {
                                record->SeekAbsolute(position + size);
                            }
                            if (object) object->Release();
                        }
                    } else {
                        result = false;
                    }
                    if (packed && !packed->CheckAll()) {
                        SetCityLoadFault(ClassFault(classId, packed->Fault()));
                        result = false;
                    }
                    const bool classClosed = segment_->CloseIStream(stream);
                    if (saidNo != 0) std::fprintf(stderr, "city: load: class %08x: the Read of %u objects said no, object %u first: passed over\n", classId, saidNo, firstNo);
                    // packed: one that was refused in the save has no place in the count, but is made where another names it
                    made = packed ? loaded : info.actual;
                    if (info.expected != made) result = false;
                    if (!classClosed && debug) std::fprintf(stderr, "LoadClassObjects: class %08x stream close failed\n", classId);
                    if (!classClosed) result = false;
                    stream->Release();
                    if (platform::PerfLogOn() && platform::PerfNowMs() - classStart >= 5.0)
                        platform::PerfNote("city: load: class %08x: %u objects, %u bytes, %.1f ms (open %.1f ms)", classId, info.expected, classBytes,
                                           platform::PerfNowMs() - classStart, classOpened - classStart);
                }
                // (port) the session log names the classes that lost objects: the city may open without them
                if (info.expected != made) platform::LogStep("city: class %08x lost objects: expected %u, created %u", classId, info.expected, made);
                segment_->SetPercentageCompletion(static_cast<float>(index) * 100.0f / classTotal);
                ++index;
            }
        }
    }
    classesLoaded_ = true;
    return result;
}

// A packed save: the object that was just written, alone in the block or, where it did not stay there, in the stream's record. It goes to its
// class's list only now, if its Write said yes, and is counted. Then block and record are empty for the next.
bool cSC4COMSerializer::PackObject(cClassInfo& info, cSC4SaveBlock& block, cSC4DBSegmentOStream& stream, bool written, std::uint32_t& size) try {
    if (written) ++info.listed;
    if (stream.HasObject()) {
        if (written) size = block.GetPosition();   // it began at 0
        const bool added = !written || info.packed->Add(block.Bytes() + 8, size - 8);
        block.Empty();
        return added;
    }
    auto* const record = static_cast<cGZDBWriteRecordPackedFile*>(stream.GetRecord());   // OpenLoose's
    if (written) {
        size = record->GetPosition();
        std::vector<std::uint8_t> body(size - 8);
        if (!record->FlushTemporaryFile() || !record->SeekAbsolute(8) || !record->GetFieldVoid(body.data(), size - 8) || !info.packed->Add(body.data(), body.size())) return false;
    }
    return record->SetSize(0) && record->SeekAbsolute(0);
} catch (const std::bad_alloc&) {   // the save fails, not the game
    block.Empty();
    return false;
}

bool cSC4COMSerializer::WritePackedLists(BlockPacker& packer) try {
    for (auto& [classId, info] : classes_)
        if (!info.packed || !info.packed->SendLast()) return false;   // (each has an object)
    for (auto& [classId, info] : classes_) {
        std::vector<std::uint8_t> record;
        if (!info.packed->Finish(record)) return false;
        info.packed.reset();
        if (!segment_->AsIGZPersistDBSegment()->WriteRecord({classId, kClassObjectGroup, 0}, record.data(), static_cast<std::uint32_t>(record.size()))) return false;
        parts_.packedBytes += record.size();
    }
    return true;
} catch (const std::bad_alloc&) {
    return false;
}

bool cSC4COMSerializer::SaveClassObjects() {
    platform::SimProfileScope profile("save: class objects");
    if (mode_ != 2 || saved_) return true;
    if (!classesLoaded_ && classes_.empty()) return true;

    parts_ = {};
    double at = platform::PerfNowMs();
    const auto lap = [&at](double& part) { const double now = platform::PerfNowMs(); part += now - at; at = now; };
    const bool pack = segment_->PacksLists();
    for (auto& [classId, info] : classes_) {
        info.written = 0;   // every registered object is pending
        info.packed.reset();
        info.listed = 0;
    }

    std::int32_t savedCount = 0;
    std::int32_t processed = 0;
    bool failed = false;
    BlockPacker packer(jobs::Helpers(BlockPacker::kMostHelpers));   // however this ends, no helper is left behind it
    cSC4SaveBlock block;
    while (processed != totalObjects_ && !failed) {
        const std::int32_t before = processed;
        ++parts_.rounds;
        // The class records of one round stay open until all are written: their contents are then compressed in parallel
        // and the records closed in the order they were opened (the original closes each as it is written; the file is
        // the same, a closed record's place depends only on the order of the closes).
        std::vector<cISC4DBSegmentOStream*> opened;
        for (auto& [classId, info] : classes_) {
            if (info.written == info.named.size()) continue;
            cISC4DBSegmentOStream* made = nullptr;
            const cGZPersistResourceKey key{classId, kClassObjectGroup, 0};
            if (pack) {
                auto* const loose = new cSC4DBSegmentOStream();
                loose->AddRef();
                loose->OpenLoose(segment_);
                made = loose;
                if (!info.packed) info.packed = std::make_unique<PackedListWriter>(packer);
            } else if (!segment_->OpenOStream(key, &made, false)) {
                failed = true;
                break;
            }
            auto* const stream = static_cast<cSC4DBSegmentOStream*>(made);   // the only kind there is
            const double classStart = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
            const std::size_t classFirst = info.written;
            const std::uint64_t classBytes = parts_.bytes;
            cIGZPersistDBSerialRecord* record = stream->GetRecord();
            // a write at the wrong place would leave a broken file that looks whole: the save fails instead
            const auto go = [&](std::uint32_t to) { if (!record->SeekAbsolute(to)) failed = true; };
            // objects written below may register further objects, of this class too: the list grows, and moves, under the loop
            while (info.written < info.named.size()) {
                const std::uint32_t id = info.named[info.written].first;
                const cIGZSerializable* const object = info.named[info.written].second;   // the list keeps it
                const std::uint32_t start = block.Start(record);
                if (!g_saveNumberByNumber) stream->Collect(&block);
                stream->SetUint32(0);
                stream->SetUint32(0);
                stream->SetUint32(id);   // Windows 0x005d3de0: a 32-bit id
                const bool written = object->Write(*stream);
                std::uint32_t size = 0;
                const bool collected = stream->HasObject();
                if (!collected) stream->GetRecord();   // it is in the record, at least in part: all of it now
                if (stream->GetError()) break;         // whatever Write says: the object may lack even its size, checksum and number
                if (pack) {
                    if (!PackObject(info, block, *stream, written, size)) failed = true;
                } else if (collected) {
                    if (written) size = block.Finish();
                    else block.Refuse();
                } else if (!written) {
                    go(start);
                } else {
                    const std::uint32_t end = record->GetPosition();
                    go(start);
                    size = end - start;
                    stream->SetUint32(size);
                    go(start + 8);
                    std::uint32_t crc = 0;
                    // the original stores a checksum of 0 for an object it cannot read back, which the next load refuses
                    if (!GetCRC(record, CrcSpan(size), crc)) failed = true;
                    go(start + 4);
                    stream->SetUint32(crc);
                    go(end);
                }
                if (written) ++savedCount;
                parts_.bytes += size;
                ++info.written;
                ++processed;
                if (failed || stream->GetError()) break;
            }
            stream->GetRecord();   // it has the rest
            if (platform::PerfLogOn() && platform::PerfNowMs() - classStart >= 5.0)
                platform::PerfNote("city: save: class %08x: %zu objects, %llu bytes, %.1f ms", classId, info.written - classFirst,
                                   static_cast<unsigned long long>(parts_.bytes - classBytes), platform::PerfNowMs() - classStart);
            if (failed || stream->GetError()) {
                failed = true;
                segment_->CloseOStream(stream);
                stream->Release();
                break;
            }
            opened.push_back(stream);
        }
        lap(parts_.collected);
        if (!failed) segment_->PrecompressOpenRecords();
        lap(parts_.packed);
        for (cISC4DBSegmentOStream* stream : opened) {
            if (!segment_->CloseOStream(stream)) failed = true;
            stream->Release();
        }
        lap(parts_.closed);
        if (failed) break;
        segment_->SetPercentageCompletion(static_cast<float>(processed) * 100.0f / static_cast<float>(totalObjects_));
        if (processed == before) break;   // nothing left to write (deviation: the original could spin)
    }
    if (failed) return false;
    if (pack) {
        const double waited = packer.WaitedMs();   // it is in the time of the collecting, and what comes in that of the closing
        if (!WritePackedLists(packer)) return false;
        lap(parts_.closed);
        parts_.collected -= waited;
        parts_.closed -= packer.WaitedMs() - waited;
        parts_.packed = packer.PackingMs();
        platform::PerfNote("city: save: packed lists: collected %.1f ms, waited for helpers %.1f ms, packed %.1f ms on up to %zu helper threads, %zu blocks (%zu by the city's own), %llu bytes",
                           parts_.collected, packer.WaitedMs(), parts_.packed, jobs::Helpers(BlockPacker::kMostHelpers), packer.Blocks(), packer.OwnBlocks(),
                           static_cast<unsigned long long>(parts_.packedBytes));
    }

    cISC4DBSegmentOStream* table = nullptr;
    const cGZPersistResourceKey tableKey{kClassTableType, kClassObjectGroup, 0};
    bool ok = segment_->OpenOStream(tableKey, &table, true);
    if (ok) {
        table->SetUint32(1);
        table->SetUint32(static_cast<std::uint32_t>(classes_.size()));
        table->SetSint32(savedCount);
        for (auto& [classId, info] : classes_) {
            table->SetUint32(classId);
            table->SetUint32(pack ? info.listed : info.actual);   // packed: a refused object does not keep the city from loading
        }
        const bool closed = segment_->CloseOStream(table);
        ok = closed && !table->GetError();
        table->Release();
    }
    lap(parts_.closed);   // (the class table)
    parts_.objects = savedCount;
    if (!ok) return false;
    saved_ = true;
    return true;
}

// =============================================================================================
// cSC4DBSegment
// =============================================================================================
cSC4DBSegment::cSC4DBSegment() {
    OCB_LIVE_INC("cSC4DBSegment");
    auto* serializer = new cSC4COMSerializer(SerializableFactory());
    serializer_ = serializer;
    messageServer_ = DBSegmentMessageServer();
}

cSC4DBSegment::~cSC4DBSegment() { OCB_LIVE_DEC("cSC4DBSegment"); Close(); }

bool cSC4DBSegment::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZPersistDBSegment) {
        *out = static_cast<cIGZPersistDBSegment*>(static_cast<cGZDBSegmentPackedFile*>(this));
    } else if (iid == kGZIID_cISC4DBSegment) {
        *out = static_cast<cISC4DBSegment*>(this);
    } else {
        return cGZDBSegmentPackedFile::QueryInterface(iid, out);
    }
    AddRef();
    return true;
}

bool cSC4DBSegment::OpenIStream(const cGZPersistResourceKey& key, cISC4DBSegmentIStream** out) {
    *out = nullptr;
    auto* stream = new cSC4DBSegmentIStream();
    stream->AddRef();
    bool ok = stream->Open(this, key);
    if (ok) ok = stream->QueryInterface(kGZIID_cISC4DBSegmentIStream, reinterpret_cast<void**>(out));
    stream->Release();
    return ok;
}

bool cSC4DBSegment::OpenOStream(const cGZPersistResourceKey& key, cISC4DBSegmentOStream** out, bool fromStart) {
    *out = nullptr;
    auto* stream = new cSC4DBSegmentOStream();
    stream->AddRef();
    bool ok = stream->Open(this, key, fromStart);
    if (ok) ok = stream->QueryInterface(kGZIID_cISC4DBSegmentOStream, reinterpret_cast<void**>(out));
    stream->Release();
    return ok;
}

bool cSC4DBSegment::LoadClassObjects(std::uint32_t version) {
    return serializer_ && serializer_->LoadClassObjects(version);
}

bool cSC4DBSegment::SaveClassObjects() { return serializer_ && serializer_->SaveClassObjects(); }

void cSC4DBSegment::SetPercentageCompletion(float percent) {
    float clamped = percent < 0.0f ? 0.0f : percent;
    if (clamped > 100.0f) clamped = 100.0f;
    const float previous = percent_;
    if (previous < clamped) percent_ = clamped;
    if (static_cast<int>(previous) / 2 < static_cast<int>(clamped) / 2) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kSegmentProgressMessage);
        message->SetData1(static_cast<std::uint64_t>(static_cast<std::int64_t>(percent_)) & 0xffffffffu);
        if (messageServer_) messageServer_->MessageSend(message);
        message->Release();
    }
}

bool cSC4DBSegment::Init() { return cGZDBSegmentPackedFile::Init(); }

bool cSC4DBSegment::Shutdown() {
    Close();
    serializer_ = nullptr;
    messageServer_ = nullptr;
    return cGZDBSegmentPackedFile::Shutdown();
}

bool cSC4DBSegment::Open(bool read, bool write) {
    percent_ = 0.0f;
    bool ok = cGZDBSegmentPackedFile::Open(read, write);
    if (ok && serializer_) ok = serializer_->Open(this, 2 - static_cast<int>(read));
    if (ok) return true;
    if (IsOpen()) Close();
    return false;
}

bool cSC4DBSegment::Close() {
    if (!IsOpen()) return true;
    if (!serializer_) return cGZDBSegmentPackedFile::Close();   // LetGo; Open too, for this closes and opens the file again to fill its holes
    const bool saved = serializer_->SaveClassObjects();
    const bool serializerClosed = serializer_->Close();
    const bool fileClosed = cGZDBSegmentPackedFile::Close();
    return fileClosed && serializerClosed && saved;
}

bool cSC4DBSegment::LetGo() {
    const bool ok = serializer_->Close();
    serializer_ = nullptr;
    messageServer_ = nullptr;
    return ok;
}

// =============================================================================================
// helpers
// =============================================================================================
bool SC4IsGZSerializable(cIGZUnknown* object) {
    void* out = nullptr;
    return object->QueryInterface(kGZIID_cIGZSerializable, &out);   // (reference intentionally not released: as original)
}

bool SC4WriteGZSerializable(cISC4DBSegmentOStream* stream, const cIGZUnknown* object) {
    cIGZSerializable* serializable = nullptr;
    if (object) {
        void* raw = nullptr;
        if (const_cast<cIGZUnknown*>(object)->QueryInterface(kGZIID_cIGZSerializable, &raw))
            serializable = static_cast<cIGZSerializable*>(raw);
    }
    const bool result = stream->WriteGZSerializable(serializable);
    if (serializable) serializable->Release();
    return result;
}

bool SC4WriteGZSerializable(cIGZOStream& stream, const cIGZUnknown* object) {
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentOStream, &raw)) return false;
    auto* db = static_cast<cISC4DBSegmentOStream*>(raw);
    const bool result = SC4WriteGZSerializable(db, object);
    db->Release();
    return result;
}

bool SC4ReadGZSerializable(cISC4DBSegmentIStream& stream, std::uint32_t iid, void** out, bool loadNow) {
    if (!out) return false;
    *out = nullptr;
    cIGZSerializable* object = nullptr;
    if (!stream.ReadGZSerializable(&object, loadNow)) return false;
    bool ok = true;
    if (object) ok = object->QueryInterface(iid, out);
    if (object) object->Release();
    return ok;
}

bool SC4ReadGZSerializable(cIGZIStream& stream, std::uint32_t iid, void** out, bool loadNow) {
    if (!out) return false;
    *out = nullptr;
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentIStream, &raw)) return false;
    auto* db = static_cast<cISC4DBSegmentIStream*>(raw);
    const bool result = SC4ReadGZSerializable(*db, iid, out, loadNow);
    db->Release();
    return result;
}

bool SC4WriteGZPersistRef(cISC4DBSegmentOStream* stream, const cIGZUnknown* resource) {
    cIGZPersistResource* persist = nullptr;
    if (resource) {
        void* raw = nullptr;
        if (const_cast<cIGZUnknown*>(resource)->QueryInterface(kGZIID_cIGZPersistResource, &raw))
            persist = static_cast<cIGZPersistResource*>(raw);
    }
    bool result;
    if (persist) {
        const cGZPersistResourceKey key = persist->GetKey();
        stream->SetUint32(key.type);
        stream->SetUint32(key.group);
        stream->SetUint32(key.instance);
        result = !stream->GetError();
        persist->Release();
    } else {
        stream->SetUint32(0);
        stream->SetUint32(0);
        stream->SetUint32(0);
        result = false;
    }
    return result;
}

bool SC4WriteGZPersistRef(cIGZOStream& stream, const cIGZUnknown* resource) {
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentOStream, &raw)) return false;
    auto* db = static_cast<cISC4DBSegmentOStream*>(raw);
    const bool result = SC4WriteGZPersistRef(db, resource);
    db->Release();
    return result;
}

bool SC4ReadGZPersistRef(cISC4DBSegmentIStream& stream, std::uint32_t iid, void** out) {
    cGZPersistResourceKey key;
    stream.GetUint32(key.type);
    stream.GetUint32(key.group);
    stream.GetUint32(key.instance);
    if (stream.GetError()) return false;
    cIGZPersistResourceManager* manager = PersistResourceManagerService();
    return manager && manager->GetResource(key, iid, out, 0, 0);
}

bool SC4ReadGZPersistRef(cIGZIStream& stream, std::uint32_t iid, void** out) {
    if (!out) return false;
    *out = nullptr;
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentIStream, &raw)) return false;
    auto* db = static_cast<cISC4DBSegmentIStream*>(raw);
    const bool result = SC4ReadGZPersistRef(*db, iid, out);
    db->Release();
    return result;
}

bool SC4ReadBinaryRecord(cIGZPersistDBSegment* segment, const cGZPersistResourceKey& key,
                         std::vector<std::uint8_t>& data, std::uint32_t maxSize) {
    std::uint32_t size = segment->GetRecordSize(key);
    if (maxSize < size) return false;
    data.resize(size);
    return segment->ReadRecord(key, data.data(), size) == size;
}

}  // namespace sc4
