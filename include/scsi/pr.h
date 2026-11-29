// SPDX-License-Identifier: MIT
//
// SPC-4 SCSI-3 Persistent Reservations (PR) - embeddable, zero-dependency
// C++17 target-side state machine.
//
// Implements the six persistent reservation types defined in SPC-4
// (rev 37) clause 5.8 / Table 47 and the full PR-OUT / PR-IN service action
// state machines used by a SCSI target (SAN, iSCSI, FCoE, ...).

#ifndef SCSI_PR_H
#define SCSI_PR_H

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace scsi_pr {

// ---------------------------------------------------------------------------
// Enumerations
// ---------------------------------------------------------------------------

// SPC-4 Table 45 - persistent reservation types (the lower 5 bits of CDB[13]).
// Values 2h and 4h are obsolete in SPC-4 and are intentionally rejected.
enum class PrType : uint8_t {
    WRITE_EXCLUSIVE = 0x01,                 // WE  (1h)
    EXCLUSIVE_ACCESS = 0x03,                // EA  (3h)
    WRITE_EXCLUSIVE_REG_ONLY = 0x05,        // WERO (5h)
    EXCLUSIVE_ACCESS_REG_ONLY = 0x06,       // EARO (6h)
    WRITE_EXCLUSIVE_ALL_REG = 0x07,         // WEAR (7h)
    EXCLUSIVE_ACCESS_ALL_REG = 0x08,        // EAAR (8h)
};

// SPC-4 Table 163 - PERSISTENT RESERVE OUT service actions.
enum class PrOutAction : uint8_t {
    REGISTER = 0x00,
    RESERVE = 0x01,
    RELEASE = 0x02,
    CLEAR = 0x03,
    PREEMPT = 0x04,
    PREEMPT_AND_ABORT = 0x05,
    REGISTER_AND_IGNORE_EXISTING_KEY = 0x06,
    REGISTER_AND_MOVE = 0x07,               // not supported by this model
};

// SPC-4 Table 177 - PERSISTENT RESERVE IN service actions.
enum class PrInAction : uint8_t {
    READ_KEYS = 0x00,
    READ_RESERVATION = 0x01,
    REPORT_CAPABILITIES = 0x02,
    READ_FULL_STATUS = 0x03,
};

// Terminal result of a PR service action.
//
// SUCCESS               - the action completed and the PR state advanced.
// RESERVATION_CONFLICT  - maps to SCSI status 18h, no sense key.
// ILLEGAL_REQUEST      - maps to SCSI status 05h with sense key 05h
//                       ILLEGAL REQUEST (e.g. malformed parameters, an
//                       unsupported/obsolete reservation type).
enum class PrStatus : uint8_t {
    SUCCESS = 0,
    RESERVATION_CONFLICT = 1,
    ILLEGAL_REQUEST = 2,
};

// Direction of the data transfer the target is gating with the reservation.
enum class PrAccess : uint8_t {
    READ = 0,
    WRITE = 1,
};

constexpr size_t PR_OUT_PARAM_SIZE = 24;   // SPC-4 Table 165
constexpr size_t PR_KEY_DESCRIPTOR_SIZE = 8;
constexpr size_t PR_FULL_STATUS_DESCRIPTOR_SIZE = 16; // SPC-4 Table 180
constexpr size_t PR_IN_HEADER_SIZE = 8;
constexpr size_t PR_READ_RESERVATION_SIZE = 24;

// ---------------------------------------------------------------------------
// Identifiers and requests
// ---------------------------------------------------------------------------

// Logical identity of an I_T nexus (one initiator port talking to one target
// port).  The numeric transport identifiers are assigned by the embedding
// target; the state machine itself is transport agnostic.
struct ITNexusId {
    uint64_t initiator_port = 0;
    uint64_t target_port = 0;

    bool operator==(const ITNexusId& other) const noexcept {
        return initiator_port == other.initiator_port &&
               target_port == other.target_port;
    }

    bool operator!=(const ITNexusId& other) const noexcept {
        return !(*this == other);
    }
};

struct ITNexusIdHash {
    size_t operator()(const ITNexusId& nexus) const noexcept {
        // 64-bit splitmix64 mixing of both halves.
        uint64_t value = nexus.initiator_port +
                         0x9E3779B97F4A7C15ULL +
                         (nexus.target_port << 7U);
        value ^= value >> 30U;
        value *= 0xBF58476D1CE4E5B9ULL;
        value ^= value >> 27U;
        value *= 0x94D049BB133111EBULL;
        value ^= value >> 31U;
        return static_cast<size_t>(value);
    }
};

using TaskTag = uint64_t;

// Decoded PERSISTENT RESERVE OUT parameter data (SPC-4 Table 165).
// Reservation Key (RK) and Service Action Reservation Key (SARK) are 64-bit.
struct PrOutRequest {
    uint64_t reservation_key = 0;        // RK
    uint64_t service_action_key = 0;     // SARK
    PrOutAction action = PrOutAction::REGISTER;
    PrType type = PrType::WRITE_EXCLUSIVE;  // only used by RESERVE/RELEASE
    bool aptpl = false;                  // persist across power loss (accepted)
    bool all_tg_pt = false;              // all target ports bit (accepted)
    bool spec_i_pt = false;              // service action specific bit
};

// One READ FULL STATUS descriptor (SPC-4 Table 180) for a registered I_T
// nexus.  The transport ID portion is omitted (no transport binding here).
struct PrFullStatusEntry {
    uint64_t reservation_key = 0;
    ITNexusId nexus{};
    bool reservation_holder = false;
    bool all_tg_pt = false;
};

// Snapshot returned by READ RESERVATION.
struct PrReservationInfo {
    bool reserved = false;
    PrType type = PrType::WRITE_EXCLUSIVE;
    // Holder key for single-holder reservations; always 0 for the All
    // Registrants types because every registrant is a co-holder.
    uint64_t holder_key = 0;
};

// ---------------------------------------------------------------------------
// Wire-format helpers (all integers are big-endian on the wire).
// ---------------------------------------------------------------------------

// Decode a PR-OUT parameter block (24 bytes) plus the service action / type
// nibbles taken from the CDB.  Returns false on a malformed buffer.
bool decode_pr_out_parameter(const uint8_t* buffer, size_t length,
                             PrOutAction action, PrType type,
                             PrOutRequest* request);

// READ KEYS: 8-byte header followed by one 8-byte key per registrant.
std::vector<uint8_t> encode_read_keys(
    uint32_t generation, const std::vector<uint64_t>& keys);

// READ RESERVATION: 24 bytes; zeroed when no reservation is held.
std::vector<uint8_t> encode_read_reservation(
    uint32_t generation, const PrReservationInfo& info);

// READ FULL STATUS: 8-byte header followed by 16-byte descriptors.
std::vector<uint8_t> encode_read_full_status(
    uint32_t generation, const std::vector<PrFullStatusEntry>& entries);

// Build / parse the PR-OUT (5Fh) and PR-IN (5Eh) CDBs.
void build_pr_out_cdb(uint8_t cdb[16], PrOutAction action, PrType type);
void build_pr_in_cdb(uint8_t cdb[16], PrInAction action, uint32_t length);
bool parse_pr_out_cdb(const uint8_t cdb[16], PrOutAction* action,
                      PrType* type);
bool parse_pr_in_cdb(const uint8_t cdb[16], PrInAction* action);

// SCSI status / sense mapping.
uint8_t to_scsi_status(PrStatus status);                 // GOOD/18h/05h
uint8_t to_sense_key(PrStatus status);                   // 00h/00h/05h
uint16_t to_additional_sense_code(PrStatus status);      // 0000h/2400h

bool is_supported_type(PrType type) noexcept;
const char* type_name(PrType type) noexcept;
const char* status_name(PrStatus status) noexcept;

// ---------------------------------------------------------------------------
// Persistent reservation state machine for one logical unit.
//
// All public methods are internally synchronized and may be invoked from the
// target's per-nexus command threads.  The state is held in volatile memory;
// APTPL persistence is the responsibility of the embedding target.
// ---------------------------------------------------------------------------

class PersistentReservation {
public:
    PersistentReservation() = default;
    ~PersistentReservation() = default;

    PersistentReservation(const PersistentReservation&) = delete;
    PersistentReservation& operator=(const PersistentReservation&) = delete;

    // Execute a PERSISTENT RESERVE OUT service action on behalf of nexus.
    PrStatus pr_out(const ITNexusId& nexus, const PrOutRequest& request);

    // PERSISTENT RESERVE IN: report the registration / reservation state.
    PrStatus read_keys(const ITNexusId& nexus, uint32_t* generation,
                       std::vector<uint64_t>* keys);
    PrStatus read_reservation(const ITNexusId& nexus, uint32_t* generation,
                              PrReservationInfo* info);
    PrStatus read_full_status(const ITNexusId& nexus, uint32_t* generation,
                              std::vector<PrFullStatusEntry>* entries);

    // Gate READ(6/10/12/16)/WRITE(6/10/12/16) against the current
    // reservation.  Returns SUCCESS when the command is allowed, otherwise
    // RESERVATION_CONFLICT.  With no reservation held, every nexus passes.
    PrStatus check_access(const ITNexusId& nexus, PrAccess access) const;

    // In-flight task bookkeeping used by PREEMPT AND ABORT.  The target
    // registers each tagged task at dispatch and removes it at completion;
    // aborted_tasks() returns the tags that must be terminated with TASK
    // ABORTED after a successful PREEMPT AND ABORT.
    void task_begin(const ITNexusId& nexus, TaskTag tag);
    void task_end(const ITNexusId& nexus, TaskTag tag);
    bool task_aborted(const ITNexusId& nexus, TaskTag tag) const;
    std::vector<TaskTag> take_aborted_tasks();

    // Read-only introspection for the embedding target and for tests.
    uint32_t generation() const;
    bool is_registered(const ITNexusId& nexus) const;
    uint64_t registered_key(const ITNexusId& nexus) const; // 0 if unregistered
    bool has_reservation() const;
    PrReservationInfo reservation() const;
    size_t registrant_count() const;
    void reset();

private:
    struct Registration {
        uint64_t key = 0;
        bool all_tg_pt = false;
    };

    struct Reservation {
        bool active = false;
        PrType type = PrType::WRITE_EXCLUSIVE;
        // Owning nexus for single-holder types (1h/3h/5h/6h).  Ignored for
        // the All Registrants types (7h/8h) where every registrant is a
        // co-holder.
        ITNexusId holder{};
        bool all_registrants = false;
    };

    using RegistrationMap =
        std::unordered_map<ITNexusId, Registration, ITNexusIdHash>;

    PrStatus do_register(const ITNexusId& nexus,
                         const PrOutRequest& request, bool ignore_existing);
    PrStatus do_reserve(const ITNexusId& nexus,
                        const PrOutRequest& request);
    PrStatus do_release(const ITNexusId& nexus,
                        const PrOutRequest& request);
    PrStatus do_clear(const ITNexusId& nexus,
                      const PrOutRequest& request);
    PrStatus do_preempt(const ITNexusId& nexus,
                        const PrOutRequest& request, bool abort);

    void release_if_holder_leaving(const ITNexusId& leaving);
    bool key_used_by_other(const ITNexusId& nexus, uint64_t key) const;
    void abort_nexus_tasks(const ITNexusId& nexus);
    void bump_generation_locked();

    mutable std::mutex mutex_;
    RegistrationMap registrations_;
    Reservation reservation_;
    uint32_t generation_ = 0;

    // nexus -> set of in-flight tags; tags moved here after abort.
    std::unordered_map<ITNexusId, std::unordered_set<TaskTag>, ITNexusIdHash>
        running_tasks_;
    std::unordered_map<ITNexusId, std::unordered_set<TaskTag>, ITNexusIdHash>
        aborted_tasks_;
};

}  // namespace scsi_pr

#endif  // SCSI_PR_H
