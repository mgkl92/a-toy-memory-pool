// workload_demo: drives synthetic allocation patterns through the PUBLIC
// pool API only, then calls MemoryPool::DumpStats. Pair it with pool_tune:
//
//   workload_demo spiky 4 50000 /tmp/run.txt && pool_tune /tmp/run.txt
//
// It exists so the analyzer has something to chew on without the library
// exposing anything beyond the public header.

#include "mgkl_mempool/memory_pool.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

    struct Workload {
        const char * name;
        const char * blurb;
        unsigned live_cap;
        double free_prob;
        size_t (*gen)(std::mt19937 &);
    };

    // 85% of 24 B, 15% of 96 B: the textbook hot class.
    size_t PickHotSmall(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        return d(rng) < 85 ? 24 : 96;
    }

    // 70% of 33 B requests (40 B class, ~17.5% waste), 1% rare 65000 B.
    size_t PickSkewFrag(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        const int r = d(rng);
        if (r < 70) {
            return 33;
        }
        if (r == 70) {
            return 65000;
        }
        return 400;
    }

    // Point masses on awkward ladder spots over a broad background.
    size_t PickSpiky(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        const int r = d(rng);
        if (r < 75) {
            return 24;
        }
        if (r < 87) {
            return 24100;
        }
        if (r == 87) {
            return 61000;
        }
        std::uniform_int_distribution<size_t> bg(500, 20000);
        return bg(rng);
    }

    // Log-uniform 8 B .. 1 MiB: spans every class and the large path.
    size_t PickLogUniform(std::mt19937 & rng) {
        std::uniform_real_distribution<double> u(0.0, 1.0);
        const double lo = std::log(8.0);
        const double hi = std::log(1048576.0);
        return static_cast<size_t>(std::exp(lo + u(rng) * (hi - lo)));
    }

    // Uniform small sizes, large per-thread working set: cache traffic.
    size_t PickChurn(std::mt19937 & rng) {
        std::uniform_int_distribution<size_t> d(8, 512);
        return d(rng);
    }

    // --- realistic application-shaped patterns --------------------

    // JSON -> DOM: many tiny numbers/keys, medium strings, container nodes,
    // a rare long text value. Hot tail dominated by small classes.
    size_t PickJson(std::mt19937 & rng) {  // JSON -> DOM, <1% long-text tail
        static const size_t w[9] = {8, 16, 24, 32, 48, 64, 96, 128, 256};
        static const int freq[9] = {14, 22, 18, 16, 10, 8, 6, 4, 2};  // sum 100
        if (std::uniform_int_distribution<int>(0,255)(rng) == 0) {
            return 4096;  // ~0.4% long string/number blob
        }
        const int r = std::uniform_int_distribution<int>(0,99)(rng);
        unsigned acc = 0;
        for (size_t i = 0; i < 9; ++i) {
            acc += static_cast<unsigned>(freq[i]);
            if (r < static_cast<unsigned>(acc)) {
                return w[i];
            }
        }
        return w[8];
    }

    // Entity-component system: small fixed component records churn hard;
    // occasional mesh/texture handles are mid-size.
    size_t PickEcs(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        const int r = d(rng);
        if (r < 40) return 16;
        if (r < 70) return 32;
        if (r < 85) return 64;
        if (r < 95) return 128;
        if (r < 98) return 8192;   // mesh handle
        return 65536;              // texture atlas
    }

    // HTTP request handling: header strings, one MTU-sized recv buffer, and
    // a log-normal response body spanning a wide byte range.
    size_t PickWeb(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        const int r = d(rng);
        if (r < 25) return 24;      // interned short key
        if (r < 45) return 40;      // url segment
        if (r < 60) return 56;      // header value
        if (r < 85) return 1536;    // recv buffer (MTU)
        std::uniform_real_distribution<double> u(0.0, 1.0);
        return static_cast<size_t>(1024.0 * std::exp(u(rng) * std::log(64.0))); // 1K..64K body
    }

    // LRU cache of blobs: key + node live together, values cluster at a few
    // sizes. High churn against a bounded working set.
    size_t PickLru(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        const int r = d(rng);
        if (r < 30) return 24;
        if (r < 55) return 40;
        if (r < 75) return 48;
        if (r < 90) return 512;
        if (r < 97) return 4096;
        return 16384;
    }

    // Particle simulation: uniform AoS records (the hot path) plus periodic
    // huge force-field grids that stress the page/span layer.
    size_t PickParticle(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 999);
        const int r = d(rng);
        if (r < 985) return 64;              // particle record
        if (r < 995) return 262144;          // 256K field slab (span boundary)
        return 1048576;                       // 1M field slab
    }

    const Workload kWorkloads[] = {
        {"json-dom", "JSON->DOM: 8..256 weighted + rare 4K", 200, 0.55, PickJson},
        {"ecs", "ECS: 16/32/64/128 components + mesh/texture", 150, 0.5, PickEcs},
        {"web", "HTTP: header sizes + 1536 recv + 1K..64K body", 60, 0.5, PickWeb},
        {"lru-cache", "LRU: keys+nodes 24/40/48 + 512/4K/16K values", 500, 0.52, PickLru},
        {"particle", "particles 64 + periodic 256K/1M grids", 40, 0.45, PickParticle},
        {"hot-small", "85% 24B, 15% 96B", 24, 0.52, PickHotSmall},
        {"skew-frag", "70% 33B, 1% 65000B, rest 400B", 32, 0.55, PickSkewFrag},
        {"spiky", "75% 24B, 12% 24100B, 1% 61000B, 12% bg", 16, 0.55, PickSpiky},
        {"mixed-log", "log-uniform 8B..1MiB", 8, 0.6, PickLogUniform},
        {"churn-threads", "uniform 8..512B, 64 live", 64, 0.5, PickChurn},
    };

    void RunWorker(const Workload & wl, long ops, unsigned seed) {
        std::mt19937 rng(0x9e3779b9u ^ (seed * 2654435761u));
        std::uniform_int_distribution<int> coin(0, 999);
        const int free_thresh = static_cast<int>(wl.free_prob * 1000.0);

        std::vector<void *> live;
        live.reserve(wl.live_cap + 1);

        for (long op = 0; op < ops; ++op) {
            if (live.size() >= wl.live_cap) {
                std::uniform_int_distribution<size_t> idx(0, live.size() - 1);
                const size_t k = idx(rng);
                mgkl::MemoryPool::Deallocate(live[k]);
                live[k] = live.back();
                live.pop_back();
                continue;
            }

            if (!live.empty() && coin(rng) < free_thresh) {
                std::uniform_int_distribution<size_t> idx(0, live.size() - 1);
                const size_t k = idx(rng);
                mgkl::MemoryPool::Deallocate(live[k]);
                live[k] = live.back();
                live.pop_back();
            } else {
                void * p = mgkl::MemoryPool::Allocate(wl.gen(rng));
                if (p != nullptr) {
                    live.push_back(p);
                }
            }
        }

        for (size_t i = 0; i < live.size(); ++i) {
            mgkl::MemoryPool::Deallocate(live[i]);
        }
    }

} // namespace

int main(int argc, char ** argv) {
    const char * which = argc > 1 ? argv[1] : "all";
    unsigned threads = argc > 2 ? static_cast<unsigned>(std::atoi(argv[2])) : 4;
    long ops = argc > 3 ? std::atol(argv[3]) : 50000;
    const char * dump_path = argc > 4 ? argv[4] : nullptr;

    if (threads == 0) {
        threads = 1;
    }

    const size_t n = sizeof(kWorkloads) / sizeof(kWorkloads[0]);
    for (size_t w = 0; w < n; ++w) {
        const Workload & wl = kWorkloads[w];
        if (std::strcmp(which, "all") != 0 && std::strcmp(which, wl.name) != 0) {
            continue;
        }

        std::vector<std::thread> ws;
        const auto t0 = std::chrono::steady_clock::now();
        for (unsigned k = 0; k < threads; ++k) {
            ws.push_back(std::thread(RunWorker, std::cref(wl), ops, k));
        }
        for (size_t k = 0; k < ws.size(); ++k) {
            ws[k].join();
        }
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();

        std::printf("%-14s %u threads x %ld ops: %.1f ms\n", wl.name, threads, ops, ms);
    }

    if (dump_path != nullptr) {
        if (!mgkl::MemoryPool::DumpStats(dump_path)) {
            std::printf("dump failed\n");
            return 1;
        }
        std::printf("dump: %s\n", dump_path);
    }
    return 0;
}
