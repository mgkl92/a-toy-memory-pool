#include "test_util.hpp"

#include "CentralCache.hpp"
#include "PageCache.hpp"
#include "SizeClassTable.hpp"
#include "ThreadCache.hpp"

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

TEST(central_cache_reuses_a_span_after_a_partial_return) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t sizeClass = table.classOf(4088);
    const size_t slots = table.slots(sizeClass);
    const size_t half = slots / 2;

    CentralCache & central = CentralCache::getInstance();

    void * batch = central.fetchRange(sizeClass);
    CHECK(batch != nullptr);
    CHECK_EQ(static_cast<long long>(slots), 8);
    CHECK_EQ(static_cast<long long>(chainLength(batch, 16)), static_cast<long long>(slots));

    void * returned[8];
    returned[0] = batch;

    for (size_t i = 1; i < half; ++i) {
        returned[i] = *reinterpret_cast<void **>(returned[i - 1]);
    }

    *reinterpret_cast<void **>(returned[half - 1]) = nullptr;

    central.returnRange(batch, returned[half - 1], half, sizeClass);

    void * again = central.fetchRange(sizeClass);
    bool fromReturned = false;

    for (size_t i = 0; i < half; ++i) {
        if (again == returned[i]) {
            fromReturned = true;
        }
    }

    CHECK(fromReturned);
    CHECK_EQ(static_cast<long long>(chainLength(again, 16)), static_cast<long long>(half));
}

TEST(central_cache_returns_a_fully_free_large_span_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t sizeClass = table.classOf(33 * 1024);

    PageCache & pageCache = PageCache::getInstance();
    CentralCache & central = CentralCache::getInstance();

    const size_t before = pageCache.freeBytes();
    CHECK_EQ(static_cast<long long>(table.slots(sizeClass)), 1);

    void * a = central.fetchRange(sizeClass);
    CHECK(a != nullptr);

    central.returnRange(a, a, 1, sizeClass);

    CHECK(pageCache.freeBytes() >= before + table.pages[sizeClass] * PAGE_SIZE);
}

TEST(central_cache_returns_a_fully_free_small_span_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t class_a = table.classOf(4096);
    const size_t class_b = table.classOf(8192);

    CHECK(class_a != class_b);
    CHECK_EQ(static_cast<long long>(table.pages[class_a]),
             static_cast<long long>(table.pages[class_b]));

    CentralCache & central = CentralCache::getInstance();

    void * batch = central.fetchRange(class_a);
    CHECK(batch != nullptr);

    const size_t count = chainLength(batch, 16);
    CHECK_EQ(static_cast<long long>(count), static_cast<long long>(table.slots(class_a)));

    void * tail = batch;
    for (size_t i = 1; i < count; ++i) {
        tail = *reinterpret_cast<void **>(tail);
    }

    central.returnRange(batch, tail, count, class_a);

    void * got = central.fetchRange(class_b);
    CHECK(got == batch);
}

TEST(thread_cache_exit_returns_objects_to_the_page_cache) {
    using namespace mgkl;

    const SizeClassTable & table = sizeClasses();
    const size_t class_a = table.classOf(5176);
    const size_t class_b = table.classOf(5824);
    const size_t slots = table.slots(class_a);

    CHECK(class_a != class_b);
    CHECK_EQ(static_cast<long long>(table.pages[class_a]),
             static_cast<long long>(table.pages[class_b]));

    void * first = nullptr;

    std::thread worker([class_a, slots, &first] {
        const size_t size = sizeClasses().sizeOf(class_a);
        ThreadCache * cache = ThreadCache::getInstance();
        void * blocks[8];

        for (size_t i = 0; i < slots; ++i) {
            blocks[i] = cache->allocate(size);
        }

        first = blocks[0];

        for (size_t i = 0; i < slots; ++i) {
            cache->deallocate(blocks[i], size);
        }
    });

    worker.join();

    CHECK(first != nullptr);

    void * got = CentralCache::getInstance().fetchRange(class_b);
    CHECK(got == first);
}

TEST(thread_cache_large_objects_live_in_the_page_heap) {
    using namespace mgkl;

    ThreadCache & cache = *ThreadCache::getInstance();
    PageCache & pages = PageCache::getInstance();

    const size_t bytes = 1024 * 1024;
    const size_t before = pages.freeBytes();

    void * p = cache.allocate(bytes);
    CHECK(p != nullptr);
    CHECK_EQ(static_cast<long long>(reinterpret_cast<uintptr_t>(p) % PAGE_SIZE), 0);

    cache.deallocate(p, bytes);

    // If large objects went through malloc (old behaviour) the pool would
    // know nothing: freeBytes must grow by the whole span.
    const size_t freedBytes = pages.freeBytes();
    CHECK(freedBytes >= before + bytes);

    // And the next request of the same size must come from the pool cache:
    // same page-aligned base, and that span leaves the free list again.
    void * again = cache.allocate(bytes);
    CHECK(again == p);
    CHECK(pages.freeBytes() <= freedBytes - bytes);

    cache.deallocate(again, bytes);
}

TEST(central_cache_large_objects_round_trip_exact_pages) {
    using namespace mgkl;

    CentralCache & central = CentralCache::getInstance();
    PageCache & pages = PageCache::getInstance();

    const size_t small = 700 * 1024;
    const size_t big = 2 * 1024 * 1024;

    void * a = central.allocateLarge(small);
    void * b = central.allocateLarge(big);
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    CHECK(a != b);

    const size_t before = pages.freeBytes();
    central.deallocateLarge(a);
    central.deallocateLarge(b);

    const size_t expectedPages =
        ((small + PAGE_SIZE - 1) / PAGE_SIZE + (big + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;
    CHECK(pages.freeBytes() >= before + expectedPages);

    central.deallocateLarge(central.allocateLarge(big));
}

TEST(central_cache_refill_returns_a_batch) {
    using namespace mgkl;

    CentralCache & central = CentralCache::getInstance();

    void * first = central.fetchRange(0);
    CHECK(first != nullptr);
    CHECK_EQ(static_cast<long long>(chainLength(first, 100)),
             static_cast<long long>(sizeClasses().batch[0]));

    void * second = central.fetchRange(0);
    CHECK(second != nullptr);
    CHECK(second != first);
    CHECK_EQ(static_cast<long long>(chainLength(second, 100)),
             static_cast<long long>(sizeClasses().batch[0]));
}
