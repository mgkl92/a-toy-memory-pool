/**
 * @file base/span.h
 * @brief Span metadata owned by the page cache.
 */
#ifndef MGKL_MEMPOOL_BASE_SPAN_H_
#define MGKL_MEMPOOL_BASE_SPAN_H_


#include <cstddef>

namespace mgkl {

    /// Metadata for a contiguous page range owned by the page cache.
    struct Span {
        void * base;         ///< Start address of the contiguous page range.
        size_t pages;        ///< Length of the range in pages.

        size_t object_size;  ///< Object size for a class span, or requested size for a large span; stale while free.
        size_t object_count; ///< Total objects carved from the span, or 1 for a large span; stale while free.
        size_t free_count;   ///< Objects currently free; equal to object_count when full.
        void * free_list;    ///< Intrusive free list of objects.

        size_t size_class;   ///< Size-class index, or SizeClassTable::kLargeClass.

        Span * next;         ///< Intrusive list link; context depends on the owning cache.
        Span * prev;         ///< Intrusive list link; context depends on the owning cache.
    };

} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_SPAN_H_
