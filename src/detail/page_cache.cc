#include "detail/page_cache.h"

#include <sys/mman.h>

namespace mgkl {
    namespace {
        const size_t MAX_FREE_BYTES = 8 * 1024 * 1024;  // ceiling for idle cached pages
    }

    size_t PageCache::BucketIndex(size_t npages) {
        size_t n = npages >> 3;  // 8-page granularity
        size_t b = 0;
        while (n >>= 1) {
            ++b;
        }
        return b < kBucketCount ? b : kBucketCount - 1;
    }

    void PageCache::LinkFree(Bucket & bucket, Span * span) {
        span->is_free = true;
        span->prev = nullptr;
        span->next = bucket.free_spans[span->pages];

        if (span->next != nullptr) {
            span->next->prev = span;
        }

        bucket.free_spans[span->pages] = span;
        bucket.bytes += span->pages * kPageSize;
        free_bytes_.fetch_add(span->pages * kPageSize, std::memory_order_relaxed);
    }

    void PageCache::UnlinkFree(Bucket & bucket, Span * span) {
        auto it = bucket.free_spans.find(span->pages);

        if (it == bucket.free_spans.end()) {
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
            bucket.free_spans.erase(it);
        }

        const size_t bytes = span->pages * kPageSize;
        bucket.bytes = bucket.bytes >= bytes ? bucket.bytes - bytes : 0;
        free_bytes_.fetch_sub(bytes, std::memory_order_relaxed);
        span->next = nullptr;
        span->prev = nullptr;
    }

    Span * PageCache::AllocateSpan(size_t npages) {
        // Exact class first, then larger ones: at most one bucket lock is
        // held at a time, so concurrent requests on different classes never
        // queue behind each other.
        for (size_t b = BucketIndex(npages); b < kBucketCount; ++b) {
            Bucket & bucket = buckets_[b];
            std::lock_guard<std::mutex> lock(bucket.mutex);

            auto it = bucket.free_spans.lower_bound(npages);
            if (it == bucket.free_spans.end()) {
                continue;
            }

            Span * span = it->second;
            UnlinkFree(bucket, span);

            if (span->pages > npages) {
                Span * tail = static_cast<Span *>(spans_.Acquire());
                if (tail != nullptr) {
                    tail->base = static_cast<char *>(span->base) + npages * kPageSize;
                    tail->pages = span->pages - npages;
                    tail->object_size = 0;
                    tail->object_count = 0;
                    tail->free_count = 0;
                    tail->free_list = nullptr;
                    tail->size_class = 0;
                    tail->next = nullptr;
                    tail->prev = nullptr;
                    tail->free_bucket = static_cast<int>(b);  // stays in this bucket

                    span->pages = npages;
                    page_map_.SetRange(tail);
                    LinkFree(bucket, tail);
                }
            }

            span->is_free = false;
            span->free_bucket = kNoBucket;
            return span;
        }

        // Fresh mapping outside every bucket lock: concurrent misses grow
        // the address space in parallel instead of serializing.
        void * memory = SystemAlloc(npages);
        if (memory == nullptr) {
            return nullptr;
        }

        stats_.OnMmap();

        Span * span = static_cast<Span *>(spans_.Acquire());
        if (span == nullptr) {
            munmap(memory, npages * kPageSize);
            return nullptr;
        }

        span->base = memory;
        span->pages = npages;
        span->object_size = 0;
        span->object_count = 0;
        span->free_count = 0;
        span->free_list = nullptr;
        span->size_class = 0;
        span->is_free = false;
        span->next = nullptr;
        span->prev = nullptr;
        span->free_bucket = kNoBucket;

        page_map_.SetRange(span);
        return span;
    }

    void PageCache::DeallocateSpan(Span * span) {
        span->is_free = true;

        const size_t b = BucketIndex(span->pages);
        Bucket & bucket = buckets_[b];

        {
            std::lock_guard<std::mutex> lock(bucket.mutex);
            span->free_bucket = static_cast<int>(b);

            void * next_addr = static_cast<char *>(span->base) + span->pages * kPageSize;
            Span * next_span = page_map_.GetSpan(next_addr);

            // Merge only while the combined span stays in this bucket.
            // A grown span stored BELOW its natural bucket would be missed
            // by requests scanning from that natural bucket upward; staying
            // within b keeps the invariant that stored spans live at or
            // above their natural bucket (carved remainders are the "above"
            // case and remain findable by smaller requests scanning up).
            if (next_span != nullptr && next_span->is_free &&
                next_span->free_bucket == static_cast<int>(b) &&
                BucketIndex(span->pages + next_span->pages) == b) {
                UnlinkFree(bucket, next_span);
                page_map_.ClearRange(next_span);

                span->pages += next_span->pages;
                page_map_.SetRange(span);

                next_span->free_bucket = kNoBucket;
                spans_.Release(next_span);
            }

            LinkFree(bucket, span);
        }

        if (free_bytes_.load(std::memory_order_relaxed) > MAX_FREE_BYTES) {
            TrimTo(MAX_FREE_BYTES);
        }
    }

    void PageCache::ReleaseFreeSpans(size_t keep_bytes) {
        TrimTo(keep_bytes);
    }

    void PageCache::TrimTo(size_t keep_bytes) {
        // Largest-first across buckets: high buckets hold the big spans, so
        // trimming there returns the most address space per unmap.
        for (size_t b = kBucketCount; b-- > 0;) {
            Bucket & bucket = buckets_[b];

            while (free_bytes_.load(std::memory_order_relaxed) > keep_bytes) {
                void * span_base = nullptr;
                size_t bytes = 0;
                Span * span = nullptr;

                {
                    std::lock_guard<std::mutex> lock(bucket.mutex);
                    if (bucket.free_spans.empty()) {
                        break;
                    }

                    auto it = bucket.free_spans.end();
                    --it;
                    span = it->second;
                    bytes = span->pages * kPageSize;
                    span_base = span->base;

                    UnlinkFree(bucket, span);
                    page_map_.ClearRange(span);
                    span->free_bucket = kNoBucket;
                }

                munmap(span_base, bytes);
                stats_.OnMunmap(bytes);
                spans_.Release(span);
            }
        }
    }

    void * PageCache::SystemAlloc(size_t npages) {
        size_t size = npages * kPageSize;

        void * p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return nullptr;
        }

        return p;
    }
} // namespace mgkl
