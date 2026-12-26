#include "gz/cGZPersistDBSegmentMultiPackedFiles.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

#include "gz/NotedLock.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "rz/cRZAutoRefCount.h"

namespace {

// Case-insensitive glob supporting '*' and '?' (the original cRZDirectory filter is a plain wildcard
// match on the file name).
bool WildcardMatch(const char* pattern, const char* text) {
    while (*pattern) {
        if (*pattern == '*') {
            while (*pattern == '*') ++pattern;
            if (!*pattern) return true;
            for (; *text; ++text)
                if (WildcardMatch(pattern, text)) return true;
            return false;
        }
        if (!*text) return false;
        if (*pattern != '?' && std::tolower(static_cast<unsigned char>(*pattern)) !=
                                   std::tolower(static_cast<unsigned char>(*text)))
            return false;
        ++pattern;
        ++text;
    }
    return *text == '\0';
}

// NTFS collation (FindFirstFile's order on the GOG build): ASCII letters folded to upper case, ties broken on the raw bytes.
bool NtfsBefore(const std::string& a, const std::string& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const int ca = std::toupper(static_cast<unsigned char>(a[i])), cb = std::toupper(static_cast<unsigned char>(b[i]));
        if (ca != cb) return ca < cb;
    }
    if (a.size() != b.size()) return a.size() < b.size();
    return a < b;
}

// cRZDirectory's recursive listing (Windows 0x0091bd88): a folder's matching files in name order (0x0091b36e, flag 8), then
// each subfolder (flag 4, "." and ".." left out) the same way, depth first.
void CollectFiles(const std::filesystem::path& folder, const char* filter, std::vector<std::string>& out) {
    std::vector<std::filesystem::path> files, folders;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) folders.push_back(it->path());
        else if (it->is_regular_file(ec) && WildcardMatch(filter, it->path().filename().string().c_str())) files.push_back(it->path());
    }
    const auto byName = [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return NtfsBefore(a.filename().string(), b.filename().string());
    };
    std::sort(files.begin(), files.end(), byName);
    std::sort(folders.begin(), folders.end(), byName);
    for (const auto& f : files) out.push_back(f.string());
    for (const auto& d : folders) CollectFiles(d, filter, out);
}

}  // namespace

cGZPersistDBSegmentMultiPackedFiles::cGZPersistDBSegmentMultiPackedFiles() = default;

bool cGZPersistDBSegmentMultiPackedFiles::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZPersistDBSegmentMultiPackedFiles) {
        *out = static_cast<cIGZPersistDBSegmentMultiPackedFiles*>(this);
        AddRef();
        return true;
    }
    return cGZPersistDBSegment::QueryInterface(iid, out);
}

bool cGZPersistDBSegmentMultiPackedFiles::Init() {
    if (!initialized_) initialized_ = true;
    return true;
}

bool cGZPersistDBSegmentMultiPackedFiles::Init(std::uint32_t segmentId, const cIGZString* path, bool) {
    // The original forwards to SetSegmentID/SetPath/Init through its own vtable.
    segmentId_ = segmentId;
    if (path) SetPath(*path);
    return Init() || true;
}

bool cGZPersistDBSegmentMultiPackedFiles::Shutdown() {
    if (open_) Close();
    initialized_ = false;
    return true;
}

bool cGZPersistDBSegmentMultiPackedFiles::SetPath(const cIGZString& path) {
    if (open_) return false;
    rootPath_.AssignFromChars(path.Data(), path.Strlen());
    return true;
}

bool cGZPersistDBSegmentMultiPackedFiles::Open(bool read, bool write) {
    if (!read || write) return false;
    if (rootPath_.Strlen() == 0) return false;

    std::vector<std::string> files;
    CollectFiles(rootPath_.ToChar(), filter_.ToChar(), files);

    const std::lock_guard guard(mutex_);
    const platform::LookUps::Change change(looks_);
    bool any = false;
    for (const std::string& file : files) {
        auto* segment = new cGZDBSegmentPackedFile();
        segment->AddRef();
        cRZString path(file.c_str());
        segment->SetPath(path);
        std::uint32_t id = segmentId_;
        segment->SetSegmentID(id);
        if (segment->Init() && segment->Open(true, false)) {
            segment->AddRef();
            segments_.push_back(segment);
            auto* keys = new cGZPersistResourceKeyList();
            keys->AddRef();
            segment->GetResourceKeyList(keys, nullptr);
            for (std::uint32_t i = 0; i < keys->Size(); ++i) AddedResource(*keys->GetKey(i), segment);
            keys->Release();
            any = true;
        }
        segment->Release();
    }
    open_ = any;
    return any;
}

bool cGZPersistDBSegmentMultiPackedFiles::Close() {
    const std::lock_guard guard(mutex_);
    const platform::LookUps::Change change(looks_);
    for (cIGZPersistDBSegment* segment : segments_) {
        segment->Close();
        segment->Shutdown();
        segment->Release();
    }
    segments_.clear();
    resources_.clear();
    open_ = false;
    return true;
}

void cGZPersistDBSegmentMultiPackedFiles::AddedResource(const cGZPersistResourceKey& key,
                                                        cIGZPersistDBSegment* segment) {
    if (segment) resources_[key] = segment;   // the latest package to supply a key wins
}

cIGZPersistDBSegment* cGZPersistDBSegmentMultiPackedFiles::SegmentFor(const cGZPersistResourceKey& key) const {
    if (!open_) return nullptr;
    auto it = resources_.find(key);
    return it == resources_.end() ? nullptr : it->second;
}

bool cGZPersistDBSegmentMultiPackedFiles::TestForRecord(const cGZPersistResourceKey& key) {
    cIGZPersistDBSegment* s = nullptr;
    if (!FindDBSegment(key, &s)) return false;
    const bool found = s->TestForRecord(key);
    s->Release();
    return found;
}

bool cGZPersistDBSegmentMultiPackedFiles::DoTestForRecord(const cGZPersistResourceKey& key) {
    cIGZPersistDBSegment* s = SegmentFor(key);
    return s && s->TestForRecord(key);
}

std::uint32_t cGZPersistDBSegmentMultiPackedFiles::DoGetRecordSize(const cGZPersistResourceKey& key) {
    cIGZPersistDBSegment* s = SegmentFor(key);
    return s ? s->GetRecordSize(key) : 0;   // (sic) 0, not 0xffffffff, for unknown keys
}

bool cGZPersistDBSegmentMultiPackedFiles::OpenRecord(const cGZPersistResourceKey& key,
                                                     cIGZPersistDBRecord** record, std::uint32_t flags) {
    cIGZPersistDBSegment* s = nullptr;
    if (!FindDBSegment(key, &s)) return false;
    const bool ok = s->OpenRecord(key, record, flags);
    s->Release();
    return ok;
}

bool cGZPersistDBSegmentMultiPackedFiles::DoCloseRecord(cIGZPersistDBRecord* record) {
    if (!open_) return false;
    cIGZPersistDBSegment* s = SegmentFor(record->GetKey());
    return s && s->CloseRecord(record);
}

bool cGZPersistDBSegmentMultiPackedFiles::DoAbortRecord(cIGZPersistDBRecord* record) {
    if (!open_) return false;
    cIGZPersistDBSegment* s = SegmentFor(record->GetKey());
    return s && s->AbortRecord(record);
}

std::uint32_t cGZPersistDBSegmentMultiPackedFiles::ReadRecord(const cGZPersistResourceKey& key, void* buffer,
                                                              std::uint32_t& size) {
    cIGZPersistDBSegment* s = nullptr;
    if (!FindDBSegment(key, &s)) return 0;
    const std::uint32_t result = s->ReadRecord(key, buffer, size);
    s->Release();
    return result;
}

bool cGZPersistDBSegmentMultiPackedFiles::FindDBSegment(const cGZPersistResourceKey& key,
                                                        cIGZPersistDBSegment** segment) {
    cIGZPersistDBSegment* s = nullptr;
    const auto look = [&] { if ((s = SegmentFor(key))) s->AddRef(); };
    if (!looks_.Look(look)) {
        const NotedLock guard(mutex_, "a segment", key);
        look();
    }
    if (s) *segment = s;
    return s != nullptr;
}

std::uint32_t cGZPersistDBSegmentMultiPackedFiles::GetResourceKeyList(cIGZPersistResourceKeyList* list,
                                                                      cIGZPersistResourceKeyFilter* filter) {
    std::vector<cRZAutoRefCount<cIGZPersistDBSegment>> segments;   // port: the filter is asked for every key without the lock (nobody closes a
                                                                   // package meanwhile: the main thread alone does, with the city taken)
    {
        const std::lock_guard guard(mutex_);
        segments.assign(segments_.begin(), segments_.end());
    }
    std::uint32_t total = 0;
    for (const auto& s : segments) total += s->GetResourceKeyList(list, filter);
    return total;
}

int cGZPersistDBSegmentMultiPackedFiles::ConsolidateDatabaseRecords(cIGZPersistDBSegment* destination,
                                                                    cIGZPersistResourceKeyFilter* filter) {
    int copied = 0;
    for (std::uint32_t i = 0, n = GetSegmentCount(); i != n; ++i) {
        void* raw = nullptr;
        if (GetSegmentByIndex(i)->QueryInterface(kGZIID_cGZDBSegmentPackedFile, &raw)) {
            auto* packed = static_cast<cGZDBSegmentPackedFile*>(raw);
            copied += packed->CopyDatabaseRecords(destination, filter, false, true);
            packed->Release();
        }
    }
    return copied;
}

std::uint32_t cGZPersistDBSegmentMultiPackedFiles::ConsolidateDatabaseRecords(const cIGZString& path,
                                                                              cIGZPersistResourceKeyFilter* filter) {
    auto* target = new cGZDBSegmentPackedFile();
    target->AddRef();
    std::uint32_t result = 0xffffffffu;
    if (target->Init() && target->SetPath(path) && target->Open(true, true)) {
        result = static_cast<std::uint32_t>(
            ConsolidateDatabaseRecords(static_cast<cIGZPersistDBSegment*>(target), filter));
        target->Close();
    }
    target->Shutdown();
    target->Release();
    return result;
}
