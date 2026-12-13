#pragma once

#include "Common.hpp"
#include "SizeClassTable.hpp"
#include "Span.hpp"
#include "Stats.hpp"
#include <atomic>

namespace mgkl {
    class PageCache;
    class PageMap;

    class CentralCache {
    public:
        CentralCache(PageCache & pages, PoolStats & stats);

        void * fetchRange(size_t sizeClass, size_t * countOut);
        void returnRange(void * head, void * tail, size_t count, size_t sizeClass);

        void * allocateLarge(size_t size);
        void deallocateLarge(void * p);

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        Span * createSpanLocked(size_t sizeClass);

        void linkSpanLocked(size_t sizeClass, Span * span);

        void unlinkSpanLocked(size_t sizeClass, Span * span);

    private:
        std::array<std::atomic_flag, kNumClasses> locks_;

        std::array<Span *, kNumClasses> spans_;

        PageCache & pages_;

        PageMap & pageMap_;

        PoolStats & stats_;
    };
} // namespace mgkl
