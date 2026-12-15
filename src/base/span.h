/**
 * @file base/span.h
 * @brief Span metadata owned by the page cache.
 */
#ifndef MGKL_MEMPOOL_BASE_SPAN_H_
#define MGKL_MEMPOOL_BASE_SPAN_H_


#include <cstddef>

namespace mgkl {

    /// Sentinel value for Span::free_bucket when the span is not in a bucket.
    constexpr int kNoBucket = -1;

    /// Metadata for a contiguous run of pages owned by the page cache.
    struct Span {
        void * base;         ///< Start address of the mapped run.
        size_t pages;        ///< Length of the run in pages.

        size_t object_size;  ///< Object size for a carved span; 0 when uncarved.
        size_t object_count; ///< Total objects carved from the span; 0 when uncarved.
        size_t free_count;   ///< Objects currently free; equal to object_count when full.
        void * free_list;    ///< Intrusive free list of objects.

        size_t size_class;   ///< Size-class index, or SizeClassTable::kLargeClass.

        bool is_free;        ///< True while the span is held by the page cache.
        Span * next;         ///< Intrusive list link.
        Span * prev;         ///< Intrusive list link.

        /// Which PageCache free bucket holds this span (kNoBucket when none).
        /// Kept on the record because a carved remainder may be stored in a
        /// higher bucket than its natural size class.
        int free_bucket;
    };

} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_SPAN_H_
