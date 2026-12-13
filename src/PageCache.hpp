#pragma once

#include "Common.hpp"
#include "MetadataSlab.hpp"
#include "PageMap.hpp"
#include "Span.hpp"
#include "Stats.hpp"
#include <map>
#include <mutex>

namespace mgkl {
    class PageCache {
    public:
        PageCache(PageMap & map, PoolStats & stats) : pageMap_(map), stats_(stats) {}

        Span * allocateSpan(size_t npages);

        void deallocateSpan(Span * span);

        void releaseFreeSpans(size_t keepBytes);

        size_t freeBytes();

        PageMap & pageMap() {
            return pageMap_;
        }

        size_t metadataBlocks() const {
            return spans_.blocks();
        }

    private:
        void * systemAlloc(size_t npages);

        void linkFreeLocked(Span * span);

        void unlinkFreeLocked(Span * span);

        void deallocateSpanLocked(Span * span);

        void trimLocked(size_t keepBytes);

    private:
        std::map<size_t, Span *> freeSpans_;

        PageMap & pageMap_;

        PoolStats & stats_;

        MetadataSlab spans_ { sizeof(Span) };

        std::mutex mutex_;

        size_t freeBytes_ = 0;
    };
} // namespace mgkl
