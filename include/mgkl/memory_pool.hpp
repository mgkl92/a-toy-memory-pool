// Public allocator API.
//
// Deliberately small and C-compatible under the hood: the pool must be usable
// as the implementation of malloc/operator new (see the override target), so
// nothing here throws and every failure is a nullptr.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mgkl {

const char* Version();

// Returns nullptr on failure (OOM or an absurd size). size == 0 is legal and
// yields a unique pointer.
void* Allocate(size_t size) noexcept;

// Frees without knowing the size: one page-map lookup finds the span.
void Deallocate(void* ptr) noexcept;

// Frees with the size at hand: skips the page-map lookup entirely.
void Deallocate(void* ptr, size_t size) noexcept;

// Bytes usable behind ptr (the size class or the whole large span), 0 if ptr is
// not ours.
size_t UsableSize(void* ptr) noexcept;

// Asks every thread cache to drain and returns free pages to the OS.
void ReleaseFreeMemory();

int64_t LiveBytes();

struct Statistics {
  const char* table_name = "";
  uint16_t class_count = 0;
  int64_t live_bytes = 0;
  size_t thread_cache_bytes = 0;
  size_t cache_count = 0;
  size_t mapped_bytes = 0;        // pages owned by the page heap
  size_t free_pages_bytes = 0;    // pages on page-heap free lists
  size_t released_bytes = 0;      // pages advised away to the OS
  size_t central_free_bytes = 0;  // objects sitting in central free lists
  size_t span_structs = 0;        // live Span bookkeeping records
};

Statistics GetStatistics();

}  // namespace mgkl
