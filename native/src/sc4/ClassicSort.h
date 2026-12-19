#pragma once

// sc4::ClassicSort: the unstable sort the original game's simulation uses, reproduced so that elements the
// comparator ties come out in the same order as in the original. The toolchain's std::sort is free to (and
// does) order ties differently, and differently again on each standard library, which makes growth pick other
// tracts and lots.
//
// For identical input sequences and comparator results, ClassicSort reproduces the original Mac game's
// permutation independently of the host standard library. Candidate-lot input order can still vary with
// allocation order, and fixed-step mode deliberately orders lots and configurations by different keys.
//
// Transcribed from the Mac x86_64 binary, version 1.2.1 (185949):
// std::__sort<bool (*&)(GrowthItem const&, GrowthItem const&)> at
// 0x10015bf1d with its helpers __sort3 0x10015c394, __sort4 0x10015c507, __sort5 0x10015c604,
// __insertion_sort_3 0x10015c754 and __insertion_sort_incomplete 0x10015c817. The candidate-lot sort
// (0x10013d9ed) and the export-neighbour sort (0x10022b2e5) are instances of the same template. This is the
// classic libc++ quicksort of that era: median of 3 (of 5 from 1000
// elements), straight insertion at 30 elements or fewer, and an early-out insertion pass after a partition that
// made no swaps. Like the original it has no recursion depth limit; it recurses into the smaller side only, so
// the stack stays O(log n), and a depth limit would change the permutation.
//
// The comparator must be a strict weak ordering: the partition loops are unguarded, as in the original.
//
// The algorithm follows LLVM's libc++ <algorithm>, whose historical MIT licence notice is reproduced here:
//
// Copyright (c) 2009-2014 by the contributors listed in CREDITS.TXT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#include <cstddef>
#include <iterator>
#include <utility>

namespace sc4 {
namespace classic_sort_detail {

// 0x10015c394: order three elements; return the number of swaps. Both comparisons are made up front.
template <class Compare, class It>
unsigned Sort3(It x, It y, It z, Compare& comp) {
    using std::swap;
    const bool yx = comp(*y, *x);
    const bool zy = comp(*z, *y);
    if (!yx) {
        if (!zy) return 0;
        swap(*y, *z);
        if (comp(*y, *x)) {
            swap(*x, *y);
            return 2;
        }
        return 1;
    }
    if (zy) {
        swap(*x, *z);
        return 1;
    }
    swap(*x, *y);
    if (comp(*z, *y)) {
        swap(*y, *z);
        return 2;
    }
    return 1;
}

// 0x10015c507
template <class Compare, class It>
unsigned Sort4(It a, It b, It c, It d, Compare& comp) {
    using std::swap;
    unsigned swaps = Sort3<Compare>(a, b, c, comp);
    if (comp(*d, *c)) {
        swap(*c, *d);
        ++swaps;
        if (comp(*c, *b)) {
            swap(*b, *c);
            ++swaps;
            if (comp(*b, *a)) {
                swap(*a, *b);
                ++swaps;
            }
        }
    }
    return swaps;
}

// 0x10015c604
template <class Compare, class It>
unsigned Sort5(It a, It b, It c, It d, It e, Compare& comp) {
    using std::swap;
    unsigned swaps = Sort4<Compare>(a, b, c, d, comp);
    if (comp(*e, *d)) {
        swap(*d, *e);
        ++swaps;
        if (comp(*d, *c)) {
            swap(*c, *d);
            ++swaps;
            if (comp(*c, *b)) {
                swap(*b, *c);
                ++swaps;
                if (comp(*b, *a)) {
                    swap(*a, *b);
                    ++swaps;
                }
            }
        }
    }
    return swaps;
}

// Move *i down into the sorted run [first, i); the caller has checked comp(*i, *(i - 1)).
template <class Compare, class It>
void InsertOne(It first, It i, Compare& comp) {
    auto value = std::move(*i);
    It hole = i;
    It prev = i;
    do {
        *hole = std::move(*--prev);
        hole = prev;
    } while (hole != first && comp(value, *(prev - 1)));
    *hole = std::move(value);
}

// 0x10015c754: sort the first three, then straight insertion of the rest.
template <class Compare, class It>
void InsertionSort3(It first, It last, Compare& comp) {
    Sort3<Compare>(first, first + 1, first + 2, comp);
    for (It i = first + 3; i != last; ++i) {
        if (comp(*i, *(i - 1))) InsertOne<Compare>(first, i, comp);
    }
}

// 0x10015c817: as InsertionSort3, but gives up after the eighth element moved; true if [first, last) is sorted.
template <class Compare, class It>
bool InsertionSortIncomplete(It first, It last, Compare& comp) {
    using std::swap;
    switch (last - first) {
    case 0:
    case 1:
        return true;
    case 2:
        if (comp(*(last - 1), *first)) swap(*first, *(last - 1));
        return true;
    case 3:
        Sort3<Compare>(first, first + 1, last - 1, comp);
        return true;
    case 4:
        Sort4<Compare>(first, first + 1, first + 2, last - 1, comp);
        return true;
    case 5:
        Sort5<Compare>(first, first + 1, first + 2, first + 3, last - 1, comp);
        return true;
    }
    Sort3<Compare>(first, first + 1, first + 2, comp);
    unsigned moved = 0;
    for (It i = first + 3; i != last; ++i) {
        if (!comp(*i, *(i - 1))) continue;
        InsertOne<Compare>(first, i, comp);
        if (++moved == 8) return i + 1 == last;   // cmp ecx, 0x8
    }
    return true;
}

// 0x10015bf1d
template <class Compare, class It>
void Sort(It first, It last, Compare& comp) {
    using std::swap;
    using Diff = typename std::iterator_traits<It>::difference_type;
    for (;;) {
    restart:
        const Diff len = last - first;
        switch (len) {   // jump table at 0x10015c298
        case 0:
        case 1:
            return;
        case 2:
            if (comp(*(last - 1), *first)) swap(*first, *(last - 1));
            return;
        case 3:
            Sort3<Compare>(first, first + 1, last - 1, comp);
            return;
        case 4:
            Sort4<Compare>(first, first + 1, first + 2, last - 1, comp);
            return;
        case 5:
            Sort5<Compare>(first, first + 1, first + 2, first + 3, last - 1, comp);
            return;
        }
        if (len <= 30) {   // cmp rcx, 0x173 (bytes of 12-byte items)
            InsertionSort3<Compare>(first, last, comp);
            return;
        }
        It m = first + len / 2;
        It lm1 = last - 1;
        unsigned swaps;
        if (len >= 1000) {   // cmp rcx, 0x2ed5
            const Diff delta = len / 4;
            swaps = Sort5<Compare>(first, first + delta, m, m + delta, lm1, comp);
        } else {
            swaps = Sort3<Compare>(first, m, lm1, comp);
        }

        It i = first;
        It j = lm1;
        if (!comp(*i, *m)) {   // 0x10015c00f: *first == pivot; find an element below it from the right
            for (;;) {
                if (i == --j) {
                    // 0x10015c1af: nothing in (first, last-1) is below the pivot, so *first is a minimum.
                    // Partition into [elements equal to *first) and [elements greater) and sort the latter.
                    ++i;
                    j = last;
                    if (!comp(*first, *--j)) {
                        for (;;) {
                            if (i == j) return;   // everything is equivalent
                            if (comp(*first, *i)) {
                                swap(*i, *j);
                                ++i;
                                break;
                            }
                            ++i;
                        }
                    }
                    if (i == j) return;
                    for (;;) {
                        while (!comp(*first, *i)) ++i;
                        while (comp(*first, *--j)) {
                        }
                        if (i >= j) break;
                        swap(*i, *j);
                        ++i;
                    }
                    first = i;
                    goto restart;
                }
                if (comp(*j, *m)) {
                    swap(*i, *j);
                    ++swaps;
                    break;
                }
            }
        }
        ++i;   // 0x10015c070
        if (i < j) {
            for (;;) {
                while (comp(*i, *m)) ++i;
                while (!comp(*--j, *m)) {
                }
                if (i > j) break;
                swap(*i, *j);
                ++swaps;
                if (m == i) m = j;   // cmove rbx, r14
                ++i;
            }
        }
        if (i != m && comp(*m, *i)) {   // 0x10015c0f7
            swap(*i, *m);
            ++swaps;
        }
        if (swaps == 0) {   // 0x10015c144: maybe already sorted
            const bool leftSorted = InsertionSortIncomplete<Compare>(first, i, comp);
            if (InsertionSortIncomplete<Compare>(i + 1, last, comp)) {
                if (leftSorted) return;
                last = i;
                continue;
            }
            if (leftSorted) {
                first = i + 1;
                continue;
            }
        }
        // 0x10015c180: recurse into the smaller side, loop on the larger.
        if (i - first < last - i) {
            Sort<Compare>(first, i, comp);
            first = i + 1;
        } else {
            Sort<Compare>(i + 1, last, comp);
            last = i;
        }
    }
}

}  // namespace classic_sort_detail

template <class It, class Compare>
void ClassicSort(It first, It last, Compare comp) {
    classic_sort_detail::Sort<Compare>(first, last, comp);
}

}  // namespace sc4
