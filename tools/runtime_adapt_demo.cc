#include "mgkl_mempool/memory_pool.h"
#include "memory_pool_internal.h"

#include "base/common.h"
#include "base/stats.h"
#include "config/adaptive_class_policy.h"
#include "config/runtime_class_config.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

    using namespace mgkl;

    const long kWindowOps = 5000;

    struct Phase {
        const char * name;
        size_t request;
    };

    const Phase kPhases[] = {
        {"A-12000", 12000},
        {"B-24100", 24100},
        {"A-12000", 12000},
    };

    struct ChunkResult {
        size_t allocations;
    };

    ChunkResult RunChunk(size_t request, long ops, uint32_t seed) {
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> coin(0, 999);
        std::vector<void *> live;
        live.reserve(64);
        size_t allocations = 0;

        for (long i = 0; i < ops; ++i) {
            if (live.size() < 64 && (live.empty() || coin(rng) < 500)) {
                void * p = MemoryPool::Allocate(request);
                if (p != nullptr) {
                    live.push_back(p);
                    ++allocations;
                }
            } else if (!live.empty()) {
                const size_t k = static_cast<size_t>(rng() % live.size());
                MemoryPool::Deallocate(live[k]);
                live[k] = live.back();
                live.pop_back();
            }
        }

        for (size_t i = 0; i < live.size(); ++i) {
            MemoryPool::Deallocate(live[i]);
        }

        ChunkResult result = {allocations};
        return result;
    }

    class WorkerPool {
    public:
        explicit WorkerPool(int threads)
            : threads_count_(threads), stop_(false), generation_(0), done_(0),
              request_(0), ops_(0), seed_(0), allocations_(static_cast<size_t>(threads), 0) {
            for (int i = 0; i < threads_count_; ++i) {
                workers_.push_back(std::thread([this, i] { WorkerLoop(i); }));
            }
        }

        ~WorkerPool() {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stop_ = true;
                ++generation_;
            }
            start_cv_.notify_all();
            for (size_t i = 0; i < workers_.size(); ++i) {
                workers_[i].join();
            }
        }

        ChunkResult Run(size_t request, long ops, uint32_t seed) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                request_ = request;
                ops_ = ops;
                seed_ = seed;
                done_ = 0;
                ++generation_;
            }
            start_cv_.notify_all();

            std::unique_lock<std::mutex> lock(mutex_);
            done_cv_.wait(lock, [this] { return done_ == threads_count_; });
            size_t total = 0;
            for (size_t i = 0; i < allocations_.size(); ++i) {
                total += allocations_[i];
            }
            ChunkResult result = {total};
            return result;
        }

    private:
        void WorkerLoop(int index) {
            uint64_t seen = 0;
            for (;;) {
                size_t request = 0;
                long ops = 0;
                uint32_t seed = 0;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    start_cv_.wait(lock, [this, seen] { return stop_ || generation_ != seen; });
                    if (stop_) {
                        return;
                    }
                    seen = generation_;
                    request = request_;
                    ops = ops_;
                    seed = seed_;
                }

                const long base = ops / threads_count_;
                const long extra = ops % threads_count_;
                const long my_ops = base + (index < extra ? 1 : 0);
                const ChunkResult result = RunChunk(
                    request, my_ops, seed + static_cast<uint32_t>(index) * 7919u);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    allocations_[static_cast<size_t>(index)] = result.allocations;
                    if (++done_ == threads_count_) {
                        done_cv_.notify_all();
                    }
                }
            }
        }

        int threads_count_;
        bool stop_;
        uint64_t generation_;
        int done_;
        size_t request_;
        long ops_;
        uint32_t seed_;
        std::vector<size_t> allocations_;
        std::vector<std::thread> workers_;
        std::mutex mutex_;
        std::condition_variable start_cv_;
        std::condition_variable done_cv_;
    };

    double LookupNsPerOp(bool runtime) {
        const size_t sizes[] = {16, 24, 40, 96, 256, 1000, 4096, 12000, 24100, 100000};
        const size_t n = sizeof(sizes) / sizeof(sizes[0]);
        const size_t iterations = 2000000;
        volatile size_t sink = 0;

        const auto start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < iterations; ++i) {
            const size_t size = sizes[i % n];
            sink += runtime ? CurrentClassConfig().ClassOf(size) : SizeClasses().ClassOf(size);
        }
        const double ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - start).count();
        (void)sink;
        return ns / static_cast<double>(iterations);
    }

    long ReadVmRssKiB() {
        std::FILE * f = std::fopen("/proc/self/status", "r");
        if (f == nullptr) {
            return 0;
        }
        char line[256];
        long kib = 0;
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            if (std::strncmp(line, "VmRSS:", 6) == 0) {
                kib = std::atol(line + 6);
                break;
            }
        }
        std::fclose(f);
        return kib;
    }

} // namespace

int main(int argc, char ** argv) {
    const char * mode = argc > 1 ? argv[1] : "adaptive";
    const long ops_per_phase = argc > 2 ? std::atol(argv[2]) : 120000;
    int threads = argc > 3 ? std::atoi(argv[3]) : 1;
    if (threads < 1) {
        threads = 1;
    }
    const long window = kWindowOps * threads;
    const bool adaptive = std::strcmp(mode, "adaptive") == 0;

    StatsSnapshot baseline;
    SnapshotAllocatorStats(baseline);
    AdaptiveClassPolicy policy(baseline);
    std::unique_ptr<WorkerPool> pool;
    if (threads > 1) {
        pool.reset(new WorkerPool(threads));
    }

    const size_t total_phases = sizeof(kPhases) / sizeof(kPhases[0]);
    size_t total_allocs = 0;
    long long alloc_ns = 0;
    long long policy_ns = 0;
    size_t changes = 0;

    std::printf("mode=%s phases=%zu ops_per_phase=%ld window=%ld threads=%d\n",
                adaptive ? "adaptive" : "static", total_phases, ops_per_phase, window, threads);

    uint32_t seed = 0x9e3779b9u;
    for (size_t p = 0; p < total_phases; ++p) {
        long remaining = ops_per_phase;
        while (remaining > 0) {
            const long chunk = std::min(remaining, window);
            const auto start = std::chrono::steady_clock::now();
            const ChunkResult result = pool.get() != nullptr
                                           ? pool->Run(kPhases[p].request, chunk, seed++)
                                           : RunChunk(kPhases[p].request, chunk, seed++);
            alloc_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start).count();
            total_allocs += result.allocations;
            remaining -= chunk;

            if (adaptive) {
                const auto policy_start = std::chrono::steady_clock::now();
                StatsSnapshot current;
                SnapshotAllocatorStats(current);
                const AdaptivePolicyDecision decision = policy.Observe(current);
                policy_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - policy_start).count();
                if (decision.action == kInsertClass) {
                    ++changes;
                    std::printf("policy: gen=%u insert size=%zu avg=%.1f waste=%.1f%%\n",
                                decision.generation, decision.class_size,
                                decision.average_request, decision.waste_percent);
                } else if (decision.action == kRemoveClass) {
                    ++changes;
                    std::printf("policy: gen=%u remove class_id=%zu size=%zu\n",
                                decision.generation, decision.class_id, decision.class_size);
                }
            }
        }
    }

    StatsSnapshot stats;
    SnapshotAllocatorStats(stats);
    const ClassConfigRead config_read;
    const ClassConfigSnapshot & config = config_read.Snapshot();
    uint64_t requested = 0;
    uint64_t class_bytes = 0;
    for (size_t id = 0; id < config.KnownClassCount(); ++id) {
        if (config.SizeOf(id) == 0) {
            continue;
        }
        requested += stats.requested_bytes[id];
        class_bytes += stats.allocs[id] * static_cast<uint64_t>(config.SizeOf(id));
    }

    const double waste = requested == 0 ? 0.0
                                        : (static_cast<double>(class_bytes - requested) * 100.0 /
                                           static_cast<double>(requested));
    const double alloc_ms = static_cast<double>(alloc_ns) / 1e6;
    const double policy_ms = static_cast<double>(policy_ns) / 1e6;
    const double mops = alloc_ms > 0.0
                            ? (static_cast<double>(total_allocs) / 1e6) / (alloc_ms / 1000.0)
                            : 0.0;

    std::printf("result mode=%s generation=%u active_classes=%zu changes=%zu\n",
                adaptive ? "adaptive" : "static", config.generation,
                static_cast<size_t>(config.active_count), changes);
    std::printf("perf alloc_ms=%.2f policy_ms=%.3f alloc_mops=%.2f rss_kib=%ld\n",
                alloc_ms, policy_ms, mops, ReadVmRssKiB());
    std::printf("frag requested_bytes=%llu class_bytes=%llu waste_pct=%.2f\n",
                static_cast<unsigned long long>(requested),
                static_cast<unsigned long long>(class_bytes), waste);
    const double static_lookup = LookupNsPerOp(false);
    const double runtime_lookup = LookupNsPerOp(true);
    std::printf("lookup static_ns=%.2f runtime_ns=%.2f delta_ns=%.2f\n",
                static_lookup, runtime_lookup, runtime_lookup - static_lookup);
    return 0;
}
