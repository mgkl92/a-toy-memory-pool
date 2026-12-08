#include "mgkl/memory_pool.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

#include "mgkl/config.hpp"
#include "mgkl/size_class.hpp"
#include "test_util.hpp"

namespace {

void Fill(void* ptr, size_t size, unsigned char value) {
  std::memset(ptr, value, size);
}

bool CheckFilled(const void* ptr, size_t size, unsigned char value) {
  const auto* bytes = static_cast<const unsigned char*>(ptr);
  for (size_t i = 0; i < size; ++i) {
    if (bytes[i] != value) {
      return false;
    }
  }
  return true;
}

// Splits a workload across threads and keeps them alive across two phases, so
// cross-thread frees really happen on a different thread than the allocation.
class PhaseBarrier {
 public:
  explicit PhaseBarrier(int parties) : parties_(parties) {}
  void Arrive() {
    arrived_.fetch_add(1, std::memory_order_acq_rel);
    while (arrived_.load(std::memory_order_acquire) % parties_ != 0) {
      std::this_thread::yield();
    }
  }

 private:
  int parties_;
  std::atomic<int> arrived_{0};
};

}  // namespace

TEST(memory_pool_serves_every_size_class) {
  const mgkl::SizeClassTable* table = mgkl::ActiveTable();
  CHECK(table->count > 10);
  for (uint16_t c = 1; c < table->count; ++c) {
    const size_t size = table->sizes[c];
    void* ptr = mgkl::Allocate(size);
    CHECK(ptr != nullptr);
    CHECK(mgkl::UsableSize(ptr) >= size);
    CHECK(mgkl::UsableSize(ptr) <= size * 2);
    CHECK(reinterpret_cast<uintptr_t>(ptr) % mgkl::kAlignment == 0);
    Fill(ptr, size, static_cast<unsigned char>(c));
    CHECK(CheckFilled(ptr, size, static_cast<unsigned char>(c)));
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_boundary_sizes) {
  struct Case {
    size_t request;
    size_t expected_min;
  };
  const Case cases[] = {
      {0, 1},
      {1, 1},
      {8, 8},
      {mgkl::kMaxSmallSize, mgkl::kMaxSmallSize},
      {mgkl::kMaxSmallSize + 1, mgkl::kMaxSmallSize + 1},
      {4 * 1024 * 1024, 4 * 1024 * 1024},
  };
  for (const Case& item : cases) {
    void* ptr = mgkl::Allocate(item.request);
    CHECK(ptr != nullptr);
    if (ptr == nullptr) {
      std::printf("  allocate(%zu) returned null\n", item.request);
      continue;
    }
    CHECK(mgkl::UsableSize(ptr) >= item.expected_min);
    // Touch both ends: large objects must be fully mapped, not lazily short.
    auto* bytes = static_cast<unsigned char*>(ptr);
    bytes[0] = 0x5a;
    bytes[mgkl::UsableSize(ptr) - 1] = 0xa5;
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_reuses_the_last_freed_block) {
  void* first = mgkl::Allocate(64);
  CHECK(first != nullptr);
  mgkl::Deallocate(first);
  void* second = mgkl::Allocate(64);
  CHECK(second == first);
  mgkl::Deallocate(second);
}

TEST(memory_pool_free_without_size) {
  void* ptr = mgkl::Allocate(100);
  CHECK(ptr != nullptr);
  CHECK_EQ(mgkl::UsableSize(ptr), 112u);
  Fill(ptr, 100, 0x11);
  mgkl::Deallocate(ptr);  // no size: resolved through the page map
  // UsableSize on a freed pointer is undefined; accounting is the real check.
  CHECK_EQ(mgkl::LiveBytes(), 0);

  void* large = mgkl::Allocate(3 * 1024 * 1024);
  CHECK(large != nullptr);
  CHECK(mgkl::UsableSize(large) >= 3 * 1024 * 1024);
  mgkl::Deallocate(large);
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_live_bytes_track_allocations) {
  constexpr size_t kCount = 500;
  std::vector<void*> blocks;
  blocks.reserve(kCount);
  for (size_t i = 0; i < kCount; ++i) {
    void* ptr = mgkl::Allocate(1024);
    CHECK(ptr != nullptr);
    Fill(ptr, 1024, 0x33);
    blocks.push_back(ptr);
  }
  const int64_t live = mgkl::LiveBytes();
  CHECK(live >= static_cast<int64_t>(kCount * 1024));
  CHECK(live <= static_cast<int64_t>(kCount * 1024 * 2));

  for (void* ptr : blocks) {
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_large_objects_release_pages) {
  const mgkl::Statistics before = mgkl::GetStatistics();
  void* ptr = mgkl::Allocate(8 * 1024 * 1024);
  CHECK(ptr != nullptr);
  Fill(ptr, 8 * 1024 * 1024, 0x77);
  CHECK(mgkl::GetStatistics().mapped_bytes >= before.mapped_bytes + 8 * 1024 * 1024);

  mgkl::Deallocate(ptr);
  // At or above the munmap threshold the run is returned immediately, so the
  // mapped total must fall back to where it started.
  const mgkl::Statistics after = mgkl::GetStatistics();
  CHECK(after.mapped_bytes <= before.mapped_bytes + mgkl::kPageSize);
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_cross_thread_free) {
  constexpr int kThreads = 4;
  constexpr size_t kPerThread = 400;
  std::vector<void*> shared;
  shared.reserve(kThreads * kPerThread);
  std::mutex shared_mutex;
  PhaseBarrier barrier(kThreads);

  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      std::vector<void*> mine;
      mine.reserve(kPerThread);
      for (size_t i = 0; i < kPerThread; ++i) {
        void* ptr = mgkl::Allocate(128);
        CHECK(ptr != nullptr);
        Fill(ptr, 128, static_cast<unsigned char>(t + 1));
        mine.push_back(ptr);
      }
      {
        std::lock_guard<std::mutex> lock(shared_mutex);
        shared.insert(shared.end(), mine.begin(), mine.end());
      }
      barrier.Arrive();  // both phases run while every thread is alive

      // Each thread frees a strided slice: almost all frees are cross-thread.
      const size_t stride = static_cast<size_t>(kThreads);
      for (size_t i = static_cast<size_t>(t); i < shared.size(); i += stride) {
        mgkl::Deallocate(shared[i]);
      }
      barrier.Arrive();
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
  // Thread caches are unregistered on exit, so only this thread's remains.
  CHECK_EQ(mgkl::GetStatistics().cache_count, 1u);
}

TEST(memory_pool_threads_do_not_leak) {
  for (int round = 0; round < 20; ++round) {
    std::thread worker([] {
      for (int i = 0; i < 200; ++i) {
        void* ptr = mgkl::Allocate(static_cast<size_t>(i % 512) + 1);
        CHECK(ptr != nullptr);
        mgkl::Deallocate(ptr);
      }
    });
    worker.join();
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
  const mgkl::Statistics stats = mgkl::GetStatistics();
  CHECK_EQ(stats.cache_count, 1u);
}

TEST(memory_pool_random_churn_preserves_contents) {
  uint64_t rng = 0x2545f4914f6cdd1dull;
  auto next = [&rng]() {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
  };

  struct Slot {
    void* ptr = nullptr;
    size_t size = 0;
    unsigned char tag = 0;
  };
  std::vector<Slot> slots(512);

  for (int step = 0; step < 20000; ++step) {
    Slot& slot = slots[next() % slots.size()];
    if (slot.ptr != nullptr) {
      CHECK(CheckFilled(slot.ptr, slot.size, slot.tag));
      mgkl::Deallocate(slot.ptr);
      slot.ptr = nullptr;
    } else {
      slot.size = 1 + next() % 4096;
      slot.tag = static_cast<unsigned char>(next() & 0xff);
      slot.ptr = mgkl::Allocate(slot.size);
      CHECK(slot.ptr != nullptr);
      Fill(slot.ptr, slot.size, slot.tag);
    }
  }
  for (Slot& slot : slots) {
    if (slot.ptr != nullptr) {
      CHECK(CheckFilled(slot.ptr, slot.size, slot.tag));
      mgkl::Deallocate(slot.ptr);
    }
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

TEST(memory_pool_statistics_are_consistent) {
  const mgkl::Statistics stats = mgkl::GetStatistics();
  CHECK(stats.table_name != nullptr);
  CHECK(stats.class_count > 10);
  CHECK(stats.live_bytes >= 0);
  // Every page the page heap owns is either live, parked in a thread cache, free
  // in a central list, or free in the heap. Nothing can be counted twice, so the
  // sum of the parts may never exceed the mapped total.
  const size_t accounted = static_cast<size_t>(stats.live_bytes) + stats.thread_cache_bytes +
                           stats.central_free_bytes + stats.free_pages_bytes;
  CHECK(accounted <= stats.mapped_bytes);
  CHECK(stats.released_bytes <= stats.free_pages_bytes);
}

TEST(memory_pool_seals_the_table_on_first_allocation) {
#if defined(__SANITIZE_THREAD__)
  // ThreadSanitizer cannot run a forked child once threads exist, and sealing is
  // process wide and one way, so it has to happen in a child. Covered by the
  // Release and Debug runs instead.
  return;
#endif
  // Sealing is process wide and one way, so probe it in a child.
  const pid_t child = fork();
  if (child == 0) {
    void* ptr = mgkl::Allocate(64);
    if (ptr == nullptr) {
      _exit(2);
    }
    const uint32_t sizes[] = {8, 64};
    const mgkl::TableStatus status = mgkl::SetSizeClasses(sizes, 2);
    _exit(status == mgkl::TableStatus::kSealed ? 0 : 1);
  }
  CHECK(child > 0);
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFEXITED(status));
  CHECK_EQ(WEXITSTATUS(status), 0);
}

// Regression: a span that arrives empty at the central list and leaves full in
// one AttachRange used to be linked into both the nonempty and the free-span
// lists, so trimming it released pages that nonempty_ still pointed at. The
// largest class holds a single object per span, which makes every drain hit
// exactly that transition.
TEST(memory_pool_single_slot_class_round_trips) {
  constexpr size_t kCount = 200;
  std::vector<void*> blocks;
  blocks.reserve(kCount);
  for (size_t i = 0; i < kCount; ++i) {
    void* ptr = mgkl::Allocate(mgkl::kMaxSmallSize);
    CHECK(ptr != nullptr);
    CHECK_EQ(mgkl::UsableSize(ptr), mgkl::kMaxSmallSize);
    Fill(ptr, mgkl::kMaxSmallSize, static_cast<unsigned char>(i & 0xff));
    blocks.push_back(ptr);
  }
  for (void* ptr : blocks) {
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);

  // Every span went back to the page heap; asking again must hand out fresh,
  // non-overlapping memory.
  std::vector<void*> again;
  again.reserve(kCount);
  for (size_t i = 0; i < kCount; ++i) {
    void* ptr = mgkl::Allocate(mgkl::kMaxSmallSize);
    CHECK(ptr != nullptr);
    Fill(ptr, mgkl::kMaxSmallSize, static_cast<unsigned char>(i & 0xff));
    again.push_back(ptr);
  }
  for (size_t i = 0; i < again.size(); ++i) {
    CHECK(CheckFilled(again[i], mgkl::kMaxSmallSize, static_cast<unsigned char>(i & 0xff)));
  }
  for (void* ptr : again) {
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

// Churn across threads with content verification: catches spans being handed
// out twice, which shows up as one thread seeing another thread's bytes.
TEST(memory_pool_multithreaded_churn_keeps_contents) {
  constexpr int kThreads = 4;
  constexpr int kIters = 30000;
  constexpr size_t kSlots = 512;
  std::atomic<int> failures{0};

  auto worker = [&failures](int id) {
    struct Slot {
      void* ptr = nullptr;
      size_t size = 0;
      unsigned char tag = 0;
    };
    std::vector<Slot> table(kSlots);
    uint64_t rng = 0x2545f4914f6cdd1dull * static_cast<uint64_t>(id + 1);
    auto next = [&rng]() {
      rng ^= rng << 13;
      rng ^= rng >> 7;
      rng ^= rng << 17;
      return rng;
    };
    for (int i = 0; i < kIters; ++i) {
      Slot& slot = table[next() % kSlots];
      if (slot.ptr != nullptr) {
        if (!CheckFilled(slot.ptr, slot.size, slot.tag)) {
          failures.fetch_add(1);
        }
        mgkl::Deallocate(slot.ptr, slot.size);
        slot.ptr = nullptr;
      } else {
        slot.size = 16 + next() % 4080;
        slot.tag = static_cast<unsigned char>(next() & 0xff);
        slot.ptr = mgkl::Allocate(slot.size);
        CHECK(slot.ptr != nullptr);
        Fill(slot.ptr, slot.size, slot.tag);
      }
    }
    for (Slot& slot : table) {
      if (slot.ptr != nullptr) {
        if (!CheckFilled(slot.ptr, slot.size, slot.tag)) {
          failures.fetch_add(1);
        }
        mgkl::Deallocate(slot.ptr, slot.size);
      }
    }
  };

  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back(worker, t);
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

// A thread's own live-byte counter dies with its cache. Objects it handed out are
// freed later by other threads, so the residue has to be parked globally or the
// total drifts below zero.
TEST(memory_pool_live_bytes_survive_the_allocating_thread) {
  constexpr size_t kCount = 1000;
  constexpr size_t kSize = 128;
  std::vector<void*> blocks;
  blocks.reserve(kCount);
  {
    std::thread producer([&blocks] {
      for (size_t i = 0; i < kCount; ++i) {
        void* ptr = mgkl::Allocate(kSize);
        CHECK(ptr != nullptr);
        blocks.push_back(ptr);
      }
    });
    producer.join();
  }
  CHECK(mgkl::LiveBytes() >= static_cast<int64_t>(kCount * kSize));
  CHECK_EQ(mgkl::GetStatistics().cache_count, 1u);

  // Frees happen on a thread that never allocated these objects.
  for (void* ptr : blocks) {
    mgkl::Deallocate(ptr);
  }
  CHECK_EQ(mgkl::LiveBytes(), 0);
}

// Large objects size themselves from the page count. A 32 bit slot_size would
// silently wrap above 4 GiB and corrupt the live-byte ledger.
TEST(memory_pool_large_object_accounting_beyond_32_bits) {
  constexpr size_t kRequest = size_t{5} * 1024 * 1024 * 1024;  // 5 GiB, untouched
  const int64_t before = mgkl::LiveBytes();
  void* ptr = mgkl::Allocate(kRequest);
  if (ptr == nullptr) {
    std::printf("  skipping: could not reserve %zu bytes\n", kRequest);
    return;
  }
  const size_t usable = mgkl::UsableSize(ptr);
  CHECK(usable >= kRequest);
  CHECK(usable < kRequest + mgkl::kPageSize);
  CHECK_EQ(mgkl::LiveBytes(), before + static_cast<int64_t>(usable));

  // Above the munmap threshold, so freeing it must give the pages back.
  mgkl::Deallocate(ptr);
  CHECK_EQ(mgkl::LiveBytes(), before);
}
