// The textures made, for the perf log (app/NativeModelMaker.cpp): both threads make them, the main thread writes the line.
#pragma once
#include <array>
#include <mutex>
#include <utility>
#include <vector>

#include "platform/PerfLog.h"
#include "s3d/FSH.h"

namespace native {

struct TextureCount { long count = 0, bytes = 0, bytes32 = 0; };

class TextureCounts {
public:
    using Rows = std::array<std::array<TextureCount, 8>, 5>;   // TextureKind; zoom 0..6, 7 = no city view
    void Add(int kind, int zoom, const std::vector<s3d::FshLevel>& levels) {
        const std::lock_guard lock(mutex_);
        TextureCount& c = counts_[static_cast<std::size_t>(kind)][static_cast<std::size_t>(zoom)];
        ++c.count;
        for (const s3d::FshLevel& level : levels) {
            c.bytes += static_cast<long>(level.Bytes());
            c.bytes32 += long(level.width) * level.height * 4;
        }
        changed_ = true;
    }
    // A copy, so that the line is made and written without the lock. False, and `out` as it was: none was made since the last take.
    bool Take(Rows& out) {
        const std::lock_guard lock(mutex_);
        if (!std::exchange(changed_, false)) return false;
        out = counts_;
        return true;
    }

private:
    friend struct platform::CountedLocksTest;
    platform::CountedMutex<std::mutex, platform::CountedLockId::TextureCounts> mutex_;
    Rows counts_{};
    bool changed_ = false;
};

}  // namespace native
