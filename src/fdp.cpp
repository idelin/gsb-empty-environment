// NVMe FDP write-isolation simulation and WAF evaluation library.
// Standard C++17 only. See include/fdp/fdp.hpp for the public API and the
// modeled semantics.

#include "fdp/fdp.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fdp {

const char* status_text(Status status) noexcept {
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::InvalidPlacementId:
        return "invalid placement identifier";
    case Status::InvalidRuh:
        return "invalid reclaim unit handle";
    case Status::InvalidRg:
        return "invalid reclaim group";
    case Status::InvalidRu:
        return "invalid reclaim unit";
    case Status::ConfigConflict:
        return "invalid FDP configuration";
    case Status::NoReclaimableRu:
        return "no closed reclaim unit eligible for GC";
    case Status::InternalLimit:
        return "internal simulation limit reached";
    case Status::NotSupported:
        return "unsupported I/O management action";
    }
    return "unknown status";
}

const char* isolation_text(Isolation isolation) noexcept {
    switch (isolation) {
    case Isolation::InitiallyIsolated:
        return "initially-isolated";
    case Isolation::PersistentlyIsolated:
        return "persistently-isolated";
    }
    return "unknown-isolation";
}

const char* ru_state_text(RuState state) noexcept {
    switch (state) {
    case RuState::Free:
        return "free";
    case RuState::Active:
        return "active";
    case RuState::Closed:
        return "closed";
    }
    return "unknown-state";
}

const char* io_mgmt_action_text(IoMgmtAction action) noexcept {
    switch (action) {
    case IoMgmtAction::ReclaimUnitHandleUpdate:
        return "reclaim-unit-handle-update";
    }
    return "unknown-action";
}

Status FdpDevice::validate_config(const FdpConfig& c) {
    if (c.block_size_bytes == 0U) {
        return Status::ConfigConflict;
    }
    if (c.ru_capacity_blocks == 0U) {
        return Status::ConfigConflict;
    }
    if (c.rus_per_group < 2U) {
        return Status::ConfigConflict;
    }
    if (c.group_count == 0U) {
        return Status::ConfigConflict;
    }
    const std::uint64_t total_rus =
        static_cast<std::uint64_t>(c.group_count) * c.rus_per_group;
    if (total_rus > static_cast<std::uint64_t>(kInvalidId)) {
        return Status::ConfigConflict;
    }

    std::unordered_set<RuhId> ruh_ids;
    std::unordered_set<PlacementId> pids;
    std::vector<std::uint16_t> ruhs_per_group(
        static_cast<std::size_t>(c.group_count), 0U);

    for (const RuhSpec& spec : c.ruhs) {
        if (spec.ruh_id == kInvalidId || spec.ruh_id == kSharedGcOwner) {
            return Status::ConfigConflict;
        }
        if (spec.pid == kInvalidId) {
            return Status::ConfigConflict;
        }
        if (spec.rg_id >= c.group_count) {
            return Status::ConfigConflict;
        }
        if (spec.isolation != Isolation::InitiallyIsolated &&
            spec.isolation != Isolation::PersistentlyIsolated) {
            return Status::ConfigConflict;
        }
        if (!ruh_ids.insert(spec.ruh_id).second) {
            return Status::ConfigConflict;
        }
        if (!pids.insert(spec.pid).second) {
            return Status::ConfigConflict;
        }
        ruhs_per_group[static_cast<std::size_t>(spec.rg_id)] =
            static_cast<std::uint16_t>(
                ruhs_per_group[static_cast<std::size_t>(spec.rg_id)] + 1U);
    }

    // Each RUH needs an initial active RU plus one spare RU for rotation /
    // GC headroom. An enabled Initially-Isolated shared relocation target is
    // an additional open cursor per group that may be allocated lazily.
    for (std::uint16_t g = 0; g < c.group_count; ++g) {
        const std::uint16_t n_ruhs =
            ruhs_per_group[static_cast<std::size_t>(g)];
        bool has_shared_ii = false;
        if (c.ii_shared_relocation) {
            for (const RuhSpec& spec : c.ruhs) {
                if (spec.rg_id == g &&
                    spec.isolation == Isolation::InitiallyIsolated) {
                    has_shared_ii = true;
                    break;
                }
            }
        }
        const std::uint32_t required =
            static_cast<std::uint32_t>(n_ruhs) + 1U + (has_shared_ii ? 1U : 0U);
        if (static_cast<std::uint32_t>(c.rus_per_group) < required) {
            return Status::ConfigConflict;
        }
    }
    return Status::Ok;
}

namespace {

struct Slot {
    Lba lba = 0;
    RuhId origin = kInvalidId;
    bool valid = false;
};

struct ReclaimUnit {
    RuId id = kInvalidId;
    RgId rg = 0;
    std::uint32_t capacity = 0;
    RuState state = RuState::Free;
    RuhId owner = kInvalidId;
    std::uint32_t used = 0;
    std::uint32_t valid_blocks = 0;
    std::uint32_t invalid_blocks = 0;
    std::uint64_t erase_count = 0;
    std::uint64_t relocated_blocks = 0;
    std::vector<Slot> slots;

    ReclaimUnit() = default;
    ReclaimUnit(RuId id_, RgId rg_, std::uint32_t capacity_)
        : id(id_), rg(rg_), capacity(capacity_),
          slots(static_cast<std::size_t>(capacity_)) {}
};

struct RuhState {
    RuhId id = kInvalidId;
    PlacementId pid = 0;
    RgId rg = 0;
    Isolation isolation = Isolation::PersistentlyIsolated;
    std::string label;
    RuId active_ru = kInvalidId;
    std::uint64_t rotation_count = 0;
    BlockCount host_blocks = 0;
    BlockCount gc_blocks = 0;
    std::vector<RuId> lineage;
};

// One block placement request. Host writes and GC relocations share the same
// iterative scheduler, which keeps GC free of recursive re-entrancy.
struct PlaceRequest {
    bool shared_target = false;  // true: per-RG II shared GC target.
    RuhId ruh = kInvalidId;     // Target RUH when !shared_target.
    RgId rg = 0;
    Lba lba = 0;
    RuhId origin = kInvalidId;  // Origin RUH for slot provenance/audit.
    bool is_gc = false;
};

struct GcMove {
    Lba lba = 0;
    RuhId origin = kInvalidId;
};

constexpr std::uint64_t kMaxQueueSteps = 1'000'000ULL;

}  // namespace

class FdpDevice::Impl {
public:
    explicit Impl(FdpConfig config) : config_(std::move(config)) {
        const Status validation = FdpDevice::validate_config(config_);
        if (validation != Status::Ok) {
            throw FdpConfigError(validation,
                                 std::string("FDP configuration invalid: ") +
                                     status_text(validation));
        }

        const std::uint32_t total =
            static_cast<std::uint32_t>(config_.group_count) *
            static_cast<std::uint32_t>(config_.rus_per_group);
        rus_.reserve(static_cast<std::size_t>(total));
        for (std::uint16_t g = 0; g < config_.group_count; ++g) {
            for (std::uint16_t i = 0; i < config_.rus_per_group; ++i) {
                const RuId id = static_cast<RuId>(
                    static_cast<std::uint32_t>(g) *
                        static_cast<std::uint32_t>(config_.rus_per_group) +
                    static_cast<std::uint32_t>(i));
                rus_.emplace_back(id, static_cast<RgId>(g),
                                  config_.ru_capacity_blocks);
            }
        }
        shared_ii_target_.assign(static_cast<std::size_t>(config_.group_count),
                                 kInvalidId);
        rg_gc_cycles_.assign(static_cast<std::size_t>(config_.group_count), 0U);
        rg_relocated_.assign(static_cast<std::size_t>(config_.group_count), 0U);

        ruhs_.reserve(config_.ruhs.size());
        for (const RuhSpec& spec : config_.ruhs) {
            RuhState state;
            state.id = spec.ruh_id;
            state.pid = spec.pid;
            state.rg = spec.rg_id;
            state.isolation = spec.isolation;
            state.label = spec.label;
            ruh_index_.emplace(spec.ruh_id, ruhs_.size());
            pid_index_.emplace(spec.pid, spec.ruh_id);
            ruhs_.push_back(std::move(state));
        }

        // Initial active RU for every RUH, lowest free RU id in its RG.
        for (RuhState& ruh : ruhs_) {
            const RuId first = find_free_ru(ruh.rg);
            if (first == kInvalidId) {
                throw FdpConfigError(Status::ConfigConflict,
                                     "no initial RU for configured RUH");
            }
            ReclaimUnit& initial = rus_[first];
            initial.state = RuState::Active;
            initial.owner = ruh.id;
            ruh.active_ru = first;
            ruh.lineage.push_back(first);
        }
    }

    const FdpConfig& config() const noexcept { return config_; }

    WriteResult write_range(Lba first_lba, PlacementId pid, BlockCount count) {
        WriteResult result;
        if (count == 0U) {
            result.status = Status::Ok;
            return result;
        }
        const auto pid_it = pid_index_.find(pid);
        if (pid == kInvalidId || pid_it == pid_index_.end()) {
            rejected_writes_ += count;
            add_event(EventKind::PlacementRejected, 0, kInvalidId,
                      kInvalidId, kInvalidId, count);
            result.status = Status::InvalidPlacementId;
            result.message = std::string("PID ") + std::to_string(pid) +
                             " is not configured";
            return result;
        }

        const RuhId ruh_id = pid_it->second;
        RuhState& ruh = ruhs_[ruh_index_.at(ruh_id)];

        std::vector<PlaceRequest> queue;
        queue.reserve(static_cast<std::size_t>(count));
        for (BlockCount index = 0; index < count; ++index) {
            const Lba lba = first_lba + static_cast<Lba>(index);
            const auto map_it = lba_map_.find(lba);
            if (map_it != lba_map_.end()) {
                invalidate_mapping(map_it->second);
            }
            queue.push_back(make_real_request(ruh, lba, false));
        }

        const std::uint64_t cycles_before = gc_cycles_;
        const Status status = process_queue(queue);
        if (status != Status::Ok) {
            result.status = status;
            result.message = status_text(status);
            return result;
        }

        result.status = Status::Ok;
        result.blocks_written = count;
        const auto first_it = lba_map_.find(first_lba);
        if (first_it != lba_map_.end()) {
            result.first_location = first_it->second;
        }
        result.gc_performed = (gc_cycles_ != cycles_before);
        return result;
    }

    IoManagementSendResult io_management_send(IoMgmtAction action,
                                              const std::vector<RuhId>& ids) {
        IoManagementSendResult result;
        result.action = action;
        if (action != IoMgmtAction::ReclaimUnitHandleUpdate) {
            result.status = Status::NotSupported;
            return result;
        }

        std::vector<RuhId> targets = ids;
        if (targets.empty()) {
            targets.reserve(ruhs_.size());
            for (const RuhState& ruh : ruhs_) {
                targets.push_back(ruh.id);
            }
        }

        for (RuhId ruh_id : targets) {
            IoMgmtHandleResult handle;
            handle.ruh_id = ruh_id;
            const auto index_it = ruh_index_.find(ruh_id);
            if (index_it == ruh_index_.end()) {
                handle.status = Status::InvalidRuh;
                handle.message = status_text(Status::InvalidRuh);
                result.status = Status::InvalidRuh;
                result.handles.push_back(std::move(handle));
                continue;
            }

            RuhState& ruh = ruhs_[index_it->second];
            handle.old_ru = ruh.active_ru;
            if (ruh.active_ru != kInvalidId) {
                rus_[ruh.active_ru].state = RuState::Closed;
            }
            ruh.active_ru = kInvalidId;

            std::vector<PlaceRequest> queue;
            const RuId new_ru = acquire_free_ru(ruh.rg, queue);
            if (new_ru == kInvalidId) {
                handle.status = Status::NoReclaimableRu;
                handle.message = status_text(Status::NoReclaimableRu);
                result.status = Status::NoReclaimableRu;
                result.handles.push_back(std::move(handle));
                continue;
            }

            PlaceRequest marker = make_real_request(ruh, 0, false);
            activate_target(marker, new_ru);
            handle.new_ru = new_ru;
            add_event(EventKind::RuhRemapped, ruh.rg, ruh.id, handle.old_ru,
                      new_ru, 0);

            const Status queue_status = process_queue(queue);
            if (queue_status != Status::Ok) {
                handle.status = queue_status;
                handle.message = status_text(queue_status);
                result.status = queue_status;
            } else {
                handle.status = Status::Ok;
            }
            result.handles.push_back(std::move(handle));
        }

        if (result.status == Status::Ok) {
            for (const IoMgmtHandleResult& handle : result.handles) {
                if (handle.status != Status::Ok) {
                    result.status = handle.status;
                    break;
                }
            }
        }
        return result;
    }

    GcResult gc_once(RgId rg_id) {
        GcResult result;
        result.rg_id = rg_id;
        if (rg_id >= config_.group_count) {
            result.status = Status::InvalidRg;
            result.message = status_text(Status::InvalidRg);
            return result;
        }

        RuId victim = kInvalidId;
        std::vector<GcMove> moves;
        const Status reclaim_status = reclaim_victim(rg_id, moves, victim);
        if (reclaim_status != Status::Ok) {
            result.status = reclaim_status;
            result.message = status_text(reclaim_status);
            return result;
        }

        result.victim_ru = victim;
        result.relocated_blocks = static_cast<BlockCount>(moves.size());
        result.erase_count = rus_[victim].erase_count;

        std::vector<PlaceRequest> queue;
        queue.reserve(moves.size());
        for (const GcMove& move : moves) {
            queue.push_back(make_gc_request(move, rg_id));
        }
        const Status queue_status = process_queue(queue);
        if (queue_status != Status::Ok) {
            result.status = queue_status;
            result.message = status_text(queue_status);
            return result;
        }
        result.status = Status::Ok;
        return result;
    }

    BlockCount gc_all() {
        const BlockCount before = gc_blocks_;
        for (RgId g = 0; g < config_.group_count; ++g) {
            std::uint64_t iterations = 0;
            while (select_victim(g) != kInvalidId) {
                if (++iterations > kMaxQueueSteps) {
                    break;
                }
                GcResult one = gc_once(g);
                if (one.status != Status::Ok) {
                    break;
                }
            }
        }
        return gc_blocks_ - before;
    }

    std::optional<PhysicalLocation> locate(Lba lba) const {
        const auto it = lba_map_.find(lba);
        if (it == lba_map_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    RuSnapshot ru_status(RuId ru_id) const {
        RuSnapshot snapshot;
        if (ru_id >= rus_.size()) {
            return snapshot;
        }
        const ReclaimUnit& ru = rus_[ru_id];
        snapshot.ru_id = ru.id;
        snapshot.rg_id = ru.rg;
        snapshot.state = ru.state;
        snapshot.owner_ruh = ru.owner;
        snapshot.capacity_blocks = ru.capacity;
        snapshot.used_blocks = ru.used;
        snapshot.valid_blocks = ru.valid_blocks;
        snapshot.invalid_blocks = ru.invalid_blocks;
        snapshot.erase_count = ru.erase_count;
        snapshot.relocated_blocks = ru.relocated_blocks;
        return snapshot;
    }

    std::vector<RuSnapshot> ru_statuses() const {
        std::vector<RuSnapshot> out;
        out.reserve(rus_.size());
        for (const ReclaimUnit& ru : rus_) {
            out.push_back(ru_status(ru.id));
        }
        return out;
    }

    RuhSnapshot ruh_status(RuhId ruh_id) const {
        RuhSnapshot snapshot;
        const auto it = ruh_index_.find(ruh_id);
        if (it == ruh_index_.end()) {
            return snapshot;
        }
        const RuhState& ruh = ruhs_[it->second];
        snapshot.ruh_id = ruh.id;
        snapshot.pid = ruh.pid;
        snapshot.rg_id = ruh.rg;
        snapshot.isolation = ruh.isolation;
        snapshot.label = ruh.label;
        snapshot.active_ru = ruh.active_ru;
        snapshot.rotation_count = ruh.rotation_count;
        snapshot.host_blocks = ruh.host_blocks;
        snapshot.gc_blocks = ruh.gc_blocks;
        snapshot.lineage = ruh.lineage;
        return snapshot;
    }

    std::vector<RuhSnapshot> ruh_statuses() const {
        std::vector<RuhSnapshot> out;
        out.reserve(ruhs_.size());
        for (const RuhState& ruh : ruhs_) {
            out.push_back(ruh_status(ruh.id));
        }
        return out;
    }

    RgSnapshot rg_status(RgId rg_id) const {
        RgSnapshot snapshot;
        snapshot.rg_id = rg_id;
        if (rg_id >= config_.group_count) {
            return snapshot;
        }
        snapshot.ru_count = config_.rus_per_group;
        snapshot.shared_ii_target = shared_ii_target_[rg_id];
        snapshot.gc_cycles = rg_gc_cycles_[rg_id];
        snapshot.relocated_blocks = rg_relocated_[rg_id];
        return snapshot;
    }

    std::vector<RgSnapshot> rg_statuses() const {
        std::vector<RgSnapshot> out;
        out.reserve(config_.group_count);
        for (RgId g = 0; g < config_.group_count; ++g) {
            out.push_back(rg_status(g));
        }
        return out;
    }

    WafReport waf_report() const {
        WafReport report;
        report.host_blocks = host_blocks_;
        report.device_blocks = device_blocks_;
        report.gc_relocated_blocks = gc_blocks_;
        report.gc_cycles = gc_cycles_;
        report.rejected_pid_writes = rejected_writes_;
        report.host_bytes = host_blocks_ *
                             static_cast<BlockCount>(config_.block_size_bytes);
        report.device_bytes = device_blocks_ *
                             static_cast<BlockCount>(config_.block_size_bytes);
        report.waf_numerator = device_blocks_;
        report.waf_denominator = host_blocks_;
        if (host_blocks_ != 0U) {
            report.waf = static_cast<double>(device_blocks_) /
                         static_cast<double>(host_blocks_);
            report.gc_overhead_ratio = static_cast<double>(gc_blocks_) /
                                       static_cast<double>(host_blocks_);
        }
        return report;
    }

    AuditReport audit() const {
        AuditReport report;

        for (const auto& [lba, location] : lba_map_) {
            report.mapped_lbas += 1U;
            if (location.ru_id >= rus_.size() ||
                location.rg_id >= config_.group_count) {
                report.ok = false;
                report.violations.push_back("LBA " + std::to_string(lba) +
                                           " maps outside RU table");
                continue;
            }
            const ReclaimUnit& ru = rus_[location.ru_id];
            if (location.rg_id != ru.rg ||
                location.offset >= ru.slots.size()) {
                report.ok = false;
                report.violations.push_back("LBA " + std::to_string(lba) +
                                           " has an invalid location tuple");
                continue;
            }
            const Slot& slot = ru.slots[location.offset];
            if (!slot.valid || slot.lba != lba) {
                report.ok = false;
                report.violations.push_back("LBA " + std::to_string(lba) +
                                           " mapping slot is not valid");
            }
        }

        for (const ReclaimUnit& ru : rus_) {
            if (ru.valid_blocks + ru.invalid_blocks != ru.used) {
                report.ok = false;
                report.violations.push_back(
                    "RU " + std::to_string(ru.id) +
                    " valid+invalid count does not match used");
            }
            std::uint32_t counted_valid = 0;
            for (std::uint32_t off = 0; off < ru.slots.size(); ++off) {
                const Slot& slot = ru.slots[off];
                if (!slot.valid) {
                    continue;
                }
                ++counted_valid;
                report.valid_slots += 1U;
                const auto map_it = lba_map_.find(slot.lba);
                if (map_it == lba_map_.end() ||
                    map_it->second != PhysicalLocation{ru.rg, ru.id, off}) {
                    report.ok = false;
                    report.violations.push_back(
                        "RU " + std::to_string(ru.id) + " offset " +
                        std::to_string(off) + " slot LBA " +
                        std::to_string(slot.lba) + " back-mapping mismatch");
                }
                check_isolation(ru, slot, report);
            }
            if (counted_valid != ru.valid_blocks) {
                report.ok = false;
                report.violations.push_back(
                    "RU " + std::to_string(ru.id) + " valid block count mismatch");
            }
        }
        return report;
    }

    const std::vector<EventRecord>& events() const noexcept { return events_; }

    BlockCount host_blocks_written() const noexcept { return host_blocks_; }
    BlockCount device_blocks_written() const noexcept { return device_blocks_; }
    BlockCount gc_relocated_blocks() const noexcept { return gc_blocks_; }
    std::uint64_t gc_cycles_count() const noexcept { return gc_cycles_; }
    BlockCount rejected_writes() const noexcept { return rejected_writes_; }

private:
    FdpConfig config_;
    std::vector<ReclaimUnit> rus_;
    std::vector<RuhState> ruhs_;
    std::unordered_map<RuhId, std::size_t> ruh_index_;
    std::unordered_map<PlacementId, RuhId> pid_index_;
    std::vector<RuId> shared_ii_target_;
    std::vector<std::uint64_t> rg_gc_cycles_;
    std::vector<BlockCount> rg_relocated_;
    std::unordered_map<Lba, PhysicalLocation> lba_map_;
    std::vector<EventRecord> events_;

    BlockCount host_blocks_ = 0;
    BlockCount device_blocks_ = 0;
    BlockCount gc_blocks_ = 0;
    std::uint64_t gc_cycles_ = 0;
    BlockCount rejected_writes_ = 0;
    std::uint64_t event_seq_ = 0;

    void add_event(EventKind kind, RgId rg, RuhId ruh, RuId ru, RuId other,
                   BlockCount blocks) {
        events_.push_back(EventRecord{++event_seq_, kind, rg, ruh, ru, other,
                                      blocks});
    }

    PlaceRequest make_real_request(const RuhState& ruh, Lba lba, bool is_gc) {
        PlaceRequest req;
        req.shared_target = false;
        req.ruh = ruh.id;
        req.rg = ruh.rg;
        req.lba = lba;
        req.origin = ruh.id;
        req.is_gc = is_gc;
        return req;
    }

    PlaceRequest make_gc_request(const GcMove& move, RgId rg) const {
        PlaceRequest req;
        req.lba = move.lba;
        req.origin = move.origin;
        req.rg = rg;
        req.is_gc = true;
        if (move.origin == kSharedGcOwner) {
            req.shared_target = true;
            req.ruh = kInvalidId;
            return req;
        }
        const auto index_it = ruh_index_.find(move.origin);
        if (index_it == ruh_index_.end()) {
            // Unknown origin: keep it in the group shared target.
            req.shared_target = true;
            req.ruh = kInvalidId;
            return req;
        }
        const RuhState& origin_ruh = ruhs_[index_it->second];
        const bool merge_into_shared =
            config_.ii_shared_relocation &&
            origin_ruh.isolation == Isolation::InitiallyIsolated;
        if (merge_into_shared) {
            req.shared_target = true;
            req.ruh = kInvalidId;
        } else {
            req.shared_target = false;
            req.ruh = move.origin;
        }
        return req;
    }

    RuId current_ru(const PlaceRequest& req) const {
        if (req.shared_target) {
            return shared_ii_target_[static_cast<std::size_t>(req.rg)];
        }
        const auto it = ruh_index_.find(req.ruh);
        if (it == ruh_index_.end()) {
            return kInvalidId;
        }
        return ruhs_[it->second].active_ru;
    }

    RuId find_free_ru(RgId rg) const {
        const std::uint32_t base =
            static_cast<std::uint32_t>(rg) *
            static_cast<std::uint32_t>(config_.rus_per_group);
        for (std::uint32_t i = 0; i < config_.rus_per_group; ++i) {
            const RuId id = static_cast<RuId>(base + i);
            if (rus_[id].state == RuState::Free) {
                return id;
            }
        }
        return kInvalidId;
    }

    static bool victim_worse(const ReclaimUnit& candidate,
                             const ReclaimUnit& current) {
        if (candidate.invalid_blocks != current.invalid_blocks) {
            return candidate.invalid_blocks > current.invalid_blocks;
        }
        if (candidate.used != current.used) {
            return candidate.used > current.used;
        }
        return candidate.id < current.id;
    }

    RuId select_victim(RgId rg) const {
        RuId best = kInvalidId;
        const std::uint32_t base =
            static_cast<std::uint32_t>(rg) *
            static_cast<std::uint32_t>(config_.rus_per_group);
        for (std::uint32_t i = 0; i < config_.rus_per_group; ++i) {
            const RuId id = static_cast<RuId>(base + i);
            const ReclaimUnit& ru = rus_[id];
            if (ru.state != RuState::Closed) {
                continue;
            }
            if (best == kInvalidId || victim_worse(ru, rus_[best])) {
                best = id;
            }
        }
        return best;
    }

    void reset_ru(ReclaimUnit& ru) {
        ru.state = RuState::Free;
        ru.owner = kInvalidId;
        ru.used = 0;
        ru.valid_blocks = 0;
        ru.invalid_blocks = 0;
        for (Slot& slot : ru.slots) {
            slot = Slot{};
        }
    }

    Status reclaim_victim(RgId rg, std::vector<GcMove>& moves, RuId& victim_out) {
        victim_out = select_victim(rg);
        if (victim_out == kInvalidId) {
            return Status::NoReclaimableRu;
        }
        ReclaimUnit& victim = rus_[victim_out];
        for (std::uint32_t off = 0; off < victim.used; ++off) {
            const Slot& slot = victim.slots[off];
            if (slot.valid) {
                moves.push_back(GcMove{slot.lba, slot.origin});
            }
        }

        ++gc_cycles_;
        ++rg_gc_cycles_[static_cast<std::size_t>(rg)];
        victim.erase_count += 1U;
        victim.relocated_blocks += static_cast<std::uint64_t>(moves.size());
        rg_relocated_[static_cast<std::size_t>(rg)] +=
            static_cast<BlockCount>(moves.size());
        add_event(EventKind::GcReclaimed, rg,
                  victim.owner == kSharedGcOwner ? kInvalidId : victim.owner,
                  victim_out, kInvalidId,
                  static_cast<BlockCount>(moves.size()));
        reset_ru(victim);
        return Status::Ok;
    }

    RuId acquire_free_ru(RgId rg, std::vector<PlaceRequest>& queue) {
        RuId free_ru = find_free_ru(rg);
        if (free_ru != kInvalidId) {
            return free_ru;
        }
        std::vector<GcMove> moves;
        RuId victim = kInvalidId;
        const Status status = reclaim_victim(rg, moves, victim);
        if (status != Status::Ok) {
            return kInvalidId;
        }
        for (const GcMove& move : moves) {
            queue.push_back(make_gc_request(move, rg));
        }
        return find_free_ru(rg);
    }

    void activate_target(const PlaceRequest& req, RuId ru_id) {
        ReclaimUnit& ru = rus_[ru_id];
        ru.state = RuState::Active;
        if (req.shared_target) {
            ru.owner = kSharedGcOwner;
            shared_ii_target_[static_cast<std::size_t>(req.rg)] = ru_id;
        } else {
            RuhState& ruh = ruhs_[ruh_index_.at(req.ruh)];
            ru.owner = ruh.id;
            ruh.active_ru = ru_id;
            ruh.rotation_count += 1U;
            ruh.lineage.push_back(ru_id);
        }
    }

    void invalidate_mapping(const PhysicalLocation& location) {
        ReclaimUnit& ru = rus_[location.ru_id];
        if (location.offset >= ru.slots.size()) {
            return;
        }
        Slot& slot = ru.slots[location.offset];
        if (slot.valid) {
            slot.valid = false;
            slot.lba = 0;
            ru.valid_blocks -= 1U;
            ru.invalid_blocks += 1U;
        }
    }

    void place_slot(const PlaceRequest& req, RuId ru_id) {
        ReclaimUnit& ru = rus_[ru_id];
        const std::uint32_t offset = ru.used;
        Slot& slot = ru.slots[offset];
        slot.lba = req.lba;
        slot.origin = req.origin;
        slot.valid = true;
        ru.used = offset + 1U;
        ru.valid_blocks += 1U;
        lba_map_[req.lba] = PhysicalLocation{req.rg, ru_id, offset};
        device_blocks_ += 1U;
        if (req.is_gc) {
            gc_blocks_ += 1U;
            if (!req.shared_target) {
                ruhs_[ruh_index_.at(req.ruh)].gc_blocks += 1U;
            }
        } else {
            host_blocks_ += 1U;
            if (!req.shared_target) {
                ruhs_[ruh_index_.at(req.ruh)].host_blocks += 1U;
            }
        }
    }

    Status place_one(const PlaceRequest& req, std::vector<PlaceRequest>& queue) {
        const RuId current = current_ru(req);
        if (current != kInvalidId) {
            ReclaimUnit& current_ru_state = rus_[current];
            if (current_ru_state.state == RuState::Active &&
                current_ru_state.used < current_ru_state.capacity) {
                place_slot(req, current);
                return Status::Ok;
            }
            // The append cursor is full (or stale): seal it and rotate.
            if (current_ru_state.state == RuState::Active) {
                current_ru_state.state = RuState::Closed;
                add_event(EventKind::RuRotated, req.rg,
                          req.shared_target ? kInvalidId : req.ruh, current,
                          kInvalidId, 0);
            } else {
                current_ru_state.state = RuState::Closed;
            }
        }

        const RuId next = acquire_free_ru(req.rg, queue);
        if (next == kInvalidId) {
            return Status::NoReclaimableRu;
        }
        activate_target(req, next);
        place_slot(req, next);
        return Status::Ok;
    }

    Status process_queue(std::vector<PlaceRequest>& queue) {
        std::size_t index = 0;
        std::uint64_t steps = 0;
        while (index < queue.size()) {
            if (++steps > kMaxQueueSteps) {
                return Status::InternalLimit;
            }
            const PlaceRequest request = queue[index];
            ++index;
            const Status status = place_one(request, queue);
            if (status != Status::Ok) {
                return status;
            }
        }
        return Status::Ok;
    }

    void check_isolation(const ReclaimUnit& ru, const Slot& slot,
                         AuditReport& report) const {
        if (slot.origin == kInvalidId || slot.origin == kSharedGcOwner) {
            return;
        }
        const auto it = ruh_index_.find(slot.origin);
        if (it == ruh_index_.end()) {
            report.ok = false;
            report.violations.push_back(
                "RU " + std::to_string(ru.id) + " slot has unknown origin RUH");
            return;
        }
        const RuhState& origin = ruhs_[it->second];
        if (origin.rg != ru.rg) {
            report.ok = false;
            report.violations.push_back(
                "LBA " + std::to_string(slot.lba) + " crossed reclaim group");
        }
        if (origin.isolation == Isolation::PersistentlyIsolated &&
            ru.owner != slot.origin) {
            report.ok = false;
            report.violations.push_back(
                "PI data of RUH " + std::to_string(slot.origin) +
                " resides in RU " + std::to_string(ru.id) +
                " owned by RUH " + std::to_string(ru.owner));
        }
        if (ru.owner == kSharedGcOwner) {
            if (origin.isolation != Isolation::InitiallyIsolated) {
                report.ok = false;
                report.violations.push_back(
                    "PI data leaked into the II shared GC target");
            }
        }
    }
};

// ---- Public FdpDevice forwarding API ---------------------------------------

FdpDevice::FdpDevice(FdpConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

FdpDevice::~FdpDevice() = default;
FdpDevice::FdpDevice(FdpDevice&&) noexcept = default;
FdpDevice& FdpDevice::operator=(FdpDevice&&) noexcept = default;

const FdpConfig& FdpDevice::config() const noexcept { return impl_->config(); }

WriteResult FdpDevice::write(Lba lba, PlacementId pid) {
    return impl_->write_range(lba, pid, 1U);
}

WriteResult FdpDevice::write_range(Lba first_lba, PlacementId pid,
                                   BlockCount count) {
    return impl_->write_range(first_lba, pid, count);
}

IoManagementSendResult FdpDevice::io_management_send(
    IoMgmtAction action, const std::vector<RuhId>& ruh_ids) {
    return impl_->io_management_send(action, ruh_ids);
}

IoManagementSendResult FdpDevice::ruh_update(
    const std::vector<RuhId>& ruh_ids) {
    return impl_->io_management_send(IoMgmtAction::ReclaimUnitHandleUpdate,
                                     ruh_ids);
}

GcResult FdpDevice::gc_once(RgId rg_id) { return impl_->gc_once(rg_id); }

BlockCount FdpDevice::gc_all() { return impl_->gc_all(); }

std::optional<PhysicalLocation> FdpDevice::locate(Lba lba) const {
    return impl_->locate(lba);
}

RuSnapshot FdpDevice::ru_status(RuId ru_id) const {
    return impl_->ru_status(ru_id);
}

std::vector<RuSnapshot> FdpDevice::ru_statuses() const {
    return impl_->ru_statuses();
}

RuhSnapshot FdpDevice::ruh_status(RuhId ruh_id) const {
    return impl_->ruh_status(ruh_id);
}

std::vector<RuhSnapshot> FdpDevice::ruh_statuses() const {
    return impl_->ruh_statuses();
}

RgSnapshot FdpDevice::rg_status(RgId rg_id) const {
    return impl_->rg_status(rg_id);
}

std::vector<RgSnapshot> FdpDevice::rg_statuses() const {
    return impl_->rg_statuses();
}

WafReport FdpDevice::waf_report() const { return impl_->waf_report(); }

AuditReport FdpDevice::audit() const { return impl_->audit(); }

const std::vector<EventRecord>& FdpDevice::events() const {
    return impl_->events();
}

BlockCount FdpDevice::host_blocks_written() const noexcept {
    return impl_->host_blocks_written();
}

BlockCount FdpDevice::device_blocks_written() const noexcept {
    return impl_->device_blocks_written();
}

BlockCount FdpDevice::gc_relocated_blocks() const noexcept {
    return impl_->gc_relocated_blocks();
}

std::uint64_t FdpDevice::gc_cycles() const noexcept {
    return impl_->gc_cycles_count();
}

BlockCount FdpDevice::rejected_writes() const noexcept {
    return impl_->rejected_writes();
}

}  // namespace fdp
