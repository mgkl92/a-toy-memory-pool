# a-toy-memory-pool

A ~1,400-line C++11 re-implementation of the tcmalloc allocation architecture
(thread cache -> central cache -> page cache -> pagemap), built as a working
experimental bench: every layer carries live counters, and the accompanying
tools turn those counters into size-class tables and policy parameters through
measured A/B loops rather than folklore.

It is not a production allocator. It is a system where optimization claims can
be made, tested, and falsified in minutes.

## Architecture

```text
MemoryPool (public facade, include/MemoryPool.hpp)
   |
Pool           owns: PageMap -> PageCache -> CentralCache, thread registry
   |
ThreadCache    per-thread, lock-free. 76 size classes, intrusive LIFO free
   |             lists, double-free quarantine, last-pool fast path.
CentralCache   per-class spinlock. Spans are carved into objects here;
   |             fully-free spans return to the page cache.
PageCache      free-span cache sharded into 17 size buckets, munmap trim
   |             above an 8 MiB idle ceiling, span records from a slab.
PageMap        three-level 4096-fanout radix table, lock-free reads
                (release/acquire), writers hold a mutex.
MetadataSlab   fixed-record allocator over anonymous mappings; no operator
                new anywhere in src/.
```

Key invariants:

- `Span` records are shared page/object metadata owned by the page cache;
  the page map is the single reverse index. No duplicated sources of truth.
- Lock order is Central spinlock -> PageCache bucket -> PageMap mutex ->
  MetadataSlab mutex; one-way, verified under TSan.
- A span returns to the page cache only when `freeCount == slots`.
- A pool that has served allocations must not be destroyed (thread-local
  caches outlive stack pools); the default pool lives for the process.

## Public contract

`include/MemoryPool.hpp` — `Allocate(size)`, `Deallocate(ptr)` (no size
argument), `ReleaseFreeMemory()`.

| Situation | Behavior |
|---|---|
| size == 0 | minimal object |
| alignment | every pointer is 8-byte aligned; large objects page-aligned |
| exhaustion | returns `nullptr`, malloc-like; never aborts or throws |
| foreign pointer | `fprintf` + `abort` |
| double free (same thread, within quarantine window) | `fprintf` + `abort` |
| double free (cross-thread or beyond the window) | **not detected**; debug asserts may catch span corruption |

## Build, knobs, tests

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DMEMPOOL_BUILD_TESTS=ON -DMEMPOOL_BUILD_BENCH=ON
cmake --build build -j && ctest --test-dir build
```

Compile-time knobs (cache variables, all default ON):

| Knob | Effect |
|---|---|
| `MEMPOOL_STATS=0` | all activity counters compile out; hot paths issue no atomics. This is the production shape. |
| `MEMPOOL_QUARANTINE=0` | double-free detection compiles out |
| `MEMPOOL_TABLE_SRC=<file.cpp>` | replaces the size-class ladder with a generated one |
| `MEMPOOL_BUILD_BENCH/MIMALLOC/JEMALLOC` | benchmark and its fetched backends (mimalloc v2.1.7, jemalloc 5.3.0) |

29 test cases across four suites, run under Debug, Release, ASan+UBSan, and
TSan; sources also compile under `-Wall -Wextra -Werror`. Death tests
(double-free abort, OOM survival) run inside forked children.

## The tuning workflow

```text
tuning build (MEMPOOL_STATS=1)
  -> workload_demo spiky 4 50000 /tmp/run.txt        # public API only
  -> pool_tune /tmp/run.txt --emit-table /tmp/gen.cpp # standalone analyzer
  -> cmake -DMEMPOOL_TABLE_SRC=/tmp/gen.cpp           # production build
```

`pool_tune` needs nothing but the versioned dump file: counters arrive with
their table metadata (class size, batch, ceiling, slots), so the analyzer
never links the pool. Rules include merge-sparse-class, insert-intermediate-
class, batch and ceiling adjustment, each citing the counters that produced
it; low-sample classes (under 100 allocations) never receive behavioral
advice. Verified end to end: a 24,100-byte point mass showing 10.8% frag
drops to 5.7% after the emitted table inserts a 25,560-byte class, with the
old class going idle. An emission with no suggestions diffs class-for-class
against the default ladder — the guard that caught a policy-copy drift bug.

## Benchmarks

Two harnesses:

- `bench/run_bench.sh` — synthetic single-size sweeps (small64/mixed/churn/large).
- `bench/compare.sh` — the five **app-shaped** workloads below, with a
  page-return equalizer (REGIME=retain).

Both run one process per configuration (RSS peaks would poison a shared
address space), pinned, median of repeats.

### App-shaped standing (the honest headline)

Sizes/working sets that look like real programs, not a 64-byte tight loop.
Mops/s (1T / 4T), retain regime, production pool shape, medians of 3:

```text
workload     system   mimalloc   jemalloc   pool      pool vs glibc
json-dom     20/78    22/85      22/77      17/56     -14% / -29%
ecs          16/43    23/62      19/45      18/51     +11% / +19%
web           8/19    18/44      18/46      15/46     +79% / +138%
lru-cache    13/45    18/70      18/62      15/48     +17%  / +7%
particle     21/71    24/91      23/88      23/69      +9%  / -2%
```

The pool beats glibc on 3 of 5 workloads (huge margin on web, where glibc
handles 1.5K+ buffers worst), is near-parity on ecs/lru, and loses json-dom -
the only workload mixing many small classes at high rate. RSS is lowest or
tied-lowest in every row (particle 4T: 11.5 MiB vs mimalloc 27.6). 4T rows
carry this box's usual +-25% noise; the ORDER is what reads, and json-dom's
deficit held across every re-measurement.

### Three methodology traps this project walked into (documented so they repeat less)

1. **Synthetic single-size flatters everyone.** The old "70% of glibc" line
   came from a 64-byte tight loop. It understates the pool: on real mixes it
   beats glibc. mimalloc, conversely, looks artificially strong on small64.
2. **Cross-allocator rankings are fake unless page-return policy is equalized.**
   mimalloc's default ~10 ms purge delay fires constantly inside a sub-second
   benchmark loop, so it *appeared* 4x slower than glibc on json-dom (4.8
   Mops/s). Proof it was the harness, not the allocator:
   `MIMALLOC_PURGE_DELAY=1000` restores it to 21, matching jemalloc. A
   small-multi / s64-live isolation probe pinned the trigger to a *rare mid-size
   span*, not the number of size classes. The `retain` regime sets a common
   floor for all backends; compare `default` to see the reclaim policies differ.

3. **Workload generators are code, and code has bugs - the dumps caught one.**
   The json-dom tail came from a weight table summing to 100 drawn against a
   modulus of 200: the "0.5% rare 4K object" was actually 50%. Two prior
   conclusions ("mimalloc collapses on mixed classes", "pool loses json to
   page-span churn") were artifacts of the broken generator - the corrected
   workload shows 0.38% tail and 13 span acquisitions, not 20,000. The dump's
   per-class allocation-share table is the generator's regression test; if it
   disagrees with the workload spec, suspect the workload before the allocator.

### Synthetic reference (small64 only)

```text
jemalloc    106 / 356        system (glibc)  79 / 275
mimalloc     82 / 281        pool, tuned     20 /  76
                              pool, production shape (STATS=0): 58 / 115-150
```

Methodology rule learned the hard way: **single-thread numbers are exact (2%
spread); four-thread rows are order-of-magnitude only (20-90% scheduling
spread)** on a 4-core box with a desktop running.

## Performance history (single-thread small64, Mops/s)

Two configuration lines, because the instrumented build and the shipped
build are different products (each number is an interleaved A/B median from
the commit it names):

```text
tuning shape (MEMPOOL_STATS=1), 1T / 4T small64:
12.6 /  6.1  baseline: locked pagemap, linear-scan quarantine, global atomics
18.8 /   10  lock-free radix pagemap, O(1) buckets      (fdf9283, 9c38ec7)
19.8 /  61.8 thread-local counters                       (94bab57)
19.8 /  76  inline fast paths                            (8b20eff)

production shape (MEMPOOL_STATS=0, quarantine kept), 1T / 4T small64:
31.5 /    -  same code, counters compiled out
   - /    -  page cache sharding: mixed/churn/large 4T +7-16%      (8a02672)
48.2 / ~130  link-time table + last-thread-cache                   (3710a72)
58.5 / ~140  link-time default pool                                   (fa50a06)
63.1 /   -   per-class head+size co-located on one line           (2890fdb)
```

4T figures carry 20-30% box noise; the trend, not the last digit, is the data.

### Negative results, kept because they are the useful half

| Attempt | Verdict |
|---|---|
| cache-line padding on shared counters | useless — same-class contention is true sharing; thread-local is the only fix |
| last-span memo + free-list tail tracking | 6-9% SLOWER: bookkeeping on every push/pop to save walks on rare paths |
| `-flto` | worse than hand-inlined |
| `-fprofile-use` (PGO), `-ftls-model=initial-exec` | neutral |
| `MADV_HUGEPAGE` on large spans | neutral on this box's reuse patterns; revisit for scattered heaps |
| 128-byte size-class grid | skipped classes, 18.7% worst-case frag; abandoned for 8-byte grid + binary search |
| trusting single-size / un-equalized comparisons | MISLEADING both ways: flatters the pool's ceiling and unfairly buries mimalloc (purge-delay artifact). Fixed by the app-shaped suite + retain regime |

## Layout

```text
include/mgkl_mempool/memory_pool.h   the ONLY public contract
src/
    pool.h/.cc                       assembly: owns the four layers
    memory_pool.cc                   facade implementation
    detail/                          allocation chain, no stability promise
        thread_cache.*               lock-free objects, quarantine
        central_cache.*              per-class span carving
        page_cache.*                 free-span buckets, trim
        page_map.*                   radix page -> span index
    base/                            shared stable primitives
        common.h span.h stats.h metadata_slab.*
    config/                          policy with a build-time seam
        size_class_table.* size_class_ladder.h size_class_table_default.cc
tests/   bench/   tools/             gtest suite, cross-allocator bench, tune CLI
```

Directory boundaries encode visibility tiers (public / internal assembly /
detail / stable modules), not architectural layers - the chain in detail/ is
deliberately undivided because its parts share one contract. Naming follows
the Google C++ style guide: snake_case .h/.cc files mirrored per class,
PascalCase functions, snake_case variables with trailing underscores on class
members, kConstants, `MGKL_MEMPOOL_*` macro prefix. 80/100-column formatting
kept as-is per the guide's "existing code" exception.

## Known limits / non-goals

- The pool loses to jemalloc on throughput everywhere and to glibc on the
  many-small-class mix (json-dom -14% at 1T). The earlier attribution to
  page-span lock churn was WRONG (retracted: it came from a broken workload
  generator - see methodology trap 3). The remaining deficit is general
  multi-class hot-path locality vs glibc's compact per-thread tcache layout;
  object headers (mimalloc's route) would cut free-side metadata but conflict
  with size-free `Deallocate`, clean intrusive free-lists, and this project's
  shape - a deliberate non-goal, not an oversight.
- Single-size tight loops (the old synthetic suite) UNDERSTATE the pool: on
  app-shaped mixes it beats glibc on most workloads. Trust the app-shaped table.
- Same-size large-object contention survives size sharding (all spans land
  in one bucket); a thread-local span stash would be the next architectural
  step, not measured yet.
- Double-free detection covers the same thread within a 32-bucket window.
- Linux-only (mmap/anonymous pages); page size assumed 4 KiB.
- No `realloc`, no aligned-alloc API, no custom pool instantiation through
  the public header (internal `Pool` exists and is what tests use).
