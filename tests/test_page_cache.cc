#include <gtest/gtest.h>

#include "base/metadata_slab.h"
#include "page/page_cache.h"

TEST(PageCache, metadata_slab_reuses_released_records) {
    using namespace mgkl;

    MetadataSlab slab(64);

    void * a = slab.acquire();
    void * b = slab.acquire();
    EXPECT_TRUE(a != nullptr);
    EXPECT_TRUE(b != nullptr);
    EXPECT_TRUE(a != b);

    slab.release(b);
    void * c = slab.acquire();
    EXPECT_TRUE(c == b);

    void * d = slab.acquire();
    EXPECT_TRUE(d != nullptr);
    EXPECT_TRUE(d != a && d != b);
    EXPECT_EQ(static_cast<long long>(slab.blocks()), 1);
}

TEST(PageCache, page_cache_span_records_survive_release_cycles) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    for (int round = 0; round < 3; ++round) {
        Span * span = cache.allocateSpan(4);
        EXPECT_TRUE(span != nullptr);
        if (span == nullptr) {
            return;
        }
        cache.deallocateSpan(span);
        cache.releaseFreeSpans(0);
    }
}

TEST(PageCache, page_cache_release_drops_cached_free_pages) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    Span * span = cache.allocateSpan(8);
    EXPECT_TRUE(span != nullptr);

    cache.deallocateSpan(span);
    EXPECT_TRUE(cache.freeBytes() >= 8 * PAGE_SIZE);

    cache.releaseFreeSpans(0);
    EXPECT_EQ(static_cast<long long>(cache.freeBytes()), 0);
}

TEST(PageCache, page_cache_split_registers_remainder) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    Span * whole = cache.allocateSpan(8);
    EXPECT_TRUE(whole != nullptr);
    if (whole == nullptr) {
        return;
    }

    void * wholeBase = whole->base;
    cache.deallocateSpan(whole);

    Span * head = cache.allocateSpan(3);
    EXPECT_TRUE(head->base == wholeBase);

    cache.deallocateSpan(head);

    Span * merged = cache.allocateSpan(8);
    EXPECT_TRUE(merged->base == wholeBase);

    if (merged != nullptr) {
        cache.deallocateSpan(merged);
    }
}
