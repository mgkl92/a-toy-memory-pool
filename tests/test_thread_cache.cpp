#include "test_util.hpp"

#include <array>
#include <cstddef>
#include <mutex>

#include "CentralCache.hpp"

#define private public
#include "ThreadCache.hpp"
#undef private

namespace {

const size_t kFakeBlocks = 128;

alignas(8) unsigned char g_storage[kFakeBlocks * 64];
size_t g_refill_batch = 1;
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

    const size_t batch = g_refill_batch > kFakeBlocks ? kFakeBlocks : g_refill_batch;

    for (size_t i = 0; i < batch; ++i) {
        void * next = i + 1 < batch ? blockAt(i + 1) : nullptr;
        *reinterpret_cast<void **>(blockAt(i)) = next;
    }

    return blockAt(0);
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

TEST(thread_cache_drain_keeps_and_returns_exact_counts) {
    using namespace mgkl;

    ThreadCache * cache = ThreadCache::getInstance();
    g_refill_batch = 65;
    g_return_count = 0;
    g_return_actual = 0;

    void * blocks[65];

    for (void *& block : blocks) {
        block = cache->allocate(8);
        CHECK(block != nullptr);
    }

    for (void * block : blocks) {
        cache->deallocate(block, 8);
    }

    CHECK_EQ(static_cast<long long>(cache->freeListSize_[0]), 16);
    CHECK_EQ(static_cast<long long>(chainLength(cache->freeList_[0], 100)), 16);
    CHECK_EQ(static_cast<long long>(g_return_count), 49);
    CHECK_EQ(static_cast<long long>(g_return_actual), 49);

    g_refill_batch = 1;
}
