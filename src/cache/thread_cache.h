#ifndef MEMPOOL_SRC_CACHE_THREAD_CACHE_H_
#define MEMPOOL_SRC_CACHE_THREAD_CACHE_H_


#include "cache/central_cache.h"
#include "base/common.h"
#include "config/size_class_table.h"
#include "base/stats.h"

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
            for (size_t i = 0; i < kNumClasses; ++i) {
                cls_[i].head = nullptr;
                cls_[i].size = 0;
            }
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

            void * p = cls_[sizeClass].head;
            if (p != nullptr) {
                cls_[sizeClass].head = *reinterpret_cast<void **>(p);
                --cls_[sizeClass].size;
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

            *reinterpret_cast<void **>(p) = cls_[sizeClass].head;
            cls_[sizeClass].head = p;
            ++cls_[sizeClass].size;
            local_->OnFree(sizeClass);
            local_->OnCached(sizeClass, 1);

            if (shouldReturnToCentralCache(sizeClass)) {
                returnToCentralCache(cls_[sizeClass].head, sizeClass);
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
        // Per-class hot pair on ONE line: single-size loops fit in L1, but
        // 9-class interleaving (json-dom) made two parallel arrays thrash.
        struct FreeClass {
            void * head;
            size_t size;
        };

        std::array<FreeClass, kNumClasses> cls_;

        CentralCache & central_;

        PoolStats & stats_;

        ThreadStats * local_;

        std::array<void *, kQuarantineSize> quarantine_;
    };
} // namespace mgkl


#endif  // MEMPOOL_SRC_CACHE_THREAD_CACHE_H_
