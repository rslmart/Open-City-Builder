// A read at a place in a file (rz/cRZFile.h ReadAt) does what a test says: the program's own pread comes before the C library's, and on Windows
// the program's import of ReadFile leads here. HeldRead: the first read after it is made waits for Go(), 5 s at most.
#pragma once

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <functional>
#include <thread>
#if defined(_WIN32)
#include "ocb_windows.h"
#include <winternl.h>
#else
#include <sys/uio.h>
#endif

// The most bytes that this read gives; below 0 it is interrupted (on Windows, which knows no such thing, it gives one). Set while nobody reads.
inline std::function<ssize_t(std::size_t)> beforeRead;
inline std::atomic<int> readsOneAtATime{0};   // through a synchronous Windows handle, whose second read waits for the first

#if defined(_WIN32)
extern "C" void* __imp_ReadFile;
inline decltype(&::ReadFile) systemReadFile;
inline BOOL WINAPI ReadFileAsTold(HANDLE file, void* out, DWORD count, DWORD* got, OVERLAPPED* at) {
    if (at) {
        static const auto query = reinterpret_cast<decltype(&::NtQueryInformationFile)>(
            reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleA("ntdll.dll"), "NtQueryInformationFile")));
        IO_STATUS_BLOCK status{};
        ULONG mode = 0;
        constexpr int kFileModeInformation = 16;
        constexpr ULONG kSynchronous = 0x10 | 0x20;   // FILE_SYNCHRONOUS_IO_ALERT, _NONALERT
        if (query(file, &status, &mode, sizeof mode, static_cast<FILE_INFORMATION_CLASS>(kFileModeInformation)) != 0 || (mode & kSynchronous)) ++readsOneAtATime;
        if (beforeRead) count = static_cast<DWORD>(std::max<ssize_t>(1, beforeRead(count)));
    }
    return systemReadFile(file, out, count, got, at);
}
inline const bool readFileIsTold = [] {
    DWORD old = 0;
    if (!::VirtualProtect(&__imp_ReadFile, sizeof(void*), PAGE_READWRITE, &old)) return false;
    systemReadFile = reinterpret_cast<decltype(&::ReadFile)>(__imp_ReadFile);
    __imp_ReadFile = reinterpret_cast<void*>(&ReadFileAsTold);
    return true;
}();
#else
extern "C" ssize_t pread(int file, void* out, std::size_t count, off_t at) {
    const ssize_t most = beforeRead ? beforeRead(count) : static_cast<ssize_t>(count);
    if (most < 0) {
        errno = EINTR;
        return -1;
    }
    const iovec part{out, static_cast<std::size_t>(most)};
    return preadv(file, &part, 1, at);
}
#endif

class HeldRead {
public:
    HeldRead() {
        beforeRead = [this](std::size_t count) {
            if (reads_++ == 0 && !Until(go_)) late_ = true;
            return static_cast<ssize_t>(count);
        };
    }
    ~HeldRead() { beforeRead = nullptr; }   // the reader is joined
    bool Reading() { return Until(reads_); }
    bool Go() {   // false: it gave up before, somebody waited for it
        const bool inTime = !late_;
        go_ = true;
        return inTime;
    }

private:
    static bool Until(const auto& done) {
        for (int i = 0; i < 5000 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return done;
    }
    std::atomic<int> reads_{0};
    std::atomic<bool> go_{false}, late_{false};
};
