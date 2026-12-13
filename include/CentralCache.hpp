#pragma once

#include "Common.hpp"
#include "SizeClassTable.hpp"
#include "Span.hpp"
#include <atomic>

namespace mgkl {
    class PageMap;

    class CentralCache {
    public:
        static CentralCache & getInstance() {
            static CentralCache instance;
            return instance;
        }

        void * fetchRange(size_t sizeClass);
        void returnRange(void * head, void * tail, size_t count, size_t sizeClass);

        void * allocateLarge(size_t size);
        void deallocateLarge(void * p);

    private:
        static const size_t kNumClasses = SizeClassTable::kMaxClasses;

        CentralCache();

        Span * createSpanLocked(size_t sizeClass);

        void linkSpanLocked(size_t sizeClass, Span * span);

        void unlinkSpanLocked(size_t sizeClass, Span * span);

    private:
        std::array<std::atomic_flag, kNumClasses> locks_;

        std::array<Span *, kNumClasses> spans_;

        PageMap * pageMap_;
    };
} // namespace mgkl
