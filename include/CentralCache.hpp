#pragma once

#include "Common.hpp"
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

        void * fetchRange(size_t index);
        void returnRange(void * head, void * tail, size_t count, size_t index);

    private:
        CentralCache();

        Span * createSpanLocked(size_t index, size_t size);

        void linkSpanLocked(size_t index, Span * span);

        void unlinkSpanLocked(size_t index, Span * span);

    private:
        std::array<std::atomic_flag, FREE_LIST_SIZE> locks_;

        std::array<Span *, FREE_LIST_SIZE> spans_;

        PageMap * pageMap_;
    };
} // namespace mgkl
