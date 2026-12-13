#include <gtest/gtest.h>

#include "Pool.hpp"

#include <thread>

namespace {

size_t chainLength(void * head, size_t cap) {
    size_t count = 0;

    for (void * cur = head; cur != nullptr && count < cap;
         cur = *reinterpret_cast<void **>(cur)) {
        ++count;
    }

    return count;
}

} // namespace

TEST(CentralCache, central_cache_reuses_a_span_after_a_partial_return) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t sizeClass = table.classOf(4088);
    const size_t slots = table.slots(sizeClass);
    const size_t half = slots / 2;

    Pool pool;
    CentralCache & central = pool.central();

    size_t fc1 = 0;
    void * batch = central.fetchRange(sizeClass, &fc1);
    EXPECT_TRUE(batch != nullptr);
    EXPECT_EQ(static_cast<long long>(slots), 8);
    EXPECT_EQ(static_cast<long long>(chainLength(batch, 16)), static_cast<long long>(slots));
    EXPECT_EQ(static_cast<long long>(fc1), static_cast<long long>(chainLength(batch, 16)));

    void * returned[8];
    returned[0] = batch;

    for (size_t i = 1; i < half; ++i) {
        returned[i] = *reinterpret_cast<void **>(returned[i - 1]);
    }

    *reinterpret_cast<void **>(returned[half - 1]) = nullptr;

    central.returnRange(batch, returned[half - 1], half, sizeClass);

    size_t fc2 = 0;
    void * again = central.fetchRange(sizeClass, &fc2);
    bool fromReturned = false;

    for (size_t i = 0; i < half; ++i) {
        if (again == returned[i]) {
            fromReturned = true;
        }
    }

    EXPECT_TRUE(fromReturned);
    EXPECT_EQ(static_cast<long long>(chainLength(again, 16)), static_cast<long long>(half));
}

TEST(CentralCache, central_cache_returns_a_fully_free_large_span_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t sizeClass = table.classOf(33 * 1024);

    Pool pool;
    PageCache & pageCache = pool.pages();
    CentralCache & central = pool.central();

    const size_t before = pageCache.freeBytes();
    EXPECT_EQ(static_cast<long long>(table.slots(sizeClass)), 1);

    size_t fc3 = 0;
    void * a = central.fetchRange(sizeClass, &fc3);
    EXPECT_TRUE(a != nullptr);

    central.returnRange(a, a, 1, sizeClass);

    EXPECT_TRUE(pageCache.freeBytes() >= before + table.pages[sizeClass] * PAGE_SIZE);
}

TEST(CentralCache, central_cache_returns_a_fully_free_small_span_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t class_a = table.classOf(4096);
    const size_t class_b = table.classOf(8192);

    EXPECT_TRUE(class_a != class_b);
    EXPECT_EQ(static_cast<long long>(table.pages[class_a]),
             static_cast<long long>(table.pages[class_b]));

    Pool pool;
    CentralCache & central = pool.central();

    size_t fc4 = 0;
    void * batch = central.fetchRange(class_a, &fc4);
    EXPECT_TRUE(batch != nullptr);

    const size_t count = chainLength(batch, 16);
    EXPECT_EQ(static_cast<long long>(count), static_cast<long long>(table.slots(class_a)));

    void * tail = batch;
    for (size_t i = 1; i < count; ++i) {
        tail = *reinterpret_cast<void **>(tail);
    }

    central.returnRange(batch, tail, count, class_a);

    size_t fc5 = 0;
    void * got = central.fetchRange(class_b, &fc5);
    EXPECT_TRUE(got == batch);
}

TEST(CentralCache, thread_cache_exit_returns_objects_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t class_a = table.classOf(5176);
    const size_t class_b = table.classOf(5824);
    const size_t slots = table.slots(class_a);

    EXPECT_TRUE(class_a != class_b);
    EXPECT_EQ(static_cast<long long>(table.pages[class_a]),
             static_cast<long long>(table.pages[class_b]));

    Pool pool;

    void * first = nullptr;

    std::thread worker([&pool, class_a, slots, &first] {
        const size_t size = sizeClasses().sizeOf(class_a);
        ThreadCache cache(pool.central(), pool.stats());
        void * blocks[8];

        for (size_t i = 0; i < slots; ++i) {
            blocks[i] = cache.allocate(size);
        }

        first = blocks[0];

        for (size_t i = 0; i < slots; ++i) {
            cache.deallocate(blocks[i], size);
        }
    });

    worker.join();

    EXPECT_TRUE(first != nullptr);

    size_t fc6 = 0;
    void * got = pool.central().fetchRange(class_b, &fc6);
    EXPECT_TRUE(got == first);
}

TEST(CentralCache, thread_cache_large_objects_live_in_the_page_heap) {
    using namespace mgkl;

    Pool pool;
    ThreadCache cache(pool.central(), pool.stats());
    PageCache & pages = pool.pages();

    const size_t bytes = 1024 * 1024;
    const size_t before = pages.freeBytes();

    void * p = cache.allocate(bytes);
    EXPECT_TRUE(p != nullptr);
    EXPECT_EQ(static_cast<long long>(reinterpret_cast<uintptr_t>(p) % PAGE_SIZE), 0);

    cache.deallocate(p, bytes);

    // If large objects went through malloc (old behaviour) the pool would
    // know nothing: freeBytes must grow by the whole span.
    const size_t freedBytes = pages.freeBytes();
    EXPECT_TRUE(freedBytes >= before + bytes);

    // And the next request of the same size must come from the pool cache:
    // same page-aligned base, and that span leaves the free list again.
    void * again = cache.allocate(bytes);
    EXPECT_TRUE(again == p);
    EXPECT_TRUE(pages.freeBytes() <= freedBytes - bytes);

    cache.deallocate(again, bytes);
}

TEST(CentralCache, central_cache_large_objects_round_trip_exact_pages) {
    using namespace mgkl;

    Pool pool;
    CentralCache & central = pool.central();
    PageCache & pages = pool.pages();

    const size_t small = 700 * 1024;
    const size_t big = 2 * 1024 * 1024;

    void * a = central.allocateLarge(small);
    void * b = central.allocateLarge(big);
    EXPECT_TRUE(a != nullptr);
    EXPECT_TRUE(b != nullptr);
    EXPECT_TRUE(a != b);

    const size_t before = pages.freeBytes();
    central.deallocateLarge(a);
    central.deallocateLarge(b);

    const size_t expectedPages =
        ((small + PAGE_SIZE - 1) / PAGE_SIZE + (big + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;
    EXPECT_TRUE(pages.freeBytes() >= before + expectedPages);

    central.deallocateLarge(central.allocateLarge(big));
}

TEST(CentralCache, central_cache_refill_returns_a_batch) {
    using namespace mgkl;

    Pool pool;
    CentralCache & central = pool.central();

    size_t fc7 = 0;
    void * first = central.fetchRange(0, &fc7);
    EXPECT_TRUE(first != nullptr);
    EXPECT_EQ(static_cast<long long>(chainLength(first, 100)),
             static_cast<long long>(sizeClasses().batch[0]));
    EXPECT_EQ(static_cast<long long>(fc7), static_cast<long long>(chainLength(first, 100)));

    size_t fc8 = 0;
    void * second = central.fetchRange(0, &fc8);
    EXPECT_TRUE(second != nullptr);
    EXPECT_TRUE(second != first);
    EXPECT_EQ(static_cast<long long>(chainLength(second, 100)),
             static_cast<long long>(sizeClasses().batch[0]));
}
