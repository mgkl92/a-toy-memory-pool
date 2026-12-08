#include "pool.h"

#include <cstdlib>
#include <cstring>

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
  // The pool is a function-local static so the C++ runtime serialises creation
  // for us. It is never destroyed: allocations during shutdown must still work.
  static Pool* instance = new (std::nothrow) Pool();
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
  ThreadCache* cache = ThreadCache::Get();
  if (cache == nullptr) {
    return nullptr;
  }

  if (size_class != kLargeClass) {
    void* object = cache->Allocate(size_class);
    if (object != nullptr) {
      cache->AddLive(static_cast<int64_t>(table->sizes[size_class]));
    }
    return object;
  }

  // Large object: one whole span, handed out as a single allocation.
  const size_t pages = (size + kPageSize - 1) / kPageSize;
  Span* span = page_heap_.AllocateSpan(pages);
  if (span == nullptr) {
    return nullptr;
  }
  span->slot_size = static_cast<uint32_t>(pages * kPageSize);
  span->size_class = static_cast<uint16_t>(kLargeClass);
  span->location = SpanLocation::kLarge;
  cache->AddLive(static_cast<int64_t>(span->slot_size));
  return PageAddress(span->start_page);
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
  ThreadCache* cache = ThreadCache::Get();
  if (span->size_class == kLargeClass) {
    if (cache != nullptr) {
      cache->AddLive(-static_cast<int64_t>(span->slot_size));
    }
    page_heap_.DeallocateSpan(span);
    return;
  }
  if (cache != nullptr) {
    cache->AddLive(-static_cast<int64_t>(span->slot_size));
    cache->Deallocate(span->size_class, ptr);
  }
}

void Pool::DeallocateSized(void* ptr, size_t size) {
  if (ptr == nullptr) {
    return;
  }
  const uint16_t size_class = SizeClassOf(size == 0 ? 1 : size);
  ThreadCache* cache = ThreadCache::Get();
  if (cache == nullptr) {
    return;
  }
  if (size_class == kLargeClass) {
    Span* span = page_map_.Get(PageNumber(ptr));
    if (span != nullptr) {
      cache->AddLive(-static_cast<int64_t>(span->slot_size));
      page_heap_.DeallocateSpan(span);
    }
    return;
  }
  // The caller told us the class, so the page map lookup is skipped entirely.
  cache->AddLive(-static_cast<int64_t>(ActiveTable()->sizes[size_class]));
  cache->Deallocate(size_class, ptr);
}

size_t Pool::UsableSize(void* ptr) {
  if (ptr == nullptr) {
    return 0;
  }
  Span* span = page_map_.Get(PageNumber(ptr));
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
  int64_t total = 0;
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
