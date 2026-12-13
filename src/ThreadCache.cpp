#include "ThreadCache.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "CentralCache.hpp"
#include "SizeClassTable.hpp"
#include <cstddef>

namespace mgkl {
    namespace {
        void reportDoubleFree(void * p) {
            std::fprintf(stderr, "mgkl: double free of %p\n", p);
            std::abort();
        }
    } // namespace

    namespace {
        // Same 64-bit mix as the benchmark's split-mix: high bits after the
        // multiply spread the page-aligned low entropy over the 5-bit bucket.
        size_t quarantineBucket(void * p) {
            uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
            x *= 0x9e3779b97f4a7c15ull;
            return static_cast<size_t>((x >> 59) & 31u);
        }
    } // namespace

    bool ThreadCache::quarantineClaim(void * p) {
#if !MEMPOOL_QUARANTINE
        (void)p;
        return false;
#else
        // Direct-indexed bucket: p's slot is fixed, so claim and drop are
        // O(1). A colliding different pointer simply replaces the entry and
        // loses that other detection window; the scan version's exact
        // 32-wide window costs 32 comparisons per operation.
        void * & slot = quarantine_[quarantineBucket(p)];

        if (slot == p) {
            return true;
        }

        slot = p;
        return false;
#endif
    }

    void ThreadCache::quarantineDrop(void * p) {
#if MEMPOOL_QUARANTINE
        void * & slot = quarantine_[quarantineBucket(p)];
        if (slot == p) {
            slot = nullptr;
        }
#else
        (void)p;
#endif
    }

    void * ThreadCache::allocate(size_t size) {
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

        if (void * p = freeList_[sizeClass]) {
            freeList_[sizeClass] = *reinterpret_cast<void **>(p);
            --freeListSize_[sizeClass];
            assert(0 == (reinterpret_cast<uintptr_t>(p) & (ALIGNMENT - 1)));
            quarantineDrop(p);
            local_->OnAlloc(sizeClass, size);
            local_->OnUncached(sizeClass, 1);
            return p;
        }

        void * fromCentral = fetchFromCentralCache(sizeClass);
        if (fromCentral != nullptr) {
            assert(0 == (reinterpret_cast<uintptr_t>(fromCentral) & (ALIGNMENT - 1)));
            quarantineDrop(fromCentral);
            local_->OnAlloc(sizeClass, size);
        }
        return fromCentral;
    }

    ThreadCache::~ThreadCache() {
        const SizeClassTable & table = sizeClasses();

        for (size_t sizeClass = 0; sizeClass < table.count; ++sizeClass) {
            void * head = freeList_[sizeClass];

            if (head == nullptr) {
                continue;
            }

            void * tail = head;
            size_t count = 1;

            while (true) {
                void * next = *reinterpret_cast<void **>(tail);
                if (next == nullptr) {
                    break;
                }

                tail = next;
                ++count;
            }

            central_.returnRange(head, tail, count, sizeClass);
            local_->OnFlush(sizeClass, count);

            freeList_[sizeClass] = nullptr;
            freeListSize_[sizeClass] = 0;
        }

        // After the flush: the counters record it, then the thread leaves
        // the registry. The pool outlives every thread using it (contract),
        // so stats_ is alive here.
        stats_.UnregisterThread(local_);
    }

    void ThreadCache::deallocate(void * p, size_t size) {
        if (quarantineClaim(p)) {
            reportDoubleFree(p);
        }
        const size_t sizeClass = sizeClasses().classOf(size);
        if (sizeClass == SizeClassTable::kNoClass) {
            central_.deallocateLarge(p);
            return;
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

    bool ThreadCache::shouldReturnToCentralCache(size_t sizeClass) {
        return (freeListSize_[sizeClass] > sizeClasses().ceiling[sizeClass]);
    }

    void ThreadCache::deallocateLarge(void * p) {
        if (quarantineClaim(p)) {
            reportDoubleFree(p);
        }

        central_.deallocateLarge(p);
    }

    void * ThreadCache::fetchFromCentralCache(size_t sizeClass) {
        void * start = central_.fetchRange(sizeClass);
        if (!start) {
            return nullptr;
        }

        void * res = start;
        freeList_[sizeClass] = *reinterpret_cast<void **>(start);

        size_t batchNum = 0;
        void * cur = start;

        while (cur != nullptr) {
            ++batchNum;
            cur = *reinterpret_cast<void **>(cur);
        }

        if (batchNum > 0) {
            freeListSize_[sizeClass] += batchNum - 1;
            local_->OnRefill(sizeClass, batchNum);
            local_->OnCached(sizeClass, batchNum - 1);
        }

        return res;
    }

    void ThreadCache::returnToCentralCache(void * start, size_t sizeClass) {
        size_t batchNum = freeListSize_[sizeClass];

        if (start == nullptr || batchNum <= 1) {
            return;
        }

        size_t keepNum = std::max(batchNum / 4, size_t(1));

        char * splitNode = static_cast<char *>(start);
        for (size_t i = 1; i < keepNum; ++i) {
            void * next = *reinterpret_cast<void **>(splitNode);
            if (next == nullptr) {
                return;
            }
            splitNode = static_cast<char *>(next);
        }

        void * nextNode = *reinterpret_cast<void **>(splitNode);
        if (nextNode == nullptr) {
            return;
        }

        *reinterpret_cast<void **>(splitNode) = nullptr;
        freeListSize_[sizeClass] = keepNum;

        void * tail = nextNode;
        size_t count = 1;

        while (true) {
            void * next = *reinterpret_cast<void **>(tail);
            if (next == nullptr) {
                break;
            }

            tail = next;
            ++count;
        }

        central_.returnRange(nextNode, tail, count, sizeClass);
        local_->OnDrain(sizeClass, count);
    }
} // namespace mgkl
