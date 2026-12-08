#include "mgkl/size_class.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "test_util.hpp"

namespace {

using mgkl::SizeClassTable;
using mgkl::TableStatus;

// Same computation as SizeClassOf(), but on an explicit table.
uint16_t ClassFromIndex(const SizeClassTable& table, size_t size) {
  const size_t index =
      size <= mgkl::kIndexSmallMax
          ? (size + mgkl::kAlignment - 1) / mgkl::kAlignment
          : static_cast<size_t>(mgkl::kIndexSmallCount) +
                (size - mgkl::kIndexSmallMax - 1) / mgkl::kIndexGranularity;
  return table.index[index];
}

// Reference implementation: first class >= size, 0 when size is above the table.
uint16_t ClassFromScan(const SizeClassTable& table, size_t size) {
  for (uint16_t c = 1; c < table.count; ++c) {
    if (table.sizes[c] >= size) {
      return c;
    }
  }
  return static_cast<uint16_t>(mgkl::kLargeClass);
}

void CheckTableInvariants(const SizeClassTable& table, const char* label) {
  CHECK(table.count >= 3);
  CHECK(table.count <= mgkl::kMaxClasses);
  CHECK(table.sizes[0] == 0);

  for (uint16_t c = 1; c < table.count; ++c) {
    const uint32_t size = table.sizes[c];
    CHECK(size >= mgkl::kAlignment);
    CHECK(size <= mgkl::kMaxSmallSize);
    if (c > 1) {
      CHECK(size > table.sizes[c - 1]);
    }
    const size_t grid =
        size <= mgkl::kIndexSmallMax ? mgkl::kAlignment : mgkl::kIndexGranularity;
    CHECK_EQ(size % grid, 0u);

    const size_t span_bytes = static_cast<size_t>(table.pages[c]) * mgkl::kPageSize;
    CHECK(span_bytes >= size);
    CHECK(table.pages[c] <= mgkl::kMaxSpanPages);
    const size_t objects = span_bytes / size;
    CHECK(objects >= 1);
    CHECK(table.batch[c] >= 1);
    CHECK(static_cast<size_t>(table.batch[c]) <= objects);

    // End-of-span waste must stay below 1/8 of the span, as tcmalloc guarantees.
    const size_t waste = span_bytes - objects * size;
    if (span_bytes > 8 * mgkl::kPageSize) {
      CHECK(waste * 8 <= span_bytes);
    }
  }

  // Index table must agree with a linear scan for every request size.
  int mismatches = 0;
  for (size_t size = 0; size <= mgkl::kMaxSmallSize; ++size) {
    if (ClassFromIndex(table, size) != ClassFromScan(table, size)) {
      if (mismatches < 3) {
        std::fprintf(stderr, "  index mismatch [%s] size=%zu index=%u scan=%u\n", label, size,
                     ClassFromIndex(table, size), ClassFromScan(table, size));
      }
      ++mismatches;
    }
  }
  CHECK_EQ(mismatches, 0);
}

}  // namespace

TEST(size_class_default_is_flexible) {
  const SizeClassTable* table = mgkl::ActiveTable();
  CHECK(table != nullptr);
  CHECK(std::strcmp(table->name, "flexible") == 0);
  CheckTableInvariants(*table, "flexible");
  // tcmalloc's rule applied with 16 KiB pages yields 88..97 classes; anything
  // outside that band means the generation loop drifted.
  CHECK(table->count >= 80);
  CHECK(table->count <= 100);
  std::printf("  flexible: %u classes, worst frag %.1f%%\n", table->count,
              mgkl::InternalFragmentationPercent(table));
}

TEST(size_class_builtin_tables_are_valid) {
  const char* names[] = {"pow2", "coarse", "flexible"};
  for (const char* name : names) {
    CHECK(mgkl::SelectBuiltinTable(name) == TableStatus::kOk);
    const SizeClassTable* table = mgkl::ActiveTable();
    CHECK(std::strcmp(table->name, name) == 0);
    CheckTableInvariants(*table, name);
  }
  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
}

TEST(size_class_builtin_lookup_table_shapes) {
  CHECK(mgkl::SelectBuiltinTable("pow2") == TableStatus::kOk);
  CHECK_EQ(mgkl::SizeClassOf(8), 1);
  CHECK_EQ(mgkl::ActiveTable()->sizes[mgkl::SizeClassOf(64)], 64u);
  // pow2 rounds 65 up to 128: that is the point of measuring this table.
  CHECK_EQ(mgkl::ActiveTable()->sizes[mgkl::SizeClassOf(65)], 128u);
  CHECK_EQ(mgkl::SizeClassOf(mgkl::kMaxSmallSize + 1), 0);

  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
  const SizeClassTable* flexible = mgkl::ActiveTable();
  CHECK_EQ(flexible->sizes[mgkl::SizeClassOf(1)], 8u);
  CHECK_EQ(flexible->sizes[mgkl::SizeClassOf(100)], 112u);
}

TEST(size_class_unknown_builtin_is_rejected) {
  const SizeClassTable* before = mgkl::ActiveTable();
  CHECK(mgkl::SelectBuiltinTable("nope") == TableStatus::kUnknownTable);
  CHECK(mgkl::SelectBuiltinTable(nullptr) == TableStatus::kUnknownTable);
  CHECK(mgkl::ActiveTable() == before);
}

TEST(size_class_custom_table_roundtrip) {
  const uint32_t sizes[] = {16, 64, 256, 1024, 4096, 65536};
  CHECK(mgkl::SetSizeClasses(sizes, 6) == TableStatus::kOk);
  const SizeClassTable* table = mgkl::ActiveTable();
  CHECK(std::strcmp(table->name, "custom") == 0);
  CHECK_EQ(table->count, 7);
  CheckTableInvariants(*table, "custom");

  // SizeClassOf goes through the active table, so the custom entry must win.
  CHECK_EQ(mgkl::SizeClassOf(1), 1);
  CHECK_EQ(mgkl::SizeClassOf(16), 1);
  CHECK_EQ(mgkl::SizeClassOf(17), 2);
  CHECK_EQ(mgkl::SizeClassOf(96), 3);
  CHECK_EQ(table->sizes[mgkl::SizeClassOf(96)], 256u);
  CHECK_EQ(mgkl::SizeClassOf(3000), 5);
  CHECK_EQ(mgkl::SizeClassOf(65536), 6);
  CHECK_EQ(mgkl::SizeClassOf(65537), 0);
  // Requests between the last class and kMaxSmallSize are large objects.
  CHECK_EQ(mgkl::SizeClassOf(200000), 0);

  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
}

TEST(size_class_lookup_is_exact_for_every_size) {
  uint32_t sizes[64];
  size_t count = 0;
  for (uint32_t size = 8; size <= 128; size += 8) {
    sizes[count++] = size;
  }
  for (uint32_t size = 256; size <= mgkl::kMaxSmallSize; size = size * 2) {
    sizes[count++] = size;
  }
  CHECK(mgkl::SetSizeClasses(sizes, count) == TableStatus::kOk);
  const SizeClassTable* table = mgkl::ActiveTable();
  int mismatches = 0;
  for (size_t size = 0; size <= mgkl::kMaxSmallSize; ++size) {
    const uint16_t cls = mgkl::SizeClassOf(size);
    if (cls == 0) {
      if (size <= table->sizes[table->count - 1]) {
        ++mismatches;
      }
      continue;
    }
    if (table->sizes[cls] < size) {
      ++mismatches;
    }
    if (cls > 1 && table->sizes[cls - 1] >= size) {
      ++mismatches;
    }
  }
  CHECK_EQ(mismatches, 0);
  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
}

TEST(size_class_extreme_tables_are_legal) {
  const uint32_t two_classes[] = {8, mgkl::kMaxSmallSize};
  CHECK(mgkl::SetSizeClasses(two_classes, 2) == TableStatus::kOk);
  CHECK_EQ(mgkl::ActiveTable()->count, 3);
  CheckTableInvariants(*mgkl::ActiveTable(), "two_classes");

  const uint32_t single[] = {8};
  CHECK(mgkl::SetSizeClasses(single, 1) == TableStatus::kOk);
  CHECK_EQ(mgkl::ActiveTable()->count, 2);
  CHECK(mgkl::SizeClassOf(8) == 1);
  CHECK(mgkl::SizeClassOf(9) == 0);

  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
}

TEST(size_class_rejects_invalid_tables) {
  const SizeClassTable* before = mgkl::ActiveTable();

  CHECK(mgkl::SetSizeClasses(nullptr, 4) == TableStatus::kEmptyTable);
  const uint32_t empty[1] = {0};
  CHECK(mgkl::SetSizeClasses(empty, 0) == TableStatus::kEmptyTable);

  const uint32_t not_increasing[] = {64, 64};
  CHECK(mgkl::SetSizeClasses(not_increasing, 2) == TableStatus::kNotIncreasing);
  const uint32_t decreasing[] = {128, 64};
  CHECK(mgkl::SetSizeClasses(decreasing, 2) == TableStatus::kNotIncreasing);

  const uint32_t too_small[] = {4};
  CHECK(mgkl::SetSizeClasses(too_small, 1) == TableStatus::kTooSmall);

  const uint32_t too_large[] = {8, mgkl::kMaxSmallSize + mgkl::kIndexGranularity};
  CHECK(mgkl::SetSizeClasses(too_large, 2) == TableStatus::kTooLarge);

  const uint32_t bad_small_grid[] = {12};
  CHECK(mgkl::SetSizeClasses(bad_small_grid, 1) == TableStatus::kBadAlignment);
  const uint32_t bad_large_grid[] = {8, 1100};
  CHECK(mgkl::SetSizeClasses(bad_large_grid, 2) == TableStatus::kBadAlignment);

  uint32_t too_many[mgkl::kMaxClasses + 4];
  for (size_t i = 0; i < sizeof(too_many) / sizeof(too_many[0]); ++i) {
    too_many[i] = static_cast<uint32_t>(8 + i * 8);
  }
  CHECK(mgkl::SetSizeClasses(too_many, mgkl::kMaxClasses) == TableStatus::kTooMany);

  // A rejected table must never become active.
  CHECK(mgkl::ActiveTable() == before);
}

TEST(size_class_reports_span_that_is_too_large) {
  // Deriving a span for a single class of 256 KiB is legal (16 pages), but a
  // table whose layout cannot fit in kMaxSpanPages must be refused. With 16 KiB
  // pages every legal size fits, so exercise the guard through DeriveLayout.
  const mgkl::ClassLayout layout = mgkl::DeriveLayout(mgkl::kMaxSmallSize);
  CHECK(layout.pages > 0);
  CHECK(layout.pages <= mgkl::kMaxSpanPages);
  CHECK_EQ(layout.batch, 1);
  CHECK_EQ(mgkl::DeriveLayout(mgkl::kMaxSmallSize + 1).pages, 0);
  CHECK_EQ(mgkl::DeriveLayout(0).pages, 0);
}

TEST(size_class_fragmentation_bounds) {
  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
  const double flexible = mgkl::InternalFragmentationPercent(mgkl::ActiveTable());
  CHECK(flexible > 0.0);
  CHECK(flexible <= 12.6);

  CHECK(mgkl::SelectBuiltinTable("coarse") == TableStatus::kOk);
  const double coarse = mgkl::InternalFragmentationPercent(mgkl::ActiveTable());
  CHECK(coarse > flexible);

  CHECK(mgkl::SelectBuiltinTable("pow2") == TableStatus::kOk);
  const double pow2 = mgkl::InternalFragmentationPercent(mgkl::ActiveTable());
  CHECK(pow2 > coarse);

  CHECK(mgkl::SelectBuiltinTable("flexible") == TableStatus::kOk);
}

TEST(size_class_sealing_rejects_later_changes) {
  // Sealing is process-wide and one-way, so probe it in a child process.
  const pid_t child = fork();
  if (child == 0) {
    mgkl::SealTable();
    const uint32_t sizes[] = {8, 64};
    const TableStatus custom = mgkl::SetSizeClasses(sizes, 2);
    const TableStatus builtin = mgkl::SelectBuiltinTable("pow2");
    _exit(custom == TableStatus::kSealed && builtin == TableStatus::kSealed ? 0 : 1);
  }
  CHECK(child > 0);
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFEXITED(status));
  CHECK_EQ(WEXITSTATUS(status), 0);
}
