#include "base/metadata_slab.h"

#include <sys/mman.h>

namespace mgkl {
    MetadataSlab::MetadataSlab(size_t recordSize) {
        const size_t alignment = alignof(std::max_align_t);

        recordSize_ = (recordSize + alignment - 1) & ~(alignment - 1);
        if (recordSize_ < sizeof(FreeNode)) {
            recordSize_ = sizeof(FreeNode);
        }

        blockSize_ = ((kBlockSize + recordSize_ - 1) / recordSize_) * recordSize_;

        current_ = nullptr;
        remaining_ = 0;
        free_ = nullptr;
        blockCount_ = 0;
    }

    void * MetadataSlab::Acquire() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (free_ != nullptr) {
            FreeNode * node = free_;
            free_ = node->next;
            return node;
        }

        if (remaining_ < recordSize_) {
            void * block = mmap(nullptr, blockSize_, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (block == MAP_FAILED) {
                return nullptr;
            }

            current_ = static_cast<char *>(block);
            remaining_ = blockSize_;
            ++blockCount_;
        }

        void * record = current_;
        current_ += recordSize_;
        remaining_ -= recordSize_;
        return record;
    }

    size_t MetadataSlab::block_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return blockCount_;
    }

    void MetadataSlab::Release(void * record) {
        // Caller must make sure that `record` is not NULL.
        std::lock_guard<std::mutex> lock(mutex_);
        FreeNode * node = static_cast<FreeNode *>(record);
        node->next = free_;
        free_ = node;
    }
} // namespace mgkl
