// Central free list for one size class.
//
// Objects live on span-local free lists; the central list only tracks which
// spans have objects to hand out and which are completely free. Every transfer
// is a null terminated chain plus an explicit object count: the count is never
// derived from a byte size.
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace mgkl {

class PageHeap;
class PageMap;
struct Span;

class CentralFreeList {
 public:
  // Must be called exactly once, before any transfer. `span_pages` is the page
  // count of one span for this class and has to hold at least one object.
  void Init(PageMap* page_map, PageHeap* page_heap, uint16_t size_class,
            uint32_t slot_size, uint16_t span_pages);

  CentralFreeList() = default;
  CentralFreeList(const CentralFreeList&) = delete;
  CentralFreeList& operator=(const CentralFreeList&) = delete;

  // Removes up to `count` objects and returns them as a null terminated chain;
  // the return value is how many were actually removed.
  uint32_t RemoveRange(void** head, uint32_t count);

  // Adds a null terminated chain of `count` objects back.
  void InsertRange(void* head, uint32_t count);

  // Returns every fully free span to the page heap.
  void ReleaseFreeSpans();

  uint32_t free_objects() const;
  uint32_t span_count() const;
  bool initialized() const { return span_pages_ != 0; }

 private:
  Span* NewSpanLocked();
  void AttachLocked(Span* span, void* head, void* tail, uint32_t count);
  static void Link(Span*& list, Span* span, uint32_t& count);
  static void Unlink(Span*& list, Span* span, uint32_t& count);
  void AttachToFreeSpans(Span* span);
  void DetachFromFreeSpans(Span* span);
  void TrimFreeSpansLocked();

  mutable std::mutex mutex_;
  PageMap* page_map_ = nullptr;
  PageHeap* page_heap_ = nullptr;
  uint16_t size_class_ = 0;
  uint32_t slot_size_ = 0;
  uint16_t span_pages_ = 0;
  uint32_t slots_per_span_ = 0;

  Span* nonempty_ = nullptr;    // spans with at least one free object
  uint32_t nonempty_count_ = 0;
  Span* free_spans_ = nullptr;  // spans whose objects all came back
  uint32_t free_span_count_ = 0;
  size_t free_span_bytes_ = 0;  // pages parked by `free_spans_`, in bytes

  uint32_t free_objects_ = 0;
  uint32_t spans_ = 0;
};

}  // namespace mgkl
