#include <algorithm>
#include <thread>
#include <vector>

#include "mgkl/metadata_slab.hpp"
#include "test_util.hpp"

TEST(metadata_slab_returns_zeroed_distinct_objects) {
  mgkl::MetadataSlab slab("test", 64);
  constexpr size_t kCount = 512;
  std::vector<void*> objects;
  objects.reserve(kCount);
  for (size_t i = 0; i < kCount; ++i) {
    void* object = slab.Allocate();
    CHECK(object != nullptr);
    // Zeroed on every hand-out, including reused slots.
    const auto* bytes = static_cast<const unsigned char*>(object);
    size_t non_zero = 0;
    for (size_t j = 0; j < slab.object_size(); ++j) {
      non_zero += bytes[j] != 0;
    }
    CHECK_EQ(non_zero, 0u);
    objects.push_back(object);
  }

  std::vector<void*> sorted = objects;
  std::sort(sorted.begin(), sorted.end());
  size_t duplicates = 0;
  for (size_t i = 1; i < sorted.size(); ++i) {
    duplicates += sorted[i] == sorted[i - 1];
  }
  CHECK_EQ(duplicates, 0u);
  CHECK_EQ(slab.objects_in_use(), kCount);
  CHECK(slab.bytes_mapped() >= slab.object_size() * kCount);
}

TEST(metadata_slab_reuses_freed_slots) {
  mgkl::MetadataSlab slab("test", 32);
  void* first = slab.Allocate();
  CHECK(first != nullptr);
  slab.Deallocate(first);
  CHECK_EQ(slab.objects_in_use(), 0u);
  void* again = slab.Allocate();
  CHECK(again == first);
  CHECK_EQ(slab.objects_in_use(), 1u);
  slab.Deallocate(again);
}

TEST(metadata_slab_deallocate_null_is_safe) {
  mgkl::MetadataSlab slab("test", 128);
  slab.Deallocate(nullptr);
  CHECK_EQ(slab.objects_in_use(), 0u);
}

TEST(metadata_slab_object_size_floor) {
  // Objects must be able to hold a free-list pointer.
  mgkl::MetadataSlab slab("test", 1);
  CHECK(slab.object_size() >= sizeof(void*));
  void* object = slab.Allocate();
  CHECK(object != nullptr);
  slab.Deallocate(object);
}

TEST(metadata_slab_maps_in_slabs) {
  mgkl::MetadataSlab slab("test", 256);
  const size_t before = slab.bytes_mapped();
  void* first = slab.Allocate();
  CHECK(first != nullptr);
  const size_t after_first = slab.bytes_mapped();
  CHECK(after_first > before);
  // A slab holds many objects, so the next few allocations must not map again.
  for (int i = 0; i < 8; ++i) {
    slab.Allocate();
  }
  CHECK_EQ(slab.bytes_mapped(), after_first);
}

TEST(metadata_slab_thread_safety) {
  mgkl::MetadataSlab slab("test", 48);
  constexpr size_t kThreads = 8;
  constexpr size_t kPerThread = 2000;
  std::vector<std::vector<void*>> allocated(kThreads);
  std::vector<std::thread> threads;
  for (size_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      allocated[t].reserve(kPerThread);
      for (size_t i = 0; i < kPerThread; ++i) {
        allocated[t].push_back(slab.Allocate());
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK_EQ(slab.objects_in_use(), kThreads * kPerThread);

  std::vector<void*> all;
  all.reserve(kThreads * kPerThread);
  for (const std::vector<void*>& per_thread : allocated) {
    all.insert(all.end(), per_thread.begin(), per_thread.end());
  }
  std::sort(all.begin(), all.end());
  size_t duplicates = 0;
  for (size_t i = 1; i < all.size(); ++i) {
    duplicates += all[i] == all[i - 1];
  }
  CHECK_EQ(duplicates, 0u);
}
