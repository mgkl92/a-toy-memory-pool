#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <mutex>
#include <thread>

#include "detail/central_cache.h"
#include "detail/page_cache.h"

#define private public
#include "detail/thread_cache.h"
#undef private

namespace {

const size_t kFakeBlocks = 128;

alignas(8) unsigned char g_storage[kFakeBlocks * 64];
size_t g_refill_batch = 1;
size_t g_next_block = 0;
bool g_fail_refill = false;
size_t g_return_count = 0;
size_t g_return_actual = 0;

void * blockAt(size_t index) {
    return g_storage + index * 64;
}

size_t chainLength(void * head, size_t cap) {
    size_t count = 0;

    for (void * cur = head; cur != nullptr && count < cap;
         cur = *reinterpret_cast<void **>(cur)) {
        ++count;
    }

    return count;
}

} // namespace

namespace mgkl {

static PageMap g_map;
static PoolStats g_stats;
static PageCache g_pages(g_map, g_stats);

CentralCache::CentralCache(PageCache & pages, PoolStats & stats)
    : pages_(pages), pageMap_(pages.page_map()), stats_(stats) {
    for (size_t i = 0; i < kNumClasses; ++i) {
        locks_[i].clear();
    }
    spans_.fill(nullptr);
}

void * CentralCache::FetchRange(size_t, size_t * countOut) {
    if (g_fail_refill) {
        *countOut = 0;
        return nullptr;
    }

    const size_t batch = g_refill_batch;

    if (batch == 0 || g_next_block + batch > kFakeBlocks) {
        *countOut = 0;
        return nullptr;
    }

    for (size_t i = 0; i < batch; ++i) {
        void * next = i + 1 < batch ? blockAt(g_next_block + i + 1) : nullptr;
        *reinterpret_cast<void **>(blockAt(g_next_block + i)) = next;
    }

    void * head = blockAt(g_next_block);
    g_next_block += batch;
    *countOut = batch;
    return head;
}

void CentralCache::ReturnRange(void * head, void * tail, size_t count, size_t) {
    g_return_count = count;
    g_return_actual = 1;

    for (void * cur = head; cur != tail && g_return_actual < kFakeBlocks;
         cur = *reinterpret_cast<void **>(cur)) {
        ++g_return_actual;
    }

    *reinterpret_cast<void **>(tail) = nullptr;
}

void * CentralCache::allocateLarge(size_t) {
    if (g_fail_refill || g_next_block + 1 > kFakeBlocks) {
        return nullptr;
    }

    void * block = blockAt(g_next_block);
    *reinterpret_cast<void **>(block) = nullptr;
    ++g_next_block;
    return block;
}

void CentralCache::DeallocateLarge(void *) {
    ++g_return_count;
}

} // namespace mgkl

TEST(ThreadCache, thread_cache_failed_refill_keeps_the_count_at_zero) {
    using namespace mgkl;

    CentralCache central(g_pages, g_stats);
    ThreadCache cache(central, g_stats);

    void * first = cache.allocate(8);
    EXPECT_TRUE(first == blockAt(0));

    g_fail_refill = true;
    void * second = cache.allocate(8);
    g_fail_refill = false;

    EXPECT_TRUE(second == nullptr);
    EXPECT_EQ(static_cast<long long>(cache.cls_[0].size), 0);
}

TEST(ThreadCache, thread_cache_flushes_cached_objects_on_thread_exit) {
    using namespace mgkl;

    CentralCache central_host(g_pages, g_stats);

    g_refill_batch = 8;
    g_return_count = 0;
    g_return_actual = 0;

    std::thread worker([&central_host] {
        ThreadCache cache(central_host, g_stats);
        void * blocks[8];

        for (void *& block : blocks) {
            block = cache.allocate(8);
        }

        for (void * block : blocks) {
            cache.Deallocate(block, 8);
        }
    });

    worker.join();

    EXPECT_EQ(static_cast<long long>(g_return_count), 8);
    EXPECT_EQ(static_cast<long long>(g_return_actual), 8);

    g_refill_batch = 1;
}

TEST(ThreadCache, thread_cache_drain_keeps_and_returns_exact_counts) {
    using namespace mgkl;

    const size_t sizeClass = SizeClasses().ClassOf(2048);
    const size_t n = SizeClasses().ceiling[sizeClass] + 1;
    const size_t keep = (n / 4 > 1 ? n / 4 : 1);
    const size_t returned = n - keep;

    CentralCache central(g_pages, g_stats);
    ThreadCache cache(central, g_stats);
    g_refill_batch = n;
    g_return_count = 0;
    g_return_actual = 0;

    void * blocks[40];

    for (size_t i = 0; i < n; ++i) {
        blocks[i] = cache.allocate(2048);
        EXPECT_TRUE(blocks[i] != nullptr);
    }

    for (size_t i = 0; i < n; ++i) {
        cache.Deallocate(blocks[i], 2048);
    }

    EXPECT_EQ(static_cast<long long>(cache.cls_[sizeClass].size), static_cast<long long>(keep));
    EXPECT_EQ(static_cast<long long>(chainLength(cache.cls_[sizeClass].head, 100)),
             static_cast<long long>(keep));
    EXPECT_EQ(static_cast<long long>(g_return_count), static_cast<long long>(returned));
    EXPECT_EQ(static_cast<long long>(g_return_actual), static_cast<long long>(returned));

    g_refill_batch = 1;
}

TEST(ThreadCache, thread_cache_large_class_hoards_only_a_few_objects) {
    using namespace mgkl;

    const size_t sizeClass = SizeClasses().ClassOf(MAX_BYTES);
    const size_t n = SizeClasses().ceiling[sizeClass] + 1;

    CentralCache central(g_pages, g_stats);
    ThreadCache cache(central, g_stats);
    g_refill_batch = n + 1;
    g_return_count = 0;
    g_return_actual = 0;

    void * blocks[3];

    for (size_t i = 0; i < n; ++i) {
        blocks[i] = cache.allocate(MAX_BYTES);
        EXPECT_TRUE(blocks[i] != nullptr);
    }

    for (size_t i = 0; i < n; ++i) {
        cache.Deallocate(blocks[i], MAX_BYTES);
    }

    EXPECT_EQ(static_cast<long long>(g_return_count), 2);
    EXPECT_EQ(static_cast<long long>(g_return_actual), 2);
    EXPECT_EQ(static_cast<long long>(cache.cls_[sizeClass].size), 2);
    EXPECT_EQ(static_cast<long long>(chainLength(cache.cls_[sizeClass].head, 100)), 2);

    g_refill_batch = 1;
}
