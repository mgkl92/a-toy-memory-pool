#include "mgkl/page_heap.hpp"

#include <sys/mman.h>

#include <cstdio>
#include <cstring>

#include "mgkl/metadata_slab.hpp"
#include "mgkl/page_map.hpp"
#include "mgkl/span.hpp"

namespace mgkl {
namespace {

void* MapPages(size_t pages) {
  const size_t bytes = pages * kPageSize;
  void* address = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (address == MAP_FAILED) {
    return nullptr;
  }
  return address;
}

bool AdviseUnused(void* address, size_t bytes) {
#if defined(__APPLE__)
  const int advice = MADV_FREE_REUSABLE;
#else
  const int advice = MADV_DONTNEED;
#endif
  return madvise(address, bytes, advice) == 0;
}

}  // namespace

PageHeap::PageHeap(PageMap* page_map, MetadataSlab* span_slab,
                   const PageReleasePolicy& policy)
    : page_map_(page_map), span_slab_(span_slab), policy_(policy) {}

size_t PageHeap::BucketFor(size_t pages) {
  const int lg = LgFloor(pages);
  const int bucket = lg - kMinLargeBucketShift;
  if (bucket < 0) {
    return 0;
  }
  const size_t index = static_cast<size_t>(bucket);
  return index < kLargeBucketCount ? index : kLargeBucketCount - 1;
}

Span** PageHeap::ListFor(Span** exact, Span** large, size_t pages) {
  if (pages <= kMaxExactFreePages) {
    return &exact[pages];
  }
  return &large[BucketFor(pages)];
}

void PageHeap::PushFront(Span*& list, Span* span) {
  span->prev = nullptr;
  span->next = list;
  if (list != nullptr) {
    list->prev = span;
  }
  list = span;
}

void PageHeap::Remove(Span*& list, Span* span) {
  if (span->prev != nullptr) {
    span->prev->next = span->next;
  } else {
    list = span->next;
  }
  if (span->next != nullptr) {
    span->next->prev = span->prev;
  }
  span->next = nullptr;
  span->prev = nullptr;
}

Span* PageHeap::NewSpanLocked(size_t pages, uintptr_t start_page) {
  auto* span = static_cast<Span*>(span_slab_->Allocate());
  if (span == nullptr) {
    return nullptr;
  }
  span->start_page = start_page;
  span->page_count = static_cast<uint32_t>(pages);
  span->slot_size = 0;
  span->slots = 0;
  span->free_count = 0;
  span->tail_waste = 0;
  span->size_class = static_cast<uint16_t>(kLargeClass);
  span->flags = 0;
  span->location = SpanLocation::kInUse;
  ++span_count_;
  return span;
}

Span* PageHeap::MapNewLocked(size_t pages) {
  void* address = MapPages(pages);
  if (address == nullptr) {
    return nullptr;
  }
  Span* span = NewSpanLocked(pages, PageNumber(address));
  if (span == nullptr) {
    munmap(address, pages * kPageSize);
    return nullptr;
  }
  // SetRange rolls back on failure, so there is nothing left pointing at `span`
  // when it goes back to the slab.
  if (!page_map_->SetRange(span->start_page, pages, span)) {
    DropLocked(span);
    munmap(address, pages * kPageSize);
    return nullptr;
  }
  mapped_pages_ += pages;
  return span;
}

Span* PageHeap::FindFreeLocked(size_t pages) {
  // Exact list first: the best fit is the smallest run that is large enough.
  if (pages <= kMaxExactFreePages) {
    for (size_t size = pages; size <= kMaxExactFreePages; ++size) {
      if (exact_lists_[size] != nullptr) {
        return exact_lists_[size];
      }
    }
  }
  // Then the log2 buckets, starting with the one that could hold `pages`.
  for (size_t bucket = BucketFor(pages); bucket < kLargeBucketCount; ++bucket) {
    for (Span* span = large_lists_[bucket]; span != nullptr; span = span->next) {
      if (span->page_count >= pages) {
        return span;
      }
    }
  }
  return nullptr;
}

Span* PageHeap::AllocateSpan(size_t pages) {
  if (pages == 0 || pages > kMaxSpanPagesAbsolute) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(mutex_);

  Span* run = FindFreeLocked(pages);
  if (run == nullptr) {
    return MapNewLocked(pages);
  }

  Remove(*ListFor(exact_lists_, large_lists_, run->page_count), run);
  free_pages_ -= run->page_count;
  // Handing pages out ends their "advised but free" state; a split tail is
  // treated as resident again and may be advised later.
  ClearReleasedFlag(run);

  const size_t run_pages = run->page_count;
  if (run_pages == pages) {
    // The run was previously released: it is registered against `run` already.
    if (!page_map_->SetRange(run->start_page, run->page_count, run)) {
      PushFront(*ListFor(exact_lists_, large_lists_, run_pages), run);
      free_pages_ += run_pages;
      return nullptr;
    }
    run->location = SpanLocation::kInUse;
    return run;
  }

  // Split from the low address: the prefix goes to the caller, the tail stays
  // free and adjacent to whatever follows.
  Span* tail = NewSpanLocked(run_pages - pages, run->start_page + pages);
  if (tail == nullptr) {
    // Cannot even hold the bookkeeping: hand the whole run back unchanged so
    // the caller sees a clean failure instead of a half-split run.
    PushFront(*ListFor(exact_lists_, large_lists_, run_pages), run);
    free_pages_ += run_pages;
    return nullptr;
  }

  // Register the prefix before the tail joins a free list. SetRange is all or
  // nothing, so a failure leaves the run untouched and it can go back on its
  // list as-is.
  if (!page_map_->SetRange(run->start_page, pages, run)) {
    DropLocked(tail);
    PushFront(*ListFor(exact_lists_, large_lists_, run_pages), run);
    free_pages_ += run_pages;
    return nullptr;
  }

  // Mark the prefix in use *before* the tail is freed: InsertFreeLocked merges
  // with free neighbours, so a stale kFree here would let the tail merge
  // straight back into the prefix.
  run->page_count = static_cast<uint32_t>(pages);
  run->location = SpanLocation::kInUse;
  tail->location = SpanLocation::kFree;
  InsertFreeLocked(tail);
  return run;
}

void PageHeap::ClearReleasedFlag(Span* span) {
  if ((span->flags & kSpanFlagReleased) != 0) {
    span->flags &= static_cast<uint16_t>(~kSpanFlagReleased);
    if (released_pages_ >= span->page_count) {
      released_pages_ -= span->page_count;
    } else {
      released_pages_ = 0;
    }
  }
}

void PageHeap::DropLocked(Span* span) {
  if (span == nullptr) {
    return;
  }
  span_slab_->Deallocate(span);
  if (span_count_ > 0) {
    --span_count_;
  }
}

void PageHeap::InsertFreeLocked(Span* span) {
  // Merge left.
  if (span->start_page > 0) {
    Span* left = page_map_->Get(span->start_page - 1);
    if (left != nullptr && left->location == SpanLocation::kFree &&
        left->start_page + left->page_count == span->start_page) {
      Remove(*ListFor(exact_lists_, large_lists_, left->page_count), left);
      free_pages_ -= left->page_count;
      ClearReleasedFlag(left);
      left->page_count += span->page_count;
      page_map_->SetRange(span->start_page, span->page_count, left);
      DropLocked(span);
      span = left;
    }
  }
  // Merge right.
  Span* right = page_map_->Get(span->start_page + span->page_count);
  if (right != nullptr && right->location == SpanLocation::kFree &&
      right->start_page == span->start_page + span->page_count) {
    Remove(*ListFor(exact_lists_, large_lists_, right->page_count), right);
    free_pages_ -= right->page_count;
    ClearReleasedFlag(right);
    span->page_count += right->page_count;
    page_map_->SetRange(right->start_page, right->page_count, span);
    DropLocked(right);
  }

  // InsertFreeLocked owns the registration invariant: whatever span ends up on
  // a free list must be registered against itself for all of its pages. These
  // pages were registered before, so the node walk only reuses existing nodes
  // and cannot fail for lack of metadata.
  page_map_->SetRange(span->start_page, span->page_count, span);
  span->location = SpanLocation::kFree;
  span->free_list = nullptr;
  span->free_count = 0;
  span->slots = 0;
  span->slot_size = 0;
  span->tail_waste = 0;
  PushFront(*ListFor(exact_lists_, large_lists_, span->page_count), span);
  free_pages_ += span->page_count;
}

void PageHeap::DeallocateSpan(Span* span) {
  if (span == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (span->location == SpanLocation::kFree) {
    // Double free: ignore rather than corrupt the free lists.
    return;
  }

  const size_t bytes = span->page_count * kPageSize;
  if (policy_.munmap_bytes != 0 && bytes >= policy_.munmap_bytes) {
    void* address = PageAddress(span->start_page);
    page_map_->ClearRange(span->start_page, span->page_count);
    if (mapped_pages_ >= span->page_count) {
      mapped_pages_ -= span->page_count;
    }
    munmap(address, bytes);
    DropLocked(span);
    return;
  }

  InsertFreeLocked(span);
  MaybeReleaseLocked();
}

bool PageHeap::ReleaseSpanLocked(Span* span) {
  if ((span->flags & kSpanFlagReleased) != 0) {
    return false;
  }
  const size_t bytes = span->page_count * kPageSize;
  if (!AdviseUnused(PageAddress(span->start_page), bytes)) {
    return false;
  }
  span->flags |= kSpanFlagReleased;
  released_pages_ += span->page_count;
  return true;
}

void PageHeap::SweepFreeListsLocked(size_t keep) {
  // Release the largest runs first: one madvise covers the most pages.
  for (size_t bucket = kLargeBucketCount; bucket-- > 0;) {
    for (Span* span = large_lists_[bucket];
         span != nullptr && free_pages_ - released_pages_ > keep; span = span->next) {
      ReleaseSpanLocked(span);
    }
  }
  for (size_t size = kExactLists; size-- > 1;) {
    for (Span* span = exact_lists_[size];
         span != nullptr && free_pages_ - released_pages_ > keep; span = span->next) {
      ReleaseSpanLocked(span);
    }
  }
}

void PageHeap::MaybeReleaseLocked() {
  const size_t threshold = policy_.threshold_bytes / kPageSize;
  if (free_pages_ <= threshold) {
    // Allocations are eating into the free pool; let the next crossing of the
    // threshold trigger a sweep again.
    if (free_pages_ < sweep_free_pages_) {
      sweep_free_pages_ = free_pages_;
    }
    return;
  }
  // A sweep walks up to kExactLists + kLargeBucketCount lists, so running it on
  // every free would cost more than the free itself. Amortise: sweep once, then
  // again only after free pages have grown by an eighth of the threshold.
  const size_t step = Max(threshold / 8, size_t{1});
  if (sweep_free_pages_ != 0 && free_pages_ < sweep_free_pages_ + step) {
    return;
  }
  sweep_free_pages_ = free_pages_;
  SweepFreeListsLocked(Min(policy_.keep_bytes / kPageSize, free_pages_));
}

size_t PageHeap::ReleaseFreePages() {
  std::lock_guard<std::mutex> lock(mutex_);
  const size_t before = released_pages_;
  sweep_free_pages_ = free_pages_;
  SweepFreeListsLocked(Min(policy_.keep_bytes / kPageSize, free_pages_));
  return (released_pages_ - before) * kPageSize;
}

size_t PageHeap::free_pages() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return free_pages_;
}

size_t PageHeap::mapped_pages() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return mapped_pages_;
}

size_t PageHeap::released_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return released_pages_ * kPageSize;
}

size_t PageHeap::span_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return span_count_;
}

}  // namespace mgkl
