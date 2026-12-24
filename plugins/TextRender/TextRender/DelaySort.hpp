#pragma once

// std::sort of the MSVC library that textrender.dll uses (0x10019060,
// feature 0015 REVERSE section 13). It is not stable: same-delay characters
// of two `same` tracks can change order above 32 items, and scripts see
// that order. libc++ std::sort gives a different order, so this is a port.
template <class It, class Less>
static void msvcMed3(It a, It b, It c, Less less) {
    if(less(*b, *a)) std::iter_swap(a, b);
    if(less(*c, *b)) {
        std::iter_swap(b, c);
        if(less(*b, *a)) std::iter_swap(a, b);
    }
}

template <class It, class Less>
static void msvcMedian(It first, It mid, It last, Less less) {
    auto const count = last - first; // last is the last element
    if(count > 40) {
        auto const step = (count + 1) / 8;
        msvcMed3(first, first + step, first + 2 * step, less);
        msvcMed3(mid - step, mid, mid + step, less);
        msvcMed3(last - 2 * step, last - step, last, less);
        msvcMed3(first + step, mid, last - step, less);
    } else {
        msvcMed3(first, mid, last, less);
    }
}

template <class It, class Less>
static std::pair<It, It> msvcPartition(It first, It last, Less less) {
    It mid = first + (last - first) / 2;
    msvcMedian(first, mid, last - 1, less);
    It pFirst = mid;
    It pLast = pFirst + 1;
    auto same = [&](It a, It b) { return !less(*a, *b) && !less(*b, *a); };
    while(first < pFirst && same(pFirst - 1, pFirst)) --pFirst;
    while(pLast < last && same(pLast, pFirst)) ++pLast;
    It gFirst = pLast;
    It gLast = pFirst;
    for(;;) {
        for(; gFirst < last; ++gFirst) {
            if(less(*pFirst, *gFirst)) continue;
            if(less(*gFirst, *pFirst)) break;
            if(pLast != gFirst) std::iter_swap(pLast, gFirst);
            ++pLast;
        }
        for(; first < gLast; --gLast) {
            if(less(*(gLast - 1), *pFirst)) continue;
            if(less(*pFirst, *(gLast - 1))) break;
            if(--pFirst != gLast - 1) std::iter_swap(pFirst, gLast - 1);
        }
        if(gLast == first && gFirst == last) return {pFirst, pLast};
        if(gLast == first) {
            if(pLast != gFirst) std::iter_swap(pFirst, pLast);
            ++pLast;
            std::iter_swap(pFirst++, gFirst++);
        } else if(gFirst == last) {
            if(--gLast != --pFirst) std::iter_swap(gLast, pFirst);
            std::iter_swap(pFirst, --pLast);
        } else {
            std::iter_swap(gFirst++, --gLast);
        }
    }
}

template <class It, class Less>
static void msvcInsertion(It first, It last, Less less) {
    if(first == last) return;
    for(It next = first + 1; next != last; ++next) {
        auto value = std::move(*next);
        if(less(value, *first)) {
            std::move_backward(first, next, next + 1);
            *first = std::move(value);
        } else {
            It hole = next;
            for(It prev = hole - 1; less(value, *prev); --prev) {
                *hole = std::move(*prev);
                hole = prev;
            }
            *hole = std::move(value);
        }
    }
}

template <class It, class Less>
static void msvcSortRange(It first, It last, std::ptrdiff_t ideal, Less less) {
    for(;;) {
        if(last - first <= 32) {
            msvcInsertion(first, last, less);
            return;
        }
        if(ideal <= 0) {
            // ponytail: libc++ heap order, not the MSVC one. Only an
            // adversarial delay pattern gets here.
            std::make_heap(first, last, less);
            std::sort_heap(first, last, less);
            return;
        }
        auto const mid = msvcPartition(first, last, less);
        ideal = ideal / 2 + ideal / 4;
        if(mid.first - first < last - mid.second) {
            msvcSortRange(first, mid.first, ideal, less);
            first = mid.second;
        } else {
            msvcSortRange(mid.second, last, ideal, less);
            last = mid.first;
        }
    }
}

template <class It, class Less>
static void msvcSort(It first, It last, Less less) {
    msvcSortRange(first, last, last - first, less);
}
