#ifndef MGKL_MEMPOOL_BASE_SPAN_H_
#define MGKL_MEMPOOL_BASE_SPAN_H_


#include <cstddef>

namespace mgkl {

struct Span {
    void * base;
    size_t pages;

    size_t slot_size;
    size_t slots;
    size_t free_count;
    void * free_list;

    size_t size_class;

    bool is_free;
    Span * next;
    Span * prev;

    // Which PageCache free bucket currently holds this span (-1 when none).
    // Kept on the record because a carved remainder may be stored in a
    // higher bucket than its natural size class.
    int bucket;
};

} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_SPAN_H_
