/**
 * @file base/common.h
 * @brief Shared allocation constants and size-class policy helpers.
 */
#ifndef MGKL_MEMPOOL_BASE_COMMON_H_
#define MGKL_MEMPOOL_BASE_COMMON_H_


#include <cstddef>

#include "bytes_units.h"

#ifndef MGKL_MEMPOOL_QUARANTINE
#define MGKL_MEMPOOL_QUARANTINE 1
#endif

namespace mgkl {

    /// @brief Minimum allocation alignment in bytes.
    constexpr size_t kAlignment = 8_B;

    /// @brief Largest request served by a size class, in bytes.
    constexpr size_t kMaxBytes = 256_KiB;

    /// @brief Page size used for spans and page mapping, in bytes.
    constexpr size_t kPageSize = 4_KiB;

    /// @brief Base byte threshold for fetching from and returning to the central cache.
    constexpr size_t kTransferBytes = 64_KiB;

    /// @brief Minimum objects per central-cache transfer batch.
    constexpr size_t kMinTransferObjects = 2;

    /// @brief Maximum objects per central-cache transfer batch.
    constexpr size_t kMaxTransferObjects = 32;

    /// @brief Per-class byte budget for a thread cache.
    constexpr size_t kThreadCacheBytesPerClass = 64_KiB;

    /// @brief Maximum cache ceiling as a multiple of a class's batch size.
    constexpr size_t kMaxLengthFactor = 32;

    /// @brief Computes the object count per central-cache transfer batch.
    /// @param[in] size Object size in bytes; must be greater than zero.
    /// @return Count clamped to [kMinTransferObjects, kMaxTransferObjects].
    inline size_t TransferCount(size_t size) {
        size_t count = kTransferBytes / size;

        if (count < kMinTransferObjects) {
            return kMinTransferObjects;
        }

        if (count > kMaxTransferObjects) {
            return kMaxTransferObjects;
        }

        return count;
    }

    /// @brief Computes the per-thread cache ceiling for a size class.
    /// @param[in] size Object size in bytes; must be greater than zero.
    /// @return Maximum cached objects before draining to the central cache.
    inline size_t CacheCeiling(size_t size) {
        const size_t batch = TransferCount(size);
        size_t ceiling = kThreadCacheBytesPerClass / size;

        if (ceiling < batch) {
            ceiling = batch;
        }

        const size_t factor_cap = batch * kMaxLengthFactor;
        if (ceiling > factor_cap) {
            ceiling = factor_cap;
        }

        if (ceiling < 1) {
            ceiling = 1;
        }

        return ceiling;
    }

} // namespace mgkl

#endif  // MGKL_MEMPOOL_BASE_COMMON_H_
