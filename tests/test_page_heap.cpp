#include "mgkl/page_heap.hpp"

#include <algorithm>
#include <vector>

#include "mgkl/metadata_slab.hpp"
#include "mgkl/page_map.hpp"
#include "mgkl/span.hpp"
#include "test_util.hpp"

namespace {

// PageMap nodes are 3 levels of 2^12 pointer slots.
size_t NodeBytes() { return (size_t{1} << mgkl::PageMap::kBits) * sizeof(void*); }

struct Fixture {
  mgkl::MetadataSlab node_slab{"pagemap", NodeBytes()};
  mgkl::MetadataSlab span_slab{"spans", sizeof(mgkl::Span)};
  mgkl::PageMap page_map{&node_slab};
  mgkl::PageHeap heap;

  explicit Fixture(const mgkl::PageReleasePolicy& policy = mgkl::PageReleasePolicy())
      : heap(&page_map, &span_slab, policy) {}
};

// Pages needed to cover `bytes`, at least one.
size_t PagesForBytes(size_t bytes) {
  const size_t pages = (bytes + mgkl::kPageSize - 1) / mgkl::kPageSize;
  return pages == 0 ? 1 : pages;
}

}  // namespace

TEST(page_heap_hands_out_registered_spans) {
  Fixture fixture;
  mgkl::Span* span = fixture.heap.AllocateSpan(1);
  CHECK(span != nullptr);
  CHECK_EQ(span->page_count, 1u);
  CHECK(span->location == mgkl::SpanLocation::kInUse);
  CHECK_EQ(span->size_class, 0u);
  CHECK(fixture.page_map.Get(span->start_page) == span);
  CHECK_EQ(fixture.heap.mapped_pages(), 1u);
  CHECK_EQ(fixture.heap.free_pages(), 0u);
  CHECK_EQ(fixture.heap.span_count(), 1u);

  const uintptr_t start = span->start_page;
  fixture.heap.DeallocateSpan(span);
  CHECK_EQ(fixture.heap.free_pages(), 1u);
  CHECK(fixture.page_map.Get(start) != nullptr);

  mgkl::Span* again = fixture.heap.AllocateSpan(1);
  CHECK(again != nullptr);
  CHECK_EQ(again->start_page, start);
  fixture.heap.DeallocateSpan(again);
}

TEST(page_heap_splits_from_the_low_address) {
  Fixture fixture;
  mgkl::Span* big = fixture.heap.AllocateSpan(64);
  CHECK(big != nullptr);
  const uintptr_t base = big->start_page;
  fixture.heap.DeallocateSpan(big);

  mgkl::Span* small = fixture.heap.AllocateSpan(16);
  CHECK(small != nullptr);
  CHECK_EQ(small->start_page, base);
  CHECK_EQ(small->page_count, 16u);
  // The tail must be free, adjacent, and registered against its own span.
  CHECK_EQ(fixture.heap.free_pages(), 48u);
  mgkl::Span* tail = fixture.page_map.Get(base + 16);
  CHECK(tail != nullptr);
  CHECK(tail->location == mgkl::SpanLocation::kFree);
  CHECK_EQ(tail->page_count, 48u);

  fixture.heap.DeallocateSpan(small);
  // Freeing the prefix must merge it back into the tail.
  CHECK_EQ(fixture.heap.free_pages(), 64u);
  CHECK_EQ(fixture.heap.span_count(), 1u);
  mgkl::Span* merged = fixture.page_map.Get(base);
  CHECK(merged != nullptr);
  CHECK_EQ(merged->page_count, 64u);

  mgkl::Span* whole = fixture.heap.AllocateSpan(64);
  CHECK(whole != nullptr);
  CHECK_EQ(whole->start_page, base);
  fixture.heap.DeallocateSpan(whole);
}

TEST(page_heap_coalesces_both_neighbours) {
  Fixture fixture;
  mgkl::Span* whole = fixture.heap.AllocateSpan(96);
  CHECK(whole != nullptr);
  const uintptr_t base = whole->start_page;
  fixture.heap.DeallocateSpan(whole);

  mgkl::Span* left = fixture.heap.AllocateSpan(8);
  mgkl::Span* middle = fixture.heap.AllocateSpan(8);
  mgkl::Span* right = fixture.heap.AllocateSpan(8);
  CHECK(left != nullptr && middle != nullptr && right != nullptr);
  CHECK_EQ(left->start_page, base);
  CHECK_EQ(middle->start_page, base + 8);
  CHECK_EQ(right->start_page, base + 16);

  fixture.heap.DeallocateSpan(middle);
  fixture.heap.DeallocateSpan(left);   // merges middle into left
  CHECK_EQ(fixture.page_map.Get(base)->page_count, 16u);
  fixture.heap.DeallocateSpan(right);  // merges right into the 16-page run...
  // ...and the 72-page tail beyond it is still free, so the whole 96-page run
  // must be back together in one span.
  CHECK_EQ(fixture.page_map.Get(base)->page_count, 96u);
  CHECK_EQ(fixture.heap.span_count(), 1u);

  mgkl::Span* merged = fixture.heap.AllocateSpan(24);
  CHECK(merged != nullptr);
  CHECK_EQ(merged->start_page, base);
  fixture.heap.DeallocateSpan(merged);
}

TEST(page_heap_conservation_under_random_churn) {
  Fixture fixture;
  uint64_t rng = 0x9e3779b97f4a7c15ull;
  auto next = [&rng]() {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
  };

  std::vector<mgkl::Span*> live;
  size_t live_pages = 0;

  for (int step = 0; step < 4000; ++step) {
    const bool allocate = live.empty() || (next() % 100) < 58;
    if (allocate) {
      const size_t pages = 1 + (next() % 96);
      mgkl::Span* span = fixture.heap.AllocateSpan(pages);
      CHECK(span != nullptr);
      CHECK_EQ(span->page_count, pages);
      live.push_back(span);
      live_pages += pages;
    } else {
      const size_t index = next() % live.size();
      mgkl::Span* span = live[index];
      live_pages -= span->page_count;
      fixture.heap.DeallocateSpan(span);
      live.erase(live.begin() + static_cast<long>(index));
    }

    // Invariant: every mapped page is either in use by a live span or free.
    CHECK_EQ(fixture.heap.mapped_pages(), live_pages + fixture.heap.free_pages());
  }

  // Live spans must never overlap.
  std::vector<std::pair<uintptr_t, uintptr_t>> ranges;
  ranges.reserve(live.size());
  for (mgkl::Span* span : live) {
    ranges.emplace_back(span->start_page, span->start_page + span->page_count);
  }
  std::sort(ranges.begin(), ranges.end());
  size_t overlaps = 0;
  for (size_t i = 1; i < ranges.size(); ++i) {
    if (ranges[i].first < ranges[i - 1].second) {
      ++overlaps;
    }
  }
  CHECK_EQ(overlaps, 0u);

  for (mgkl::Span* span : live) {
    fixture.heap.DeallocateSpan(span);
  }
  CHECK_EQ(fixture.heap.free_pages(), fixture.heap.mapped_pages());
}

TEST(page_heap_releases_free_pages_to_the_os) {
  mgkl::PageReleasePolicy policy;
  policy.threshold_bytes = 256 * 1024;
  policy.keep_bytes = 64 * 1024;
  policy.munmap_bytes = 1ull << 30;  // never unmap in this test
  Fixture fixture(policy);

  std::vector<mgkl::Span*> spans;
  for (int i = 0; i < 4; ++i) {
    mgkl::Span* span = fixture.heap.AllocateSpan(64);
    CHECK(span != nullptr);
    spans.push_back(span);
  }
  const size_t mapped = fixture.heap.mapped_pages();
  for (mgkl::Span* span : spans) {
    fixture.heap.DeallocateSpan(span);
  }
  // Freeing the last run must have pushed free pages past the threshold.
  CHECK_EQ(fixture.heap.free_pages(), mapped);
  CHECK(fixture.heap.released_bytes() > 0);
  // Release works on whole spans, so it can overshoot keep_bytes; it must never
  // claim more released pages than there are free pages.
  CHECK(fixture.heap.released_bytes() <= fixture.heap.free_pages() * mgkl::kPageSize);
  CHECK(mapped == fixture.heap.mapped_pages());

  // Reusing a released run must work and clear the released accounting.
  mgkl::Span* reused = fixture.heap.AllocateSpan(32);
  CHECK(reused != nullptr);
  CHECK((reused->flags & mgkl::kSpanFlagReleased) == 0);
  fixture.heap.DeallocateSpan(reused);
}

TEST(page_heap_unmaps_large_runs_immediately) {
  mgkl::PageReleasePolicy policy;
  policy.munmap_bytes = 1 * 1024 * 1024;  // 1 MiB
  Fixture fixture(policy);

  const size_t pages = PagesForBytes(2 * 1024 * 1024);
  mgkl::Span* span = fixture.heap.AllocateSpan(pages);
  CHECK(span != nullptr);
  const uintptr_t start = span->start_page;
  CHECK_EQ(fixture.heap.mapped_pages(), pages);
  CHECK(fixture.page_map.Get(start) == span);

  fixture.heap.DeallocateSpan(span);
  CHECK_EQ(fixture.heap.mapped_pages(), 0u);
  CHECK_EQ(fixture.heap.free_pages(), 0u);
  CHECK_EQ(fixture.heap.span_count(), 0u);
  // The registration must be gone, otherwise a later allocation could be
  // mistaken for a stale span.
  CHECK(fixture.page_map.Get(start) == nullptr);
}

TEST(page_heap_ignores_double_free) {
  Fixture fixture;
  mgkl::Span* span = fixture.heap.AllocateSpan(8);
  CHECK(span != nullptr);
  fixture.heap.DeallocateSpan(span);
  const size_t free_pages = fixture.heap.free_pages();
  const size_t span_count = fixture.heap.span_count();
  fixture.heap.DeallocateSpan(span);  // must be a no-op, not corruption
  CHECK_EQ(fixture.heap.free_pages(), free_pages);
  CHECK_EQ(fixture.heap.span_count(), span_count);
  mgkl::Span* again = fixture.heap.AllocateSpan(8);
  CHECK(again != nullptr);
  fixture.heap.DeallocateSpan(again);
}

TEST(page_heap_rejects_invalid_sizes) {
  Fixture fixture;
  CHECK(fixture.heap.AllocateSpan(0) == nullptr);
  CHECK(fixture.heap.AllocateSpan(mgkl::kMaxSpanPagesAbsolute + 1) == nullptr);
  CHECK_EQ(fixture.heap.mapped_pages(), 0u);
  fixture.heap.DeallocateSpan(nullptr);  // must not crash
}

TEST(page_heap_serves_large_runs_from_buckets) {
  mgkl::PageReleasePolicy policy;
  policy.munmap_bytes = 1ull << 30;  // keep the 300-page run cached
  Fixture fixture(policy);
  // 300 pages lands in a log2 bucket rather than an exact list.
  mgkl::Span* large = fixture.heap.AllocateSpan(300);
  CHECK(large != nullptr);
  CHECK_EQ(large->page_count, 300u);
  fixture.heap.DeallocateSpan(large);

  // A smaller request must be carved out of the cached 300-page run.
  mgkl::Span* smaller = fixture.heap.AllocateSpan(200);
  CHECK(smaller != nullptr);
  CHECK_EQ(smaller->page_count, 200u);
  CHECK_EQ(fixture.heap.free_pages(), 100u);
  fixture.heap.DeallocateSpan(smaller);
  mgkl::Span* whole = fixture.heap.AllocateSpan(300);
  CHECK(whole != nullptr);
  CHECK_EQ(whole->page_count, 300u);
  fixture.heap.DeallocateSpan(whole);
}
