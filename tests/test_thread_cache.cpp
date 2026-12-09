#include "test_util.hpp"

#include <array>
#include <cstddef>
#include <mutex>

#include "CentralCache.hpp"

#define private public
#include "ThreadCache.hpp"
#undef private

namespace {

alignas(8) unsigned char g_block[64];
bool g_fail_refill = false;

} // namespace

namespace mgkl {

void * CentralCache::fetchRange(size_t) {
    if (g_fail_refill) {
        return nullptr;
    }

    *reinterpret_cast<void **>(g_block) = nullptr;
    return g_block;
}

void CentralCache::returnRange(void *, size_t, size_t) {
}

} // namespace mgkl

TEST(thread_cache_failed_refill_keeps_the_count_at_zero) {
    using namespace mgkl;

    ThreadCache * cache = ThreadCache::getInstance();
    CHECK(cache != nullptr);

    void * first = cache->allocate(8);
    CHECK(first == g_block);

    g_fail_refill = true;
    void * second = cache->allocate(8);
    g_fail_refill = false;

    CHECK(second == nullptr);
    CHECK_EQ(static_cast<long long>(cache->freeListSize_[0]), 0);
}
