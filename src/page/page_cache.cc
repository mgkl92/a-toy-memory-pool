#include "page/page_cache.h"

#include <sys/mman.h>

namespace mgkl {
    namespace {
        const size_t MAX_FREE_BYTES = 8 * 1024 * 1024;  // ceiling for idle cached pages
    }

    size_t PageCache::bucketIndex(size_t npages) {
        size_t n = npages >> 3;  // 8-page granularity
        size_t b = 0;
        while (n >>= 1) {
            ++b;
        }
        return b < kBucketCount ? b : kBucketCount - 1;
    }

    void PageCache::linkFree(Bucket & bucket, Span * span) {
        span->isFree = true;
        span->prev = nullptr;
        span->next = bucket.freeSpans[span->pages];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        bucket.freeSpans[span->pages] = span;
        bucket.bytes += span->pages * PAGE_SIZE;
        totalBytes_.fetch_add(span->pages * PAGE_SIZE, std::memory_order_relaxed);
    }

    void PageCache::unlinkFree(Bucket & bucket, Span * span) {
        auto it = bucket.freeSpans.find(span->pages);

        if (it == bucket.freeSpans.end()) {
            return;
        }

        if (span->prev != nullptr) {
            span->prev->next = span->next;
        } else {
            it->second = span->next;
        }

        if (span->next != nullptr) {
            span->next->prev = span->prev;
        }

        if (it->second == nullptr) {
            bucket.freeSpans.erase(it);
        }

        const size_t bytes = span->pages * PAGE_SIZE;
        bucket.bytes = bucket.bytes >= bytes ? bucket.bytes - bytes : 0;
        totalBytes_.fetch_sub(bytes, std::memory_order_relaxed);
        span->next = nullptr;
        span->prev = nullptr;
    }

    Span * PageCache::allocateSpan(size_t npages) {
        // Exact class first, then larger ones: at most one bucket lock is
        // held at a time, so concurrent requests on different classes never
        // queue behind each other.
        for (size_t b = bucketIndex(npages); b < kBucketCount; ++b) {
            Bucket & bucket = buckets_[b];
            std::lock_guard<std::mutex> lock(bucket.mutex);

            auto it = bucket.freeSpans.lower_bound(npages);
            if (it == bucket.freeSpans.end()) {
                continue;
            }

            Span * span = it->second;
            unlinkFree(bucket, span);

            if (span->pages > npages) {
                Span * tail = static_cast<Span *>(spans_.acquire());
                if (tail != nullptr) {
                    tail->base = static_cast<char *>(span->base) + npages * PAGE_SIZE;
                    tail->pages = span->pages - npages;
                    tail->slotSize = 0;
                    tail->slots = 0;
                    tail->freeCount = 0;
                    tail->freeList = nullptr;
                    tail->sizeClass = 0;
                    tail->next = nullptr;
                    tail->prev = nullptr;
                    tail->bucket = static_cast<int>(b);  // stays in this bucket

                    span->pages = npages;
                    pageMap_.setRange(tail);
                    linkFree(bucket, tail);
                }
            }

            span->isFree = false;
            span->bucket = -1;
            return span;
        }

        // Fresh mapping outside every bucket lock: concurrent misses grow
        // the address space in parallel instead of serializing.
        void * memory = systemAlloc(npages);
        if (memory == nullptr) {
            return nullptr;
        }

        stats_.OnMmap();

        Span * span = static_cast<Span *>(spans_.acquire());
        if (span == nullptr) {
            munmap(memory, npages * PAGE_SIZE);
            return nullptr;
        }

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
        span->bucket = -1;

        pageMap_.setRange(span);
        return span;
    }

    void PageCache::deallocateSpan(Span * span) {
        span->isFree = true;

        const size_t b = bucketIndex(span->pages);
        Bucket & bucket = buckets_[b];

        {
            std::lock_guard<std::mutex> lock(bucket.mutex);
            span->bucket = static_cast<int>(b);

            void * nextAddr = static_cast<char *>(span->base) + span->pages * PAGE_SIZE;
            Span * nextSpan = pageMap_.get(nextAddr);

            // Merge only while the combined span stays in this bucket.
            // A grown span stored BELOW its natural bucket would be missed
            // by requests scanning from that natural bucket upward; staying
            // within b keeps the invariant that stored spans live at or
            // above their natural bucket (carved remainders are the "above"
            // case and remain findable by smaller requests scanning up).
            if (nextSpan != nullptr && nextSpan->isFree &&
                nextSpan->bucket == static_cast<int>(b) &&
                bucketIndex(span->pages + nextSpan->pages) == b) {
                unlinkFree(bucket, nextSpan);
                pageMap_.clearRange(nextSpan);

                span->pages += nextSpan->pages;
                pageMap_.setRange(span);

                nextSpan->bucket = -1;
                spans_.release(nextSpan);
            }

            linkFree(bucket, span);
        }

        if (totalBytes_.load(std::memory_order_relaxed) > MAX_FREE_BYTES) {
            trimTo(MAX_FREE_BYTES);
        }
    }

    void PageCache::releaseFreeSpans(size_t keepBytes) {
        trimTo(keepBytes);
    }

    void PageCache::trimTo(size_t keepBytes) {
        // Largest-first across buckets: high buckets hold the big spans, so
        // trimming there returns the most address space per unmap.
        for (size_t b = kBucketCount; b-- > 0;) {
            Bucket & bucket = buckets_[b];

            while (totalBytes_.load(std::memory_order_relaxed) > keepBytes) {
                void * spanBase = nullptr;
                size_t bytes = 0;
                Span * span = nullptr;

                {
                    std::lock_guard<std::mutex> lock(bucket.mutex);
                    if (bucket.freeSpans.empty()) {
                        break;
                    }

                    auto it = bucket.freeSpans.end();
                    --it;
                    span = it->second;
                    bytes = span->pages * PAGE_SIZE;
                    spanBase = span->base;

                    unlinkFree(bucket, span);
                    pageMap_.clearRange(span);
                    span->bucket = -1;
                }

                munmap(spanBase, bytes);
                stats_.OnMunmap(bytes);
                spans_.release(span);
            }
        }
    }

    void * PageCache::systemAlloc(size_t npages) {
        size_t size = npages * PAGE_SIZE;

        void * p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return nullptr;
        }

        return p;
    }
} // namespace mgkl
