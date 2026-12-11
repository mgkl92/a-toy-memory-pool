#include "test_util.hpp"

#include "CentralCache.hpp"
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

    const size_t index = SizeClass::getIndex(4088);

    CentralCache & central = CentralCache::getInstance();

    void * batch = central.fetchRange(index);
    CHECK(batch != nullptr);

    const size_t total = chainLength(batch, 16);
    CHECK_EQ(static_cast<long long>(total), 8);

    void * returned[4];
    returned[0] = batch;

    for (size_t i = 1; i < 4; ++i) {
        returned[i] = *reinterpret_cast<void **>(returned[i - 1]);
    }

    *reinterpret_cast<void **>(returned[3]) = nullptr;

    central.returnRange(batch, returned[3], 4, index);

    void * again = central.fetchRange(index);
    bool fromReturned = false;

    for (size_t i = 0; i < 4; ++i) {
        if (again == returned[i]) {
            fromReturned = true;
        }
    }

    CHECK(fromReturned);
    CHECK_EQ(static_cast<long long>(chainLength(again, 16)), 4);
}

TEST(central_cache_returns_a_fully_free_large_span_to_the_page_cache) {
    using namespace mgkl;

    const size_t index_a = SizeClass::getIndex(33 * 1024);
    const size_t index_b = SizeClass::getIndex(36 * 1024);

    CentralCache & central = CentralCache::getInstance();

    void * a = central.fetchRange(index_a);
    CHECK(a != nullptr);

    central.returnRange(a, a, 1, index_a);

    void * b = central.fetchRange(index_b);
    CHECK(b == a);
}

TEST(central_cache_returns_a_fully_free_small_span_to_the_page_cache) {
    using namespace mgkl;

    const size_t index_a = SizeClass::getIndex(4096);
    const size_t index_b = SizeClass::getIndex(4104);

    CentralCache & central = CentralCache::getInstance();

    void * batch = central.fetchRange(index_a);
    CHECK(batch != nullptr);

    const size_t count = chainLength(batch, 16);
    CHECK_EQ(static_cast<long long>(count), 8);

    void * tail = batch;
    for (size_t i = 1; i < count; ++i) {
        tail = *reinterpret_cast<void **>(tail);
    }

    central.returnRange(batch, tail, count, index_a);

    void * got = central.fetchRange(index_b);
    CHECK(got == batch);
}

TEST(thread_cache_exit_returns_objects_to_the_page_cache) {
    using namespace mgkl;

    const size_t index_b = SizeClass::getIndex(8200);
    void * first = nullptr;

    std::thread worker([&first] {
        ThreadCache * cache = ThreadCache::getInstance();
        void * blocks[4];

        for (void *& block : blocks) {
            block = cache->allocate(8192);
        }

        first = blocks[0];

        for (void * block : blocks) {
            cache->deallocate(block, 8192);
        }
    });

    worker.join();

    CHECK(first != nullptr);

    void * got = CentralCache::getInstance().fetchRange(index_b);
    CHECK(got == first);
}

TEST(central_cache_refill_returns_a_batch) {
    using namespace mgkl;

    CentralCache & central = CentralCache::getInstance();

    void * first = central.fetchRange(0);
    CHECK(first != nullptr);
    CHECK_EQ(static_cast<long long>(chainLength(first, 100)), 32);

    void * second = central.fetchRange(0);
    CHECK(second != nullptr);
    CHECK(second != first);
    CHECK_EQ(static_cast<long long>(chainLength(second, 100)), 32);
}
