#pragma once

#include "CentralCache.hpp"
#include "PageCache.hpp"
#include "PageMap.hpp"
#include "ThreadCache.hpp"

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

        void * Allocate(size_t size);
        void Deallocate(void * p);

        void ReleaseFreeSpans(size_t keepBytes) {
            pages_.releaseFreeSpans(keepBytes);
        }

        // Internal access (tests, future stats/config).
        PageMap & map() {
            return pageMap_;
        }
        PageCache & pages() {
            return pages_;
        }
        CentralCache & central() {
            return central_;
        }

    private:
        ThreadCache & threadCache();

        PageMap pageMap_;
        PageCache pages_;
        CentralCache central_;
    };

    Pool & DefaultPool();
} // namespace mgkl
