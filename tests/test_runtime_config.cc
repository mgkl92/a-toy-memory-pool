#include <gtest/gtest.h>

#include "mgkl_mempool/memory_pool.h"
#include "memory_pool_internal.h"

#include "base/stats.h"
#include "config/adaptive_class_policy.h"
#include "config/runtime_class_config.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

std::string ConfigTestPath(const char * name) {
    return std::string("mempool-runtime-") +
           std::to_string(static_cast<long long>(getpid())) + "-" + name;
}

} // namespace

TEST(RuntimeClassConfig, inserts_class_and_keeps_old_spans_valid) {
    using namespace mgkl;

    MemoryPool::ReleaseFreeMemory();
    const size_t old_id = CurrentClassConfig().ClassOf(12000);
    void * old_object = MemoryPool::Allocate(12000);
    ASSERT_TRUE(old_object != nullptr);

#if MGKL_MEMPOOL_STATS
    StatsSnapshot before;
    SnapshotAllocatorStats(before);
#endif

    ASSERT_TRUE(RuntimeClassConfig::AddClassWithDerivedPolicy(12000));

    const ClassConfigRead config_read;
    const ClassConfigSnapshot & config = config_read.Snapshot();
    const size_t new_id = config.ClassOf(12000);
    EXPECT_NE(new_id, old_id);
    EXPECT_EQ(config.SizeOf(new_id), size_t(12000));
    EXPECT_EQ(config.SizeOf(old_id), SizeClasses().SizeOf(old_id));
    EXPECT_TRUE(config.ValidId(old_id));

    void * fresh[4];
    for (size_t i = 0; i < 4; ++i) {
        fresh[i] = MemoryPool::Allocate(12000);
        EXPECT_TRUE(fresh[i] != nullptr);
    }

#if MGKL_MEMPOOL_STATS
    StatsSnapshot mid;
    SnapshotAllocatorStats(mid);
    EXPECT_GE(mid.allocs[new_id] - before.allocs[new_id], uint64_t(4));
#endif

    for (size_t i = 0; i < 4; ++i) {
        MemoryPool::Deallocate(fresh[i]);
    }
    MemoryPool::Deallocate(old_object);

#if MGKL_MEMPOOL_STATS
    StatsSnapshot after;
    SnapshotAllocatorStats(after);
    EXPECT_GE(after.frees[new_id] - before.frees[new_id], uint64_t(4));
    EXPECT_GE(after.frees[old_id] - before.frees[old_id], uint64_t(1));
#endif
}

TEST(RuntimeClassConfig, policy_update_preserves_cached_objects) {
    using namespace mgkl;

    const size_t request = 24100;
    const size_t new_size = 24104;
    const size_t old_id = CurrentClassConfig().ClassOf(request);
    void * old_object = MemoryPool::Allocate(request);
    ASSERT_TRUE(old_object != nullptr);

    ASSERT_TRUE(RuntimeClassConfig::UpsertClass(new_size, 3, 5, 8));

    const ClassConfigRead config_read;
    const ClassConfigSnapshot & config = config_read.Snapshot();
    const size_t new_id = config.ClassOf(request);
    EXPECT_NE(new_id, old_id);
    EXPECT_EQ(config.SizeOf(new_id), new_size);
    EXPECT_EQ(config.Batch(new_id), uint8_t(3));
    EXPECT_EQ(config.Ceiling(new_id), uint16_t(5));
    EXPECT_EQ(config.Pages(new_id), uint16_t(8));
    EXPECT_EQ(config.Batch(old_id), SizeClasses().batch[old_id]);

    void * objects[6];
    for (size_t i = 0; i < 6; ++i) {
        objects[i] = MemoryPool::Allocate(request);
        EXPECT_TRUE(objects[i] != nullptr);
    }
    for (size_t i = 0; i < 6; ++i) {
        MemoryPool::Deallocate(objects[i]);
    }
    MemoryPool::Deallocate(old_object);

    ASSERT_TRUE(RuntimeClassConfig::RemoveClassBySize(new_size));
    EXPECT_NE(CurrentClassConfig().ClassOf(request), new_id);
    EXPECT_EQ(CurrentClassConfig().ClassOf(request), SizeClasses().ClassOf(request));

    void * fallback = MemoryPool::Allocate(request);
    EXPECT_TRUE(fallback != nullptr);
    MemoryPool::Deallocate(fallback);
}

TEST(RuntimeClassConfig, remove_by_size_and_by_id_are_safe) {
    using namespace mgkl;

    const size_t request = 40000;
    ASSERT_TRUE(RuntimeClassConfig::AddClassWithDerivedPolicy(request));
    const size_t new_id = CurrentClassConfig().ClassOf(request);
    EXPECT_EQ(CurrentClassConfig().SizeOf(new_id), request);

    void * p = MemoryPool::Allocate(request);
    ASSERT_TRUE(p != nullptr);

    EXPECT_TRUE(RuntimeClassConfig::RemoveClassById(new_id));
    EXPECT_NE(CurrentClassConfig().ClassOf(request), new_id);
    EXPECT_FALSE(RuntimeClassConfig::RemoveClassById(new_id));

    MemoryPool::Deallocate(p);
    void * q = MemoryPool::Allocate(request);
    EXPECT_TRUE(q != nullptr);
    MemoryPool::Deallocate(q);
}

TEST(RuntimeClassConfig, reconfiguration_is_safe_with_concurrent_traffic) {
    using namespace mgkl;

    std::atomic<bool> failed(false);
    std::atomic<bool> stop(false);
    const size_t sizes[] = {64, 12000, 24100, 45000};

    std::thread worker1([&] {
        for (size_t i = 0; i < 20000 && !stop.load(); ++i) {
            void * p = MemoryPool::Allocate(sizes[i % 4]);
            if (p == nullptr) {
                failed.store(true);
                return;
            }
            MemoryPool::Deallocate(p);
        }
    });
    std::thread worker2([&] {
        for (size_t i = 0; i < 20000 && !stop.load(); ++i) {
            void * p = MemoryPool::Allocate(sizes[(i + 2) % 4]);
            if (p == nullptr) {
                failed.store(true);
                return;
            }
            MemoryPool::Deallocate(p);
        }
    });

    for (int i = 0; i < 6; ++i) {
        EXPECT_TRUE(RuntimeClassConfig::UpsertClass(45000, 2, 4, 16));
    }
    stop.store(true);
    worker1.join();
    worker2.join();
    EXPECT_FALSE(failed.load());
}

TEST(RuntimeClassConfig, dump_includes_inserted_class) {
    using namespace mgkl;

    const size_t inserted_size = 50008;
    ASSERT_TRUE(RuntimeClassConfig::AddClassWithDerivedPolicy(inserted_size));
    void * p = MemoryPool::Allocate(inserted_size);
    ASSERT_TRUE(p != nullptr);
    MemoryPool::Deallocate(p);

    const std::string path = ConfigTestPath("dump.txt");
    ASSERT_TRUE(MemoryPool::DumpStats(path.c_str()));

    std::FILE * f = std::fopen(path.c_str(), "r");
    ASSERT_TRUE(f != nullptr);
    std::string contents;
    char line[1024];
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        contents += line;
    }
    std::fclose(f);
    std::remove(path.c_str());

    const std::string needle = "size=" + std::to_string(static_cast<unsigned long long>(inserted_size));
    EXPECT_TRUE(contents.find(needle) != std::string::npos);
}

TEST(AdaptiveClassPolicy, inserts_between_classes_and_removes_cold_dynamic_class) {
    using namespace mgkl;

    const size_t request = 24100;
    const size_t old_id = CurrentClassConfig().ClassOf(request);

    StatsSnapshot baseline = {};
    AdaptiveClassPolicy policy(baseline);

    StatsSnapshot hot = baseline;
    hot.allocs[old_id] = 1000;
    hot.requested_bytes[old_id] = 1000 * request;

    const AdaptivePolicyDecision inserted = policy.Observe(hot);
    ASSERT_EQ(inserted.action, kInsertClass);
    EXPECT_EQ(inserted.class_size, size_t(24104));
    EXPECT_EQ(inserted.class_id, CurrentClassConfig().ClassOf(request));
    EXPECT_NE(inserted.class_id, old_id);

    // Same traffic counters -> the new dynamic class sees zero allocations.
    const AdaptivePolicyDecision cold1 = policy.Observe(hot);
    EXPECT_EQ(cold1.action, kNoPolicyChange);

    const AdaptivePolicyDecision cold2 = policy.Observe(hot);
    ASSERT_EQ(cold2.action, kRemoveClass);
    EXPECT_EQ(cold2.class_id, inserted.class_id);
    EXPECT_EQ(CurrentClassConfig().ClassOf(request), old_id);
}

TEST(AdaptiveClassPolicy, requires_sample_floor_and_waste_threshold) {
    using namespace mgkl;

    StatsSnapshot baseline = {};
    const size_t old_id = CurrentClassConfig().ClassOf(24100);

    AdaptiveClassPolicy policy(baseline);
    StatsSnapshot sparse = baseline;
    sparse.allocs[old_id] = 100;
    sparse.requested_bytes[old_id] = 100 * 24100;
    EXPECT_EQ(policy.Observe(sparse).action, kNoPolicyChange);

    StatsSnapshot exact = sparse;
    const size_t cls64 = CurrentClassConfig().ClassOf(64);
    exact.allocs[cls64] += 1000;
    exact.requested_bytes[cls64] += 1000 * 64;
    EXPECT_EQ(policy.Observe(exact).action, kNoPolicyChange);
}

TEST(AdaptiveClassPolicy, reconfigures_under_concurrent_traffic) {
    using namespace mgkl;
#if !MGKL_MEMPOOL_STATS
    GTEST_SKIP() << "instrumentation compiled out";
#else

    StatsSnapshot baseline;
    SnapshotAllocatorStats(baseline);
    AdaptiveClassPolicy policy(baseline);

    std::atomic<bool> done(false);
    std::atomic<bool> failed(false);

    auto worker = [&done, &failed](size_t request) {
        for (int i = 0; i < 60000 && !done.load(); ++i) {
            void * p = MemoryPool::Allocate(request);
            if (p == nullptr) {
                failed.store(true);
                return;
            }
            MemoryPool::Deallocate(p);
        }
        done.store(true);
    };

    std::thread t1(worker, size_t(24100));
    std::thread t2(worker, size_t(24100));
    size_t changes = 0;

    while (!done.load()) {
        StatsSnapshot current;
        SnapshotAllocatorStats(current);
        const AdaptivePolicyDecision decision = policy.Observe(current);
        if (decision.action != kNoPolicyChange) {
            ++changes;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    t1.join();
    t2.join();
    EXPECT_FALSE(failed.load());
    EXPECT_TRUE(changes >= 1);
    // Concurrent counter snapshots are slightly approximate; the inserted class
    // only needs to be at least the request size and tighter than the default class.
    const size_t active_size =
        CurrentClassConfig().SizeOf(CurrentClassConfig().ClassOf(24100));
    EXPECT_GE(active_size, size_t(24100));
    EXPECT_LT(active_size, SizeClasses().SizeOf(SizeClasses().ClassOf(24100)));
#endif
}

TEST(RuntimeClassConfigLimits, reuses_snapshots_and_class_slots) {
    using namespace mgkl;

    const uint32_t start_generation = RuntimeClassConfig::Generation();
    for (int i = 0; i < 100; ++i) {
        ASSERT_TRUE(RuntimeClassConfig::UpsertClass(60008, 2, 4, 16));
    }

    EXPECT_EQ(RuntimeClassConfig::Generation(), start_generation + 100u);
    EXPECT_LE(RuntimeClassConfig::SnapshotCount(), size_t(2));
    EXPECT_GT(RuntimeClassConfig::RemainingSnapshots(), size_t(0));
    EXPECT_GT(RuntimeClassConfig::RemainingClassSlots(), size_t(0));

    const ClassConfigRead config_read;
    const ClassConfigSnapshot & config = config_read.Snapshot();
    const size_t active_id = config.ClassOf(60008);
    EXPECT_TRUE(config.ValidId(active_id));
    EXPECT_EQ(config.SizeOf(active_id), size_t(60008));
}

TEST(RuntimeClassConfigLimits, active_class_slots_exhaustion_fails_gracefully) {
    using namespace mgkl;

    while (RuntimeClassConfig::ActiveCount() < ClassConfigSnapshot::kMaxSlots) {
        const size_t count = RuntimeClassConfig::ActiveCount();
        bool added = false;
        for (size_t i = 1; i < count; ++i) {
            ClassInfo lo;
            ClassInfo hi;
            ASSERT_TRUE(RuntimeClassConfig::ActiveClassAt(i - 1, lo));
            ASSERT_TRUE(RuntimeClassConfig::ActiveClassAt(i, hi));
            if (hi.size > lo.size + kAlignment) {
                const size_t gap = hi.size - lo.size;
                const size_t target = lo.size + ((gap / 2) & ~static_cast<size_t>(kAlignment - 1));
                if (target > lo.size && target < hi.size && (target % kAlignment) == 0 &&
                    RuntimeClassConfig::AddClassWithDerivedPolicy(target)) {
                    added = true;
                    break;
                }
            }
        }
        if (!added) {
            break;
        }
    }

    // In a fresh process this reaches 128 active classes; in a shared test
    // process, earlier live spans can pin a few retired ids, so stop at
    // whichever comes first - either way no slot is available and upsert fails.
    EXPECT_GT(RuntimeClassConfig::ActiveCount(), size_t(76));
    EXPECT_EQ(RuntimeClassConfig::RemainingClassSlots(), size_t(0));
    EXPECT_FALSE(RuntimeClassConfig::UpsertClass(65528, 2, 4, 16));
}
