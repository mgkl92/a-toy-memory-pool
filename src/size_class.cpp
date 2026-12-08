#include "mgkl/size_class.hpp"

#include <cstdio>
#include <cstring>
#include <thread>

namespace mgkl {
namespace {

// Storage slots. The first three are built once, on first use; the fourth holds
// whatever the caller installed through SetSizeClasses().
constexpr int kFlexibleSlot = 0;
constexpr int kPow2Slot = 1;
constexpr int kCoarseSlot = 2;
constexpr int kCustomSlot = 3;
constexpr int kTableSlots = 4;

SizeClassTable g_tables[kTableSlots];
std::atomic<const SizeClassTable*> g_active{nullptr};
std::atomic<bool> g_sealed{false};
std::atomic<int> g_init_state{0};  // 0 = unbuilt, 1 = building, 2 = ready

void EnsureInit();

// Powers of two. Worst-case internal fragmentation is 100%, which is exactly
// why this table exists: it quantifies "no lookup table at all" against the
// default table.
constexpr uint32_t kPow2Sizes[] = {
    8,      16,     32,     64,     128,    256,    512,     1024,    2048,
    4096,   8192,   16384,  32768,  65536,  131072, 262144,
};

// 1.25x growth above 1 KiB. Deliberately coarse; used to price internal
// fragmentation against table size.
constexpr uint32_t kCoarseSizes[] = {
    8,      16,     24,     32,     48,     64,     80,     96,     112,
    128,    160,    192,    224,    256,    320,    384,    448,    512,
    640,    768,    896,    1024,   1280,   1536,   1792,   2048,   2560,
    3072,   3584,   4096,   5120,   6144,   7168,   8192,   10240,  12288,
    14336,  16384,  20480,  24576,  28672,  32768,  40960,  49152,  57344,
    65536,  81920,  98304,  114688, 131072, 163840, 196608, 229376, 262144,
};

// Fills the size -> class index. Each cell covers a range of sizes; the class
// stored is the first class >= the cell end, which equals "first class >= any
// size in the cell" because every class lands on the cell grid.
void BuildIndexTable(SizeClassTable* table) {
  const uint32_t last = table->sizes[table->count - 1];
  auto first_at_least = [table, last](size_t target) -> uint8_t {
    if (target > last) {
      return static_cast<uint8_t>(kLargeClass);
    }
    for (uint16_t c = 1; c < table->count; ++c) {
      if (table->sizes[c] >= target) {
        return static_cast<uint8_t>(c);
      }
    }
    return static_cast<uint8_t>(kLargeClass);
  };

  for (int cell = 0; cell < kIndexSmallCount; ++cell) {
    const size_t end = static_cast<size_t>(cell) * kAlignment;
    table->index[cell] = first_at_least(end);
  }
  for (int cell = 0; cell < kIndexLargeCount; ++cell) {
    const size_t raw = kIndexSmallMax + kIndexGranularity * (static_cast<size_t>(cell) + 1);
    table->index[kIndexSmallCount + cell] = first_at_least(Min(raw, kMaxSmallSize));
  }
}

// Second pass: batch depends only on the final class size, so it is computed
// after merging is done.
TableStatus FinishTable(SizeClassTable* table) {
  for (uint16_t c = 1; c < table->count; ++c) {
    const ClassLayout layout = DeriveLayout(table->sizes[c]);
    if (layout.pages == 0) {
      return TableStatus::kSpanTooLarge;
    }
    table->pages[c] = layout.pages;
    table->batch[c] = layout.batch;
  }
  table->index[0] = 0;
  BuildIndexTable(table);
  return TableStatus::kOk;
}

void BuildFlexible(SizeClassTable* table) {
  // Same generation loop as tcmalloc: walk the size axis with the step given by
  // AlignmentForSize(), then merge adjacent classes that share a layout.
  uint32_t candidates[kMaxClasses];
  size_t count = 0;
  for (size_t size = kAlignment; size <= kMaxSmallSize;) {
    if (count < kMaxClasses) {
      candidates[count++] = static_cast<uint32_t>(size);
    }
    size += AlignmentForSize(size);
  }
  const TableStatus status =
      BuildTableFromSizes(candidates, count, /*merge_equal_layout=*/true, "flexible", table);
  if (status != TableStatus::kOk) {
    std::fprintf(stderr, "mgkl: built-in table generation failed: %s\n",
                 TableStatusName(status));
  }
}

void BuildSlots() {
  std::memset(&g_tables[kFlexibleSlot], 0, sizeof(SizeClassTable));
  std::memset(&g_tables[kPow2Slot], 0, sizeof(SizeClassTable));
  std::memset(&g_tables[kCoarseSlot], 0, sizeof(SizeClassTable));

  BuildFlexible(&g_tables[kFlexibleSlot]);
  BuildTableFromSizes(kPow2Sizes, sizeof(kPow2Sizes) / sizeof(kPow2Sizes[0]),
                      /*merge_equal_layout=*/false, "pow2", &g_tables[kPow2Slot]);
  BuildTableFromSizes(kCoarseSizes, sizeof(kCoarseSizes) / sizeof(kCoarseSizes[0]),
                      /*merge_equal_layout=*/false, "coarse", &g_tables[kCoarseSlot]);
}

void EnsureInit() {
  int expected = 0;
  if (g_init_state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
    BuildSlots();
    const SizeClassTable* unset = nullptr;
    g_active.compare_exchange_strong(unset, &g_tables[kFlexibleSlot],
                                     std::memory_order_acq_rel);
    g_init_state.store(2, std::memory_order_release);
    return;
  }
  while (g_init_state.load(std::memory_order_acquire) != 2) {
    std::this_thread::yield();
  }
}

}  // namespace

const char* TableStatusName(TableStatus status) {
  switch (status) {
    case TableStatus::kOk: return "ok";
    case TableStatus::kSealed: return "sealed";
    case TableStatus::kTooMany: return "too_many_classes";
    case TableStatus::kNotIncreasing: return "not_increasing";
    case TableStatus::kTooSmall: return "class_too_small";
    case TableStatus::kTooLarge: return "class_too_large";
    case TableStatus::kBadAlignment: return "bad_alignment";
    case TableStatus::kSpanTooLarge: return "span_too_large";
    case TableStatus::kUnknownTable: return "unknown_table";
    case TableStatus::kEmptyTable: return "empty_table";
  }
  return "unknown";
}

ClassLayout DeriveLayout(size_t size) {
  ClassLayout layout;
  if (size == 0 || size > kMaxSmallSize) {
    return layout;
  }

  size_t batch = kTransferBytes / size;
  batch = batch < kMinTransferObjects ? kMinTransferObjects : batch;
  batch = batch > kMaxTransferObjects ? kMaxTransferObjects : batch;
  const size_t min_objects = batch / 4;

  // tcmalloc's span sizing: grow until the tail waste is below 1/8 of the span
  // and the span holds at least a quarter of a transfer batch.
  size_t span_bytes = 0;
  const size_t span_cap = kMaxSpanPages * kPageSize;
  do {
    span_bytes += kPageSize;
    while ((span_bytes % size) > (span_bytes >> 3)) {
      span_bytes += kPageSize;
      if (span_bytes > span_cap) {
        return ClassLayout{};
      }
    }
    if (span_bytes > span_cap) {
      return ClassLayout{};
    }
  } while ((span_bytes / size) < min_objects);

  layout.pages = static_cast<uint16_t>(span_bytes >> kPageShift);
  layout.batch = static_cast<uint8_t>(Min(batch, span_bytes / size));
  return layout;
}

TableStatus BuildTableFromSizes(const uint32_t* sizes, size_t size_count,
                                bool merge_equal_layout, const char* name,
                                SizeClassTable* out) {
  if (out == nullptr) {
    return TableStatus::kEmptyTable;
  }
  if (sizes == nullptr || size_count == 0) {
    return TableStatus::kEmptyTable;
  }
  if (size_count > static_cast<size_t>(kMaxClasses) - 1) {
    return TableStatus::kTooMany;
  }

  uint32_t previous = 0;
  for (size_t i = 0; i < size_count; ++i) {
    const uint32_t size = sizes[i];
    if (size < kAlignment) {
      return TableStatus::kTooSmall;
    }
    if (size > kMaxSmallSize) {
      return TableStatus::kTooLarge;
    }
    if (size <= previous) {
      return TableStatus::kNotIncreasing;
    }
    const size_t grid = size <= kIndexSmallMax ? kAlignment : kIndexGranularity;
    if (size % grid != 0) {
      return TableStatus::kBadAlignment;
    }
    previous = size;
  }

  SizeClassTable table;
  std::memset(&table, 0, sizeof(table));
  table.name = name;
  uint16_t count = 1;

  for (size_t i = 0; i < size_count; ++i) {
    const uint32_t size = sizes[i];
    const ClassLayout layout = DeriveLayout(size);
    if (layout.pages == 0) {
      return TableStatus::kSpanTooLarge;
    }
    if (merge_equal_layout && count > 1) {
      const uint32_t prev_size = table.sizes[count - 1];
      const uint32_t prev_objects = (prev_size == 0)
                                        ? 0
                                        : (table.pages[count - 1] * kPageSize) / prev_size;
      const uint32_t objects = (layout.pages * kPageSize) / size;
      if (layout.pages == table.pages[count - 1] && objects == prev_objects) {
        // Same span layout: keep a single class at the larger size.
        table.sizes[count - 1] = size;
        continue;
      }
    }
    table.sizes[count] = size;
    ++count;
  }
  table.count = count;

  const TableStatus status = FinishTable(&table);
  if (status != TableStatus::kOk) {
    return status;
  }
  *out = table;
  return TableStatus::kOk;
}

const SizeClassTable* ActiveTable() {
  const SizeClassTable* table = g_active.load(std::memory_order_acquire);
  if (table != nullptr) {
    return table;
  }
  EnsureInit();
  return g_active.load(std::memory_order_acquire);
}

TableStatus SelectBuiltinTable(const char* name) {
  EnsureInit();
  if (name == nullptr) {
    return TableStatus::kUnknownTable;
  }
  if (g_sealed.load(std::memory_order_acquire)) {
    return TableStatus::kSealed;
  }
  int slot = -1;
  if (std::strcmp(name, "flexible") == 0) {
    slot = kFlexibleSlot;
  } else if (std::strcmp(name, "pow2") == 0) {
    slot = kPow2Slot;
  } else if (std::strcmp(name, "coarse") == 0) {
    slot = kCoarseSlot;
  }
  if (slot < 0) {
    return TableStatus::kUnknownTable;
  }
  g_active.store(&g_tables[slot], std::memory_order_release);
  return TableStatus::kOk;
}

TableStatus SetSizeClasses(const uint32_t* sizes, size_t size_count) {
  EnsureInit();
  if (g_sealed.load(std::memory_order_acquire)) {
    return TableStatus::kSealed;
  }
  SizeClassTable candidate;
  const TableStatus status =
      BuildTableFromSizes(sizes, size_count, /*merge_equal_layout=*/false, "custom", &candidate);
  if (status != TableStatus::kOk) {
    return status;
  }
  g_tables[kCustomSlot] = candidate;
  g_active.store(&g_tables[kCustomSlot], std::memory_order_release);
  return TableStatus::kOk;
}

bool TableIsSealed() { return g_sealed.load(std::memory_order_acquire); }

void SealTable() { g_sealed.store(true, std::memory_order_release); }

double InternalFragmentationPercent(const SizeClassTable* table) {
  if (table == nullptr || table->count < 3) {
    return 0.0;
  }
  double worst = 1.0;
  for (uint16_t c = 2; c < table->count; ++c) {
    // Below 128 B the first classes are 8 and 16 bytes wide, so any metric
    // dominated by those two cells says nothing about the table's shape.
    if (table->sizes[c - 1] <= 128) {
      continue;
    }
    const double smallest_request_in_class = static_cast<double>(table->sizes[c - 1]) + 1.0;
    const double ratio = static_cast<double>(table->sizes[c]) / smallest_request_in_class;
    if (ratio > worst) {
      worst = ratio;
    }
  }
  return (worst - 1.0) * 100.0;
}

}  // namespace mgkl
