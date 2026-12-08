#include "pool.h"

#include <new>

#include "mgkl/span.hpp"

namespace mgkl {
namespace internal {
namespace {

std::atomic<Pool*> g_pool{nullptr};

}  // namespace

Pool* Pool::Instance() {
  Pool* pool = g_pool.load(std::memory_order_acquire);
  if (pool != nullptr) {
    return pool;
  }

  // Placement new into static storage: the pool must never call malloc, not even
  // for its own control block, because the interposing layer turns malloc into a
  // call back into this object. The storage is never destroyed: allocations
  // during shutdown still have to work.
  alignas(Pool) static unsigned char storage[sizeof(Pool)];
  static Pool* instance = ::new (static_cast<void*>(storage)) Pool();
  g_pool.store(instance, std::memory_order_release);
  return instance;
}

Pool::Pool()
    : node_slab_("pagemap", kPageMapNodeBytes),
      span_slab_("spans", sizeof(Span)),
      cache_slab_("thread-caches", sizeof(ThreadCache)),
      page_map_(&node_slab_),
      page_heap_(&page_map_, &span_slab_) {
  // Nothing has been handed out yet, so this is the last moment a caller may
  // still switch size class tables.
  const SizeClassTable* table = ActiveTable();
  SealTable();
  for (uint16_t c = 1; c < table->count; ++c) {
    central_[c].Init(&page_map_, &page_heap_, c, table->sizes[c], table->pages[c]);
  }
}

void* Pool::Allocate(size_t size) {
  const SizeClassTable* table = ActiveTable();
  const uint16_t size_class = SizeClassOf(size == 0 ? 1 : size);

  if (size_class != kLargeClass) {
    ThreadCache* cache = ThreadCache::Get();
    if (cache == nullptr) {
      return nullptr;
    }
    void* object = cache->Allocate(size_class);
    if (object != nullptr) {
      cache->AddLive(static_cast<int64_t>(table->sizes[size_class]));
    }
    return object;
  }

  // Large object: one whole span, handed out as a single allocation. The size
  // comes from the page count, never from slot_size, so a multi-gigabyte
  // request cannot be truncated by a 32 bit field.
  if (size > kMaxSpanPagesAbsolute * kPageSize) {
    return nullptr;
  }
  const size_t pages = (size + kPageSize - 1) / kPageSize;
  Span* span = page_heap_.AllocateSpan(pages);
  if (span == nullptr) {
    return nullptr;
  }
  span->size_class = static_cast<uint16_t>(kLargeClass);
  span->location = SpanLocation::kLarge;
  if (ThreadCache* cache = ThreadCache::Get()) {
    cache->AddLive(static_cast<int64_t>(SpanUsableSize(span)));
  }
  return PageAddress(span->start_page);
}

void Pool::FreeToCentral(void* ptr, uint16_t size_class) {
  if (!central_[size_class].initialized()) {
    return;  // Unknown class: dropping is safer than attributing it to a span.
  }
  // The chain the central list expects is null terminated and exactly one long.
  *static_cast<void**>(ptr) = nullptr;
  central_[size_class].InsertRange(ptr, 1);
}

void Pool::Deallocate(void* ptr) {
  if (ptr == nullptr) {
    return;
  }
  Span* span = page_map_.Get(PageNumber(ptr));
  if (span == nullptr) {
    // Foreign pointer (allocated before the pool took over, or by another
    // allocator). Ignoring it is the safe choice; the interposing layer turns
    // this into a forward to the real free().
    return;
  }
  if (span->size_class == kLargeClass) {
    if (ThreadCache* cache = ThreadCache::Get()) {
      cache->AddLive(-static_cast<int64_t>(SpanUsableSize(span)));
    }
    page_heap_.DeallocateSpan(span);
    return;
  }
  const uint16_t size_class = span->size_class;
  const int64_t slot_size = static_cast<int64_t>(span->slot_size);
  if (ThreadCache* cache = ThreadCache::Get()) {
    cache->AddLive(-slot_size);
    cache->Deallocate(size_class, ptr);
    return;
  }
  // No cache available: go straight to the central list. Freeing must not leak
  // just because the metadata slab could not be extended.
  FreeToCentral(ptr, size_class);
}

void Pool::DeallocateSized(void* ptr, size_t size) {
  if (ptr == nullptr) {
    return;
  }
  const uint16_t size_class = SizeClassOf(size == 0 ? 1 : size);
  if (size_class == kLargeClass) {
    Span* span = page_map_.Get(PageNumber(ptr));
    if (span == nullptr) {
      return;
    }
    if (ThreadCache* cache = ThreadCache::Get()) {
      cache->AddLive(-static_cast<int64_t>(SpanUsableSize(span)));
    }
    page_heap_.DeallocateSpan(span);
    return;
  }
  // The caller told us the class, so the page map lookup is skipped entirely.
  const int64_t slot_size = static_cast<int64_t>(ActiveTable()->sizes[size_class]);
  if (ThreadCache* cache = ThreadCache::Get()) {
    cache->AddLive(-slot_size);
    cache->Deallocate(size_class, ptr);
    return;
  }
  FreeToCentral(ptr, size_class);
}

size_t Pool::UsableSize(void* ptr) {
  if (ptr == nullptr) {
    return 0;
  }
  const Span* span = page_map_.Get(PageNumber(ptr));
  if (span == nullptr) {
    return 0;
  }
  return SpanUsableSize(span);
}

void Pool::RegisterCache(ThreadCache* cache) {
  if (cache == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(registry_mutex_);
  cache->set_registry_next(caches_);
  caches_ = cache;
  ++cache_count_;
}

void Pool::UnregisterCache(ThreadCache* cache) {
  if (cache == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(registry_mutex_);
  ThreadCache** cursor = &caches_;
  while (*cursor != nullptr) {
    if (*cursor == cache) {
      *cursor = cache->registry_next();
      if (cache_count_ > 0) {
        --cache_count_;
      }
      // The counter of a dying thread must not vanish with it: objects it handed
      // out are freed on other threads later and those frees subtract from
      // *their* counters. Park the residue so the total still nets out to zero.
      retired_live_bytes_.fetch_add(cache->TakeLive(), std::memory_order_relaxed);
      return;
    }
    cursor = (*cursor)->mutable_registry_next();
  }
}

void Pool::RequestFlushAll() {
  std::lock_guard<std::mutex> lock(registry_mutex_);
  for (ThreadCache* cache = caches_; cache != nullptr; cache = cache->registry_next()) {
    cache->RequestFlush();
  }
}

size_t Pool::CacheCount() {
  std::lock_guard<std::mutex> lock(registry_mutex_);
  return cache_count_;
}

size_t Pool::CacheBytes() {
  std::lock_guard<std::mutex> lock(registry_mutex_);
  size_t total = 0;
  for (ThreadCache* cache = caches_; cache != nullptr; cache = cache->registry_next()) {
    total += cache->cached_bytes();
  }
  return total;
}

int64_t Pool::LiveBytes() {
  std::lock_guard<std::mutex> lock(registry_mutex_);
  int64_t total = retired_live_bytes_.load(std::memory_order_relaxed);
  for (ThreadCache* cache = caches_; cache != nullptr; cache = cache->registry_next()) {
    total += cache->live_bytes();
  }
  return total;
}

size_t SpanUsableSize(const Span* span) {
  if (span == nullptr) {
    return 0;
  }
  if (span->size_class == kLargeClass) {
    return static_cast<size_t>(span->page_count) * kPageSize;
  }
  return span->slot_size;
}

}  // namespace internal
}  // namespace mgkl
