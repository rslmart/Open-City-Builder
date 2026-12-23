// Port: revision numbers for data a view derives something from (the kept shadow arrays, app/NativeShadowOverlay.cpp). A number
// is never given out twice, so an equal revision means the same object in the same state, also after another city was opened.
#pragma once
#include <atomic>
#include <cstdint>

namespace sc4 {

inline std::uint64_t NextRevision() {
    static std::atomic<std::uint64_t> last{0};
    return last.fetch_add(1, std::memory_order_relaxed) + 1;
}

}  // namespace sc4
