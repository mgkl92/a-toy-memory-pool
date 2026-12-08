#include "mgkl/page_map.hpp"

#include <cstdio>

#include "mgkl/metadata_slab.hpp"
#include "mgkl/span.hpp"

namespace mgkl {
namespace {

constexpr size_t kIndexMask = PageMap::kArity - 1;

inline size_t Index0(uintptr_t page) {
  return static_cast<size_t>((page >> (2 * PageMap::kBits)) & kIndexMask);
}
inline size_t Index1(uintptr_t page) {
  return static_cast<size_t>((page >> PageMap::kBits) & kIndexMask);
}
inline size_t Index2(uintptr_t page) { return static_cast<size_t>(page & kIndexMask); }

}  // namespace

PageMap::PageMap(MetadataSlab* node_slab) : slab_(node_slab) {
  static_assert(sizeof(Node) == kArity * sizeof(void*), "PageMap nodes must be slot arrays");
  // The slab hands out whole objects, so it must be at least node sized. Failing
  // loudly here is better than aliasing two nodes onto one block.
  usable_ = node_slab != nullptr && node_slab->object_size() >= sizeof(Node);
}

bool PageMap::InRange(uintptr_t page) { return page < MaxPages(); }

PageMap::Node* PageMap::EnsureRoot() {
  Node* root = root_.load(std::memory_order_acquire);
  if (root != nullptr) {
    return root;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  root = root_.load(std::memory_order_relaxed);
  if (root == nullptr) {
    root = static_cast<Node*>(slab_->Allocate());
    if (root == nullptr) {
      return nullptr;
    }
    ++node_count_;
    root_.store(root, std::memory_order_release);
  }
  return root;
}

PageMap::Node* PageMap::EnsureChild(Node* parent, size_t index) {
  Node* child = static_cast<Node*>(parent->slot[index].load(std::memory_order_acquire));
  if (child != nullptr) {
    return child;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  child = static_cast<Node*>(parent->slot[index].load(std::memory_order_relaxed));
  if (child == nullptr) {
    child = static_cast<Node*>(slab_->Allocate());
    if (child == nullptr) {
      return nullptr;
    }
    ++node_count_;
    parent->slot[index].store(child, std::memory_order_release);
  }
  return child;
}

bool PageMap::SetRange(uintptr_t start_page, size_t count, Span* span) {
  if (!usable_ || count == 0 || span == nullptr || !InRange(start_page) ||
      !InRange(start_page + count - 1)) {
    return false;
  }
  if (root_.load(std::memory_order_acquire) == nullptr && EnsureRoot() == nullptr) {
    return false;
  }

  // Walk level by level once per page; the per-page cost is three acquire loads
  // after the first pass warms the path.
  size_t installed = 0;
  for (; installed < count; ++installed) {
    const uintptr_t page = start_page + installed;
    Node* level1 = EnsureChild(root_.load(std::memory_order_relaxed), Index0(page));
    if (level1 == nullptr) {
      break;
    }
    Node* leaf = EnsureChild(level1, Index1(page));
    if (leaf == nullptr) {
      break;
    }
    leaf->slot[Index2(page)].store(span, std::memory_order_release);
  }
  if (installed == count) {
    return true;
  }
  // Node allocation failed part way. Roll back the pages that did get installed:
  // the caller drops `span` on failure, and a stale registration would point at
  // recycled metadata.
  ClearRange(start_page, installed);
  return false;
}

Span* PageMap::Get(uintptr_t page) const {
  if (!InRange(page)) {
    return nullptr;
  }
  Node* root = root_.load(std::memory_order_acquire);
  if (root == nullptr) {
    return nullptr;
  }
  Node* level1 = static_cast<Node*>(root->slot[Index0(page)].load(std::memory_order_acquire));
  if (level1 == nullptr) {
    return nullptr;
  }
  Node* leaf = static_cast<Node*>(level1->slot[Index1(page)].load(std::memory_order_acquire));
  if (leaf == nullptr) {
    return nullptr;
  }
  return static_cast<Span*>(leaf->slot[Index2(page)].load(std::memory_order_acquire));
}

void PageMap::ClearRange(uintptr_t start_page, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    const uintptr_t page = start_page + i;
    if (!InRange(page)) {
      return;
    }
    Node* root = root_.load(std::memory_order_acquire);
    if (root == nullptr) {
      return;
    }
    Node* level1 = static_cast<Node*>(root->slot[Index0(page)].load(std::memory_order_acquire));
    if (level1 == nullptr) {
      continue;
    }
    Node* leaf = static_cast<Node*>(level1->slot[Index1(page)].load(std::memory_order_acquire));
    if (leaf == nullptr) {
      continue;
    }
    leaf->slot[Index2(page)].store(nullptr, std::memory_order_release);
  }
}

size_t PageMap::bytes_mapped() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return node_count_ * sizeof(Node);
}

}  // namespace mgkl
