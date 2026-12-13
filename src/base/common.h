#ifndef MGKL_MEMPOOL_BASE_COMMON_H_
#define MGKL_MEMPOOL_BASE_COMMON_H_


#include <cstddef>
#include <atomic>
#include <array>

#ifndef MGKL_MEMPOOL_QUARANTINE
#define MGKL_MEMPOOL_QUARANTINE 1
#endif

namespace mgkl {

    constexpr size_t ALIGNMENT = 8;
    constexpr size_t MAX_BYTES = 256 * 1024;
    constexpr size_t PAGE_SIZE = 4096;
    constexpr size_t TRANSFER_BYTES = 64 * 1024;
    constexpr size_t MIN_TRANSFER_OBJECTS = 2;
    constexpr size_t MAX_TRANSFER_OBJECTS = 32;
    constexpr size_t THREAD_CACHE_BYTES_PER_CLASS = 64 * 1024;
    constexpr size_t MAX_LENGTH_FACTOR = 32;

    inline size_t TransferCount(size_t size) {
        size_t count = TRANSFER_BYTES / size;

        if (count < MIN_TRANSFER_OBJECTS) {
            return MIN_TRANSFER_OBJECTS;
        }

        if (count > MAX_TRANSFER_OBJECTS) {
            return MAX_TRANSFER_OBJECTS;
        }

        return count;
    }

    inline size_t CacheCeiling(size_t size) {
        const size_t batch = TransferCount(size);
        size_t ceiling = THREAD_CACHE_BYTES_PER_CLASS / size;

        if (ceiling < batch) {
            ceiling = batch;
        }

        const size_t factor_cap = batch * MAX_LENGTH_FACTOR;
        if (ceiling > factor_cap) {
            ceiling = factor_cap;
        }

        if (ceiling < 1) {
            ceiling = 1;
        }

        return ceiling;
    }

    struct BlockHeader {
        size_t size;
        bool is_use;
        BlockHeader * next;
    };

} // namespace mgkl

#endif  // MGKL_MEMPOOL_BASE_COMMON_H_
