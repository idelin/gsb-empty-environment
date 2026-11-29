// SPDX-License-Identifier: MIT
//
// SPC-4 persistent reservation state machine implementation.

#include "scsi/pr.h"

#include <algorithm>

namespace scsi_pr {

namespace {

constexpr uint8_t SCSI_STATUS_GOOD = 0x00;
constexpr uint8_t SCSI_STATUS_RESERVATION_CONFLICT = 0x18;
constexpr uint8_t SCSI_STATUS_ILLEGAL_REQUEST = 0x05;
constexpr uint8_t SENSE_KEY_ILLEGAL_REQUEST = 0x05;
constexpr uint16_t ASC_INVALID_FIELD_IN_PARAMETER_LIST = 0x2600;

uint64_t read_be64(const uint8_t* p) noexcept {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8U) | static_cast<uint64_t>(p[i]);
    }
    return value;
}

void write_be64(uint8_t* p, uint64_t value) noexcept {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(value & 0xFFU);
        value >>= 8U;
    }
}

void write_be32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>((value >> 24U) & 0xFFU);
    p[1] = static_cast<uint8_t>((value >> 16U) & 0xFFU);
    p[2] = static_cast<uint8_t>((value >> 8U) & 0xFFU);
    p[3] = static_cast<uint8_t>(value & 0xFFU);
}

bool is_all_registrants_type(PrType type) noexcept {
    return type == PrType::WRITE_EXCLUSIVE_ALL_REG ||
           type == PrType::EXCLUSIVE_ACCESS_ALL_REG;
}

}  // namespace

// ---------------------------------------------------------------------------
// Wire format helpers
// ---------------------------------------------------------------------------

bool decode_pr_out_parameter(const uint8_t* buffer, size_t length,
                             PrOutAction action, PrType type,
                             PrOutRequest* request) {
    if (buffer == nullptr || request == nullptr ||
        length < PR_OUT_PARAM_SIZE) {
        return false;
    }
    request->reservation_key = read_be64(buffer + 0);
    request->service_action_key = read_be64(buffer + 8);
    request->action = action;
    request->type = type;
    const uint8_t flags = buffer[20];
    request->aptpl = (flags & 0x01U) != 0;
    request->all_tg_pt = (flags & 0x02U) != 0;
    request->spec_i_pt = (flags & 0x04U) != 0;
    return true;
}

std::vector<uint8_t> encode_read_keys(
    uint32_t generation, const std::vector<uint64_t>& keys) {
    const uint32_t data_length =
        static_cast<uint32_t>(PR_IN_HEADER_SIZE +
                              keys.size() * PR_KEY_DESCRIPTOR_SIZE);
    std::vector<uint8_t> out(data_length, 0);
    write_be32(out.data() + 0, data_length - 4U);
    write_be32(out.data() + 4, generation);
    size_t offset = PR_IN_HEADER_SIZE;
    for (uint64_t key : keys) {
        write_be64(out.data() + offset, key);
        offset += PR_KEY_DESCRIPTOR_SIZE;
    }
    return out;
}

std::vector<uint8_t> encode_read_reservation(
    uint32_t generation, const PrReservationInfo& info) {
    std::vector<uint8_t> out(PR_READ_RESERVATION_SIZE, 0);
    write_be32(out.data() + 0,
               static_cast<uint32_t>(PR_READ_RESERVATION_SIZE - 4U));
    write_be32(out.data() + 4, generation);
    if (info.reserved) {
        write_be64(out.data() + 8, info.holder_key);
        // Byte 16: reservation scope LU (0) in upper bits, type in low 5.
        out[16] = static_cast<uint8_t>(info.type);
    }
    return out;
}

std::vector<uint8_t> encode_read_full_status(
    uint32_t generation, const std::vector<PrFullStatusEntry>& entries) {
    const uint32_t data_length =
        static_cast<uint32_t>(PR_IN_HEADER_SIZE +
                              entries.size() * PR_FULL_STATUS_DESCRIPTOR_SIZE);
    std::vector<uint8_t> out(data_length, 0);
    write_be32(out.data() + 0, data_length - 4U);
    write_be32(out.data() + 4, generation);

    size_t offset = PR_IN_HEADER_SIZE;
    for (const PrFullStatusEntry& entry : entries) {
        write_be64(out.data() + offset, entry.reservation_key);
        // Byte 11 of the descriptor: R_HOLDER (bit 0) and ALL_TG_PT.
        out[offset + 11] = entry.reservation_holder ? 0x01U : 0x00U;
        if (entry.all_tg_pt) {
            out[offset + 11] |= 0x02U;
        }
        // Transport ID is not modelled; embed the logical I_T identity in
        // the remaining descriptor bytes for diagnostics.
        write_be32(out.data() + offset + 8,
                   static_cast<uint32_t>(entry.nexus.initiator_port));
        write_be32(out.data() + offset + 12,
                   static_cast<uint32_t>(entry.nexus.target_port));
        offset += PR_FULL_STATUS_DESCRIPTOR_SIZE;
    }
    return out;
}

void build_pr_out_cdb(uint8_t cdb[16], PrOutAction action, PrType type) {
    for (int i = 0; i < 16; ++i) {
        cdb[i] = 0;
    }
    cdb[0] = 0x5F;
    cdb[7] = static_cast<uint8_t>(action);
    cdb[14] = static_cast<uint8_t>(type) & 0x1FU;
    write_be32(cdb + 10, static_cast<uint32_t>(PR_OUT_PARAM_SIZE));
}

void build_pr_in_cdb(uint8_t cdb[16], PrInAction action, uint32_t length) {
    for (int i = 0; i < 16; ++i) {
        cdb[i] = 0;
    }
    cdb[0] = 0x5E;
    cdb[7] = static_cast<uint8_t>(action);
    write_be32(cdb + 10, length);
}

bool parse_pr_out_cdb(const uint8_t cdb[16], PrOutAction* action,
                      PrType* type) {
    if (cdb == nullptr || action == nullptr || type == nullptr ||
        cdb[0] != 0x5F) {
        return false;
    }
    *action = static_cast<PrOutAction>(cdb[7]);
    *type = static_cast<PrType>(cdb[14] & 0x1FU);
    return true;
}

bool parse_pr_in_cdb(const uint8_t cdb[16], PrInAction* action) {
    if (cdb == nullptr || action == nullptr || cdb[0] != 0x5E) {
        return false;
    }
    *action = static_cast<PrInAction>(cdb[7]);
    return true;
}

uint8_t to_scsi_status(PrStatus status) {
    switch (status) {
        case PrStatus::SUCCESS:
            return SCSI_STATUS_GOOD;
        case PrStatus::RESERVATION_CONFLICT:
            return SCSI_STATUS_RESERVATION_CONFLICT;
        case PrStatus::ILLEGAL_REQUEST:
            return SCSI_STATUS_ILLEGAL_REQUEST;
    }
    return SCSI_STATUS_ILLEGAL_REQUEST;
}

uint8_t to_sense_key(PrStatus status) {
    return status == PrStatus::ILLEGAL_REQUEST
               ? SENSE_KEY_ILLEGAL_REQUEST
               : 0x00;
}

uint16_t to_additional_sense_code(PrStatus status) {
    return status == PrStatus::ILLEGAL_REQUEST
               ? ASC_INVALID_FIELD_IN_PARAMETER_LIST
               : 0x0000;
}

bool is_supported_type(PrType type) noexcept {
    switch (type) {
        case PrType::WRITE_EXCLUSIVE:
        case PrType::EXCLUSIVE_ACCESS:
        case PrType::WRITE_EXCLUSIVE_REG_ONLY:
        case PrType::EXCLUSIVE_ACCESS_REG_ONLY:
        case PrType::WRITE_EXCLUSIVE_ALL_REG:
        case PrType::EXCLUSIVE_ACCESS_ALL_REG:
            return true;
    }
    return false;
}

const char* type_name(PrType type) noexcept {
    switch (type) {
        case PrType::WRITE_EXCLUSIVE:
            return "Write Exclusive";
        case PrType::EXCLUSIVE_ACCESS:
            return "Exclusive Access";
        case PrType::WRITE_EXCLUSIVE_REG_ONLY:
            return "Write Exclusive - Registrants Only";
        case PrType::EXCLUSIVE_ACCESS_REG_ONLY:
            return "Exclusive Access - Registrants Only";
        case PrType::WRITE_EXCLUSIVE_ALL_REG:
            return "Write Exclusive - All Registrants";
        case PrType::EXCLUSIVE_ACCESS_ALL_REG:
            return "Exclusive Access - All Registrants";
    }
    return "Unknown";
}

const char* status_name(PrStatus status) noexcept {
    switch (status) {
        case PrStatus::SUCCESS:
            return "SUCCESS";
        case PrStatus::RESERVATION_CONFLICT:
            return "RESERVATION_CONFLICT";
        case PrStatus::ILLEGAL_REQUEST:
            return "ILLEGAL_REQUEST";
    }
    return "UNKNOWN";
}

// ---------------------------------------------------------------------------
// Internal helpers
// ---------------------------------------------------------------------------

void PersistentReservation::bump_generation_locked() {
    ++generation_;  // uint32_t wraps naturally at 2^32 per SPC-4.
}

bool PersistentReservation::key_used_by_other(
    const ITNexusId& nexus, uint64_t key) const {
    for (const auto& entry : registrations_) {
        if (entry.first == nexus) {
            continue;
        }
        if (entry.second.key == key) {
            return true;
        }
    }
    return false;
}

void PersistentReservation::abort_nexus_tasks(const ITNexusId& nexus) {
    auto running = running_tasks_.find(nexus);
    if (running == running_tasks_.end() || running->second.empty()) {
        return;
    }
    std::unordered_set<TaskTag>& aborted = aborted_tasks_[nexus];
    for (TaskTag tag : running->second) {
        aborted.insert(tag);
    }
    running_tasks_.erase(running);
}

void PersistentReservation::release_if_holder_leaving(
    const ITNexusId& leaving) {
    if (!reservation_.active) {
        return;
    }
    if (reservation_.all_registrants) {
        // All Registrants: the reservation survives until the last
        // registrant leaves (SPC-4 5.8.11.3).
        if (registrations_.empty()) {
            reservation_ = Reservation{};
        }
        return;
    }
    if (reservation_.holder == leaving) {
        reservation_ = Reservation{};
    }
}

// ---------------------------------------------------------------------------
// REGISTER / REGISTER AND IGNORE EXISTING KEY
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::do_register(
    const ITNexusId& nexus, const PrOutRequest& request,
    bool ignore_existing) {
    auto existing = registrations_.find(nexus);

    if (existing == registrations_.end()) {
        // An unregistered nexus may never supply SARK = 0.
        if (request.service_action_key == 0) {
            return PrStatus::ILLEGAL_REQUEST;
        }
        // Plain REGISTER additionally requires RK = 0 for a new nexus.
        if (!ignore_existing && request.reservation_key != 0) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        if (key_used_by_other(nexus, request.service_action_key)) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        Registration reg;
        reg.key = request.service_action_key;
        reg.all_tg_pt = request.all_tg_pt;
        registrations_.emplace(nexus, reg);
        bump_generation_locked();
        return PrStatus::SUCCESS;
    }

    if (request.service_action_key == 0) {
        // Unregistration: plain REGISTER must present the matching RK,
        // REGISTER AND IGNORE EXISTING KEY bypasses that check.
        if (!ignore_existing &&
            request.reservation_key != existing->second.key) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        registrations_.erase(existing);
        release_if_holder_leaving(nexus);
        bump_generation_locked();
        return PrStatus::SUCCESS;
    }

    // Key replacement.
    if (!ignore_existing &&
        request.reservation_key != existing->second.key) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    if (key_used_by_other(nexus, request.service_action_key)) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    existing->second.key = request.service_action_key;
    existing->second.all_tg_pt = request.all_tg_pt;
    bump_generation_locked();
    return PrStatus::SUCCESS;
}

// ---------------------------------------------------------------------------
// RESERVE
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::do_reserve(
    const ITNexusId& nexus, const PrOutRequest& request) {
    if (!is_supported_type(request.type)) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    if (registrations_.find(nexus) == registrations_.end()) {
        return PrStatus::RESERVATION_CONFLICT;
    }

    if (!reservation_.active) {
        reservation_.active = true;
        reservation_.type = request.type;
        reservation_.all_registrants =
            is_all_registrants_type(request.type);
        reservation_.holder = nexus;
        return PrStatus::SUCCESS;  // RESERVE never changes PRgeneration.
    }

    const bool request_ar = is_all_registrants_type(request.type);

    if (reservation_.all_registrants) {
        // A current All Registrants reservation may only be re-reserved with
        // an All Registrants type; single-holder requests conflict.
        if (!request_ar) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        reservation_.type = request.type;  // any registrant is a co-holder
        return PrStatus::SUCCESS;
    }

    // Existing single-holder reservation: only the holder may change it.
    if (reservation_.holder != nexus) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    reservation_.type = request.type;
    reservation_.all_registrants = request_ar;
    return PrStatus::SUCCESS;
}

// ---------------------------------------------------------------------------
// RELEASE
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::do_release(
    const ITNexusId& nexus, const PrOutRequest& request) {
    if (!is_supported_type(request.type)) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    if (registrations_.find(nexus) == registrations_.end()) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    if (!reservation_.active) {
        return PrStatus::SUCCESS;  // nothing to release; registrations kept
    }
    if (reservation_.type != request.type) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    if (reservation_.all_registrants) {
        // Every registrant is a co-holder and may release the reservation.
        reservation_ = Reservation{};
        return PrStatus::SUCCESS;
    }
    if (reservation_.holder != nexus) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    reservation_ = Reservation{};
    return PrStatus::SUCCESS;  // RELEASE never changes PRgeneration.
}

// ---------------------------------------------------------------------------
// CLEAR
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::do_clear(
    const ITNexusId& nexus, const PrOutRequest& /*request*/) {
    if (registrations_.find(nexus) == registrations_.end()) {
        return PrStatus::RESERVATION_CONFLICT;
    }
    registrations_.clear();
    reservation_ = Reservation{};
    bump_generation_locked();
    return PrStatus::SUCCESS;
}

// ---------------------------------------------------------------------------
// PREEMPT / PREEMPT AND ABORT
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::do_preempt(
    const ITNexusId& nexus, const PrOutRequest& request, bool abort) {
    if (!is_supported_type(request.type)) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    auto caller = registrations_.find(nexus);
    if (caller == registrations_.end()) {
        return PrStatus::RESERVATION_CONFLICT;
    }

    std::vector<ITNexusId> victims;

    if (request.service_action_key == 0) {
        // SARK = 0 is valid only against an All Registrants reservation and
        // removes every registrant except the preempting nexus.
        if (!reservation_.active || !reservation_.all_registrants) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        for (const auto& entry : registrations_) {
            if (entry.first != nexus) {
                victims.push_back(entry.first);
            }
        }
    } else {
        // A registrant cannot preempt its own reservation key.
        if (caller->second.key == request.service_action_key) {
            return PrStatus::RESERVATION_CONFLICT;
        }
        for (const auto& entry : registrations_) {
            if (entry.second.key == request.service_action_key) {
                victims.push_back(entry.first);
            }
        }
        if (victims.empty()) {
            return PrStatus::RESERVATION_CONFLICT;
        }
    }

    const bool holder_victim =
        reservation_.active && !reservation_.all_registrants &&
        std::find(victims.begin(), victims.end(), reservation_.holder) !=
            victims.end();

    for (const ITNexusId& victim : victims) {
        registrations_.erase(victim);
        if (abort) {
            abort_nexus_tasks(victim);
        }
    }

    // Atomic ownership transfer.  All Registrants reservations stay with the
    // surviving registrant set; a single-holder reservation is transferred
    // only when its holder was removed.
    if (holder_victim) {
        reservation_.holder = nexus;
        reservation_.type = request.type;
        reservation_.all_registrants =
            is_all_registrants_type(request.type);
    } else if (reservation_.active && reservation_.all_registrants &&
               registrations_.empty()) {
        reservation_ = Reservation{};
    }

    bump_generation_locked();
    return PrStatus::SUCCESS;
}

// ---------------------------------------------------------------------------
// PR-OUT dispatch
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::pr_out(
    const ITNexusId& nexus, const PrOutRequest& request) {
    std::lock_guard<std::mutex> guard(mutex_);
    switch (request.action) {
        case PrOutAction::REGISTER:
            return do_register(nexus, request, false);
        case PrOutAction::REGISTER_AND_IGNORE_EXISTING_KEY:
            return do_register(nexus, request, true);
        case PrOutAction::RESERVE:
            return do_reserve(nexus, request);
        case PrOutAction::RELEASE:
            return do_release(nexus, request);
        case PrOutAction::CLEAR:
            return do_clear(nexus, request);
        case PrOutAction::PREEMPT:
            return do_preempt(nexus, request, false);
        case PrOutAction::PREEMPT_AND_ABORT:
            return do_preempt(nexus, request, true);
        case PrOutAction::REGISTER_AND_MOVE:
            return PrStatus::ILLEGAL_REQUEST;
    }
    return PrStatus::ILLEGAL_REQUEST;
}

// ---------------------------------------------------------------------------
// PR-IN
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::read_keys(
    const ITNexusId& /*nexus*/, uint32_t* generation,
    std::vector<uint64_t>* keys) {
    if (generation == nullptr || keys == nullptr) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    std::lock_guard<std::mutex> guard(mutex_);
    *generation = generation_;
    keys->clear();
    keys->reserve(registrations_.size());
    for (const auto& entry : registrations_) {
        keys->push_back(entry.second.key);
    }
    return PrStatus::SUCCESS;
}

PrStatus PersistentReservation::read_reservation(
    const ITNexusId& /*nexus*/, uint32_t* generation,
    PrReservationInfo* info) {
    if (generation == nullptr || info == nullptr) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    std::lock_guard<std::mutex> guard(mutex_);
    *generation = generation_;
    info->reserved = reservation_.active;
    info->type = reservation_.type;
    info->holder_key = 0;
    if (reservation_.active && !reservation_.all_registrants) {
        auto holder = registrations_.find(reservation_.holder);
        if (holder != registrations_.end()) {
            info->holder_key = holder->second.key;
        }
    }
    return PrStatus::SUCCESS;
}

PrStatus PersistentReservation::read_full_status(
    const ITNexusId& /*nexus*/, uint32_t* generation,
    std::vector<PrFullStatusEntry>* entries) {
    if (generation == nullptr || entries == nullptr) {
        return PrStatus::ILLEGAL_REQUEST;
    }
    std::lock_guard<std::mutex> guard(mutex_);
    *generation = generation_;
    entries->clear();
    entries->reserve(registrations_.size());
    for (const auto& entry : registrations_) {
        PrFullStatusEntry descriptor;
        descriptor.reservation_key = entry.second.key;
        descriptor.nexus = entry.first;
        descriptor.all_tg_pt = entry.second.all_tg_pt;
        descriptor.reservation_holder =
            reservation_.active &&
            (reservation_.all_registrants ||
             reservation_.holder == entry.first);
        entries->push_back(descriptor);
    }
    return PrStatus::SUCCESS;
}

// ---------------------------------------------------------------------------
// Access matrix (SPC-4 Table 47)
// ---------------------------------------------------------------------------

PrStatus PersistentReservation::check_access(
    const ITNexusId& nexus, PrAccess access) const {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!reservation_.active) {
        return PrStatus::SUCCESS;
    }

    const bool registered =
        registrations_.find(nexus) != registrations_.end();

    if (reservation_.all_registrants) {
        // 7h/8h: every registrant is a co-holder; an unregistered nexus is
        // denied both reads and writes.
        return registered ? PrStatus::SUCCESS
                          : PrStatus::RESERVATION_CONFLICT;
    }

    const bool holder = reservation_.holder == nexus;
    switch (reservation_.type) {
        case PrType::WRITE_EXCLUSIVE:  // 1h
            if (holder) {
                return PrStatus::SUCCESS;
            }
            // Other registrants and unregistered nexuses may read.
            return access == PrAccess::READ
                       ? PrStatus::SUCCESS
                       : PrStatus::RESERVATION_CONFLICT;

        case PrType::EXCLUSIVE_ACCESS:  // 3h
            return holder ? PrStatus::SUCCESS
                          : PrStatus::RESERVATION_CONFLICT;

        case PrType::WRITE_EXCLUSIVE_REG_ONLY:  // 5h
            if (holder || registered) {
                return PrStatus::SUCCESS;
            }
            return access == PrAccess::READ
                       ? PrStatus::SUCCESS
                       : PrStatus::RESERVATION_CONFLICT;

        case PrType::EXCLUSIVE_ACCESS_REG_ONLY:  // 6h
            if (holder || registered) {
                return PrStatus::SUCCESS;
            }
            return PrStatus::RESERVATION_CONFLICT;

        case PrType::WRITE_EXCLUSIVE_ALL_REG:
        case PrType::EXCLUSIVE_ACCESS_ALL_REG:
            // Handled above; unreachable here.
            return PrStatus::RESERVATION_CONFLICT;
    }
    return PrStatus::RESERVATION_CONFLICT;
}

// ---------------------------------------------------------------------------
// In-flight task bookkeeping
// ---------------------------------------------------------------------------

void PersistentReservation::task_begin(
    const ITNexusId& nexus, TaskTag tag) {
    std::lock_guard<std::mutex> guard(mutex_);
    running_tasks_[nexus].insert(tag);
}

void PersistentReservation::task_end(
    const ITNexusId& nexus, TaskTag tag) {
    std::lock_guard<std::mutex> guard(mutex_);
    auto running = running_tasks_.find(nexus);
    if (running != running_tasks_.end()) {
        running->second.erase(tag);
        if (running->second.empty()) {
            running_tasks_.erase(running);
        }
    }
    auto aborted = aborted_tasks_.find(nexus);
    if (aborted != aborted_tasks_.end()) {
        aborted->second.erase(tag);
        if (aborted->second.empty()) {
            aborted_tasks_.erase(aborted);
        }
    }
}

bool PersistentReservation::task_aborted(
    const ITNexusId& nexus, TaskTag tag) const {
    std::lock_guard<std::mutex> guard(mutex_);
    auto aborted = aborted_tasks_.find(nexus);
    return aborted != aborted_tasks_.end() &&
           aborted->second.find(tag) != aborted->second.end();
}

std::vector<TaskTag> PersistentReservation::take_aborted_tasks() {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<TaskTag> result;
    for (auto& entry : aborted_tasks_) {
        for (TaskTag tag : entry.second) {
            result.push_back(tag);
        }
    }
    aborted_tasks_.clear();
    return result;
}

// ---------------------------------------------------------------------------
// Introspection
// ---------------------------------------------------------------------------

uint32_t PersistentReservation::generation() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return generation_;
}

bool PersistentReservation::is_registered(const ITNexusId& nexus) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return registrations_.find(nexus) != registrations_.end();
}

uint64_t PersistentReservation::registered_key(
    const ITNexusId& nexus) const {
    std::lock_guard<std::mutex> guard(mutex_);
    auto entry = registrations_.find(nexus);
    return entry == registrations_.end() ? 0 : entry->second.key;
}

bool PersistentReservation::has_reservation() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return reservation_.active;
}

PrReservationInfo PersistentReservation::reservation() const {
    std::lock_guard<std::mutex> guard(mutex_);
    PrReservationInfo info;
    info.reserved = reservation_.active;
    info.type = reservation_.type;
    info.holder_key = 0;
    if (reservation_.active && !reservation_.all_registrants) {
        auto holder = registrations_.find(reservation_.holder);
        if (holder != registrations_.end()) {
            info.holder_key = holder->second.key;
        }
    }
    return info;
}

size_t PersistentReservation::registrant_count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return registrations_.size();
}

void PersistentReservation::reset() {
    std::lock_guard<std::mutex> guard(mutex_);
    registrations_.clear();
    reservation_ = Reservation{};
    generation_ = 0;
    running_tasks_.clear();
    aborted_tasks_.clear();
}

}  // namespace scsi_pr
