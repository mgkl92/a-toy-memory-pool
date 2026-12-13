#include "pool.h"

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
            Pool * last_pool;
            ThreadCache * last_cache;

            CacheHolder() : last_pool(nullptr), last_cache(nullptr) {}
        };

        thread_local CacheHolder g_holder;
    } // namespace

    Pool::Pool() : pages_(page_map_, stats_), central_(pages_, stats_) {}

    ThreadCache & Pool::ThisThreadCache() {
        if (g_holder.last_pool == this) {
            return *g_holder.last_cache;
        }

        for (CacheEntry & entry : g_holder.entries) {
            if (entry.pool == this) {
                g_holder.last_pool = this;
                g_holder.last_cache = entry.cache.get();
                return *entry.cache;
            }
        }

        CacheEntry entry;
        entry.pool = this;
        entry.cache.reset(new ThreadCache(central_, stats_));
        g_holder.entries.push_back(std::move(entry));
        g_holder.last_pool = this;
        g_holder.last_cache = g_holder.entries.back().cache.get();
        return *g_holder.entries.back().cache;
    }

    void Pool::AbortForeign(void * p) {
        std::fprintf(stderr, "mgkl: Deallocate(%p) is not pool memory\n", p);
        std::abort();
    }

    void Pool::SnapshotStats(StatsSnapshot & out) {
        stats_.Snapshot(out);
        out.free_bytes = pages_.free_bytes();
        out.metadata_blocks = pages_.metadata_blocks();
    }

    Pool g_defaultPool;
} // namespace mgkl
