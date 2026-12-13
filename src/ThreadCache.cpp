#include "../include/ThreadCache.hpp"
#include "../include/CentralCache.hpp"
#include "../include/SizeClassTable.hpp"
#include <cstddef>

namespace mgkl {
    void * ThreadCache::allocate(size_t size) {
        if (size == 0) {
            size = ALIGNMENT;
        }

        const size_t sizeClass = sizeClasses().classOf(size);
        if (sizeClass == SizeClassTable::kNoClass) {
            return CentralCache::getInstance().allocateLarge(size);
        }

        if (void * p = freeList_[sizeClass]) {
            freeList_[sizeClass] = *reinterpret_cast<void **>(p);
            --freeListSize_[sizeClass];
            return p;
        }

        return fetchFromCentralCache(sizeClass);
    }

    ThreadCache::~ThreadCache() {
        const SizeClassTable & table = sizeClasses();

        for (size_t sizeClass = 0; sizeClass < table.count; ++sizeClass) {
            void * head = freeList_[sizeClass];

            if (head == nullptr) {
                continue;
            }

            void * tail = head;
            size_t count = 1;

            while (true) {
                void * next = *reinterpret_cast<void **>(tail);
                if (next == nullptr) {
                    break;
                }

                tail = next;
                ++count;
            }

            CentralCache::getInstance().returnRange(head, tail, count, sizeClass);

            freeList_[sizeClass] = nullptr;
            freeListSize_[sizeClass] = 0;
        }
    }

    void ThreadCache::deallocate(void * p, size_t size) {
        const size_t sizeClass = sizeClasses().classOf(size);
        if (sizeClass == SizeClassTable::kNoClass) {
            CentralCache::getInstance().deallocateLarge(p);
            return;
        }

        *reinterpret_cast<void **>(p) = freeList_[sizeClass];
        freeList_[sizeClass] = p;
        ++freeListSize_[sizeClass];

        if (shouldReturnToCentralCache(sizeClass)) {
            returnToCentralCache(freeList_[sizeClass], sizeClass);
        }
    }

    bool ThreadCache::shouldReturnToCentralCache(size_t sizeClass) {
        return (freeListSize_[sizeClass] > sizeClasses().ceiling[sizeClass]);
    }

    void * ThreadCache::fetchFromCentralCache(size_t sizeClass) {
        void * start = CentralCache::getInstance().fetchRange(sizeClass);
        if (!start) {
            return nullptr;
        }

        void * res = start;
        freeList_[sizeClass] = *reinterpret_cast<void **>(start);

        size_t batchNum = 0;
        void * cur = start;

        while (cur != nullptr) {
            ++batchNum;
            cur = *reinterpret_cast<void **>(cur);
        }

        if (batchNum > 0) {
            freeListSize_[sizeClass] += batchNum - 1;
        }

        return res;
    }

    void ThreadCache::returnToCentralCache(void * start, size_t sizeClass) {
        size_t batchNum = freeListSize_[sizeClass];

        if (start == nullptr || batchNum <= 1) {
            return;
        }

        size_t keepNum = std::max(batchNum / 4, size_t(1));

        char * splitNode = static_cast<char *>(start);
        for (size_t i = 1; i < keepNum; ++i) {
            void * next = *reinterpret_cast<void **>(splitNode);
            if (next == nullptr) {
                return;
            }
            splitNode = static_cast<char *>(next);
        }

        void * nextNode = *reinterpret_cast<void **>(splitNode);
        if (nextNode == nullptr) {
            return;
        }

        *reinterpret_cast<void **>(splitNode) = nullptr;
        freeListSize_[sizeClass] = keepNum;

        void * tail = nextNode;
        size_t count = 1;

        while (true) {
            void * next = *reinterpret_cast<void **>(tail);
            if (next == nullptr) {
                break;
            }

            tail = next;
            ++count;
        }

        CentralCache::getInstance().returnRange(nextNode, tail, count, sizeClass);
    }
} // namespace mgkl
