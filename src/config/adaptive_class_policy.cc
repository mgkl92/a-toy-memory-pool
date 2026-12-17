#include "config/adaptive_class_policy.h"

#include <cstring>

namespace mgkl {

AdaptiveClassPolicy::AdaptiveClassPolicy(const StatsSnapshot & baseline,
                                         const AdaptivePolicyOptions & options)
    : options_(options), previous_(baseline) {
    std::memset(cold_windows_, 0, sizeof(cold_windows_));
    std::memset(inserted_by_policy_, 0, sizeof(inserted_by_policy_));
}

AdaptivePolicyDecision AdaptiveClassPolicy::Observe(const StatsSnapshot & current) {
    const ClassConfigRead config_read;
    const ClassConfigSnapshot & config = config_read.Snapshot();

    AdaptivePolicyDecision decision = {
        kNoPolicyChange, 0, 0, 0.0, 0.0, config.generation
    };

    size_t best_target = 0;
    size_t best_hot_id = 0;
    double best_average = 0.0;
    double best_waste = 0.0;
    double best_score = 0.0;

    size_t remove_id = static_cast<size_t>(config.next_class_id);
    size_t remove_size = 0;

    for (size_t i = 0; i < config.active_count; ++i) {
        const size_t id = config.active[i].class_id;
        const uint64_t d_allocs = current.allocs[id] - previous_.allocs[id];
        const uint64_t d_requested = current.requested_bytes[id] - previous_.requested_bytes[id];

        if (config.dynamic[id] && inserted_by_policy_[id]) {
            if (d_allocs <= options_.cold_max_allocs) {
                if (cold_windows_[id] < 255) {
                    ++cold_windows_[id];
                }
                if (cold_windows_[id] >= options_.cold_windows && remove_id == config.next_class_id) {
                    remove_id = id;
                    remove_size = config.active[i].size;
                }
            } else {
                cold_windows_[id] = 0;
            }
        }

        if (d_allocs < options_.min_samples || d_requested == 0) {
            continue;
        }

        const double average = static_cast<double>(d_requested) / static_cast<double>(d_allocs);
        const size_t average_ceil = static_cast<size_t>((d_requested + d_allocs - 1) / d_allocs);
        const size_t target = (average_ceil + kAlignment - 1) & ~(kAlignment - 1);
        const size_t class_size = config.SizeOf(id);

        if (target < kAlignment || target >= class_size || target > kMaxBytes) {
            continue;
        }

        const size_t prev_size = i == 0 ? 0 : config.active[i - 1].size;
        if (target <= prev_size) {
            continue;
        }

        bool target_exists = false;
        for (size_t j = 0; j < config.active_count; ++j) {
            if (config.active[j].size == target) {
                target_exists = true;
                break;
            }
        }
        if (target_exists) {
            continue;
        }

        const double waste = (static_cast<double>(class_size) - average) /
                             static_cast<double>(class_size);
        if (waste < options_.min_waste_ratio) {
            continue;
        }

        const double score = waste * static_cast<double>(d_requested);
        if (score > best_score) {
            best_score = score;
            best_target = target;
            best_hot_id = id;
            best_average = average;
            best_waste = waste * 100.0;
        }
    }

    if (best_target != 0) {
        if (RuntimeClassConfig::AddClassWithDerivedPolicy(best_target)) {
            const ClassConfigRead next_read;
            const ClassConfigSnapshot & next_config = next_read.Snapshot();
            decision.action = kInsertClass;
            decision.class_id = next_config.ClassOf(best_target);
            decision.class_size = best_target;
            decision.average_request = best_average;
            decision.waste_percent = best_waste;
            decision.generation = next_config.generation;
            if (decision.class_id < ClassConfigSnapshot::kMaxSlots) {
                inserted_by_policy_[decision.class_id] = 1;
            }
            (void)best_hot_id;
            previous_ = current;
            return decision;
        }
    } else if (remove_id < config.next_class_id) {
        if (RuntimeClassConfig::RemoveClassById(remove_id)) {
            const ClassConfigRead next_read;
            const ClassConfigSnapshot & next_config = next_read.Snapshot();
            decision.action = kRemoveClass;
            decision.class_id = remove_id;
            decision.class_size = remove_size;
            decision.generation = next_config.generation;
            cold_windows_[remove_id] = 0;
            inserted_by_policy_[remove_id] = 0;
            previous_ = current;
            return decision;
        }
    }

    previous_ = current;
    return decision;
}

} // namespace mgkl
