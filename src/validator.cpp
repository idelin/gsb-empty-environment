#include "tdx/validator.hpp"

#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace tdx {
namespace {

[[nodiscard]] std::string hex_value(std::uint64_t value) {
    std::ostringstream stream;
    stream << "0x" << std::hex << value;
    return stream.str();
}

[[nodiscard]] std::uint64_t address_limit(unsigned shared_bit) noexcept {
    return std::uint64_t{1} << shared_bit;
}

[[nodiscard]] bool range_has_space(Gpa base, std::uint64_t size,
                                   std::uint64_t limit) noexcept {
    if (size == 0U || base >= limit) {
        return false;
    }
    return size <= (limit - base);
}

[[nodiscard]] bool is_regular_page(PageType type) noexcept {
    return type == PageType::PT_REG || type == PageType::PT_EPT;
}

[[nodiscard]] PamtLevel pamt_level_for_size(SeptPageSize size) noexcept {
    switch (size) {
        case SeptPageSize::SIZE_4K:
            return PamtLevel::LEVEL_4K;
        case SeptPageSize::SIZE_2M:
            return PamtLevel::LEVEL_2M;
        case SeptPageSize::SIZE_1G:
            return PamtLevel::LEVEL_1G;
    }
    return PamtLevel::LEVEL_4K;
}

[[nodiscard]] SeptPageSize child_page_size(SeptPageSize parent) noexcept {
    switch (parent) {
        case SeptPageSize::SIZE_4K:
            return SeptPageSize::SIZE_4K;
        case SeptPageSize::SIZE_2M:
            return SeptPageSize::SIZE_4K;
        case SeptPageSize::SIZE_1G:
            return SeptPageSize::SIZE_2M;
    }
    return SeptPageSize::SIZE_4K;
}

[[nodiscard]] unsigned table_shift(unsigned level) noexcept {
    return 12U + (9U * (level - 1U));
}

[[nodiscard]] std::string child_detail(std::size_t index, Gpa gpa,
                                       Frame hpa) {
    return "child[" + std::to_string(index) + "] gpa=" + hex_value(gpa) +
           " hpa=" + hex_value(hpa);
}

}  // namespace

TdxValidator::TdxValidator(TdxConfig config) : config_(config) {
    const unsigned shared_bit =
        static_cast<unsigned>(config_.shared_bit_position);
    if (shared_bit < 12U || shared_bit > 63U) {
        throw std::invalid_argument(
            "shared_bit_position must be in the range [12, 63]");
    }
    if (config_.max_violations_per_step == 0U) {
        config_.max_violations_per_step = 32U;
    }
}

void TdxValidator::set_td_epoch(TdId td, Epoch epoch) {
    if (td == 0U) {
        throw std::invalid_argument("TD owner must be non-zero");
    }
    if (epoch == 0U) {
        throw std::invalid_argument("TD epoch must be non-zero");
    }
    const auto iter = td_epochs_.find(td);
    if (iter != td_epochs_.end() && epoch < iter->second) {
        throw std::invalid_argument("TD epoch cannot move backwards");
    }
    td_epochs_[td] = epoch;
}

Epoch TdxValidator::td_epoch(TdId td) const noexcept {
    const auto iter = td_epochs_.find(td);
    return iter == td_epochs_.end() ? 1U : iter->second;
}

std::uint64_t TdxValidator::td_track_count(TdId td) const noexcept {
    const auto iter = td_track_counts_.find(td);
    return iter == td_track_counts_.end() ? 0U : iter->second;
}

void TdxValidator::register_vcpu(VcpuId id, TdId td, Epoch epoch,
                                 bool active) {
    if (id == 0U) {
        throw std::invalid_argument("vCPU id must be non-zero");
    }
    if (td == 0U) {
        throw std::invalid_argument("TD owner must be non-zero");
    }
    if (epoch == 0U) {
        epoch = 1U;
    }
    ensure_td(td, epoch);
    if (epoch > current_epoch(td)) {
        throw std::invalid_argument(
            "vCPU epoch cannot be ahead of the TD epoch");
    }
    vcpus_[id] = VcpuState{td, epoch, active};
}

bool TdxValidator::update_vcpu_epoch(VcpuId id, Epoch epoch) {
    const auto iter = vcpus_.find(id);
    if (iter == vcpus_.end() || epoch == 0U) {
        return false;
    }
    if (epoch < iter->second.epoch ||
        epoch > current_epoch(iter->second.td)) {
        return false;
    }
    iter->second.epoch = epoch;
    return true;
}

bool TdxValidator::deactivate_vcpu(VcpuId id) {
    const auto iter = vcpus_.find(id);
    if (iter == vcpus_.end()) {
        return false;
    }
    iter->second.active = false;
    return true;
}

const VcpuState* TdxValidator::vcpu(VcpuId id) const noexcept {
    const auto iter = vcpus_.find(id);
    return iter == vcpus_.end() ? nullptr : &iter->second;
}

bool TdxValidator::set_pamt_page(const PamtPage& page, std::string* error) {
    const std::uint64_t level_size = pamt_level_bytes(page.level);
    if (!is_aligned(page.frame, level_size)) {
        if (error != nullptr) {
            *error = "PAMT frame is not aligned to its level";
        }
        return false;
    }
    pamt_.assign(page.level, page.frame, page.type, page.owner, page.bepoch);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool TdxValidator::seed_sept_entry(const SeptEntry& entry,
                                   std::string* error) {
    const auto fail_seed = [error](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    if (entry.td == 0U) {
        return fail_seed("TD owner must be non-zero");
    }
    if (entry.shared) {
        return fail_seed("private SEPT entry carries the SHARED attribute");
    }
    if (entry.state == SeptState::FREE || entry.state == SeptState::REMOVED) {
        return fail_seed("seeded entry must be an active state");
    }

    const std::uint64_t size = page_size_bytes(entry.page_size);
    if (!is_aligned(entry.gpa, size)) {
        return fail_seed("SEPT GPA is not aligned to the page size");
    }
    if (!is_aligned(entry.hpa, size)) {
        return fail_seed("SEPT HPA is not aligned to the page size");
    }

    const unsigned bit = static_cast<unsigned>(config_.shared_bit_position);
    const std::uint64_t mask = std::uint64_t{1} << bit;
    if ((entry.gpa & mask) != 0U) {
        return fail_seed("SHARED bit set in a private SEPT entry");
    }
    if ((entry.gpa >> bit) != 0U) {
        return fail_seed("GPA exceeds the configured private GPA width");
    }
    if (!range_has_space(entry.gpa, size, address_limit(bit))) {
        return fail_seed("SEPT GPA range exceeds the private GPA width");
    }
    if (sept_.overlapping_entry(entry.td, entry.gpa, size) != nullptr) {
        return fail_seed("SEPT GPA range overlaps an existing mapping");
    }

    SeptEntry value = entry;
    if (value.epoch == 0U) {
        value.epoch = current_epoch(entry.td);
    }
    ensure_td(entry.td, value.epoch);
    if (!sept_.insert(value)) {
        return fail_seed("SEPT entry conflicts with an existing mapping");
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool TdxValidator::register_sept_table(const SeptTablePage& table,
                                       std::string* error) {
    const auto fail_register = [error](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };

    if (table.td == 0U) {
        return fail_register("TD owner must be non-zero");
    }
    if (!is_4k_aligned(table.frame)) {
        return fail_register("SEPT table frame is not 4K aligned");
    }
    const unsigned max_level =
        config_.sept_mode == SeptMode::LEVEL_4 ? 4U : 5U;
    if (table.level == 0U || table.level > max_level) {
        return fail_register("SEPT table level exceeds configured mode");
    }
    const unsigned shift = table_shift(table.level);
    const std::uint64_t span = std::uint64_t{1} << shift;
    if (!is_aligned(table.gpa_base, span)) {
        return fail_register("SEPT table GPA base is not aligned");
    }
    if (!tables_.insert(table)) {
        return fail_register("duplicate SEPT table frame");
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

bool TdxValidator::set_sept_table_slot(TdId td, Frame frame, std::size_t slot,
                                       bool occupied, std::string* error) {
    if (slot >= kEntriesPerTable) {
        if (error != nullptr) {
            *error = "SEPT table slot is out of range";
        }
        return false;
    }
    const SeptTablePage* found = tables_.find(td, frame);
    if (found == nullptr) {
        if (error != nullptr) {
            *error = "unknown SEPT table frame";
        }
        return false;
    }
    SeptTablePage updated = *found;
    updated.occupied[slot] = occupied;
    tables_.erase(td, frame);
    if (!tables_.insert(updated)) {
        if (error != nullptr) {
            *error = "failed to update SEPT table";
        }
        return false;
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

Violation* TdxValidator::fail(StepResult& result, const Seamcall& call,
                              ViolationCode code, Frame frame, Gpa gpa,
                              std::string detail) {
    if (result.violations.size() >= config_.max_violations_per_step) {
        return nullptr;
    }
    Violation violation;
    violation.code = code;
    violation.operation = call.op;
    violation.step_index = result.step_index;
    violation.td = call.td;
    violation.conflicting_frame = frame;
    violation.gpa = gpa;
    violation.detail = std::move(detail);
    violation.tlb.current_epoch = current_epoch(call.td);
    violation.tlb.call_epoch = call.epoch;
    result.violations.push_back(std::move(violation));
    return &result.violations.back();
}

bool TdxValidator::check_private_range(const Seamcall& call, Gpa base,
                                       std::uint64_t size,
                                       StepResult& result) {
    const unsigned bit = static_cast<unsigned>(config_.shared_bit_position);
    const std::uint64_t mask = std::uint64_t{1} << bit;
    if ((base & mask) != 0U) {
        fail(result, call, ViolationCode::SHARED_BIT_IN_PRIVATE, 0U, base,
             "SHARED (GPA bit " + std::to_string(bit) +
                 ") was supplied to a private SEPT operation");
        return false;
    }
    if ((base >> bit) != 0U) {
        fail(result, call, ViolationCode::GPA_OUT_OF_RANGE, 0U, base,
             "GPA has bits above the configured shared-bit position");
        return false;
    }
    if (!range_has_space(base, size, mask)) {
        fail(result, call, ViolationCode::GPA_OUT_OF_RANGE, 0U, base,
             "GPA range crosses the private GPA limit");
        return false;
    }
    return true;
}

bool TdxValidator::check_call_epoch(const Seamcall& call,
                                    StepResult& result) {
    if (call.epoch == 0U) {
        return true;
    }
    const Epoch current = current_epoch(call.td);
    if (call.epoch == current) {
        return true;
    }
    fail(result, call, ViolationCode::EPOCH_MISMATCH, 0U, call.gpa,
         "call epoch " + std::to_string(call.epoch) + " does not match TD epoch " +
             std::to_string(current));
    return false;
}

TlbEpochEvidence TdxValidator::tlb_evidence(
    const Seamcall& call, const SeptEntry* entry) const {
    TlbEpochEvidence evidence;
    evidence.current_epoch = current_epoch(call.td);
    evidence.call_epoch = call.epoch;
    for (const auto& item : vcpus_) {
        if (item.second.td == call.td && item.second.active) {
            evidence.active_vcpus.push_back(
                VcpuEpoch{item.first, item.second.epoch});
        }
    }
    if (entry != nullptr) {
        evidence.blocked_epoch = entry->blocked_epoch;
        const std::uint64_t total_tracks = td_track_count(call.td);
        if (total_tracks > entry->blocked_track_serial) {
            evidence.tracks_since_block =
                total_tracks - entry->blocked_track_serial;
        }
        evidence.tracked_after_block =
            evidence.tracks_since_block > 0U &&
            evidence.current_epoch > entry->blocked_epoch;
    }
    return evidence;
}

bool TdxValidator::stale_vcpus(TdId td, Epoch current,
                               std::vector<VcpuEpoch>* stale) const {
    bool found = false;
    for (const auto& item : vcpus_) {
        if (item.second.td != td || !item.second.active ||
            item.second.epoch >= current) {
            continue;
        }
        found = true;
        if (stale != nullptr) {
            stale->push_back(VcpuEpoch{item.first, item.second.epoch});
        }
    }
    return found;
}

void TdxValidator::ensure_td(TdId td, Epoch epoch) {
    if (td == 0U) {
        return;
    }
    const auto iter = td_epochs_.find(td);
    if (iter == td_epochs_.end()) {
        td_epochs_[td] = epoch == 0U ? 1U : epoch;
    }
}

Epoch TdxValidator::current_epoch(TdId td) const noexcept {
    return td_epoch(td);
}

StepResult TdxValidator::apply(const Seamcall& call) {
    return apply_impl(call, 0U);
}

StepResult TdxValidator::apply(const Seamcall& call, std::size_t step_index) {
    return apply_impl(call, step_index);
}

ValidationReport TdxValidator::apply_sequence(
    const std::vector<Seamcall>& calls) {
    ValidationReport report;
    for (std::size_t index = 0U; index < calls.size(); ++index) {
        StepResult step = apply_impl(calls[index], index);
        const bool step_ok = step.ok();
        report.violations.insert(report.violations.end(),
                                 step.violations.begin(),
                                 step.violations.end());
        report.steps.push_back(std::move(step));
        if (!step_ok && config_.stop_on_first_error) {
            report.stopped_early = true;
            break;
        }
    }
    return report;
}

ValidationReport TdxValidator::validate(
    const std::vector<Seamcall>& calls) const {
    ValidationReport report;
    TdxValidator simulation(*this);
    for (std::size_t index = 0U; index < calls.size(); ++index) {
        StepResult step = simulation.apply_impl(calls[index], index);
        const bool step_ok = step.ok();
        report.violations.insert(report.violations.end(),
                                 step.violations.begin(),
                                 step.violations.end());
        report.steps.push_back(std::move(step));
        if (!step_ok && simulation.config_.stop_on_first_error) {
            report.stopped_early = true;
            break;
        }
    }
    return report;
}

StepResult TdxValidator::apply_impl(const Seamcall& call,
                                    std::size_t step_index) {
    switch (call.op) {
        case SeamcallOp::PAGE_ADD:
        case SeamcallOp::PAGE_AUG:
            return validate_page_add(call, step_index);
        case SeamcallOp::PROMOTE:
            return validate_promote(call, step_index);
        case SeamcallOp::DEMOTE:
            return validate_demote(call, step_index);
        case SeamcallOp::BLOCK:
            return validate_block(call, step_index);
        case SeamcallOp::UNBLOCK:
            return validate_unblock(call, step_index);
        case SeamcallOp::MEM_TRACK:
            return validate_track(call, step_index);
        case SeamcallOp::REMOVE:
            return validate_remove(call, step_index);
        case SeamcallOp::RECLAIM_SEPT_PAGE:
            return validate_reclaim(call, step_index);
    }

    StepResult result;
    result.step_index = step_index;
    fail(result, call, ViolationCode::INVALID_ARGUMENT, 0U, call.gpa,
         "unknown SEAMCALL operation");
    return result;
}

StepResult TdxValidator::validate_page_add(const Seamcall& call,
                                           std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    if (!is_4k_aligned(call.hpa)) {
        fail(result, call, ViolationCode::MISALIGNED_FRAME, call.hpa, call.gpa,
             "PAGE.ADD/PAGE.AUG physical frame is not 4K aligned: " +
                 hex_value(call.hpa));
        return result;
    }
    if (!is_regular_page(call.allocate_as)) {
        fail(result, call, ViolationCode::INVALID_PAGE_TYPE, call.hpa, call.gpa,
             std::string("allocation type must be PT_REG or PT_EPT, got ") +
                 to_string(call.allocate_as));
        return result;
    }
    if (!check_private_range(call, call.gpa, kSize4K, result)) {
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }

    const PamtPage* existing = pamt_.find(PamtLevel::LEVEL_4K, call.hpa);
    if (existing != nullptr && existing->type != PageType::PT_NDA) {
        if (existing->owner != 0U && existing->owner != call.td) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa,
                 call.gpa,
                 "frame " + hex_value(call.hpa) + " is owned by TD " +
                     hex_value(existing->owner) + ", requested by TD " +
                     hex_value(call.td));
        } else {
            fail(result, call, ViolationCode::PAGE_NOT_FREE, call.hpa,
                 call.gpa,
                 std::string("4K PAMT page is ") +
                     to_string(existing->type) + ", not PT_NDA");
        }
        return result;
    }
    if (existing != nullptr && existing->owner != 0U &&
        existing->owner != call.td) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa, call.gpa,
             "PT_NDA page retains a foreign exclusive owner");
        return result;
    }

    const PamtPage* owner_conflict =
        pamt_.covering_conflicting_owner(call.hpa, call.td);
    if (owner_conflict != nullptr) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa, call.gpa,
             "physical frame " + hex_value(call.hpa) +
                 " has a PAMT owner alias in TD " +
                 hex_value(owner_conflict->owner));
        return result;
    }

    const SeptEntry* frame_mapping = sept_.frame_mapping(call.hpa);
    if (frame_mapping != nullptr) {
        const ViolationCode code =
            frame_mapping->td == call.td
                ? ViolationCode::ALREADY_MAPPED
                : ViolationCode::CROSS_TD_ALIAS;
        fail(result, call, code, call.hpa, call.gpa,
             "physical frame is still mapped by SEPT of TD " +
                 hex_value(frame_mapping->td));
        return result;
    }

    const SeptTablePage* table = tables_.find_by_frame(call.hpa);
    if (table != nullptr) {
        if (table->td != call.td) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa,
                 call.gpa,
                 "physical frame is a SEPT table owned by TD " +
                     hex_value(table->td));
        } else {
            fail(result, call,
                 table->has_children()
                     ? ViolationCode::NONEMPTY_SEPT_TABLE
                     : ViolationCode::PAGE_NOT_FREE,
                 call.hpa, call.gpa,
                 "physical frame is still registered as a SEPT table");
        }
        return result;
    }

    SeptEntry mapping;
    if (call.map_sept) {
        if (call.initial_state != SeptState::PENDING &&
            call.initial_state != SeptState::MAPPED) {
            fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION,
                 call.hpa, call.gpa,
                 "a new SEPT mapping must enter PENDING or MAPPED");
            return result;
        }
        if (!is_4k_aligned(call.gpa)) {
            fail(result, call, ViolationCode::MISALIGNED_GPA, call.hpa,
                 call.gpa, "4K SEPT GPA is not 4K aligned");
            return result;
        }
        const SeptEntry* overlap =
            sept_.overlapping_entry(call.td, call.gpa, kSize4K);
        if (overlap != nullptr) {
            fail(result, call, ViolationCode::ALREADY_MAPPED,
                 overlap->hpa, call.gpa,
                 "SEPT GPA is already occupied by a " +
                     std::string(to_string(overlap->page_size)) + " mapping");
            return result;
        }

        mapping.td = call.td;
        mapping.gpa = call.gpa;
        mapping.hpa = call.hpa;
        mapping.state = call.initial_state;
        mapping.page_size = SeptPageSize::SIZE_4K;
        mapping.permissions = call.permissions;
        mapping.epoch = current_epoch(call.td);
    }

    if (call.map_sept && !sept_.insert(mapping)) {
        fail(result, call, ViolationCode::INTERNAL_ERROR, call.hpa, call.gpa,
             "SEPT insertion failed after a successful preflight");
        return result;
    }

    ensure_td(call.td, current_epoch(call.td));
    pamt_.assign(PamtLevel::LEVEL_4K, call.hpa, call.allocate_as, call.td,
                 current_epoch(call.td));
    return result;
}

StepResult TdxValidator::validate_promote(const Seamcall& call,
                                          std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    const std::uint64_t parent_size = page_size_bytes(call.page_size);
    if (parent_size != kSize2M && parent_size != kSize1G) {
        fail(result, call, ViolationCode::INVALID_ARGUMENT, call.hpa, call.gpa,
             "PROMOTE requires a 2M or 1G target page size");
        return result;
    }
    if (!is_aligned(call.gpa, parent_size)) {
        fail(result, call, ViolationCode::MISALIGNED_GPA, call.hpa, call.gpa,
             "PROMOTE GPA is not aligned to the target page size");
        return result;
    }
    if (!is_aligned(call.hpa, parent_size)) {
        fail(result, call, ViolationCode::MISALIGNED_FRAME, call.hpa, call.gpa,
             "PROMOTE HPA is not aligned to the target page size");
        return result;
    }
    if (!check_private_range(call, call.gpa, parent_size, result)) {
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }

    const SeptPageSize child_size_type = child_page_size(call.page_size);
    const std::uint64_t child_size = page_size_bytes(child_size_type);
    const PamtLevel parent_level = pamt_level_for_size(call.page_size);
    const PamtLevel child_level = pamt_level_for_size(child_size_type);

    const PamtPage* parent_page = pamt_.find(parent_level, call.hpa);
    if (parent_page != nullptr && parent_page->type != PageType::PT_NDA) {
        if (parent_page->owner != 0U && parent_page->owner != call.td) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa,
                 call.gpa,
                 "target PAMT parent frame is owned by TD " +
                     hex_value(parent_page->owner));
        } else {
            fail(result, call, ViolationCode::PAGE_NOT_FREE, call.hpa,
                 call.gpa,
                 "target PAMT parent is not free: " +
                     std::string(to_string(parent_page->type)));
        }
        return result;
    }
    const PamtPage* parent_alias =
        pamt_.covering_conflicting_owner(call.hpa, call.td);
    if (parent_alias != nullptr) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, parent_alias->frame,
             call.gpa,
             "target PAMT frame is covered by an aggregate owned by TD " +
                 hex_value(parent_alias->owner));
        return result;
    }

    const SeptEntry* existing_parent = sept_.find(call.td, call.gpa);
    if (existing_parent != nullptr &&
        existing_parent->page_size == call.page_size &&
        existing_parent->state != SeptState::FREE &&
        existing_parent->state != SeptState::REMOVED) {
        fail(result, call, ViolationCode::ALREADY_MAPPED,
             existing_parent->hpa, call.gpa,
             "a mapping with the target page size already exists");
        return result;
    }

    PageType inherited_type = PageType::PT_NDA;
    bool have_type = false;
    SeptPermissions inherited_permissions;
    bool have_permissions = false;
    std::vector<SeptEntry> children;
    children.reserve(kEntriesPerTable);

    for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * child_size;
        const Gpa child_gpa = call.gpa + offset;
        const Frame child_hpa = call.hpa + offset;
        const std::string location =
            child_detail(index, child_gpa, child_hpa);

        const PamtPage* child_page = pamt_.find(child_level, child_hpa);
        if (child_page == nullptr || child_page->type == PageType::PT_NDA) {
            fail(result, call, ViolationCode::MISSING_CHILD, child_hpa,
                 child_gpa, location + ": PAMT child is not assigned");
            continue;
        }
        const PamtPage* covering_alias =
            pamt_.covering_conflicting_owner(child_hpa, call.td);
        if (covering_alias != nullptr) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS,
                 covering_alias->frame, child_gpa,
                 location + ": child frame is covered by an aggregate PAMT "
                             "entry owned by TD " +
                     hex_value(covering_alias->owner));
            continue;
        }
        if (child_page->owner != call.td) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS, child_hpa,
                 child_gpa,
                 location + ": PAMT owner is TD " +
                     hex_value(child_page->owner));
            continue;
        }
        if (!is_regular_page(child_page->type)) {
            fail(result, call, ViolationCode::INVALID_PAGE_TYPE, child_hpa,
                 child_gpa,
                 location + ": child type is " +
                     std::string(to_string(child_page->type)));
            continue;
        }
        if (!have_type) {
            inherited_type = child_page->type;
            have_type = true;
        } else if (child_page->type != inherited_type) {
            fail(result, call, ViolationCode::INCONSISTENT_CHILD, child_hpa,
                 child_gpa,
                 location + ": child page types differ within promotion");
            continue;
        }

        const SeptEntry* child = sept_.find(call.td, child_gpa);
        if (child == nullptr) {
            fail(result, call, ViolationCode::MISSING_CHILD, child_hpa,
                 child_gpa, location + ": SEPT child entry is missing");
            continue;
        }
        if (child->page_size != child_size_type) {
            fail(result, call, ViolationCode::PAGE_SIZE_MISMATCH, child->hpa,
                 child_gpa,
                 location + ": SEPT child has page size " +
                     std::string(to_string(child->page_size)));
            continue;
        }
        if (child->state != SeptState::MAPPED) {
            fail(result, call, ViolationCode::CHILD_STATE_NOT_MAPPED,
                 child->hpa, child_gpa,
                 location + ": child state is " +
                     std::string(to_string(child->state)));
            continue;
        }
        if (child->hpa != child_hpa) {
            fail(result, call, ViolationCode::CHILD_NOT_CONTIGUOUS,
                 child->hpa, child_gpa,
                 location + ": mapping resolves to non-contiguous frame " +
                     hex_value(child->hpa));
            continue;
        }
        if (child->shared) {
            fail(result, call, ViolationCode::SHARED_BIT_IN_PRIVATE,
                 child->hpa, child_gpa,
                 location + ": child carries SHARED in private SEPT");
            continue;
        }
        if (!have_permissions) {
            inherited_permissions = child->permissions;
            have_permissions = true;
        } else if (child->permissions != inherited_permissions) {
            fail(result, call, ViolationCode::PERMISSION_MISMATCH, child->hpa,
                 child_gpa,
                 location + ": child permissions differ within promotion");
            continue;
        }
        if (call.enforce_permissions &&
            child->permissions != call.permissions) {
            fail(result, call, ViolationCode::PERMISSION_MISMATCH, child->hpa,
                 child_gpa,
                 location + ": child permissions do not match request");
            continue;
        }
        children.push_back(*child);
    }

    if (!result.ok()) {
        return result;
    }

    for (const SeptEntry& child : children) {
        sept_.erase(call.td, child.gpa);
    }

    SeptEntry promoted;
    promoted.td = call.td;
    promoted.gpa = call.gpa;
    promoted.hpa = call.hpa;
    promoted.state = SeptState::MAPPED;
    promoted.page_size = call.page_size;
    promoted.permissions = inherited_permissions;
    promoted.epoch = current_epoch(call.td);

    if (!sept_.insert(promoted)) {
        for (const SeptEntry& child : children) {
            sept_.insert(child);
        }
        fail(result, call, ViolationCode::INTERNAL_ERROR, call.hpa, call.gpa,
             "promotion commit failed after child removal");
        return result;
    }

    ensure_td(call.td, current_epoch(call.td));
    pamt_.assign(parent_level, call.hpa, inherited_type, call.td,
                 current_epoch(call.td));
    return result;
}

StepResult TdxValidator::validate_demote(const Seamcall& call,
                                         std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    const std::uint64_t parent_size = page_size_bytes(call.page_size);
    if (parent_size != kSize2M && parent_size != kSize1G) {
        fail(result, call, ViolationCode::INVALID_ARGUMENT, call.hpa, call.gpa,
             "DEMOTE requires a 2M or 1G parent page size");
        return result;
    }
    if (!is_aligned(call.gpa, parent_size)) {
        fail(result, call, ViolationCode::MISALIGNED_GPA, call.hpa, call.gpa,
             "DEMOTE GPA is not aligned to the parent page size");
        return result;
    }
    if (!check_private_range(call, call.gpa, parent_size, result)) {
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }

    const SeptEntry* parent_entry = sept_.find(call.td, call.gpa);
    if (parent_entry == nullptr) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION, call.hpa,
             call.gpa, "DEMOTE parent SEPT entry does not exist");
        return result;
    }
    if (parent_entry->page_size != call.page_size) {
        fail(result, call, ViolationCode::PAGE_SIZE_MISMATCH,
             parent_entry->hpa, call.gpa,
             "DEMOTE parent page size is " +
                 std::string(to_string(parent_entry->page_size)));
        return result;
    }
    if (parent_entry->state != SeptState::MAPPED &&
        parent_entry->state != SeptState::PENDING &&
        parent_entry->state != SeptState::BLOCKED) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION,
             parent_entry->hpa, call.gpa,
             "DEMOTE parent state is " +
                 std::string(to_string(parent_entry->state)));
        return result;
    }
    if (call.hpa != 0U && call.hpa != parent_entry->hpa) {
        fail(result, call, ViolationCode::FRAME_MISMATCH, call.hpa, call.gpa,
             "DEMOTE HPA " + hex_value(call.hpa) +
                 " does not match mapped frame " +
                 hex_value(parent_entry->hpa));
        return result;
    }

    const SeptPageSize child_size_type = child_page_size(call.page_size);
    const std::uint64_t child_size = page_size_bytes(child_size_type);
    const PamtLevel parent_level = pamt_level_for_size(call.page_size);
    const PamtLevel child_level = pamt_level_for_size(child_size_type);
    const Frame parent_hpa = parent_entry->hpa;

    const PamtPage* parent_page = pamt_.find(parent_level, parent_hpa);
    if (parent_page == nullptr ||
        parent_page->type == PageType::PT_NDA) {
        fail(result, call, ViolationCode::MISSING_CHILD, parent_hpa,
             call.gpa, "DEMOTE parent PAMT page is not assigned");
        return result;
    }
    const PamtPage* parent_alias =
        pamt_.covering_conflicting_owner(parent_hpa, call.td);
    if (parent_alias != nullptr) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, parent_alias->frame,
             call.gpa,
             "DEMOTE parent is covered by an aggregate owned by TD " +
                 hex_value(parent_alias->owner));
        return result;
    }
    if (parent_page->owner != call.td) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, parent_hpa,
             call.gpa,
             "DEMOTE parent PAMT is owned by TD " +
                 hex_value(parent_page->owner));
        return result;
    }
    if (!is_regular_page(parent_page->type)) {
        fail(result, call, ViolationCode::INVALID_PAGE_TYPE, parent_hpa,
             call.gpa,
             "DEMOTE parent PAMT type is " +
                 std::string(to_string(parent_page->type)));
        return result;
    }

    std::vector<SeptEntry> children;
    children.reserve(kEntriesPerTable);
    for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
        const std::uint64_t offset =
            static_cast<std::uint64_t>(index) * child_size;
        const Gpa child_gpa = call.gpa + offset;
        const Frame child_hpa = parent_hpa + offset;
        const std::string location =
            child_detail(index, child_gpa, child_hpa);

        const PamtPage* child_page = pamt_.find(child_level, child_hpa);
        if (child_page == nullptr || child_page->type == PageType::PT_NDA) {
            fail(result, call, ViolationCode::MISSING_CHILD, child_hpa,
                 child_gpa, location + ": PAMT child is not assigned");
            continue;
        }
        const PamtPage* covering_alias =
            pamt_.covering_conflicting_owner(child_hpa, call.td);
        if (covering_alias != nullptr) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS,
                 covering_alias->frame, child_gpa,
                 location + ": child frame is covered by an aggregate PAMT "
                             "entry owned by TD " +
                     hex_value(covering_alias->owner));
            continue;
        }
        if (child_page->owner != call.td) {
            fail(result, call, ViolationCode::CROSS_TD_ALIAS, child_hpa,
                 child_gpa,
                 location + ": PAMT owner is TD " +
                     hex_value(child_page->owner));
            continue;
        }
        if (child_page->type != parent_page->type) {
            fail(result, call, ViolationCode::INCONSISTENT_CHILD, child_hpa,
                 child_gpa,
                 location + ": child PAMT type does not inherit parent type");
            continue;
        }

        const SeptEntry* collision = sept_.find(call.td, child_gpa);
        if (collision != nullptr && collision->state != SeptState::FREE &&
            collision->state != SeptState::REMOVED &&
            !(child_gpa == call.gpa &&
              collision->page_size == call.page_size)) {
            fail(result, call, ViolationCode::ALREADY_MAPPED,
                 collision->hpa, child_gpa,
                 location + ": child SEPT slot is not empty");
            continue;
        }

        SeptEntry child = *parent_entry;
        child.gpa = child_gpa;
        child.hpa = child_hpa;
        child.page_size = child_size_type;
        children.push_back(child);
    }

    if (!result.ok()) {
        return result;
    }

    const SeptEntry original_parent = *parent_entry;
    sept_.erase(call.td, call.gpa);
    std::vector<Gpa> inserted;
    inserted.reserve(kEntriesPerTable);
    bool commit_ok = true;
    for (const SeptEntry& child : children) {
        if (!sept_.insert(child)) {
            commit_ok = false;
            break;
        }
        inserted.push_back(child.gpa);
    }
    if (!commit_ok) {
        for (const Gpa gpa : inserted) {
            sept_.erase(call.td, gpa);
        }
        sept_.insert(original_parent);
        fail(result, call, ViolationCode::INTERNAL_ERROR, parent_hpa,
             call.gpa, "DEMOTE commit failed while installing children");
        return result;
    }

    pamt_.mark_free(parent_level, parent_hpa, current_epoch(call.td));
    return result;
}

StepResult TdxValidator::validate_block(const Seamcall& call,
                                        std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }
    const SeptEntry* entry = sept_.find(call.td, call.gpa);
    if (entry == nullptr) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION, call.hpa,
             call.gpa, "BLOCK target SEPT entry does not exist");
        return result;
    }
    const std::uint64_t size = page_size_bytes(entry->page_size);
    if (!check_private_range(call, call.gpa, size, result)) {
        return result;
    }
    if (call.hpa != 0U && call.hpa != entry->hpa) {
        fail(result, call, ViolationCode::FRAME_MISMATCH, call.hpa, call.gpa,
             "BLOCK HPA does not match the mapped frame");
        return result;
    }
    if (entry->state != SeptState::PENDING &&
        entry->state != SeptState::MAPPED) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION,
             entry->hpa, call.gpa,
             std::string("BLOCK requires PENDING or MAPPED, got ") +
                 to_string(entry->state));
        return result;
    }

    const SeptEntry original = *entry;
    SeptEntry blocked = original;
    blocked.state = SeptState::BLOCKED;
    blocked.blocked_epoch = current_epoch(call.td);
    blocked.blocked_track_serial = td_track_count(call.td);
    sept_.erase(call.td, call.gpa);
    if (!sept_.insert(blocked)) {
        sept_.insert(original);
        fail(result, call, ViolationCode::INTERNAL_ERROR, original.hpa,
             call.gpa, "failed to commit BLOCK state transition");
        return result;
    }
    ensure_td(call.td, current_epoch(call.td));
    return result;
}

StepResult TdxValidator::validate_unblock(const Seamcall& call,
                                          std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }
    const SeptEntry* entry = sept_.find(call.td, call.gpa);
    if (entry == nullptr) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION, call.hpa,
             call.gpa, "UNBLOCK target SEPT entry does not exist");
        return result;
    }
    if (entry->state != SeptState::BLOCKED) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION,
             entry->hpa, call.gpa,
             "UNBLOCK requires a BLOCKED entry, got " +
                 std::string(to_string(entry->state)));
        return result;
    }

    const SeptEntry original = *entry;
    SeptEntry mapped = original;
    mapped.state = SeptState::MAPPED;
    mapped.blocked_epoch = 0U;
    mapped.blocked_track_serial = 0U;
    sept_.erase(call.td, call.gpa);
    if (!sept_.insert(mapped)) {
        sept_.insert(original);
        fail(result, call, ViolationCode::INTERNAL_ERROR, original.hpa,
             call.gpa, "failed to commit UNBLOCK state transition");
        return result;
    }
    return result;
}

StepResult TdxValidator::validate_track(const Seamcall& call,
                                        std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }
    const Epoch epoch = current_epoch(call.td);
    if (epoch == std::numeric_limits<Epoch>::max()) {
        fail(result, call, ViolationCode::INVALID_ARGUMENT, 0U, call.gpa,
             "TD epoch space is exhausted");
        return result;
    }

    ensure_td(call.td, epoch);
    td_epochs_[call.td] = epoch + 1U;
    ++td_track_counts_[call.td];
    return result;
}

StepResult TdxValidator::validate_remove(const Seamcall& call,
                                         std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    const SeptEntry* entry = sept_.find(call.td, call.gpa);
    if (entry == nullptr) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION, call.hpa,
             call.gpa, "REMOVE target SEPT entry does not exist");
        return result;
    }
    if (entry->state != SeptState::BLOCKED) {
        fail(result, call, ViolationCode::ILLEGAL_STATE_TRANSITION,
             entry->hpa, call.gpa,
             std::string("REMOVE requires BLOCKED, got ") +
                 to_string(entry->state));
        return result;
    }
    const std::uint64_t size = page_size_bytes(entry->page_size);
    if (!check_private_range(call, call.gpa, size, result)) {
        return result;
    }
    if (call.hpa != 0U && call.hpa != entry->hpa) {
        fail(result, call, ViolationCode::FRAME_MISMATCH, call.hpa, call.gpa,
             "REMOVE HPA does not match the mapped frame");
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }

    const SeptTablePage* reclaimed_table = tables_.find(call.td, entry->hpa);
    if (reclaimed_table != nullptr && reclaimed_table->has_children()) {
        fail(result, call, ViolationCode::NONEMPTY_SEPT_TABLE, entry->hpa,
             call.gpa,
             "REMOVE targets a SEPT table page with " +
                 std::to_string(reclaimed_table->child_count()) +
                 " occupied child slot(s)");
        return result;
    }

    const Epoch current = current_epoch(call.td);
    const std::uint64_t tracks = td_track_count(call.td);
    const bool tracked_after_block =
        tracks > entry->blocked_track_serial &&
        current > entry->blocked_epoch;
    if (!tracked_after_block) {
        Violation* violation =
            fail(result, call, ViolationCode::EPOCH_NOT_INCREMENTED,
                 entry->hpa, call.gpa,
                 "REMOVE was reached without a TDH.MEM.TRACK after BLOCK "
                 "(blocked epoch " +
                     std::to_string(entry->blocked_epoch) + ", current epoch " +
                     std::to_string(current) + ")");
        if (violation != nullptr) {
            violation->tlb = tlb_evidence(call, entry);
        }
    }

    std::vector<VcpuEpoch> stale;
    (void)stale_vcpus(call.td, current, &stale);
    if (!stale.empty()) {
        Violation* violation =
            fail(result, call, ViolationCode::ACTIVE_VCPU_IN_OLD_EPOCH,
                 entry->hpa, call.gpa,
                 "REMOVE observed active vCPUs below current TD epoch " +
                     std::to_string(current));
        if (violation != nullptr) {
            violation->tlb = tlb_evidence(call, entry);
            violation->tlb.stale_vcpus = std::move(stale);
        }
    }

    const PamtPage* range_alias =
        pamt_.range_conflicting_owner(entry->hpa, size, call.td);
    if (range_alias != nullptr) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, range_alias->frame,
             call.gpa,
             "physical range overlaps a PAMT page owned by TD " +
                 hex_value(range_alias->owner));
    }
    if (!result.ok()) {
        return result;
    }

    const SeptEntry original = *entry;
    SeptEntry removed = original;
    removed.state = SeptState::REMOVED;
    sept_.erase(call.td, call.gpa);
    if (!sept_.insert(removed)) {
        sept_.insert(original);
        fail(result, call, ViolationCode::INTERNAL_ERROR, original.hpa,
             call.gpa, "failed to commit REMOVE state transition");
        return result;
    }
    pamt_.release_range(original.hpa, size, current);
    if (reclaimed_table != nullptr) {
        tables_.erase(call.td, original.hpa);
    }
    return result;
}

StepResult TdxValidator::validate_reclaim(const Seamcall& call,
                                          std::size_t step_index) {
    StepResult result;
    result.step_index = step_index;

    if (call.td == 0U) {
        fail(result, call, ViolationCode::INVALID_TD, 0U, call.gpa,
             "TD owner must be non-zero");
        return result;
    }
    if (!is_4k_aligned(call.hpa)) {
        fail(result, call, ViolationCode::MISALIGNED_FRAME, call.hpa, call.gpa,
             "SEPT table frame is not 4K aligned");
        return result;
    }
    if (!check_call_epoch(call, result)) {
        return result;
    }

    const SeptTablePage* table = tables_.find(call.td, call.hpa);
    if (table == nullptr) {
        fail(result, call, ViolationCode::UNKNOWN_SEPT_TABLE, call.hpa,
             call.gpa, "SEPT table frame is not registered");
        return result;
    }
    if (table->has_children()) {
        fail(result, call, ViolationCode::NONEMPTY_SEPT_TABLE, call.hpa,
             call.gpa,
             "SEPT table still contains " +
                 std::to_string(table->child_count()) + " child slot(s)");
        return result;
    }

    const PamtPage* page = pamt_.find(PamtLevel::LEVEL_4K, call.hpa);
    if (page == nullptr || page->type == PageType::PT_NDA) {
        fail(result, call, ViolationCode::INVALID_PAGE_TYPE, call.hpa,
             call.gpa, "SEPT table PAMT page is not assigned");
        return result;
    }
    const PamtPage* covering_alias =
        pamt_.covering_conflicting_owner(call.hpa, call.td);
    if (covering_alias != nullptr) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS,
             covering_alias->frame, call.gpa,
             "SEPT table frame is covered by an aggregate owned by TD " +
                 hex_value(covering_alias->owner));
        return result;
    }
    if (page->owner != call.td) {
        fail(result, call, ViolationCode::CROSS_TD_ALIAS, call.hpa, call.gpa,
             "SEPT table page is owned by TD " + hex_value(page->owner));
        return result;
    }
    if (page->type != PageType::PT_EPT) {
        fail(result, call, ViolationCode::INVALID_PAGE_TYPE, call.hpa,
             call.gpa,
             "SEPT table page must have PT_EPT type, got " +
                 std::string(to_string(page->type)));
        return result;
    }

    tables_.erase(call.td, call.hpa);
    pamt_.mark_free(PamtLevel::LEVEL_4K, call.hpa, current_epoch(call.td));
    return result;
}

}  // namespace tdx
