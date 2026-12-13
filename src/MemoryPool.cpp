#include "../include/MemoryPool.hpp"

#include "Pool.hpp"

#include <cstdio>

namespace mgkl {
    void * MemoryPool::Allocate(size_t size) {
        return DefaultPool().Allocate(size);
    }

    void MemoryPool::Deallocate(void * p) {
        DefaultPool().Deallocate(p);
    }

    void MemoryPool::ReleaseFreeMemory() {
        DefaultPool().ReleaseFreeSpans(0);
    }

    bool MemoryPool::DumpStats(const char * path) {
        StatsSnapshot s;
        DefaultPool().SnapshotStats(s);

        std::FILE * f = std::fopen(path, "w");
        if (f == nullptr) {
            return false;
        }

        bool ok = true;

        ok = ok && std::fprintf(f, "mgkl-pool-stats 2\n") > 0;
        ok = ok && std::fprintf(f,
                                "large allocs=%llu requested_bytes=%llu frees=%llu\n",
                                (unsigned long long)s.largeAllocs,
                                (unsigned long long)s.largeRequestedBytes,
                                (unsigned long long)s.largeFrees) > 0;
        ok = ok && std::fprintf(f,
                                "spans acquired=%llu released=%llu\n",
                                (unsigned long long)s.spansAcquired,
                                (unsigned long long)s.spansReleased) > 0;
        ok = ok && std::fprintf(f,
                                "pages mmap=%llu munmap=%llu unmapped_bytes=%llu free_bytes=%llu metadata_blocks=%llu\n",
                                (unsigned long long)s.mmaps,
                                (unsigned long long)s.unmmaps,
                                (unsigned long long)s.unmappedBytes,
                                (unsigned long long)s.freeBytes,
                                (unsigned long long)s.metadataBlocks) > 0;

        const SizeClassTable & table = sizeClasses();
        // Format v2: every class of the active table is written, idle ones
        // too - a generated replacement table must reconstruct the ladder,
        // not only the traffic.
        for (size_t i = 0; i < table.count; ++i) {
            ok = ok && std::fprintf(f,
                                     "class %zu size=%u batch=%u ceiling=%u slots=%zu "
                                     "allocs=%llu frees=%llu refills=%llu "
                                     "fetched=%llu drains=%llu returned=%llu cached=%llu "
                                     "flushes=%llu requested_bytes=%llu cached_peak=%llu\n",
                                     i, table.sizes[i], table.batch[i], table.ceiling[i],
                                     table.slots(i),
                                     (unsigned long long)s.allocs[i],
                                     (unsigned long long)s.frees[i],
                                     (unsigned long long)s.refills[i],
                                     (unsigned long long)s.fetched[i],
                                     (unsigned long long)s.drains[i],
                                     (unsigned long long)s.returned[i],
                                     (unsigned long long)s.cached[i],
                                     (unsigned long long)s.flushes[i],
                                     (unsigned long long)s.requestedBytes[i],
                                     (unsigned long long)s.cachedPeak[i]) > 0;
        }

        ok = (std::fclose(f) == 0) && ok;
        return ok;
    }
} // namespace mgkl
