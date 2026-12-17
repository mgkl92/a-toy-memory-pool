/**
 * @file memory_pool.cc
 * @brief Public MemoryPool facade plus the process-wide allocator state and TLS cache slot.
 */

#include "mgkl_mempool/memory_pool.h"
#include "memory_pool_internal.h"

#include "base/stats.h"
#include "config/runtime_class_config.h"
#include "detail/central_cache.h"
#include "detail/page_cache.h"
#include "detail/page_map.h"
#include "detail/thread_cache.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace mgkl {
    namespace {
        // Thread-local storage for the one ThreadCache bound to the process-wide allocator.
        struct ThreadCacheSlot {
            alignas(ThreadCache) unsigned char storage[sizeof(ThreadCache)];
            ThreadCache * cache;

            ThreadCacheSlot() : cache(nullptr) {
                // Construct the config hazard TLS before this slot so it is destroyed after it.
                ClassConfigRead guard;
                (void)guard;
            }

            ~ThreadCacheSlot() {
                if (cache != nullptr) {
                    cache->~ThreadCache();
                }
            }

            ThreadCache & Get(CentralCache & central, PoolStats & stats) {
                if (cache == nullptr) {
                    cache = new (storage) ThreadCache(central, stats);
                }
                return *cache;
            }
        };

        thread_local ThreadCacheSlot g_thread_cache;

        // Process-wide allocator state: owns the four layers in dependency order.
        struct AllocatorState {
            PageMap page_map;
            PoolStats stats;
            PageCache pages;
            CentralCache central;

            AllocatorState() : pages(page_map, stats), central(pages, stats) {}

            ThreadCache & ThisThreadCache() {
                return g_thread_cache.Get(central, stats);
            }

            void * Allocate(size_t size) {
                return ThisThreadCache().allocate(size);
            }

            void Deallocate(void * p) {
                if (p == nullptr) {
                    return;
                }

                Span * span = page_map.GetSpan(p);
                if (span == nullptr) {
                    AbortForeign(p);
                }

                ThreadCache & cache = ThisThreadCache();
                if (span->size_class == SizeClassTable::kLargeClass) {
                    cache.DeallocateLarge(p);
                    return;
                }

                cache.DeallocateSpan(p, span->size_class);
            }

            void * Reallocate(void * p, size_t new_size) {
                if (p == nullptr) {
                    return Allocate(new_size);
                }

                Span * span = page_map.GetSpan(p);
                if (span == nullptr) {
                    AbortForeign(p);
                }

                if (new_size == 0) {
                    void * minimal = Allocate(0);
                    if (minimal != nullptr) {
                        Deallocate(p);
                    }
                    return minimal;
                }

                const size_t old_capacity = span->object_size;
                if (new_size <= old_capacity) {
                    return p;
                }

                void * grown = Allocate(new_size);
                if (grown == nullptr) {
                    return nullptr;
                }

                std::memcpy(grown, p, old_capacity);
                Deallocate(p);
                return grown;
            }

            void * AllocateAligned(size_t size, size_t alignment) {
                if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
                    return nullptr;
                }
                if (alignment <= kAlignment) {
                    return Allocate(size);
                }

                const size_t max_size = ~static_cast<size_t>(0);
                if (size > max_size - (alignment - 1)) {
                    return nullptr;
                }
                const size_t total = size + (alignment - 1);
                if (total > max_size - (kPageSize - 1)) {
                    return nullptr;
                }

                void * base = central.AllocateLarge(total);
                if (base == nullptr) {
                    return nullptr;
                }

                const uintptr_t aligned = (reinterpret_cast<uintptr_t>(base) + alignment - 1) &
                                          ~(static_cast<uintptr_t>(alignment) - 1);
                void * result = reinterpret_cast<void *>(aligned);
                Span * span = page_map.GetSpan(result);
                if (span != nullptr) {
                    span->object_size = size;
                }
                ThisThreadCache().ForgetQuarantine(result);
                return result;
            }

            void ReleaseFreeSpans(size_t keep_bytes) {
                pages.ReleaseFreeSpans(keep_bytes);
            }

            void SnapshotStats(StatsSnapshot & out) {
                stats.Snapshot(out);
                out.free_bytes = pages.free_bytes();
                out.metadata_blocks = pages.metadata_blocks();
            }

            static void AbortForeign(void * p) {
                std::fprintf(stderr, "mgkl: Deallocate(%p) is not pool memory\n", p);
                std::abort();
            }
        };

        AllocatorState g_state;

        void ResetClassStatsHook(size_t class_id) {
            g_state.stats.ResetClass(class_id);
        }

        struct RuntimeHookBootstrap {
            RuntimeHookBootstrap() {
                RuntimeClassConfig::SetClassStatsResetHook(&ResetClassStatsHook);
            }
        };

        RuntimeHookBootstrap g_runtime_hook_bootstrap;
    } // namespace

    void * MemoryPool::Allocate(size_t size) {
        return g_state.Allocate(size);
    }

    void MemoryPool::Deallocate(void * p) {
        g_state.Deallocate(p);
    }

    void * MemoryPool::Reallocate(void * p, size_t new_size) {
        return g_state.Reallocate(p, new_size);
    }

    void * MemoryPool::AllocateAligned(size_t size, size_t alignment) {
        return g_state.AllocateAligned(size, alignment);
    }

    void MemoryPool::ReleaseFreeMemory() {
        g_state.ReleaseFreeSpans(0);
    }

    bool MemoryPool::DumpStats(const char * path) {
        StatsSnapshot s;
        g_state.SnapshotStats(s);

        std::FILE * f = std::fopen(path, "w");
        if (f == nullptr) {
            return false;
        }

        bool ok = true;

        ok = ok && std::fprintf(f, "mgkl-pool-stats 2\n") > 0;
        ok = ok && std::fprintf(f,
                                "large allocs=%llu requested_bytes=%llu frees=%llu\n",
                                (unsigned long long)s.large_allocs,
                                (unsigned long long)s.large_requested_bytes,
                                (unsigned long long)s.large_frees) > 0;
        ok = ok && std::fprintf(f,
                                "spans acquired=%llu released=%llu\n",
                                (unsigned long long)s.spans_acquired,
                                (unsigned long long)s.spans_released) > 0;
        ok = ok && std::fprintf(f,
                                "pages mmap=%llu munmap=%llu unmapped_bytes=%llu free_bytes=%llu metadata_blocks=%llu\n",
                                (unsigned long long)s.mmaps,
                                (unsigned long long)s.unmmaps,
                                (unsigned long long)s.unmapped_bytes,
                                (unsigned long long)s.free_bytes,
                                (unsigned long long)s.metadata_blocks) > 0;

        const ClassConfigRead config_read;
        const ClassConfigSnapshot & table = config_read.Snapshot();
        // Format v2 writes every known class descriptor, including inactive old ids.
        for (size_t i = 0; i < table.KnownClassCount(); ++i) {
            ok = ok && std::fprintf(f,
                                     "class %zu size=%u batch=%u ceiling=%u slots=%zu "
                                     "allocs=%llu frees=%llu refills=%llu "
                                     "fetched=%llu drains=%llu returned=%llu cached=%llu "
                                     "flushes=%llu requested_bytes=%llu cached_peak=%llu\n",
                                     i, static_cast<unsigned>(table.SizeOf(i)),
                                     static_cast<unsigned>(table.Batch(i)),
                                     static_cast<unsigned>(table.Ceiling(i)),
                                     table.Slots(i),
                                     (unsigned long long)s.allocs[i],
                                     (unsigned long long)s.frees[i],
                                     (unsigned long long)s.refills[i],
                                     (unsigned long long)s.fetched[i],
                                     (unsigned long long)s.drains[i],
                                     (unsigned long long)s.returned[i],
                                     (unsigned long long)s.cached[i],
                                     (unsigned long long)s.flushes[i],
                                     (unsigned long long)s.requested_bytes[i],
                                     (unsigned long long)s.cached_peak[i]) > 0;
        }

        ok = (std::fclose(f) == 0) && ok;
        return ok;
    }

    void SnapshotAllocatorStats(StatsSnapshot & out) {
        g_state.SnapshotStats(out);
    }
} // namespace mgkl
