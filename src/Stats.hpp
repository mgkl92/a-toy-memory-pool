#pragma once

#include "SizeClassTable.hpp"

#ifndef MEMPOOL_STATS
#define MEMPOOL_STATS 1
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>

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

    // Live per-pool activity counters. Every hook is a relaxed 64-bit add:
    // cheap enough to leave in the hot path, coarse enough to snapshot at
    // any moment without locks. Class index must be < kMaxClasses.
    // With MEMPOOL_STATS=0 every hook is a no-op and snapshots read zero;
    // freeBytes/metadataBlocks are filled by Pool::SnapshotStats regardless.
    class PoolStats {
    public:
        // One cache line per counter group: threads allocating in adjacent
        // classes must not fight over the same line (the benchmark matrix
        // showed unpadded shared atomics collapsing 4-thread throughput).
        struct alignas(64) ClassCounters {
            std::atomic<uint64_t> allocs;
            std::atomic<uint64_t> frees;
            std::atomic<uint64_t> refills;
            std::atomic<uint64_t> fetched;
            std::atomic<uint64_t> drains;
            std::atomic<uint64_t> returned;
            std::atomic<uint64_t> cached;
            std::atomic<uint64_t> flushes;
            std::atomic<uint64_t> requestedBytes;
            std::atomic<uint64_t> cachedPeak;
        };

        PoolStats() {
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                ClassCounters & c = classes_[i];
                c.allocs.store(0, std::memory_order_relaxed);
                c.frees.store(0, std::memory_order_relaxed);
                c.refills.store(0, std::memory_order_relaxed);
                c.fetched.store(0, std::memory_order_relaxed);
                c.drains.store(0, std::memory_order_relaxed);
                c.returned.store(0, std::memory_order_relaxed);
                c.cached.store(0, std::memory_order_relaxed);
                c.flushes.store(0, std::memory_order_relaxed);
                c.requestedBytes.store(0, std::memory_order_relaxed);
                c.cachedPeak.store(0, std::memory_order_relaxed);
            }

            largeAllocs_.store(0, std::memory_order_relaxed);
            largeRequestedBytes_.store(0, std::memory_order_relaxed);
            largeFrees_.store(0, std::memory_order_relaxed);
            spansAcquired_.store(0, std::memory_order_relaxed);
            spansReleased_.store(0, std::memory_order_relaxed);
            mmaps_.store(0, std::memory_order_relaxed);
            unmmaps_.store(0, std::memory_order_relaxed);
            unmappedBytes_.store(0, std::memory_order_relaxed);
        }

        // requested is the user-visible size (before class rounding).
        void OnAlloc(size_t c, size_t requested) {
#if MEMPOOL_STATS
            Bump(classes_[c].allocs);
            Add(classes_[c].requestedBytes, requested);
#else
            (void)c;
            (void)requested;
#endif
        }
        void OnFree(size_t c) {
#if MEMPOOL_STATS
            Bump(classes_[c].frees);
#else
            (void)c;
#endif
        }
        // High-water tracking is best-effort: under races the observed value
        // may interleave, so the peak can under-report slightly. That is
        // fine for tuning, not fine for correctness decisions.
        void OnCached(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            if (n == 0) {
                return;
            }
            const uint64_t now = classes_[c].cached.fetch_add(n, std::memory_order_relaxed) + n;

            uint64_t cur = classes_[c].cachedPeak.load(std::memory_order_relaxed);
            while (now > cur &&
                   !classes_[c].cachedPeak.compare_exchange_weak(
                       cur, now, std::memory_order_relaxed)) {
            }
#else
            (void)c;
            (void)n;
#endif
        }
        void OnUncached(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            Sub(classes_[c].cached, n);
#else
            (void)c;
            (void)n;
#endif
        }
        void OnRefill(size_t c, uint64_t batch) {
#if MEMPOOL_STATS
            Bump(classes_[c].refills);
            Add(classes_[c].fetched, batch);
#else
            (void)c;
            (void)batch;
#endif
        }
        void OnDrain(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            Bump(classes_[c].drains);
            Add(classes_[c].returned, n);
            Sub(classes_[c].cached, n);
#else
            (void)c;
            (void)n;
#endif
        }
        // Exit flush (thread death) is cleanup, not steady-state traffic:
        // counted separately so ret%/drain ratios describe the live cache.
        void OnFlush(size_t c, uint64_t n) {
#if MEMPOOL_STATS
            Bump(classes_[c].flushes);
            Sub(classes_[c].cached, n);
#else
            (void)c;
            (void)n;
#endif
        }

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
#if MEMPOOL_STATS
            for (size_t i = 0; i < SizeClassTable::kMaxClasses; ++i) {
                const ClassCounters & c = classes_[i];
                out.allocs[i] = c.allocs.load(std::memory_order_relaxed);
                out.frees[i] = c.frees.load(std::memory_order_relaxed);
                out.refills[i] = c.refills.load(std::memory_order_relaxed);
                out.fetched[i] = c.fetched.load(std::memory_order_relaxed);
                out.drains[i] = c.drains.load(std::memory_order_relaxed);
                out.returned[i] = c.returned.load(std::memory_order_relaxed);
                out.cached[i] = c.cached.load(std::memory_order_relaxed);
                out.flushes[i] = c.flushes.load(std::memory_order_relaxed);
                out.requestedBytes[i] = c.requestedBytes.load(std::memory_order_relaxed);
                out.cachedPeak[i] = c.cachedPeak.load(std::memory_order_relaxed);
            }

            out.largeAllocs = largeAllocs_.load(std::memory_order_relaxed);
            out.largeRequestedBytes = largeRequestedBytes_.load(std::memory_order_relaxed);
            out.largeFrees = largeFrees_.load(std::memory_order_relaxed);
            out.spansAcquired = spansAcquired_.load(std::memory_order_relaxed);
            out.spansReleased = spansReleased_.load(std::memory_order_relaxed);
            out.mmaps = mmaps_.load(std::memory_order_relaxed);
            out.unmmaps = unmmaps_.load(std::memory_order_relaxed);
            out.unmappedBytes = unmappedBytes_.load(std::memory_order_relaxed);
#else
            out = StatsSnapshot();  // aggregate value-init zeroes everything
#endif
        }

    private:
#if MEMPOOL_STATS
        static void Bump(std::atomic<uint64_t> & a) {
            a.fetch_add(1, std::memory_order_relaxed);
        }
        static void Add(std::atomic<uint64_t> & a, uint64_t n) {
            a.fetch_add(n, std::memory_order_relaxed);
        }
        static void Sub(std::atomic<uint64_t> & a, uint64_t n) {
            a.fetch_sub(n, std::memory_order_relaxed);
        }
#endif

        ClassCounters classes_[SizeClassTable::kMaxClasses];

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
