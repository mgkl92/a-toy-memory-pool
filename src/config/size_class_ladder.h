#ifndef MEMPOOL_SRC_CONFIG_SIZE_CLASS_LADDER_H_
#define MEMPOOL_SRC_CONFIG_SIZE_CLASS_LADDER_H_


#include "config/size_class_table.h"

namespace mgkl {
    // The raw size-class table definition: what the pool was compiled with.
    // SizeClassTable (lookup structures, index grid) is always the library;
    // this ladder is the injectable part. Exactly one translation unit
    // defines ActiveLadder(): the default geometric ladder, or a generated
    // one swapped in via MEMPOOL_TABLE_SRC at configure time. Pool tuning
    // ships as a build input, not a code edit.
    struct SizeClassLadder {
        size_t count;
        uint32_t sizes[SizeClassTable::kMaxClasses];
        uint8_t batch[SizeClassTable::kMaxClasses];
        uint16_t ceiling[SizeClassTable::kMaxClasses];
        uint16_t pages[SizeClassTable::kMaxClasses];
    };

    const SizeClassLadder & ActiveLadder();
} // namespace mgkl


#endif  // MEMPOOL_SRC_CONFIG_SIZE_CLASS_LADDER_H_
