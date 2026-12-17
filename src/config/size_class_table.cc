#include "config/size_class_table.h"
#include "config/runtime_class_config.h"
#include "config/size_class_ladder.h"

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
            const size_t end = cell * kAlignment;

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

    SizeClassTable g_sizeClassTable;

    namespace {
        struct RuntimeConfigBootstrap {
            RuntimeConfigBootstrap() {
                InitRuntimeClassConfig();
            }
        };

        RuntimeConfigBootstrap g_runtime_config_bootstrap;
    } // namespace
} // namespace mgkl
