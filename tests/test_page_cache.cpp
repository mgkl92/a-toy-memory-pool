#include "test_util.hpp"

#include "PageCache.hpp"

TEST(page_cache_release_drops_cached_free_pages) {
    using namespace mgkl;

    PageCache & cache = PageCache::getInstance();

    Span * span = cache.allocateSpan(8);
    CHECK(span != nullptr);

    cache.deallocateSpan(span);
    CHECK(cache.freeBytes() >= 8 * PAGE_SIZE);

    cache.releaseFreeSpans(0);
    CHECK_EQ(static_cast<long long>(cache.freeBytes()), 0);
}

TEST(page_cache_split_registers_remainder) {
    using namespace mgkl;

    PageCache & cache = PageCache::getInstance();

    Span * whole = cache.allocateSpan(8);
    CHECK(whole != nullptr);
    if (whole == nullptr) {
        return;
    }

    void * wholeBase = whole->base;
    cache.deallocateSpan(whole);

    Span * head = cache.allocateSpan(3);
    CHECK(head->base == wholeBase);

    cache.deallocateSpan(head);

    Span * merged = cache.allocateSpan(8);
    CHECK(merged->base == wholeBase);

    if (merged != nullptr) {
        cache.deallocateSpan(merged);
    }
}
