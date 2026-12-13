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
        uint64_t requested_bytes = 0, peak = 0;
    };

    struct Dump {
        std::vector<Row> rows;
        uint64_t large_allocs = 0, large_req = 0, large_frees = 0;
        uint64_t spans_acq = 0, spans_rel = 0;
        uint64_t mmaps = 0, unmmaps = 0, unmapped = 0, free_bytes = 0, meta = 0;
        int version = 0;
    };

    uint64_t ParseU(const char * kv) {
        return std::strtoull(kv, nullptr, 10);
    }

    bool LoadDump(const char * path, Dump & d) {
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
                                &r.requested_bytes, &r.peak) != 15) {
                    std::printf("malformed class line: %s", line);
                    std::fclose(f);
                    return false;
                }
                d.rows.push_back(r);
            } else if (std::strncmp(line, "large ", 6) == 0) {
                const char * t = line + 6;
                for (const char * kv = std::strstr(t, "allocs="); kv && kv < t + 30;
                     kv = nullptr) {
                    d.large_allocs = ParseU(kv + 7);
                    break;
                }
                if (const char * q = std::strstr(t, "requested_bytes=")) {
                    d.large_req = ParseU(q + 16);
                }
                if (const char * q = std::strstr(t, "frees=")) {
                    d.large_frees = ParseU(q + 6);
                }
            } else if (std::strncmp(line, "spans ", 6) == 0) {
                const char * t = line + 6;
                if (const char * q = std::strstr(t, "acquired=")) {
                    d.spans_acq = ParseU(q + 9);
                }
                if (const char * q = std::strstr(t, "released=")) {
                    d.spans_rel = ParseU(q + 9);
                }
            } else if (std::strncmp(line, "pages ", 6) == 0) {
                const char * t = line + 6;
                if (const char * q = std::strstr(t, "mmap=")) {
                    d.mmaps = ParseU(q + 5);
                }
                if (const char * q = std::strstr(t, "munmap=")) {
                    d.unmmaps = ParseU(q + 7);
                }
                if (const char * q = std::strstr(t, "unmapped_bytes=")) {
                    d.unmapped = ParseU(q + 15);
                }
                if (const char * q = std::strstr(t, "free_bytes=")) {
                    d.free_bytes = ParseU(q + 11);
                }
                if (const char * q = std::strstr(t, "metadata_blocks=")) {
                    d.meta = ParseU(q + 16);
                }
            }
        }

        std::fclose(f);
        if (d.version < 1 || d.version > 2) {
            std::printf("unsupported dump version %d (expected 1 or 2)\n", d.version);
            return false;
        }
        return true;
    }

    size_t Round8Up(size_t v) {
        return (v + 7) & ~static_cast<size_t>(7);
    }

    struct Advice {
        bool set_batch = false;
        uint64_t batch = 0;
        bool set_ceiling = false;
        uint64_t ceiling = 0;
        bool merge = false;
        bool insert = false;
        uint64_t insert_size = 0;
    };

    std::string Suggest(const Row & r, uint64_t total_allocs, size_t active, Advice & a) {
        std::string out;
        char buf[256];

        const double miss_pct = r.allocs ? 100.0 * r.refills / r.allocs : 0.0;
        const double avg_use = r.refills ? static_cast<double>(r.fetched) / r.refills : 0.0;
        const double used_frac = r.batch ? avg_use / r.batch : 0.0;
        const double ret_pct = r.fetched ? 100.0 * r.returned / r.fetched : 0.0;
        const double handed = static_cast<double>(r.allocs) * static_cast<double>(r.size);
        const double frag_pct = handed > 0.0 ? 100.0 * (1.0 - r.requested_bytes / handed) : 0.0;
        const double share_pct = total_allocs ? 100.0 * r.allocs / total_allocs : 0.0;
        const bool enough = r.allocs >= 100;

        // structural: batch beyond a single span's capacity (FetchRange
        // pulls from one span, so the rest of the claim was fictional)
        if (r.batch > r.slots && r.slots > 0) {
            a.set_batch = true;
            a.batch = r.slots;
            std::snprintf(buf, sizeof(buf), "batch %llu -> %llu (span holds %llu)",
                          (unsigned long long)r.batch, (unsigned long long)r.slots,
                          (unsigned long long)r.slots);
            out += buf;
        }

        if (enough && share_pct < 1.0 && active >= 8 && frag_pct > 8.0) {
            a.merge = true;
            std::snprintf(buf, sizeof(buf), "%smerge into the next larger class: %.2f%% of allocs, %.1f%% frag",
                          out.empty() ? "" : "; ", share_pct, frag_pct);
            out += buf;
        }

        if (enough && share_pct >= 5.0 && frag_pct > 9.0) {
            const uint64_t avg_req = r.requested_bytes / r.allocs;
            const size_t mid = Round8Up((avg_req + r.size) / 2);
            if (mid < r.size && mid > avg_req / 2) {
                a.insert = true;
                a.insert_size = mid;
                std::snprintf(buf, sizeof(buf), "%sinsert intermediate class ~%zu B: %.1f%% frag on %.1f%% of allocs",
                              out.empty() ? "" : "; ", mid, frag_pct, share_pct);
                out += buf;
            }
        }

        if (enough && used_frac > 0.85 && miss_pct > 25.0 && r.batch < r.slots) {
            const uint64_t next = r.batch * 2 < r.slots ? r.batch * 2 : r.slots;
            if (!a.set_batch || next < a.batch) {
                a.set_batch = true;
                a.batch = next;
            }
            std::snprintf(buf, sizeof(buf), "%sbatch %llu -> %llu (miss %.0f%%, use %.0f%%)",
                          out.empty() ? "" : "; ", (unsigned long long)r.batch,
                          (unsigned long long)next, miss_pct, used_frac * 100.0);
            out += buf;
        } else if (r.batch <= r.slots && enough &&
                   avg_use < 0.5 * r.batch && miss_pct < 5.0 && r.batch > 2) {
            const uint64_t next = r.batch / 2 > 2 ? r.batch / 2 : 2;
            if (!a.set_batch || next < a.batch) {
                a.set_batch = true;
                a.batch = next;
            }
            std::snprintf(buf, sizeof(buf), "%sbatch %llu -> %llu (avg use %.1f/%llu)",
                          out.empty() ? "" : "; ", (unsigned long long)r.batch,
                          (unsigned long long)next, avg_use, (unsigned long long)r.batch);
            out += buf;
        }

        if (enough && ret_pct > 50.0 && r.returned > r.allocs / 2 && r.ceiling > r.batch) {
            const uint64_t next = r.ceiling / 2 > r.batch ? r.ceiling / 2 : r.batch;
            a.set_ceiling = true;
            a.ceiling = next;
            std::snprintf(buf, sizeof(buf), "%sceiling %llu -> %llu (returned %.0f%% of fetched)",
                          out.empty() ? "" : "; ", (unsigned long long)r.ceiling,
                          (unsigned long long)next, ret_pct);
            out += buf;
        } else if (enough && r.peak >= r.ceiling && miss_pct > 20.0 && r.ceiling < r.batch * 32) {
            const uint64_t next = r.ceiling * 2 < r.batch * 32 ? r.ceiling * 2 : r.batch * 32;
            a.set_ceiling = true;
            a.ceiling = next;
            std::snprintf(buf, sizeof(buf), "%sceiling %llu -> %llu (peak at cap, miss %.0f%%)",
                          out.empty() ? "" : "; ", (unsigned long long)r.ceiling,
                          (unsigned long long)next, miss_pct);
            out += buf;
        }

        if (enough && share_pct >= 2.0 && active >= 8 && r.peak * 2 < r.ceiling &&
            r.ceiling > r.batch) {
            const uint64_t next = r.peak * 2 > r.batch ? r.peak * 2 : r.batch;
            if (!a.set_ceiling) {
                a.set_ceiling = true;
                a.ceiling = next;
            }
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

    // ---- table generation -------------------------------------------------

    const uint64_t kPageSize = 4096;
    const uint64_t kMaxBytes = 262144;
    const uint64_t kTransferBytes = 65536;
    const uint64_t kMaxTransfer = 32;
    const uint64_t kLengthFactor = 32;
    const size_t kMaxClasses = 128;

    uint64_t TransferCount(uint64_t sz) {
        uint64_t n = kTransferBytes / sz;
        if (n < 2) {
            return 2;
        }
        if (n > kMaxTransfer) {
            return kMaxTransfer;
        }
        return n;
    }

    struct Derived {
        uint64_t pages, slots, batch, ceiling;
    };

    Derived Derive(uint64_t sz) {
        Derived d;
        d.pages = (sz + kPageSize - 1) / kPageSize;
        if (sz <= 8 * kPageSize && d.pages < 8) {
            d.pages = 8;
        }
        d.slots = (d.pages * kPageSize) / sz;

        // Mirror src/Common.hpp EXACTLY: batch clamps to span slots, but the
        // ceiling floor/step uses the UNCLAMPED transfer count (CacheCeiling
        // computes it independently). Deviating here silently changed class
        // policy and was caught only by running the suite against a custom
        // table build.
        const uint64_t tc = TransferCount(sz);
        d.batch = tc < d.slots ? tc : d.slots;
        d.ceiling = kTransferBytes / sz;
        if (d.ceiling < tc) {
            d.ceiling = tc;
        }
        if (d.ceiling > tc * kLengthFactor) {
            d.ceiling = tc * kLengthFactor;
        }
        if (d.ceiling < 1) {
            d.ceiling = 1;
        }
        return d;
    }

    struct Entry {
        uint64_t size;
        int advice_row;  // index into dump rows, or -1 for inserted
    };

    bool EmitTable(const Dump & d, const char * dump_path, const char * path) {
        uint64_t total = d.large_allocs;
        for (size_t k = 0; k < d.rows.size(); ++k) {
            total += d.rows[k].allocs;
        }

        std::vector<Advice> advices(d.rows.size());
        for (size_t i = 0; i < d.rows.size(); ++i) {
            Suggest(d.rows[i], total, d.rows.size(), advices[i]);
        }

        std::vector<Entry> table;
        for (size_t i = 0; i < d.rows.size(); ++i) {
            const Row & r = d.rows[i];
            if (r.size == 0 || r.idx < 0) {
                continue;
            }
            if (!advices[i].merge) {
                if (advices[i].insert && advices[i].insert_size % 8 == 0 &&
                    (!table.empty() ? advices[i].insert_size > table.back().size : true) &&
                    advices[i].insert_size < r.size && table.size() < kMaxClasses) {
                    Entry e;
                    e.size = advices[i].insert_size;
                    e.advice_row = -1;
                    table.push_back(e);
                }
                Entry e;
                e.size = r.size;
                e.advice_row = (int)i;
                table.push_back(e);
            }
        }

        std::vector<Derived> der(table.size());
        std::vector<uint64_t> batch(table.size()), ceiling(table.size());
        for (size_t i = 0; i < table.size(); ++i) {
            der[i] = Derive(table[i].size);
            batch[i] = der[i].batch;
            ceiling[i] = der[i].ceiling;

            if (table[i].advice_row >= 0) {
                const Advice & a = advices[table[i].advice_row];
                if (a.set_batch && a.batch <= der[i].slots) {
                    batch[i] = a.batch < 1 ? 1 : a.batch;
                }
                if (a.set_ceiling) {
                    uint64_t c = a.ceiling;
                    if (c < batch[i]) {
                        c = batch[i];
                    }
                    if (c > batch[i] * kLengthFactor) {
                        c = batch[i] * kLengthFactor;
                    }
                    ceiling[i] = c;
                }
            }
        }

        for (size_t i = 0; i < table.size(); ++i) {
            if (table[i].size % 8 != 0 || table[i].size > kMaxBytes ||
                (i > 0 && table[i].size <= table[i - 1].size) ||
                table.size() > kMaxClasses) {
                std::printf("generated table invalid at class %zu (%llu B)\n",
                            i, (unsigned long long)table[i].size);
                return false;
            }
        }

        std::FILE * f = std::fopen(path, "w");
        if (f == nullptr) {
            std::printf("cannot write %s\n", path);
            return false;
        }

        std::fprintf(f, "// Generated by pool_tune from %s. Do not edit by hand;\n"
                        "// regenerate after collecting a newer dump.\n\n"
                        "#include \"config/size_class_ladder.h\"\n\n"
                        "namespace mgkl {\n"
                        "    static const SizeClassLadder kGeneratedLadder = {\n"
                        "        %zu,\n        {", dump_path, table.size());
        for (size_t i = 0; i < table.size(); ++i) {
            std::fprintf(f, "%s%llu", (i % 8 == 0 ? (i ? ",\n         " : "\n         ") : ","),
                         (unsigned long long)table[i].size);
        }
        const char * arrays[3] = {"batch", "ceiling", "pages"};
        const std::vector<uint64_t> * vals[3] = {&batch, &ceiling, nullptr};
        std::vector<uint64_t> pages_v(table.size());
        for (size_t i = 0; i < table.size(); ++i) {
            pages_v[i] = der[i].pages;
        }
        vals[2] = &pages_v;
        for (int v = 0; v < 3; ++v) {
            std::fprintf(f, "\n        },\n        {  // %s\n        ", arrays[v]);
            for (size_t i = 0; i < table.size(); ++i) {
                std::fprintf(f, "%s%llu", (i ? "," : ""), (unsigned long long)(*vals[v])[i]);
            }
        }
        std::fprintf(f, "\n        }\n    };\n\n"
                        "    const SizeClassLadder & ActiveLadder() {\n"
                        "        return kGeneratedLadder;\n"
                        "    }\n"
                        "} // namespace mgkl\n");
        std::fclose(f);
        std::printf("table: %s (%zu classes, default %zu)\n", path, table.size(), d.rows.size());
        return true;
    }

} // namespace

int main(int argc, char ** argv) {
    if (argc < 2) {
        std::printf("usage: %s <dump-file>\n", argv[0]);
        return 2;
    }

    const char * emit_path = nullptr;
    int pos = 1;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--emit-table") == 0 && i + 1 < argc) {
            emit_path = argv[++i];
        } else {
            pos = i;
        }
    }

    Dump d;
    if (!LoadDump(argv[pos], d)) {
        return 1;
    }

    uint64_t total_allocs = d.large_allocs;
    size_t active = 0;
    for (size_t i = 0; i < d.rows.size(); ++i) {
        total_allocs += d.rows[i].allocs;
        if (d.rows[i].allocs > 0) {
            ++active;
        }
    }

    std::printf("dump: %s (format v%d, %zu active classes)\n\n", argv[1], d.version, active);
    std::printf(" cls    size batch  ceil   allocs  miss%%  avg_use used%%   peak  ret%%  frag%%  suggestion\n");

    size_t span_cap_classes = 0;
    size_t first = 0, last = 0;
    std::vector<std::string> notes;

    for (size_t i = 0; i < d.rows.size(); ++i) {
        const Row & r = d.rows[i];
        const double miss_pct = r.allocs ? 100.0 * r.refills / r.allocs : 0.0;
        const double avg_use = r.refills ? static_cast<double>(r.fetched) / r.refills : 0.0;
        const double used_frac = r.batch ? avg_use / r.batch : 0.0;
        const double ret_pct = r.fetched ? 100.0 * r.returned / r.fetched : 0.0;
        const double handed = static_cast<double>(r.allocs) * static_cast<double>(r.size);
        const double frag_pct = handed > 0.0 ? 100.0 * (1.0 - r.requested_bytes / handed) : 0.0;

        std::printf("%4d %8llu %5llu %6llu %9llu %6.1f %7.1f %4.0f %7llu %5.0f %6.1f  ",
                    r.idx, (unsigned long long)r.size, (unsigned long long)r.batch,
                    (unsigned long long)r.ceiling, (unsigned long long)r.allocs,
                    miss_pct, avg_use, used_frac * 100.0, (unsigned long long)r.peak,
                    ret_pct, frag_pct);

        Advice a;
        const std::string advice = Suggest(r, total_allocs, active, a);
        std::printf("%s\n", advice.c_str());

        if (advice != "ok") {
            const bool only_span_cap = r.batch > r.slots && r.slots > 0 &&
                                     advice.find(";") == std::string::npos &&
                                     advice.compare(0, 5, "batch") == 0;
            if (only_span_cap) {
                if (span_cap_classes == 0) {
                    first = r.idx;
                }
                last = r.idx;
                ++span_cap_classes;
            } else {
                char head[48];
                std::snprintf(head, sizeof(head), "class %d (%llu B)", r.idx,
                              (unsigned long long)r.size);
                notes.push_back(std::string(head) + ": " + advice);
            }
        }
    }

    if (span_cap_classes > 0) {
        char agg[160];
        std::snprintf(agg, sizeof(agg),
                      "classes %zu..%zu (%zu total): batch exceeds span capacity",
                      first, last, span_cap_classes);
        notes.insert(notes.begin(), std::string(agg));
    }

    std::printf("\nlarge: allocs=%llu frees=%llu requested=%llu MiB\n",
                (unsigned long long)d.large_allocs, (unsigned long long)d.large_frees,
                (unsigned long long)(d.large_req / (1024 * 1024)));
    std::printf("page heap: spans %llu acq / %llu rel, mmap %llu / munmap %llu (%llu KiB unmapped), free %llu KiB held, %llu metadata slabs\n",
                (unsigned long long)d.spans_acq, (unsigned long long)d.spans_rel,
                (unsigned long long)d.mmaps, (unsigned long long)d.unmmaps,
                (unsigned long long)(d.unmapped / 1024),
                (unsigned long long)(d.free_bytes / 1024),
                (unsigned long long)d.meta);

    if (notes.empty()) {
        std::printf("verdict: no policy changes suggested\n");
    } else {
        std::printf("verdict:\n");
        for (size_t i = 0; i < notes.size(); ++i) {
            std::printf("  - %s\n", notes[i].c_str());
        }
    }

    if (emit_path != nullptr) {
        if (d.version < 2) {
            std::printf("cannot emit a table from a v%d dump: inactive classes missing\n",
                        d.version);
            return 1;
        }
        if (!EmitTable(d, argv[pos], emit_path)) {
            return 1;
        }
    }
    return 0;
}
