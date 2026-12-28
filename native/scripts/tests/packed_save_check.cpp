// packed_save_check <save.sc4>...: packs every object list of real saves (gz/PackedObjectList), unpacks it and compares each byte;
// prints sizes and times. It only reads the saves. Exit 1: a list did not come back, or was not framed as expected.
// clang++ -std=c++20 -stdlib=libc++ -O2 -Isrc scripts/tests/packed_save_check.cpp src/gz/PackedObjectList.cpp src/rz/nRZHash.cpp src/dbpf/DBPFReader.cpp -lz -o OUT
#include <cstdio>
#include <ctime>

#include "dbpf/DBPFReader.h"
#include "gz/PackedObjectList.h"

static double Seconds() { return double(std::clock()) / CLOCKS_PER_SEC; }

int main(int argc, char** argv) {
    int failed = argc < 2;
    for (int a = 1; a < argc; ++a) {
        dbpf::Package save;
        if (!save.Open(argv[a])) { std::printf("%s: not read\n", argv[a]); failed = 1; continue; }
        bool bad = false;
        std::size_t lists = 0, blocks = 0, objects = 0, plain = 0, before = 0, after = 0, other = 96, largest = 0;   // 96: the file's header
        double packing = 0, unpacking = 0;
        for (const dbpf::Entry& entry : save.Entries()) {
            other += 20;   // its place in the file's index
            const auto& [type, group, instance] = entry.id;
            if (group != 0x299b2d1b || instance != 0 || type == 0x499b23fe) { other += entry.size; continue; }   // (the class table stays)
            std::vector<std::uint8_t> list, packed, back;
            std::string error;
            PackedObjectList opened;
            if (!save.Read(entry, list)) { std::printf("list %08x: not read\n", type); bad = true; continue; }
            const double start = Seconds();
            if (!PackObjectList(list.data(), list.size(), packed)) { std::printf("list %08x: not framed as expected\n", type); bad = true; other += entry.size; continue; }
            const double middle = Seconds();
            const bool ok = UnpackObjectList(packed.data(), packed.size(), UINT32_MAX, back, error);
            unpacking += Seconds() - middle;
            packing += middle - start;
            if (!ok || back != list || !opened.Open(packed.data(), packed.size(), UINT32_MAX, error)) { std::printf("list %08x: NOT EQUAL %s\n", type, error.c_str()); bad = true; }
            ++lists;
            blocks += opened.BlockCount();
            objects += opened.ObjectCount();
            plain += list.size();
            before += entry.size;
            after += packed.size();
            largest = std::max(largest, packed.size());
        }
        std::printf("%s\n  %zu lists, %zu objects, %zu blocks; plain %zu, in the save %zu, packed %zu (largest list %zu), the rest %zu\n"
                    "  file %zu -> about %zu bytes; pack %.2f s, unpack %.2f s (processor time, one thread)%s\n",
                    argv[a], lists, objects, blocks, plain, before, after, largest, other, before + other, after + other, packing, unpacking, bad ? "  BAD" : "");
        failed |= bad;
    }
    return failed;
}
