#include "SizeClassTable.hpp"

namespace mgkl {
    SizeClassTable::SizeClassTable() {
        size_t steps[kMaxClasses];
        size_t stepCount = 0;

        for (size_t size = ALIGNMENT; size <= MAX_BYTES && stepCount < kMaxClasses;) {
            steps[stepCount++] = size;

            size_t step = size >> 3;
            if (step < ALIGNMENT) {
                step = ALIGNMENT;
            }
            step = (step + ALIGNMENT - 1) & ~(ALIGNMENT - 1);

            size += step;
        }

        if (steps[stepCount - 1] != MAX_BYTES && stepCount < kMaxClasses) {
            steps[stepCount++] = MAX_BYTES;
        }

        count = stepCount;

        for (size_t c = 0; c < count; ++c) {
            const size_t size = steps[c];
            sizes[c] = static_cast<uint32_t>(size);

            size_t spanPages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
            if (size <= 8 * PAGE_SIZE && spanPages < 8) {
                spanPages = 8;
            }
            pages[c] = static_cast<uint16_t>(spanPages);

            // fetchRange pulls from one span's free list, so a batch larger
            // than the span's object count is fictional: the refill silently
            // delivers fewer objects than the policy claims. Cap it.
            const size_t slots = (static_cast<size_t>(spanPages) * PAGE_SIZE) / size;
            const size_t batchCount = transferCount(size) < slots ? transferCount(size) : slots;
            batch[c] = static_cast<uint8_t>(batchCount);
            ceiling[c] = static_cast<uint16_t>(cacheCeiling(size));
        }

        for (size_t cell = 0; cell < kSmallCells; ++cell) {
            const size_t end = cell * ALIGNMENT;

            size_t cls = kNoClass;
            for (size_t c = 0; c < count; ++c) {
                if (sizes[c] >= end) {
                    cls = c;
                    break;
                }
            }
            index[cell] = static_cast<uint8_t>(cls);
        }
    }

    const SizeClassTable & sizeClasses() {
        static const SizeClassTable table;
        return table;
    }
} // namespace mgkl
