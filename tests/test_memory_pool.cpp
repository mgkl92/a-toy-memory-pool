#include "test_util.hpp"

#include "MemoryPool.hpp"
#include "Pool.hpp"

#include <csignal>
#include <cstdint>
#include <cstring>
#include <thread>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(memory_pool_round_trip_across_sizes) {
    using namespace mgkl;

    const size_t sizes[] = {1, 8, 100, 1000, 4096, 100000, 300000, 1024 * 1024};

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        void * p = MemoryPool::Allocate(sizes[i]);
        CHECK(p != nullptr);
        if (p != nullptr) {
            std::memset(p, 0xAB, sizes[i]);
        }
        MemoryPool::Deallocate(p);
    }
}

TEST(memory_pool_reuses_the_same_slot) {
    using namespace mgkl;

    void * p = MemoryPool::Allocate(100);
    CHECK(p != nullptr);
    MemoryPool::Deallocate(p);

    void * q = MemoryPool::Allocate(100);
    CHECK(q == p);
    MemoryPool::Deallocate(q);
}

TEST(memory_pool_accepts_cross_thread_deallocation) {
    using namespace mgkl;

    PageCache & pages = DefaultPool().pages();
    const size_t before = pages.freeBytes();

    // Allocate exactly the whole object count of one class-8 span (4096
    // slots), so every object that ever leaves the span comes back: after
    // the worker drains its cache at thread exit, the span must be fully
    // free. Partial counts never satisfy this - the caller's cache keeps
    // the stragglers of the last batch.
    const size_t count = sizeClasses().slots(sizeClasses().classOf(8));
    void * objects[4096];

    for (size_t i = 0; i < count; ++i) {
        objects[i] = MemoryPool::Allocate(8);
        CHECK(objects[i] != nullptr);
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
    CHECK(pages.freeBytes() >= before + 8 * PAGE_SIZE);
}

TEST(pool_instances_are_independent) {
    using namespace mgkl;

    // Pools that have served thread-local caches must not be destroyed
    // (see the contract in Pool.hpp), so these intentionally leak.
    Pool & a = *(new Pool());
    Pool & b = *(new Pool());

    void * p = a.Allocate(1024 * 1024);
    CHECK(p != nullptr);
    a.Deallocate(p);

    CHECK(a.pages().freeBytes() >= 1024 * 1024);
    CHECK_EQ(static_cast<long long>(b.pages().freeBytes()), 0);

    void * q = b.Allocate(64);
    CHECK(q != nullptr);
    b.Deallocate(q);

    a.ReleaseFreeSpans(0);
    CHECK_EQ(static_cast<long long>(a.pages().freeBytes()), 0);
}

TEST(stats_snapshot_tracks_activity_exactly) {
    using namespace mgkl;

    Pool & pool = *(new Pool());
    StatsSnapshot s;

    // 40 alternating alloc/free of 64 B: the first alloc refills one batch
    // of 32 and the cache never drains afterwards (32 <= ceiling).
    for (int i = 0; i < 40; ++i) {
        void * p = pool.Allocate(64);
        CHECK(p != nullptr);
        pool.Deallocate(p);
    }

    const size_t cls64 = sizeClasses().classOf(64);
    pool.SnapshotStats(s);
    CHECK_EQ(static_cast<long long>(s.allocs[cls64]), 40);
    CHECK_EQ(static_cast<long long>(s.frees[cls64]), 40);
    CHECK_EQ(static_cast<long long>(s.refills[cls64]), 1);
    CHECK_EQ(static_cast<long long>(s.fetched[cls64]), 32);
    CHECK_EQ(static_cast<long long>(s.drains[cls64]), 0);
    CHECK_EQ(static_cast<long long>(s.cached[cls64]), 32);

    // MAX_BYTES class: ceiling is 2, every span holds one object. Three
    // allocs refill three spans; the third free crosses the ceiling, so one
    // drain keeps one object and returns two - freeing those two spans.
    const size_t clsMax = sizeClasses().classOf(MAX_BYTES);
    void * a = pool.Allocate(MAX_BYTES);
    void * b = pool.Allocate(MAX_BYTES);
    void * c = pool.Allocate(MAX_BYTES);
    pool.Deallocate(a);
    pool.Deallocate(b);
    pool.Deallocate(c);

    pool.SnapshotStats(s);
    CHECK_EQ(static_cast<long long>(s.refills[clsMax]), 3);
    CHECK_EQ(static_cast<long long>(s.fetched[clsMax]), 3);
    CHECK_EQ(static_cast<long long>(s.drains[clsMax]), 1);
    CHECK_EQ(static_cast<long long>(s.returned[clsMax]), 2);
    CHECK_EQ(static_cast<long long>(s.cached[clsMax]), 1);

    // One large object: counted as large, its span released on free.
    void * big = pool.Allocate(1024 * 1024);
    pool.Deallocate(big);

    pool.SnapshotStats(s);
    CHECK_EQ(static_cast<long long>(s.largeAllocs), 1);
    CHECK_EQ(static_cast<long long>(s.largeFrees), 1);
    CHECK_EQ(static_cast<long long>(s.spansAcquired), 5);
    CHECK_EQ(static_cast<long long>(s.spansReleased), 3);
    CHECK_EQ(static_cast<long long>(s.mmaps), 5);

    const size_t expectedFree = 2 * MAX_BYTES + 1024 * 1024;
    CHECK_EQ(static_cast<long long>(s.freeBytes), static_cast<long long>(expectedFree));

    pool.ReleaseFreeSpans(0);
    pool.SnapshotStats(s);
    // Adjacent released spans may coalesce, so only the byte total (and the
    // full drain) is deterministic; the mmap count could shrink.
    CHECK(s.unmmaps >= 1);
    CHECK_EQ(static_cast<long long>(s.unmappedBytes), static_cast<long long>(expectedFree));
    CHECK_EQ(static_cast<long long>(s.freeBytes), 0);
    CHECK(s.metadataBlocks >= 1);
}

TEST(memory_pool_release_returns_free_pages) {
    using namespace mgkl;

    PageCache & pages = DefaultPool().pages();

    void * p = MemoryPool::Allocate(1024 * 1024);
    MemoryPool::Deallocate(p);

    MemoryPool::ReleaseFreeMemory();
    CHECK_EQ(static_cast<long long>(pages.freeBytes()), 0);

    void * q = MemoryPool::Allocate(1024 * 1024);
    CHECK(q != nullptr);
    MemoryPool::Deallocate(q);
}

#if MEMPOOL_QUARANTINE
namespace {
    mgkl::Pool * g_dfPool = nullptr;
    void * g_dfP = nullptr;

    bool childAborts(void (*fn)()) {
        pid_t kid = fork();
        if (kid == 0) {
            fn();
            _exit(0);
        }
        int status = 0;
        waitpid(kid, &status, 0);
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }

    void dfImmediate() {
        g_dfPool->Deallocate(g_dfP);
        g_dfPool->Deallocate(g_dfP);
    }

    // Must mirror the quarantine's bucket function from ThreadCache.cpp:
    // the interleaved frees need to land in other buckets, or the eviction
    // of the watched entry is a coin flip and the death test goes flaky.
    size_t dfBucket(void * p) {
        uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
        x *= 0x9e3779b97f4a7c15ull;
        return static_cast<size_t>((x >> 59) & 31u);
    }

    void dfInterleaved() {
        void * filler[10];
        size_t n = 0;

        while (n < 10) {
            void * q = g_dfPool->Allocate(64);
            if (dfBucket(q) == dfBucket(g_dfP)) {
                g_dfPool->Deallocate(q);
                continue;
            }
            filler[n++] = q;
        }

        g_dfPool->Deallocate(g_dfP);
        for (size_t i = 0; i < n; ++i) {
            g_dfPool->Deallocate(filler[i]);
        }
        g_dfPool->Deallocate(g_dfP);
    }

    // free, reallocate (LIFO returns the very slot), free again: the second
    // free is legitimate and must not be mistaken for a double free.
    void dfLegitReuse() {
        g_dfPool->Deallocate(g_dfP);
        void * again = g_dfPool->Allocate(64);
        g_dfPool->Deallocate(again);
    }

    void dfLargeTwice() {
        g_dfPool->Deallocate(g_dfP);
        g_dfPool->Deallocate(g_dfP);
    }

    void dfLargeLegit() {
        g_dfPool->Deallocate(g_dfP);
        void * again = g_dfPool->Allocate(1024 * 1024);
        g_dfPool->Deallocate(again);
    }
} // namespace

TEST(quarantine_aborts_on_double_free) {
    using namespace mgkl;
    g_dfPool = new Pool();
    g_dfP = g_dfPool->Allocate(64);
    CHECK(g_dfP != nullptr);
    CHECK(childAborts(dfImmediate));
}

TEST(quarantine_aborts_on_interleaved_double_free) {
    using namespace mgkl;
    g_dfPool = new Pool();
    g_dfP = g_dfPool->Allocate(64);
    CHECK(childAborts(dfInterleaved));
}

TEST(quarantine_allows_free_after_reallocation) {
    using namespace mgkl;
    g_dfPool = new Pool();
    g_dfP = g_dfPool->Allocate(64);
    CHECK(!childAborts(dfLegitReuse));
}

TEST(quarantine_covers_large_objects) {
    using namespace mgkl;
    g_dfPool = new Pool();
    g_dfP = g_dfPool->Allocate(1024 * 1024);
    CHECK(g_dfP != nullptr);
    CHECK(childAborts(dfLargeTwice));

    g_dfPool = new Pool();
    g_dfP = g_dfPool->Allocate(1024 * 1024);
    g_dfPool->Deallocate(g_dfP);
    g_dfP = g_dfPool->Allocate(1024 * 1024);
    CHECK(!childAborts(dfLargeLegit));
}
#endif

namespace {
    mgkl::Pool * g_oomPool = nullptr;

    // Runs in a child whose address-space rlimit is smaller than the loop's
    // demand: Allocate must report failure as nullptr, and the frees after it
    // must not corrupt or abort. With sanitizers the inherited shadow map
    // makes every new mapping fail immediately, which is the same path.
    void oomChild() {
        struct rlimit rl;
        rl.rlim_cur = 192u * 1024u * 1024u;
        rl.rlim_max = rl.rlim_cur;

        if (setrlimit(RLIMIT_AS, &rl) != 0) {
            _exit(2);
        }

        void * kept[64];
        size_t n = 0;
        bool sawNull = false;

        for (int i = 0; i < 4096; ++i) {
            void * p = g_oomPool->Allocate(4 * 1024 * 1024);
            if (p == nullptr) {
                sawNull = true;
                break;
            }
            if (n < 64) {
                kept[n++] = p;
            }
        }

        if (!sawNull) {
            _exit(3);
        }

        for (size_t i = 0; i < n; ++i) {
            g_oomPool->Deallocate(kept[i]);
        }

        // Small request after exhaustion: still either a pointer or nullptr,
        // never a crash.
        g_oomPool->Deallocate(g_oomPool->Allocate(64));
        g_oomPool->Deallocate(nullptr);
        _exit(0);
    }
} // namespace

TEST(exhaustion_returns_nullptr_without_aborting) {
    using namespace mgkl;
    g_oomPool = new Pool();

    const pid_t kid = fork();
    if (kid == 0) {
        oomChild();
    }
    CHECK(kid > 0);

    int status = 0;
    waitpid(kid, &status, 0);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
}

TEST(alignment_contract_holds_for_every_return) {
    using namespace mgkl;

    // Foundation: the ladder must only contain ALIGNMENT multiples, and
    // PAGE_SIZE itself must be a multiple, or slot addressing breaks below.
    const SizeClassTable & table = sizeClasses();
    for (size_t c = 0; c < table.count; ++c) {
        CHECK_EQ(table.sizes[c] % ALIGNMENT, size_t(0));
    }
    CHECK_EQ(PAGE_SIZE % ALIGNMENT, size_t(0));

    Pool & pool = *(new Pool());

    const size_t probes[] = {1, 2, 3, 7, 8, 9, 63, 64, 1023, 1024, 1025,
                             4095, 4096, 100000, 262143, 262144,
                             262145, 300000, 1024 * 1024, (4u << 20) + 3};

    // Fresh spans: slots are computed as base + i * size.
    void * first[sizeof(probes) / sizeof(probes[0])];
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        first[i] = pool.Allocate(probes[i]);
        CHECK(first[i] != nullptr);
        CHECK_EQ(reinterpret_cast<uintptr_t>(first[i]) & (ALIGNMENT - 1), uintptr_t(0));
    }

    // Freed-then-reallocated: pointers now come off intrusive free lists,
    // including the large path through the page cache.
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        pool.Deallocate(first[i]);
    }
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        void * p = pool.Allocate(probes[i]);
        CHECK(p != nullptr);
        CHECK_EQ(reinterpret_cast<uintptr_t>(p) & (ALIGNMENT - 1), uintptr_t(0));
        pool.Deallocate(p);
    }
}

TEST(stats_merge_across_threads) {
    using namespace mgkl;

    Pool & pool = *(new Pool());
    const size_t cls = sizeClasses().classOf(64);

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
    CHECK_EQ(static_cast<long long>(s.allocs[cls]), static_cast<long long>(1 + kThreads * kOps));
    CHECK_EQ(static_cast<long long>(s.frees[cls]), static_cast<long long>(1 + kThreads * kOps));
    CHECK(s.refills[cls] >= 1);
    CHECK(s.spansAcquired >= 1);
    // Joined threads unregistered; their flushed caches leave no residue,
    // so cached holds only the main thread's refill batch (31 parked + 1
    // returned by the deallocate).
    CHECK_EQ(static_cast<long long>(s.cached[cls]), 32);
    CHECK_EQ(static_cast<long long>(s.flushes[cls]), static_cast<long long>(kThreads));
}

TEST(dump_stats_writes_parseable_file) {
    using namespace mgkl;

    void * p = MemoryPool::Allocate(64);
    MemoryPool::Deallocate(p);

    const char * path = "mempool-dump-test.txt";
    CHECK(MemoryPool::DumpStats(path));

    std::FILE * f = std::fopen(path, "r");
    CHECK(f != nullptr);

    char line[512];
    CHECK(std::fgets(line, sizeof(line), f) != nullptr);
    CHECK(std::strcmp(line, "mgkl-pool-stats 1\n") == 0);

    bool sawClass = false;
    bool sawLarge = false;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "class ", 6) == 0) {
            sawClass = true;
            // The header line names every metric it writes: spot-check keys.
            CHECK(std::strstr(line, "allocs=") != nullptr);
            CHECK(std::strstr(line, "cached_peak=") != nullptr);
        }
        if (std::strncmp(line, "large ", 6) == 0) {
            sawLarge = true;
        }
    }
    std::fclose(f);
    CHECK(sawClass);
    CHECK(sawLarge);
    std::remove(path);
}
