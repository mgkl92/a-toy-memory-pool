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

    void * ThreadCache::AllocateSlow(size_t size_class, size_t size) {
        void * from_central = FetchFromCentralCache(size_class);
        if (from_central != nullptr) {
            assert(0 == (reinterpret_cast<uintptr_t>(from_central) & (kAlignment - 1)));
            QuarantineDrop(from_central);
            local_->OnAlloc(size_class, size);
        }
        return from_central;
    }

    ThreadCache::~ThreadCache() {
        const SizeClassTable & table = SizeClasses();

        for (size_t size_class = 0; size_class < table.count; ++size_class) {
            void * head = cls_[size_class].head;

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

            central_.ReturnRange(head, tail, count, size_class);
            local_->OnFlush(size_class, count);

            cls_[size_class].head = nullptr;
            cls_[size_class].size = 0;
        }

        // After the flush: the counters record it, then the thread leaves
        // the registry. The pool outlives every thread using it (contract),
        // so stats_ is alive here.
        stats_.UnregisterThread(local_);
    }

    bool ThreadCache::ShouldReturnToCentralCache(size_t size_class) {
        return (cls_[size_class].size > SizeClasses().ceiling[size_class]);
    }

    void * ThreadCache::FetchFromCentralCache(size_t size_class) {
        size_t batch_num = 0;
        void * start = central_.FetchRange(size_class, &batch_num);
        if (start == nullptr) {
            return nullptr;
        }

        void * res = start;
        cls_[size_class].head = *reinterpret_cast<void **>(start);

        if (batch_num > 0) {
            cls_[size_class].size += batch_num - 1;
            local_->OnRefill(size_class, batch_num);
            local_->OnCached(size_class, batch_num - 1);
        }

        return res;
    }

    void ThreadCache::ReturnToCentralCache(void * start, size_t size_class) {
        size_t batch_num = cls_[size_class].size;

        if (start == nullptr || batch_num <= 1) {
            return;
        }

        size_t keep_num = std::max(batch_num / 4, size_t(1));

        char * split_node = static_cast<char *>(start);
        for (size_t i = 1; i < keep_num; ++i) {
            void * next = *reinterpret_cast<void **>(split_node);
            if (next == nullptr) {
                return;
            }
            split_node = static_cast<char *>(next);
        }

        void * next_node = *reinterpret_cast<void **>(split_node);
        if (next_node == nullptr) {
            return;
        }

        *reinterpret_cast<void **>(split_node) = nullptr;
        cls_[size_class].size = keep_num;

        void * tail = next_node;
        size_t count = 1;

        while (true) {
            void * next = *reinterpret_cast<void **>(tail);
            if (next == nullptr) {
                break;
            }

            tail = next;
            ++count;
        }

        central_.ReturnRange(next_node, tail, count, size_class);
        local_->OnDrain(size_class, count);
    }
} // namespace mgkl
