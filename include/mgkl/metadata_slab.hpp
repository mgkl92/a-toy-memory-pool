// Fixed-size object slab backed by mmap.
//
// Semantics, stated precisely because the name matters here:
//   - fixed object size (Span metadata, PageMap nodes) -> no fragmentation
//   - individual Deallocate, not a bump/arena allocator
//   - slabs are mmap'd on demand and only returned at destruction
//   - metadata only: it must never be used for user allocations, and it never
//     touches malloc, because the pool replaces malloc (recursion).
//
// This is the merged form of what tcmalloc keeps as two classes: Arena (chunked
// bump allocator) + MetadataObjectAllocator<T> (typed free list). We need no
// template because there are exactly two object sizes.
#pragma once

#include <cstddef>
#include <mutex>

namespace mgkl {

class MetadataSlab {
 public:
  MetadataSlab(const char* name, size_t object_size);
  ~MetadataSlab();

  MetadataSlab(const MetadataSlab&) = delete;
  MetadataSlab& operator=(const MetadataSlab&) = delete;

  // Zero-initialised object, or nullptr when mmap fails.
  void* Allocate();
  void Deallocate(void* object);

  const char* name() const { return name_; }
  size_t object_size() const { return object_size_; }
  size_t bytes_mapped() const;
  size_t objects_in_use() const;

 private:
  struct Slab;

  const char* name_;
  size_t object_size_;
  size_t objects_per_slab_;
  mutable std::mutex mutex_;
  Slab* slabs_ = nullptr;
  void* free_list_ = nullptr;
  size_t objects_in_use_ = 0;
  size_t bytes_mapped_ = 0;
};

}  // namespace mgkl
