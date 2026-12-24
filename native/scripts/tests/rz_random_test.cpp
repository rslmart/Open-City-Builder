// cRZRandom against the GOG Windows build: RandomDoubleUniform for seed 12345 equals the values the Windows MUL step
// (0x0091372e, run in a 32-bit harness, scratch/s105/winrun) returns, bit for bit.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "platform/SimClock.h"
#include "rz/cRZRandom.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    cRZRandom random(12345);
    const std::uint64_t windows[6] = {0x3fed095ec8a00000ull, 0x3fb07bb161000000ull, 0x3fe83d3489a00000ull,
                                      0x3fd997aeb2400000ull, 0x3fce026aca800000ull, 0x3fb5572671000000ull};
    for (std::uint64_t expected : windows) {
        const double value = random.RandomDoubleUniform();
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        if (bits != expected) std::printf("got %016llx, Windows %016llx\n", static_cast<unsigned long long>(bits), static_cast<unsigned long long>(expected));
        CHECK(bits == expected);
    }
    // LaunchSeed: SC4_LAUNCHSEED repeats a run and differs from another value, two generators differ in one launch, and a
    // fixed-step run needs no variable to repeat
    auto draw = [](const char* value, std::uint32_t constant) {
        if (value) setenv("SC4_LAUNCHSEED", value, 1);
        else unsetenv("SC4_LAUNCHSEED");
        cRZRandom launch(platform::LaunchSeed(constant));
        std::array<std::uint32_t, 8> numbers{};
        for (std::uint32_t& number : numbers) number = launch.RandomUint32Uniform(1000);
        return numbers;
    };
    CHECK(draw("7", 0x0c09c0b8u) == draw("7", 0x0c09c0b8u));
    CHECK(draw("7", 0x0c09c0b8u) != draw("8", 0x0c09c0b8u));
    CHECK(draw("7", 0x0c09c0b8u) != draw("7", 0x4c09c543u));
    platform::FixedStepState().on = true;
    CHECK(draw(nullptr, 0x0c09c0b8u) == draw(nullptr, 0x0c09c0b8u));
    platform::FixedStepState().on = false;
    std::printf(failures ? "rz_random: FAILED\n" : "rz_random: all passed\n");
    return failures ? 1 : 0;
}
