// A read at a place in a file (pread, rz/cRZFile.h ReadAt) does what a test says. The program's own pread comes before the C library's.
// HeldRead: the first read after it is made waits for Go(), 5 s at most.
#pragma once

#include <sys/uio.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <functional>
#include <thread>

// The most bytes that this read gives; below 0 it is interrupted. Set while nobody reads.
inline std::function<ssize_t(std::size_t)> beforeRead;

extern "C" ssize_t pread(int file, void* out, std::size_t count, off_t at) {
    const ssize_t most = beforeRead ? beforeRead(count) : static_cast<ssize_t>(count);
    if (most < 0) {
        errno = EINTR;
        return -1;
    }
    const iovec part{out, static_cast<std::size_t>(most)};
    return preadv(file, &part, 1, at);
}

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
