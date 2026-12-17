#include "config/runtime_class_config.h"

#include "base/metadata_slab.h"

#include <cassert>
#include <cstring>
#include <mutex>
#include <new>

namespace mgkl {
    const size_t ClassConfigSnapshot::kMaxSlots;
    ClassDescriptor g_class_descriptors[ClassConfigSnapshot::kMaxSlots];
    std::atomic<const ClassConfigSnapshot *> g_current_class_config{nullptr};

    namespace {
        const size_t kMaxSnapshots = 32;

        ClassConfigSnapshot g_snapshots[kMaxSnapshots];
        std::atomic<uint32_t> g_live_spans[ClassConfigSnapshot::kMaxSlots];
        std::atomic<RuntimeClassConfig::ClassStatsResetHook> g_reset_hook{nullptr};

        std::mutex & ConfigMutex() {
            static std::mutex mutex;
            return mutex;
        }

        std::mutex & HazardMutex() {
            static std::mutex mutex;
            return mutex;
        }

        ConfigHazardSlot *& HazardHead() {
            static ConfigHazardSlot * head = nullptr;
            return head;
        }

        MetadataSlab & HazardSlab() {
            static MetadataSlab slab(sizeof(ConfigHazardSlot));
            return slab;
        }

        struct HazardThreadCleanup {
            ConfigHazardSlot * slot;

            HazardThreadCleanup() : slot(nullptr) {}

            ~HazardThreadCleanup() {
                if (slot != nullptr) {
                    slot->~ConfigHazardSlot();
                    HazardSlab().Release(slot);
                }
            }
        };

        thread_local HazardThreadCleanup g_hazard_cleanup;

        void RegisterHazardSlot(ConfigHazardSlot * slot) {
            std::lock_guard<std::mutex> lock(HazardMutex());
            slot->next = HazardHead();
            HazardHead() = slot;
        }

        void UnregisterHazardSlot(ConfigHazardSlot * slot) {
            std::lock_guard<std::mutex> lock(HazardMutex());
            ConfigHazardSlot ** link = &HazardHead();
            while (*link != nullptr) {
                if (*link == slot) {
                    *link = slot->next;
                    return;
                }
                link = &(*link)->next;
            }
        }

        void BuildIndex(ClassConfigSnapshot & snapshot) {
            for (size_t cell = 0; cell < SizeClassTable::kSmallCells; ++cell) {
                const size_t end = cell * kAlignment;
                size_t lo = 0;
                size_t hi = snapshot.active_count;

                while (lo < hi) {
                    const size_t mid = (lo + hi) / 2;
                    if (snapshot.active[mid].size >= end) {
                        hi = mid;
                    } else {
                        lo = mid + 1;
                    }
                }

                snapshot.index[cell] = lo < snapshot.active_count
                                           ? snapshot.active[lo].class_id
                                           : static_cast<uint16_t>(SizeClassTable::kNoClass);
            }
        }

        bool ActiveInSnapshot(const ClassConfigSnapshot & snapshot, size_t class_id) {
            for (size_t i = 0; i < snapshot.active_count; ++i) {
                if (snapshot.active[i].class_id == class_id) {
                    return true;
                }
            }
            return false;
        }

        bool PinnedSnapshotReferencesLocked(size_t class_id) {
            for (ConfigHazardSlot * slot = HazardHead(); slot != nullptr; slot = slot->next) {
                for (size_t i = 0; i < ConfigHazardSlot::kSlots; ++i) {
                    const ClassConfigSnapshot * snapshot =
                        slot->slots[i].load(std::memory_order_seq_cst);
                    if (snapshot != nullptr && ActiveInSnapshot(*snapshot, class_id)) {
                        return true;
                    }
                }
            }
            return false;
        }

        bool SnapshotPinnedLocked(const ClassConfigSnapshot * candidate) {
            for (ConfigHazardSlot * slot = HazardHead(); slot != nullptr; slot = slot->next) {
                for (size_t i = 0; i < ConfigHazardSlot::kSlots; ++i) {
                    if (slot->slots[i].load(std::memory_order_seq_cst) == candidate) {
                        return true;
                    }
                }
            }
            return false;
        }

        ClassConfigSnapshot * FindReusableSnapshotLocked() {
            const ClassConfigSnapshot * current =
                g_current_class_config.load(std::memory_order_seq_cst);

            std::lock_guard<std::mutex> hazard_lock(HazardMutex());
            for (size_t i = 0; i < kMaxSnapshots; ++i) {
                ClassConfigSnapshot * candidate = &g_snapshots[i];
                if (candidate != current && !SnapshotPinnedLocked(candidate)) {
                    return candidate;
                }
            }
            return nullptr;
        }

        bool PublishSnapshot(const ClassConfigSnapshot & source) {
            ClassConfigSnapshot * dst = FindReusableSnapshotLocked();
            if (dst == nullptr) {
                return false;
            }

            *dst = source;
            dst->generation = source.generation + 1;
            g_current_class_config.store(dst, std::memory_order_seq_cst);
            return true;
        }

        void ResetReusedClassStats(size_t class_id) {
            RuntimeClassConfig::ClassStatsResetHook hook =
                g_reset_hook.load(std::memory_order_acquire);
            if (hook != nullptr) {
                hook(class_id);
            }
        }

        bool ReusableClassSlotLocked(const ClassConfigSnapshot & snapshot, size_t class_id) {
            if (ActiveInSnapshot(snapshot, class_id)) {
                return false;
            }
            if (g_live_spans[class_id].load(std::memory_order_acquire) != 0) {
                return false;
            }
            return !PinnedSnapshotReferencesLocked(class_id);
        }

        bool UpsertLocked(size_t size, uint8_t batch, uint16_t ceiling, uint16_t pages) {
            ClassConfigRead read;
            const ClassConfigSnapshot & current = read.Snapshot();

            if (size == 0 || size > kMaxBytes || (size % kAlignment) != 0 ||
                pages == 0 || batch == 0 || ceiling == 0 ||
                static_cast<size_t>(pages) * kPageSize < size) {
                return false;
            }

            ClassConfigSnapshot next = current;
            size_t class_id = next.next_class_id;
            bool reused = false;

            if (class_id < ClassConfigSnapshot::kMaxSlots) {
                next.next_class_id = static_cast<uint16_t>(class_id + 1);
            } else {
                std::lock_guard<std::mutex> hazard_lock(HazardMutex());
                for (size_t id = 0; id < next.next_class_id; ++id) {
                    if (!ActiveInSnapshot(current, id) &&
                        g_live_spans[id].load(std::memory_order_acquire) == 0 &&
                        !PinnedSnapshotReferencesLocked(id)) {
                        class_id = id;
                        reused = true;
                        break;
                    }
                }
                if (!reused) {
                    return false;
                }
            }

            if (reused) {
                ResetReusedClassStats(class_id);
            }

            next.sizes[class_id] = static_cast<uint32_t>(size);
            next.batch[class_id] = batch;
            next.ceiling[class_id] = ceiling;
            next.pages[class_id] = pages;
            next.dynamic[class_id] = 1;
            g_class_descriptors[class_id].size = static_cast<uint32_t>(size);
            g_class_descriptors[class_id].batch = batch;
            g_class_descriptors[class_id].ceiling = ceiling;
            g_class_descriptors[class_id].pages = pages;

            size_t pos = 0;
            while (pos < next.active_count && next.active[pos].size < size) {
                ++pos;
            }

            if (pos < next.active_count && next.active[pos].size == size) {
                next.active[pos].class_id = static_cast<uint16_t>(class_id);
            } else {
                if (next.active_count >= ClassConfigSnapshot::kMaxSlots) {
                    return false;
                }
                for (size_t i = next.active_count; i > pos; --i) {
                    next.active[i] = next.active[i - 1];
                }
                next.active[pos].class_id = static_cast<uint16_t>(class_id);
                next.active[pos].size = static_cast<uint32_t>(size);
                ++next.active_count;
            }

            BuildIndex(next);
            return PublishSnapshot(next);
        }

        bool RemoveClassLocked(size_t target_id, bool by_id, size_t target_size) {
            ClassConfigRead read;
            const ClassConfigSnapshot & current = read.Snapshot();

            if (current.active_count <= 1) {
                return false;
            }

            size_t pos = current.active_count;
            for (size_t i = 0; i < current.active_count; ++i) {
                if ((by_id && current.active[i].class_id == target_id) ||
                    (!by_id && current.active[i].size == target_size)) {
                    pos = i;
                    break;
                }
            }
            if (pos == current.active_count) {
                return false;
            }

            ClassConfigSnapshot next = current;
            for (size_t i = pos + 1; i < next.active_count; ++i) {
                next.active[i - 1] = next.active[i];
            }
            --next.active_count;
            BuildIndex(next);
            return PublishSnapshot(next);
        }
    } // namespace

    ConfigHazardSlot::ConfigHazardSlot() : used_mask(0), next(nullptr) {
        for (size_t i = 0; i < kSlots; ++i) {
            slots[i].store(nullptr, std::memory_order_relaxed);
        }
        RegisterHazardSlot(this);
    }

    ConfigHazardSlot::~ConfigHazardSlot() {
        UnregisterHazardSlot(this);
    }

    thread_local ConfigHazardSlot * g_config_hazard_ptr = nullptr;

    ConfigHazardSlot * RegisterThreadHazardSlot() {
        void * memory = HazardSlab().Acquire();
        if (memory == nullptr) {
            std::abort();
        }
        ConfigHazardSlot * slot = new (memory) ConfigHazardSlot();
        g_hazard_cleanup.slot = slot;
        g_config_hazard_ptr = slot;
        return slot;
    }

    void InitRuntimeClassConfig() {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        if (g_current_class_config.load(std::memory_order_seq_cst) != nullptr) {
            return;
        }

        ClassConfigSnapshot & snapshot = g_snapshots[0];
        std::memset(&snapshot, 0, sizeof(snapshot));

        const SizeClassTable & table = SizeClasses();
        snapshot.generation = 1;
        snapshot.active_count = static_cast<uint16_t>(table.count);
        snapshot.next_class_id = static_cast<uint16_t>(table.count);

        for (size_t c = 0; c < table.count; ++c) {
            snapshot.sizes[c] = table.sizes[c];
            snapshot.batch[c] = table.batch[c];
            snapshot.ceiling[c] = table.ceiling[c];
            snapshot.pages[c] = table.pages[c];
            snapshot.dynamic[c] = 0;
            snapshot.active[c].class_id = static_cast<uint16_t>(c);
            snapshot.active[c].size = table.sizes[c];
            g_class_descriptors[c].size = table.sizes[c];
            g_class_descriptors[c].batch = table.batch[c];
            g_class_descriptors[c].ceiling = table.ceiling[c];
            g_class_descriptors[c].pages = table.pages[c];
        }
        for (size_t c = 0; c < ClassConfigSnapshot::kMaxSlots; ++c) {
            g_live_spans[c].store(0, std::memory_order_relaxed);
        }

        BuildIndex(snapshot);
        g_current_class_config.store(&snapshot, std::memory_order_seq_cst);
    }

    bool RuntimeClassConfig::AddClassWithDerivedPolicy(size_t size) {
        if (size == 0) {
            size = kAlignment;
        }
        const size_t target = (size + kAlignment - 1) & ~(kAlignment - 1);
        if (target > kMaxBytes) {
            return false;
        }

        size_t pages = (target + kPageSize - 1) / kPageSize;
        if (target <= 8 * kPageSize && pages < 8) {
            pages = 8;
        }
        const size_t slots = pages * kPageSize / target;
        const size_t transfer = TransferCount(target);
        const size_t batch = transfer < slots ? transfer : slots;

        return UpsertClass(target,
                           static_cast<uint8_t>(batch),
                           static_cast<uint16_t>(CacheCeiling(target)),
                           static_cast<uint16_t>(pages));
    }

    bool RuntimeClassConfig::UpsertClass(size_t size, uint8_t batch, uint16_t ceiling, uint16_t pages) {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        return UpsertLocked(size, batch, ceiling, pages);
    }

    bool RuntimeClassConfig::RemoveClassById(size_t class_id) {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        return RemoveClassLocked(class_id, true, 0);
    }

    bool RuntimeClassConfig::RemoveClassBySize(size_t size) {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        return RemoveClassLocked(0, false, size);
    }

    void RuntimeClassConfig::PinClassId(size_t class_id) {
        if (class_id < ClassConfigSnapshot::kMaxSlots) {
            g_live_spans[class_id].fetch_add(1, std::memory_order_acq_rel);
        }
    }

    void RuntimeClassConfig::UnpinClassId(size_t class_id) {
        if (class_id < ClassConfigSnapshot::kMaxSlots) {
            const uint32_t previous = g_live_spans[class_id].fetch_sub(1, std::memory_order_acq_rel);
            assert(previous > 0);
            (void)previous;
        }
    }

    void RuntimeClassConfig::SetClassStatsResetHook(ClassStatsResetHook hook) {
        g_reset_hook.store(hook, std::memory_order_release);
    }

    size_t RuntimeClassConfig::ActiveCount() {
        ClassConfigRead read;
        return read.Snapshot().active_count;
    }

    uint32_t RuntimeClassConfig::Generation() {
        ClassConfigRead read;
        return read.Snapshot().generation;
    }

    size_t RuntimeClassConfig::SnapshotCount() {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        const ClassConfigSnapshot * current =
            g_current_class_config.load(std::memory_order_seq_cst);
        bool seen[kMaxSnapshots] = {};
        size_t count = 1;

        const size_t current_index =
            static_cast<size_t>(current - &g_snapshots[0]);
        if (current_index < kMaxSnapshots) {
            seen[current_index] = true;
        }

        std::lock_guard<std::mutex> hazard_lock(HazardMutex());
        for (ConfigHazardSlot * slot = HazardHead(); slot != nullptr; slot = slot->next) {
            for (size_t i = 0; i < ConfigHazardSlot::kSlots; ++i) {
                const ClassConfigSnapshot * snapshot =
                    slot->slots[i].load(std::memory_order_seq_cst);
                if (snapshot == nullptr) {
                    continue;
                }
                const size_t index = static_cast<size_t>(snapshot - &g_snapshots[0]);
                if (index < kMaxSnapshots && !seen[index]) {
                    seen[index] = true;
                    ++count;
                }
            }
        }
        return count;
    }

    size_t RuntimeClassConfig::RemainingSnapshots() {
        const size_t count = SnapshotCount();
        return count < kMaxSnapshots ? kMaxSnapshots - count : 0;
    }

    size_t RuntimeClassConfig::RemainingClassSlots() {
        std::lock_guard<std::mutex> lock(ConfigMutex());
        ClassConfigRead read;
        const ClassConfigSnapshot & current = read.Snapshot();
        size_t available = ClassConfigSnapshot::kMaxSlots - current.next_class_id;

        std::lock_guard<std::mutex> hazard_lock(HazardMutex());
        for (size_t id = 0; id < current.next_class_id; ++id) {
            if (ReusableClassSlotLocked(current, id)) {
                ++available;
            }
        }
        return available;
    }

    bool RuntimeClassConfig::ActiveClassAt(size_t index, ClassInfo & out) {
        ClassConfigRead read;
        const ClassConfigSnapshot & current = read.Snapshot();
        if (index >= current.active_count) {
            return false;
        }
        const size_t id = current.active[index].class_id;
        out.class_id = static_cast<uint16_t>(id);
        out.size = current.sizes[id];
        out.batch = current.batch[id];
        out.ceiling = current.ceiling[id];
        out.pages = current.pages[id];
        out.dynamic = current.dynamic[id] != 0;
        return true;
    }

    bool RuntimeClassConfig::ClassById(size_t class_id, ClassInfo & out) {
        ClassConfigRead read;
        const ClassConfigSnapshot & current = read.Snapshot();
        if (class_id >= current.next_class_id) {
            return false;
        }
        out.class_id = static_cast<uint16_t>(class_id);
        out.size = current.sizes[class_id];
        out.batch = current.batch[class_id];
        out.ceiling = current.ceiling[class_id];
        out.pages = current.pages[class_id];
        out.dynamic = current.dynamic[class_id] != 0;
        return true;
    }

} // namespace mgkl
