// sc4::ClassicSort — unit test. Sorts a real growth list (190 zoned tracts of a 128x128 city, a 32x32 grid of
// four-cell tracts, in x-major order; 172 of them tied at desirability 78) by descending desirability and checks
// the exact order the original game's sort produces; that order is what decides which tied tracts growth tries first.

#include "sc4/ClassicSort.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {

struct Item {
    int desirability;
    int index;
};

const int kDesirability[190] = {
    70,70,70,70,70,72,72,77,78,78,78,78,78,78,70,70,72,72,72,78,78,78,78,78,78,78,78,78,72,72,72,72,78,78,78,78,
    78,78,78,78,78,78,72,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,
    78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,
    78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,
    78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,78,
    78,78,78,78,78,78,78,78,78,78,
};

// The order the original's sort gives (the indices into kDesirability).
const int kExpected[190] = {
    95, 188, 187, 186, 185, 184, 183, 182, 8, 9, 10, 11, 12, 13, 181, 180, 179, 178, 177, 19, 20, 21, 22, 23,
    24, 25, 26, 27, 176, 175, 174, 173, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 172, 43, 44, 45, 46, 47, 48,
    49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75,
    76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 189, 96, 97, 98, 99, 100, 101,
    102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122,
    123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
    144, 145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 164,
    165, 166, 167, 168, 169, 170, 171, 7, 42, 31, 30, 29, 28, 18, 17, 16, 6, 5, 15, 14, 4, 3, 2, 1, 0
};

bool Higher(const Item& a, const Item& b) { return a.desirability > b.desirability; }

}  // namespace

int main() {
    std::vector<Item> items;
    for (int i = 0; i < 190; ++i) items.push_back(Item{kDesirability[i], i});
    std::vector<Item> classic = items;
    sc4::ClassicSort(classic.begin(), classic.end(), Higher);
    int failures = 0;
    for (int i = 0; i < 190; ++i) {
        if (classic[static_cast<std::size_t>(i)].index != kExpected[i]) {
            std::fprintf(stderr, "FAIL position %d: index %d, expected %d\n", i, classic[static_cast<std::size_t>(i)].index,
                         kExpected[i]);
            ++failures;
        }
    }
    // The toolchain's std::sort may order the tied tracts differently (libc++ 14 and later, libstdc++ and MSVC do).
    std::vector<Item> plain = items;
    std::sort(plain.begin(), plain.end(), Higher);
    int differing = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) differing += plain[i].index != classic[i].index;
    std::printf("std::sort places %d of 190 tracts differently\n", differing);
    if (failures) return 1;
    std::printf("sc4_classicsort: all checks passed\n");
    return 0;
}
