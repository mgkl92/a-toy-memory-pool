#include "base/metadata_slab.h"

#include <sys/mman.h>

namespace mgkl {
    MetadataSlab::MetadataSlab(size_t record_size) {
        const size_t alignment = alignof(std::max_align_t);

        record_size_ = (record_size + alignment - 1) & ~(alignment - 1);
        if (record_size_ < sizeof(FreeNode)) {
            record_size_ = sizeof(FreeNode);
        }

        block_size_ = ((kBlockSize + record_size_ - 1) / record_size_) * record_size_;

        current_ = nullptr;
        remaining_ = 0;
        free_ = nullptr;
        block_count_ = 0;
    }

    void * MetadataSlab::Acquire() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (free_ != nullptr) {
            FreeNode * node = free_;
            free_ = node->next;
            return node;
        }

        if (remaining_ < record_size_) {
            void * block = mmap(nullptr, block_size_, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (block == MAP_FAILED) {
                return nullptr;
            }

            current_ = static_cast<char *>(block);
            remaining_ = block_size_;
            ++block_count_;
        }

        void * record = current_;
        current_ += record_size_;
        remaining_ -= record_size_;
        return record;
    }

    size_t MetadataSlab::block_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return block_count_;
    }

    void MetadataSlab::Release(void * record) {
        // Caller must make sure that `record` is not NULL.
        std::lock_guard<std::mutex> lock(mutex_);
        FreeNode * node = static_cast<FreeNode *>(record);
        node->next = free_;
        free_ = node;
    }
} // namespace mgkl
