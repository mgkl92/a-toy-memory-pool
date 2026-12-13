#pragma once

#include <cstddef>

namespace mgkl {

struct Span {
    void * base;
    size_t pages;

    size_t slotSize;
    size_t slots;
    size_t freeCount;
    void * freeList;

    size_t sizeClass;

    bool isFree;
    Span * next;
    Span * prev;
};

} // namespace mgkl
