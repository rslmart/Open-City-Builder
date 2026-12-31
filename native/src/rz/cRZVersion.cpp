#include "rz/cRZVersion.h"
#include "platform/SimClock.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#if defined(_WIN32)
#include "ocb_windows.h"
#if defined(__x86_64__) || defined(__i386__)
#include <x86intrin.h>
#endif
#else
#include <unistd.h>
#endif

#ifdef __linux__
#include <sys/sysinfo.h>
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

namespace {

class DefaultPlatform final : public IRZVersionPlatform {
public:
    bool BundleName(std::string&) override { return false; }
    bool BundleShortVersion(std::string&) override { return false; }
    bool AppPath(std::string& out) override {
#ifdef __linux__
        // the executable's folder and the original's name: the preferences are "<user data>/SimCity 4.cfg" as on the PC
        char buffer[4096];
        const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof buffer - 1);
        if (length > 0) {
            std::string exe(buffer, std::size_t(length));
            out = exe.substr(0, exe.rfind('/') + 1) + "SimCity 4";
            return true;
        }
#endif
        const char* path = std::getenv("PWD");
        if (path == nullptr) return false;
        out = path;
        return true;
    }
    std::uint64_t CPUFrequencyMax() override {
#ifdef __APPLE__
        std::uint64_t hz = 0;
        std::size_t size = sizeof(hz);
        sysctlbyname("hw.cpufrequency_max", &hz, &size, nullptr, 0);   // Intel Macs only: Apple Silicon has no clock sysctl (0)
        return hz;
#elif defined(__linux__)
        // the fastest core's rated maximum (cpufreq, kHz), else the highest current clock /proc/cpuinfo lists (MHz)
        std::uint64_t best = 0;
        for (int cpu = 0; cpu < 1024; ++cpu) {
            const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/cpuinfo_max_freq";
            std::FILE* f = std::fopen(path.c_str(), "r");
            if (!f) {
                if (cpu > 0) break;
                continue;
            }
            unsigned long long khz = 0;
            if (std::fscanf(f, "%llu", &khz) == 1 && khz * 1000 > best) best = khz * 1000;
            std::fclose(f);
        }
        if (best == 0) {
            if (std::FILE* f = std::fopen("/proc/cpuinfo", "r")) {
                char line[256];
                while (std::fgets(line, sizeof line, f)) {
                    double mhz = 0;
                    if (std::strncmp(line, "cpu MHz", 7) == 0 && std::sscanf(std::strchr(line, ':') ? std::strchr(line, ':') + 1 : line, "%lf", &mhz) == 1 &&
                        mhz * 1e6 > static_cast<double>(best))
                        best = static_cast<std::uint64_t>(mhz * 1e6);
                }
                std::fclose(f);
            }
        }
        return best;
#elif defined(_WIN32) && (defined(__x86_64__) || defined(__i386__))
        // As the original does (Windows 0x00892ea0): the processor's cycle counter timed against the system's counter, here
        // over a fiftieth of a second, once.
        static const std::uint64_t measured = [] {
            LARGE_INTEGER perSecond{}, start{}, now{};
            if (!QueryPerformanceFrequency(&perSecond) || perSecond.QuadPart <= 0) return std::uint64_t{0};
            QueryPerformanceCounter(&start);
            const std::uint64_t first = __rdtsc();
            do QueryPerformanceCounter(&now);
            while (now.QuadPart - start.QuadPart < perSecond.QuadPart / 50);
            const std::uint64_t cycles = __rdtsc() - first;
            return cycles * static_cast<std::uint64_t>(perSecond.QuadPart) / static_cast<std::uint64_t>(now.QuadPart - start.QuadPart);
        }();
        return measured;
#else
        return 0;
#endif
    }
    bool MemoryMB(std::uint64_t& physical, std::uint32_t& available) override {
#ifdef __APPLE__
        const mach_port_t host = mach_host_self();
        vm_size_t pageSize = 0;
        host_page_size(host, &pageSize);
        vm_statistics_data_t stats{};
        mach_msg_type_number_t statCount = HOST_VM_INFO_COUNT;
        host_statistics(host, HOST_VM_INFO, reinterpret_cast<host_info_t>(&stats), &statCount);
        host_basic_info_data_t info{};
        mach_msg_type_number_t infoCount = HOST_BASIC_INFO_COUNT;
        if (host_info(host, HOST_BASIC_INFO, reinterpret_cast<host_info_t>(&info), &infoCount) != KERN_SUCCESS) return false;
        physical = info.max_mem >> 20;
        available = static_cast<std::uint32_t>((static_cast<std::uint64_t>(stats.free_count) * pageSize) >> 20)
                  + static_cast<std::uint32_t>((static_cast<std::uint64_t>(stats.inactive_count) * pageSize) >> 20);
        return true;
#elif defined(__linux__)
        struct sysinfo info{};
        if (::sysinfo(&info) != 0) return false;
        physical = (std::uint64_t(info.totalram) * info.mem_unit) >> 20;
        available = static_cast<std::uint32_t>(((std::uint64_t(info.freeram) + info.bufferram) * info.mem_unit) >> 20);
        return true;
#elif defined(_WIN32)
        MEMORYSTATUSEX status{};
        status.dwLength = sizeof status;
        if (!GlobalMemoryStatusEx(&status)) return false;
        physical = status.ullTotalPhys >> 20;
        available = static_cast<std::uint32_t>(status.ullAvailPhys >> 20);
        return true;
#else
        (void)physical; (void)available;
        return false;
#endif
    }
    bool UserName(std::string& out) override {
        const char* name = std::getenv("USER");
        if (name == nullptr || *name == '\0') return false;
        out = name;
        return true;
    }
    bool ComputerName(std::string& out) override {
        char buffer[256];
#if defined(_WIN32)
        DWORD size = sizeof(buffer);
        if (!GetComputerNameA(buffer, &size)) return false;
#else
        if (gethostname(buffer, sizeof(buffer)) != 0) return false;
#endif
        buffer[sizeof(buffer) - 1] = '\0';
        out = buffer;
        return true;
    }
};

DefaultPlatform g_default;
IRZVersionPlatform* g_platform = &g_default;

}  // namespace

IRZVersionPlatform* GetRZVersionPlatform() { return g_platform; }
void SetRZVersionPlatform(IRZVersionPlatform* platform) { g_platform = platform ? platform : &g_default; }

bool cRZVersion::GetModulePath(cRZString& out) {   // 0x100041db2
    std::string path;
    if (!GetRZVersionPlatform()->AppPath(path)) return false;
    out.AssignFromCString(path.c_str());
    return true;
}

bool cRZVersion::GetModuleName(cRZString& out) {   // 0x100041dc6
    std::string name;
    if (!GetRZVersionPlatform()->BundleName(name)) {
        out.str().erase();
        return false;
    }
    out.str() = name;
    return true;
}

bool cRZVersion::GetModuleVersion(cRZString& out) {   // 0x100041f62
    std::string version;
    if (!GetRZVersionPlatform()->BundleShortVersion(version)) {
        out.str().erase();
        return false;
    }
    out.str() = version;
    return true;
}

bool cRZVersion::GetSystemVersion(cRZString& out) {   // 0x100042122
    out.AssignFromCString("Windows NT 5.1");
    return true;
}

std::uint32_t cRZVersion::GetModuleVersion(std::uint32_t) { return 0xffffffffu; }   // 0x100042142

std::uint32_t cRZVersion::GetCPUSpeed() {   // 0x10004214e
    const std::uint32_t mhz = static_cast<std::uint32_t>(GetRZVersionPlatform()->CPUFrequencyMax() / 1000000);
    // Port: a machine whose clock cannot be read (Apple Silicon, a query that fails) counts as 3.2 GHz, the M1's performance-core
    // clock and well below any machine the port runs on. Read as 0, Graphics Rules.sgr took it for "low computer power": no cars or
    // pedestrians, and City Detail Low, whose city detail manager removes most lot props and flora from every city loaded.
    return mhz != 0 ? mhz : 3200;
}

bool cRZVersion::GetSystemMemory(std::uint32_t& totalMB, std::uint32_t& availableMB) {   // 0x1000421ac
    if (platform::FixedStep()) {
        // A counted run must not depend on the memory the machine has free. 2 GB is the most the 32-bit call at Windows
        // 0x0089157c (GlobalMemoryStatus) reports to the original.
        totalMB = availableMB = 2048;
        return true;
    }
    std::uint64_t physical = 0;
    std::uint32_t available = 0;
    if (!GetRZVersionPlatform()->MemoryMB(physical, available)) {
        availableMB = 0x1000000;
        totalMB = 0x8000000;
        return false;
    }
    // Match the legacy Windows call at 0x0089157c: each physical memory
    // figure is capped at 2,047 MB before the game rounds up to 2,048 MB.
    constexpr std::uint32_t kLegacyMaxMemoryMB = 2047;
    physical = std::min<std::uint64_t>(physical, kLegacyMaxMemoryMB);
    available = std::min(available, kLegacyMaxMemoryMB);
    totalMB = ((static_cast<std::uint32_t>(physical) - 1U) | 3U) + 1U;
    availableMB = ((available - 1U) | 3U) + 1U;
    return true;
}

bool cRZVersion::GetUserNameA(cRZString& out, const cRZString* fallback) {   // 0x10004227a
    std::string name;
    if (!GetRZVersionPlatform()->UserName(name)) {
        if (fallback == nullptr) out.str() = "?";
        else out.str() = fallback->str();
        return false;
    }
    out.str() = name;
    return true;
}

bool cRZVersion::GetHostName(cRZString& out, const cRZString* fallback) {   // 0x10004244e
    std::string name;
    if (!GetRZVersionPlatform()->ComputerName(name)) {
        if (fallback == nullptr) out.str() = "localhost";
        else out.str() = fallback->str();
        return false;
    }
    out.str() = name;
    return true;
}
