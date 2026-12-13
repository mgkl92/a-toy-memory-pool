#pragma once

#include "CentralCache.hpp"
#include "Common.hpp"
#include "SizeClassTable.hpp"
#include "Stats.hpp"

#include <array>
#include <cassert>
#include <cstdint>

namespace mgkl {
    // Fast paths are inline here on purpose. Before this, an Allocate ran
    // through MemoryPool -> Pool -> threadCache -> ThreadCache across
    // translation units with nothing inlined; the free-list hit branch is
    // the whole point of a three-layer cache and must not cost a call.
    class ThreadCache {
    public:
        ThreadCache(CentralCache & central, PoolStats & stats)
            : central_(central), stats_(stats), local_(stats.RegisterThread()) {
            freeList_.fill(nullptr);
            freeListSize_.fill(0);
            quarantine_.fill(nullptr);
        }

        ~ThreadCache();

        void * allocate(size_t size) {
            if (size == 0) {
                size = ALIGNMENT;
            }

            const size_t sizeClass = sizeClasses().classOf(size);
            if (sizeClass == SizeClassTable::kNoClass) {
                void * big = central_.allocateLarge(size);
                assert(big == nullptr ||
                       0 == (reinterpret_cast<uintptr_t>(big) & (ALIGNMENT - 1)));
                quarantineDrop(big);
                return big;
            }

            void * p = freeList_[sizeClass];
            if (p != nullptr) {
                freeList_[sizeClass] = *reinterpret_cast<void **>(p);
                --freeListSize_[sizeClass];
                assert(0 == (reinterpret_cast<uintptr_t>(p) & (ALIGNMENT - 1)));
                quarantineDrop(p);
                local_->OnAlloc(sizeClass, size);
                local_->OnUncached(sizeClass, 1);
                return p;
            }

            return allocateSlow(sizeClass, size);
        }

        // Used by Pool, which already resolved pointer -> span -> class.
        void deallocateSpan(void * p, size_t sizeClass) {
            if (quarantineClaim(p)) {
                abortDoubleFree(p);
            }

            *reinterpret_cast<void **>(p) = freeList_[sizeClass];
            freeList_[sizeClass] = p;
            ++freeListSize_[sizeClass];
            local_->OnFree(sizeClass);
            local_->OnCached(sizeClass, 1);

            if (shouldReturnToCentralCache(sizeClass)) {
                returnToCentralCache(freeList_[sizeClass], sizeClass);
            }
        }

        void deallocate(void * p, size_t size) {
            const size_t sizeClass = sizeClasses().classOf(size);
            if (sizeClass == SizeClassTable::kNoClass) {
                deallocateLarge(p);
                return;
            }
            deallocateSpan(p, sizeClass);
        }

        void deallocateLarge(void * p) {
            if (quarantineClaim(p)) {
                abortDoubleFree(p);
            }
            central_.deallocateLarge(p);
        }

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        void * allocateSlow(size_t sizeClass, size_t size);

        void * fetchFromCentralCache(size_t sizeClass);

        void returnToCentralCache(void * start, size_t sizeClass);

        bool shouldReturnToCentralCache(size_t sizeClass);

        static void abortDoubleFree(void * p);

        // Direct-indexed last-freed table (see benchmarked history): O(1)
        // claim/drop, collisions lose detection range, never create false
        // positives, and alloc clears the entry so free/alloc/free is safe.
        static const size_t kQuarantineSize = 32;

        static size_t quarantineBucket(void * p) {
            uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
            x *= 0x9e3779b97f4a7c15ull;
            return static_cast<size_t>((x >> 59) & 31u);
        }

        bool quarantineClaim(void * p) {
#if !MEMPOOL_QUARANTINE
            (void)p;
            return false;
#else
            void * & slot = quarantine_[quarantineBucket(p)];
            if (slot == p) {
                return true;
            }
            slot = p;
            return false;
#endif
        }

        void quarantineDrop(void * p) {
#if MEMPOOL_QUARANTINE
            void * & slot = quarantine_[quarantineBucket(p)];
            if (slot == p) {
                slot = nullptr;
            }
#else
            (void)p;
#endif
        }

    private:
        std::array<void *, kNumClasses> freeList_;

        std::array<size_t, kNumClasses> freeListSize_;

        CentralCache & central_;

        PoolStats & stats_;

        ThreadStats * local_;

        std::array<void *, kQuarantineSize> quarantine_;
    };
} // namespace mgkl
