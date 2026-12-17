/**
 * @file memory_pool_internal.h
 * @brief Internal helper for in-process experiment tools; not part of the public contract.
 */
#ifndef MGKL_MEMPOOL_MEMORY_POOL_INTERNAL_H_
#define MGKL_MEMPOOL_MEMORY_POOL_INTERNAL_H_

#include "base/stats.h"

namespace mgkl {
    /// Copies the process-wide allocator's counters without writing a dump file.
    void SnapshotAllocatorStats(StatsSnapshot & out);
} // namespace mgkl

#endif  // MGKL_MEMPOOL_MEMORY_POOL_INTERNAL_H_
