#include "../include/PageMap.hpp"

namespace mgkl {
    void PageMap::setRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / PAGE_SIZE;

        for (size_t i = 0; i < span->pages; ++i) {
            pages_[first + i] = span;
        }
    }

    void PageMap::clearRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / PAGE_SIZE;

        for (size_t i = 0; i < span->pages; ++i) {
            pages_.erase(first + i);
        }
    }

    Span * PageMap::get(void * block) const {
        std::lock_guard<std::mutex> lock(mutex_);

        uintptr_t page = reinterpret_cast<uintptr_t>(block) / PAGE_SIZE;
        auto it = pages_.find(page);
        return it == pages_.end() ? nullptr : it->second;
    }
} // namespace mgkl
