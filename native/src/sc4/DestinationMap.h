// The traffic simulator's destination map (+0x80 in the original, a vector of rows): one byte per cell, a bit per lane group, rows
// x + 1, columns z + 1 (the off-map ring included). Port: kept a second time with the axes swapped, so that the path finder's ring
// scan (cSC4PathFinder::FindNearestStandardDest) reads adjacent bytes along either axis. Set and Assign are the only writers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sc4 {

class DestinationMap {
public:
    void Assign(std::size_t rows, std::size_t columns) {
        rows_ = rows;
        columns_ = columns;
        byRow_.assign(rows * columns, 0);
        byColumn_.assign(rows * columns, 0);
    }
    void Set(std::size_t row, std::size_t column, std::uint8_t value) {
        byRow_[row * columns_ + column] = value;
        byColumn_[column * rows_ + row] = value;
    }
    bool Contains(std::size_t row, std::size_t column) const { return row < rows_ && column < columns_; }
    bool empty() const { return rows_ == 0; }
    std::size_t size() const { return rows_; }
    std::span<const std::uint8_t> operator[](std::size_t row) const { return {byRow_.data() + row * columns_, columns_}; }
    std::span<const std::uint8_t> Column(std::size_t column) const { return {byColumn_.data() + column * rows_, rows_}; }
    std::size_t Columns() const { return columns_; }

private:
    std::size_t rows_ = 0, columns_ = 0;
    std::vector<std::uint8_t> byRow_, byColumn_;
};

}  // namespace sc4
