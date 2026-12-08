// Per-thread cache: the only thing on the allocation hot path.
//
// One free list and one length per size class, no atomics, no locks. Batches
// move between here and the central lists; the batch size and the cache cap
// come from the active size class table.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "mgkl/config.hpp"

namespace mgkl {

class ThreadCache {
 public:
  // Returns the calling thread's cache, creating and registering it on demand.
  static ThreadCache* Get();

  void* Allocate(uint16_t size_class);
  void Deallocate(uint16_t size_class, void* object);

  // Returns every cached object to the central lists.
  void FlushAll();

  size_t cached_bytes() const;
  int64_t live_bytes() const { return live_bytes_.load(std::memory_order_relaxed); }
  void AddLive(int64_t delta) { live_bytes_.fetch_add(delta, std::memory_order_relaxed); }
  void RequestFlush() { flush_requested_.store(true, std::memory_order_relaxed); }
  bool TakeFlushRequest() { return flush_requested_.exchange(false, std::memory_order_relaxed); }

  ThreadCache* registry_next() const { return registry_next_; }
  void set_registry_next(ThreadCache* next) { registry_next_ = next; }
  ThreadCache** mutable_registry_next() { return &registry_next_; }

 private:
  ThreadCache() = default;

  void* Refill(uint16_t size_class);
  void Drain(uint16_t size_class);

  void* free_list_[kMaxClasses] = {};
  uint32_t length_[kMaxClasses] = {};
  uint32_t max_length_[kMaxClasses] = {};
  std::atomic<int64_t> live_bytes_{0};
  ThreadCache* registry_next_ = nullptr;
  std::atomic<bool> flush_requested_{false};
};

}  // namespace mgkl
