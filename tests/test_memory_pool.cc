#include <gtest/gtest.h>

#include "mgkl_mempool/memory_pool.h"
#include "pool.h"

#include <csignal>
#include <cstdint>
#include <cstring>
#include <thread>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>

TEST(MemoryPool, memory_pool_round_trip_across_sizes) {
    using namespace mgkl;

    const size_t sizes[] = {1, 8, 100, 1000, 4096, 100000, 300000, 1024 * 1024};

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        void * p = MemoryPool::Allocate(sizes[i]);
        EXPECT_TRUE(p != nullptr);
        if (p != nullptr) {
            std::memset(p, 0xAB, sizes[i]);
        }
        MemoryPool::Deallocate(p);
    }
}

TEST(MemoryPool, memory_pool_reuses_the_same_slot) {
    using namespace mgkl;

    void * p = MemoryPool::Allocate(100);
    EXPECT_TRUE(p != nullptr);
    MemoryPool::Deallocate(p);

    void * q = MemoryPool::Allocate(100);
    EXPECT_TRUE(q == p);
    MemoryPool::Deallocate(q);
}

TEST(MemoryPool, memory_pool_accepts_cross_thread_deallocation) {
    using namespace mgkl;

    PageCache & pages = DefaultPool().pages();
    const size_t before = pages.free_bytes();

    // Allocate exactly the whole object count of one class-8 span (4096
    // slots), so every object that ever leaves the span comes back: after
    // the worker drains its cache at thread exit, the span must be fully
    // free. Partial counts never satisfy this - the caller's cache keeps
    // the stragglers of the last batch.
    const size_t count = SizeClasses().Slots(SizeClasses().ClassOf(8));
    void * objects[4096];

    for (size_t i = 0; i < count; ++i) {
        objects[i] = MemoryPool::Allocate(8);
        EXPECT_TRUE(objects[i] != nullptr);
    }

    std::thread frees([&objects, count] {
        for (size_t i = 0; i < count; ++i) {
            MemoryPool::Deallocate(objects[i]);
        }
    });
    frees.join();

    // The worker parked most objects in its own thread cache; joining the
    // thread runs the exit flush, which drains them through the central
    // cache until every slot of the span is accounted for. One class-8
    // span is 8 pages.
    EXPECT_TRUE(pages.free_bytes() >= before + 8 * kPageSize);
}

TEST(MemoryPool, pool_instances_are_independent) {
    using namespace mgkl;

    // Pools that have served thread-local caches must not be destroyed
    // (see the contract in Pool.hpp), so these intentionally leak.
    Pool & a = *(new Pool());
    Pool & b = *(new Pool());

    void * p = a.Allocate(1024 * 1024);
    EXPECT_TRUE(p != nullptr);
    a.Deallocate(p);

    EXPECT_TRUE(a.pages().free_bytes() >= 1024 * 1024);
    EXPECT_EQ(static_cast<long long>(b.pages().free_bytes()), 0);

    void * q = b.Allocate(64);
    EXPECT_TRUE(q != nullptr);
    b.Deallocate(q);

    a.ReleaseFreeSpans(0);
    EXPECT_EQ(static_cast<long long>(a.pages().free_bytes()), 0);
}

TEST(MemoryPool, stats_snapshot_tracks_activity_exactly) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    Pool & pool = *(new Pool());
    StatsSnapshot s;

    // 40 alternating alloc/free of 64 B: the first alloc refills one batch
    // of 32 and the cache never drains afterwards (32 <= ceiling).
    for (int i = 0; i < 40; ++i) {
        void * p = pool.Allocate(64);
        EXPECT_TRUE(p != nullptr);
        pool.Deallocate(p);
    }

    const size_t cls64 = SizeClasses().ClassOf(64);
    pool.SnapshotStats(s);
    EXPECT_EQ(static_cast<long long>(s.allocs[cls64]), 40);
    EXPECT_EQ(static_cast<long long>(s.frees[cls64]), 40);
    EXPECT_EQ(static_cast<long long>(s.refills[cls64]), 1);
    EXPECT_EQ(static_cast<long long>(s.fetched[cls64]), 32);
    EXPECT_EQ(static_cast<long long>(s.drains[cls64]), 0);
    EXPECT_EQ(static_cast<long long>(s.cached[cls64]), 32);

    // kMaxBytes class: ceiling is 2, every span holds one object. Three
    // allocs refill three spans; the third free crosses the ceiling, so one
    // drain keeps one object and returns two - freeing those two spans.
    const size_t cls_max = SizeClasses().ClassOf(kMaxBytes);
    void * a = pool.Allocate(kMaxBytes);
    void * b = pool.Allocate(kMaxBytes);
    void * c = pool.Allocate(kMaxBytes);
    pool.Deallocate(a);
    pool.Deallocate(b);
    pool.Deallocate(c);

    pool.SnapshotStats(s);
    EXPECT_EQ(static_cast<long long>(s.refills[cls_max]), 3);
    EXPECT_EQ(static_cast<long long>(s.fetched[cls_max]), 3);
    EXPECT_EQ(static_cast<long long>(s.drains[cls_max]), 1);
    EXPECT_EQ(static_cast<long long>(s.returned[cls_max]), 2);
    EXPECT_EQ(static_cast<long long>(s.cached[cls_max]), 1);

    // One large object: counted as large, its span released on free.
    void * big = pool.Allocate(1024 * 1024);
    pool.Deallocate(big);

    pool.SnapshotStats(s);
    EXPECT_EQ(static_cast<long long>(s.large_allocs), 1);
    EXPECT_EQ(static_cast<long long>(s.large_frees), 1);
    EXPECT_EQ(static_cast<long long>(s.spans_acquired), 5);
    EXPECT_EQ(static_cast<long long>(s.spans_released), 3);
    EXPECT_EQ(static_cast<long long>(s.mmaps), 5);

    const size_t expected_free = 2 * kMaxBytes + 1024 * 1024;
    EXPECT_EQ(static_cast<long long>(s.free_bytes), static_cast<long long>(expected_free));

    pool.ReleaseFreeSpans(0);
    pool.SnapshotStats(s);
    // Adjacent released spans may coalesce, so only the byte total (and the
    // full drain) is deterministic; the mmap count could shrink.
    EXPECT_TRUE(s.unmmaps >= 1);
    EXPECT_EQ(static_cast<long long>(s.unmapped_bytes), static_cast<long long>(expected_free));
    EXPECT_EQ(static_cast<long long>(s.free_bytes), 0);
    EXPECT_TRUE(s.metadata_blocks >= 1);
#endif
}


TEST(MemoryPool, memory_pool_release_returns_free_pages) {
    using namespace mgkl;

    PageCache & pages = DefaultPool().pages();

    void * p = MemoryPool::Allocate(1024 * 1024);
    MemoryPool::Deallocate(p);

    MemoryPool::ReleaseFreeMemory();
    EXPECT_EQ(static_cast<long long>(pages.free_bytes()), 0);

    void * q = MemoryPool::Allocate(1024 * 1024);
    EXPECT_TRUE(q != nullptr);
    MemoryPool::Deallocate(q);
}

namespace {
    // Mirrors the quarantine bucket function in ThreadCache.cpp: interleaved
    // double-free frees must land in other buckets or eviction of the watched
    // entry makes the death test a coin flip.
    size_t DfBucket(void * p) {
        uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
        x *= 0x9e3779b97f4a7c15ull;
        return static_cast<size_t>((x >> 59) & 31u);
    }

    // Each body allocates a fresh pool IN THE DEATH-TEST CHILD so it starts
    // from a clean copy-on-write image; a double free must abort the child.
    void DoubleFreeImmediate() {
        mgkl::Pool * pool = new mgkl::Pool();
        void * p = pool->Allocate(64);
        pool->Deallocate(p);
        pool->Deallocate(p);
        std::exit(1);  // must not reach: the second Deallocate must abort
    }

    void DoubleFreeInterleaved() {
        mgkl::Pool * pool = new mgkl::Pool();
        void * target = pool->Allocate(64);
        void * filler[10];
        size_t n = 0;
        while (n < 10) {
            void * q = pool->Allocate(64);
            if (DfBucket(q) == DfBucket(target)) {
                pool->Deallocate(q);
                continue;
            }
            filler[n++] = q;
        }
        pool->Deallocate(target);
        for (size_t i = 0; i < n; ++i) {
            pool->Deallocate(filler[i]);
        }
        pool->Deallocate(target);
        std::exit(1);
    }

    void LegitReuse() {
        mgkl::Pool * pool = new mgkl::Pool();
        void * p = pool->Allocate(64);
        pool->Deallocate(p);
        pool->Deallocate(pool->Allocate(64));  // LIFO returns the same slot
        std::exit(0);
    }

    void DoubleFreeLarge() {
        mgkl::Pool * pool = new mgkl::Pool();
        void * p = pool->Allocate(1024 * 1024);
        pool->Deallocate(p);
        pool->Deallocate(p);
        std::exit(1);
    }

    void LegitReuseLarge() {
        mgkl::Pool * pool = new mgkl::Pool();
        void * p = pool->Allocate(1024 * 1024);
        pool->Deallocate(p);
        pool->Deallocate(pool->Allocate(1024 * 1024));
        std::exit(0);
    }
} // namespace

TEST(MemoryPool, quarantine_aborts_on_double_free) {
#if !MGKL_MEMPOOL_QUARANTINE
    GTEST_SKIP() << "quarantine compiled out";
#else
    EXPECT_EXIT(DoubleFreeImmediate(), ::testing::KilledBySignal(SIGABRT), "double free");
#endif
}

TEST(MemoryPool, quarantine_aborts_on_interleaved_double_free) {
#if !MGKL_MEMPOOL_QUARANTINE
    GTEST_SKIP() << "quarantine compiled out";
#else
    EXPECT_EXIT(DoubleFreeInterleaved(), ::testing::KilledBySignal(SIGABRT), "double free");
#endif
}

TEST(MemoryPool, quarantine_allows_free_after_reallocation) {
#if !MGKL_MEMPOOL_QUARANTINE
    GTEST_SKIP() << "quarantine compiled out";
#else
    EXPECT_EXIT(LegitReuse(), ::testing::ExitedWithCode(0), "");
#endif
}

TEST(MemoryPool, quarantine_covers_large_objects) {
#if !MGKL_MEMPOOL_QUARANTINE
    GTEST_SKIP() << "quarantine compiled out";
#else
    EXPECT_EXIT(DoubleFreeLarge(), ::testing::KilledBySignal(SIGABRT), "double free");
    EXPECT_EXIT(LegitReuseLarge(), ::testing::ExitedWithCode(0), "");
#endif
}

namespace {
    long ReadVmSizeKiB() {
        std::FILE * f = std::fopen("/proc/self/status", "r");
        if (f == nullptr) {
            return 0;
        }
        char line[256];
        long kib = 0;
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            if (std::strncmp(line, "VmSize:", 7) == 0) {
                kib = std::atol(line + 7);
                break;
            }
        }
        std::fclose(f);
        return kib;
    }

    // Runs in a manually forked child (see the test below for why not a gtest
    // death test): the address space is capped a margin above current usage,
    // Allocate must report failure as nullptr, and the frees after it must not
    // corrupt or abort.
    void OomBody() {
        // Create and warm the pool BEFORE lowering the limit. Under a
        // sanitizer the very first tracked allocation can make the runtime
        // grow its own bookkeeping vectors; doing that after RLIMIT_AS is
        // clamped makes AddressSanitizer itself die with "out of memory",
        // which is the test failing for the wrong reason.
        mgkl::Pool * pool = new mgkl::Pool();
        for (int i = 0; i < 8; ++i) {
            pool->Deallocate(pool->Allocate(64));
        }

        // Cap a fixed margin above CURRENT usage, not an absolute number:
        // sanitizer shadow is already huge, so a hardcoded 192 MiB denies
        // even the runtime its own metadata. Measuring VmSize keeps the
        // headroom allocator-agnostic; the 4 MiB loop below exhausts it under
        // every configuration.
        const long margin = 400L * 1024L;  // KiB
        const long current = ReadVmSizeKiB();
        struct rlimit rl;
        rl.rlim_cur = static_cast<rlim_t>((current + margin) * 1024L);
        rl.rlim_max = rl.rlim_cur;
        if (setrlimit(RLIMIT_AS, &rl) != 0) {
            _exit(2);
        }

        void * kept[80];
        size_t n = 0;
        bool saw_null = false;

        for (int i = 0; i < 4096; ++i) {
            void * p = pool->Allocate(4 * 1024 * 1024);
            if (p == nullptr) {
                saw_null = true;
                break;
            }
            if (n < 80) {
                kept[n++] = p;
            }
        }

        if (!saw_null) {
            _exit(3);
        }

        for (size_t i = 0; i < n; ++i) {
            pool->Deallocate(kept[i]);
        }

        // Post-exhaustion small request and the free(NULL) path: a pointer or
        // nullptr, never a crash. _exit avoids atexit-time allocation.
        pool->Deallocate(pool->Allocate(64));
        pool->Deallocate(nullptr);
        _exit(0);
    }
} // namespace

TEST(MemoryPool, exhaustion_returns_nullptr_without_aborting) {
    // Manual fork (not EXPECT_EXIT): gtest death-test children are fragile
    // when the child also lowers RLIMIT_AS under a sanitizer - the runtime
    // OOMs during gtest's own post-fork setup. Forking directly and running
    // OomBody() (which _exits) avoids that entirely and is stable across
    // Debug, Release, ASan and TSan.
    const pid_t kid = fork();
    if (kid == 0) {
        OomBody();
        _exit(4);  // unreachable: OomBody never returns
    }
    ASSERT_TRUE(kid > 0);

    int status = 0;
    ASSERT_EQ(waitpid(kid, &status, 0), kid);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);  // 0 = found nullptr, freed, survived
}

TEST(MemoryPool, alignment_contract_holds_for_every_return) {
    using namespace mgkl;

    // Foundation: the ladder must only contain kAlignment multiples, and
    // kPageSize itself must be a multiple, or slot addressing breaks below.
    const SizeClassTable & table = SizeClasses();
    for (size_t c = 0; c < table.count; ++c) {
        EXPECT_EQ(table.sizes[c] % kAlignment, size_t(0));
    }
    EXPECT_EQ(kPageSize % kAlignment, size_t(0));

    Pool & pool = *(new Pool());

    const size_t probes[] = {1, 2, 3, 7, 8, 9, 63, 64, 1023, 1024, 1025,
                             4095, 4096, 100000, 262143, 262144,
                             262145, 300000, 1024 * 1024, (4u << 20) + 3};

    // Fresh spans: slots are computed as base + i * size.
    void * first[sizeof(probes) / sizeof(probes[0])];
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        first[i] = pool.Allocate(probes[i]);
        EXPECT_TRUE(first[i] != nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(first[i]) & (kAlignment - 1), uintptr_t(0));
    }

    // Freed-then-reallocated: pointers now come off intrusive free lists,
    // including the large path through the page cache.
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        pool.Deallocate(first[i]);
    }
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        void * p = pool.Allocate(probes[i]);
        EXPECT_TRUE(p != nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(p) & (kAlignment - 1), uintptr_t(0));
        pool.Deallocate(p);
    }
}

TEST(MemoryPool, stats_merge_across_threads) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    Pool & pool = *(new Pool());
    const size_t cls = SizeClasses().ClassOf(64);

    // Touch the pool on the calling thread first so its cache exists.
    pool.Deallocate(pool.Allocate(64));

    const int kThreads = 3;
    const int kOps = 100;
    std::vector<std::thread> ts;
    for (int k = 0; k < kThreads; ++k) {
        ts.push_back(std::thread([&pool, kOps] {
            for (int i = 0; i < kOps; ++i) {
                pool.Deallocate(pool.Allocate(64));
            }
        }));
    }
    for (size_t k = 0; k < ts.size(); ++k) {
        ts[k].join();
    }

    StatsSnapshot s;
    pool.SnapshotStats(s);
    // Pool-level and per-thread counters both reach the merged snapshot.
    EXPECT_EQ(static_cast<long long>(s.allocs[cls]), static_cast<long long>(1 + kThreads * kOps));
    EXPECT_EQ(static_cast<long long>(s.frees[cls]), static_cast<long long>(1 + kThreads * kOps));
    EXPECT_TRUE(s.refills[cls] >= 1);
    EXPECT_TRUE(s.spans_acquired >= 1);
    // Joined threads unregistered; their flushed caches leave no residue,
    // so cached holds only the main thread's refill batch (31 parked + 1
    // returned by the Deallocate).
    EXPECT_EQ(static_cast<long long>(s.cached[cls]), 32);
    EXPECT_EQ(static_cast<long long>(s.flushes[cls]), static_cast<long long>(kThreads));
#endif
}


TEST(MemoryPool, dump_stats_writes_parseable_file) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    void * p = MemoryPool::Allocate(64);
    MemoryPool::Deallocate(p);

    const char * path = "mempool-dump-test.txt";
    EXPECT_TRUE(MemoryPool::DumpStats(path));

    std::FILE * f = std::fopen(path, "r");
    EXPECT_TRUE(f != nullptr);

    char line[512];
    EXPECT_TRUE(std::fgets(line, sizeof(line), f) != nullptr);
    EXPECT_TRUE(std::strcmp(line, "mgkl-pool-stats 2\n") == 0);

    bool saw_class = false;
    bool saw_large = false;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "class ", 6) == 0) {
            saw_class = true;
            // The header line names every metric it writes: spot-check keys.
            EXPECT_TRUE(std::strstr(line, "allocs=") != nullptr);
            EXPECT_TRUE(std::strstr(line, "cached_peak=") != nullptr);
        }
        if (std::strncmp(line, "large ", 6) == 0) {
            saw_large = true;
        }
    }
    std::fclose(f);
    EXPECT_TRUE(saw_class);
    EXPECT_TRUE(saw_large);
    std::remove(path);
#endif
}

