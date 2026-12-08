// Internal pool state. Not part of the public API.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "mgkl/central_freelist.hpp"
#include "mgkl/config.hpp"
#include "mgkl/metadata_slab.hpp"
#include "mgkl/page_heap.hpp"
#include "mgkl/page_map.hpp"
#include "mgkl/size_class.hpp"
#include "mgkl/thread_cache.hpp"

namespace mgkl {
namespace internal {

// Lock order, taken from the outside in and never the other way around:
//   registry_mutex_ -> central_[c].mutex_ -> page_heap_.mutex_
//   -> page_map_.mutex_ -> metadata slab mutex.
// PageHeap and MetadataSlab never call back into the pool, so one direction is
// enough to rule out cycles.
//
// PageMap nodes are 3 levels of 2^12 pointer slots.
inline constexpr size_t kPageMapNodeBytes = (size_t{1} << PageMap::kBits) * sizeof(void*);

class Pool {
 public:
  static Pool* Instance();

  Pool(const Pool&) = delete;
  Pool& operator=(const Pool&) = delete;

  void* Allocate(size_t size);
  void Deallocate(void* ptr);
  void DeallocateSized(void* ptr, size_t size);
  size_t UsableSize(void* ptr);

  void RegisterCache(ThreadCache* cache);
  void UnregisterCache(ThreadCache* cache);
  void RequestFlushAll();
  size_t CacheCount();
  size_t CacheBytes();
  int64_t LiveBytes();

  MetadataSlab& cache_slab() { return cache_slab_; }
  CentralFreeList& central(uint16_t size_class) { return central_[size_class]; }
  PageHeap& page_heap() { return page_heap_; }
  PageMap& page_map() { return page_map_; }

 private:
  Pool();

  // Returns an object straight to its central list. Used when a thread cannot
  // get a cache: freeing must never fail, whatever the metadata slab does.
  void FreeToCentral(void* ptr, uint16_t size_class);

  MetadataSlab node_slab_;
  MetadataSlab span_slab_;
  MetadataSlab cache_slab_;
  PageMap page_map_;
  PageHeap page_heap_;
  CentralFreeList central_[kMaxClasses];

  std::mutex registry_mutex_;
  ThreadCache* caches_ = nullptr;
  size_t cache_count_ = 0;
  // Live bytes of caches that are gone. A thread's counter dies with its cache,
  // but the objects it handed out survive: parking the residue here keeps the
  // total at zero when other threads free them.
  std::atomic<int64_t> retired_live_bytes_{0};
};

// Largest usable size stored in a span; also the accounting unit for live bytes.
size_t SpanUsableSize(const Span* span);

}  // namespace internal
}  // namespace mgkl
