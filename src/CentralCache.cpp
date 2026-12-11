#include "../include/CentralCache.hpp"
#include "../include/PageCache.hpp"
#include "../include/PageMap.hpp"
#include "../include/Span.hpp"

#include <cassert>
#include <cstddef>
#include <thread>

namespace mgkl {
    CentralCache::CentralCache() : pageMap_(&PageCache::getInstance().pageMap()) {
        for (size_t i = 0; i < FREE_LIST_SIZE; ++i) {
            locks_[i].clear();
        }
        spans_.fill(nullptr);
    }

    static const size_t SPAN_PAGES = 8;
    static const size_t TRANSFER_BYTES = 64 * 1024;
    static const size_t MIN_TRANSFER_OBJECTS = 2;
    static const size_t MAX_TRANSFER_OBJECTS = 32;

    static size_t transferCount(size_t size) {
        size_t count = TRANSFER_BYTES / size;

        if (count < MIN_TRANSFER_OBJECTS) {
            return MIN_TRANSFER_OBJECTS;
        }

        if (count > MAX_TRANSFER_OBJECTS) {
            return MAX_TRANSFER_OBJECTS;
        }

        return count;
    }

    static size_t spanPagesFor(size_t size) {
        size_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;

        if (size <= SPAN_PAGES * PAGE_SIZE) {
            pages = SPAN_PAGES;
        }

        return pages;
    }

    Span * CentralCache::createSpanLocked(size_t index, size_t size) {
        Span * span = PageCache::getInstance().allocateSpan(spanPagesFor(size));
        if (span == nullptr) {
            return nullptr;
        }

        span->slotSize = size;
        span->slots = (span->pages * PAGE_SIZE) / size;
        span->freeCount = span->slots;
        span->sizeClass = index;
        span->freeList = nullptr;

        char * base = static_cast<char *>(span->base);
        void * head = nullptr;

        for (size_t i = span->slots; i-- > 0;) {
            void * object = base + i * size;
            *reinterpret_cast<void **>(object) = head;
            head = object;
        }

        span->freeList = head;
        linkSpanLocked(index, span);
        return span;
    }

    void CentralCache::linkSpanLocked(size_t index, Span * span) {
        span->prev = nullptr;
        span->next = spans_[index];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        spans_[index] = span;
    }

    void CentralCache::unlinkSpanLocked(size_t index, Span * span) {
        if (span->prev != nullptr) {
            span->prev->next = span->next;
        } else {
            spans_[index] = span->next;
        }

        if (span->next != nullptr) {
            span->next->prev = span->prev;
        }

        span->next = nullptr;
        span->prev = nullptr;
    }

    void * CentralCache::fetchRange(size_t index) {
        if (index >= FREE_LIST_SIZE) {
            return nullptr;
        }

        while (locks_[index].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        const size_t size = (index + 1) * ALIGNMENT;
        Span * span = spans_[index];

        if (span == nullptr) {
            span = createSpanLocked(index, size);

            if (span == nullptr) {
                locks_[index].clear(std::memory_order_release);
                return nullptr;
            }
        }

        void * head = span->freeList;
        void * tail = head;
        size_t taken = 1;
        const size_t batch = transferCount(size);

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
            unlinkSpanLocked(index, span);
        }

        span->freeCount -= taken;

        locks_[index].clear(std::memory_order_release);
        return head;
    }

    void CentralCache::returnRange(void * head, void * tail, size_t count, size_t index) {
        if (head == nullptr || tail == nullptr || count == 0 || index >= FREE_LIST_SIZE) {
            return;
        }

        while (locks_[index].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        void * node = head;

        for (size_t i = 0; i < count; ++i) {
            void * next = i + 1 < count ? *reinterpret_cast<void **>(node) : nullptr;
            Span * span = pageMap_->get(node);

            if (span != nullptr) {
                assert(span->sizeClass == index);

                bool wasEmpty = span->freeList == nullptr;

                *reinterpret_cast<void **>(node) = span->freeList;
                span->freeList = node;
                ++span->freeCount;

                if (wasEmpty) {
                    linkSpanLocked(index, span);
                }

                if (span->freeCount == span->slots) {
                    unlinkSpanLocked(index, span);
                    PageCache::getInstance().deallocateSpan(span);
                }
            }

            if (node == tail) {
                break;
            }

            node = next;
        }

        locks_[index].clear(std::memory_order_release);
    }
} // namespace mgkl
