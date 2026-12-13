#include "PageMap.hpp"

#include <new>

namespace mgkl {
    PageMap::PageMap() : nodes_(sizeof(Node)), leaves_(sizeof(Leaf)), root_() {
    }

    PageMap::Leaf * PageMap::leafFor(uintptr_t page) {
        const size_t l1 = page >> (2 * kBits);
        Node * node = root_[l1].load(std::memory_order_relaxed);

        if (node == nullptr) {
            node = static_cast<Node *>(nodes_.acquire());
            for (size_t i = 0; i < kSlots; ++i) {
                new (&node->kids[i]) std::atomic<Leaf *>(nullptr);
            }
            root_[l1].store(node, std::memory_order_release);
        }

        const size_t l2 = (page >> kBits) & (kSlots - 1);
        Leaf * leaf = node->kids[l2].load(std::memory_order_relaxed);

        if (leaf == nullptr) {
            leaf = static_cast<Leaf *>(leaves_.acquire());
            for (size_t i = 0; i < kSlots; ++i) {
                new (&leaf->slots[i]) std::atomic<Span *>(nullptr);
            }
            node->kids[l2].store(leaf, std::memory_order_release);
        }

        return leaf;
    }

    void PageMap::setRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        Leaf * leaf = nullptr;
        size_t cachedL1 = kSlots;
        size_t cachedL2 = kSlots;
        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / PAGE_SIZE;

        for (size_t i = 0; i < span->pages; ++i) {
            const uintptr_t page = first + i;
            const size_t l1 = page >> (2 * kBits);
            const size_t l2 = (page >> kBits) & (kSlots - 1);

            if (l1 != cachedL1 || l2 != cachedL2) {
                leaf = leafFor(page);
                cachedL1 = l1;
                cachedL2 = l2;
            }

            leaf->slots[page & (kSlots - 1)].store(span, std::memory_order_release);
        }
    }

    void PageMap::clearRange(Span * span) {
        std::lock_guard<std::mutex> lock(mutex_);

        Leaf * leaf = nullptr;
        size_t cachedL1 = kSlots;
        size_t cachedL2 = kSlots;
        uintptr_t first = reinterpret_cast<uintptr_t>(span->base) / PAGE_SIZE;

        for (size_t i = 0; i < span->pages; ++i) {
            const uintptr_t page = first + i;
            const size_t l1 = page >> (2 * kBits);
            const size_t l2 = (page >> kBits) & (kSlots - 1);

            if (l1 != cachedL1 || l2 != cachedL2) {
                leaf = leafFor(page);
                cachedL1 = l1;
                cachedL2 = l2;
            }

            leaf->slots[page & (kSlots - 1)].store(nullptr, std::memory_order_release);
        }
    }

    Span * PageMap::get(void * block) const {
        const uintptr_t page = reinterpret_cast<uintptr_t>(block) / PAGE_SIZE;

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
} // namespace mgkl
