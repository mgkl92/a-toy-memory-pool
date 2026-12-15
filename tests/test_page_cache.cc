#include <gtest/gtest.h>

#include "base/metadata_slab.h"
#include "detail/page_cache.h"

TEST(PageCache, metadata_slab_reuses_released_records) {
    using namespace mgkl;

    MetadataSlab slab(64);

    void * a = slab.Acquire();
    void * b = slab.Acquire();
    EXPECT_TRUE(a != nullptr);
    EXPECT_TRUE(b != nullptr);
    EXPECT_TRUE(a != b);

    slab.Release(b);
    void * c = slab.Acquire();
    EXPECT_TRUE(c == b);

    void * d = slab.Acquire();
    EXPECT_TRUE(d != nullptr);
    EXPECT_TRUE(d != a && d != b);
    EXPECT_EQ(static_cast<long long>(slab.block_count()), 1);
}

TEST(PageCache, page_cache_span_records_survive_release_cycles) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    for (int round = 0; round < 3; ++round) {
        Span * span = cache.AllocateSpan(4);
        EXPECT_TRUE(span != nullptr);
        if (span == nullptr) {
            return;
        }
        cache.DeallocateSpan(span);
        cache.ReleaseFreeSpans(0);
    }
}

TEST(PageCache, page_cache_release_drops_cached_free_pages) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    Span * span = cache.AllocateSpan(8);
    EXPECT_TRUE(span != nullptr);

    cache.DeallocateSpan(span);
    EXPECT_TRUE(cache.free_bytes() >= 8 * kPageSize);

    cache.ReleaseFreeSpans(0);
    EXPECT_EQ(static_cast<long long>(cache.free_bytes()), 0);
}

TEST(PageCache, page_cache_split_registers_remainder) {
    using namespace mgkl;

    PageMap map;
    PoolStats stats;
    PageCache cache(map, stats);

    Span * whole = cache.AllocateSpan(8);
    EXPECT_TRUE(whole != nullptr);
    if (whole == nullptr) {
        return;
    }

    void * whole_base = whole->base;
    cache.DeallocateSpan(whole);

    Span * head = cache.AllocateSpan(3);
    EXPECT_TRUE(head->base == whole_base);

    cache.DeallocateSpan(head);

    Span * merged = cache.AllocateSpan(8);
    EXPECT_TRUE(merged->base == whole_base);

    if (merged != nullptr) {
        cache.DeallocateSpan(merged);
    }
}
