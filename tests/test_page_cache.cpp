#include "test_util.hpp"

#include "MetadataSlab.hpp"
#include "PageCache.hpp"

TEST(metadata_slab_reuses_released_records) {
    using namespace mgkl;

    MetadataSlab slab(64);

    void * a = slab.acquire();
    void * b = slab.acquire();
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    CHECK(a != b);

    slab.release(b);
    void * c = slab.acquire();
    CHECK(c == b);

    void * d = slab.acquire();
    CHECK(d != nullptr);
    CHECK(d != a && d != b);
    CHECK_EQ(static_cast<long long>(slab.blocks()), 1);
}

TEST(page_cache_span_records_survive_release_cycles) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    for (int round = 0; round < 3; ++round) {
        Span * span = cache.allocateSpan(4);
        CHECK(span != nullptr);
        if (span == nullptr) {
            return;
        }
        cache.deallocateSpan(span);
        cache.releaseFreeSpans(0);
    }
}

TEST(page_cache_release_drops_cached_free_pages) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    Span * span = cache.allocateSpan(8);
    CHECK(span != nullptr);

    cache.deallocateSpan(span);
    CHECK(cache.freeBytes() >= 8 * PAGE_SIZE);

    cache.releaseFreeSpans(0);
    CHECK_EQ(static_cast<long long>(cache.freeBytes()), 0);
}

TEST(page_cache_split_registers_remainder) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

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
