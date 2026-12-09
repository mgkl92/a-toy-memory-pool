#include "test_util.hpp"

#include "PageCache.hpp"

TEST(page_cache_split_registers_remainder) {
    using namespace mgkl;

    PageCache & cache = PageCache::getInstance();

    void * whole = cache.allocateSpan(8);
    CHECK(whole != nullptr);
    if (whole == nullptr) {
        return;
    }

    cache.deallocateSpan(whole, 8);

    void * head = cache.allocateSpan(3);
    CHECK(head == whole);

    cache.deallocateSpan(head, 3);

    void * merged = cache.allocateSpan(8);
    CHECK(merged == whole);

    if (merged != nullptr) {
        cache.deallocateSpan(merged, 8);
    }
}
