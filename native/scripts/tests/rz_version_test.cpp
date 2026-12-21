// cRZVersion over a scripted platform.
#include <cstdio>
#include <cstring>

#include "platform/SimClock.h"
#include "rz/cRZVersion.h"

static int g_failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_failed; } } while (0)

struct FakePlatform : IRZVersionPlatform {
    bool haveBundle = true, haveMemory = true, haveUser = true;
    std::uint64_t hz = 2'800'000'000ull;
    bool BundleName(std::string& out) override { if (!haveBundle) return false; out = "SimCity 4"; return true; }
    bool BundleShortVersion(std::string& out) override { if (!haveBundle) return false; out = "1.2.1"; return true; }
    bool AppPath(std::string& out) override { out = "/Applications/SimCity 4.app"; return true; }
    std::uint64_t CPUFrequencyMax() override { return hz; }
    bool MemoryMB(std::uint64_t& physical, std::uint32_t& available) override { if (!haveMemory) return false; physical = 8191; available = 1001; return true; }
    bool UserName(std::string& out) override { if (!haveUser) return false; out = "mayor"; return true; }
    bool ComputerName(std::string& out) override { if (!haveUser) return false; out = "sim-mac"; return true; }
};

int main() {
    FakePlatform fake;
    SetRZVersionPlatform(&fake);
    cRZVersion version;
    cRZString s("junk");
    CHECK(version.GetModuleName(s) && std::strcmp(s.ToChar(), "SimCity 4") == 0);
    CHECK(version.GetModuleVersion(s) && std::strcmp(s.ToChar(), "1.2.1") == 0);
    CHECK(version.GetModulePath(s) && std::strcmp(s.ToChar(), "/Applications/SimCity 4.app") == 0);
    CHECK(version.GetSystemVersion(s) && std::strcmp(s.ToChar(), "Windows NT 5.1") == 0);
    CHECK(version.GetModuleVersion(std::uint32_t(3)) == 0xffffffffu);
    CHECK(version.GetCPUSpeed() == 2800 && version.GetCPUFlags() == 0 && !version.GetCPUName(s));
    // A platform that cannot tell its clock (Windows had no query: 0 Hz) is not a 0 MHz machine: Graphics Rules.sgr reads
    // cpuSpeed 0 as "low computer power" and drops City Detail to Low, and the city detail manager then removes most lot props
    // and flora from every city loaded.
    fake.hz = 0;
    CHECK(version.GetCPUSpeed() >= 2400);   // Graphics Rules' threshold for City Detail High
    fake.hz = 2'800'000'000ull;
    std::uint32_t total = 0, available = 0;
    CHECK(version.GetSystemMemory(total, available) && total == 8192 && available == 1004);   // rounded up to a multiple of 4
    {   // SC4_FIXEDSTEP: fixed numbers whatever the machine says (set before the first use of the counted clock)
        CHECK(!platform::FixedStep());
        platform::FixedStepState().on = true;
        std::uint32_t fixedTotal = 0, fixedAvailable = 0;
        CHECK(version.GetSystemMemory(fixedTotal, fixedAvailable) && fixedTotal == 16384 && fixedAvailable == 8192);
        fake.haveMemory = false;
        CHECK(version.GetSystemMemory(fixedTotal, fixedAvailable) && fixedTotal == 16384 && fixedAvailable == 8192);
        fake.haveMemory = true;
        platform::FixedStepState().on = false;
    }
    fake.haveMemory = false;
    CHECK(!version.GetSystemMemory(total, available) && total == 0x8000000 && available == 0x1000000);
    CHECK(version.GetUserNameA(s, nullptr) && std::strcmp(s.ToChar(), "mayor") == 0);
    CHECK(version.GetHostName(s, nullptr) && std::strcmp(s.ToChar(), "sim-mac") == 0);
    fake.haveBundle = false; fake.haveUser = false;
    CHECK(!version.GetModuleName(s) && std::strcmp(s.ToChar(), "") == 0);
    CHECK(!version.GetModuleVersion(s) && s.Strlen() == 0);
    CHECK(!version.GetUserNameA(s, nullptr) && std::strcmp(s.ToChar(), "?") == 0);
    cRZString fallback("nobody");
    CHECK(!version.GetUserNameA(s, &fallback) && std::strcmp(s.ToChar(), "nobody") == 0);
    CHECK(!version.GetHostName(s, nullptr) && std::strcmp(s.ToChar(), "localhost") == 0);
    SetRZVersionPlatform(nullptr);
    CHECK(GetRZVersionPlatform() != &fake);
    std::printf(g_failed ? "FAILED (%d)\n" : "OK\n", g_failed);
    return g_failed ? 1 : 0;
}
