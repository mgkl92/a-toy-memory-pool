#include "mgkl/central_freelist.hpp"

#include <cstddef>

#include "mgkl/config.hpp"
#include "mgkl/page_heap.hpp"
#include "mgkl/page_map.hpp"
#include "mgkl/span.hpp"

namespace mgkl {
namespace {

// Objects carry the free-list link in their first bytes; every class is at
// least kAlignment wide, which is what makes this legal.
inline void* Next(void* object) { return *static_cast<void**>(object); }
inline void SetNext(void* object, void* next) { *static_cast<void**>(object) = next; }

}  // namespace

void CentralFreeList::Init(PageMap* page_map, PageHeap* page_heap, uint16_t size_class,
                           uint32_t slot_size, uint16_t span_pages) {
  page_map_ = page_map;
  page_heap_ = page_heap;
  size_class_ = size_class;
  slot_size_ = slot_size;
  span_pages_ = span_pages;
  const size_t span_bytes = static_cast<size_t>(span_pages) * kPageSize;
  slots_per_span_ = slot_size == 0 ? 0 : static_cast<uint32_t>(span_bytes / slot_size);
  // A class whose span holds no object would make RemoveRange carve empty spans
  // forever, so refuse to initialise instead of leaking pages at run time.
  if (slots_per_span_ == 0) {
    span_pages_ = 0;
    slot_size_ = 0;
    page_map_ = nullptr;
    page_heap_ = nullptr;
  }
}

void CentralFreeList::Link(Span*& list, Span* span, uint32_t& count) {
  span->prev = nullptr;
  span->next = list;
  if (list != nullptr) {
    list->prev = span;
  }
  list = span;
  ++count;
}

void CentralFreeList::Unlink(Span*& list, Span* span, uint32_t& count) {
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
  if (count > 0) {
    --count;
  }
}

void CentralFreeList::AttachToFreeSpans(Span* span) {
  Link(free_spans_, span, free_span_count_);
  free_span_bytes_ += static_cast<size_t>(span->page_count) * kPageSize;
}

void CentralFreeList::DetachFromFreeSpans(Span* span) {
  Unlink(free_spans_, span, free_span_count_);
  const size_t bytes = static_cast<size_t>(span->page_count) * kPageSize;
  free_span_bytes_ = free_span_bytes_ >= bytes ? free_span_bytes_ - bytes : 0;
}

Span* CentralFreeList::NewSpanLocked() {
  Span* span = page_heap_->AllocateSpan(span_pages_);
  if (span == nullptr) {
    return nullptr;
  }
  span->size_class = size_class_;
  span->slot_size = slot_size_;
  span->slots = slots_per_span_;
  span->free_count = slots_per_span_;
  span->tail_waste = static_cast<uint32_t>(static_cast<size_t>(span_pages_) * kPageSize -
                                           static_cast<size_t>(slots_per_span_) * slot_size_);
  span->location = SpanLocation::kCentral;

  auto* base = static_cast<char*>(PageAddress(span->start_page));
  void* head = nullptr;
  for (uint32_t i = slots_per_span_; i-- > 0;) {
    void* object = base + static_cast<size_t>(i) * slot_size_;
    SetNext(object, head);
    head = object;
  }
  span->free_list = head;
  free_objects_ += slots_per_span_;
  ++spans_;
  return span;
}

uint32_t CentralFreeList::RemoveRange(void** head, uint32_t count) {
  *head = nullptr;
  if (count == 0 || !initialized()) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(mutex_);

  uint32_t removed = 0;
  void* first = nullptr;
  void* last = nullptr;

  while (removed < count) {
    Span* span = nonempty_;
    if (span == nullptr) {
      // Reuse a fully free span before asking the page heap for new pages.
      if (free_spans_ != nullptr) {
        span = free_spans_;
        DetachFromFreeSpans(span);
        Link(nonempty_, span, nonempty_count_);
      } else {
        span = NewSpanLocked();
        if (span == nullptr) {
          break;
        }
        Link(nonempty_, span, nonempty_count_);
      }
    }
    if (span->free_list == nullptr) {
      // Nothing to hand out. Either the span is empty, or its bookkeeping drifted
      // from its chain; either way unlink it instead of spinning on a span that
      // can never yield an object.
      Unlink(nonempty_, span, nonempty_count_);
      continue;
    }

    while (removed < count && span->free_list != nullptr) {
      void* object = span->free_list;
      span->free_list = Next(object);
      --span->free_count;
      --free_objects_;
      if (first == nullptr) {
        first = object;
      } else {
        SetNext(last, object);
      }
      last = object;
      ++removed;
    }

    if (span->free_count == 0) {
      Unlink(nonempty_, span, nonempty_count_);
    }
  }

  if (last != nullptr) {
    SetNext(last, nullptr);
  }
  *head = first;
  return removed;
}

void CentralFreeList::AttachLocked(Span* span, void* head, void* tail, uint32_t count) {
  const bool was_empty = span->free_count == 0;
  SetNext(tail, span->free_list);
  span->free_list = head;
  span->free_count += count;
  free_objects_ += count;

  if (span->free_count == span->slots) {
    // Completely free: park it so it can be released. The span keeps its object
    // chain, so pulling it back out makes it immediately allocatable again.
    // This branch must come first and must not touch nonempty_: a span that
    // arrives empty and leaves full would otherwise be linked into both lists,
    // and trimming it would leave nonempty_ pointing at released pages.
    if (!was_empty) {
      Unlink(nonempty_, span, nonempty_count_);
    }
    AttachToFreeSpans(span);
    return;
  }
  if (was_empty) {
    Link(nonempty_, span, nonempty_count_);
  }
}

void CentralFreeList::InsertRange(void* head, uint32_t count) {
  if (head == nullptr || count == 0 || !initialized()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);

  // Walk the chain and switch span whenever the owner changes. Objects from a
  // thread cache are usually contiguous, so this is a handful of iterations.
  void* cursor = head;
  uint32_t remaining = count;
  while (cursor != nullptr) {
    Span* span = page_map_->Get(PageNumber(cursor));
    if (span == nullptr) {
      // Not ours: drop the rest rather than corrupt an unknown span.
      break;
    }
    void* run_tail = cursor;
    uint32_t run_count = 1;
    void* next_object = Next(cursor);
    while (next_object != nullptr && run_count < remaining &&
           page_map_->Get(PageNumber(next_object)) == span) {
      run_tail = next_object;
      ++run_count;
      next_object = Next(next_object);
    }
    AttachLocked(span, cursor, run_tail, run_count);
    remaining -= run_count;
    cursor = next_object;
  }

  TrimFreeSpansLocked();
}

void CentralFreeList::TrimFreeSpansLocked() {
  // Bounded by bytes, not by span count: a class with large spans would
  // otherwise park tens of MiB behind eight parked spans.
  while (free_spans_ != nullptr && free_span_bytes_ > kMaxCachedFreeSpanBytes) {
    Span* span = free_spans_;
    DetachFromFreeSpans(span);
    free_objects_ -= span->free_count;
    if (spans_ > 0) {
      --spans_;
    }
    page_heap_->DeallocateSpan(span);
  }
}

void CentralFreeList::ReleaseFreeSpans() {
  std::lock_guard<std::mutex> lock(mutex_);
  while (free_spans_ != nullptr) {
    Span* span = free_spans_;
    DetachFromFreeSpans(span);
    free_objects_ -= span->free_count;
    if (spans_ > 0) {
      --spans_;
    }
    page_heap_->DeallocateSpan(span);
  }
}

uint32_t CentralFreeList::free_objects() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return free_objects_;
}

uint32_t CentralFreeList::span_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return spans_;
}

}  // namespace mgkl
