// The Windows game's crash report (platform/CrashLog.h): an unhandled-exception filter that writes the exception, the faulting
// address, a backtrace as module offsets (symbolized against the release's separate debug file: addr2line -f -C -i -e
// sc4_game.exe <offset>) and the breadcrumbs to %LOCALAPPDATA%\Open City Builder\crashes\crash-<time>-<pid>.log, plus a
// minidump next to it (MiniDumpWriteDump, the format Windows debuggers read); then the default handling (Windows Error
// Reporting) goes on. The newest 10 reports are kept.
#include "platform/CrashLog.h"
#include "platform/PerfLog.h"
#include "platform/SystemInfo.h"

#include "ocb_windows.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace platform {
namespace {

std::wstring g_directory;

std::wstring CrashDirectory() {
    wchar_t base[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring dir = (length > 0 && length < MAX_PATH) ? std::wstring(base) : std::wstring(L".");
    return dir + L"\\Open City Builder\\crashes";
}

const char* ExceptionName(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION (invalid memory access)";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
        case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
        case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
        case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
        default: return "exception";
    }
}

// "module+0xOFFSET" for an address
void Describe(void* address, char* out, std::size_t size) {
    HMODULE module = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module)) {
        GetModuleFileNameA(module, name, MAX_PATH);
        const char* base = std::max(std::strrchr(name, '\\'), std::strrchr(name, '/'));
        std::snprintf(out, size, "%s+0x%llx", base ? base + 1 : name,
                      static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(module)));
    } else {
        std::snprintf(out, size, "0x%llx", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(address)));
    }
}

LONG WINAPI Filter(EXCEPTION_POINTERS* pointers) {
    static volatile LONG entered = 0;
    if (InterlockedExchange(&entered, 1)) return EXCEPTION_CONTINUE_SEARCH;   // a fault while reporting: leave it to Windows

    CreateDirectoryW((g_directory.substr(0, g_directory.rfind(L'\\'))).c_str(), nullptr);
    CreateDirectoryW(g_directory.c_str(), nullptr);
    wchar_t stem[64];
    std::swprintf(stem, 64, L"\\crash-%lld-%lu", static_cast<long long>(std::time(nullptr)), GetCurrentProcessId());
    const std::wstring logPath = g_directory + stem + L".log", dumpPath = g_directory + stem + L".dmp";

    FILE* log = _wfopen(logPath.c_str(), L"w");
    const EXCEPTION_RECORD* record = pointers ? pointers->ExceptionRecord : nullptr;
    char where[MAX_PATH + 32] = "?";
    if (record) Describe(record->ExceptionAddress, where, sizeof where);
    for (FILE* out : {log, stderr}) {
        if (!out) continue;
        std::fprintf(out, "Open City Builder crashed: %s (0x%08lx) at %s\n", record ? ExceptionName(record->ExceptionCode) : "?",
                     record ? record->ExceptionCode : 0ul, where);
        std::fprintf(out, "version %s, build %s\n", BuildVersion(), BuildId());
        if (record && record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
            std::fprintf(out, "  %s address 0x%llx\n", record->ExceptionInformation[0] == 1 ? "writing" : "reading",
                         static_cast<unsigned long long>(record->ExceptionInformation[1]));
        std::fprintf(out, "\nbacktrace (offsets: addr2line -f -C -i -e <executable> <offset>):\n");
        void* frames[62];
        const USHORT count = RtlCaptureStackBackTrace(0, 62, frames, nullptr);
        for (USHORT i = 0; i < count; ++i) {
            char frame[MAX_PATH + 32];
            Describe(frames[i], frame, sizeof frame);
            std::fprintf(out, "  #%u %s\n", i, frame);
        }
        std::fprintf(out, "\nlast actions:\n");
        BreadcrumbRing& ring = Breadcrumbs();
        const unsigned next = ring.next.load();
        for (unsigned i = 0; i < kBreadcrumbCount; ++i) {
            const char* line = ring.lines[(next + i) % kBreadcrumbCount];
            if (line[0]) std::fprintf(out, "  %s\n", line);
        }
        std::fflush(out);
    }
    if (log) std::fclose(log);

    // the minidump: dbghelp is loaded only now, so a game that never crashes never loads it
    if (HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll")) {
        using WriteDump = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                        PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
        auto write = reinterpret_cast<WriteDump>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
        HANDLE file = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (write && file != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), pointers, FALSE};
            write(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpWithIndirectlyReferencedMemory, pointers ? &info : nullptr,
                  nullptr, nullptr);
        }
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    std::fprintf(stderr, "crash report: %ls\n", logPath.c_str());
    PerfLogWrite(true);
    return EXCEPTION_CONTINUE_SEARCH;
}

// the newest 10 reports (a .log and its .dmp) stay
void PruneOldReports() {
    std::error_code error;
    std::vector<std::filesystem::path> logs;
    for (const auto& entry : std::filesystem::directory_iterator(g_directory, error))
        if (entry.path().extension() == ".log") logs.push_back(entry.path());
    std::sort(logs.begin(), logs.end());
    for (std::size_t i = 0; i + 10 < logs.size(); ++i) {
        std::filesystem::remove(logs[i], error);
        std::filesystem::remove(std::filesystem::path(logs[i]).replace_extension(".dmp"), error);
    }
}

}  // namespace

std::string StateDirectoryPath() {
    char base[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableA("LOCALAPPDATA", base, MAX_PATH);
    return (length > 0 && length < MAX_PATH) ? std::string(base) + "\\Open City Builder" : std::string();
}

void InstallCrashHandler() {
    g_directory = CrashDirectory();
    PruneOldReports();
    SetUnhandledExceptionFilter(Filter);
}

}  // namespace platform
