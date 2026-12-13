// Default ladder: the tcmalloc-style geometric progression, step =
// max(8, round8(size/8)), pinned at MAX_BYTES, with per-class policy
// derived from Common.hpp helpers. Replace at build time by passing
// -DMEMPOOL_TABLE_SRC=/path/to/custom.cpp compiling against
// SizeClassLadder.hpp; this file must then be excluded from the target.

#include "config/size_class_ladder.h"

#include "base/common.h"

namespace mgkl {
    const SizeClassLadder & ActiveLadder() {
        static const SizeClassLadder ladder = [] {
            SizeClassLadder l;
            l.count = 0;

            size_t size = ALIGNMENT;
            while (size <= MAX_BYTES && l.count < SizeClassTable::kMaxClasses) {
                l.sizes[l.count++] = static_cast<uint32_t>(size);

                size_t step = size >> 3;
                if (step < ALIGNMENT) {
                    step = ALIGNMENT;
                }
                step = (step + ALIGNMENT - 1) & ~(ALIGNMENT - 1);
                size += step;
            }

            if (l.sizes[l.count - 1] != MAX_BYTES && l.count < SizeClassTable::kMaxClasses) {
                l.sizes[l.count++] = MAX_BYTES;
            }

            for (size_t c = 0; c < l.count; ++c) {
                const size_t sz = l.sizes[c];

                size_t span_pages = (sz + PAGE_SIZE - 1) / PAGE_SIZE;
                if (sz <= 8 * PAGE_SIZE && span_pages < 8) {
                    span_pages = 8;
                }
                l.pages[c] = static_cast<uint16_t>(span_pages);

                const size_t slots = (span_pages * PAGE_SIZE) / sz;
                const size_t batch_count = TransferCount(sz) < slots ? TransferCount(sz) : slots;
                l.batch[c] = static_cast<uint8_t>(batch_count);
                l.ceiling[c] = static_cast<uint16_t>(CacheCeiling(sz));
            }

            return l;
        }();

        return ladder;
    }
} // namespace mgkl
