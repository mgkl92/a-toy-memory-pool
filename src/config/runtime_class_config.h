/**
 * @file config/runtime_class_config.h
 * @brief Versioned runtime size-class configuration with hazard-pointer snapshot reclamation and class-slot reuse.
 */
#ifndef MGKL_MEMPOOL_CONFIG_RUNTIME_CLASS_CONFIG_H_
#define MGKL_MEMPOOL_CONFIG_RUNTIME_CLASS_CONFIG_H_

#include "base/common.h"
#include "config/size_class_table.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace mgkl {

    /// Immutable snapshot of the active ladder plus descriptors for every known class id.
    struct ClassConfigSnapshot {
        static const size_t kMaxSlots = SizeClassTable::kMaxClasses;

        struct ActiveEntry {
            uint16_t class_id;
            uint32_t size;
        };

        uint32_t generation;
        uint16_t active_count;
        uint16_t next_class_id;

        ActiveEntry active[kMaxSlots];
        uint32_t sizes[kMaxSlots];
        uint8_t batch[kMaxSlots];
        uint16_t ceiling[kMaxSlots];
        uint16_t pages[kMaxSlots];
        uint8_t dynamic[kMaxSlots];
        uint16_t index[SizeClassTable::kSmallCells];

        /// True for a class id whose descriptor slot is currently valid.
        bool ValidId(size_t class_id) const {
            return class_id < next_class_id;
        }

        /// High-water mark of class ids ever allocated; descriptors for inactive ids remain readable.
        size_t KnownClassCount() const {
            return next_class_id;
        }

        /// Maps a requested size to an active class id, or kNoClass for the large path.
        size_t ClassOf(size_t size) const {
            if (size > kMaxBytes) {
                return SizeClassTable::kNoClass;
            }

            if (size <= SizeClassTable::kSmallMax) {
                return index[(size + kAlignment - 1) / kAlignment];
            }

            size_t lo = 0;
            size_t hi = active_count;

            while (lo < hi) {
                const size_t mid = (lo + hi) / 2;
                if (active[mid].size >= size) {
                    hi = mid;
                } else {
                    lo = mid + 1;
                }
            }

            return lo < active_count ? active[lo].class_id : SizeClassTable::kNoClass;
        }

        size_t SizeOf(size_t class_id) const {
            return sizes[class_id];
        }

        uint8_t Batch(size_t class_id) const {
            return batch[class_id];
        }

        uint16_t Ceiling(size_t class_id) const {
            return ceiling[class_id];
        }

        uint16_t Pages(size_t class_id) const {
            return pages[class_id];
        }

        size_t Slots(size_t class_id) const {
            return static_cast<size_t>(pages[class_id]) * kPageSize / sizes[class_id];
        }
    };

    /// Per-thread hazard pointers protecting snapshots in use by config readers.
    struct ConfigHazardSlot {
        static const size_t kSlots = 8;

        std::atomic<const ClassConfigSnapshot *> slots[kSlots];
        uint32_t used_mask;
        ConfigHazardSlot * next;

        ConfigHazardSlot();
        ~ConfigHazardSlot();
    };

    /// Stable descriptor copy for hot paths that already hold a live class id.
    struct ClassDescriptor {
        uint32_t size;
        uint8_t batch;
        uint16_t ceiling;
        uint16_t pages;
    };

    extern ClassDescriptor g_class_descriptors[ClassConfigSnapshot::kMaxSlots];

    inline uint16_t ClassCeilingFast(size_t class_id) {
        return g_class_descriptors[class_id].ceiling;
    }

    extern thread_local ConfigHazardSlot * g_config_hazard_ptr;
    extern std::atomic<const ClassConfigSnapshot *> g_current_class_config;
    ConfigHazardSlot * RegisterThreadHazardSlot();

    inline ConfigHazardSlot & ConfigHazard() {
        ConfigHazardSlot * slot = g_config_hazard_ptr;
        if (slot == nullptr) {
            slot = RegisterThreadHazardSlot();
        }
        return *slot;
    }

    /// Initializes the first snapshot from the build-time ladder; called by static bootstrap.
    void InitRuntimeClassConfig();

    /// RAII pin of the current snapshot. Copying is disabled; hot paths hold it for the operation scope.
    class ClassConfigRead {
    public:
        ClassConfigRead() : snapshot_(nullptr), slot_(nullptr), hazard_(nullptr), bit_(0) {
            ConfigHazardSlot & hazard = ConfigHazard();
            const uint32_t free_bits = ~hazard.used_mask;
            if (free_bits == 0) {
                std::abort();
            }
            const size_t index = static_cast<size_t>(__builtin_ctz(free_bits));
            bit_ = uint32_t(1) << index;
            hazard.used_mask |= bit_;
            hazard_ = &hazard;
            slot_ = &hazard.slots[index];

            const ClassConfigSnapshot * selected = nullptr;
            for (;;) {
                selected = g_current_class_config.load(std::memory_order_seq_cst);
                if (selected == nullptr) {
                    InitRuntimeClassConfig();
                    continue;
                }
#if defined(__SANITIZE_THREAD__)
                slot_->store(selected, std::memory_order_seq_cst);
#else
                slot_->store(selected, std::memory_order_release);
                std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
                if (g_current_class_config.load(std::memory_order_seq_cst) == selected) {
                    break;
                }
            }
            snapshot_ = selected;
        }

        ~ClassConfigRead() {
            if (slot_ != nullptr) {
                slot_->store(nullptr, std::memory_order_release);
                hazard_->used_mask &= ~bit_;
            }
        }

        ClassConfigRead(const ClassConfigRead &) = delete;
        ClassConfigRead & operator=(const ClassConfigRead &) = delete;

        ClassConfigRead(ClassConfigRead && other) noexcept
            : snapshot_(other.snapshot_), slot_(other.slot_),
              hazard_(other.hazard_), bit_(other.bit_) {
            other.snapshot_ = nullptr;
            other.slot_ = nullptr;
            other.hazard_ = nullptr;
            other.bit_ = 0;
        }

        const ClassConfigSnapshot & Snapshot() const {
            return *snapshot_;
        }

        size_t ClassOf(size_t size) const {
            return snapshot_->ClassOf(size);
        }

        size_t SizeOf(size_t class_id) const {
            return snapshot_->SizeOf(class_id);
        }

        uint8_t Batch(size_t class_id) const {
            return snapshot_->Batch(class_id);
        }

        uint16_t Ceiling(size_t class_id) const {
            return snapshot_->Ceiling(class_id);
        }

        uint16_t Pages(size_t class_id) const {
            return snapshot_->Pages(class_id);
        }

        size_t Slots(size_t class_id) const {
            return snapshot_->Slots(class_id);
        }

        bool ValidId(size_t class_id) const {
            return snapshot_->ValidId(class_id);
        }

        size_t KnownClassCount() const {
            return snapshot_->KnownClassCount();
        }

    private:
        const ClassConfigSnapshot * snapshot_;
        std::atomic<const ClassConfigSnapshot *> * slot_;
        ConfigHazardSlot * hazard_;
        uint32_t bit_;
    };

    /// Pins and returns the current configuration snapshot. The pin lasts until the temporary dies.
    inline ClassConfigRead CurrentClassConfig() {
        return ClassConfigRead();
    }

    /// Metadata returned by the runtime configuration management API.
    struct ClassInfo {
        uint16_t class_id;
        uint32_t size;
        uint8_t batch;
        uint16_t ceiling;
        uint16_t pages;
        bool dynamic;
    };

    /// Controller-side runtime configuration operations (serialized by an internal mutex).
    class RuntimeClassConfig {
    public:
        using ClassStatsResetHook = void (*)(size_t class_id);

        /// Inserts (or replaces) a class for @p size using default budget-derived policy.
        static bool AddClassWithDerivedPolicy(size_t size);

        /// Inserts a class or replaces the active class of the same size with explicit policy.
        /// The old class id remains valid for existing spans/thread caches.
        static bool UpsertClass(size_t size, uint8_t batch, uint16_t ceiling, uint16_t pages);

        /// Removes an active class mapping; the class descriptor stays valid for old objects.
        static bool RemoveClassById(size_t class_id);
        static bool RemoveClassBySize(size_t size);

        /// Class lifetime pinning used by CentralCache while carved spans reference a class id.
        static void PinClassId(size_t class_id);
        static void UnpinClassId(size_t class_id);

        /// Registers the callback that resets stats when a retired class id is recycled.
        static void SetClassStatsResetHook(ClassStatsResetHook hook);

        static size_t ActiveCount();
        static uint32_t Generation();
        static size_t SnapshotCount();
        static size_t RemainingSnapshots();
        static size_t RemainingClassSlots();
        static bool ActiveClassAt(size_t index, ClassInfo & out);
        static bool ClassById(size_t class_id, ClassInfo & out);
    };

} // namespace mgkl

#endif  // MGKL_MEMPOOL_CONFIG_RUNTIME_CLASS_CONFIG_H_
