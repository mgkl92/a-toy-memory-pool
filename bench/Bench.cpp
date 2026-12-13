// Allocator benchmark harness. One process per (backend, workload, threads)
// configuration: RSS peaks survive deallocation inside a process, so mixing
// backends in one address space would poison the memory column.

#include "MemoryPool.hpp"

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
        FreeFn freeFn;
    };

    void * sysAlloc(size_t s) {
        return std::malloc(s);
    }
    void sysFree(void * p) {
        std::free(p);
    }

    void * poolAlloc(size_t s) {
        return mgkl::MemoryPool::Allocate(s);
    }
    void poolFree(void * p) {
        mgkl::MemoryPool::Deallocate(p);
    }

#if MEMPOOL_WITH_JEMALLOC
    void * jeAlloc(size_t s) {
        return je_malloc(s);
    }
    void jeFree(void * p) {
        je_free(p);
    }
#endif

    Backend backends[] = {
        {"system", sysAlloc, sysFree},
        {"pool", poolAlloc, poolFree},
#if MEMPOOL_WITH_MIMALLOC
        {"mimalloc", mi_malloc, mi_free},
#endif
#if MEMPOOL_WITH_JEMALLOC
        {"jemalloc", jeAlloc, jeFree},
#endif
    };

    uint64_t splitMix64(uint64_t & state) {
        state += 0x9e3779b97f4a7c15ull;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    const size_t kChurnSet = 32;
    const size_t kMixedSizes[5] = {16, 64, 256, 1024, 4096};

    size_t requestSize(const char * workload, size_t op, uint64_t & rng) {
        if (std::strcmp(workload, "small64") == 0) {
            return 64;
        }
        if (std::strcmp(workload, "mixed") == 0) {
            return kMixedSizes[op % 5];
        }
        if (std::strcmp(workload, "churn") == 0) {
            return 1 + static_cast<size_t>(splitMix64(rng) % 512);
        }
        return 512 * 1024; // large
    }

    struct WorkerResult {
        double ms;
        unsigned nulls;
    };

    void runWorker(const Backend & b, const char * workload, long ops,
                   unsigned seed, WorkerResult * out) {
        uint64_t rng = 0x243f6a8885a308d3ull ^ (seed * 0x9e3779b97f4a7c15ull);
        const bool churn = std::strcmp(workload, "churn") == 0;
        std::vector<void *> live;
        if (churn) {
            live.assign(kChurnSet, nullptr);
        }

        const auto t0 = std::chrono::steady_clock::now();
        unsigned nulls = 0;

        for (long op = 0; op < ops; ++op) {
            void * p = b.alloc(requestSize(workload, static_cast<size_t>(op), rng));
            if (p == nullptr) {
                ++nulls;
                continue;
            }
            if (churn) {
                void *& slot = live[static_cast<size_t>(op) % kChurnSet];
                if (slot != nullptr) {
                    b.freeFn(slot);
                }
                slot = p;
            } else {
                b.freeFn(p);
            }
        }

        if (churn) {
            for (size_t i = 0; i < live.size(); ++i) {
                if (live[i] != nullptr) {
                    b.freeFn(live[i]);
                }
            }
        }

        out->ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - t0).count();
        out->nulls = nulls;
    }

    long readVmHwmKiB() {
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
        std::printf("\nworkloads: small64 mixed churn large\n");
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
        workers.push_back(std::thread(runWorker, std::cref(*backend), workload,
                                      ops, k, &results[k]));
    }
    for (size_t k = 0; k < workers.size(); ++k) {
        workers[k].join();
    }
    const double wallMs = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();

    unsigned nulls = 0;
    for (unsigned k = 0; k < threads; ++k) {
        nulls += results[k].nulls;
    }

    const double totalOps = static_cast<double>(threads) * static_cast<double>(ops);
    const double mops = totalOps / (wallMs * 1000.0);  // ops in ms -> Mops/s

    std::printf("%s,%s,%u,%ld,%.1f,%.2f,%ld,%u\n", backend->name, workload,
                threads, ops, wallMs, mops, readVmHwmKiB(), nulls);
    return nulls == 0 ? 0 : 1;
}
