// DBPF 1.0 package reader (SimCity 4 .dat/.sc4) with QFS (RefPack) decompression.
// Index format is the 5-dword (type, group, instance, offset, size) layout; compressed
// entries are listed by the DIR record (type 0xe86b1eef) with their uncompressed size.
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace dbpf {

struct TypeGroupInstance {
    uint32_t type = 0, group = 0, instance = 0;
    bool operator==(const TypeGroupInstance& o) const {
        return type == o.type && group == o.group && instance == o.instance;
    }
};

struct TGIHash {
    size_t operator()(const TypeGroupInstance& k) const noexcept {
        uint64_t h = (uint64_t(k.type) * 0x9E3779B185EBCA87ull) ^ (uint64_t(k.group) << 17) ^ k.instance;
        return size_t(h ^ (h >> 31));
    }
};

struct Entry {
    TypeGroupInstance id;
    uint32_t offset = 0;
    uint32_t size = 0;           // stored size
    uint32_t uncompressedSize = 0;  // 0 = not compressed (per DIR)
};

// Decompress a QFS stream (10FB header, 3-byte big-endian size). Returns false on malformed data.
bool QfsDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& out);

class Package {
public:
    // whole false: only the header, the index and the directory are read now, and Read takes each record from the file, which stays
    // open as long as the package. Such a package is read by one thread at a time.
    bool Open(const std::string& path, bool whole = true);
    const std::vector<Entry>& Entries() const { return entries_; }
    const Entry* Find(uint32_t type, uint32_t group, uint32_t instance) const;
    const Entry* FindFirstOfType(uint32_t type) const;
    // Returns the (decompressed) record bytes.
    bool Read(const Entry& e, std::vector<uint8_t>& out) const;
    uint32_t MajorVersion() const { return major_; }
    uint64_t BytesRead() const { return bytesRead_; }   // from the file so far

private:
    bool Load(uint64_t offset, uint64_t size, std::vector<uint8_t>& out) const;   // false: not all of it is in the file

    struct CloseFile { void operator()(std::FILE* f) const { std::fclose(f); } };
    std::unique_ptr<std::FILE, CloseFile> stream_;   // whole false
    std::vector<uint8_t> file_;                      // whole true
    uint64_t length_ = 0;
    mutable uint64_t bytesRead_ = 0;
    std::vector<Entry> entries_;
    std::unordered_map<TypeGroupInstance, size_t, TGIHash> lookup_;
    uint32_t major_ = 0;
};

}  // namespace dbpf
