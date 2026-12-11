#pragma once

#include "Common.hpp"
#include "Span.hpp"
#include <cstdint>
#include <map>
#include <mutex>

namespace mgkl {
    class PageMap {
    public:
        PageMap() = default;

        void setRange(Span * span);

        void clearRange(Span * span);

        Span * get(void * block) const;

    private:
        std::map<uintptr_t, Span *> pages_;

        mutable std::mutex mutex_;
    };
} // namespace mgkl
