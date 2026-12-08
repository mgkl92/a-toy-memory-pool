// Page heap: owns whole runs of pages.
//
// Free runs are kept in exact lists for up to kMaxExactFreePages pages and in
// log2 buckets above that. Splits take from the low address so the remainder
// stays adjacent to the page that was just handed out, which keeps coalescing
// cheap. Coalescing itself uses the PageMap: the page before and the page after
// a run identify its neighbours without any side table.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "mgkl/config.hpp"

namespace mgkl {

class MetadataSlab;
class PageMap;
struct Span;

struct PageReleasePolicy {
  // Release pages to the OS once free pages exceed this, down to keep_bytes.
  size_t threshold_bytes = kDefaultReleaseThresholdBytes;
  size_t keep_bytes = kDefaultKeepFreeBytes;
  // Runs at least this large are unmapped instead of cached.
  size_t munmap_bytes = kDefaultMunmapBytes;

  static PageReleasePolicy Default() { return PageReleasePolicy(); }
};

class PageHeap {
 public:
  PageHeap(PageMap* page_map, MetadataSlab* span_slab,
           const PageReleasePolicy& policy = PageReleasePolicy());

  PageHeap(const PageHeap&) = delete;
  PageHeap& operator=(const PageHeap&) = delete;

  // Hands out a run of exactly `pages` pages, or nullptr. The span is
  // registered in the PageMap for every page and marked kInUse; the caller
  // carves it up (or uses it whole for a large object).
  Span* AllocateSpan(size_t pages);

  // Returns a span to the heap, coalescing with free neighbours. Runs at or
  // above policy().munmap_bytes are unmapped immediately.
  void DeallocateSpan(Span* span);

  // Releases free pages to the OS (madvise) down to policy().keep_bytes.
  // Returns the number of bytes released by this call.
  size_t ReleaseFreePages();

  size_t free_pages() const;
  size_t mapped_pages() const;
  size_t released_bytes() const;
  size_t span_count() const;
  const PageReleasePolicy& policy() const { return policy_; }

 private:
  static constexpr size_t kExactLists = kMaxExactFreePages + 1;

  static size_t BucketFor(size_t pages);
  static Span** ListFor(Span** exact, Span** large, size_t pages);
  static void PushFront(Span*& list, Span* span);
  static void Remove(Span*& list, Span* span);

  Span* FindFreeLocked(size_t pages);
  Span* MapNewLocked(size_t pages);
  Span* NewSpanLocked(size_t pages, uintptr_t start_page);
  void InsertFreeLocked(Span* span);
  void MaybeReleaseLocked();
  void SweepFreeListsLocked(size_t keep);
  bool ReleaseSpanLocked(Span* span);
  void DropLocked(Span* span);
  void ClearReleasedFlag(Span* span);

  PageMap* page_map_;
  MetadataSlab* span_slab_;
  PageReleasePolicy policy_;

  mutable std::mutex mutex_;
  Span* exact_lists_[kExactLists] = {};
  Span* large_lists_[kLargeBucketCount] = {};
  size_t free_pages_ = 0;
  size_t mapped_pages_ = 0;
  size_t released_pages_ = 0;
  size_t sweep_free_pages_ = 0;  // free pages at the last release sweep
  size_t span_count_ = 0;
};

}  // namespace mgkl
