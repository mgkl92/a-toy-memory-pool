#ifndef MGKL_MEMPOOL_BASE_METADATA_SLAB_H_
#define MGKL_MEMPOOL_BASE_METADATA_SLAB_H_


#include <cstddef>
#include <mutex>

namespace mgkl
{
    // Fixed-size record allocator backed by anonymous mappings. Blocks are
    // bump-allocated and released records go on a singly linked free list.
    // Self-locking: PageCache sharded its single mutex, so the slab can no
    // longer assume one external serializer. Lock order is bucket -> slab;
    // the slab never calls back into the page cache. Acquire() returns
    // nullptr only if a new block cannot be mapped. Blocks are never
    // returned to the OS; the ceiling is tiny.
    class MetadataSlab
    {
    public:
        explicit MetadataSlab(size_t record_size);

        void *Acquire();

        void Release(void *record);

        size_t block_count() const;

    private:
        static const size_t kBlockSize = 64 * 1024;

        struct FreeNode
        {
            FreeNode *next;
        };

        size_t record_size_; // the size of each record
        size_t block_size_;  // the size of each block

        char *current_;   // the next record to hand out
        size_t remaining_; // bytes left in the current block

        FreeNode *free_; // the head of returned records

        size_t block_count_; // the count of allocated blocks by `mmap`

        mutable std::mutex mutex_;
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_BASE_METADATA_SLAB_H_
