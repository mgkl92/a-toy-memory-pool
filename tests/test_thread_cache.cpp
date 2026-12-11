#include "test_util.hpp"

#include <array>
#include <cstddef>
#include <mutex>
#include <thread>

#include "CentralCache.hpp"

#define private public
#include "ThreadCache.hpp"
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

CentralCache::CentralCache() : pageMap_(nullptr) {
    for (size_t i = 0; i < FREE_LIST_SIZE; ++i) {
        locks_[i].clear();
    }
    spans_.fill(nullptr);
}

void * CentralCache::fetchRange(size_t) {
    if (g_fail_refill) {
        return nullptr;
    }

    const size_t batch = g_refill_batch;

    if (batch == 0 || g_next_block + batch > kFakeBlocks) {
        return nullptr;
    }

    for (size_t i = 0; i < batch; ++i) {
        void * next = i + 1 < batch ? blockAt(g_next_block + i + 1) : nullptr;
        *reinterpret_cast<void **>(blockAt(g_next_block + i)) = next;
    }

    void * head = blockAt(g_next_block);
    g_next_block += batch;
    return head;
}

void CentralCache::returnRange(void * head, void * tail, size_t count, size_t) {
    g_return_count = count;
    g_return_actual = 1;

    for (void * cur = head; cur != tail && g_return_actual < kFakeBlocks;
         cur = *reinterpret_cast<void **>(cur)) {
        ++g_return_actual;
    }

    *reinterpret_cast<void **>(tail) = nullptr;
}

} // namespace mgkl

TEST(thread_cache_failed_refill_keeps_the_count_at_zero) {
    using namespace mgkl;

    ThreadCache * cache = ThreadCache::getInstance();
    CHECK(cache != nullptr);

    void * first = cache->allocate(8);
    CHECK(first == blockAt(0));

    g_fail_refill = true;
    void * second = cache->allocate(8);
    g_fail_refill = false;

    CHECK(second == nullptr);
    CHECK_EQ(static_cast<long long>(cache->freeListSize_[0]), 0);
}

TEST(thread_cache_flushes_cached_objects_on_thread_exit) {
    using namespace mgkl;

    g_refill_batch = 8;
    g_return_count = 0;
    g_return_actual = 0;

    std::thread worker([] {
        ThreadCache * cache = ThreadCache::getInstance();
        void * blocks[8];

        for (void *& block : blocks) {
            block = cache->allocate(8);
        }

        for (void * block : blocks) {
            cache->deallocate(block, 8);
        }
    });

    worker.join();

    CHECK_EQ(static_cast<long long>(g_return_count), 8);
    CHECK_EQ(static_cast<long long>(g_return_actual), 8);

    g_refill_batch = 1;
}

TEST(thread_cache_drain_keeps_and_returns_exact_counts) {
    using namespace mgkl;

    ThreadCache * cache = ThreadCache::getInstance();
    g_refill_batch = 33;
    g_return_count = 0;
    g_return_actual = 0;

    void * blocks[33];

    for (void *& block : blocks) {
        block = cache->allocate(2048);
        CHECK(block != nullptr);
    }

    for (void * block : blocks) {
        cache->deallocate(block, 2048);
    }

    CHECK_EQ(static_cast<long long>(cache->freeListSize_[255]), 8);
    CHECK_EQ(static_cast<long long>(chainLength(cache->freeList_[255], 100)), 8);
    CHECK_EQ(static_cast<long long>(g_return_count), 25);
    CHECK_EQ(static_cast<long long>(g_return_actual), 25);

    g_refill_batch = 1;
}

TEST(thread_cache_large_class_hoards_only_a_few_objects) {
    using namespace mgkl;

    ThreadCache * cache = ThreadCache::getInstance();
    g_refill_batch = 4;
    g_return_count = 0;
    g_return_actual = 0;

    void * blocks[3];

    for (void *& block : blocks) {
        block = cache->allocate(262144);
        CHECK(block != nullptr);
    }

    for (void * block : blocks) {
        cache->deallocate(block, 262144);
    }

    CHECK_EQ(static_cast<long long>(cache->freeListSize_[32767]), 2);
    CHECK_EQ(static_cast<long long>(chainLength(cache->freeList_[32767], 100)), 2);
    CHECK_EQ(static_cast<long long>(g_return_count), 2);
    CHECK_EQ(static_cast<long long>(g_return_actual), 2);

    g_refill_batch = 1;
}
