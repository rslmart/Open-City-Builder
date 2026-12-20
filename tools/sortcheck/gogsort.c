// tools/sortcheck/gogsort.c: runs the GOG build's own growth-list sort (STLport std::sort, 0x006b5ec0, with the growth
// developer's desirability comparator 0x006b4b50) on a generated list and prints the order it leaves, so the port's
// sc4::StlportSort can be checked against the original's permutation, ties included. The exe is read at run time (never
// committed); its image is mapped at its base address as tools/names/winrun.c does.
//
//   clang -m32 -static -fno-pic -no-pie -O0 -o gogsort tools/sortcheck/gogsort.c
//   ./gogsort "scratch/testbed/game/Apps/SimCity 4.exe" N SEED MOD [shuffle]
//
// The list: N items (x = i / 64, z = i % 64, style 1); the desirability of item i is the i-th value of the generator
// seed = seed * 1103515245 + 12345, value = (seed >> 16) % MOD. With "shuffle" the items start in an order the generator
// shuffles (Fisher-Yates from the end, j = (seed >> 16) % (i + 1)). Output: one line, the FNV-1a hash of the sorted
// indexes (32-bit, over each index as 4 little-endian bytes), then the first 24 indexes.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

__attribute__((used)) uint32_t g_args[3];
__attribute__((used)) uint32_t g_func, g_savedEsp;

static void Call(void) {
    __asm__ volatile(
        "movl %%esp, g_savedEsp\n\t"
        "pushl g_args+8\n\t"
        "pushl g_args+4\n\t"
        "pushl g_args\n\t"
        "call *g_func\n\t"
        "movl g_savedEsp, %%esp\n\t"
        :
        :
        : "eax", "ecx", "edx", "ebx", "esi", "edi", "memory", "cc");
}

typedef struct { int32_t x, z, style; } Item;
typedef struct { uint32_t begin, end, cap; } Vector;

int main(int argc, char** argv) {
    if (argc < 5) { fprintf(stderr, "usage: gogsort EXE N SEED MOD [shuffle]\n"); return 2; }
    const int n = atoi(argv[2]);
    uint32_t seed = (uint32_t)strtoul(argv[3], NULL, 0);
    const uint32_t mod = (uint32_t)strtoul(argv[4], NULL, 0);
    const int shuffle = argc > 5 && !strcmp(argv[5], "shuffle");
    FILE* f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 3; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t* file = malloc((size_t)size);
    if (fread(file, 1, (size_t)size, f) != (size_t)size) return 4;
    fclose(f);
    uint32_t pe = *(uint32_t*)(file + 0x3c);
    uint16_t sections = *(uint16_t*)(file + pe + 6), optSize = *(uint16_t*)(file + pe + 20);
    uint32_t base = *(uint32_t*)(file + pe + 24 + 28), imageSize = *(uint32_t*)(file + pe + 24 + 56);
    uint8_t* image = mmap((void*)(uintptr_t)base, imageSize, PROT_READ | PROT_WRITE | PROT_EXEC,
                          MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (image != (uint8_t*)(uintptr_t)base) { fprintf(stderr, "cannot map the image at %08x\n", base); return 5; }
    uint8_t* sec = file + pe + 24 + optSize;
    for (int i = 0; i < sections; ++i, sec += 40) {
        uint32_t va = *(uint32_t*)(sec + 12), rawSize = *(uint32_t*)(sec + 16), rawPtr = *(uint32_t*)(sec + 20);
        if (rawSize) memcpy(image + va, file + rawPtr, rawSize);
    }
    const int rows = (n + 63) / 64;
    int16_t* values = calloc((size_t)rows * 64, sizeof(int16_t));
    Vector* rowVectors = calloc((size_t)rows, sizeof(Vector));
    for (int i = 0; i < n; ++i) {
        seed = seed * 1103515245u + 12345u;
        values[i] = (int16_t)((seed >> 16) % mod);
    }
    for (int r = 0; r < rows; ++r) {
        rowVectors[r].begin = (uint32_t)(uintptr_t)(values + r * 64);
        rowVectors[r].end = rowVectors[r].cap = (uint32_t)(uintptr_t)(values + r * 64 + 64);
    }
    static Vector map;
    map.begin = (uint32_t)(uintptr_t)rowVectors;
    map.end = map.cap = (uint32_t)(uintptr_t)(rowVectors + rows);
    const uint32_t mapAddress = (uint32_t)(uintptr_t)&map;
    memcpy(image + (0xb49074 - base), &mapAddress, 4);   // the comparator's map pointer (set at 0x006b6bc9)
    Item* items = calloc((size_t)n, sizeof(Item));
    for (int i = 0; i < n; ++i) { items[i].x = i / 64; items[i].z = i % 64; items[i].style = 1; }
    if (shuffle) {
        for (int i = n - 1; i > 0; --i) {
            seed = seed * 1103515245u + 12345u;
            const int j = (int)((seed >> 16) % (uint32_t)(i + 1));
            Item t = items[i]; items[i] = items[j]; items[j] = t;
        }
    }
    g_func = 0x006b5ec0;
    g_args[0] = (uint32_t)(uintptr_t)items;
    g_args[1] = (uint32_t)(uintptr_t)(items + n);
    g_args[2] = 0x006b4b50;
    Call();
    uint32_t hash = 2166136261u;
    for (int i = 0; i < n; ++i) {
        const uint32_t index = (uint32_t)(items[i].x * 64 + items[i].z);
        for (int b = 0; b < 4; ++b) { hash ^= (index >> (8 * b)) & 0xff; hash *= 16777619u; }
    }
    printf("%08x", hash);
    for (int i = 0; i < n && i < 24; ++i) printf(" %d", items[i].x * 64 + items[i].z);
    printf("\n");
    return 0;
}
