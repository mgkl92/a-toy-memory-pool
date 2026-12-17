/**
 * @file mgkl_mempool/memory_pool.h
 * @brief Public process-wide memory pool interface.
 */
#ifndef MGKL_MEMPOOL_MEMORY_POOL_H_
#define MGKL_MEMPOOL_MEMORY_POOL_H_


#include <cstddef>

namespace mgkl {
    class MemoryPool {
    public:
        /**
         * @brief Allocates at least @p size usable bytes.
         *
         * Returns a pointer aligned to the pool's minimum alignment guarantee (actual alignment may vary by @p size).
         * Failure is malloc-like: exhaustion returns nullptr and never aborts or throws.
         * A @p size of 0 yields a minimal object.
         *
         * @param[in] size Requested allocation size in bytes.
         * @return Pointer to allocated memory, or nullptr on exhaustion.
         */
        static void * Allocate(size_t size);

        /**
         * @brief Releases a pointer returned by Allocate.
         *
         * A pointer may be freed at most once and only from the pool that allocated it, and Deallocate a nullptr does nothing.
         * Deallocate may run on any thread.
         *
         * @param[in] p Pointer previously returned by Allocate.
         * @warning
         * - Passing a pointer not allocated by this pool aborts.
         * - Double-freeing a pointer aborts if detected on the same thread.
         * - Undetected double frees are undefined behavior.
         */
        static void Deallocate(void * p);

        /**
         * @brief Resizes a block to at least @p new_size bytes.
         *
         * Preserves the contents up to min(old usable capacity, new_size). May return @p p unchanged when the existing capacity suffices.
         * Failure returns nullptr and leaves @p p valid. A @p new_size of 0 yields a minimal object.
         *
         * @param[in] p Pointer previously returned by Allocate, or nullptr.
         * @param[in] new_size Requested new size in bytes.
         * @return Resized pointer, or nullptr on exhaustion/invalid state.
         */
        static void * Reallocate(void * p, size_t new_size);

        /**
         * @brief Allocates at least @p size bytes aligned to @p alignment.
         *
         * @p alignment must be a power of two. The result is freed with Deallocate like any other block.
         *
         * @param[in] size Requested allocation size in bytes.
         * @param[in] alignment Requested power-of-two alignment in bytes.
         * @return Aligned pointer, or nullptr on invalid alignment/exhaustion.
         */
        static void * AllocateAligned(size_t size, size_t alignment);

        /**
         * @brief Returns cached free pages to the OS.
         */
        static void ReleaseFreeMemory();

        /**
         * @brief Serializes the default pool's activity counters to @p path.
         *
         * This is the tuning workflow's only library-side hook: collect during
         * a tuning build (MGKL_MEMPOOL_STATS=1), analyze outside the process
         * with tools/pool_tune, and ship the production build with
         * MGKL_MEMPOOL_STATS=0. The format is versioned text; with
         * instrumentation compiled out the file lists zero traffic.
         *
         * @param[in] path Output file path.
         * @return true on success, false if the file cannot be written.
         */
        static bool DumpStats(const char * path);
    };
} // namespace mgkl

#endif  // MGKL_MEMPOOL_MEMORY_POOL_H_
