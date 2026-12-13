// Allocator benchmark harness. One process per (backend, workload, threads)
// configuration: RSS peaks survive deallocation inside a process, so mixing
// backends in one address space would poison the memory column.

#include "mgkl_mempool/memory_pool.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#if MEMPOOL_WITH_MIMALLOC
#include <mimalloc.h>
#endif

#if MEMPOOL_WITH_JEMALLOC
extern "C" void * je_malloc(size_t size);
extern "C" void je_free(void * ptr);
#endif

namespace {

    typedef void * (*AllocFn)(size_t);
    typedef void (*FreeFn)(void *);

    struct Backend {
        const char * name;
        AllocFn alloc;
        FreeFn free_fn;
    };

    void * SysAlloc(size_t s) {
        return std::malloc(s);
    }
    void SysFree(void * p) {
        std::free(p);
    }

    void * PoolAlloc(size_t s) {
        return mgkl::MemoryPool::Allocate(s);
    }
    void PoolFree(void * p) {
        mgkl::MemoryPool::Deallocate(p);
    }

#if MEMPOOL_WITH_JEMALLOC
    void * JeAlloc(size_t s) {
        return je_malloc(s);
    }
    void JeFree(void * p) {
        je_free(p);
    }
#endif

    Backend backends[] = {
        {"system", SysAlloc, SysFree},
        {"pool", PoolAlloc, PoolFree},
#if MEMPOOL_WITH_MIMALLOC
        {"mimalloc", mi_malloc, mi_free},
#endif
#if MEMPOOL_WITH_JEMALLOC
        {"jemalloc", JeAlloc, JeFree},
#endif
    };

    uint64_t SplitMix64(uint64_t & state) {
        state += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    const size_t kChurnSet = 32;
    const size_t kWebSet = 40;
    const size_t kJsonSet = 200;
    const size_t kEcsSet = 150;
    const size_t kLruSet = 500;
    const size_t kParticleSet = 40;

    size_t LiveSetFor(const char * workload) {
        if (std::strcmp(workload, "json-dom") == 0) return kJsonSet;
        if (std::strcmp(workload, "ecs") == 0) return kEcsSet;
        if (std::strcmp(workload, "web") == 0) return kWebSet;
        if (std::strcmp(workload, "lru-cache") == 0) return kLruSet;
        if (std::strcmp(workload, "particle") == 0) return kParticleSet;
        if (std::strcmp(workload, "small-multi") == 0) return 200;
        if (std::strcmp(workload, "s64-live") == 0) return 200;
        return kChurnSet;
    }
    const size_t kMixedSizes[5] = {16, 64, 256, 1024, 4096};

    // App-shaped distributions (mirror tools/WorkloadDemo intent, but drawn
    // from the same split-mix stream so every backend sees identical size
    // sequences).

    size_t PickJson(uint64_t & rng) {  // JSON -> DOM, <1% long-text tail
        static const size_t w[9] = {8, 16, 24, 32, 48, 64, 96, 128, 256};
        static const int freq[9] = {14, 22, 18, 16, 10, 8, 6, 4, 2};  // sum 100
        if (SplitMix64(rng) % 256 == 0) {
            return 4096;  // ~0.4% long string/number blob
        }
        const uint64_t r = SplitMix64(rng) % 100;
        unsigned acc = 0;
        for (size_t i = 0; i < 9; ++i) {
            acc += static_cast<unsigned>(freq[i]);
            if (r < acc) {
                return w[i];
            }
        }
        return w[8];
    }

    size_t PickEcs(uint64_t & rng) {   // entity-component system
        const uint64_t r = SplitMix64(rng) % 100;
        if (r < 40) return 16;
        if (r < 70) return 32;
        if (r < 85) return 64;
        if (r < 95) return 128;
        if (r < 98) return 8192;
        return 65536;
    }

    size_t PickWeb(uint64_t & rng) {   // request buffers + log-bucketed bodies
        const uint64_t r = SplitMix64(rng) % 100;
        if (r < 25) return 24;
        if (r < 45) return 40;
        if (r < 60) return 56;
        if (r < 85) return 1536;
        const uint64_t k = SplitMix64(rng) % 6;   // 1K..32K, no libm on the path
        return 1024ull << k;
    }

    size_t PickLru(uint64_t & rng) {
        const uint64_t r = SplitMix64(rng) % 100;
        if (r < 30) return 24;
        if (r < 55) return 40;
        if (r < 75) return 48;
        if (r < 90) return 512;
        if (r < 97) return 4096;
        return 16384;
    }

    size_t PickSmallMulti(uint64_t & rng) {  // json small classes, no 4K tail
        static const size_t w[9] = {8, 16, 24, 32, 48, 64, 96, 128, 256};
        static const int freq[9] = {14, 22, 18, 16, 10, 8, 6, 4, 2};
        const uint64_t r = SplitMix64(rng) % 200;
        unsigned acc = 0;
        for (size_t i = 0; i < 9; ++i) {
            acc += static_cast<unsigned>(freq[i]);
            if (r < acc) return w[i];
        }
        return w[8];
    }

    size_t PickParticle(uint64_t & rng) {
        const uint64_t r = SplitMix64(rng) % 1000;
        if (r < 985) return 64;
        if (r < 995) return 262144;
        return 1048576;
    }

    size_t RequestSize(const char * workload, size_t op, uint64_t & rng) {
        if (std::strcmp(workload, "small64") == 0) {
            return 64;
        }
        if (std::strcmp(workload, "mixed") == 0) {
            return kMixedSizes[op % 5];
        }
        if (std::strcmp(workload, "churn") == 0) {
            return 1 + static_cast<size_t>(SplitMix64(rng) % 512);
        }
        if (std::strcmp(workload, "json-dom") == 0) {
            return PickJson(rng);
        }
        if (std::strcmp(workload, "ecs") == 0) {
            return PickEcs(rng);
        }
        if (std::strcmp(workload, "web") == 0) {
            return PickWeb(rng);
        }
        if (std::strcmp(workload, "lru-cache") == 0) {
            return PickLru(rng);
        }
        if (std::strcmp(workload, "particle") == 0) {
            return PickParticle(rng);
        }
        if (std::strcmp(workload, "small-multi") == 0) {
            return PickSmallMulti(rng);
        }
        if (std::strcmp(workload, "s64-live") == 0) {
            return 64;
        }
        return 512 * 1024; // large
    }

    struct WorkerResult {
        double ms;
        unsigned nulls;
    };

    void RunWorker(const Backend & b, const char * workload, long ops,
                   unsigned seed, WorkerResult * out) {
        uint64_t rng = 0x243f6a8885a308d3ull ^ (seed * 0x9e3779b97f4a7c15ull);
        const size_t set_cap = LiveSetFor(workload);
        const bool bounded = std::strcmp(workload, "churn") == 0 ||
                             std::strcmp(workload, "small-multi") == 0 ||
                             std::strcmp(workload, "s64-live") == 0 ||
                             std::strcmp(workload, "json-dom") == 0 ||
                             std::strcmp(workload, "ecs") == 0 ||
                             std::strcmp(workload, "web") == 0 ||
                             std::strcmp(workload, "lru-cache") == 0 ||
                             std::strcmp(workload, "particle") == 0;
        std::vector<void *> live;
        if (bounded) {
            live.assign(set_cap, nullptr);
        }

        const auto t0 = std::chrono::steady_clock::now();
        unsigned nulls = 0;

        for (long op = 0; op < ops; ++op) {
            void * p = b.alloc(RequestSize(workload, static_cast<size_t>(op), rng));
            if (p == nullptr) {
                ++nulls;
                continue;
            }
            if (bounded) {
                void *& slot = live[static_cast<size_t>(op) % set_cap];
                if (slot != nullptr) {
                    b.free_fn(slot);
                }
                slot = p;
            } else {
                b.free_fn(p);
            }
        }

        if (bounded) {
            for (size_t i = 0; i < live.size(); ++i) {
                if (live[i] != nullptr) {
                    b.free_fn(live[i]);
                }
            }
        }

        out->ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - t0).count();
        out->nulls = nulls;
    }

    long ReadVmHwmKiB() {
        FILE * f = std::fopen("/proc/self/status", "r");
        if (f == nullptr) {
            return -1;
        }
        char line[256];
        long kib = -1;
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            if (std::strncmp(line, "VmHWM:", 6) == 0) {
                kib = std::atol(line + 6);
                break;
            }
        }
        std::fclose(f);
        return kib;
    }

} // namespace

int main(int argc, char ** argv) {
    if (argc < 3) {
        std::printf("usage: %s <backend> <workload> [threads] [ops-per-thread]\n", argv[0]);
        std::printf("backends:");
        for (size_t i = 0; i < sizeof(backends) / sizeof(backends[0]); ++i) {
            std::printf(" %s", backends[i].name);
        }
        std::printf("\nworkloads: small64 mixed churn large json-dom ecs web lru-cache particle\n");
        return 2;
    }

    Backend * backend = nullptr;
    for (size_t i = 0; i < sizeof(backends) / sizeof(backends[0]); ++i) {
        if (std::strcmp(argv[1], backends[i].name) == 0) {
            backend = &backends[i];
        }
    }
    if (backend == nullptr) {
        std::printf("unknown backend %s\n", argv[1]);
        return 2;
    }

    const char * workload = argv[2];
    unsigned threads = argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 1;
    long ops = argc > 4 ? std::atol(argv[4]) : 1000000;
    if (threads == 0) {
        threads = 1;
    }

    std::vector<WorkerResult> results(threads);
    std::vector<std::thread> workers;

    const auto t0 = std::chrono::steady_clock::now();
    for (unsigned k = 0; k < threads; ++k) {
        workers.push_back(std::thread(RunWorker, std::cref(*backend), workload,
                                      ops, k, &results[k]));
    }
    for (size_t k = 0; k < workers.size(); ++k) {
        workers[k].join();
    }
    const double wall_ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();

    unsigned nulls = 0;
    for (unsigned k = 0; k < threads; ++k) {
        nulls += results[k].nulls;
    }

    const double total_ops = static_cast<double>(threads) * static_cast<double>(ops);
    const double mops = total_ops / (wall_ms * 1000.0);  // ops in ms -> Mops/s

    std::printf("%s,%s,%u,%ld,%.1f,%.2f,%ld,%u\n", backend->name, workload,
                threads, ops, wall_ms, mops, ReadVmHwmKiB(), nulls);
    return nulls == 0 ? 0 : 1;
}
