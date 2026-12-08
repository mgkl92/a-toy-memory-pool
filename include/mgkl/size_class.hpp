// Size classes: the built-in tables plus user-supplied ones.
//
// The table is the only thing that maps a request size to a class; the free
// lists themselves are sized from kMaxClasses and never depend on the table.
// Selection is allowed until the first allocation, then sealed.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "mgkl/config.hpp"

namespace mgkl {

enum class TableStatus {
  kOk = 0,
  kSealed,          // the pool already handed out memory
  kTooMany,         // more classes than kMaxClasses - 1
  kNotIncreasing,   // duplicates or out of order
  kTooSmall,        // a class below kAlignment
  kTooLarge,        // a class above kMaxSmallSize
  kBadAlignment,    // off the 8 B (<= 1 KiB) / 128 B (> 1 KiB) grid
  kSpanTooLarge,    // derived span exceeds kMaxSpanPages
  kUnknownTable,    // SelectBuiltinTable with an unknown name
  kEmptyTable,      // no classes supplied
};

const char* TableStatusName(TableStatus status);

// Lookup table geometry: indices [0, kIndexSmallCount) cover size <= 1 KiB with
// 8-byte resolution, the rest cover (1 KiB, kMaxSmallSize] with kIndexGranularity
// resolution.
inline constexpr int kIndexSmallCount = static_cast<int>(kIndexSmallMax / kAlignment) + 1;
inline constexpr int kIndexLargeCount =
    static_cast<int>((kMaxSmallSize - kIndexSmallMax - 1) / kIndexGranularity) + 1;
inline constexpr int kIndexCount = kIndexSmallCount + kIndexLargeCount;

struct SizeClassTable {
  // sizes[0] is the "large object" sentinel; real classes are 1..count-1.
  uint32_t sizes[kMaxClasses];
  uint16_t pages[kMaxClasses];  // span size, in pages
  uint8_t batch[kMaxClasses];   // objects moved per thread-cache refill/drain
  uint8_t index[kIndexCount];   // size -> class, 0 means "large object"
  uint16_t count = 0;
  const char* name = "";
};

// The table in force. Never null after the first call.
const SizeClassTable* ActiveTable();

// Class of a request; returns kLargeClass (0) when the request must take the
// large-object path. Hot path: one acquire load plus one byte load.
inline uint16_t SizeClassOf(size_t size) {
  // The index table only covers [0, kMaxSmallSize]; anything larger is a large
  // object by definition, and indexing past the table would read garbage and
  // hand a bogus class index to the central free list.
  if (size > kMaxSmallSize) {
    return static_cast<uint16_t>(kLargeClass);
  }
  const SizeClassTable* table = ActiveTable();
  const size_t index =
      size <= kIndexSmallMax
          ? (size + kAlignment - 1) / kAlignment
          : static_cast<size_t>(kIndexSmallCount) +
                (size - kIndexSmallMax - 1) / kIndexGranularity;
  return table->index[index];
}

// Builder used by tests and by SelectBuiltinTable.
//   - explicit sizes: the layout (pages/batch) is derived, and the supplied
//     list is preserved as-is unless merge_equal_layout is set.
TableStatus BuildTableFromSizes(const uint32_t* sizes, size_t size_count,
                                bool merge_equal_layout, const char* name,
                                SizeClassTable* out);

// Select a built-in table: "flexible" (default, 1.125x), "pow2", "coarse".
TableStatus SelectBuiltinTable(const char* name);

// Install a user table. Valid until SealTable()/first allocation.
TableStatus SetSizeClasses(const uint32_t* sizes, size_t size_count);

// True once a custom or built-in selection is frozen.
bool TableIsSealed();
void SealTable();

// Worst-case internal fragmentation of a table, as a percentage. For example a
// table ending a bucket at 1.125x reports 12.5.
double InternalFragmentationPercent(const SizeClassTable* table);

// Exposed for diagnostics and tests: the layout tcmalloc's rules derive.
struct ClassLayout {
  uint16_t pages = 0;
  uint8_t batch = 0;
};
ClassLayout DeriveLayout(size_t size);

}  // namespace mgkl
