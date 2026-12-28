#include "dbpf/DBPFReader.h"

#include <cstring>

namespace dbpf {

static uint32_t Rd32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool QfsDecompress(const uint8_t* src, size_t n, std::vector<uint8_t>& out) {
    // Records start with a 4-byte compressed size then 0x10FB and 24-bit big-endian size.
    if (n < 9) return false;
    size_t p = 4;
    if (src[p] != 0x10 || src[p + 1] != 0xFB) return false;
    uint32_t outSize = uint32_t(src[p + 2]) << 16 | uint32_t(src[p + 3]) << 8 | src[p + 4];
    p += 5;
    out.assign(outSize, 0);
    size_t o = 0;
    while (p < n && o < outSize) {
        uint8_t c = src[p++];
        size_t plain = 0, copy = 0, off = 0;
        if (c < 0x80) {
            if (p >= n) return false;
            uint8_t b1 = src[p++];
            plain = c & 3;
            copy = ((c & 0x1C) >> 2) + 3;
            off = ((uint32_t(c & 0x60) << 3) | b1) + 1;
        } else if (c < 0xC0) {
            if (p + 1 >= n) return false;
            uint8_t b1 = src[p++], b2 = src[p++];
            plain = (b1 >> 6) & 3;
            copy = (c & 0x3F) + 4;
            off = ((uint32_t(b1 & 0x3F) << 8) | b2) + 1;
        } else if (c < 0xE0) {
            if (p + 2 >= n) return false;
            uint8_t b1 = src[p++], b2 = src[p++], b3 = src[p++];
            plain = c & 3;
            copy = ((uint32_t(c & 0x0C) << 6) | b3) + 5;
            off = ((uint32_t(c & 0x10) << 12) | (uint32_t(b1) << 8) | b2) + 1;
        } else if (c < 0xFC) {
            plain = (size_t(c & 0x1F) << 2) + 4;
        } else {
            plain = c & 3;
        }
        if (plain) {
            if (p + plain > n || o + plain > outSize) return false;
            std::memcpy(&out[o], &src[p], plain);
            p += plain;
            o += plain;
        }
        if (copy) {
            if (off > o || o + copy > outSize) return false;
            for (size_t i = 0; i < copy; ++i, ++o) out[o] = out[o - off];  // overlapping copy
        }
    }
    return o == outSize;
}

// Read in parts, a save's index has some hundred lines and its pictures a few MB.
static constexpr uint64_t kMostInParts = 32u << 20, kMostLinesInParts = 1u << 16;

// File positions in 64 bits, on Windows too (long has 32 there).
static bool Seek(std::FILE* f, int64_t offset, int origin) {
#if defined(_WIN32)
    return ::_fseeki64(f, offset, origin) == 0;
#else
    return ::fseeko(f, static_cast<off_t>(offset), origin) == 0;
#endif
}

static int64_t Tell(std::FILE* f) {
#if defined(_WIN32)
    return ::_ftelli64(f);
#else
    return ::ftello(f);
#endif
}

bool Package::Load(uint64_t offset, uint64_t size, std::vector<uint8_t>& out) const {
    if (offset > length_ || size > length_ - offset) return false;   // before anything is allocated
    if (!stream_) {
        out.assign(file_.begin() + std::ptrdiff_t(offset), file_.begin() + std::ptrdiff_t(offset + size));
        return true;
    }
    if (size > kMostInParts) return false;   // a damaged length may still lie inside a large file
    out.resize(size_t(size));
    if (!Seek(stream_.get(), int64_t(offset), SEEK_SET) || std::fread(out.data(), 1, out.size(), stream_.get()) != out.size()) return false;
    bytesRead_ += size;
    return true;
}

bool Package::Open(const std::string& path, bool whole) {
    stream_.reset(std::fopen(path.c_str(), "rb"));
    if (!stream_ || !Seek(stream_.get(), 0, SEEK_END)) return false;
    const int64_t len = Tell(stream_.get());
    if (len < 96 || !Seek(stream_.get(), 0, SEEK_SET)) return false;
    length_ = uint64_t(len);
    if (whole) {
        file_.resize(size_t(len));
        if (std::fread(file_.data(), 1, file_.size(), stream_.get()) != file_.size()) return false;
        bytesRead_ = length_;
        stream_.reset();
    }
    std::vector<uint8_t> header, index, dir;
    if (!Load(0, 96, header) || std::memcmp(header.data(), "DBPF", 4) != 0) return false;
    major_ = Rd32(&header[4]);
    uint32_t count = Rd32(&header[0x24]), off = Rd32(&header[0x28]);
    if ((!whole && count > kMostLinesInParts) || !Load(off, uint64_t(count) * 20, index)) return false;
    entries_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = &index[size_t(i) * 20];
        Entry en;
        en.id = {Rd32(e), Rd32(e + 4), Rd32(e + 8)};
        en.offset = Rd32(e + 12);
        en.size = Rd32(e + 16);
        lookup_.emplace(en.id, entries_.size());   // the first of a key
        entries_.push_back(en);
    }
    // DIR record: (type, group, instance, uncompressedSize) * n
    for (const Entry& d : entries_) {
        if (d.id.type != 0xe86b1eef || d.size < 16) continue;
        if (!Load(d.offset, d.size, dir)) continue;   // damaged: the plain records can still be read
        for (size_t q = 0; q + 16 <= dir.size(); q += 16) {
            const uint8_t* r = &dir[q];
            TypeGroupInstance k{Rd32(r), Rd32(r + 4), Rd32(r + 8)};
            if (auto it = lookup_.find(k); it != lookup_.end()) entries_[it->second].uncompressedSize = Rd32(r + 12);
        }
    }
    return true;
}

const Entry* Package::Find(uint32_t t, uint32_t g, uint32_t i) const {
    auto it = lookup_.find({t, g, i});
    return it == lookup_.end() ? nullptr : &entries_[it->second];
}

const Entry* Package::FindFirstOfType(uint32_t t) const {
    for (const Entry& e : entries_) if (e.id.type == t) return &e;
    return nullptr;
}

bool Package::Read(const Entry& e, std::vector<uint8_t>& out) const {
    std::vector<uint8_t> stored;
    if (!Load(e.offset, e.size, stored)) return false;
    if (e.uncompressedSize) return QfsDecompress(stored.data(), stored.size(), out);
    out.swap(stored);
    return true;
}

}  // namespace dbpf
