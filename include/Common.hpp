#pragma once

#include <cstddef>
#include <atomic>
#include <array>

namespace mgkl {

    constexpr size_t ALIGNMENT = 8;
    constexpr size_t MAX_BYTES = 256 * 1024;
    constexpr size_t FREE_LIST_SIZE = MAX_BYTES / ALIGNMENT;
    constexpr size_t PAGE_SIZE = 4096;
    constexpr size_t TRANSFER_BYTES = 64 * 1024;
    constexpr size_t MIN_TRANSFER_OBJECTS = 2;
    constexpr size_t MAX_TRANSFER_OBJECTS = 32;
    constexpr size_t THREAD_CACHE_BYTES_PER_CLASS = 64 * 1024;
    constexpr size_t MAX_LENGTH_FACTOR = 32;

    inline size_t transferCount(size_t size) {
        size_t count = TRANSFER_BYTES / size;

        if (count < MIN_TRANSFER_OBJECTS) {
            return MIN_TRANSFER_OBJECTS;
        }

        if (count > MAX_TRANSFER_OBJECTS) {
            return MAX_TRANSFER_OBJECTS;
        }

        return count;
    }

    inline size_t cacheCeiling(size_t size) {
        const size_t batch = transferCount(size);
        size_t ceiling = THREAD_CACHE_BYTES_PER_CLASS / size;

        if (ceiling < batch) {
            ceiling = batch;
        }

        const size_t factorCap = batch * MAX_LENGTH_FACTOR;
        if (ceiling > factorCap) {
            ceiling = factorCap;
        }

        if (ceiling < 1) {
            ceiling = 1;
        }

        return ceiling;
    }

    struct BlockHeader {
        size_t size;
        bool isUse;
        BlockHeader * next;
    };

    class SizeClass {
    public:
        static size_t ceil(size_t bytes) {
            return (bytes + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
        };

        static size_t getIndex(size_t bytes) {
            bytes = std::max(bytes, ALIGNMENT);

            return ((bytes + ALIGNMENT - 1) / ALIGNMENT) - 1;
        };
    };

} // namespace mgkl