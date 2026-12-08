// Per-thread cache: one free list and one length per size class.
//
// A thread owns its cache outright, so the hot path touches no lock and no
// atomic except the two flags used for cross-thread requests. Objects that
// exceed the per-class ceiling are drained back to the central list.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "mgkl/config.hpp"

namespace mgkl {

class ThreadCache {
 public:
  // Returns the calling thread's cache, creating and registering it on demand.
  // Returns nullptr only if metadata for the cache itself cannot be mapped.
  static ThreadCache* Get();

  void* Allocate(uint16_t size_class);
  void Deallocate(uint16_t size_class, void* object);

  // Returns every cached object to the central lists.
  void FlushAll();

  size_t cached_bytes() const;
  int64_t live_bytes() const { return live_bytes_.load(std::memory_order_relaxed); }
  void AddLive(int64_t delta) { live_bytes_.fetch_add(delta, std::memory_order_relaxed); }
  // Called when the cache leaves the registry: the residue becomes global.
  int64_t TakeLive() {
    return live_bytes_.exchange(0, std::memory_order_relaxed);
  }
  void RequestFlush() { flush_requested_.store(true, std::memory_order_relaxed); }
  bool TakeFlushRequest() { return flush_requested_.exchange(false, std::memory_order_relaxed); }

  // The cache is created and destroyed by its owning thread only.
  ThreadCache() = default;
  ~ThreadCache() = default;

  ThreadCache* registry_next() const { return registry_next_; }
  void set_registry_next(ThreadCache* next) { registry_next_ = next; }
  ThreadCache** mutable_registry_next() { return &registry_next_; }

 private:
  // Removes up to `want` objects from the head of a class list and returns the
  // new head; sets `count` to how many were detached.
  void* DetachRange(uint16_t size_class, uint32_t want, uint32_t* count);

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
