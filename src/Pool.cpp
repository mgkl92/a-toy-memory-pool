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
            // Common case is one pool per thread: answer it from two hot
            // fields instead of scanning the vector through TLS indirection.
            Pool * lastPool;
            ThreadCache * lastCache;

            CacheHolder() : lastPool(nullptr), lastCache(nullptr) {}
        };

        thread_local CacheHolder g_holder;
    } // namespace

    Pool::Pool() : pages_(pageMap_, stats_), central_(pages_, stats_) {}

    ThreadCache & Pool::threadCache() {
        if (g_holder.lastPool == this) {
            return *g_holder.lastCache;
        }

        for (CacheEntry & entry : g_holder.entries) {
            if (entry.pool == this) {
                g_holder.lastPool = this;
                g_holder.lastCache = entry.cache.get();
                return *entry.cache;
            }
        }

        CacheEntry entry;
        entry.pool = this;
        entry.cache.reset(new ThreadCache(central_, stats_));
        g_holder.entries.push_back(std::move(entry));
        g_holder.lastPool = this;
        g_holder.lastCache = g_holder.entries.back().cache.get();
        return *g_holder.entries.back().cache;
    }

    void Pool::abortForeign(void * p) {
        std::fprintf(stderr, "mgkl: Deallocate(%p) is not pool memory\n", p);
        std::abort();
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
