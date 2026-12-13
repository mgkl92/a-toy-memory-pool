#ifndef MGKL_MEMPOOL_POOL_H_
#define MGKL_MEMPOOL_POOL_H_


#include "detail/central_cache.h"
#include "detail/page_cache.h"
#include "detail/page_map.h"
#include "base/stats.h"
#include "detail/thread_cache.h"

#include <memory>
#include <utility>
#include <vector>

namespace mgkl {
    // One pool instance owns one complete stack: page map, page cache,
    // central cache, plus the per-thread caches bound to it.
    //
    // Lifetime contract: once a pool has served an allocation on a thread,
    // that thread holds a thread-local cache referring into the pool, and the
    // pool must never be destroyed afterwards (same rule tcmalloc gives its
    // pageheap). The process-wide DefaultPool satisfies this by living until
    // exit; tests that build extra pools intentionally leak them. A pool must
    // also outlive every thread using it.
    class Pool {
    public:
        Pool();

        void * Allocate(size_t size) {
            return ThisThreadCache().allocate(size);
        }

        void Deallocate(void * p) {
            if (p == nullptr) {
                return;
            }

            Span * span = page_map_.GetSpan(p);
            if (span == nullptr) {
                AbortForeign(p);
            }

            ThreadCache & cache = ThisThreadCache();
            if (span->size_class == SizeClassTable::kLargeClass) {
                cache.DeallocateLarge(p);
                return;
            }

            cache.DeallocateSpan(p, span->size_class);
        }

        void ReleaseFreeSpans(size_t keep_bytes) {
            pages_.ReleaseFreeSpans(keep_bytes);
        }

        // Copy of every counter at one instant. free_bytes/metadata_blocks are
        // read live here, so the snapshot is best-effort consistent, not a
        // transaction.
        void SnapshotStats(StatsSnapshot & out);

        // Internal access (tests, future stats/config).
        PageMap & map() {
            return page_map_;
        }
        PageCache & pages() {
            return pages_;
        }
        CentralCache & central() {
            return central_;
        }
        PoolStats & stats() {
            return stats_;
        }

    private:
        ThreadCache & ThisThreadCache();

        static void AbortForeign(void * p);

        PageMap page_map_;

        PoolStats stats_;

        PageCache pages_;

        CentralCache central_;
    };

    // Link-time address, no magic-static guard on the facade hot path
    // (same reasoning as g_sizeClassTable): Pool's constructor only
    // initializes members, no mapping happens until first allocation.
    extern Pool g_defaultPool;

    inline Pool & DefaultPool() {
        return g_defaultPool;
    }
} // namespace mgkl


#endif  // MGKL_MEMPOOL_POOL_H_
