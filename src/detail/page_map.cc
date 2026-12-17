#include "detail/page_map.h"

#include <new>

namespace mgkl {
    PageMap::PageMap() : nodes_(sizeof(Node)), leaves_(sizeof(Leaf)), root_() {
    }

    PageMap::Leaf * PageMap::LeafFor(uintptr_t page, bool create) {
        const size_t l1 = page >> (2 * kBits);
        Node * node = root_[l1].load(std::memory_order_relaxed);

        if (node == nullptr) {
            if (!create) {
                return nullptr;
            }
            node = static_cast<Node *>(nodes_.Acquire());
            if (node == nullptr) {
                return nullptr;
            }
            for (size_t i = 0; i < kSlots; ++i) {
                new (&node->kids[i]) std::atomic<Leaf *>(nullptr);
            }
            root_[l1].store(node, std::memory_order_release);
        }

        const size_t l2 = (page >> kBits) & (kSlots - 1);
        Leaf * leaf = node->kids[l2].load(std::memory_order_relaxed);

        if (leaf == nullptr) {
            if (!create) {
                return nullptr;
            }
            leaf = static_cast<Leaf *>(leaves_.Acquire());
            if (leaf == nullptr) {
                return nullptr;
            }
            for (size_t i = 0; i < kSlots; ++i) {
                new (&leaf->slots[i]) std::atomic<Span *>(nullptr);
            }
            node->kids[l2].store(leaf, std::memory_order_release);
        }

        return leaf;
    }

    bool PageMap::SetRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        // Preflight every leaf before publishing any slot so allocation failure leaves the map untouched.
        Leaf * leaf = nullptr;
        size_t cached_l1 = kSlots;
        size_t cached_l2 = kSlots;
        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / kPageSize;

        for (size_t i = 0; i < span->pages; ++i) {
            const uintptr_t page = first + i;
            const size_t l1 = page >> (2 * kBits);
            const size_t l2 = (page >> kBits) & (kSlots - 1);

            if (l1 != cached_l1 || l2 != cached_l2) {
                leaf = LeafFor(page, true);
                if (leaf == nullptr) {
                    return false;
                }
                cached_l1 = l1;
                cached_l2 = l2;
            }
        }

        leaf = nullptr;
        cached_l1 = kSlots;
        cached_l2 = kSlots;
        for (size_t i = 0; i < span->pages; ++i) {
            const uintptr_t page = first + i;
            const size_t l1 = page >> (2 * kBits);
            const size_t l2 = (page >> kBits) & (kSlots - 1);

            if (l1 != cached_l1 || l2 != cached_l2) {
                leaf = LeafFor(page, false);
                cached_l1 = l1;
                cached_l2 = l2;
            }

            if (leaf != nullptr) {
                leaf->slots[page & (kSlots - 1)].store(span, std::memory_order_release);
            }
        }
        return true;
    }

    void PageMap::ClearRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        Leaf * leaf = nullptr;
        size_t cached_l1 = kSlots;
        size_t cached_l2 = kSlots;
        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / kPageSize;

        for (size_t i = 0; i < span->pages; ++i) {
            const uintptr_t page = first + i;
            const size_t l1 = page >> (2 * kBits);
            const size_t l2 = (page >> kBits) & (kSlots - 1);

            if (l1 != cached_l1 || l2 != cached_l2) {
                leaf = LeafFor(page, false);
                cached_l1 = l1;
                cached_l2 = l2;
            }

            if (leaf != nullptr) {
                leaf->slots[page & (kSlots - 1)].store(nullptr, std::memory_order_release);
            }
        }
    }

} // namespace mgkl
