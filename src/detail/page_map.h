/**
 * @file detail/page_map.h
 * @brief Lock-free page-to-span reverse index backed by a three-level radix table.
 */
#ifndef MGKL_MEMPOOL_DETAIL_PAGE_MAP_H_
#define MGKL_MEMPOOL_DETAIL_PAGE_MAP_H_

#include "base/common.h"
#include "base/metadata_slab.h"
#include "base/span.h"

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

        bool SetRange(Span * span);

        void ClearRange(Span * span);

        Span * GetSpan(void * block) const {
            const uintptr_t page = reinterpret_cast<uintptr_t>(block) / kPageSize;

            Node * node = root_[page >> (2 * kBits)].load(std::memory_order_acquire);
            if (node == nullptr) {
                return nullptr;
            }

            Leaf * leaf = node->kids[(page >> kBits) & (kSlots - 1)].load(std::memory_order_acquire);
            if (leaf == nullptr) {
                return nullptr;
            }

            return leaf->slots[page & (kSlots - 1)].load(std::memory_order_acquire);
        }

    private:
        static const size_t kBits = 12;
        static const size_t kSlots = 1ull << kBits;

        struct Leaf {
            std::atomic<Span *> slots[kSlots];
        };

        struct Node {
            std::atomic<Leaf *> kids[kSlots];
        };

        // Walks the two interior levels; caller holds mutex_. When create is false, missing nodes are not allocated.
        Leaf * LeafFor(uintptr_t page, bool create);

        mutable std::mutex mutex_;
        MetadataSlab nodes_;
        MetadataSlab leaves_;
        std::atomic<Node *> root_[kSlots];
    };
} // namespace mgkl


#endif  // MGKL_MEMPOOL_DETAIL_PAGE_MAP_H_
