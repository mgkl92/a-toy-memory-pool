#include "mgkl/thread_cache.hpp"

#include <pthread.h>

#include <mutex>

#include "pool.h"

namespace mgkl {
namespace {

thread_local ThreadCache* g_cache = nullptr;
pthread_key_t g_key;
std::once_flag g_key_once;

inline void* Next(void* object) { return *static_cast<void**>(object); }

// Upper bound on how many objects of `size` a thread may park for one class.
uint32_t CacheCeiling(size_t size, uint32_t batch) {
  const size_t by_bytes = kThreadCacheBytesPerClass / size;
  const size_t encoded = Min(Max(by_bytes, static_cast<size_t>(batch)),
                             static_cast<size_t>(batch) * kMaxLengthFactor);
  return static_cast<uint32_t>(Max(encoded, size_t{1}));
}
inline void SetNext(void* object, void* next) { *static_cast<void**>(object) = next; }

void CacheDestructor(void* arg) {
  auto* cache = static_cast<ThreadCache*>(arg);
  if (cache == nullptr) {
    return;
  }
  g_cache = nullptr;
  cache->FlushAll();
  internal::Pool::Instance()->UnregisterCache(cache);
  // The cache struct itself lives in the metadata slab, so it is recycled and
  // not leaked when the thread exits.
  internal::Pool::Instance()->cache_slab().Deallocate(cache);
}

}  // namespace

ThreadCache* ThreadCache::Get() {
  ThreadCache* cache = g_cache;
  if (cache != nullptr) {
    return cache;
  }

  std::call_once(g_key_once, [] {
    if (pthread_key_create(&g_key, &CacheDestructor) != 0) {
      g_key = 0;
    }
  });

  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return nullptr;
  }
  auto* fresh = static_cast<ThreadCache*>(pool->cache_slab().Allocate());
  if (fresh == nullptr) {
    return nullptr;
  }
  const SizeClassTable* table = ActiveTable();
  for (uint16_t c = 1; c < table->count; ++c) {
    // Start at one batch and let Refill grow it towards CacheCeiling(): a
    // thread that never drains never grows the cache.
    fresh->max_length_[c] = static_cast<uint32_t>(table->batch[c]);
  }
  pool->RegisterCache(fresh);
  if (g_key != 0) {
    pthread_setspecific(g_key, fresh);
  }
  g_cache = fresh;
  return fresh;
}

void* ThreadCache::Allocate(uint16_t size_class) {
  if (flush_requested_.load(std::memory_order_relaxed)) {
    flush_requested_.store(false, std::memory_order_relaxed);
    FlushAll();
  }
  void* object = free_list_[size_class];
  if (object != nullptr) {
    free_list_[size_class] = Next(object);
    --length_[size_class];
    return object;
  }
  return Refill(size_class);
}

void* ThreadCache::Refill(uint16_t size_class) {
  const SizeClassTable* table = ActiveTable();
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return nullptr;
  }
  void* head = nullptr;
  void* tail = nullptr;
  const uint32_t want = table->batch[size_class];
  const uint32_t got = pool->central(size_class).RemoveRange(&head, &tail, want);
  if (got == 0) {
    return nullptr;
  }

  // Grow the cache cap slowly: a thread that keeps asking for this class gets a
  // deeper cache, up to the per-class byte ceiling.
  uint32_t& cap = max_length_[size_class];
  const uint32_t ceiling = CacheCeiling(table->sizes[size_class], want);
  if (cap < ceiling) {
    const uint32_t grown = cap + cap / 4 + 1;
    cap = grown > ceiling ? ceiling : grown;
  }

  free_list_[size_class] = Next(head);
  length_[size_class] = got - 1;
  return head;
}

void ThreadCache::Deallocate(uint16_t size_class, void* object) {
  SetNext(object, free_list_[size_class]);
  free_list_[size_class] = object;
  if (++length_[size_class] > max_length_[size_class]) {
    Drain(size_class);
  }
}

void ThreadCache::Drain(uint16_t size_class) {
  const SizeClassTable* table = ActiveTable();
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  uint32_t count = length_[size_class] / 2;
  if (count > table->batch[size_class]) {
    count = table->batch[size_class];
  }
  if (count == 0) {
    return;
  }

  void* head = free_list_[size_class];
  void* tail = head;
  for (uint32_t i = 1; i < count; ++i) {
    tail = Next(tail);
  }
  free_list_[size_class] = Next(tail);
  SetNext(tail, nullptr);
  length_[size_class] -= count;
  pool->central(size_class).InsertRange(head, tail, count);
}

void ThreadCache::FlushAll() {
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  for (uint16_t c = 1; c < kMaxClasses; ++c) {
    const uint32_t count = length_[c];
    if (count == 0) {
      continue;
    }
    void* head = free_list_[c];
    void* tail = head;
    for (uint32_t i = 1; i < count; ++i) {
      tail = Next(tail);
    }
    free_list_[c] = nullptr;
    length_[c] = 0;
    SetNext(tail, nullptr);
    pool->central(c).InsertRange(head, tail, count);
  }
}

size_t ThreadCache::cached_bytes() const {
  const SizeClassTable* table = ActiveTable();
  size_t total = 0;
  for (uint16_t c = 1; c < table->count; ++c) {
    total += static_cast<size_t>(length_[c]) * table->sizes[c];
  }
  return total;
}

}  // namespace mgkl
