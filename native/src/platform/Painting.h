// Painting the windows: what a paint shows comes from the windows' own state and the drawing's copies, not from the city (OCB-P5).
#pragma once
#include <utility>
#if defined(OCB_THREADCHECK)
#include <cxxabi.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

#include "platform/Backtrace.h"
#endif

namespace platform {

inline thread_local bool tPainting = false;
inline bool Painting() { return tPainting; }
// WinMgr::Plot paints; the frames of a dialog that a paint opened, and city work done inside a paint, do not.
class PaintScope {
public:
    explicit PaintScope(bool painting) : outer_(std::exchange(tPainting, painting)) {}
    ~PaintScope() { tPainting = outer_; }
    PaintScope(const PaintScope&) = delete;
    PaintScope& operator=(const PaintScope&) = delete;

private:
    bool outer_;
};

#if defined(OCB_THREADCHECK)
// SC4_PAINTCHECK=1: one line on stderr for each place that reaches the city from a paint, the first time it does: what is reached and
// the functions on the way there, nearest first. A place is what is reached and the first caller. True: this call printed one.
inline bool PaintReadsListed() {
    static const bool on = [] {
        const char* text = std::getenv("SC4_PAINTCHECK");
        return text && std::strcmp(text, "1") == 0;
    }();
    return on;
}
inline bool NotePaintRead(const char* what) {
    if (!PaintReadsListed()) return false;
    void* frames[14];
    const int count = backtrace(frames, 14);
    static std::set<std::string> seen;   // main thread only
    static std::set<std::array<void*, 6>> known;
    std::array<void*, 6> near{};
    std::copy(frames + 1, frames + std::max(1, std::min(count, 7)), near.begin());
    if (!known.insert(near).second) return false;
    std::string place = what, line;
    int named = 0;
    for (int i = 1; i < count && named < 5; ++i) {
        Dl_info info{};
        if (!dladdr(frames[i], &info) || !info.dli_sname) continue;
        int status = 0;
        char* plain = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
        std::string name = plain ? plain : info.dli_sname;
        std::free(plain);
        const std::string unnamed = "(anonymous namespace)::";
        for (std::size_t at; (at = name.find(unnamed)) != std::string::npos;) name.erase(at, unnamed.size());
        name.resize(std::min(name.size(), name.find('(')));
        // the check's own functions and what is reached itself
        if (name.find("platform::") != std::string::npos || (named == 0 && name.find(what) != std::string::npos)) continue;
        if (named++ == 0) {
            place += name;
            if (!seen.insert(place).second) return false;
        }
        line += " <- " + name;
    }
    if (named == 0 && !seen.insert(place).second) return false;
    std::fprintf(stderr, "paint check %zu: %s%s\n", seen.size(), what, line.c_str());
    return true;
}
#endif

}  // namespace platform
