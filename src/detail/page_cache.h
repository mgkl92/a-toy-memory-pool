#ifndef MEMPOOL_SRC_PAGE_PAGE_CACHE_H_
#define MEMPOOL_SRC_PAGE_PAGE_CACHE_H_


#include "base/common.h"
#include "base/metadata_slab.h"
#include "detail/page_map.h"
#include "base/span.h"
#include "base/stats.h"

#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>

namespace mgkl {
    // Free-span cache. One mutex guarded every span handoff, and the large-
    // object path made that lock the whole pool: four threads round-tripping
    // 512 KiB spans measured about one sixth of the single-thread rate. The
    // cache is now sharded by span size class (powers of two starting at 8
    // pages); each bucket owns its map, byte tally, and lock. Allocation
    // tries the exact class first, then walks higher buckets without ever
    // holding two bucket locks. Coalescing only merges neighbours inside
    // the same bucket - cross-bucket merge would need nested locks and buys
    // little for size-stable workloads.
    class PageCache {
    public:
        PageCache(PageMap & map, PoolStats & stats) : pageMap_(map), stats_(stats) {
            for (size_t b = 0; b < kBucketCount; ++b) {
                buckets_[b].bytes = 0;
            }
        }

        Span * AllocateSpan(size_t npages);

        void DeallocateSpan(Span * span);

        void releaseFreeSpans(size_t keepBytes);

        size_t free_bytes() const {
            return totalBytes_.load(std::memory_order_relaxed);
        }

        PageMap & page_map() {
            return pageMap_;
        }

        size_t metadata_blocks() const {
            return spans_.block_count();
        }

        static const size_t kBucketCount = 17;  // 8 pages .. 8*2^16 pages

    private:
        struct Bucket {
            std::mutex mutex;
            std::map<size_t, Span *> freeSpans;  // pages -> chain head
            size_t bytes;                        // guarded by this mutex
        };

        static size_t BucketIndex(size_t npages);

        void * SystemAlloc(size_t npages);

        void linkFree(Bucket & bucket, Span * span);

        void unlinkFree(Bucket & bucket, Span * span);

        void TrimTo(size_t keepBytes);

        Bucket buckets_[kBucketCount];

        std::atomic<size_t> totalBytes_ { 0 };

        PageMap & pageMap_;

        PoolStats & stats_;

        MetadataSlab spans_ { sizeof(Span) };
    };
} // namespace mgkl


#endif  // MEMPOOL_SRC_PAGE_PAGE_CACHE_H_
