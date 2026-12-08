// Fixed-size object arena backed by mmap. Used for Span metadata and PageMap
// nodes, so pool bookkeeping never calls malloc (which would recurse once the
// pool replaces it).
#pragma once

#include <cstddef>
#include <mutex>

namespace mgkl {

class Arena {
 public:
  Arena(const char* name, size_t object_size);
  ~Arena();

  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;

  // Zero-initialised object, or nullptr when mmap fails.
  void* Allocate();
  void Deallocate(void* object);

  size_t object_size() const { return object_size_; }
  size_t bytes_mapped() const;
  size_t objects_in_use() const;

 private:
  struct Slab;

  [[maybe_unused]] const char* name_;
  size_t object_size_;
  size_t objects_per_slab_;
  mutable std::mutex mutex_;
  Slab* slabs_ = nullptr;
  void* free_list_ = nullptr;
  size_t objects_in_use_ = 0;
  size_t bytes_mapped_ = 0;
};

}  // namespace mgkl
