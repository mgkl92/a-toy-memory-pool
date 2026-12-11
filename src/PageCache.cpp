#include "../include/PageCache.hpp"

#include <sys/mman.h>
#include <cstring>

namespace mgkl {
    Span * PageCache::allocateSpan(size_t npages) {
        std::lock_guard<std::mutex> lock(mutex_);

        auto it = freeSpans_.lower_bound(npages);
        if (it != freeSpans_.end()) {
            Span * span = it->second;
            unlinkFreeLocked(span);
            span->isFree = false;

            if (span->pages > npages) {
                Span * tail = new Span;
                tail->base = static_cast<char *>(span->base) + npages * PAGE_SIZE;
                tail->pages = span->pages - npages;
                tail->slotSize = 0;
                tail->slots = 0;
                tail->freeCount = 0;
                tail->freeList = nullptr;
                tail->sizeClass = 0;
                tail->isFree = true;
                tail->next = nullptr;
                tail->prev = nullptr;

                span->pages = npages;
                pageMap_.setRange(tail);
                linkFreeLocked(tail);
            }

            return span;
        }

        void * memory = systemAlloc(npages);
        if (!memory) {
            return nullptr;
        }

        Span * span = new Span;
        span->base = memory;
        span->pages = npages;
        span->slotSize = 0;
        span->slots = 0;
        span->freeCount = 0;
        span->freeList = nullptr;
        span->sizeClass = 0;
        span->isFree = false;
        span->next = nullptr;
        span->prev = nullptr;

        pageMap_.setRange(span);
        return span;
    }

    void PageCache::deallocateSpan(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);
        deallocateSpanLocked(span);
    }

    void PageCache::linkFreeLocked(Span * span) {
        span->isFree = true;
        span->prev = nullptr;
        span->next = freeSpans_[span->pages];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        freeSpans_[span->pages] = span;
    }

    void PageCache::unlinkFreeLocked(Span * span) {
        auto it = freeSpans_.find(span->pages);

        if (it != freeSpans_.end()) {
            if (span->prev != nullptr) {
                span->prev->next = span->next;
            } else {
                it->second = span->next;
            }

            if (span->next != nullptr) {
                span->next->prev = span->prev;
            }

            if (it->second == nullptr) {
                freeSpans_.erase(it);
            }
        }

        span->next = nullptr;
        span->prev = nullptr;
    }

    void PageCache::deallocateSpanLocked(Span * span) {
        span->isFree = true;

        void * nextAddr = static_cast<char *>(span->base) + span->pages * PAGE_SIZE;
        Span * nextSpan = pageMap_.get(nextAddr);

        if (nextSpan != nullptr && nextSpan->isFree) {
            unlinkFreeLocked(nextSpan);
            pageMap_.clearRange(nextSpan);

            span->pages += nextSpan->pages;
            pageMap_.setRange(span);

            delete nextSpan;
        }

        linkFreeLocked(span);
    }

    void * PageCache::systemAlloc(size_t npages) {
        size_t size = npages * PAGE_SIZE;

        void * p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return nullptr;
        }

        memset(p, 0, size);
        return p;
    }
} // namespace mgkl
