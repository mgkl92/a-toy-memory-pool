/**
 * @file base/metadata_slab.h
 * @brief Fixed-size record allocator backed by anonymous mappings.
 */
#ifndef MGKL_MEMPOOL_BASE_METADATA_SLAB_H_
#define MGKL_MEMPOOL_BASE_METADATA_SLAB_H_


#include <cstddef>
#include <mutex>

namespace mgkl
{
    /**
     * @brief Fixed-size record allocator backed by anonymous mappings.
     *
     * Blocks are bump-allocated and released records go on a singly linked
     * free list. The slab is self-locking: PageCache sharded its single mutex,
     * so the slab can no longer assume one external serializer. Lock order is
     * bucket -> slab; the slab never calls back into the page cache. Acquire()
     * returns nullptr only if a new block cannot be mapped. Blocks are never
     * returned to the OS; the ceiling is tiny.
     */
    class MetadataSlab
    {
    public:
        /// @brief Creates a slab whose records are at least @p record_size bytes.
        explicit MetadataSlab(size_t record_size);

        /// @brief Returns a free record, mapping a new block when needed.
        /// @return A record, or nullptr if a block cannot be mapped.
        void *Acquire();

        /// @brief Returns @p record to the free list.
        /// @pre @p record is not nullptr.
        void Release(void *record);

        /// @brief Returns the number of blocks mapped so far.
        size_t block_count() const;

    private:
        static const size_t kBlockBytes = 64 * 1024; ///< Bytes requested per block.

        /// Free-list link stored in a released record.
        struct FreeNode
        {
            FreeNode *next; ///< Next free record.
        };

        size_t record_size_; ///< Size of each record in bytes.
        size_t block_size_;  ///< Size of each mapped block in bytes.

        char *next_record_;     ///< Next record to hand out in the current block.
        size_t remaining_bytes_; ///< Bytes left in the current block.

        FreeNode *free_head_; ///< Head of the returned-record list.

        size_t block_count_; ///< Number of blocks allocated by mmap.

        mutable std::mutex mutex_; ///< Guards all slab state.
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_METADATA_SLAB_H_
