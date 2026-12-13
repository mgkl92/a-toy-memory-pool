#pragma once

#include "Common.hpp"
#include "MetadataSlab.hpp"
#include "Span.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace mgkl {
    // Page-indexed span table with a lock-free read path: every Deallocate
    // consults it, so readers must never touch a lock. Three levels of a
    // 4096-wide radix tree cover the full 48-bit user address space (36-bit
    // page numbers); each 32 KiB leaf maps 4096 pages (16 MiB of span data)
    // and interior nodes are allocated from slabs on first use and never
    // freed. Writers hold a mutex and publish slots with release stores, so
    // a reader either sees nullptr or a complete Span pointer, and a page
    // only ever becomes readable after its span was registered.
    class PageMap {
    public:
        PageMap();

        void setRange(Span * span);

        void clearRange(Span * span);

        Span * get(void * block) const;

    private:
        static const size_t kBits = 12;
        static const size_t kSlots = 1ull << kBits;

        struct Leaf {
            std::atomic<Span *> slots[kSlots];
        };

        struct Node {
            std::atomic<Leaf *> kids[kSlots];
        };

        // Walks the two interior levels; caller holds mutex_.
        Leaf * leafFor(uintptr_t page);

        mutable std::mutex mutex_;
        MetadataSlab nodes_;
        MetadataSlab leaves_;
        std::atomic<Node *> root_[kSlots];
    };
} // namespace mgkl
