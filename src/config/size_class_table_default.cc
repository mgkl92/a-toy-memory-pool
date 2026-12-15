// Default ladder: the tcmalloc-style geometric progression, step =
// max(8, round8(size/8)), pinned at kMaxBytes, with per-class policy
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

            size_t size = kAlignment;
            while (size <= kMaxBytes && l.count < SizeClassTable::kMaxClasses) {
                l.sizes[l.count++] = static_cast<uint32_t>(size);

                size_t step = size >> 3;
                if (step < kAlignment) {
                    step = kAlignment;
                }
                step = (step + kAlignment - 1) & ~(kAlignment - 1);
                size += step;
            }

            if (l.sizes[l.count - 1] != kMaxBytes && l.count < SizeClassTable::kMaxClasses) {
                l.sizes[l.count++] = kMaxBytes;
            }

            for (size_t c = 0; c < l.count; ++c) {
                const size_t sz = l.sizes[c];

                size_t span_pages = (sz + kPageSize - 1) / kPageSize;
                if (sz <= 8 * kPageSize && span_pages < 8) {
                    span_pages = 8;
                }
                l.pages[c] = static_cast<uint16_t>(span_pages);

                const size_t slots = (span_pages * kPageSize) / sz;
                const size_t batch_count = TransferCount(sz) < slots ? TransferCount(sz) : slots;
                l.batch[c] = static_cast<uint8_t>(batch_count);
                l.ceiling[c] = static_cast<uint16_t>(CacheCeiling(sz));
            }

            return l;
        }();

        return ladder;
    }
} // namespace mgkl
