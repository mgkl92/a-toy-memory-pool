#include "detail/thread_cache.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstddef>

namespace mgkl {
    void ThreadCache::AbortDoubleFree(void * p) {
        std::fprintf(stderr, "mgkl: double free of %p\n", p);
        std::abort();
    }

    void * ThreadCache::AllocateSlow(size_t sizeClass, size_t size) {
        void * fromCentral = FetchFromCentralCache(sizeClass);
        if (fromCentral != nullptr) {
            assert(0 == (reinterpret_cast<uintptr_t>(fromCentral) & (ALIGNMENT - 1)));
            QuarantineDrop(fromCentral);
            local_->OnAlloc(sizeClass, size);
        }
        return fromCentral;
    }

    ThreadCache::~ThreadCache() {
        const SizeClassTable & table = SizeClasses();

        for (size_t sizeClass = 0; sizeClass < table.count; ++sizeClass) {
            void * head = cls_[sizeClass].head;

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

            central_.ReturnRange(head, tail, count, sizeClass);
            local_->OnFlush(sizeClass, count);

            cls_[sizeClass].head = nullptr;
            cls_[sizeClass].size = 0;
        }

        // After the flush: the counters record it, then the thread leaves
        // the registry. The pool outlives every thread using it (contract),
        // so stats_ is alive here.
        stats_.UnregisterThread(local_);
    }

    bool ThreadCache::ShouldReturnToCentralCache(size_t sizeClass) {
        return (cls_[sizeClass].size > SizeClasses().ceiling[sizeClass]);
    }

    void * ThreadCache::FetchFromCentralCache(size_t sizeClass) {
        size_t batchNum = 0;
        void * start = central_.FetchRange(sizeClass, &batchNum);
        if (start == nullptr) {
            return nullptr;
        }

        void * res = start;
        cls_[sizeClass].head = *reinterpret_cast<void **>(start);

        if (batchNum > 0) {
            cls_[sizeClass].size += batchNum - 1;
            local_->OnRefill(sizeClass, batchNum);
            local_->OnCached(sizeClass, batchNum - 1);
        }

        return res;
    }

    void ThreadCache::ReturnToCentralCache(void * start, size_t sizeClass) {
        size_t batchNum = cls_[sizeClass].size;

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
        cls_[sizeClass].size = keepNum;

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

        central_.ReturnRange(nextNode, tail, count, sizeClass);
        local_->OnDrain(sizeClass, count);
    }
} // namespace mgkl
