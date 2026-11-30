#ifndef SPC4_PERSISTENT_RESERVATIONS_HPP
#define SPC4_PERSISTENT_RESERVATIONS_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace spc4 {

using ReservationKey = std::uint64_t;

struct ITNexus {
    std::uint64_t initiator_port = 0;
    std::uint64_t target_port = 0;

    constexpr ITNexus() noexcept = default;
    constexpr ITNexus(std::uint64_t initiator, std::uint64_t target = 0) noexcept
        : initiator_port(initiator), target_port(target) {}

    friend constexpr bool operator==(const ITNexus& lhs, const ITNexus& rhs) noexcept {
        return lhs.initiator_port == rhs.initiator_port &&
               lhs.target_port == rhs.target_port;
    }

    friend constexpr bool operator!=(const ITNexus& lhs, const ITNexus& rhs) noexcept {
        return !(lhs == rhs);
    }

    friend constexpr bool operator<(const ITNexus& lhs, const ITNexus& rhs) noexcept {
        return lhs.initiator_port < rhs.initiator_port ||
               (lhs.initiator_port == rhs.initiator_port &&
                lhs.target_port < rhs.target_port);
    }
};

inline constexpr ITNexus make_nexus(std::uint64_t initiator,
                                    std::uint64_t target = 0) noexcept {
    return ITNexus(initiator, target);
}

enum class ReservationType : std::uint8_t {
    None = 0x00,
    WriteExclusive = 0x01,
    WE = 0x01,
    ExclusiveAccess = 0x03,
    EA = 0x03,
    WriteExclusiveRegistrantsOnly = 0x05,
    WE_RO = 0x05,
    ExclusiveAccessRegistrantsOnly = 0x06,
    EA_RO = 0x06,
    WriteExclusiveAllRegistrants = 0x07,
    WE_AR = 0x07,
    ExclusiveAccessAllRegistrants = 0x08,
    EA_AR = 0x08,
};

inline constexpr bool is_valid_reservation_type(ReservationType type) noexcept {
    switch (type) {
    case ReservationType::WriteExclusive:
    case ReservationType::ExclusiveAccess:
    case ReservationType::WriteExclusiveRegistrantsOnly:
    case ReservationType::ExclusiveAccessRegistrantsOnly:
    case ReservationType::WriteExclusiveAllRegistrants:
    case ReservationType::ExclusiveAccessAllRegistrants:
        return true;
    case ReservationType::None:
        return false;
    }
    return false;
}

inline constexpr bool is_all_registrants_type(ReservationType type) noexcept {
    return type == ReservationType::WriteExclusiveAllRegistrants ||
           type == ReservationType::ExclusiveAccessAllRegistrants;
}

inline constexpr bool is_registrants_only_type(ReservationType type) noexcept {
    return type == ReservationType::WriteExclusiveRegistrantsOnly ||
           type == ReservationType::ExclusiveAccessRegistrantsOnly;
}

inline constexpr bool is_write_exclusive_type(ReservationType type) noexcept {
    return type == ReservationType::WriteExclusive ||
           type == ReservationType::WriteExclusiveRegistrantsOnly ||
           type == ReservationType::WriteExclusiveAllRegistrants;
}

inline const char* reservation_type_name(ReservationType type) noexcept {
    switch (type) {
    case ReservationType::None:
        return "None";
    case ReservationType::WriteExclusive:
        return "Write Exclusive";
    case ReservationType::ExclusiveAccess:
        return "Exclusive Access";
    case ReservationType::WriteExclusiveRegistrantsOnly:
        return "Write Exclusive - Registrants Only";
    case ReservationType::ExclusiveAccessRegistrantsOnly:
        return "Exclusive Access - Registrants Only";
    case ReservationType::WriteExclusiveAllRegistrants:
        return "Write Exclusive - All Registrants";
    case ReservationType::ExclusiveAccessAllRegistrants:
        return "Exclusive Access - All Registrants";
    }
    return "Unknown";
}

enum class ServiceAction : std::uint8_t {
    Register = 0x00,
    REGISTER = 0x00,
    Reserve = 0x01,
    RESERVE = 0x01,
    Release = 0x02,
    RELEASE = 0x02,
    Clear = 0x03,
    CLEAR = 0x03,
    Preempt = 0x04,
    PREEMPT = 0x04,
    PreemptAndAbort = 0x05,
    PREEMPT_AND_ABORT = 0x05,
    RegisterAndIgnoreExistingKey = 0x06,
    REGISTER_AND_IGNORE_EXISTING_KEY = 0x06,
    RegisterIgnore = 0x06,
    PreemptAbort = 0x05,
};

enum class CommandClass : std::uint8_t {
    Read,
    READ = Read,
    Write,
    WRITE = Write,
    Unmap,
    UNMAP = Unmap,
    TestUnitReady,
    TEST_UNIT_READY = TestUnitReady,
    Inquiry,
    INQUIRY = Inquiry,
};

enum class Status : std::uint8_t {
    Good = 0x00,
    GOOD = 0x00,
    CheckCondition = 0x02,
    CHECK_CONDITION = 0x02,
    ReservationConflict = 0x18,
    RESERVATION_CONFLICT = 0x18,
};

enum class UnitAttention : std::uint16_t {
    ReservationsPreempted = 0x2A04,
    ReservationsReleased = 0x2A05,
};

struct PrOutRequest {
    ITNexus nexus;
    ServiceAction action = ServiceAction::Register;
    ReservationKey reservation_key = 0;
    ReservationKey service_action_reservation_key = 0;
    ReservationType type = ReservationType::None;
    bool aptpl = false;
};

struct PrOutResult {
    Status status = Status::Good;
    std::uint32_t generation = 0;
    bool generation_incremented = false;
    bool aborted_tasks = false;

    constexpr bool ok() const noexcept { return status == Status::Good; }
};

struct RegistrationInfo {
    ITNexus nexus;
    ReservationKey key = 0;
    bool aptpl = false;
};

struct ReservationView {
    bool active = false;
    ReservationType type = ReservationType::None;
    bool all_registrants = false;
    std::optional<ITNexus> holder_nexus;
    ReservationKey holder_key = 0;
};

struct UnitAttentionEvent {
    ITNexus nexus;
    UnitAttention code = UnitAttention::ReservationsPreempted;
};

struct ReservationReport {
    std::uint32_t generation = 0;
    bool aptpl = false;
    std::vector<RegistrationInfo> registrations;
    ReservationView reservation;
};

class PersistentReservations {
public:
    PersistentReservations() noexcept = default;

    explicit PersistentReservations(bool activate_aptpl) noexcept : aptpl_(activate_aptpl) {}

    PrOutResult process(const PrOutRequest& request) {
        switch (request.action) {
        case ServiceAction::Register:
            return process_register(request, false);
        case ServiceAction::RegisterAndIgnoreExistingKey:
            return process_register(request, true);
        case ServiceAction::Reserve:
            return process_reserve(request);
        case ServiceAction::Release:
            return process_release(request);
        case ServiceAction::Clear:
            return process_clear(request);
        case ServiceAction::Preempt:
            return process_preempt(request, false);
        case ServiceAction::PreemptAndAbort:
            return process_preempt(request, true);
        }
        return result(Status::CheckCondition);
    }

    PrOutResult register_nexus(const ITNexus& nexus, ReservationKey new_key,
                               bool ignore_existing_key = false,
                               bool aptpl = false) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ignore_existing_key
                             ? ServiceAction::RegisterAndIgnoreExistingKey
                             : ServiceAction::Register;
        request.reservation_key = 0;
        request.service_action_reservation_key = new_key;
        request.aptpl = aptpl;
        return process(request);
    }

    PrOutResult register_nexus(const ITNexus& nexus, ReservationKey current_key,
                               ReservationKey new_key, bool ignore_existing_key = false,
                               bool aptpl = false) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ignore_existing_key
                             ? ServiceAction::RegisterAndIgnoreExistingKey
                             : ServiceAction::Register;
        request.reservation_key = current_key;
        request.service_action_reservation_key = new_key;
        request.aptpl = aptpl;
        return process(request);
    }

    PrOutResult register_key(const ITNexus& nexus, ReservationKey new_key,
                             bool ignore_existing_key = false,
                             bool aptpl = false) {
        return register_nexus(nexus, new_key, ignore_existing_key, aptpl);
    }

    PrOutResult register_key(const ITNexus& nexus, ReservationKey current_key,
                             ReservationKey new_key,
                             bool ignore_existing_key = false, bool aptpl = false) {
        return register_nexus(nexus, current_key, new_key, ignore_existing_key, aptpl);
    }

    PrOutResult unregister_nexus(const ITNexus& nexus, ReservationKey current_key,
                                 bool ignore_existing_key = false) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ignore_existing_key
                             ? ServiceAction::RegisterAndIgnoreExistingKey
                             : ServiceAction::Register;
        request.reservation_key = current_key;
        request.service_action_reservation_key = 0;
        return process(request);
    }

    PrOutResult reserve(const ITNexus& nexus, ReservationKey key, ReservationType type) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ServiceAction::Reserve;
        request.reservation_key = key;
        request.type = type;
        return process(request);
    }

    PrOutResult release(const ITNexus& nexus, ReservationKey key) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ServiceAction::Release;
        request.reservation_key = key;
        return process(request);
    }

    PrOutResult clear(const ITNexus& nexus, ReservationKey key = 0) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ServiceAction::Clear;
        request.reservation_key = key;
        return process(request);
    }

    PrOutResult preempt(const ITNexus& nexus, ReservationKey key,
                        ReservationKey target_key, ReservationType type = ReservationType::None) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ServiceAction::Preempt;
        request.reservation_key = key;
        request.service_action_reservation_key = target_key;
        request.type = type;
        return process(request);
    }

    PrOutResult preempt_and_abort(const ITNexus& nexus, ReservationKey key,
                                  ReservationKey target_key,
                                  ReservationType type = ReservationType::None) {
        PrOutRequest request;
        request.nexus = nexus;
        request.action = ServiceAction::PreemptAndAbort;
        request.reservation_key = key;
        request.service_action_reservation_key = target_key;
        request.type = type;
        return process(request);
    }

    Status check_access(const ITNexus& nexus, CommandClass command) const {
        if (!reservation_.has_value()) {
            return Status::Good;
        }

        const auto registration = registrations_.find(nexus);
        const bool registered = registration != registrations_.end();
        const ReservationType type = reservation_->type;

        if (command == CommandClass::TestUnitReady || command == CommandClass::Inquiry) {
            return Status::Good;
        }

        switch (type) {
        case ReservationType::WriteExclusive:
            if (reservation_->holder_nexus == nexus) {
                return Status::Good;
            }
            return command == CommandClass::Read ? Status::Good
                                                 : Status::ReservationConflict;
        case ReservationType::ExclusiveAccess:
            return reservation_->holder_nexus == nexus ? Status::Good
                                                       : Status::ReservationConflict;
        case ReservationType::WriteExclusiveRegistrantsOnly:
            if (registered) {
                return Status::Good;
            }
            return command == CommandClass::Read ? Status::Good
                                                 : Status::ReservationConflict;
        case ReservationType::ExclusiveAccessRegistrantsOnly:
            return registered ? Status::Good : Status::ReservationConflict;
        case ReservationType::WriteExclusiveAllRegistrants:
            if (registered) {
                return Status::Good;
            }
            return command == CommandClass::Read ? Status::Good
                                                 : Status::ReservationConflict;
        case ReservationType::ExclusiveAccessAllRegistrants:
            return registered ? Status::Good : Status::ReservationConflict;
        case ReservationType::None:
            return Status::Good;
        }
        return Status::ReservationConflict;
    }

    Status check_io(const ITNexus& nexus, CommandClass command) const {
        return check_access(nexus, command);
    }

    Status check_command(const ITNexus& nexus, CommandClass command) const {
        return check_access(nexus, command);
    }

    bool is_registered(const ITNexus& nexus) const {
        return registrations_.find(nexus) != registrations_.end();
    }

    std::optional<ReservationKey> registered_key(const ITNexus& nexus) const {
        const auto registration = registrations_.find(nexus);
        if (registration == registrations_.end()) {
            return std::nullopt;
        }
        return registration->second.key;
    }

    std::size_t registration_count() const noexcept { return registrations_.size(); }

    std::vector<RegistrationInfo> registrations() const {
        std::vector<RegistrationInfo> result;
        result.reserve(registrations_.size());
        for (const auto& entry : registrations_) {
            result.push_back(RegistrationInfo{entry.first, entry.second.key,
                                              entry.second.aptpl});
        }
        return result;
    }

    std::optional<ReservationView> reservation() const {
        if (!reservation_.has_value()) {
            return std::nullopt;
        }

        ReservationView view;
        view.active = true;
        view.type = reservation_->type;
        view.all_registrants = reservation_->all_registrants;
        view.holder_nexus = reservation_->holder_nexus;
        if (view.holder_nexus.has_value()) {
            const auto registration = registrations_.find(*view.holder_nexus);
            if (registration != registrations_.end()) {
                view.holder_key = registration->second.key;
            }
        }
        return view;
    }

    bool has_reservation() const noexcept { return reservation_.has_value(); }

    ReservationType reservation_type() const noexcept {
        return reservation_.has_value() ? reservation_->type : ReservationType::None;
    }

    bool all_registrants() const noexcept {
        return reservation_.has_value() && reservation_->all_registrants;
    }

    std::optional<ITNexus> holder_nexus() const noexcept {
        if (!reservation_.has_value() || reservation_->all_registrants) {
            return std::nullopt;
        }
        return reservation_->holder_nexus;
    }

    bool is_reservation_holder(const ITNexus& nexus) const {
        if (!reservation_.has_value()) {
            return false;
        }
        if (reservation_->all_registrants) {
            return is_registered(nexus);
        }
        return reservation_->holder_nexus == nexus;
    }

    std::uint32_t generation() const noexcept { return generation_; }
    std::uint32_t pr_generation() const noexcept { return generation_; }

    bool aptpl() const noexcept { return aptpl_; }

    void set_aptpl(bool value) noexcept { aptpl_ = value; }

    ReservationReport report() const {
        ReservationReport result;
        result.generation = generation_;
        result.aptpl = aptpl_;
        result.registrations = registrations();
        result.reservation = reservation().value_or(ReservationView{});
        return result;
    }

    bool has_unit_attention(const ITNexus& nexus) const {
        const auto attention = unit_attentions_.find(nexus);
        return attention != unit_attentions_.end() && !attention->second.empty();
    }

    std::optional<UnitAttention> next_unit_attention(const ITNexus& nexus) const {
        const auto attention = unit_attentions_.find(nexus);
        if (attention == unit_attentions_.end() || attention->second.empty()) {
            return std::nullopt;
        }
        return attention->second.front();
    }

    std::optional<UnitAttention> take_unit_attention(const ITNexus& nexus) {
        auto attention = unit_attentions_.find(nexus);
        if (attention == unit_attentions_.end() || attention->second.empty()) {
            return std::nullopt;
        }

        UnitAttention code = attention->second.front();
        attention->second.pop_front();
        if (attention->second.empty()) {
            unit_attentions_.erase(attention);
        }
        return code;
    }

    std::vector<UnitAttentionEvent> pending_unit_attentions() const {
        std::vector<UnitAttentionEvent> result;
        for (const auto& entry : unit_attentions_) {
            for (UnitAttention code : entry.second) {
                result.push_back(UnitAttentionEvent{entry.first, code});
            }
        }
        return result;
    }

    std::vector<UnitAttentionEvent> drain_unit_attentions() {
        std::vector<UnitAttentionEvent> result = pending_unit_attentions();
        unit_attentions_.clear();
        return result;
    }

    void clear_unit_attentions() noexcept { unit_attentions_.clear(); }

    // Opaque, versioned persistent-reservation snapshot. It contains the full
    // registration table, the reservation holder marker and PRgeneration.
    std::string snapshot() const {
        std::string output;
        output.reserve(8U + 1U + 4U + 4U +
                       registrations_.size() * 25U + 4U + 16U + 4U);
        output.append(kSnapshotMagic, sizeof(kSnapshotMagic) - 1U);
        append_u8(output, aptpl_ ? 0x01U : 0x00U);
        append_u32(output, generation_);
        append_u32(output, static_cast<std::uint32_t>(registrations_.size()));
        for (const auto& entry : registrations_) {
            append_u64(output, entry.first.initiator_port);
            append_u64(output, entry.first.target_port);
            append_u64(output, entry.second.key);
            append_u8(output, entry.second.aptpl ? 0x01U : 0x00U);
        }

        append_u8(output, reservation_.has_value() ? 0x01U : 0x00U);
        append_u8(output, reservation_.has_value()
                             ? static_cast<std::uint8_t>(reservation_->type)
                             : static_cast<std::uint8_t>(ReservationType::None));
        append_u8(output, reservation_.has_value() && reservation_->all_registrants
                             ? 0x01U
                             : 0x00U);
        append_u8(output, reservation_.has_value() && reservation_->holder_nexus.has_value()
                             ? 0x01U
                             : 0x00U);
        if (reservation_.has_value() && reservation_->holder_nexus.has_value()) {
            append_u64(output, reservation_->holder_nexus->initiator_port);
            append_u64(output, reservation_->holder_nexus->target_port);
        }
        append_u32(output, kSnapshotTrailer);
        return output;
    }

    std::string serialize() const { return snapshot(); }

    std::string save_snapshot() const { return snapshot(); }

    static std::optional<PersistentReservations> try_from_snapshot(std::string_view data) {
        SnapshotReader reader(data);
        std::string magic;
        if (!reader.read_string(sizeof(kSnapshotMagic) - 1U, magic) ||
            magic != kSnapshotMagic) {
            return std::nullopt;
        }

        std::uint8_t flags = 0;
        std::uint32_t persisted_generation = 0;
        std::uint32_t registration_count = 0;
        if (!reader.read_u8(flags) || !reader.read_u32(persisted_generation) ||
            !reader.read_u32(registration_count) || registration_count > kMaxRegistrations) {
            return std::nullopt;
        }

        std::map<ITNexus, Registration> parsed_registrations;
        for (std::uint32_t index = 0; index < registration_count; ++index) {
            std::uint64_t initiator = 0;
            std::uint64_t target = 0;
            std::uint64_t key = 0;
            std::uint8_t registration_flags = 0;
            if (!reader.read_u64(initiator) || !reader.read_u64(target) ||
                !reader.read_u64(key) || !reader.read_u8(registration_flags)) {
                return std::nullopt;
            }

            const ITNexus nexus(initiator, target);
            const bool inserted =
                parsed_registrations
                    .emplace(nexus, Registration{key, (registration_flags & 0x01U) != 0U})
                    .second;
            if (!inserted) {
                return std::nullopt;
            }
        }

        std::uint8_t active = 0;
        std::uint8_t type_code = 0;
        std::uint8_t all_registrants = 0;
        std::uint8_t has_holder = 0;
        if (!reader.read_u8(active) || !reader.read_u8(type_code) ||
            !reader.read_u8(all_registrants) || !reader.read_u8(has_holder)) {
            return std::nullopt;
        }

        std::optional<InternalReservation> parsed_reservation;
        if ((active & 0x01U) != 0U) {
            const ReservationType type = static_cast<ReservationType>(type_code);
            if (!is_valid_reservation_type(type)) {
                return std::nullopt;
            }

            InternalReservation reservation;
            reservation.type = type;
            reservation.all_registrants = (all_registrants & 0x01U) != 0U;
            if (reservation.all_registrants != is_all_registrants_type(type)) {
                return std::nullopt;
            }

            if ((has_holder & 0x01U) != 0U) {
                std::uint64_t initiator = 0;
                std::uint64_t target = 0;
                if (!reader.read_u64(initiator) || !reader.read_u64(target)) {
                    return std::nullopt;
                }
                reservation.holder_nexus = ITNexus(initiator, target);
            }

            if (reservation.all_registrants) {
                if (reservation.holder_nexus.has_value()) {
                    return std::nullopt;
                }
            } else {
                if (!reservation.holder_nexus.has_value() ||
                    parsed_registrations.find(*reservation.holder_nexus) ==
                        parsed_registrations.end()) {
                    return std::nullopt;
                }
            }
            parsed_reservation = reservation;
        } else if ((all_registrants & 0x01U) != 0U || (has_holder & 0x01U) != 0U) {
            return std::nullopt;
        }

        std::uint32_t trailer = 0;
        if (!reader.read_u32(trailer) || trailer != kSnapshotTrailer || !reader.at_end()) {
            return std::nullopt;
        }

        PersistentReservations restored;
        restored.aptpl_ = (flags & 0x01U) != 0U;
        if (!restored.aptpl_) {
            return restored;
        }

        restored.registrations_ = std::move(parsed_registrations);
        if (parsed_reservation.has_value()) {
            if (parsed_reservation->all_registrants && restored.registrations_.empty()) {
                return std::nullopt;
            }
            restored.reservation_ = parsed_reservation;
        }
        restored.generation_ = persisted_generation;
        return restored;
    }

    static PersistentReservations from_snapshot(std::string_view data) {
        std::optional<PersistentReservations> restored = try_from_snapshot(data);
        if (!restored.has_value()) {
            throw std::invalid_argument("invalid persistent reservation snapshot");
        }
        return std::move(*restored);
    }

    static PersistentReservations deserialize(std::string_view data) {
        return from_snapshot(data);
    }

    static PersistentReservations restore(std::string_view data) {
        return from_snapshot(data);
    }

    // Simulates a power cycle by loading the snapshot. An APTPL=0 snapshot
    // intentionally restarts with an empty registration and reservation state.
    bool load_snapshot(std::string_view data) {
        std::optional<PersistentReservations> restored = try_from_snapshot(data);
        if (!restored.has_value()) {
            return false;
        }
        *this = std::move(*restored);
        return true;
    }

    bool restore_snapshot(std::string_view data) { return load_snapshot(data); }

    PersistentReservations power_cycle(std::string_view saved_snapshot) const {
        return from_snapshot(saved_snapshot);
    }

    PersistentReservations power_cycle() const { return from_snapshot(snapshot()); }

    PersistentReservations after_power_loss() const {
        return from_snapshot(snapshot());
    }

private:
    struct Registration {
        ReservationKey key = 0;
        bool aptpl = false;
    };

    struct InternalReservation {
        ReservationType type = ReservationType::None;
        bool all_registrants = false;
        std::optional<ITNexus> holder_nexus;
    };

    class SnapshotReader {
    public:
        explicit SnapshotReader(std::string_view input) noexcept : input_(input) {}

        bool read_u8(std::uint8_t& value) noexcept {
            if (position_ >= input_.size()) {
                return false;
            }
            value = static_cast<std::uint8_t>(input_[position_]);
            ++position_;
            return true;
        }

        bool read_u32(std::uint32_t& value) noexcept {
            if (input_.size() - position_ < 4U) {
                return false;
            }
            std::uint32_t parsed = 0;
            for (unsigned int shift = 0; shift < 32U; shift += 8U) {
                parsed |= static_cast<std::uint32_t>(static_cast<unsigned char>(
                              input_[position_]))
                          << shift;
                ++position_;
            }
            value = parsed;
            return true;
        }

        bool read_u64(std::uint64_t& value) noexcept {
            if (input_.size() - position_ < 8U) {
                return false;
            }
            std::uint64_t parsed = 0;
            for (unsigned int shift = 0; shift < 64U; shift += 8U) {
                parsed |= static_cast<std::uint64_t>(static_cast<unsigned char>(
                              input_[position_]))
                          << shift;
                ++position_;
            }
            value = parsed;
            return true;
        }

        bool read_string(std::size_t length, std::string& value) {
            if (input_.size() - position_ < length) {
                return false;
            }
            value.assign(input_.substr(position_, length));
            position_ += length;
            return true;
        }

        bool at_end() const noexcept { return position_ == input_.size(); }

    private:
        std::string_view input_;
        std::size_t position_ = 0;
    };

    static constexpr char kSnapshotMagic[] = "SPC4PR01";
    static constexpr std::uint32_t kSnapshotTrailer = 0xC35A5A3CU;
    static constexpr std::uint32_t kMaxRegistrations = 1000000U;

    static void append_u8(std::string& output, std::uint8_t value) {
        output.push_back(static_cast<char>(value));
    }

    static void append_u32(std::string& output, std::uint32_t value) {
        for (unsigned int shift = 0; shift < 32U; shift += 8U) {
            output.push_back(static_cast<char>((value >> shift) & 0xFFU));
        }
    }

    static void append_u64(std::string& output, std::uint64_t value) {
        for (unsigned int shift = 0; shift < 64U; shift += 8U) {
            output.push_back(static_cast<char>((value >> shift) & 0xFFU));
        }
    }

    PrOutResult result(Status status, bool generation_incremented = false,
                       bool aborted_tasks = false) const {
        return PrOutResult{status, generation_, generation_incremented, aborted_tasks};
    }

    void increment_generation() noexcept {
        generation_ = static_cast<std::uint32_t>(generation_ + 1U);
    }

    void queue_unit_attention(const ITNexus& nexus, UnitAttention code) {
        unit_attentions_[nexus].push_back(code);
    }

    bool verify_registration(const ITNexus& nexus, ReservationKey key) const {
        const auto registration = registrations_.find(nexus);
        return registration != registrations_.end() && registration->second.key == key;
    }

    PrOutResult process_register(const PrOutRequest& request, bool ignore_existing_key) {
        const ITNexus& nexus = request.nexus;
        const ReservationKey new_key = request.service_action_reservation_key;
        auto registration = registrations_.find(nexus);

        if (registration == registrations_.end()) {
            if (!ignore_existing_key && request.reservation_key != 0) {
                return result(Status::ReservationConflict);
            }
            if (new_key == 0) {
                aptpl_ = request.aptpl;
                return result(Status::Good);
            }

            registrations_.emplace(nexus, Registration{new_key, request.aptpl});
            aptpl_ = request.aptpl;
            increment_generation();
            return result(Status::Good, true);
        }

        if (!ignore_existing_key && request.reservation_key != registration->second.key) {
            return result(Status::ReservationConflict);
        }

        if (new_key == 0) {
            unregister_registration(nexus);
            aptpl_ = request.aptpl;
            return result(Status::Good, true);
        }

        if (new_key == registration->second.key) {
            registration->second.aptpl = request.aptpl;
            aptpl_ = request.aptpl;
            return result(Status::Good);
        }

        registration->second.key = new_key;
        registration->second.aptpl = request.aptpl;
        aptpl_ = request.aptpl;
        increment_generation();
        return result(Status::Good, true);
    }

    void unregister_registration(const ITNexus& nexus) {
        auto registration = registrations_.find(nexus);
        if (registration == registrations_.end()) {
            return;
        }

        registrations_.erase(registration);
        increment_generation();

        if (!reservation_.has_value()) {
            return;
        }

        if (reservation_->all_registrants) {
            if (registrations_.empty()) {
                reservation_.reset();
            }
            return;
        }

        if (reservation_->holder_nexus == nexus) {
            const ReservationType released_type = reservation_->type;
            reservation_.reset();
            if (is_registrants_only_type(released_type)) {
                for (const auto& remaining : registrations_) {
                    queue_unit_attention(remaining.first,
                                         UnitAttention::ReservationsReleased);
                }
            }
        }
    }

    PrOutResult process_reserve(const PrOutRequest& request) {
        if (!is_valid_reservation_type(request.type)) {
            return result(Status::CheckCondition);
        }
        if (!verify_registration(request.nexus, request.reservation_key)) {
            return result(Status::ReservationConflict);
        }

        if (!reservation_.has_value()) {
            InternalReservation reservation;
            reservation.type = request.type;
            reservation.all_registrants = is_all_registrants_type(request.type);
            if (!reservation.all_registrants) {
                reservation.holder_nexus = request.nexus;
            }
            reservation_ = reservation;
            return result(Status::Good);
        }

        const bool requester_is_holder =
            reservation_->all_registrants || reservation_->holder_nexus == request.nexus;
        if (!requester_is_holder || reservation_->type != request.type) {
            return result(Status::ReservationConflict);
        }
        return result(Status::Good);
    }

    PrOutResult process_release(const PrOutRequest& request) {
        if (!verify_registration(request.nexus, request.reservation_key)) {
            return result(Status::ReservationConflict);
        }
        if (!reservation_.has_value()) {
            return result(Status::Good);
        }

        const bool requester_is_holder =
            reservation_->all_registrants || reservation_->holder_nexus == request.nexus;
        if (!requester_is_holder) {
            return result(Status::Good);
        }

        const ReservationType released_type = reservation_->type;
        const bool release_attention =
            is_registrants_only_type(released_type) ||
            is_all_registrants_type(released_type);
        reservation_.reset();
        if (release_attention) {
            for (const auto& registration : registrations_) {
                if (registration.first != request.nexus) {
                    queue_unit_attention(registration.first,
                                         UnitAttention::ReservationsReleased);
                }
            }
        }
        return result(Status::Good);
    }

    PrOutResult process_clear(const PrOutRequest& request) {
        if (reservation_.has_value()) {
            if (!verify_registration(request.nexus, request.reservation_key)) {
                return result(Status::ReservationConflict);
            }
        } else if (is_registered(request.nexus)) {
            if (!verify_registration(request.nexus, request.reservation_key)) {
                return result(Status::ReservationConflict);
            }
        } else if (request.reservation_key != 0) {
            return result(Status::ReservationConflict);
        }

        const bool registrations_changed = !registrations_.empty();
        for (const auto& registration : registrations_) {
            if (registration.first != request.nexus) {
                queue_unit_attention(registration.first,
                                     UnitAttention::ReservationsPreempted);
            }
        }
        registrations_.clear();
        reservation_.reset();
        if (registrations_changed) {
            increment_generation();
        }
        return result(Status::Good, registrations_changed);
    }

    PrOutResult process_preempt(const PrOutRequest& request, bool abort_tasks) {
        if (!verify_registration(request.nexus, request.reservation_key)) {
            return result(Status::ReservationConflict);
        }
        if (request.type != ReservationType::None &&
            !is_valid_reservation_type(request.type)) {
            return result(Status::CheckCondition);
        }

        const ReservationKey target_key = request.service_action_reservation_key;
        const bool all_registrants_reservation =
            reservation_.has_value() && reservation_->all_registrants;
        std::vector<ITNexus> removed;
        removed.reserve(registrations_.size());

        if (target_key == 0) {
            if (!all_registrants_reservation) {
                return result(Status::ReservationConflict);
            }
            for (const auto& registration : registrations_) {
                if (registration.first != request.nexus) {
                    removed.push_back(registration.first);
                }
            }
        } else {
            for (const auto& registration : registrations_) {
                if (registration.second.key == target_key) {
                    removed.push_back(registration.first);
                }
            }
            if (removed.empty()) {
                return result(Status::ReservationConflict);
            }
        }

        const bool holder_was_target =
            reservation_.has_value() && !all_registrants_reservation &&
            reservation_->holder_nexus.has_value() &&
            std::find(removed.begin(), removed.end(), *reservation_->holder_nexus) !=
                removed.end();
        const bool requester_was_removed =
            std::find(removed.begin(), removed.end(), request.nexus) != removed.end();

        for (const ITNexus& nexus : removed) {
            registrations_.erase(nexus);
            if (nexus != request.nexus) {
                queue_unit_attention(nexus, UnitAttention::ReservationsPreempted);
            }
        }
        if (!removed.empty()) {
            increment_generation();
        }

        if (reservation_.has_value()) {
            if (reservation_->all_registrants) {
                if (registrations_.empty()) {
                    reservation_.reset();
                }
            } else if (holder_was_target) {
                if (requester_was_removed || registrations_.find(request.nexus) ==
                                                 registrations_.end()) {
                    reservation_.reset();
                } else {
                    reservation_->holder_nexus = request.nexus;
                    if (request.type != ReservationType::None) {
                        reservation_->type = request.type;
                        reservation_->all_registrants =
                            is_all_registrants_type(request.type);
                        if (reservation_->all_registrants) {
                            reservation_->holder_nexus.reset();
                            if (registrations_.empty()) {
                                reservation_.reset();
                            }
                        }
                    }
                }
            }
        }

        return result(Status::Good, !removed.empty(), abort_tasks && !removed.empty());
    }

    std::map<ITNexus, Registration> registrations_;
    std::optional<InternalReservation> reservation_;
    std::uint32_t generation_ = 0;
    bool aptpl_ = false;
    std::map<ITNexus, std::deque<UnitAttention>> unit_attentions_;
};

using PersistentReservationManager = PersistentReservations;
using PRManager = PersistentReservations;
using ReservationManager = PersistentReservations;

namespace persistent_reservations {
using spc4::CommandClass;
using spc4::ITNexus;
using spc4::PersistentReservations;
using spc4::PrOutRequest;
using spc4::PrOutResult;
using spc4::RegistrationInfo;
using spc4::ReservationKey;
using spc4::ReservationReport;
using spc4::ReservationType;
using spc4::ReservationView;
using spc4::ServiceAction;
using spc4::Status;
using spc4::UnitAttention;
using spc4::UnitAttentionEvent;
} // namespace persistent_reservations

namespace pr = spc4;

} // namespace spc4

namespace pr = spc4;

#endif // SPC4_PERSISTENT_RESERVATIONS_HPP
