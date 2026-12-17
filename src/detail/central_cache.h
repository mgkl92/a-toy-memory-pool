/**
 * @file detail/central_cache.h
 * @brief Per-class span carving and object-batch transfer between ThreadCache and PageCache.
 *
 * Lock order: CentralCache class spinlock -> PageCache bucket mutex -> PageMap mutex -> MetadataSlab mutex.
 */
#ifndef MGKL_MEMPOOL_DETAIL_CENTRAL_CACHE_H_
#define MGKL_MEMPOOL_DETAIL_CENTRAL_CACHE_H_

#include "base/common.h"
#include "base/span.h"
#include "base/stats.h"
#include "config/size_class_table.h"

#include <array>
#include <atomic>

namespace mgkl {
    class PageCache;
    class PageMap;

    class CentralCache {
    public:
        CentralCache(PageCache & pages, PoolStats & stats);

        void * FetchRange(size_t size_class, size_t * count_out);
        void ReturnRange(void * head, void * tail, size_t count, size_t size_class);

        void * AllocateLarge(size_t size);
        void DeallocateLarge(void * p);

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        Span * CreateSpanLocked(size_t size_class);

        void LinkSpanLocked(size_t size_class, Span * span);

        void UnlinkSpanLocked(size_t size_class, Span * span);

        std::array<std::atomic_flag, kNumClasses> locks_;

        std::array<Span *, kNumClasses> spans_;

        PageCache & pages_;

        PageMap & page_map_;

        PoolStats & stats_;
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_DETAIL_CENTRAL_CACHE_H_
