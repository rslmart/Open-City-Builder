// sc4::StlportSort: std::sort as the GOG build runs it. The game was built with EA's copy of STLport, whose sort is an
// introsort: while more than 16 elements remain, the median of the first, middle and last element is the pivot of an
// unguarded partition, the right part is sorted by recursion and the loop goes on with the left part; after 2 * floor(log2 n)
// partitions a part is heap sorted instead; a final insertion sort (guarded over the first 16 elements, unguarded after them)
// finishes. Equal elements keep the order this gives them, which no other standard library gives: libstdc++, libc++ and MSVC
// all order ties differently. Checked against GOG 0x006b5ec0 / 0x006b5da0 (the growth list: introsort loop, median of three,
// partition 0x006b5480, final insertion sort 0x006b5940) and the inlined copies at 0x0070d130 (candidate lots) and 0x004aa6d0
// (connection changes).
//
// The algorithm follows STLport 4.6 (stl/_algo.c, stl/_heap.c), whose notices are kept here as its licence asks; this is a
// modified version (written for this project, iterators and comparators only):
//
//   Copyright (c) 1994 Hewlett-Packard Company
//   Copyright (c) 1996,1997 Silicon Graphics Computer Systems, Inc.
//   Copyright (c) 1997 Moscow Center for SPARC Technology
//   Copyright (c) 1999 Boris Fomitchev
//
//   This material is provided "as is", with absolutely no warranty expressed or implied. Any use is at your own risk.
//
//   Permission to use or copy this software for any purpose is hereby granted without fee, provided the above notices are
//   retained on all copies. Permission to modify the code and to distribute modified code is granted, provided the above
//   notices are retained, and a notice that the code was modified is included with the above copyright notice.
#pragma once

#include <algorithm>
#include <iterator>
#include <utility>

namespace sc4 {
namespace stlport_detail {

constexpr long kThreshold = 16;

// Port: the ends are checked in the unguarded loops. With a consistent order that changes nothing; a NaN among the keys has none, and led
// them out of the range.
template <class It, class T, class Compare>
void UnguardedLinearInsert(It first, It last, T value, Compare& compare) {
    while (last != first && compare(value, *(last - 1))) {
        *last = std::move(*(last - 1));
        --last;
    }
    *last = std::move(value);
}

template <class It, class Compare>
void InsertionSort(It first, It last, Compare& compare) {
    if (first == last) return;
    for (It i = first + 1; i != last; ++i) {
        auto value = std::move(*i);
        if (compare(value, *first)) {
            std::move_backward(first, i, i + 1);
            *first = std::move(value);
        } else {
            UnguardedLinearInsert(first, i, std::move(value), compare);
        }
    }
}

template <class It, class Compare>
void FinalInsertionSort(It first, It last, Compare& compare) {
    if (last - first > kThreshold) {
        InsertionSort(first, first + kThreshold, compare);
        for (It i = first + kThreshold; i != last; ++i) UnguardedLinearInsert(first, i, std::move(*i), compare);
    } else {
        InsertionSort(first, last, compare);
    }
}

template <class T, class Compare>
const T& Median(const T& a, const T& b, const T& c, Compare& compare) {
    if (compare(a, b)) {
        if (compare(b, c)) return b;
        if (compare(a, c)) return c;
        return a;
    }
    if (compare(a, c)) return a;
    if (compare(b, c)) return c;
    return b;
}

template <class It, class T, class Compare>
It UnguardedPartition(It first, It last, const T& pivot, Compare& compare) {
    const It begin = first, end = last;
    for (;;) {
        while (first != end && compare(*first, pivot)) ++first;
        --last;
        while (last != begin && compare(pivot, *last)) --last;
        if (!(first < last)) return first;
        std::iter_swap(first, last);
        ++first;
    }
}

template <class It, class Distance, class T, class Compare>
void PushHeap(It first, Distance hole, Distance top, T value, Compare& compare) {
    Distance parent = (hole - 1) / 2;
    while (hole > top && compare(*(first + parent), value)) {
        *(first + hole) = std::move(*(first + parent));
        hole = parent;
        parent = (hole - 1) / 2;
    }
    *(first + hole) = std::move(value);
}

template <class It, class Distance, class T, class Compare>
void AdjustHeap(It first, Distance hole, Distance length, T value, Compare& compare) {
    const Distance top = hole;
    Distance second = 2 * hole + 2;
    while (second < length) {
        if (compare(*(first + second), *(first + (second - 1)))) --second;
        *(first + hole) = std::move(*(first + second));
        hole = second;
        second = 2 * (second + 1);
    }
    if (second == length) {
        *(first + hole) = std::move(*(first + (second - 1)));
        hole = second - 1;
    }
    PushHeap(first, hole, top, std::move(value), compare);
}

// partial_sort(first, last, last): make_heap, then sort_heap (no element lies past the middle)
template <class It, class Compare>
void HeapSort(It first, It last, Compare& compare) {
    using Distance = typename std::iterator_traits<It>::difference_type;
    const Distance length = last - first;
    if (length >= 2) {
        for (Distance parent = (length - 2) / 2;; --parent) {
            auto value = std::move(*(first + parent));
            AdjustHeap(first, parent, length, std::move(value), compare);
            if (parent == 0) break;
        }
    }
    while (last - first > 1) {
        --last;
        auto value = std::move(*last);
        *last = std::move(*first);
        AdjustHeap(first, Distance(0), Distance(last - first), std::move(value), compare);
    }
}

template <class It, class Compare>
void IntrosortLoop(It first, It last, long depth, Compare& compare) {
    while (last - first > kThreshold) {
        if (depth == 0) {
            HeapSort(first, last, compare);
            return;
        }
        --depth;
        const auto pivot = Median(*first, *(first + (last - first) / 2), *(last - 1), compare);   // a copy, as STLport's _Tp(...)
        It cut = UnguardedPartition(first, last, pivot, compare);
        IntrosortLoop(cut, last, depth, compare);
        last = cut;
    }
}

}  // namespace stlport_detail

template <class It, class Compare>
void StlportSort(It first, It last, Compare compare) {
    if (first == last) return;
    long depth = 0;
    for (auto n = last - first; n != 1; n >>= 1) ++depth;
    stlport_detail::IntrosortLoop(first, last, depth * 2, compare);
    stlport_detail::FinalInsertionSort(first, last, compare);
}

}  // namespace sc4
