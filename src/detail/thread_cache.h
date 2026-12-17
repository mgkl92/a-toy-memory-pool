/**
 * @file detail/thread_cache.h
 * @brief Per-thread object cache with inline fast path, LIFO free lists, and double-free quarantine.
 */
#ifndef MGKL_MEMPOOL_DETAIL_THREAD_CACHE_H_
#define MGKL_MEMPOOL_DETAIL_THREAD_CACHE_H_

#include "base/common.h"
#include "base/stats.h"
#include "config/runtime_class_config.h"
#include "detail/central_cache.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace mgkl {
    // Fast paths are inline here on purpose. Before this, an Allocate ran
    // through MemoryPool -> facade state -> ThisThreadCache -> ThreadCache
    // across translation units with nothing inlined; the free-list hit branch
    // is the whole point of a three-layer cache and must not cost a call.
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
                size = kAlignment;
            }

            const ClassConfigRead config;
            const size_t size_class = config.ClassOf(size);
            if (size_class == SizeClassTable::kNoClass) {
                void * big = central_.AllocateLarge(size);
                assert(big == nullptr ||
                       0 == (reinterpret_cast<uintptr_t>(big) & (kAlignment - 1)));
                QuarantineDrop(big);
                return big;
            }

            void * p = cls_[size_class].head;
            if (p != nullptr) {
                cls_[size_class].head = *reinterpret_cast<void **>(p);
                --cls_[size_class].size;
                assert(0 == (reinterpret_cast<uintptr_t>(p) & (kAlignment - 1)));
                QuarantineDrop(p);
                local_->OnAlloc(size_class, size);
                local_->OnUncached(size_class, 1);
                return p;
            }

            return AllocateSlow(size_class, size);
        }

        // Used by the facade, which already resolved pointer -> span -> class.
        void DeallocateSpan(void * p, size_t size_class) {
            if (QuarantineClaim(p)) {
                AbortDoubleFree(p);
            }

            *reinterpret_cast<void **>(p) = cls_[size_class].head;
            cls_[size_class].head = p;
            ++cls_[size_class].size;
            local_->OnFree(size_class);
            local_->OnCached(size_class, 1);

            if (ShouldReturnToCentralCache(size_class)) {
                ReturnToCentralCache(cls_[size_class].head, size_class);
            }
        }

        void Deallocate(void * p, size_t size) {
            const ClassConfigRead config;
            const size_t size_class = config.ClassOf(size);
            if (size_class == SizeClassTable::kNoClass) {
                DeallocateLarge(p);
                return;
            }
            DeallocateSpan(p, size_class);
        }

        void DeallocateLarge(void * p) {
            if (QuarantineClaim(p)) {
                AbortDoubleFree(p);
            }
            central_.DeallocateLarge(p);
        }

        // Clears quarantine state for a pointer handed out by an aligned path.
        void ForgetQuarantine(void * p) {
            QuarantineDrop(p);
        }

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        void * AllocateSlow(size_t size_class, size_t size);

        void * FetchFromCentralCache(size_t size_class);

        void ReturnToCentralCache(void * start, size_t size_class);

        bool ShouldReturnToCentralCache(size_t size_class);

        static void AbortDoubleFree(void * p);

        // Direct-indexed last-freed table (see benchmarked history): O(1)
        // claim/drop, collisions lose detection range, never create false
        // positives, and alloc clears the entry so free/alloc/free is safe.
        static const size_t kQuarantineSize = 32;

        static size_t QuarantineBucket(void * p) {
            uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
            x *= 0x9e3779b97f4a7c15ull;
            return static_cast<size_t>((x >> 59) & 31u);
        }

        bool QuarantineClaim(void * p) {
#if !MGKL_MEMPOOL_QUARANTINE
            (void)p;
            return false;
#else
            void * & slot = quarantine_[QuarantineBucket(p)];
            if (slot == p) {
                return true;
            }
            slot = p;
            return false;
#endif
        }

        void QuarantineDrop(void * p) {
#if MGKL_MEMPOOL_QUARANTINE
            void * & slot = quarantine_[QuarantineBucket(p)];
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


#endif  // MGKL_MEMPOOL_DETAIL_THREAD_CACHE_H_
