// A table indexed by a thing's number that grows by a page at a time. A vector doubles instead: in a large city it jumps by tens of
// megabytes, holds both copies for a moment and keeps room that is never used. An entry stays where it is while the table grows.
// One thread's own, as a vector.
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

namespace scene {

template <class T>
class PagedTable {
public:
    static constexpr std::size_t kPage = 4096;   // entries

    std::size_t size() const { return size_; }
    T& operator[](std::size_t at) { return pages_[at / kPage][at % kPage]; }
    const T& operator[](std::size_t at) const { return pages_[at / kPage][at % kPage]; }
    // At least this many entries; the new ones are value-initialised. It never gets smaller.
    void grow(std::size_t size) {
        while (pages_.size() * kPage < size) pages_.push_back(std::make_unique<T[]>(kPage));
        size_ = std::max(size_, size);
    }
    void clear() {
        pages_.clear();
        size_ = 0;
    }
    std::size_t Bytes() const { return pages_.size() * kPage * sizeof(T) + pages_.capacity() * sizeof pages_[0]; }

private:
    std::vector<std::unique_ptr<T[]>> pages_;
    std::size_t size_ = 0;
};

}  // namespace scene
