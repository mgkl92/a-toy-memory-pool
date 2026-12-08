#include "mgkl/arena.hpp"

#include <sys/mman.h>

#include <cstdio>
#include <cstring>

#include "mgkl/config.hpp"

namespace mgkl {
namespace {

constexpr size_t kMinSlabBytes = 64 * 1024;

}  // namespace

struct Arena::Slab {
  void* base;
  size_t bytes;
  Slab* next;
};

Arena::Arena(const char* name, size_t object_size)
    : name_(name),
      object_size_(Max(object_size, sizeof(void*))),
      objects_per_slab_(0) {
  const size_t minimum = Max(kMinSlabBytes, object_size_ * 32);
  objects_per_slab_ = Max(size_t{1}, minimum / object_size_);
}

Arena::~Arena() {
  Slab* slab = slabs_;
  while (slab != nullptr) {
    Slab* next = slab->next;
    munmap(slab->base, slab->bytes);
    slab = next;
  }
  slabs_ = nullptr;
}

void* Arena::Allocate() {
  void* object = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (free_list_ == nullptr) {
      const size_t objects = objects_per_slab_;
      const size_t bytes = objects * object_size_ + sizeof(Slab);
      void* base = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (base == MAP_FAILED) {
        return nullptr;
      }
      auto* slab = static_cast<Slab*>(base);
      slab->base = base;
      slab->bytes = bytes;
      slab->next = slabs_;
      slabs_ = slab;
      bytes_mapped_ += bytes;

      auto* cursor = reinterpret_cast<char*>(base) + sizeof(Slab);
      for (size_t i = 0; i < objects; ++i) {
        void* slot = cursor + i * object_size_;
        *static_cast<void**>(slot) = free_list_;
        free_list_ = slot;
      }
    }
    object = free_list_;
    free_list_ = *static_cast<void**>(object);
    ++objects_in_use_;
  }
  // Zeroed so callers never observe arena reuse leftovers.
  std::memset(object, 0, object_size_);
  return object;
}

void Arena::Deallocate(void* object) {
  if (object == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  *static_cast<void**>(object) = free_list_;
  free_list_ = object;
  --objects_in_use_;
}

size_t Arena::bytes_mapped() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return bytes_mapped_;
}

size_t Arena::objects_in_use() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return objects_in_use_;
}

}  // namespace mgkl
