// pool_tune: offline analyzer for mgkl pool stat dumps.
//
// Deliberately standalone: it does not link the pool or include any of its
// headers. Everything it needs - counters AND the table metadata (class
// size, batch, ceiling, slots) - arrives in the dump file written by
// MemoryPool::DumpStats, so the analyzer can run on a machine that never
// built the library.
//
//   usage: pool_tune <dump-file>
//
// Output: per-class metric table plus evidence-cited suggestions.

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

    struct Row {
        int idx = -1;
        uint64_t size = 0, batch = 0, ceiling = 0, slots = 0;
        uint64_t allocs = 0, frees = 0, refills = 0, fetched = 0;
        uint64_t drains = 0, returned = 0, cached = 0, flushes = 0;
        uint64_t requestedBytes = 0, peak = 0;
    };

    struct Dump {
        std::vector<Row> rows;
        uint64_t largeAllocs = 0, largeReq = 0, largeFrees = 0;
        uint64_t spansAcq = 0, spansRel = 0;
        uint64_t mmaps = 0, unmmaps = 0, unmapped = 0, freeBytes = 0, meta = 0;
        int version = 0;
    };

    uint64_t parseU(const char * kv) {
        return std::strtoull(kv, nullptr, 10);
    }

    bool load(const char * path, Dump & d) {
        std::FILE * f = std::fopen(path, "r");
        if (f == nullptr) {
            std::printf("cannot open %s\n", path);
            return false;
        }

        char line[1024];
        while (std::fgets(line, sizeof(line), f) != nullptr) {
            if (std::strncmp(line, "mgkl-pool-stats ", 16) == 0) {
                d.version = std::atoi(line + 16);
            } else if (std::strncmp(line, "class ", 6) == 0) {
                Row r;
                if (std::sscanf(line,
                                "class %d size=%" SCNu64 " batch=%" SCNu64
                                " ceiling=%" SCNu64 " slots=%" SCNu64
                                " allocs=%" SCNu64 " frees=%" SCNu64
                                " refills=%" SCNu64 " fetched=%" SCNu64
                                " drains=%" SCNu64 " returned=%" SCNu64
                                " cached=%" SCNu64 " flushes=%" SCNu64
                                " requested_bytes=%" SCNu64 " cached_peak=%" SCNu64,
                                &r.idx, &r.size, &r.batch, &r.ceiling, &r.slots,
                                &r.allocs, &r.frees, &r.refills, &r.fetched,
                                &r.drains, &r.returned, &r.cached, &r.flushes,
                                &r.requestedBytes, &r.peak) != 15) {
                    std::printf("malformed class line: %s", line);
                    std::fclose(f);
                    return false;
                }
                d.rows.push_back(r);
            } else if (std::strncmp(line, "large ", 6) == 0) {
                const char * t = line + 6;
                for (const char * kv = std::strstr(t, "allocs="); kv && kv < t + 30;
                     kv = nullptr) {
                    d.largeAllocs = parseU(kv + 7);
                    break;
                }
                if (const char * q = std::strstr(t, "requested_bytes=")) {
                    d.largeReq = parseU(q + 16);
                }
                if (const char * q = std::strstr(t, "frees=")) {
                    d.largeFrees = parseU(q + 6);
                }
            } else if (std::strncmp(line, "spans ", 6) == 0) {
                const char * t = line + 6;
                if (const char * q = std::strstr(t, "acquired=")) {
                    d.spansAcq = parseU(q + 9);
                }
                if (const char * q = std::strstr(t, "released=")) {
                    d.spansRel = parseU(q + 9);
                }
            } else if (std::strncmp(line, "pages ", 6) == 0) {
                const char * t = line + 6;
                if (const char * q = std::strstr(t, "mmap=")) {
                    d.mmaps = parseU(q + 5);
                }
                if (const char * q = std::strstr(t, "munmap=")) {
                    d.unmmaps = parseU(q + 7);
                }
                if (const char * q = std::strstr(t, "unmapped_bytes=")) {
                    d.unmapped = parseU(q + 15);
                }
                if (const char * q = std::strstr(t, "free_bytes=")) {
                    d.freeBytes = parseU(q + 11);
                }
                if (const char * q = std::strstr(t, "metadata_blocks=")) {
                    d.meta = parseU(q + 16);
                }
            }
        }

        std::fclose(f);
        if (d.version != 1) {
            std::printf("unsupported dump version %d (expected 1)\n", d.version);
            return false;
        }
        return true;
    }

    size_t round8Up(size_t v) {
        return (v + 7) & ~static_cast<size_t>(7);
    }

    std::string suggest(const Row & r, uint64_t totalAllocs, size_t active) {
        std::string out;
        char buf[256];

        const double missPct = r.allocs ? 100.0 * r.refills / r.allocs : 0.0;
        const double avgUse = r.refills ? static_cast<double>(r.fetched) / r.refills : 0.0;
        const double usedFrac = r.batch ? avgUse / r.batch : 0.0;
        const double retPct = r.fetched ? 100.0 * r.returned / r.fetched : 0.0;
        const double handed = static_cast<double>(r.allocs) * static_cast<double>(r.size);
        const double fragPct = handed > 0.0 ? 100.0 * (1.0 - r.requestedBytes / handed) : 0.0;
        const double sharePct = totalAllocs ? 100.0 * r.allocs / totalAllocs : 0.0;
        const bool enough = r.allocs >= 100;

        // structural: batch beyond a single span's capacity (fetchRange
        // pulls from one span, so the rest of the claim was fictional)
        if (r.batch > r.slots && r.slots > 0) {
            std::snprintf(buf, sizeof(buf), "batch %llu -> %llu (span holds %llu)",
                          (unsigned long long)r.batch, (unsigned long long)r.slots,
                          (unsigned long long)r.slots);
            out += buf;
        }

        if (enough && sharePct < 1.0 && active >= 8 && fragPct > 8.0) {
            std::snprintf(buf, sizeof(buf), "%smerge into the next larger class: %.2f%% of allocs, %.1f%% frag",
                          out.empty() ? "" : "; ", sharePct, fragPct);
            out += buf;
        }

        if (enough && sharePct >= 5.0 && fragPct > 9.0) {
            const uint64_t avgReq = r.requestedBytes / r.allocs;
            const size_t mid = round8Up((avgReq + r.size) / 2);
            if (mid < r.size && mid > avgReq / 2) {
                std::snprintf(buf, sizeof(buf), "%sinsert intermediate class ~%zu B: %.1f%% frag on %.1f%% of allocs",
                              out.empty() ? "" : "; ", mid, fragPct, sharePct);
                out += buf;
            }
        }

        if (enough && usedFrac > 0.85 && missPct > 25.0 && r.batch < r.slots) {
            const uint64_t next = r.batch * 2 < r.slots ? r.batch * 2 : r.slots;
            std::snprintf(buf, sizeof(buf), "%sbatch %llu -> %llu (miss %.0f%%, use %.0f%%)",
                          out.empty() ? "" : "; ", (unsigned long long)r.batch,
                          (unsigned long long)next, missPct, usedFrac * 100.0);
            out += buf;
        } else if (r.batch <= r.slots && enough &&
                   avgUse < 0.5 * r.batch && missPct < 5.0 && r.batch > 2) {
            const uint64_t next = r.batch / 2 > 2 ? r.batch / 2 : 2;
            std::snprintf(buf, sizeof(buf), "%sbatch %llu -> %llu (avg use %.1f/%llu)",
                          out.empty() ? "" : "; ", (unsigned long long)r.batch,
                          (unsigned long long)next, avgUse, (unsigned long long)r.batch);
            out += buf;
        }

        if (enough && retPct > 50.0 && r.returned > r.allocs / 2 && r.ceiling > r.batch) {
            const uint64_t next = r.ceiling / 2 > r.batch ? r.ceiling / 2 : r.batch;
            std::snprintf(buf, sizeof(buf), "%sceiling %llu -> %llu (returned %.0f%% of fetched)",
                          out.empty() ? "" : "; ", (unsigned long long)r.ceiling,
                          (unsigned long long)next, retPct);
            out += buf;
        } else if (enough && r.peak >= r.ceiling && missPct > 20.0 && r.ceiling < r.batch * 32) {
            const uint64_t next = r.ceiling * 2 < r.batch * 32 ? r.ceiling * 2 : r.batch * 32;
            std::snprintf(buf, sizeof(buf), "%sceiling %llu -> %llu (peak at cap, miss %.0f%%)",
                          out.empty() ? "" : "; ", (unsigned long long)r.ceiling,
                          (unsigned long long)next, missPct);
            out += buf;
        }

        if (enough && sharePct >= 2.0 && active >= 8 && r.peak * 2 < r.ceiling &&
            r.ceiling > r.batch) {
            const uint64_t next = r.peak * 2 > r.batch ? r.peak * 2 : r.batch;
            std::snprintf(buf, sizeof(buf), "%sceiling %llu -> %llu (peak only %llu)",
                          out.empty() ? "" : "; ", (unsigned long long)r.ceiling,
                          (unsigned long long)next, (unsigned long long)r.peak);
            out += buf;
        }

        if (out.empty()) {
            out = "ok";
        }
        return out;
    }

} // namespace

int main(int argc, char ** argv) {
    if (argc < 2) {
        std::printf("usage: %s <dump-file>\n", argv[0]);
        return 2;
    }

    Dump d;
    if (!load(argv[1], d)) {
        return 1;
    }

    uint64_t totalAllocs = d.largeAllocs;
    size_t active = 0;
    for (size_t i = 0; i < d.rows.size(); ++i) {
        totalAllocs += d.rows[i].allocs;
        if (d.rows[i].allocs > 0) {
            ++active;
        }
    }

    std::printf("dump: %s (format v%d, %zu active classes)\n\n", argv[1], d.version, active);
    std::printf(" cls    size batch  ceil   allocs  miss%%  avgUse used%%   peak  ret%%  frag%%  suggestion\n");

    size_t spanCapClasses = 0;
    size_t first = 0, last = 0;
    std::vector<std::string> notes;

    for (size_t i = 0; i < d.rows.size(); ++i) {
        const Row & r = d.rows[i];
        const double missPct = r.allocs ? 100.0 * r.refills / r.allocs : 0.0;
        const double avgUse = r.refills ? static_cast<double>(r.fetched) / r.refills : 0.0;
        const double usedFrac = r.batch ? avgUse / r.batch : 0.0;
        const double retPct = r.fetched ? 100.0 * r.returned / r.fetched : 0.0;
        const double handed = static_cast<double>(r.allocs) * static_cast<double>(r.size);
        const double fragPct = handed > 0.0 ? 100.0 * (1.0 - r.requestedBytes / handed) : 0.0;

        std::printf("%4d %8llu %5llu %6llu %9llu %6.1f %7.1f %4.0f %7llu %5.0f %6.1f  ",
                    r.idx, (unsigned long long)r.size, (unsigned long long)r.batch,
                    (unsigned long long)r.ceiling, (unsigned long long)r.allocs,
                    missPct, avgUse, usedFrac * 100.0, (unsigned long long)r.peak,
                    retPct, fragPct);

        const std::string advice = suggest(r, totalAllocs, active);
        std::printf("%s\n", advice.c_str());

        if (advice != "ok") {
            const bool onlySpanCap = r.batch > r.slots && r.slots > 0 &&
                                     advice.find(";") == std::string::npos &&
                                     advice.compare(0, 5, "batch") == 0;
            if (onlySpanCap) {
                if (spanCapClasses == 0) {
                    first = r.idx;
                }
                last = r.idx;
                ++spanCapClasses;
            } else {
                char head[48];
                std::snprintf(head, sizeof(head), "class %d (%llu B)", r.idx,
                              (unsigned long long)r.size);
                notes.push_back(std::string(head) + ": " + advice);
            }
        }
    }

    if (spanCapClasses > 0) {
        char agg[160];
        std::snprintf(agg, sizeof(agg),
                      "classes %zu..%zu (%zu total): batch exceeds span capacity",
                      first, last, spanCapClasses);
        notes.insert(notes.begin(), std::string(agg));
    }

    std::printf("\nlarge: allocs=%llu frees=%llu requested=%llu MiB\n",
                (unsigned long long)d.largeAllocs, (unsigned long long)d.largeFrees,
                (unsigned long long)(d.largeReq / (1024 * 1024)));
    std::printf("page heap: spans %llu acq / %llu rel, mmap %llu / munmap %llu (%llu KiB unmapped), free %llu KiB held, %llu metadata slabs\n",
                (unsigned long long)d.spansAcq, (unsigned long long)d.spansRel,
                (unsigned long long)d.mmaps, (unsigned long long)d.unmmaps,
                (unsigned long long)(d.unmapped / 1024),
                (unsigned long long)(d.freeBytes / 1024),
                (unsigned long long)d.meta);

    if (notes.empty()) {
        std::printf("verdict: no policy changes suggested\n");
    } else {
        std::printf("verdict:\n");
        for (size_t i = 0; i < notes.size(); ++i) {
            std::printf("  - %s\n", notes[i].c_str());
        }
    }
    return 0;
}
