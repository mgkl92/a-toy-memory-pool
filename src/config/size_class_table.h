/**
 * @file config/size_class_table.h
 * @brief Precomputed size-class lookup table and per-class policy.
 */
#ifndef MGKL_MEMPOOL_CONFIG_SIZE_CLASS_TABLE_H_
#define MGKL_MEMPOOL_CONFIG_SIZE_CLASS_TABLE_H_


#include "base/common.h"

#include <cstdint>

namespace mgkl {
    // Precomputed size-class table: tcmalloc-style geometric ladder
    // (step = max(size / 8, kAlignment), rounded up to kAlignment), giving
    // ~90 classes up to kMaxBytes instead of 32768 8-byte buckets. Each class
    // caches the per-class policy (batch, cache ceiling, span pages) so the
    // hot paths do arithmetic-free table reads.
    class SizeClassTable {
    public:
        static const size_t kMaxClasses = 128;
        static const size_t kNoClass = kMaxClasses;
        // Requests above kMaxBytes have no class; they take the page-heap
        // large-object path, recorded on spans as this size_class.
        static const size_t kLargeClass = kNoClass;

        // Classes are 0..count-1; kNoClass means "large object / no class".
        size_t count;
        uint32_t sizes[kMaxClasses + 1];
        uint8_t batch[kMaxClasses + 1];
        uint16_t ceiling[kMaxClasses + 1];
        uint16_t pages[kMaxClasses + 1];

        // size -> class lookup: grid for sizes <= kSmallMax (8 B resolution,
        // exact against the ladder below 1 KiB), binary search above so no
        // grid quantization can skip a class and push waste past 12.5%.
        static const size_t kSmallMax = 1024;
        static const size_t kSmallCells = kSmallMax / kAlignment + 1;
        uint8_t index[kSmallCells];

        SizeClassTable();

        size_t ClassOf(size_t size) const {
            if (size > kMaxBytes) {
                return kNoClass;
            }

            if (size <= kSmallMax) {
                return index[(size + kAlignment - 1) / kAlignment];
            }

            size_t lo = 0;
            size_t hi = count;

            while (lo < hi) {
                const size_t mid = (lo + hi) / 2;
                if (sizes[mid] >= size) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }

            return lo < count ? lo : kNoClass;
        }

        size_t SizeOf(size_t index) const {
            return sizes[index];
        }

        size_t SpanBytes(size_t index) const {
            return static_cast<size_t>(pages[index]) * kPageSize;
        }

        size_t Slots(size_t index) const {
            return SpanBytes(index) / sizes[index];
        }
    };

    // Namespace-scope object rather than a function-local static: the hot
    // path gets a fixed link-time address with no magic-static guard load,
    // and SizeClasses() inlines away. Built (from ActiveLadder) before main;
    // nothing uses it during other TUs' static initialization.
    extern SizeClassTable g_sizeClassTable;

    inline const SizeClassTable & SizeClasses() {
        return g_sizeClassTable;
    }
} // namespace mgkl


#endif  // MGKL_MEMPOOL_CONFIG_SIZE_CLASS_TABLE_H_
