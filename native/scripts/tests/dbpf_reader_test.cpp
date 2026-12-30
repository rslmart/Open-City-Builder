// dbpf::Package read in parts: what it takes from the file, that it gives the same records as read whole, and damaged files.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <random>
#include <string>
#include <vector>

#include "dbpf/DBPFReader.h"
#include "rz/cRZFastCompression3.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using Bytes = std::vector<std::uint8_t>;

static std::size_t largest = 0;   // the largest block asked for
void* operator new(std::size_t n) {
    if (n > largest) largest = n;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

static void Put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + std::size_t(i)] = std::uint8_t(v >> (8 * i));
}

int main() {
    // a save as a city has it: a large record, a plain picture, a packed one, the directory, the index at the end
    const Bytes large(8u << 20, 0x5a), plain(3000, 7);
    Bytes picture(5000);
    std::mt19937 rng(1);
    for (auto& b : picture) b = std::uint8_t(rng() % 5);
    cRZFastCompression3 codec;
    Bytes padded(picture), packed(codec.GetMaxLengthRequiredForCompressedData(5000));
    padded.resize(picture.size() + 2, 0);
    std::uint32_t packedSize = 0;
    CHECK(codec.CompressData(padded.data(), 5000, packed.data(), packedSize));
    packed.resize(packedSize);
    Bytes dir(16);
    Put32(dir, 0, 1), Put32(dir, 4, 2), Put32(dir, 8, 2), Put32(dir, 12, 5000);

    Bytes file(96);
    std::memcpy(file.data(), "DBPF", 4);
    const Bytes* records[] = {&large, &plain, &packed, &dir};
    const std::uint32_t types[] = {1, 1, 1, 0xe86b1eef};
    Bytes index(4 * 20);
    for (std::uint32_t i = 0; i < 4; ++i) {
        const std::uint32_t line[] = {types[i], 2, i, std::uint32_t(file.size()), std::uint32_t(records[i]->size())};
        for (int f = 0; f < 5; ++f) Put32(index, i * 20 + std::size_t(f) * 4, line[f]);
        file.insert(file.end(), records[i]->begin(), records[i]->end());
    }
    const std::uint32_t indexAt = std::uint32_t(file.size());
    Put32(file, 0x24, 4), Put32(file, 0x28, indexAt);
    file.insert(file.end(), index.begin(), index.end());

    const char* tmp = std::getenv("TMPDIR");
    const std::string path = std::string(tmp ? tmp : "/tmp") + "/dbpf_reader_test.sc4";
    auto write = [&](const Bytes& b) {
        std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
    };
    auto reads = [&](const dbpf::Package& p, std::uint32_t instance, const Bytes& want) {
        const dbpf::Entry* e = p.Find(1, 2, instance);
        Bytes out;
        return e && p.Read(*e, out) && out == want;
    };

    write(file);
    for (const bool whole : {true, false}) {
        dbpf::Package p;
        CHECK(p.Open(path, whole));
        const std::uint64_t opened = whole ? file.size() : 96 + index.size() + dir.size();   // header, index, directory
        CHECK(p.BytesRead() == opened);
        CHECK(reads(p, 1, plain) && reads(p, 2, picture) && !p.Find(1, 2, 9));   // 9: a picture that is not there
        std::printf("read %llu of %zu bytes (%s)\n", static_cast<unsigned long long>(p.BytesRead()), file.size(), whole ? "whole" : "in parts");
        CHECK(p.BytesRead() == (whole ? opened : opened + plain.size() + packed.size()));   // packed: as stored
        CHECK(reads(p, 0, large));
    }

    // damaged: refused without a crash (the address sanitizer looks on) and without a large allocation
    auto opens = [&](std::size_t at, std::uint32_t value) {
        Bytes b = file;
        Put32(b, at, value);
        write(b);
        return dbpf::Package().Open(path, false);
    };
    largest = 0;
    CHECK(!opens(0, 0));                                    // not a package
    CHECK(!opens(0x24, 0xffffffffu));                       // more records than the file has room for
    CHECK(!opens(0x28, 0xfffffff0u));                       // the index past the end
    for (const std::size_t length : {std::size_t(0), std::size_t(95), std::size_t(96), file.size() - 1}) {   // cut
        write(Bytes(file.begin(), file.begin() + std::ptrdiff_t(length)));
        CHECK(!dbpf::Package().Open(path, false));
    }
    for (const std::size_t at : {indexAt + 20 + 12, indexAt + 20 + 16}) {   // one record's place or size
        Bytes b = file;
        Put32(b, at, 0xfffffff0u);
        write(b);
        dbpf::Package p;
        CHECK(p.Open(path, false) && !reads(p, 1, plain) && reads(p, 2, picture));
    }

    for (const bool whole : {true, false})   // the directory past the end, or too long: the plain records stay readable
        for (const std::size_t at : {indexAt + 3 * 20 + 12, indexAt + 3 * 20 + 16}) {
            Bytes b = file;
            Put32(b, at, 0xfffffff0u);
            write(b);
            dbpf::Package p;
            CHECK(p.Open(path, whole) && reads(p, 1, plain) && !reads(p, 2, picture));
        }

    // counts and lengths that lie inside a large (sparse) file: no large allocation either
    const auto inLarge = [&](std::size_t at, std::uint32_t value) {
        Bytes b = file;
        Put32(b, at, value);
        write(b);
        std::filesystem::resize_file(path, 600u << 20);
        largest = 0;
        dbpf::Package p;
        return p.Open(path, false) && reads(p, 1, plain);
    };
    CHECK(!inLarge(0x24, 25u << 20) && largest < (1u << 20));
    CHECK(!inLarge(indexAt + 20 + 16, 500u << 20) && largest < (1u << 20));

    // a key twice in the directory: its last line holds, as before
    {
        Bytes b = file;
        const std::uint32_t twice = std::uint32_t(b.size());
        b.insert(b.end(), dir.begin(), dir.end()), b.insert(b.end(), dir.begin(), dir.end());
        Put32(b, twice + 12, 0);
        for (int i = 0; i < 3; ++i) b.insert(b.end(), dir.begin(), dir.end());   // more lines than records
        Put32(b, indexAt + 3 * 20 + 12, twice), Put32(b, indexAt + 3 * 20 + 16, 5 * 16);
        write(b);
        for (const bool whole : {true, false}) {
            dbpf::Package p;
            CHECK(p.Open(path, whole) && reads(p, 2, picture));
        }
    }

    // a place above 2 GB (a sparse file): read, not wrapped round
    {
        const std::uint32_t far = 0x90000000u;
        Bytes b = file;
        Put32(b, indexAt + 20 + 12, far);
        write(b);
        std::filesystem::resize_file(path, std::uint64_t{far} + plain.size());
        std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(std::streamoff(far));
        f.write(reinterpret_cast<const char*>(plain.data()), std::streamsize(plain.size()));
        f.close();
        dbpf::Package p;
        CHECK(f && p.Open(path, false) && reads(p, 1, plain) && p.BytesRead() < 16384);
    }
    std::remove(path.c_str());

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("dbpf_reader: all tests passed");
    return 0;
}
