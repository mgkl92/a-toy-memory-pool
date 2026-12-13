#include "ThreadCache.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstddef>

namespace mgkl {
    void ThreadCache::abortDoubleFree(void * p) {
        std::fprintf(stderr, "mgkl: double free of %p\n", p);
        std::abort();
    }

    void * ThreadCache::allocateSlow(size_t sizeClass, size_t size) {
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

    bool ThreadCache::shouldReturnToCentralCache(size_t sizeClass) {
        return (freeListSize_[sizeClass] > sizeClasses().ceiling[sizeClass]);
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
