#include "detail/central_cache.h"
#include "detail/page_cache.h"
#include "detail/page_map.h"
#include "config/size_class_table.h"
#include "base/span.h"

#include <cassert>
#include <cstddef>
#include <thread>

namespace mgkl {
    CentralCache::CentralCache(PageCache & pages, PoolStats & stats)
        : pages_(pages), pageMap_(pages.page_map()), stats_(stats) {
        for (size_t i = 0; i < kNumClasses; ++i) {
            locks_[i].clear();
        }
        spans_.fill(nullptr);
    }

    Span * CentralCache::CreateSpanLocked(size_t sizeClass) {
        const SizeClassTable & table = SizeClasses();
        const size_t size = table.SizeOf(sizeClass);

        Span * span = pages_.AllocateSpan(table.pages[sizeClass]);
        if (span == nullptr) {
            return nullptr;
        }

        span->slotSize = size;
        span->slots = (span->pages * PAGE_SIZE) / size;
        span->freeCount = span->slots;
        span->sizeClass = sizeClass;
        span->freeList = nullptr;

        char * base = static_cast<char *>(span->base);
        void * head = nullptr;

        for (size_t i = span->slots; i-- > 0;) {
            void * object = base + i * size;
            *reinterpret_cast<void **>(object) = head;
            head = object;
        }

        span->freeList = head;
        LinkSpanLocked(sizeClass, span);
        stats_.OnSpanAcquired();
        return span;
    }

    void CentralCache::LinkSpanLocked(size_t sizeClass, Span * span) {
        span->prev = nullptr;
        span->next = spans_[sizeClass];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        spans_[sizeClass] = span;
    }

    void CentralCache::UnlinkSpanLocked(size_t sizeClass, Span * span) {
        if (span->prev != nullptr) {
            span->prev->next = span->next;
        } else {
            spans_[sizeClass] = span->next;
        }

        if (span->next != nullptr) {
            span->next->prev = span->prev;
        }

        span->next = nullptr;
        span->prev = nullptr;
    }

    void * CentralCache::FetchRange(size_t sizeClass, size_t * countOut) {
        const SizeClassTable & table = SizeClasses();

        if (sizeClass >= table.count) {
            *countOut = 0;
            return nullptr;
        }

        while (locks_[sizeClass].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        Span * span = spans_[sizeClass];

        if (span == nullptr) {
            span = CreateSpanLocked(sizeClass);

            if (span == nullptr) {
                locks_[sizeClass].clear(std::memory_order_release);
                *countOut = 0;
                return nullptr;
            }
        }

        void * head = span->freeList;
        void * tail = head;
        size_t taken = 1;
        const size_t batch = table.batch[sizeClass];

        while (taken < batch) {
            void * next = *reinterpret_cast<void **>(tail);
            if (next == nullptr) {
                break;
            }

            tail = next;
            ++taken;
        }

        span->freeList = *reinterpret_cast<void **>(tail);
        *reinterpret_cast<void **>(tail) = nullptr;

        if (span->freeList == nullptr) {
            UnlinkSpanLocked(sizeClass, span);
        }

        span->freeCount -= taken;

        locks_[sizeClass].clear(std::memory_order_release);
        *countOut = taken;
        return head;
    }

    void * CentralCache::allocateLarge(size_t size) {
        const size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;

        Span * span = pages_.AllocateSpan(pages);
        if (span == nullptr) {
            return nullptr;
        }

        stats_.OnSpanAcquired();
        stats_.OnLargeAlloc(size);

        span->slotSize = size;
        span->slots = 1;
        span->freeCount = 0;
        span->freeList = nullptr;
        span->sizeClass = SizeClassTable::kLargeClass;

        return span->base;
    }

    void CentralCache::DeallocateLarge(void * p) {
        Span * span = pageMap_.GetSpan(p);

        if (span != nullptr) {
            assert(span->sizeClass == SizeClassTable::kLargeClass);
            assert(span->freeCount == 0);
            span->freeCount = 1;
            stats_.OnLargeFree();
            stats_.OnSpanReleased();
            pages_.DeallocateSpan(span);
        }
    }

    void CentralCache::ReturnRange(void * head, void * tail, size_t count, size_t sizeClass) {
        if (head == nullptr || tail == nullptr || count == 0 || sizeClass >= SizeClasses().count) {
            return;
        }

        while (locks_[sizeClass].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        void * node = head;

        for (size_t i = 0; i < count; ++i) {
            void * next = i + 1 < count ? *reinterpret_cast<void **>(node) : nullptr;
            Span * span = pageMap_.GetSpan(node);

            if (span != nullptr) {
                assert(span->sizeClass == sizeClass);

                bool wasEmpty = span->freeList == nullptr;

                *reinterpret_cast<void **>(node) = span->freeList;
                span->freeList = node;
                ++span->freeCount;

                if (wasEmpty) {
                    LinkSpanLocked(sizeClass, span);
                }

                if (span->freeCount == span->slots) {
                    UnlinkSpanLocked(sizeClass, span);
                    stats_.OnSpanReleased();
                    pages_.DeallocateSpan(span);
                }
            }

            if (node == tail) {
                break;
            }

            node = next;
        }

        locks_[sizeClass].clear(std::memory_order_release);
    }
} // namespace mgkl
