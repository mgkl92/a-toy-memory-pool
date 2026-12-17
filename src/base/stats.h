/**
 * @file base/stats.h
 * @brief Per-thread and allocator-wide activity counters.
 */
#ifndef MGKL_MEMPOOL_BASE_STATS_H_
#define MGKL_MEMPOOL_BASE_STATS_H_


#include "base/metadata_slab.h"
#include "config/size_class_table.h"

#ifndef MGKL_MEMPOOL_STATS
#define MGKL_MEMPOOL_STATS 1
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mgkl {
    // Plain-data copy of a pool's counters, taken at one instant.
    struct StatsSnapshot {
        uint64_t allocs[SizeClassTable::kMaxClasses];
        uint64_t frees[SizeClassTable::kMaxClasses];
        uint64_t refills[SizeClassTable::kMaxClasses];
        uint64_t fetched[SizeClassTable::kMaxClasses];
        uint64_t drains[SizeClassTable::kMaxClasses];
        uint64_t returned[SizeClassTable::kMaxClasses];
        uint64_t cached[SizeClassTable::kMaxClasses];
        uint64_t flushes[SizeClassTable::kMaxClasses];
        uint64_t requested_bytes[SizeClassTable::kMaxClasses];
        uint64_t cached_peak[SizeClassTable::kMaxClasses];

        uint64_t large_allocs;
        uint64_t large_requested_bytes;
        uint64_t large_frees;
        uint64_t spans_acquired;
        uint64_t spans_released;
        uint64_t mmaps;
        uint64_t unmmaps;
        uint64_t unmapped_bytes;
        uint64_t free_bytes;
        uint64_t metadata_blocks;
    };

    // Per-thread traffic counters. Only the owning thread writes them, so
    // every update is an uncontended relaxed add on a private cache line -
    // the benchmark showed shared per-class counters collapsing multi-thread
    // throughput no matter how they were padded. Atomics are used (rather
    // than plain integers) so a concurrent Snapshot read is well-defined.
    class ThreadStats {
    public:
        // One record per class: a hot class costs one or two cache lines
        // total. With parallel arrays every counter lived a kilobyte apart,
        // so one alloc/free touched eight lines that nothing else reuses.
        struct PerClass {
            std::atomic<uint64_t> allocs;
            std::atomic<uint64_t> frees;
            std::atomic<uint64_t> refills;
            std::atomic<uint64_t> fetched;
            std::atomic<uint64_t> drains;
            std::atomic<uint64_t> returned;
            std::atomic<uint64_t> cached;
            std::atomic<uint64_t> flushes;
            std::atomic<uint64_t> requested_bytes;
            std::atomic<uint64_t> cached_peak;
        };

        void Init() {
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                PerClass & c = classes_[i];
                c.allocs.store(0, std::memory_order_relaxed);
                c.frees.store(0, std::memory_order_relaxed);
                c.refills.store(0, std::memory_order_relaxed);
                c.fetched.store(0, std::memory_order_relaxed);
                c.drains.store(0, std::memory_order_relaxed);
                c.returned.store(0, std::memory_order_relaxed);
                c.cached.store(0, std::memory_order_relaxed);
                c.flushes.store(0, std::memory_order_relaxed);
                c.requested_bytes.store(0, std::memory_order_relaxed);
                c.cached_peak.store(0, std::memory_order_relaxed);
            }
        }

        void OnAlloc(size_t i, size_t requested) {
#if MGKL_MEMPOOL_STATS
            PerClass & c = classes_[i];
            c.allocs.fetch_add(1, std::memory_order_relaxed);
            c.requested_bytes.fetch_add(requested, std::memory_order_relaxed);
#else
            (void)i;
            (void)requested;
#endif
        }
        void OnFree(size_t i) {
#if MGKL_MEMPOOL_STATS
            classes_[i].frees.fetch_add(1, std::memory_order_relaxed);
#else
            (void)i;
#endif
        }
        void OnCached(size_t i, uint64_t n) {
#if MGKL_MEMPOOL_STATS
            if (n == 0) {
                return;
            }
            PerClass & c = classes_[i];
            const uint64_t now = c.cached.fetch_add(n, std::memory_order_relaxed) + n;
            if (now > c.cached_peak.load(std::memory_order_relaxed)) {
                c.cached_peak.store(now, std::memory_order_relaxed);
            }
#else
            (void)i;
            (void)n;
#endif
        }
        void OnUncached(size_t i, uint64_t n) {
#if MGKL_MEMPOOL_STATS
            classes_[i].cached.fetch_sub(n, std::memory_order_relaxed);
#else
            (void)i;
            (void)n;
#endif
        }
        void OnRefill(size_t i, uint64_t batch) {
#if MGKL_MEMPOOL_STATS
            PerClass & c = classes_[i];
            c.refills.fetch_add(1, std::memory_order_relaxed);
            c.fetched.fetch_add(batch, std::memory_order_relaxed);
#else
            (void)i;
            (void)batch;
#endif
        }
        void OnDrain(size_t i, uint64_t n) {
#if MGKL_MEMPOOL_STATS
            PerClass & c = classes_[i];
            c.drains.fetch_add(1, std::memory_order_relaxed);
            c.returned.fetch_add(n, std::memory_order_relaxed);
            c.cached.fetch_sub(n, std::memory_order_relaxed);
#else
            (void)i;
            (void)n;
#endif
        }
        // Exit flush (thread death) is cleanup, not steady-state traffic.
        void OnFlush(size_t i, uint64_t n) {
#if MGKL_MEMPOOL_STATS
            PerClass & c = classes_[i];
            c.flushes.fetch_add(1, std::memory_order_relaxed);
            c.cached.fetch_sub(n, std::memory_order_relaxed);
#else
            (void)i;
            (void)n;
#endif
        }

        /// Clears one class's counters when its class slot is recycled.
        void ResetClass(size_t i) {
#if MGKL_MEMPOOL_STATS
            PerClass & c = classes_[i];
            c.allocs.store(0, std::memory_order_relaxed);
            c.frees.store(0, std::memory_order_relaxed);
            c.refills.store(0, std::memory_order_relaxed);
            c.fetched.store(0, std::memory_order_relaxed);
            c.drains.store(0, std::memory_order_relaxed);
            c.returned.store(0, std::memory_order_relaxed);
            c.cached.store(0, std::memory_order_relaxed);
            c.flushes.store(0, std::memory_order_relaxed);
            c.requested_bytes.store(0, std::memory_order_relaxed);
            c.cached_peak.store(0, std::memory_order_relaxed);
#else
            (void)i;
#endif
        }

        void Accumulate(StatsSnapshot & out) const {
#if MGKL_MEMPOOL_STATS
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                const PerClass & c = classes_[i];
                out.allocs[i] += c.allocs.load(std::memory_order_relaxed);
                out.frees[i] += c.frees.load(std::memory_order_relaxed);
                out.refills[i] += c.refills.load(std::memory_order_relaxed);
                out.fetched[i] += c.fetched.load(std::memory_order_relaxed);
                out.drains[i] += c.drains.load(std::memory_order_relaxed);
                out.returned[i] += c.returned.load(std::memory_order_relaxed);
                out.cached[i] += c.cached.load(std::memory_order_relaxed);
                out.flushes[i] += c.flushes.load(std::memory_order_relaxed);
                out.requested_bytes[i] += c.requested_bytes.load(std::memory_order_relaxed);

                // Peak across threads is a max, not a sum.
                const uint64_t peak = c.cached_peak.load(std::memory_order_relaxed);
                if (peak > out.cached_peak[i]) {
                    out.cached_peak[i] = peak;
                }
            }
#else
            (void)out;
#endif
        }

    private:
        PerClass classes_[SizeClassTable::kMaxClasses];
    };

    // Allocator-wide counters. Thread-side traffic lives in registered
    // ThreadStats objects and is merged only when a snapshot is requested;
    // what remains atomic here are genuinely shared, low-frequency events.
    class PoolStats {
    public:
        PoolStats() : retired_(), threads_(sizeof(ThreadStats)) {
            large_allocs_.store(0, std::memory_order_relaxed);
            large_requested_bytes_.store(0, std::memory_order_relaxed);
            large_frees_.store(0, std::memory_order_relaxed);
            spans_acquired_.store(0, std::memory_order_relaxed);
            spans_released_.store(0, std::memory_order_relaxed);
            mmaps_.store(0, std::memory_order_relaxed);
            unmmaps_.store(0, std::memory_order_relaxed);
            unmapped_bytes_.store(0, std::memory_order_relaxed);
        }

        // Never fails: with no slab memory left the thread shares the
        // fallback counters (racy, but that thread is already allocating
        // from a pool the OS refuses to grow).
        ThreadStats * RegisterThread() {
            std::lock_guard<std::mutex> lock(mutex_);
            void * mem = threads_.Acquire();
            ThreadStats * t = mem == nullptr ? &fallback_ : static_cast<ThreadStats *>(mem);

            if (t != &fallback_) {
                t->Init();
                live_.push_back(t);
            }
            return t;
        }

        void UnregisterThread(ThreadStats * t) {
            if (t == &fallback_) {
                return;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            for (size_t i = 0; i < live_.size(); ++i) {
                if (live_[i] == t) {
                    live_[i] = live_.back();
                    live_.pop_back();
                    break;
                }
            }

            // Retired traffic must outlive the thread: fold its counters
            // into the permanent sum before the block goes back to the slab.
            if (t != &fallback_) {
                t->Accumulate(retired_);
                threads_.Release(t);
            }
        }

        // Allocator-level events were never per-thread traffic; keep them shared.
        void OnLargeAlloc(size_t requested) {
#if MGKL_MEMPOOL_STATS
            Bump(large_allocs_);
            Add(large_requested_bytes_, requested);
#else
            (void)requested;
#endif
        }
        void OnLargeFree() {
#if MGKL_MEMPOOL_STATS
            Bump(large_frees_);
#endif
        }
        void OnSpanAcquired() {
#if MGKL_MEMPOOL_STATS
            Bump(spans_acquired_);
#endif
        }
        void OnSpanReleased() {
#if MGKL_MEMPOOL_STATS
            Bump(spans_released_);
#endif
        }
        void OnMmap() {
#if MGKL_MEMPOOL_STATS
            Bump(mmaps_);
#endif
        }
        void OnMunmap(size_t bytes) {
#if MGKL_MEMPOOL_STATS
            Bump(unmmaps_);
            Add(unmapped_bytes_, bytes);
#else
            (void)bytes;
#endif
        }

        /// Clears a recycled class id's counters across retired and live thread blocks.
        void ResetClass(size_t i) {
            if (i >= SizeClassTable::kMaxClasses) {
                return;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            retired_.allocs[i] = 0;
            retired_.frees[i] = 0;
            retired_.refills[i] = 0;
            retired_.fetched[i] = 0;
            retired_.drains[i] = 0;
            retired_.returned[i] = 0;
            retired_.cached[i] = 0;
            retired_.flushes[i] = 0;
            retired_.requested_bytes[i] = 0;
            retired_.cached_peak[i] = 0;
            for (size_t j = 0; j < live_.size(); ++j) {
                live_[j]->ResetClass(i);
            }
        }

        void Snapshot(StatsSnapshot & out) const {
            std::lock_guard<std::mutex> lock(mutex_);

            out = retired_;  // zeroed fresh sums, then rebuilt below
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                // retired_ copies whole arrays; pool-level scalars are re-
                // read after, so stale zero fields there are fine.
            }

            for (size_t i = 0; i < live_.size(); ++i) {
                live_[i]->Accumulate(out);
            }

            out.large_allocs = large_allocs_.load(std::memory_order_relaxed);
            out.large_requested_bytes = large_requested_bytes_.load(std::memory_order_relaxed);
            out.large_frees = large_frees_.load(std::memory_order_relaxed);
            out.spans_acquired = spans_acquired_.load(std::memory_order_relaxed);
            out.spans_released = spans_released_.load(std::memory_order_relaxed);
            out.mmaps = mmaps_.load(std::memory_order_relaxed);
            out.unmmaps = unmmaps_.load(std::memory_order_relaxed);
            out.unmapped_bytes = unmapped_bytes_.load(std::memory_order_relaxed);
        }

    private:
        static void Bump(std::atomic<uint64_t> & a) {
            a.fetch_add(1, std::memory_order_relaxed);
        }
        static void Add(std::atomic<uint64_t> & a, uint64_t n) {
            a.fetch_add(n, std::memory_order_relaxed);
        }

        mutable std::mutex mutex_;
        StatsSnapshot retired_;  // merged counters of finished threads
        MetadataSlab threads_;   // backs ThreadStats blocks (no operator new)
        std::vector<ThreadStats *> live_;
        ThreadStats fallback_;   // shared only when slab allocation fails

        std::atomic<uint64_t> large_allocs_;
        std::atomic<uint64_t> large_requested_bytes_;
        std::atomic<uint64_t> large_frees_;
        std::atomic<uint64_t> spans_acquired_;
        std::atomic<uint64_t> spans_released_;
        std::atomic<uint64_t> mmaps_;
        std::atomic<uint64_t> unmmaps_;
        std::atomic<uint64_t> unmapped_bytes_;
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_STATS_H_
