#include "../include/MemoryPool.hpp"

#include "Pool.hpp"

namespace mgkl {
    void * MemoryPool::Allocate(size_t size) {
        return DefaultPool().Allocate(size);
    }

    void MemoryPool::Deallocate(void * p) {
        DefaultPool().Deallocate(p);
    }

    void MemoryPool::ReleaseFreeMemory() {
        DefaultPool().ReleaseFreeSpans(0);
    }
} // namespace mgkl
