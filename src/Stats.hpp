#pragma once

#include "MetadataSlab.hpp"
#include "SizeClassTable.hpp"

#ifndef MEMPOOL_STATS
#define MEMPOOL_STATS 1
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
        uint64_t requestedBytes[SizeClassTable::kMaxClasses];
        uint64_t cachedPeak[SizeClassTable::kMaxClasses];

        uint64_t largeAllocs;
        uint64_t largeRequestedBytes;
        uint64_t largeFrees;
        uint64_t spansAcquired;
        uint64_t spansReleased;
        uint64_t mmaps;
        uint64_t unmmaps;
        uint64_t unmappedBytes;
        uint64_t freeBytes;
        uint64_t metadataBlocks;
    };

    // Per-thread traffic counters. Only the owning thread writes them, so
    // every update is an uncontended relaxed add on a private cache line -
    // the benchmark showed shared per-class counters collapsing multi-thread
    // throughput no matter how they were padded. Atomics are used (rather
    // than plain integers) so a concurrent Snapshot read is well-defined.
    class ThreadStats {
    public:
        void Init() {
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                allocs[i].store(0, std::memory_order_relaxed);
                frees[i].store(0, std::memory_order_relaxed);
                refills[i].store(0, std::memory_order_relaxed);
                fetched[i].store(0, std::memory_order_relaxed);
                drains[i].store(0, std::memory_order_relaxed);
                returned[i].store(0, std::memory_order_relaxed);
                cached[i].store(0, std::memory_order_relaxed);
                flushes[i].store(0, std::memory_order_relaxed);
                requestedBytes[i].store(0, std::memory_order_relaxed);
                cachedPeak[i].store(0, std::memory_order_relaxed);
            }
        }

        void OnAlloc(size_t c, size_t requested) {
#if MEMPOOL_STATS
            allocs[c].fetch_add(1, std::memory_order_relaxed);
            requestedBytes[c].fetch_add(requested, std::memory_order_relaxed);
#else
            (void)c;
            (void)requested;
#endif
        }
        void OnFree(size_t c) {
#if MEMPOOL_STATS
            frees[c].fetch_add(1, std::memory_order_relaxed);
#else
            (void)c;
#endif
        }
        void OnCached(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            if (n == 0) {
                return;
            }
            const uint64_t now = cached[c].fetch_add(n, std::memory_order_relaxed) + n;
            if (now > cachedPeak[c].load(std::memory_order_relaxed)) {
                cachedPeak[c].store(now, std::memory_order_relaxed);
            }
#else
            (void)c;
            (void)n;
#endif
        }
        void OnUncached(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            cached[c].fetch_sub(n, std::memory_order_relaxed);
#else
            (void)c;
            (void)n;
#endif
        }
        void OnRefill(size_t c, uint64_t batch) {
#if MEMPOOL_STATS
            refills[c].fetch_add(1, std::memory_order_relaxed);
            fetched[c].fetch_add(batch, std::memory_order_relaxed);
#else
            (void)c;
            (void)batch;
#endif
        }
        void OnDrain(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            drains[c].fetch_add(1, std::memory_order_relaxed);
            returned[c].fetch_add(n, std::memory_order_relaxed);
            cached[c].fetch_sub(n, std::memory_order_relaxed);
#else
            (void)c;
            (void)n;
#endif
        }
        // Exit flush (thread death) is cleanup, not steady-state traffic.
        void OnFlush(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            flushes[c].fetch_add(1, std::memory_order_relaxed);
            cached[c].fetch_sub(n, std::memory_order_relaxed);
#else
            (void)c;
            (void)n;
#endif
        }

        void Accumulate(StatsSnapshot & out) const {
#if MEMPOOL_STATS
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                out.allocs[i] += allocs[i].load(std::memory_order_relaxed);
                out.frees[i] += frees[i].load(std::memory_order_relaxed);
                out.refills[i] += refills[i].load(std::memory_order_relaxed);
                out.fetched[i] += fetched[i].load(std::memory_order_relaxed);
                out.drains[i] += drains[i].load(std::memory_order_relaxed);
                out.returned[i] += returned[i].load(std::memory_order_relaxed);
                out.cached[i] += cached[i].load(std::memory_order_relaxed);
                out.flushes[i] += flushes[i].load(std::memory_order_relaxed);
                out.requestedBytes[i] += requestedBytes[i].load(std::memory_order_relaxed);

                // Peak across threads is a max, not a sum.
                const uint64_t peak = cachedPeak[i].load(std::memory_order_relaxed);
                if (peak > out.cachedPeak[i]) {
                    out.cachedPeak[i] = peak;
                }
            }
#else
            (void)out;
#endif
        }

    private:
        std::atomic<uint64_t> allocs[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> frees[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> refills[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> fetched[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> drains[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> returned[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> cached[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> flushes[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> requestedBytes[SizeClassTable::kMaxClasses];
        std::atomic<uint64_t> cachedPeak[SizeClassTable::kMaxClasses];
    };

    // Pool-wide counters. Thread-side traffic lives in registered
    // ThreadStats objects and is merged only when a snapshot is requested;
    // what remains atomic here are genuinely shared, low-frequency events.
    class PoolStats {
    public:
        PoolStats() : retired_(), threads_(sizeof(ThreadStats)) {
            largeAllocs_.store(0, std::memory_order_relaxed);
            largeRequestedBytes_.store(0, std::memory_order_relaxed);
            largeFrees_.store(0, std::memory_order_relaxed);
            spansAcquired_.store(0, std::memory_order_relaxed);
            spansReleased_.store(0, std::memory_order_relaxed);
            mmaps_.store(0, std::memory_order_relaxed);
            unmmaps_.store(0, std::memory_order_relaxed);
            unmappedBytes_.store(0, std::memory_order_relaxed);
        }

        // Never fails: with no slab memory left the thread shares the
        // fallback counters (racy, but that thread is already allocating
        // from a pool the OS refuses to grow).
        ThreadStats * RegisterThread() {
            std::lock_guard<std::mutex> lock(mutex_);
            void * mem = threads_.acquire();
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
                threads_.release(t);
            }
        }

        // Pool-level events were never per-thread traffic; keep them shared.
        void OnLargeAlloc(size_t requested) {
#if MEMPOOL_STATS
            Bump(largeAllocs_);
            Add(largeRequestedBytes_, requested);
#else
            (void)requested;
#endif
        }
        void OnLargeFree() {
#if MEMPOOL_STATS
            Bump(largeFrees_);
#endif
        }
        void OnSpanAcquired() {
#if MEMPOOL_STATS
            Bump(spansAcquired_);
#endif
        }
        void OnSpanReleased() {
#if MEMPOOL_STATS
            Bump(spansReleased_);
#endif
        }
        void OnMmap() {
#if MEMPOOL_STATS
            Bump(mmaps_);
#endif
        }
        void OnMunmap(size_t bytes) {
#if MEMPOOL_STATS
            Bump(unmmaps_);
            Add(unmappedBytes_, bytes);
#else
            (void)bytes;
#endif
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

            out.largeAllocs = largeAllocs_.load(std::memory_order_relaxed);
            out.largeRequestedBytes = largeRequestedBytes_.load(std::memory_order_relaxed);
            out.largeFrees = largeFrees_.load(std::memory_order_relaxed);
            out.spansAcquired = spansAcquired_.load(std::memory_order_relaxed);
            out.spansReleased = spansReleased_.load(std::memory_order_relaxed);
            out.mmaps = mmaps_.load(std::memory_order_relaxed);
            out.unmmaps = unmmaps_.load(std::memory_order_relaxed);
            out.unmappedBytes = unmappedBytes_.load(std::memory_order_relaxed);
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

        std::atomic<uint64_t> largeAllocs_;
        std::atomic<uint64_t> largeRequestedBytes_;
        std::atomic<uint64_t> largeFrees_;
        std::atomic<uint64_t> spansAcquired_;
        std::atomic<uint64_t> spansReleased_;
        std::atomic<uint64_t> mmaps_;
        std::atomic<uint64_t> unmmaps_;
        std::atomic<uint64_t> unmappedBytes_;
    };
} // namespace mgkl
