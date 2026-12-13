#include "test_util.hpp"

#include "MemoryPool.hpp"
#include "Pool.hpp"

#include <cstring>
#include <thread>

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
