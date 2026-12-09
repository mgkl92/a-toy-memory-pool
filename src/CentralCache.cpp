#include "../include/CentralCache.hpp"
#include "../include/PageCache.hpp"

#include <atomic>
#include <cassert>
#include <cstddef>
#include <thread>

namespace mgkl {
    static const size_t SPAN_PAGES = 8;
    static const size_t TRANSFER_BYTES = 64 * 1024;
    static const size_t MIN_TRANSFER_OBJECTS = 2;
    static const size_t MAX_TRANSFER_OBJECTS = 32;

    static size_t transferCount(size_t size) {
        size_t count = TRANSFER_BYTES / size;

        if (count < MIN_TRANSFER_OBJECTS) {
            return MIN_TRANSFER_OBJECTS;
        }

        if (count > MAX_TRANSFER_OBJECTS) {
            return MAX_TRANSFER_OBJECTS;
        }

        return count;
    }

    void * CentralCache::fetchRange(size_t index) {
        if (index >= FREE_LIST_SIZE) {
            return nullptr;
        }

        while (locks_[index].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        void * res = nullptr;
        const size_t size = (index + 1) * ALIGNMENT;
        try {
            res = centralFreeList_[index].load(std::memory_order_relaxed);

            if (!res) {
                res = fetchFromPageCache(size);

                if (!res) {
                    locks_[index].clear(std::memory_order_release);
                    return nullptr;
                }

                char * start = static_cast<char *>(res);
                size_t blockNum = (SPAN_PAGES * PageCache::PAGE_SIZE) / size;

                if (blockNum > 1) {
                    for (size_t i = 1; i < blockNum; ++i) {
                        void * cur = start + (i - 1) * size;
                        void * next = start + i * size;
                        *reinterpret_cast<void **>(cur) = next;
                    }
                    *reinterpret_cast<void **>(start + (blockNum - 1) * size) = nullptr;
                }
            }

            size_t batch = transferCount(size);
            void * tail = res;
            size_t taken = 1;

            while (taken < batch) {
                void * next = *reinterpret_cast<void **>(tail);
                if (next == nullptr) {
                    break;
                }

                tail = next;
                ++taken;
            }

            void * rest = *reinterpret_cast<void **>(tail);
            *reinterpret_cast<void **>(tail) = nullptr;

            centralFreeList_[index].store(rest, std::memory_order_release);
        } catch (...) {
            locks_[index].clear(std::memory_order_release);
            throw;
        }

        locks_[index].clear(std::memory_order_release);

        return res;
    }

    void CentralCache::returnRange(void * start, size_t size, size_t index) {
        if (!start || index >= FREE_LIST_SIZE) {
            return;
        }

        while (locks_[index].test_and_set(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        try {
            void * end = start;
            size_t count = 1;

            while (*reinterpret_cast<void **>(end) != nullptr && count < size) {
                end = *reinterpret_cast<void **>(end);
                ++count;
            }

            void * cur = centralFreeList_[index].load(std::memory_order_relaxed);
            *reinterpret_cast<void **>(end) = cur;
            centralFreeList_[index].store(start, std::memory_order_release);
        } catch (...) {
            locks_[index].clear(std::memory_order_release);
            throw;
        }

        locks_[index].clear(std::memory_order_release);
    }

    void * CentralCache::fetchFromPageCache(size_t size) {
        size_t numPages = (size + PageCache::PAGE_SIZE - 1) / PageCache::PAGE_SIZE;

        if (size <= SPAN_PAGES * PageCache::PAGE_SIZE) {
            return PageCache::getInstance().allocateSpan(SPAN_PAGES);
        } else {
            return PageCache::getInstance().allocateSpan(numPages);
        }
    }
} // namespace mgkl
