#ifndef MGKL_INCLUDE_MEMPOOL_MEMORY_POOL_H_
#define MGKL_INCLUDE_MEMPOOL_MEMORY_POOL_H_


#include <cstddef>

namespace mgkl {
    // Process memory pool.
    //
    // Allocate returns at least `size` usable bytes aligned to 8 (and page
    // alignment for large sizes), or nullptr when the pool cannot be served.
    // Failure is malloc-like: exhaustion returns nullptr and never aborts or
    // throws. Size 0 yields a minimal object. Deallocate accepts any pointer
    // from Allocate with no size argument; a pointer may be freed at most
    // once and only from the pool that allocated it, and Deallocate(nullptr)
    // does nothing. Passing a foreign pointer aborts; double frees abort:
    // same-thread frees are caught through a bounded quarantine window (and
    // debug asserts cover the span bookkeeping). Deallocate may run on any
    // thread. ReleaseFreeMemory returns cached free pages to the OS.
    class MemoryPool {
    public:
        static void * Allocate(size_t size);

        static void Deallocate(void * p);

        static void ReleaseFreeMemory();

        // Serialize the default pool's activity counters to `path` for
        // offline analysis (tools/PoolTune). This is the tuning workflow's
        // only library-side hook: collect during a tuning build
        // (MGKL_MEMPOOL_STATS=1), analyze outside the process, ship the
        // production build with MGKL_MEMPOOL_STATS=0. Format is versioned
        // text; with instrumentation compiled out the file lists zero
        // traffic. Returns false if the file cannot be written.
        static bool DumpStats(const char * path);
    };
} // namespace mgkl

#endif  // MGKL_INCLUDE_MEMPOOL_MEMORY_POOL_H_
