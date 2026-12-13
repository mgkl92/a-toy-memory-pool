#pragma once

#include "Common.hpp"
#include "SizeClassTable.hpp"
#include "Stats.hpp"

namespace mgkl {
    class CentralCache;

    class ThreadCache {
    public:
        ThreadCache(CentralCache & central, PoolStats & stats)
            : central_(central), stats_(stats), local_(stats.RegisterThread()) {
            freeList_.fill(nullptr);
            freeListSize_.fill(0);
            quarantine_.fill(nullptr);
        }

        void * allocate(size_t size);

        void deallocate(void * p, size_t size);

        void deallocateLarge(void * p);

        ~ThreadCache();

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        void * fetchFromCentralCache(size_t sizeClass);

        void returnToCentralCache(void * start, size_t sizeClass);

        bool shouldReturnToCentralCache(size_t sizeClass);

        // True when p was already waiting in this thread's quarantine, i.e.
        // a double free; otherwise p is recorded for later quarantine hits.
        bool quarantineClaim(void * p);

        void quarantineDrop(void * p);

    private:
        std::array<void *, kNumClasses> freeList_;

        std::array<size_t, kNumClasses> freeListSize_;

        CentralCache & central_;

        PoolStats & stats_;

        ThreadStats * local_;

        // Direct-indexed last-freed table: catches same-thread double frees
        // of untouched objects in release builds in O(1) per operation. A
        // hash collision between two live window entries replaces the older
        // one (a missed detection, never a false positive). Alloc clears the
        // entry, so a legitimate free/alloc/free cycle never trips it.
        static const size_t kQuarantineSize = 32;
        std::array<void *, kQuarantineSize> quarantine_;
    };
} // namespace mgkl
