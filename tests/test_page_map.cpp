#include "mgkl/page_map.hpp"

#include <thread>
#include <vector>

#include "mgkl/metadata_slab.hpp"
#include "mgkl/span.hpp"
#include "test_util.hpp"

namespace {

// PageMap needs an slab whose object size equals sizeof(Node). Node is private,
// so derive the size from the public layout: 3 levels of 2^12 pointer slots.
size_t NodeBytes() {
  return (size_t{1} << mgkl::PageMap::kBits) * sizeof(void*);
}

}  // namespace

TEST(page_map_single_page_roundtrip) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  mgkl::Span span;
  CHECK(map.Get(100) == nullptr);
  CHECK(map.SetRange(100, 1, &span));
  CHECK(map.Get(100) == &span);
  CHECK(map.Get(101) == nullptr);

  map.ClearRange(100, 1);
  CHECK(map.Get(100) == nullptr);
  CHECK(map.bytes_mapped() >= NodeBytes());
}

TEST(page_map_range_covers_every_page) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  mgkl::Span span;
  const uintptr_t start = 12345;
  const uint32_t pages = 64;
  CHECK(map.SetRange(start, pages, &span));
  for (uint32_t i = 0; i < pages; ++i) {
    CHECK(map.Get(start + i) == &span);
  }
  CHECK(map.Get(start + pages) == nullptr);
  CHECK(map.Get(start - 1) == nullptr);
}

TEST(page_map_crosses_radix_boundaries) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  // One page at each level boundary must land in the right leaf. The values are
  // distinct on purpose: registering the same page twice would just overwrite.
  const uintptr_t level1 = mgkl::PageMap::kArity;              // 2^12
  const uintptr_t level2 = uintptr_t{1} << (2 * mgkl::PageMap::kBits);  // 2^24
  const uintptr_t pages[] = {
      0,
      level1 - 1,
      level1,
      level2 - 1,
      level2,
      level2 + level1,
      level2 + level1 + 5,
      mgkl::PageMap::MaxPages() - 1,
  };
  std::vector<mgkl::Span> spans(sizeof(pages) / sizeof(pages[0]));
  for (size_t i = 0; i < spans.size(); ++i) {
    CHECK(map.SetRange(pages[i], 1, &spans[i]));
  }
  for (size_t i = 0; i < spans.size(); ++i) {
    CHECK(map.Get(pages[i]) == &spans[i]);
  }
  // Pages that were never registered stay empty.
  const uintptr_t untouched[] = {1, 2048, level2 + 3, mgkl::PageMap::MaxPages() - 2};
  for (uintptr_t page : untouched) {
    CHECK(map.Get(page) == nullptr);
  }
}

TEST(page_map_rejects_out_of_range_and_empty) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  mgkl::Span span;
  CHECK(!map.SetRange(0, 0, &span));
  CHECK(!map.SetRange(0, 1, nullptr));
  const uintptr_t too_high = mgkl::PageMap::MaxPages();
  CHECK(!map.SetRange(too_high, 1, &span));
  CHECK(map.Get(too_high) == nullptr);
  // A range that starts inside but ends outside must be refused outright.
  CHECK(!map.SetRange(too_high - 1, 2, &span));
  CHECK(map.Get(too_high - 1) == nullptr);
}

TEST(page_map_clear_is_idempotent) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  mgkl::Span span;
  CHECK(map.SetRange(500, 4, &span));
  map.ClearRange(500, 4);
  map.ClearRange(500, 4);
  CHECK(map.Get(500) == nullptr);
  CHECK(map.SetRange(500, 4, &span));
  CHECK(map.Get(503) == &span);
}

TEST(page_map_concurrent_disjoint_ranges) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);

  constexpr int kThreads = 4;
  constexpr int kSpansPerThread = 32;
  std::vector<mgkl::Span> spans(kThreads * kSpansPerThread);

  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      for (int i = 0; i < kSpansPerThread; ++i) {
        const size_t index = static_cast<size_t>(t) * kSpansPerThread + i;
        // Spread across levels so node creation races.
        const uintptr_t page = (static_cast<uintptr_t>(t) << 20) + static_cast<uintptr_t>(i) * 64;
        map.SetRange(page, 32, &spans[index]);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  int wrong = 0;
  for (int t = 0; t < kThreads; ++t) {
    for (int i = 0; i < kSpansPerThread; ++i) {
      const size_t index = static_cast<size_t>(t) * kSpansPerThread + i;
      const uintptr_t page = (static_cast<uintptr_t>(t) << 20) + static_cast<uintptr_t>(i) * 64;
      for (uint32_t offset = 0; offset < 32; ++offset) {
        if (map.Get(page + offset) != &spans[index]) {
          ++wrong;
        }
      }
    }
  }
  CHECK_EQ(wrong, 0);
}

TEST(page_map_node_bytes_accounting) {
  mgkl::MetadataSlab slab("pagemap-nodes", NodeBytes());
  mgkl::PageMap map(&slab);
  CHECK_EQ(map.bytes_mapped(), 0u);

  mgkl::Span span;
  CHECK(map.SetRange(0, 1, &span));
  // root + level1 + leaf
  CHECK_EQ(map.bytes_mapped(), 3 * NodeBytes());

  // A second page in the same leaf must not allocate more nodes.
  CHECK(map.SetRange(1, 1, &span));
  CHECK_EQ(map.bytes_mapped(), 3 * NodeBytes());

  // A page in a different leaf allocates exactly one more node.
  CHECK(map.SetRange(mgkl::PageMap::kArity, 1, &span));
  CHECK_EQ(map.bytes_mapped(), 4 * NodeBytes());
}
