#include "Pool.hpp"

#include <cstdio>
#include <cstdlib>

namespace mgkl {
    namespace {
        // The calling thread's cache for one pool. Entries are destroyed
        // when the thread exits (flushing through the destructor), and each
        // pool's first use on a thread constructs its own entry.
        struct CacheEntry {
            Pool * pool;
            std::unique_ptr<ThreadCache> cache;
        };

        struct CacheHolder {
            std::vector<CacheEntry> entries;
        };

        thread_local CacheHolder g_holder;
    } // namespace

    Pool::Pool() : pages_(pageMap_, stats_), central_(pages_, stats_) {}

    ThreadCache & Pool::threadCache() {
        for (CacheEntry & entry : g_holder.entries) {
            if (entry.pool == this) {
                return *entry.cache;
            }
        }

        CacheEntry entry;
        entry.pool = this;
        entry.cache.reset(new ThreadCache(central_, stats_));
        g_holder.entries.push_back(std::move(entry));
        return *g_holder.entries.back().cache;
    }

    void * Pool::Allocate(size_t size) {
        return threadCache().allocate(size);
    }

    void Pool::Deallocate(void * p) {
        if (p == nullptr) {
            return;
        }

        Span * span = pageMap_.get(p);

        if (span == nullptr) {
            std::fprintf(stderr, "mgkl: Deallocate(%p) is not pool memory\n", p);
            std::abort();
        }

        if (span->sizeClass == SizeClassTable::kLargeClass) {
            threadCache().deallocateLarge(p);
            return;
        }

        threadCache().deallocate(p, span->slotSize);
    }

    void Pool::SnapshotStats(StatsSnapshot & out) {
        stats_.Snapshot(out);
        out.freeBytes = pages_.freeBytes();
        out.metadataBlocks = pages_.metadataBlocks();
    }

    Pool & DefaultPool() {
        static Pool pool;
        return pool;
    }
} // namespace mgkl
