// Page number -> Span* radix tree.
//
// Three levels of 12 bits cover 2^36 pages: 256 TiB with 4 KiB pages, 1 PiB with
// 16 KiB pages. That is comfortably above the 47-bit user address space on both
// targets, so a page number never needs to be range-checked on the hot path.
//
// Reads are lock free (acquire loads); nodes are created under a mutex and
// published with release stores, so a concurrent reader either sees a complete
// node or no node at all.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "mgkl/config.hpp"

namespace mgkl {

class MetadataSlab;
struct Span;

class PageMap {
 public:
  static constexpr int kBits = 12;
  static constexpr size_t kArity = size_t{1} << kBits;
  static constexpr int kLevels = 3;
  static constexpr int kCoveredBits = kBits * kLevels;  // 36

  explicit PageMap(MetadataSlab* node_slab);

  PageMap(const PageMap&) = delete;
  PageMap& operator=(const PageMap&) = delete;

  // Registers span for [start_page, start_page + count). Returns false on OOM.
  bool SetRange(uintptr_t start_page, size_t count, Span* span);

  // nullptr when the page was never registered.
  Span* Get(uintptr_t page) const;

  void ClearRange(uintptr_t start_page, size_t count);

  size_t bytes_mapped() const;

  // Highest page number this map can address.
  static constexpr uintptr_t MaxPages() {
    return uintptr_t{1} << kCoveredBits;
  }

 private:
  struct Node {
    std::atomic<void*> slot[kArity];
  };

  Node* EnsureRoot();
  Node* EnsureChild(Node* parent, size_t index);
  static bool InRange(uintptr_t page);

  MetadataSlab* slab_;
  std::atomic<Node*> root_{nullptr};
  mutable std::mutex mutex_;
  size_t node_count_ = 0;
  bool usable_ = true;  // false when the slab cannot supply Node-sized blocks
};

}  // namespace mgkl
