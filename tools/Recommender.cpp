// Offline recommender (C15b): runs synthetic workloads against a fresh Pool,
// then translates PoolStats counters into concrete size-class and policy
// suggestions.
//
// The library itself obeys a no-heap/no-exception rule; this tool analyses a
// pool from the outside, so it may use the full standard library.
//
// The rules below are deliberately conservative: every suggestion quotes the
// counters that produced it, and a class with clean numbers gets "ok". A
// human decides whether to apply anything to the table or the policies.

#include "Pool.hpp"
#include "SizeClassTable.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace mgkl;

namespace {

    struct Workload {
        const char * name;
        const char * blurb;
        unsigned liveCap;
        double freeProb;
        std::function<size_t(std::mt19937 &)> gen;
    };

    size_t round8Up(size_t v) {
        return (v + 7) & ~static_cast<size_t>(7);
    }

    // Dominated by 24 B with a 96 B background: the textbook hot class.
    size_t pickHotSmall(std::mt19937 & rng) {
        std::uniform_int_distribution<int> d(0, 99);
        return d(rng) < 85 ? 24 : 96;
    }

    // 70% of requests land at 33 B (40 B class, 17.5% waste), plus a rare
    // 65000 B class and generic 400 B traffic.
    size_t pickSkewFrag(std::mt19937 & rng) {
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

    // Three point masses on awkward spots of the ladder (24 B hot, 25800 B
    // just above a class boundary, 61000 B rare) over a uniform background
    // that lights up dozens of classes.
    size_t pickSpiky(std::mt19937 & rng) {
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
    size_t pickLogUniform(std::mt19937 & rng) {
        std::uniform_real_distribution<double> u(0.0, 1.0);
        const double lo = std::log(8.0);
        const double hi = std::log(1048576.0);
        return static_cast<size_t>(std::exp(lo + u(rng) * (hi - lo)));
    }

    // Uniform small sizes with a big per-thread working set, meant to
    // exercise cross-thread drains and refills.
    size_t pickChurn(std::mt19937 & rng) {
        std::uniform_int_distribution<size_t> d(8, 512);
        return d(rng);
    }

    std::vector<Workload> makeWorkloads() {
        std::vector<Workload> w;

        Workload a;
        a.name = "hot-small";
        a.blurb = "85% 24B, 15% 96B";
        a.liveCap = 24;
        a.freeProb = 0.52;
        a.gen = pickHotSmall;
        w.push_back(a);

        Workload b;
        b.name = "skew-frag";
        b.blurb = "70% 33B (into 40B class), 1% 65000B, rest 400B";
        b.liveCap = 32;
        b.freeProb = 0.55;
        b.gen = pickSkewFrag;
        w.push_back(b);

        Workload sp;
        sp.name = "spiky";
        sp.blurb = "75% 24B, 12% 24100B, 1% 61000B, 12% uniform 500..20000";
        sp.liveCap = 16;
        sp.freeProb = 0.55;
        sp.gen = pickSpiky;
        w.push_back(sp);

        Workload c;
        c.name = "mixed-log";
        c.blurb = "log-uniform 8B..1MiB across all classes + large path";
        c.liveCap = 8;
        c.freeProb = 0.6;
        c.gen = pickLogUniform;
        w.push_back(c);

        Workload d;
        d.name = "churn-threads";
        d.blurb = "uniform 8..512B, 64 live per thread";
        d.liveCap = 64;
        d.freeProb = 0.5;
        d.gen = pickChurn;
        w.push_back(d);

        return w;
    }

    void runWorker(Pool * pool, const Workload & wl, long ops, unsigned seed,
                   unsigned * nullObjects) {
        std::mt19937 rng(0x9e3779b9u ^ (seed * 2654435761u));
        std::uniform_int_distribution<int> coin(0, 999);
        const int freeThresh = static_cast<int>(wl.freeProb * 1000.0);

        std::vector<void *> live;
        live.reserve(wl.liveCap + 1);
        unsigned nulls = 0;

        for (long op = 0; op < ops; ++op) {
            if (live.size() >= wl.liveCap) {
                std::uniform_int_distribution<size_t> idx(0, live.size() - 1);
                const size_t k = idx(rng);
                pool->Deallocate(live[k]);
                live[k] = live.back();
                live.pop_back();
                continue;
            }

            if (!live.empty() && coin(rng) < freeThresh) {
                std::uniform_int_distribution<size_t> idx(0, live.size() - 1);
                const size_t k = idx(rng);
                pool->Deallocate(live[k]);
                live[k] = live.back();
                live.pop_back();
            } else {
                void * p = pool->Allocate(wl.gen(rng));
                if (p == nullptr) {
                    ++nulls;
                } else {
                    live.push_back(p);
                }
            }
        }

        for (size_t i = 0; i < live.size(); ++i) {
            pool->Deallocate(live[i]);
        }

        *nullObjects += nulls;
    }

    struct ClassRow {
        size_t index;
        size_t size;
        uint64_t allocs;
        uint64_t refills;
        uint64_t fetched;
        uint64_t drains;
        uint64_t returned;
        uint64_t peak;
        uint64_t requested;
        double missPct;
        double avgUse;
        double usedFrac;
        double retPct;
        double fragPct;
        double sharePct;
        bool batchExceedsSlots;
    };

    std::string suggest(const ClassRow & r, const SizeClassTable & t, size_t active) {
        std::string out;
        const size_t batch = t.batch[r.index];
        const size_t ceiling = t.ceiling[r.index];
        const size_t slots = t.slots(r.index);

        // Below this sample size the behavioural rules are noise; only the
        // structural ones (batch vs span capacity) still apply.
        const bool enoughSamples = r.allocs >= 100;

        char buf[256];

        // Rare class in a broad workload: the span layout + policy it pins
        // costs more than the rounding it saves. Only trust this when many
        // classes are actually in play (share < 1% then means genuinely
        // sparse) and the class wastes real bytes.
        if (r.batchExceedsSlots) {
            std::snprintf(buf, sizeof(buf),
                          "batch %zu -> %zu (span holds only %zu objects)",
                          static_cast<size_t>(t.batch[r.index]), slots, slots);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        }

        if (enoughSamples && r.sharePct < 1.0 && active >= 8 && r.fragPct > 8.0 &&
            r.index + 1 < t.count) {
            std::snprintf(buf, sizeof(buf),
                          "merge into class %zu (%zu B): only %.2f%% of allocs, %.1f%% frag",
                          r.index + 1, static_cast<size_t>(t.sizes[r.index + 1]),
                          r.sharePct, r.fragPct);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        }

        // High-frequency class with real rounding waste: the ladder is too
        // coarse here, not the policy. The pinned table tops out around
        // 11.5% ladder frag, so the trigger sits just under that.
        if (enoughSamples && r.sharePct >= 5.0 && r.fragPct > 9.0 && r.index > 0) {
            const size_t avgReq = r.requested / (r.allocs ? r.allocs : 1);
            size_t mid = round8Up((avgReq + r.size) / 2);
            if (mid < r.size && mid > static_cast<size_t>(t.sizes[r.index - 1])) {
                std::snprintf(buf, sizeof(buf),
                              "insert intermediate class ~%zu B: %.1f%% frag on %.1f%% of allocs",
                              mid, r.fragPct, r.sharePct);
                if (!out.empty()) {
                    out += "; ";
                }
                out += buf;
            }
        }

        // Batches get consumed before the next refill and misses stay high:
        // a larger batch trades one central trip for several local hits.
        if (enoughSamples && r.usedFrac > 0.85 && r.missPct > 25.0 && batch < slots) {
            const size_t next = batch * 2 < slots ? batch * 2 : slots;
            std::snprintf(buf, sizeof(buf), "batch %zu -> %zu (miss %.0f%%, use %.0f%%)",
                          batch, next, r.missPct, r.usedFrac * 100.0);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        } else if (!r.batchExceedsSlots && enoughSamples &&
                   r.avgUse < 0.5 * static_cast<double>(batch) && r.missPct < 5.0 && batch > 2) {
            // (when the span cap already fired above, this rule would only
            // repeat or contradict it)
            // Few misses and half the batch unused: shrink the prefetch.
            const size_t next = batch / 2 > 2 ? batch / 2 : 2;
            std::snprintf(buf, sizeof(buf), "batch %zu -> %zu (avg use %.1f/%zu)",
                          batch, next, r.avgUse, batch);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        }

        if (enoughSamples && r.retPct > 50.0 && r.returned > r.allocs / 2 && ceiling > batch) {
            // Objects only visit the thread cache: more ceiling would hoard,
            // halving would still hold the same traffic.
            const size_t next = ceiling / 2 > batch ? ceiling / 2 : batch;
            std::snprintf(buf, sizeof(buf), "ceiling %zu -> %zu (returned %.0f%% of fetched)",
                          ceiling, next, r.retPct);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        } else if (enoughSamples && r.peak >= ceiling && r.missPct > 20.0 && ceiling < batch * 32) {
            // Working set pins the cap and misses stay high: the drain to
            // central then refill round trip shows up as traffic.
            const size_t next = ceiling * 2 < batch * 32 ? ceiling * 2 : batch * 32;
            std::snprintf(buf, sizeof(buf), "ceiling %zu -> %zu (peak at cap, miss %.0f%%)",
                          ceiling, next, r.missPct);
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        }

        // Ceiling far above any observed peak in a broad workload: per-thread
        // RSS the cache could pin but demonstrably never asked for.
        if (enoughSamples && r.sharePct >= 2.0 && active >= 8 && r.peak * 2 < ceiling &&
            ceiling > batch) {
            const size_t next = r.peak * 2 > batch ? r.peak * 2 : batch;
            std::snprintf(buf, sizeof(buf), "ceiling %zu -> %zu (peak only %llu)",
                          ceiling, next, static_cast<unsigned long long>(r.peak));
            if (!out.empty()) {
                out += "; ";
            }
            out += buf;
        }

        if (out.empty()) {
            out = "ok";
        }
        return out;
    }

    void report(const Workload & wl, unsigned threads, long ops, double ms,
                const StatsSnapshot & s, unsigned nulls) {
        const SizeClassTable & t = sizeClasses();

        uint64_t totalAllocs = s.largeAllocs;
        for (size_t i = 0; i < t.count; ++i) {
            totalAllocs += s.allocs[i];
        }

        std::printf("\n==== workload %s ====\n", wl.name);
        std::printf("%s\n%u threads x %ld ops in %.1f ms", wl.blurb, threads, ops, ms);
        if (nulls != 0) {
            std::printf("  (%u null returns)", nulls);
        }
        std::printf("\n");

        std::printf(" cls    size batch  ceil   allocs  miss%%  avgUse used%%   peak  ret%%  frag%%  suggestion\n");

        size_t active = 0;
        for (size_t i = 0; i < t.count; ++i) {
            if (s.allocs[i] > 0) {
                ++active;
            }
        }

        std::vector<std::string> notes;
        size_t spanCapClasses = 0;
        size_t spanCapFirst = 0, spanCapLast = 0;
        for (size_t i = 0; i < t.count; ++i) {
            if (s.allocs[i] == 0) {
                continue;
            }

            ClassRow r;
            r.index = i;
            r.size = t.sizes[i];
            r.allocs = s.allocs[i];
            r.refills = s.refills[i];
            r.fetched = s.fetched[i];
            r.drains = s.drains[i];
            r.returned = s.returned[i];
            r.peak = s.cachedPeak[i];
            r.requested = s.requestedBytes[i];
            r.missPct = 100.0 * static_cast<double>(r.refills) / static_cast<double>(r.allocs);
            r.avgUse = r.refills ? static_cast<double>(r.fetched) / static_cast<double>(r.refills) : 0.0;
            r.usedFrac = r.avgUse / static_cast<double>(t.batch[i]);
            r.retPct = r.fetched ? 100.0 * static_cast<double>(r.returned) / static_cast<double>(r.fetched) : 0.0;
            const double handed = static_cast<double>(r.allocs) * static_cast<double>(r.size);
            r.fragPct = handed > 0.0 ? 100.0 * (1.0 - static_cast<double>(r.requested) / handed) : 0.0;
            r.sharePct = totalAllocs ? 100.0 * static_cast<double>(r.allocs) / static_cast<double>(totalAllocs) : 0.0;
            r.batchExceedsSlots = t.batch[i] > t.slots(i) && t.slots(i) > 0;

            std::printf("%4zu %8zu %5u %6u %9llu %6.1f %7.1f %4.0f %7llu %5.0f %6.1f  ",
                        i, r.size, static_cast<unsigned>(t.batch[i]),
                        static_cast<unsigned>(t.ceiling[i]),
                        static_cast<unsigned long long>(r.allocs), r.missPct, r.avgUse,
                        r.usedFrac * 100.0, static_cast<unsigned long long>(r.peak),
                        r.retPct, r.fragPct);

            const std::string advice = suggest(r, t, active);
            std::printf("%s\n", advice.c_str());

            if (advice != "ok") {
                // The batch-vs-span-capacity finding is structural and
                // identical for a long run of classes: collapse it into one
                // aggregate verdict line instead of ~30 near-duplicates.
                const bool onlySpanCap =
                    r.batchExceedsSlots &&
                    advice.compare(0, 5, "batch") == 0 &&
                    advice.find(";") == std::string::npos;
                if (onlySpanCap) {
                    if (spanCapClasses == 0) {
                        spanCapFirst = i;
                    }
                    spanCapLast = i;
                    ++spanCapClasses;
                } else {
                    char head[48];
                    std::snprintf(head, sizeof(head), "class %zu (%zu B)", i, r.size);
                    notes.push_back(std::string(head) + ": " + advice);
                }
            }
        }

        uint64_t flushTotal = 0;
        for (size_t i = 0; i < t.count; ++i) {
            flushTotal += s.flushes[i];
        }
        std::printf("\nexit flushes: %llu objects; large: allocs=%llu frees=%llu requested=%llu MiB\n",
                    static_cast<unsigned long long>(flushTotal),
                    static_cast<unsigned long long>(s.largeAllocs),
                    static_cast<unsigned long long>(s.largeFrees),
                    static_cast<unsigned long long>(s.largeRequestedBytes / (1024 * 1024)));
        std::printf("page heap: spans %llu acq / %llu rel, mmap %llu / munmap %llu (%llu KiB unmapped), free %llu KiB held, %llu metadata slabs\n",
                    static_cast<unsigned long long>(s.spansAcquired),
                    static_cast<unsigned long long>(s.spansReleased),
                    static_cast<unsigned long long>(s.mmaps),
                    static_cast<unsigned long long>(s.unmmaps),
                    static_cast<unsigned long long>(s.unmappedBytes / 1024),
                    static_cast<unsigned long long>(s.freeBytes / 1024),
                    static_cast<unsigned long long>(s.metadataBlocks));

        if (spanCapClasses > 0) {
            char agg[160];
            std::snprintf(agg, sizeof(agg),
                          "classes %zu..%zu (%zu total): batch exceeds span capacity - "
                          "clamp transferCount to min(transferCount, slots) per class",
                          spanCapFirst, spanCapLast, spanCapClasses);
            notes.insert(notes.begin(), std::string(agg));
        }

        if (notes.empty()) {
            std::printf("verdict: no policy changes suggested\n");
        } else {
            std::printf("verdict:\n");
            for (size_t i = 0; i < notes.size(); ++i) {
                std::printf("  - %s\n", notes[i].c_str());
            }
        }
    }

    void dumpJson(FILE * f, const char * name, const StatsSnapshot & s) {
        const SizeClassTable & t = sizeClasses();
        std::fprintf(f, "{\"workload\":\"%s\",\"classes\":[", name);
        bool first = true;
        for (size_t i = 0; i < t.count; ++i) {
            if (s.allocs[i] == 0) {
                continue;
            }
            std::fprintf(f,
                         "%s{\"class\":%zu,\"size\":%u,\"allocs\":%llu,\"frees\":%llu,"
                         "\"refills\":%llu,\"fetched\":%llu,\"drains\":%llu,\"returned\":%llu,"
                         "\"cached\":%llu,\"cachedPeak\":%llu,\"flushes\":%llu,\"requestedBytes\":%llu}",
                         first ? "" : ",", i, t.sizes[i],
                         (unsigned long long)s.allocs[i], (unsigned long long)s.frees[i],
                         (unsigned long long)s.refills[i], (unsigned long long)s.fetched[i],
                         (unsigned long long)s.drains[i], (unsigned long long)s.returned[i],
                         (unsigned long long)s.cached[i], (unsigned long long)s.cachedPeak[i],
                         (unsigned long long)s.flushes[i],
                         (unsigned long long)s.requestedBytes[i]);
            first = false;
        }
        std::fprintf(f, "],\"large\":%llu,\"largeRequestedBytes\":%llu,\"spansAcquired\":%llu,"
                       "\"spansReleased\":%llu,\"mmaps\":%llu,\"unmmaps\":%llu,"
                       "\"unmappedBytes\":%llu,\"freeBytes\":%llu,\"metadataBlocks\":%llu}\n",
                     (unsigned long long)s.largeAllocs,
                     (unsigned long long)s.largeRequestedBytes,
                     (unsigned long long)s.spansAcquired, (unsigned long long)s.spansReleased,
                     (unsigned long long)s.mmaps, (unsigned long long)s.unmmaps,
                     (unsigned long long)s.unmappedBytes, (unsigned long long)s.freeBytes,
                     (unsigned long long)s.metadataBlocks);
    }

} // namespace

int main(int argc, char ** argv) {
    const char * which = "all";
    unsigned threads = 4;
    long ops = 50000;
    const char * jsonPath = nullptr;
    int positional = 0;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--json") == 0) {
            if (i + 1 >= argc) {
                std::printf("--json needs a path\n");
                return 2;
            }
            jsonPath = argv[++i];
            continue;
        }
        if (positional == 0) {
            which = argv[i];
        } else if (positional == 1) {
            threads = static_cast<unsigned>(std::atoi(argv[i]));
        } else if (positional == 2) {
            ops = std::atol(argv[i]);
        } else {
            std::printf("usage: %s [workload|all] [threads] [ops-per-thread] [--json path]\n",
                        argv[0]);
            return 2;
        }
        ++positional;
    }
    if (threads == 0) {
        threads = 1;
    }

    FILE * json = nullptr;
    if (jsonPath != nullptr) {
        json = std::fopen(jsonPath, "w");
        if (json == nullptr) {
            std::printf("cannot open %s\n", jsonPath);
            return 1;
        }
        std::fprintf(json, "[");
    }

    const std::vector<Workload> workloads = makeWorkloads();
    unsigned * nullSlots = new unsigned[workloads.size()]();
    bool jsonFirst = true;

    for (size_t w = 0; w < workloads.size(); ++w) {
        const Workload & wl = workloads[w];
        if (std::string(which) != "all" && std::string(which) != wl.name) {
            continue;
        }

        Pool * pool = new Pool(); // leaked on purpose: counters stay readable

        std::vector<std::thread> ws;
        const auto t0 = std::chrono::steady_clock::now();
        for (unsigned k = 0; k < threads; ++k) {
            ws.push_back(std::thread(runWorker, pool, std::cref(wl), ops, k,
                                     &nullSlots[w]));
        }
        for (size_t k = 0; k < ws.size(); ++k) {
            ws[k].join();
        }
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0).count();

        StatsSnapshot s;
        pool->SnapshotStats(s);

        report(wl, threads, ops, ms, s, nullSlots[w]);
        if (json != nullptr) {
            if (!jsonFirst) {
                std::fprintf(json, ",");
            }
            jsonFirst = false;
            dumpJson(json, wl.name, s);
        }
    }

    if (json != nullptr) {
        std::fprintf(json, "]\n");
        std::fclose(json);
        std::printf("\njson: %s\n", jsonPath);
    }

    delete[] nullSlots;
    return 0;
}
