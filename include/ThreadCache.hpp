#pragma once

#include "Common.hpp"
#include "SizeClassTable.hpp"

namespace mgkl {
    class ThreadCache {
    public:
        static ThreadCache * getInstance() {
            static thread_local ThreadCache instance;
            return &instance;
        }

        void * allocate(size_t size);

        void deallocate(void * p, size_t size);

        ~ThreadCache();

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        ThreadCache() {
            freeList_.fill(nullptr);
            freeListSize_.fill(0);
        }

        void * fetchFromCentralCache(size_t sizeClass);

        void returnToCentralCache(void * start, size_t sizeClass);

        bool shouldReturnToCentralCache(size_t sizeClass);

    private:
        std::array<void *, kNumClasses> freeList_;

        std::array<size_t, kNumClasses> freeListSize_;
    };
} // namespace mgkl
