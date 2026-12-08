#include "mgkl/thread_cache.hpp"

#include "pool.h"

namespace mgkl {
namespace {

inline void* Next(void* object) { return *static_cast<void**>(object); }
inline void SetNext(void* object, void* next) { *static_cast<void**>(object) = next; }

// Upper bound on how many objects of `size` a thread may park for one class.
uint32_t CacheCeiling(size_t size, uint32_t batch) {
  if (size == 0) {
    return batch;
  }
  const size_t by_bytes = kThreadCacheBytesPerClass / size;
  const size_t encoded = Min(Max(by_bytes, static_cast<size_t>(batch)),
                             static_cast<size_t>(batch) * kMaxLengthFactor);
  return static_cast<uint32_t>(Max(encoded, size_t{1}));
}

// Walks at most `want` links and null terminates the chain it returns. A `count`
// that disagrees with the chain length is a bookkeeping bug upstream; stopping
// at a null turns it into a shorter transfer instead of a wild pointer walk.
void* DetachChain(void** head_of_class, uint32_t want, uint32_t* detached) {
  void* head = *head_of_class;
  if (head == nullptr || want == 0) {
    *head_of_class = head;
    *detached = 0;
    return nullptr;
  }
  void* tail = head;
  uint32_t count = 1;
  while (count < want) {
    void* next = Next(tail);
    if (next == nullptr) {
      break;
    }
    tail = next;
    ++count;
  }
  *head_of_class = Next(tail);
  SetNext(tail, nullptr);
  *detached = count;
  return head;
}

// Owns the cache for the lifetime of its thread. A single thread_local with a
// destructor replaces the old pthread_key pair: two mechanisms managing one
// pointer left the destruction order between C++ TLS and key destructors
// unspecified.
struct ThreadCacheHolder {
  ThreadCache* cache = nullptr;

  ~ThreadCacheHolder() {
    ThreadCache* dying = cache;
    if (dying == nullptr) {
      return;
    }
    cache = nullptr;
    auto* pool = internal::Pool::Instance();
    dying->FlushAll();
    pool->UnregisterCache(dying);
    dying->~ThreadCache();
    pool->cache_slab().Deallocate(dying);
  }
};

thread_local ThreadCacheHolder g_holder;

}  // namespace

ThreadCache* ThreadCache::Get() {
  ThreadCache* cache = g_holder.cache;
  if (cache != nullptr) {
    return cache;
  }

  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return nullptr;
  }
  void* storage = pool->cache_slab().Allocate();
  if (storage == nullptr) {
    return nullptr;
  }
  auto* fresh = ::new (storage) ThreadCache();
  const SizeClassTable* table = ActiveTable();
  for (uint16_t c = 1; c < table->count; ++c) {
    // Start at one batch and let Refill grow it towards CacheCeiling(): a
    // thread that never drains never grows the cache.
    fresh->max_length_[c] = static_cast<uint32_t>(table->batch[c]);
  }
  pool->RegisterCache(fresh);
  g_holder.cache = fresh;
  return fresh;
}

void* ThreadCache::DetachRange(uint16_t size_class, uint32_t want, uint32_t* count) {
  return DetachChain(&free_list_[size_class], want, count);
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
  const uint32_t want = table->batch[size_class];
  const uint32_t got = pool->central(size_class).RemoveRange(&head, want);
  if (got == 0 || head == nullptr) {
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
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  // Hand back at most one batch, and never more than half of what is parked.
  uint32_t want = length_[size_class] / 2;
  const uint32_t batch = ActiveTable()->batch[size_class];
  if (want > batch) {
    want = batch;
  }
  if (want == 0) {
    return;
  }
  uint32_t detached = 0;
  void* head = DetachRange(size_class, want, &detached);
  if (head == nullptr || detached == 0) {
    return;
  }
  length_[size_class] = length_[size_class] > detached ? length_[size_class] - detached : 0;
  pool->central(size_class).InsertRange(head, detached);
}

void ThreadCache::FlushAll() {
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  // Only initialised classes can own objects; iterating kMaxClasses would poke
  // at central lists that never got an Init().
  const uint16_t class_count = ActiveTable()->count;
  for (uint16_t c = 1; c < class_count; ++c) {
    // Loop until the list is empty rather than trusting length_: a drifted
    // counter must not leave objects stranded or the walk run off the end.
    while (free_list_[c] != nullptr) {
      uint32_t detached = 0;
      void* head = DetachRange(c, length_[c] > 0 ? length_[c] : 1, &detached);
      if (head == nullptr || detached == 0) {
        break;
      }
      length_[c] = length_[c] > detached ? length_[c] - detached : 0;
      pool->central(c).InsertRange(head, detached);
    }
    length_[c] = 0;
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
