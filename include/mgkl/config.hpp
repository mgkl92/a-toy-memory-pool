// Compile-time configuration. Anything here is part of the ABI: changing a
// value here changes struct layouts, so it is deliberately not runtime
// configurable (see docs/pool-design.md 2.2.2).
#pragma once

#include <cstddef>
#include <cstdint>

namespace mgkl {

// The logical page is the OS page. mmap returns OS-page-aligned addresses, so
// page accounting never needs a trim/alignment fixup.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr int kPageShift = 14;  // Apple Silicon: 16 KiB
#else
inline constexpr int kPageShift = 12;  // x86-64 / Linux: 4 KiB
#endif
inline constexpr size_t kPageSize = size_t{1} << kPageShift;

// Smallest allocation granularity, and the alignment granted to every request
// of at least kMinAlign bytes (16 B keeps SSE-class types happy).
inline constexpr size_t kAlignment = 8;
inline constexpr size_t kMinAlign = 16;

// Requests above this size bypass the size classes entirely.
inline constexpr size_t kMaxSmallSize = 256 * 1024;

// Upper bound on size classes. Arrays in the thread cache / central free lists
// are sized from this, so a custom table can never change the layout.
// Index 0 is reserved: it means "not a size class" (large object / invalid).
inline constexpr int kMaxClasses = 128;
inline constexpr int kLargeClass = 0;

// Span size cap, in pages.
inline constexpr size_t kMaxSpanPages = 256;

// Batch transferred between thread cache and central free list.
inline constexpr size_t kTransferBytes = 64 * 1024;
inline constexpr size_t kMinTransferObjects = 2;
inline constexpr size_t kMaxTransferObjects = 32;

// Per-thread, per-class cache ceiling. A thread only grows a class cache when
// it actually drains, and never past this many bytes: with whole-batch frees
// (the batch workload) a small ceiling turns every free into a locked trip to
// the central list, which cost 52 ns/op against 4.6 ns/op with 64 KiB.
inline constexpr size_t kThreadCacheBytesPerClass = 64 * 1024;
// Hard object-count cap on top of the byte cap, so tiny classes stay bounded.
inline constexpr size_t kMaxLengthFactor = 32;

// Bytes of completely free spans a central free list may park per class before
// handing them back to the page heap. A count based limit would pin tens of MiB
// for classes whose spans are hundreds of pages.
inline constexpr size_t kMaxCachedFreeSpanBytes = 64 * 1024;

// Size lookup table granularity for classes above 1 KiB. The table covers
// every size with this resolution, so custom tables must land on the grid.
inline constexpr size_t kIndexGranularity = 128;
inline constexpr size_t kIndexSmallMax = 1024;

// Page heap policy. Fixed at construction (init time), not mutable while the
// heap is live: changing the release policy mid-flight would let a release run
// race with an allocation decision.
inline constexpr size_t kMaxExactFreePages = 128;
inline constexpr int kMinLargeBucketShift = 7;  // 128 pages
inline constexpr size_t kLargeBucketCount = 16;
inline constexpr size_t kDefaultReleaseThresholdBytes = 64 * 1024 * 1024;
inline constexpr size_t kDefaultKeepFreeBytes = 4 * 1024 * 1024;
inline constexpr size_t kDefaultMunmapBytes = 4 * 1024 * 1024;
// Absolute cap on a single run: 2^25 pages is 512 GiB with 16 KiB pages.
inline constexpr size_t kMaxSpanPagesAbsolute = size_t{1} << 25;

// Span flags.
inline constexpr uint16_t kSpanFlagReleased = 1u << 0;
inline constexpr uint16_t kSpanFlagSampled = 1u << 1;

inline uintptr_t PageNumber(const void* address) {
  return reinterpret_cast<uintptr_t>(address) >> kPageShift;
}
inline void* PageAddress(uintptr_t page) {
  return reinterpret_cast<void*>(page << kPageShift);
}

constexpr int LgFloor(size_t n) {
  int lg = 0;
  while (n > 1) {
    n >>= 1;
    ++lg;
  }
  return lg;
}

// Mirrors tcmalloc's AlignmentForSize(): the step between adjacent classes.
// Above 128 B it is 1/8 of the current power of two, i.e. 1.125x growth, which
// bounds internal fragmentation to 12.5%.
constexpr size_t AlignmentForSize(size_t size) {
  if (size > kMaxSmallSize) {
    return kPageSize;
  }
  if (size >= 128) {
    return size_t{1} << (LgFloor(size) - 3);
  }
  if (size >= kMinAlign) {
    return kMinAlign;
  }
  return kAlignment;
}

constexpr size_t CeilDiv(size_t a, size_t b) { return (a + b - 1) / b; }

constexpr size_t Min(size_t a, size_t b) { return a < b ? a : b; }
constexpr size_t Max(size_t a, size_t b) { return a < b ? b : a; }

}  // namespace mgkl
