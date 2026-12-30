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
#include <cstdint>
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

// The functions the frames are in, from the symbol table the executable keeps in its file (the release strips only the debug
// information, which is in the separate debug file).
void WriteFunctionNames(FILE* out, void* const* frames, unsigned count, const void* stopped) {
    wchar_t path[MAX_PATH] = {};
    HMODULE self = GetModuleHandleW(nullptr);
    if (GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) return;
    const auto* image = reinterpret_cast<const std::uint8_t*>(self);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
    const DWORD symbolCount = nt->FileHeader.NumberOfSymbols;
    if (nt->FileHeader.PointerToSymbolTable == 0 || symbolCount == 0 || symbolCount > 4000000) return;
    FILE* file = _wfopen(path, L"rb");
    if (!file) return;
    constexpr std::size_t kRecord = 18;   // IMAGE_SYMBOL on disk
    std::vector<std::uint8_t> table(std::size_t{symbolCount} * kRecord);
    std::uint32_t stringSize = 0;
    std::vector<char> strings;
    if (_fseeki64(file, nt->FileHeader.PointerToSymbolTable, SEEK_SET) == 0 && std::fread(table.data(), 1, table.size(), file) == table.size() &&
        std::fread(&stringSize, 1, 4, file) == 4 && stringSize > 4 && stringSize < 256u * 1024 * 1024) {
        strings.resize(stringSize + 1);   // offsets count from the size field; the last byte stays 0
        if (std::fread(strings.data() + 4, 1, stringSize - 4, file) != stringSize - 4) strings.clear();
    }
    std::fclose(file);
    if (strings.empty()) return;
    std::fprintf(out, "\nfunctions (c++filt reads the names):\n");
    for (unsigned i = 0; i < count; ++i) {
        const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
        const auto base = reinterpret_cast<std::uintptr_t>(image);
        if (address <= base || address >= base + nt->OptionalHeader.SizeOfImage) continue;
        const std::uint64_t at = address - base - (frames[i] == stopped ? 0 : 1);   // a caller's frame holds the address after its call
        const std::uint8_t* best = nullptr;
        std::uint64_t bestStart = 0;
        for (std::size_t n = 0; n < symbolCount; n += 1 + std::size_t{table[n * kRecord + 17]}) {
            const std::uint8_t* record = &table[n * kRecord];
            std::uint32_t value = 0;
            std::int16_t section = 0;
            std::uint16_t type = 0;
            std::memcpy(&value, record + 8, 4);
            std::memcpy(&section, record + 12, 2);
            std::memcpy(&type, record + 14, 2);
            if (type != 0x20 || section < 1 || section > nt->FileHeader.NumberOfSections) continue;   // 0x20: a function
            const std::uint64_t start = std::uint64_t{sections[section - 1].VirtualAddress} + value;
            if (start > at || (best && start < bestStart)) continue;
            best = record;
            bestStart = start;
        }
        if (!best) continue;
        std::uint32_t zero = 0, offset = 0;
        std::memcpy(&zero, best, 4);
        std::memcpy(&offset, best + 4, 4);
        if (zero != 0) std::fprintf(out, "  #%u %.8s\n", i, reinterpret_cast<const char*>(best));   // short names are in the record
        else if (offset < stringSize) std::fprintf(out, "  #%u %s\n", i, &strings[offset]);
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
        const EffectNotes& effects = Effects();
        if (const char* name = effects.updating.load()) std::fprintf(out, "\neffect being updated: %s\n", name[0] ? name : "(no name)");
        if (effects.running[0]) std::fprintf(out, "\nrunning effects: %s\n", effects.running);
        std::fflush(out);
        WriteFunctionNames(out, frames, count, record ? record->ExceptionAddress : nullptr);   // last: the rest is written even if the file cannot be read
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
