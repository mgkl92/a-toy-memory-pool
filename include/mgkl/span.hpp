// Span: a run of pages, either carved into fixed-size objects or handed out
// whole as a large object.
//
// Every span is registered in the PageMap for *each* of its pages, so a free()
// only needs the pointer's page to find its owner.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mgkl {

enum class SpanLocation : uint8_t {
  kFree = 0,      // on a page-heap free list
  kCentral = 1,   // owned by a central free list
  kThread = 2,    // owned by a thread cache
  kInUse = 3,     // objects handed out
  kLarge = 4,     // whole span handed out as one large object
};

struct Span {
  Span* next = nullptr;
  Span* prev = nullptr;
  void* free_list = nullptr;

  uintptr_t start_page = 0;  // first page number, not an address
  uint32_t page_count = 0;
  uint32_t slot_size = 0;    // bytes per object; for large spans, page_count * page size
  uint32_t slots = 0;        // objects carved out of this span
  uint32_t free_count = 0;   // objects currently on free_list
  uint32_t tail_waste = 0;   // bytes at the end of the span that fit no object

  uint16_t size_class = 0;   // 0 == large object
  uint16_t flags = 0;
  SpanLocation location = SpanLocation::kFree;

  // Objects that stay on the span's free list are tracked here so InsertRange
  // can treat the list as intrusive without a length.
  uint32_t in_span_free() const { return free_count; }
};

static_assert(sizeof(Span) <= 96, "Span should stay cache friendly");

}  // namespace mgkl
