#include "SizeClassLadder.hpp"

namespace mgkl {
    SizeClassTable::SizeClassTable() {
        const SizeClassLadder & ladder = ActiveLadder();

        count = ladder.count;
        for (size_t c = 0; c < count; ++c) {
            sizes[c] = ladder.sizes[c];
            batch[c] = ladder.batch[c];
            ceiling[c] = ladder.ceiling[c];
            pages[c] = ladder.pages[c];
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
