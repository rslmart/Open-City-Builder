// How one thread sleeps until another wakes it (the simulation's, platform/CityLock.h), without a mutex: who wakes never waits for the sleeper,
// wherever that one is put aside. A wake is kept until the next Forget: one that comes just before the sleep ends it at once. (Not the standard's
// semaphore: libc++ sleeps for a time by looking again and again, up to 8 ms apart.)
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#elif defined(_WIN32)
// windows.h's own, and not that header: half of the game includes this one
extern "C" {
__declspec(dllimport) void* __stdcall CreateEventW(struct _SECURITY_ATTRIBUTES*, int, int, const wchar_t*);
__declspec(dllimport) int __stdcall SetEvent(void*);
__declspec(dllimport) int __stdcall ResetEvent(void*);
__declspec(dllimport) int __stdcall CloseHandle(void*);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void*, unsigned long);
}
#else
#include <atomic>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <ctime>
#include <unistd.h>
#endif

namespace platform {

class WakeUp {
public:
#if defined(__APPLE__)
    ~WakeUp() { dispatch_release(semaphore_); }
    void Wake() { dispatch_semaphore_signal(semaphore_); }                             // any thread
    void Forget() { while (dispatch_semaphore_wait(semaphore_, DISPATCH_TIME_NOW) == 0) {} }   // the sleeper's, before it looks for what there is to do
#elif defined(_WIN32)
    ~WakeUp() { ::CloseHandle(event_); }
    void Wake() { ::SetEvent(event_); }
    void Forget() { ::ResetEvent(event_); }
#else
    void Wake() {
        woken_.store(1);
        ::syscall(SYS_futex, &woken_, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
    void Forget() { woken_.store(0); }
#endif
    void Sleep(double ms) {   // the sleeper's: until it is woken, or so long; negative: no end
        using namespace std::chrono;
        const auto end = steady_clock::now() + duration_cast<steady_clock::duration>(duration<double, std::milli>(std::clamp(ms, 0.0, 1e9)));
        do {
            const std::int64_t left = std::max<std::int64_t>(duration_cast<nanoseconds>(end - steady_clock::now()).count(), 0);
#if defined(__APPLE__)
            if (dispatch_semaphore_wait(semaphore_, ms < 0 ? DISPATCH_TIME_FOREVER : dispatch_time(DISPATCH_TIME_NOW, left)) == 0) return;
#elif defined(_WIN32)
            if (::WaitForSingleObject(event_, ms < 0 ? 0xffffffffu : static_cast<unsigned long>((left + 999999) / 1000000)) == 0) return;
#else
            const std::timespec time{static_cast<std::time_t>(left / 1000000000), static_cast<long>(left % 1000000000)};
            if (woken_.load()) return;
            ::syscall(SYS_futex, &woken_, FUTEX_WAIT_PRIVATE, 0, ms < 0 ? nullptr : &time, nullptr, 0);
#endif
        } while (ms < 0 || steady_clock::now() < end);
    }

    WakeUp() = default;
    WakeUp(const WakeUp&) = delete;
    WakeUp& operator=(const WakeUp&) = delete;

private:
#if defined(__APPLE__)
    const dispatch_semaphore_t semaphore_ = dispatch_semaphore_create(0);
#elif defined(_WIN32)
    void* const event_ = ::CreateEventW(nullptr, 0, 0, nullptr);
#else
    std::atomic<std::uint32_t> woken_{0};
#endif
};

}  // namespace platform
