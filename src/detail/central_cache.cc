#include "detail/central_cache.h"
#include "detail/page_cache.h"
#include "detail/page_map.h"
#include "config/runtime_class_config.h"
#include "base/span.h"

#include <cassert>
#include <cstddef>
#include <thread>

namespace mgkl {
    CentralCache::CentralCache(PageCache & pages, PoolStats & stats)
        : pages_(pages), page_map_(pages.page_map()), stats_(stats) {
        for (size_t i = 0; i < kNumClasses; ++i) {
            locks_[i].clear();
        }
        spans_.fill(nullptr);
    }

    Span * CentralCache::CreateSpanLocked(size_t size_class) {
        const ClassConfigRead config_read;
        const ClassConfigSnapshot & config = config_read.Snapshot();
        const size_t size = config.SizeOf(size_class);

        Span * span = pages_.AllocateSpan(config.Pages(size_class));
        if (span == nullptr) {
            return nullptr;
        }

        span->object_size = size;
        span->object_count = (span->pages * kPageSize) / size;
        span->free_count = span->object_count;
        span->size_class = size_class;
        span->free_list = nullptr;

        char * base = static_cast<char *>(span->base);
        void * head = nullptr;

        for (size_t i = span->object_count; i-- > 0;) {
            void * object = base + i * size;
            *reinterpret_cast<void **>(object) = head;
            head = object;
        }

        span->free_list = head;
        LinkSpanLocked(size_class, span);
        RuntimeClassConfig::PinClassId(size_class);
        stats_.OnSpanAcquired();
        return span;
    }

    void CentralCache::LinkSpanLocked(size_t size_class, Span * span) {
        span->prev = nullptr;
        span->next = spans_[size_class];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        spans_[size_class] = span;
    }

    void CentralCache::UnlinkSpanLocked(size_t size_class, Span * span) {
        if (span->prev != nullptr) {
            span->prev->next = span->next;
        } else {
            spans_[size_class] = span->next;
        }

        if (span->next != nullptr) {
            span->next->prev = span->prev;
        }

        span->next = nullptr;
        span->prev = nullptr;
    }

    void * CentralCache::FetchRange(size_t size_class, size_t * count_out) {
        const ClassConfigRead config_read;
        const ClassConfigSnapshot & config = config_read.Snapshot();

        if (!config.ValidId(size_class)) {
            *count_out = 0;
            return nullptr;
        }

        while (locks_[size_class].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        Span * span = spans_[size_class];

        if (span == nullptr) {
            span = CreateSpanLocked(size_class);

            if (span == nullptr) {
                locks_[size_class].clear(std::memory_order_release);
                *count_out = 0;
                return nullptr;
            }
        }

        void * head = span->free_list;
        void * tail = head;
        size_t taken = 1;
        const size_t batch = config.Batch(size_class);

        while (taken < batch) {
            void * next = *reinterpret_cast<void **>(tail);
            if (next == nullptr) {
                break;
            }

            tail = next;
            ++taken;
        }

        span->free_list = *reinterpret_cast<void **>(tail);
        *reinterpret_cast<void **>(tail) = nullptr;

        if (span->free_list == nullptr) {
            UnlinkSpanLocked(size_class, span);
        }

        span->free_count -= taken;

        locks_[size_class].clear(std::memory_order_release);
        *count_out = taken;
        return head;
    }

    void * CentralCache::AllocateLarge(size_t size) {
        const size_t pages = (size + kPageSize - 1) / kPageSize;

        Span * span = pages_.AllocateSpan(pages);
        if (span == nullptr) {
            return nullptr;
        }

        stats_.OnSpanAcquired();
        stats_.OnLargeAlloc(size);

        span->object_size = size;
        span->object_count = 1;
        span->free_count = 0;
        span->free_list = nullptr;
        span->size_class = SizeClassTable::kLargeClass;

        return span->base;
    }

    void CentralCache::DeallocateLarge(void * p) {
        Span * span = page_map_.GetSpan(p);

        if (span != nullptr) {
            assert(span->size_class == SizeClassTable::kLargeClass);
            assert(span->free_count == 0);
            span->free_count = 1;
            stats_.OnLargeFree();
            stats_.OnSpanReleased();
            pages_.DeallocateSpan(span);
        }
    }

    void CentralCache::ReturnRange(void * head, void * tail, size_t count, size_t size_class) {
        if (head == nullptr || tail == nullptr || count == 0 || !CurrentClassConfig().ValidId(size_class)) {
            return;
        }

        while (locks_[size_class].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        void * node = head;
        size_t released_spans = 0;

        for (size_t i = 0; i < count; ++i) {
            void * next = i + 1 < count ? *reinterpret_cast<void **>(node) : nullptr;
            Span * span = page_map_.GetSpan(node);

            if (span != nullptr) {
                assert(span->size_class == size_class);

                bool was_empty = span->free_list == nullptr;

                *reinterpret_cast<void **>(node) = span->free_list;
                span->free_list = node;
                ++span->free_count;

                if (was_empty) {
                    LinkSpanLocked(size_class, span);
                }

                if (span->free_count == span->object_count) {
                    UnlinkSpanLocked(size_class, span);
                    stats_.OnSpanReleased();
                    pages_.DeallocateSpan(span);
                    ++released_spans;
                }
            }

            if (node == tail) {
                break;
            }

            node = next;
        }

        locks_[size_class].clear(std::memory_order_release);
        for (size_t i = 0; i < released_spans; ++i) {
            RuntimeClassConfig::UnpinClassId(size_class);
        }
    }
} // namespace mgkl
