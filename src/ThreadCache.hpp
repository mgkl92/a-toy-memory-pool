#pragma once

#include "Common.hpp"
#include "SizeClassTable.hpp"

namespace mgkl {
    class CentralCache;

    class ThreadCache {
    public:
        explicit ThreadCache(CentralCache & central) : central_(central) {
            freeList_.fill(nullptr);
            freeListSize_.fill(0);
        }

        void * allocate(size_t size);

        void deallocate(void * p, size_t size);

        ~ThreadCache();

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        void * fetchFromCentralCache(size_t sizeClass);

        void returnToCentralCache(void * start, size_t sizeClass);

        bool shouldReturnToCentralCache(size_t sizeClass);

    private:
        std::array<void *, kNumClasses> freeList_;

        std::array<size_t, kNumClasses> freeListSize_;

        CentralCache & central_;
    };
} // namespace mgkl
