#include "test_util.hpp"

#include "CentralCache.hpp"

namespace {

alignas(8) unsigned char g_return_storage[4 * 64];

size_t chainLength(void * head, size_t cap) {
    size_t count = 0;

    for (void * cur = head; cur != nullptr && count < cap;
         cur = *reinterpret_cast<void **>(cur)) {
        ++count;
    }

    return count;
}

} // namespace

TEST(central_cache_return_range_links_the_whole_chain) {
    using namespace mgkl;

    for (size_t i = 0; i < 4; ++i) {
        void * next = i + 1 < 4 ? g_return_storage + (i + 1) * 64 : nullptr;
        *reinterpret_cast<void **>(g_return_storage + i * 64) = next;
    }

    void * head = g_return_storage;
    void * tail = g_return_storage + 3 * 64;

    CentralCache::getInstance().returnRange(head, tail, 4, 1);

    void * got = CentralCache::getInstance().fetchRange(1);
    CHECK(got == head);
    CHECK_EQ(static_cast<long long>(chainLength(got, 100)), 4);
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
