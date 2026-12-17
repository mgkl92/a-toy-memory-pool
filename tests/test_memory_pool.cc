#include <gtest/gtest.h>

#include "mgkl_mempool/memory_pool.h"

#include "base/common.h"
#include "config/size_class_table.h"

#include <cinttypes>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>

namespace {

struct DumpClass {
    int idx = -1;
    uint64_t size = 0, batch = 0, ceiling = 0, slots = 0;
    uint64_t allocs = 0, frees = 0, refills = 0, fetched = 0;
    uint64_t drains = 0, returned = 0, cached = 0, flushes = 0;
    uint64_t requested_bytes = 0, cached_peak = 0;
};

struct DumpData {
    uint64_t large_allocs = 0, large_requested_bytes = 0, large_frees = 0;
    uint64_t spans_acquired = 0, spans_released = 0;
    uint64_t mmaps = 0, unmmaps = 0, unmapped_bytes = 0, free_bytes = 0, metadata_blocks = 0;
    std::vector<DumpClass> classes;
};

uint64_t ParseU64(const char * kv) {
    return std::strtoull(kv, nullptr, 10);
}

bool ReadDumpFile(const char * path, DumpData & out) {
    std::FILE * f = std::fopen(path, "r");
    if (f == nullptr) {
        return false;
    }

    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "class ", 6) == 0) {
            DumpClass r;
            if (std::sscanf(line,
                            "class %d size=%" SCNu64 " batch=%" SCNu64
                            " ceiling=%" SCNu64 " slots=%" SCNu64
                            " allocs=%" SCNu64 " frees=%" SCNu64
                            " refills=%" SCNu64 " fetched=%" SCNu64
                            " drains=%" SCNu64 " returned=%" SCNu64
                            " cached=%" SCNu64 " flushes=%" SCNu64
                            " requested_bytes=%" SCNu64 " cached_peak=%" SCNu64,
                            &r.idx, &r.size, &r.batch, &r.ceiling, &r.slots,
                            &r.allocs, &r.frees, &r.refills, &r.fetched,
                            &r.drains, &r.returned, &r.cached, &r.flushes,
                            &r.requested_bytes, &r.cached_peak) != 15) {
                std::fclose(f);
                return false;
            }
            out.classes.push_back(r);
        } else if (std::strncmp(line, "large ", 6) == 0) {
            const char * t = line + 6;
            if (const char * q = std::strstr(t, "allocs=")) {
                out.large_allocs = ParseU64(q + 7);
            }
            if (const char * q = std::strstr(t, "requested_bytes=")) {
                out.large_requested_bytes = ParseU64(q + 16);
            }
            if (const char * q = std::strstr(t, "frees=")) {
                out.large_frees = ParseU64(q + 6);
            }
        } else if (std::strncmp(line, "spans ", 6) == 0) {
            const char * t = line + 6;
            if (const char * q = std::strstr(t, "acquired=")) {
                out.spans_acquired = ParseU64(q + 9);
            }
            if (const char * q = std::strstr(t, "released=")) {
                out.spans_released = ParseU64(q + 9);
            }
        } else if (std::strncmp(line, "pages ", 6) == 0) {
            const char * t = line + 6;
            if (const char * q = std::strstr(t, "mmap=")) {
                out.mmaps = ParseU64(q + 5);
            }
            if (const char * q = std::strstr(t, "munmap=")) {
                out.unmmaps = ParseU64(q + 7);
            }
            if (const char * q = std::strstr(t, "unmapped_bytes=")) {
                out.unmapped_bytes = ParseU64(q + 15);
            }
            if (const char * q = std::strstr(t, "free_bytes=")) {
                out.free_bytes = ParseU64(q + 11);
            }
            if (const char * q = std::strstr(t, "metadata_blocks=")) {
                out.metadata_blocks = ParseU64(q + 16);
            }
        }
    }

    std::fclose(f);
    return true;
}

std::string TempPath(const char * name) {
    return std::string("mempool-") + std::to_string(static_cast<long long>(getpid())) + "-" + name;
}

bool DumpStatsTo(const std::string & path, DumpData & out) {
    if (!mgkl::MemoryPool::DumpStats(path.c_str())) {
        return false;
    }
    bool ok = ReadDumpFile(path.c_str(), out);
    std::remove(path.c_str());
    return ok;
}

const DumpClass & MustClass(const DumpData & d, size_t idx) {
    static const DumpClass kEmpty;
    for (size_t i = 0; i < d.classes.size(); ++i) {
        if (d.classes[i].idx == static_cast<int>(idx)) {
            return d.classes[i];
        }
    }
    return kEmpty;
}

struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool ready = false;
    bool release = false;

    void SignalReady() {
        std::lock_guard<std::mutex> lock(mutex);
        ready = true;
        cv.notify_all();
    }

    void WaitReady() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return ready; });
    }

    void WaitRelease() {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return release; });
    }

    void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        cv.notify_all();
    }
};

} // namespace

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

    MemoryPool::ReleaseFreeMemory();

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
    const std::string path = TempPath("cross-thread.txt");
    DumpData after;
    EXPECT_TRUE(DumpStatsTo(path, after));
    EXPECT_TRUE(after.free_bytes >= 8 * kPageSize);
}

TEST(MemoryPool, stats_snapshot_tracks_activity_exactly) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    // Clear page-cache state from earlier tests and capture baseline counters.
    MemoryPool::ReleaseFreeMemory();
    const std::string path = TempPath("stats-exact.txt");
    DumpData base;
    ASSERT_TRUE(DumpStatsTo(path, base));

    const size_t cls64 = SizeClasses().ClassOf(64);
    const size_t cls_max = SizeClasses().ClassOf(kMaxBytes);
    Gate gate;

    // Run on a fresh thread so its ThreadCache starts empty, and keep it alive
    // until all counters have been inspected.
    std::thread worker([&gate] {
        // 40 alternating alloc/free of 64 B: first alloc refills one batch of 32.
        for (int i = 0; i < 40; ++i) {
            void * p = MemoryPool::Allocate(64);
            MemoryPool::Deallocate(p);
        }

        // kMaxBytes class: ceiling is 2, each span holds one object.
        void * a = MemoryPool::Allocate(kMaxBytes);
        void * b = MemoryPool::Allocate(kMaxBytes);
        void * c = MemoryPool::Allocate(kMaxBytes);
        MemoryPool::Deallocate(a);
        MemoryPool::Deallocate(b);
        MemoryPool::Deallocate(c);

        // One large object: counted as large, its span released on free.
        void * big = MemoryPool::Allocate(1024 * 1024);
        MemoryPool::Deallocate(big);

        gate.SignalReady();
        gate.WaitRelease();
    });
    gate.WaitReady();

    DumpData mid;
    EXPECT_TRUE(DumpStatsTo(path, mid));

    const DumpClass & b64 = MustClass(base, cls64);
    const DumpClass & m64 = MustClass(mid, cls64);
    EXPECT_EQ(m64.allocs - b64.allocs, uint64_t(40));
    EXPECT_EQ(m64.frees - b64.frees, uint64_t(40));
    EXPECT_EQ(m64.refills - b64.refills, uint64_t(1));
    EXPECT_EQ(m64.fetched - b64.fetched, uint64_t(32));
    EXPECT_EQ(m64.drains - b64.drains, uint64_t(0));
    EXPECT_EQ(m64.cached - b64.cached, uint64_t(32));

    const DumpClass & bm = MustClass(base, cls_max);
    const DumpClass & mm = MustClass(mid, cls_max);
    EXPECT_EQ(mm.refills - bm.refills, uint64_t(3));
    EXPECT_EQ(mm.fetched - bm.fetched, uint64_t(3));
    EXPECT_EQ(mm.drains - bm.drains, uint64_t(1));
    EXPECT_EQ(mm.returned - bm.returned, uint64_t(2));
    EXPECT_EQ(mm.cached - bm.cached, uint64_t(1));

    EXPECT_EQ(mid.large_allocs - base.large_allocs, uint64_t(1));
    EXPECT_EQ(mid.large_frees - base.large_frees, uint64_t(1));
    EXPECT_EQ(mid.spans_acquired - base.spans_acquired, uint64_t(5));
    EXPECT_EQ(mid.spans_released - base.spans_released, uint64_t(3));
    EXPECT_EQ(mid.mmaps - base.mmaps, uint64_t(5));

    const uint64_t expected_free = 2 * kMaxBytes + 1024 * 1024;
    EXPECT_EQ(mid.free_bytes - base.free_bytes, expected_free);

    MemoryPool::ReleaseFreeMemory();
    DumpData done;
    EXPECT_TRUE(DumpStatsTo(path, done));
    // Adjacent released spans may coalesce, so only the byte total (and the
    // full drain) is deterministic; the mmap count could shrink.
    EXPECT_TRUE(done.unmmaps >= mid.unmmaps + 1);
    EXPECT_EQ(done.unmapped_bytes - mid.unmapped_bytes, expected_free);
    EXPECT_EQ(done.free_bytes, uint64_t(0));
    EXPECT_TRUE(done.metadata_blocks >= 1);

    gate.Release();
    worker.join();
#endif
}

TEST(MemoryPool, memory_pool_release_returns_free_pages) {
    using namespace mgkl;

    void * p = MemoryPool::Allocate(1024 * 1024);
    EXPECT_TRUE(p != nullptr);
    MemoryPool::Deallocate(p);

    MemoryPool::ReleaseFreeMemory();
    const std::string path = TempPath("release.txt");
    DumpData d;
    EXPECT_TRUE(DumpStatsTo(path, d));
    EXPECT_EQ(d.free_bytes, uint64_t(0));

    void * q = MemoryPool::Allocate(1024 * 1024);
    EXPECT_TRUE(q != nullptr);
    MemoryPool::Deallocate(q);
}

namespace {
    // Mirrors the quarantine bucket function in detail/thread_cache.h: interleaved double-free frees must land in other buckets or eviction makes the death test a coin flip.
    size_t DfBucket(void * p) {
        uintptr_t x = reinterpret_cast<uintptr_t>(p) >> 3;
        x *= 0x9e3779b97f4a7c15ull;
        return static_cast<size_t>((x >> 59) & 31u);
    }

    // Each body runs in a death-test child; a double free must abort the child.
    void DoubleFreeImmediate() {
        void * p = mgkl::MemoryPool::Allocate(64);
        mgkl::MemoryPool::Deallocate(p);
        mgkl::MemoryPool::Deallocate(p);
        std::exit(1);  // must not reach: the second Deallocate must abort
    }

    void DoubleFreeInterleaved() {
        void * target = mgkl::MemoryPool::Allocate(64);
        void * filler[10];
        size_t n = 0;
        while (n < 10) {
            void * q = mgkl::MemoryPool::Allocate(64);
            if (DfBucket(q) == DfBucket(target)) {
                mgkl::MemoryPool::Deallocate(q);
                continue;
            }
            filler[n++] = q;
        }
        mgkl::MemoryPool::Deallocate(target);
        for (size_t i = 0; i < n; ++i) {
            mgkl::MemoryPool::Deallocate(filler[i]);
        }
        mgkl::MemoryPool::Deallocate(target);
        std::exit(1);
    }

    void LegitReuse() {
        void * p = mgkl::MemoryPool::Allocate(64);
        mgkl::MemoryPool::Deallocate(p);
        mgkl::MemoryPool::Deallocate(mgkl::MemoryPool::Allocate(64));  // LIFO returns the same slot
        std::exit(0);
    }

    void DoubleFreeLarge() {
        void * p = mgkl::MemoryPool::Allocate(1024 * 1024);
        mgkl::MemoryPool::Deallocate(p);
        mgkl::MemoryPool::Deallocate(p);
        std::exit(1);
    }

    void LegitReuseLarge() {
        void * p = mgkl::MemoryPool::Allocate(1024 * 1024);
        mgkl::MemoryPool::Deallocate(p);
        mgkl::MemoryPool::Deallocate(mgkl::MemoryPool::Allocate(1024 * 1024));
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
        // Warm the allocator BEFORE lowering the limit. Under a sanitizer the
        // very first tracked allocation can make the runtime grow its own
        // bookkeeping vectors; doing that after RLIMIT_AS is clamped makes
        // AddressSanitizer itself die with "out of memory", which is the test
        // failing for the wrong reason.
        for (int i = 0; i < 8; ++i) {
            mgkl::MemoryPool::Deallocate(mgkl::MemoryPool::Allocate(64));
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
            void * p = mgkl::MemoryPool::Allocate(4 * 1024 * 1024);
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
            mgkl::MemoryPool::Deallocate(kept[i]);
        }

        // Post-exhaustion small request and the free(NULL) path: a pointer or
        // nullptr, never a crash. _exit avoids atexit-time allocation.
        mgkl::MemoryPool::Deallocate(mgkl::MemoryPool::Allocate(64));
        mgkl::MemoryPool::Deallocate(nullptr);
        _exit(0);
    }
} // namespace

TEST(MemoryPool, exhaustion_returns_nullptr_without_aborting) {
#if defined(__SANITIZE_THREAD__)
    GTEST_SKIP() << "TSan runtime reserves address space that conflicts with RLIMIT_AS";
#else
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
#endif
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

    const size_t probes[] = {1, 2, 3, 7, 8, 9, 63, 64, 1023, 1024, 1025,
                             4095, 4096, 100000, 262143, 262144,
                             262145, 300000, 1024 * 1024, (4u << 20) + 3};

    // Fresh spans: slots are computed as base + i * size.
    void * first[sizeof(probes) / sizeof(probes[0])];
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        first[i] = MemoryPool::Allocate(probes[i]);
        EXPECT_TRUE(first[i] != nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(first[i]) & (kAlignment - 1), uintptr_t(0));
    }

    // Freed-then-reallocated: pointers now come off intrusive free lists,
    // including the large path through the page cache.
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        MemoryPool::Deallocate(first[i]);
    }
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        void * p = MemoryPool::Allocate(probes[i]);
        EXPECT_TRUE(p != nullptr);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(p) & (kAlignment - 1), uintptr_t(0));
        MemoryPool::Deallocate(p);
    }
}

TEST(MemoryPool, stats_merge_across_threads) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    MemoryPool::ReleaseFreeMemory();
    const std::string path = TempPath("stats-merge.txt");
    DumpData base;
    ASSERT_TRUE(DumpStatsTo(path, base));

    const size_t cls = SizeClasses().ClassOf(64);
    Gate gate;

    // Keep one fresh thread alive so its cached batch is visible in the dump.
    std::thread keeper([&gate] {
        MemoryPool::Deallocate(MemoryPool::Allocate(64));
        void * big = MemoryPool::Allocate(1024 * 1024);
        MemoryPool::Deallocate(big);
        gate.SignalReady();
        gate.WaitRelease();
    });
    gate.WaitReady();

    const int kThreads = 3;
    const int kOps = 100;
    std::vector<std::thread> ts;
    for (int k = 0; k < kThreads; ++k) {
        ts.push_back(std::thread([kOps] {
            for (int i = 0; i < kOps; ++i) {
                MemoryPool::Deallocate(MemoryPool::Allocate(64));
            }
        }));
    }
    for (size_t k = 0; k < ts.size(); ++k) {
        ts[k].join();
    }

    DumpData after;
    EXPECT_TRUE(DumpStatsTo(path, after));
    const DumpClass & b64 = MustClass(base, cls);
    const DumpClass & a64 = MustClass(after, cls);
    // Allocator-wide and per-thread counters both reach the merged snapshot.
    EXPECT_EQ(a64.allocs - b64.allocs, uint64_t(1 + kThreads * kOps));
    EXPECT_EQ(a64.frees - b64.frees, uint64_t(1 + kThreads * kOps));
    EXPECT_TRUE(a64.refills - b64.refills >= 1u);
    EXPECT_EQ(after.large_allocs - base.large_allocs, uint64_t(1));
    EXPECT_EQ(after.large_frees - base.large_frees, uint64_t(1));
    // Joined threads unregistered; their flushed caches leave no residue,
    // so cached holds only the keeper thread's refill batch.
    EXPECT_EQ(a64.cached - b64.cached, uint64_t(32));
    EXPECT_EQ(a64.flushes - b64.flushes, uint64_t(kThreads));

    gate.Release();
    keeper.join();
#endif
}

TEST(MemoryPool, dump_stats_writes_parseable_file) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    void * p = MemoryPool::Allocate(64);
    MemoryPool::Deallocate(p);

    const std::string path = TempPath("dump-test.txt");
    EXPECT_TRUE(MemoryPool::DumpStats(path.c_str()));

    std::FILE * f = std::fopen(path.c_str(), "r");
    EXPECT_TRUE(f != nullptr);

    char line[512];
    if (f != nullptr) {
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
    }
    std::remove(path.c_str());
#endif
}

TEST(MemoryPool, reallocate_preserves_contents_and_reuses_capacity) {
    using namespace mgkl;

    void * p = MemoryPool::Allocate(100);
    ASSERT_TRUE(p != nullptr);
    std::memset(p, 0x5A, 100);

    void * grown = MemoryPool::Reallocate(p, 5000);
    ASSERT_TRUE(grown != nullptr);
    for (size_t i = 0; i < 100; ++i) {
        EXPECT_EQ(static_cast<unsigned char *>(grown)[i], 0x5A);
    }
    MemoryPool::Deallocate(grown);

    char * large = static_cast<char *>(MemoryPool::Allocate(300000));
    ASSERT_TRUE(large != nullptr);
    for (size_t i = 0; i < 300000; ++i) {
        large[i] = static_cast<char>(i & 0xFF);
    }

    char * larger = static_cast<char *>(MemoryPool::Reallocate(large, 400000));
    ASSERT_TRUE(larger != nullptr);
    for (size_t i = 0; i < 300000; ++i) {
        ASSERT_EQ(larger[i], static_cast<char>(i & 0xFF));
    }

    char * shrunk = static_cast<char *>(MemoryPool::Reallocate(larger, 100));
    EXPECT_EQ(shrunk, larger);
    for (size_t i = 0; i < 100; ++i) {
        EXPECT_EQ(shrunk[i], static_cast<char>(i & 0xFF));
    }
    MemoryPool::Deallocate(shrunk);

    void * from_null = MemoryPool::Reallocate(nullptr, 64);
    EXPECT_TRUE(from_null != nullptr);
    void * minimal = MemoryPool::Reallocate(from_null, 0);
    EXPECT_TRUE(minimal != nullptr);
    MemoryPool::Deallocate(minimal);
}

TEST(MemoryPool, aligned_allocations_honor_alignment_and_free_normally) {
    using namespace mgkl;

    const size_t alignments[] = {1, 8, 16, 64, 4096, 65536, 1024 * 1024};
    const size_t sizes[] = {1, 13, 4096, 100000};

    for (size_t a = 0; a < sizeof(alignments) / sizeof(alignments[0]); ++a) {
        for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
            void * p = MemoryPool::AllocateAligned(sizes[s], alignments[a]);
            ASSERT_TRUE(p != nullptr);
            EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % alignments[a], uintptr_t(0));
            std::memset(p, 0xA5, sizes[s]);
            MemoryPool::Deallocate(p);
        }
    }

    EXPECT_EQ(MemoryPool::AllocateAligned(64, 0), nullptr);
    EXPECT_EQ(MemoryPool::AllocateAligned(64, 3), nullptr);
    EXPECT_EQ(MemoryPool::AllocateAligned(64, 24), nullptr);
}
