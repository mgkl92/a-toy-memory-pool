#pragma once

#include <cstddef>

namespace mgkl
{
    // Fixed-size record allocator backed by anonymous mappings. Blocks are
    // bump-allocated and released records go on a singly linked free list.
    // Must not be called with the same lock held twice; the owner (PageCache)
    // serializes access. acquire() returns nullptr only if a new block cannot
    // be mapped. Blocks are never returned to the OS; the ceiling is one
    // block per recordSize * records-lived-so-far, i.e. tiny.
    class MetadataSlab
    {
    public:
        explicit MetadataSlab(size_t recordSize);

        void *acquire();

        void release(void *record);

        size_t blocks() const
        {
            return blockCount_;
        }

    private:
        static const size_t kBlockSize = 64 * 1024;

        struct FreeNode
        {
            FreeNode *next;
        };

        size_t recordSize_; // the size of each record
        size_t blockSize_;  // the size of each block

        char *current_;   // the next record to hand out
        size_t remaining_; // bytes left in the current block

        FreeNode *free_; // the head of returned records

        size_t blockCount_; // the count of allocated blocks by `mmap`
    };
} // namespace mgkl
