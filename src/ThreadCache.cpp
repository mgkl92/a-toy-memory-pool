#include "../include/ThreadCache.hpp"
#include "../include/CentralCache.hpp"
#include <cstddef>
#include <stdlib.h>

namespace mgkl {
    void * ThreadCache::allocate(size_t size) {
        if (size == 0) {
            size = ALIGNMENT;
        }

        if (size > MAX_BYTES) {
            return malloc(size);
        }

        size_t index = SizeClass::getIndex(size);

        if (void * p = freeList_[index]) {
            freeList_[index] = *reinterpret_cast<void **>(p);
            --freeListSize_[index];
            return p;
        }

        return fetchFromCentralCache(index);
    }

    ThreadCache::~ThreadCache() {
        for (size_t index = 0; index < FREE_LIST_SIZE; ++index) {
            void * head = freeList_[index];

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

            CentralCache::getInstance().returnRange(head, tail, count, index);

            freeList_[index] = nullptr;
            freeListSize_[index] = 0;
        }
    }

    void ThreadCache::deallocate(void * p, size_t size) {
        if (size > MAX_BYTES) {
            free(p);
            return;
        }

        size_t index = SizeClass::getIndex(size);

        *reinterpret_cast<void **>(p) = freeList_[index];
        freeList_[index] = p;
        ++freeListSize_[index];

        if (shouldReturnToCentralCache(index)) {
            returnToCentralCache(freeList_[index], size);
        }
    }

    bool ThreadCache::shouldReturnToCentralCache(size_t index) {
        const size_t size = (index + 1) * ALIGNMENT;

        return (freeListSize_[index] > cacheCeiling(size));
    }

    void * ThreadCache::fetchFromCentralCache(size_t index) {
        void * start = CentralCache::getInstance().fetchRange(index);
        if (!start) {
            return nullptr;
        }

        void * res = start;
        freeList_[index] = *reinterpret_cast<void **>(start);

        size_t batchNum = 0;
        void * cur = start;

        while (cur != nullptr) {
            ++batchNum;
            cur = *reinterpret_cast<void **>(cur);
        }

        if (batchNum > 0) {
            freeListSize_[index] += batchNum - 1;
        }

        return res;
    }

    void ThreadCache::returnToCentralCache(void * start, size_t size) {
        size_t index = SizeClass::getIndex(size);

        size_t batchNum = freeListSize_[index];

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
        freeListSize_[index] = keepNum;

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

        CentralCache::getInstance().returnRange(nextNode, tail, count, index);
    }
} // namespace mgkl
