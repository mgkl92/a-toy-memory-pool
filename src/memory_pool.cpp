#include "mgkl/memory_pool.hpp"

#include "mgkl/config.hpp"
#include "mgkl/size_class.hpp"
#include "pool.h"

namespace mgkl {

#ifndef MGKL_VERSION
#define MGKL_VERSION "unknown"
#endif

const char* Version() { return "mgkl-mempool " MGKL_VERSION; }

void* Allocate(size_t size) noexcept {
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return nullptr;
  }
  return pool->Allocate(size);
}

void Deallocate(void* ptr) noexcept {
  if (ptr == nullptr) {
    return;
  }
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  pool->Deallocate(ptr);
}

void Deallocate(void* ptr, size_t size) noexcept {
  if (ptr == nullptr) {
    return;
  }
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  pool->DeallocateSized(ptr, size);
}

size_t UsableSize(void* ptr) noexcept {
  if (ptr == nullptr) {
    return 0;
  }
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return 0;
  }
  return pool->UsableSize(ptr);
}

void ReleaseFreeMemory() {
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return;
  }
  // Ask other threads to drain on their next allocation; this thread drains now.
  pool->RequestFlushAll();
  if (ThreadCache* cache = ThreadCache::Get()) {
    cache->TakeFlushRequest();
    cache->FlushAll();
  }
  const SizeClassTable* table = ActiveTable();
  for (uint16_t c = 1; c < table->count; ++c) {
    pool->central(c).ReleaseFreeSpans();
  }
  pool->page_heap().ReleaseFreePages();
}

int64_t LiveBytes() {
  internal::Pool* pool = internal::Pool::Instance();
  return pool == nullptr ? 0 : pool->LiveBytes();
}

Statistics GetStatistics() {
  Statistics stats;
  internal::Pool* pool = internal::Pool::Instance();
  if (pool == nullptr) {
    return stats;
  }
  const SizeClassTable* table = ActiveTable();
  stats.table_name = table->name;
  stats.class_count = table->count;
  stats.live_bytes = pool->LiveBytes();
  stats.thread_cache_bytes = pool->CacheBytes();
  stats.cache_count = pool->CacheCount();
  stats.mapped_bytes = pool->page_heap().mapped_pages() * kPageSize;
  stats.free_pages_bytes = pool->page_heap().free_pages() * kPageSize;
  stats.released_bytes = pool->page_heap().released_bytes();
  size_t central = 0;
  for (uint16_t c = 1; c < table->count; ++c) {
    central += static_cast<size_t>(pool->central(c).free_objects()) * table->sizes[c];
  }
  stats.central_free_bytes = central;
  stats.span_structs = pool->page_heap().span_count();
  return stats;
}

}  // namespace mgkl
