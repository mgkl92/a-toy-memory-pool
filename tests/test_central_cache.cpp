#include "test_util.hpp"

#include "CentralCache.hpp"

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
