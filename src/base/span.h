#ifndef MEMPOOL_SRC_BASE_SPAN_H_
#define MEMPOOL_SRC_BASE_SPAN_H_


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

    // Which PageCache free bucket currently holds this span (-1 when none).
    // Kept on the record because a carved remainder may be stored in a
    // higher bucket than its natural size class.
    int bucket;
};

} // namespace mgkl


#endif  // MEMPOOL_SRC_BASE_SPAN_H_
