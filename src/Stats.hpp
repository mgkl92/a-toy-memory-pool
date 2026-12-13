#pragma once

#include "SizeClassTable.hpp"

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
    class PoolStats {
    public:
        struct ClassCounters {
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
            Bump(classes_[c].allocs);
            Add(classes_[c].requestedBytes, requested);
        }
        void OnFree(size_t c) { Bump(classes_[c].frees); }
        // High-water tracking is best-effort: under races the observed value
        // may interleave, so the peak can under-report slightly. That is
        // fine for tuning, not fine for correctness decisions.
        void OnCached(size_t c, uint64_t n) {
            if (n == 0) {
                return;
            }
            const uint64_t now = classes_[c].cached.fetch_add(n, std::memory_order_relaxed) + n;

            uint64_t cur = classes_[c].cachedPeak.load(std::memory_order_relaxed);
            while (now > cur &&
                   !classes_[c].cachedPeak.compare_exchange_weak(
                       cur, now, std::memory_order_relaxed)) {
            }
        }
        void OnUncached(size_t c, uint64_t n) { Sub(classes_[c].cached, n); }
        void OnRefill(size_t c, uint64_t batch) {
            Bump(classes_[c].refills);
            Add(classes_[c].fetched, batch);
        }
        // Exit flush (thread death) is cleanup, not steady-state traffic:
        // counted separately so ret%/drain ratios describe the live cache.
        void OnFlush(size_t c, uint64_t n) {
            Bump(classes_[c].flushes);
            Sub(classes_[c].cached, n);
        }
        void OnDrain(size_t c, uint64_t n) {
            Bump(classes_[c].drains);
            Add(classes_[c].returned, n);
            Sub(classes_[c].cached, n);
        }

        void OnLargeAlloc(size_t requested) {
            Bump(largeAllocs_);
            Add(largeRequestedBytes_, requested);
        }
        void OnLargeFree() { Bump(largeFrees_); }
        void OnSpanAcquired() { Bump(spansAcquired_); }
        void OnSpanReleased() { Bump(spansReleased_); }
        void OnMmap() { Bump(mmaps_); }
        void OnMunmap(size_t bytes) {
            Bump(unmmaps_);
            Add(unmappedBytes_, bytes);
        }

        void Snapshot(StatsSnapshot & out) const {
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
        }

    private:
        static void Bump(std::atomic<uint64_t> & a) {
            a.fetch_add(1, std::memory_order_relaxed);
        }
        static void Add(std::atomic<uint64_t> & a, uint64_t n) {
            a.fetch_add(n, std::memory_order_relaxed);
        }
        static void Sub(std::atomic<uint64_t> & a, uint64_t n) {
            a.fetch_sub(n, std::memory_order_relaxed);
        }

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
