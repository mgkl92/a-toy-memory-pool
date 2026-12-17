/**
 * @file config/adaptive_class_policy.h
 * @brief Window-based adaptive size-class policy controller.
 */
#ifndef MGKL_MEMPOOL_CONFIG_ADAPTIVE_CLASS_POLICY_H_
#define MGKL_MEMPOOL_CONFIG_ADAPTIVE_CLASS_POLICY_H_

#include "base/stats.h"
#include "config/runtime_class_config.h"

#include <cstddef>
#include <cstdint>

namespace mgkl {

struct AdaptivePolicyOptions {
    uint64_t min_samples = 500;          ///< Minimum allocations per class per window.
    double min_waste_ratio = 0.05;       ///< Minimum internal waste ratio to insert a class.
    uint64_t cold_max_allocs = 8;        ///< Allocation delta at or below this counts as cold.
    uint32_t cold_windows = 2;           ///< Consecutive cold windows before removing a dynamic class.
};

enum AdaptivePolicyAction {
    kNoPolicyChange = 0,
    kInsertClass = 1,
    kRemoveClass = 2,
};

struct AdaptivePolicyDecision {
    AdaptivePolicyAction action;
    size_t class_id;
    size_t class_size;
    double average_request;
    double waste_percent;
    uint32_t generation;
};

class AdaptiveClassPolicy {
public:
    explicit AdaptiveClassPolicy(const StatsSnapshot & baseline,
                                 const AdaptivePolicyOptions & options = AdaptivePolicyOptions());

    AdaptivePolicyDecision Observe(const StatsSnapshot & current);

private:
    AdaptivePolicyOptions options_;
    StatsSnapshot previous_;
    uint8_t cold_windows_[ClassConfigSnapshot::kMaxSlots];
    uint8_t inserted_by_policy_[ClassConfigSnapshot::kMaxSlots];
};

} // namespace mgkl

#endif  // MGKL_MEMPOOL_CONFIG_ADAPTIVE_CLASS_POLICY_H_
