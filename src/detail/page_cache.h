/**
 * @file detail/page_cache.h
 * @brief Sharded free-span cache between CentralCache and the OS.
 */
#ifndef MGKL_MEMPOOL_DETAIL_PAGE_CACHE_H_
#define MGKL_MEMPOOL_DETAIL_PAGE_CACHE_H_

#include "base/common.h"
#include "base/metadata_slab.h"
#include "base/span.h"
#include "base/stats.h"
#include "detail/page_map.h"

#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>

namespace mgkl {
    // Free-span cache. One mutex guarded every span handoff, and the large-
    // object path made that lock the whole pool: four threads round-tripping
    // 512 KiB spans measured about one sixth of the single-thread rate. The
    // cache is now sharded by span size class (powers of two starting at 8
    // pages); each bucket owns its maps and lock. Allocation
    // tries the exact class first, then walks higher buckets without ever
    // holding two bucket locks. Coalescing only merges neighbours inside
    // the same bucket - cross-bucket merge would need nested locks and buys
    // little for size-stable workloads.
    class PageCache {
    public:
        PageCache(PageMap & map, PoolStats & stats) : page_map_(map), stats_(stats) {}

        Span * AllocateSpan(size_t npages);

        void DeallocateSpan(Span * span);

        void ReleaseFreeSpans(size_t keep_bytes);

        size_t free_bytes() const {
            return free_bytes_.load(std::memory_order_relaxed);
        }

        PageMap & page_map() {
            return page_map_;
        }

        size_t metadata_blocks() const {
            return spans_.block_count();
        }

        static const size_t kBucketCount = 17;  // 8 pages .. 8*2^16 pages

    private:
        struct Bucket {
            std::mutex mutex;
            std::map<size_t, Span *> free_spans;  // pages -> chain head
            std::map<void *, Span *> free_by_base;  // base -> free span for same-bucket coalescing
        };

        static size_t BucketIndex(size_t npages);

        void * SystemAlloc(size_t npages);

        void LinkFree(Bucket & bucket, Span * span);

        void UnlinkFree(Bucket & bucket, Span * span);

        void TrimTo(size_t keep_bytes);

        Bucket buckets_[kBucketCount];

        std::atomic<size_t> free_bytes_ { 0 };

        PageMap & page_map_;

        PoolStats & stats_;

        MetadataSlab spans_ { sizeof(Span) };
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_DETAIL_PAGE_CACHE_H_
