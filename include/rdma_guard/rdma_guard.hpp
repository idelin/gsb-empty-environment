// SPDX-License-Identifier: MIT
//
// rdma_guard: C++17 memory-key and access-control validation library for
// virtualized RDMA hosts (Soft-RoCE / virtual HCA data plane).
//
// The library maintains protection-domain (PD), queue-pair (QP), memory
// region (MR) and memory window (MW) state tables and validates every local
// SGE and remote RDMA operation (Read / Write / CAS / FAA) against:
//   * key index + rolling key-tag separation (32-bit key layout),
//   * object VALID state and strict PD ownership equality with the QP,
//   * access-permission bits,
//   * Type-2 MW bound-QP pinning and parent-MR containment,
//   * 64-bit address/length overflow and registered-range containment,
//   * 8-byte natural alignment for remote atomics.
//
// Standard C++17 only; no external dependencies.

#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace rdma_guard {

// ---------------------------------------------------------------------------
// 32-bit memory key codec
//
//   +--------------------------------------------------+------------------+
//   | bits 31 .. 8 : 24-bit slot index                 | bits 7 .. 0      |
//   |                                                  | 8-bit key tag    |
//   +--------------------------------------------------+------------------+
//
// The tag is a per-slot monotonically incrementing value. Whenever a key
// slot is handed out (including reuse after deregister/invalidate), the tag
// advances, so any previously issued key for that slot fails tag comparison
// immediately even though the index (and possibly the slot owner) is reused.
// ---------------------------------------------------------------------------

constexpr uint32_t kKeyIndexBits = 24;
constexpr uint32_t kKeyTagBits = 8;
constexpr uint32_t kKeyTagMask = 0xFFu;
constexpr uint32_t kKeyIndexMask = (1u << kKeyIndexBits) - 1u;

constexpr uint32_t encode_memory_key(uint32_t slot_index, uint8_t key_tag) {
    return ((slot_index & kKeyIndexMask) << kKeyTagBits) |
           static_cast<uint32_t>(key_tag);
}

constexpr uint32_t key_slot_index(uint32_t key) { return key >> kKeyTagBits; }

constexpr uint8_t key_tag_value(uint32_t key) {
    return static_cast<uint8_t>(key & kKeyTagMask);
}

// ---------------------------------------------------------------------------
// Result / status
// ---------------------------------------------------------------------------

enum class Status : int {
    Ok = 0,
    InvalidArgument,              // malformed request or unknown permission bit
    CapacityExceeded,              // one of the fixed-size state tables is full

    PdNotFound,                    // protection domain number does not exist
    QpNotFound,                    // queue pair number does not exist
    QpNotActive,                   // queue pair has been destroyed
    MrNotFound,                    // memory region id does not exist
    MwNotFound,                    // memory window id does not exist

    KeyInvalid,                    // key is zero or its index is out of table
    KeyRevoked,                    // key slot released (MR deregistered / MW invalidated)
    KeyTagMismatch,                 // stale/replayed key: tag does not match current tag

    MrNotRegistered,               // MR is not in REGISTERED state
    MwNotBound,                    // MW exists but has never been bound
    MwAlreadyBound,                // MW bind attempted on an already bound window
    MwInvalidated,                 // MW has been invalidated
    ResourceInUse,                 // lifecycle operation refused while references exist

    PdMismatch,                    // object PD != requesting QP PD (cross-tenant)
    QpMismatch,                    // Type-2 MW bound QP != requesting QP

    PermissionDenied,              // required access bit not granted
    PermissionCombination,         // REMOTE_WRITE/ATOMIC without LOCAL_WRITE at MR registration
    MwBindNotAllowed,              // parent MR does not grant MW_BIND
    MwPermissionExceedsParent,     // MW bind access is not a subset of parent MR access

    AddressOverflow,               // [va, va + len) wraps the 64-bit address space
    OutOfBounds,                   // access range is not fully contained in the region/window
    AlignmentError,                // atomic address is not 8-byte naturally aligned
};

const char* status_message(Status status) noexcept;

// ---------------------------------------------------------------------------
// Access permission bits (IBTA-style access flags)
// ---------------------------------------------------------------------------

enum class Access : uint32_t {
    None         = 0,
    LocalWrite   = 1u << 0,  // local DMA write into the buffer (e.g. recv SGE)
    RemoteRead   = 1u << 1,  // remote RDMA Read allowed via R_Key
    RemoteWrite  = 1u << 2,  // remote RDMA Write allowed via R_Key
    RemoteAtomic = 1u << 3,  // remote CAS / Fetch-and-Add allowed via R_Key
    MwBind       = 1u << 4,  // memory windows may be bound onto this MR
    AllKnown     = LocalWrite | RemoteRead | RemoteWrite | RemoteAtomic | MwBind,
};

constexpr Access operator|(Access lhs, Access rhs) {
    return static_cast<Access>(static_cast<uint32_t>(lhs) |
                               static_cast<uint32_t>(rhs));
}

constexpr Access operator&(Access lhs, Access rhs) {
    return static_cast<Access>(static_cast<uint32_t>(lhs) &
                               static_cast<uint32_t>(rhs));
}

constexpr Access operator~(Access value) {
    return static_cast<Access>(~static_cast<uint32_t>(value));
}

inline Access& operator|=(Access& lhs, Access rhs) {
    lhs = lhs | rhs;
    return lhs;
}

constexpr bool has_permission(Access granted, Access required) {
    const uint32_t granted_bits = static_cast<uint32_t>(granted);
    const uint32_t required_bits = static_cast<uint32_t>(required);
    return (granted_bits & required_bits) == required_bits;
}

// ---------------------------------------------------------------------------
// Lifecycle / operation enumerations
// ---------------------------------------------------------------------------

enum class MrState : uint8_t {
    Registered,     // active and usable
    Deregistered,   // deregistered; key slot released
};

enum class MwType : uint8_t {
    Type1,          // PD-scoped window; usable by any QP in the same PD
    Type2,          // QP-pinned window; only the bound QP may use it
};

enum class MwState : uint8_t {
    Unbound,        // allocated but not yet bound to a parent MR
    Bound,          // bound with a valid range / permissions / optional QP
    Invalidated,    // invalidated; key slot released
};

enum class QpState : uint8_t {
    Active,
    Destroyed,
};

// Direction of a local SGE usage. Local reads (e.g. Send source) are always
// permitted for a valid same-PD region, matching verb semantics; local writes
// (e.g. Receive buffers) require Access::LocalWrite.
enum class SgeUsage : uint8_t {
    LocalRead,
    LocalWrite,
};

enum class RemoteOperation : uint8_t {
    Read,               // RDMA Read,  variable length
    Write,              // RDMA Write, variable length
    CompareAndSwap,     // atomic, fixed 8-byte operand
    FetchAndAdd,        // atomic, fixed 8-byte operand
};

// ---------------------------------------------------------------------------
// Small result wrapper used by factory / lifecycle APIs
// ---------------------------------------------------------------------------

template <typename T>
class Result {
public:
    Result(Status status) : status_(status) {}  // NOLINT(google-explicit-constructor)
    Result(T value) : status_(Status::Ok), value_(std::move(value)) {}  // NOLINT

    bool ok() const noexcept { return status_ == Status::Ok; }
    Status status() const noexcept { return status_; }

    const T& value() const { return value_.value(); }
    T& value() { return value_.value(); }

private:
    Status status_;
    std::optional<T> value_;
};

// ---------------------------------------------------------------------------
// Configuration and request / info structures
// ---------------------------------------------------------------------------

struct GuardConfig {
    uint32_t max_pds = 256;
    uint32_t max_qps = 4096;
    uint32_t max_mrs = 4096;
    uint32_t max_mws = 4096;
    // Number of key slots. Must be <= 2^24 because the key index field is 24
    // bits. Slot index doubles as the high 24 bits of every issued key.
    uint32_t max_key_slots = 1u << 16;
};

struct MrRegistration {
    uint32_t pd_number = 0;     // owning protection domain
    uint64_t virtual_address = 0; // registered range start (VA)
    uint64_t length = 0;          // registered range length in bytes
    Access access = Access::None; // granted permission bits
};

struct MwCreateRequest {
    uint32_t pd_number = 0;
    MwType type = MwType::Type1;
};

struct MwBindRequest {
    uint32_t mw_id = 0;
    uint32_t parent_mr_id = 0;
    uint64_t virtual_address = 0; // window start inside the parent MR VA range
    uint64_t length = 0;           // window length in bytes
    Access access = Access::None;  // window permissions (subset of parent)
    uint32_t qp_number = 0;        // required for Type-2; ignored for Type-1
};

struct Sge {
    uint32_t l_key = 0;
    uint64_t address = 0;
    uint64_t length = 0;
};

struct RemoteRequest {
    uint32_t qp_number = 0;
    uint32_t r_key = 0;
    uint64_t address = 0;
    uint64_t length = 0; // Read/Write transfer length; atomics always use 8
};

struct PdInfo {
    uint32_t number = 0;
};

struct QpInfo {
    uint32_t number = 0;
    uint32_t pd_number = 0;
    QpState state = QpState::Active;
};

struct MrInfo {
    uint32_t id = 0;
    uint32_t pd_number = 0;
    uint32_t key = 0; // L_Key / R_Key value issued for this MR
    uint64_t virtual_address = 0;
    uint64_t length = 0;
    Access access = Access::None;
    MrState state = MrState::Registered;
};

struct MwInfo {
    uint32_t id = 0;
    uint32_t pd_number = 0;
    uint32_t key = 0; // key used as the MW R_Key
    MwType type = MwType::Type1;
    MwState state = MwState::Unbound;
    uint32_t parent_mr_id = 0;
    uint32_t bound_qp_number = 0; // valid for Type-2 once bound
    uint64_t virtual_address = 0;
    uint64_t length = 0;
    Access access = Access::None;
};

struct Statistics {
    size_t protection_domains = 0;
    size_t queue_pairs = 0;
    size_t memory_regions = 0;
    size_t memory_windows = 0;
    size_t key_slots_total = 0;
    size_t key_slots_in_use = 0;
};

// ---------------------------------------------------------------------------
// AccessController: owns all state tables and performs every check.
//
// All public methods are thread-safe (internal mutex). The controller is the
// single embedding point: a device emulation / Soft-RoCE data plane calls
// validate_* before admitting a WQE or an incoming RDMA request.
// ---------------------------------------------------------------------------

class AccessController {
public:
    explicit AccessController(GuardConfig config = GuardConfig{});

    // Protection domains ----------------------------------------------------
    Result<uint32_t> create_protection_domain();
    bool protection_domain_exists(uint32_t pd_number) const;
    Result<PdInfo> protection_domain_info(uint32_t pd_number) const;

    // Queue pairs -----------------------------------------------------------
    Result<uint32_t> create_queue_pair(uint32_t pd_number);
    Status destroy_queue_pair(uint32_t qp_number);
    bool queue_pair_exists(uint32_t qp_number) const;
    Result<QpInfo> queue_pair_info(uint32_t qp_number) const;

    // Memory regions --------------------------------------------------------
    Result<MrInfo> register_memory_region(const MrRegistration& registration);
    Status deregister_memory_region(uint32_t mr_id);
    Result<MrInfo> memory_region_info(uint32_t mr_id) const;

    // Memory windows --------------------------------------------------------
    Result<MwInfo> create_memory_window(const MwCreateRequest& request);
    Status bind_memory_window(const MwBindRequest& request);
    Status invalidate_memory_window(uint32_t mw_id);
    Result<MwInfo> memory_window_info(uint32_t mw_id) const;

    // Data-plane validation -------------------------------------------------
    // Validates a local scatter-gather element posted by qp_number.
    Status validate_local_sge(uint32_t qp_number,
                              const Sge& sge,
                              SgeUsage usage) const;

    // Validates an incoming / outgoing remote RDMA operation addressed by
    // the R_Key carried in request.
    Status validate_remote_operation(const RemoteRequest& request,
                                     RemoteOperation operation) const;

    Statistics statistics() const;

private:
    struct PdEntry {
        uint32_t number = 0;
        bool active = true;
    };

    struct QpEntry {
        uint32_t number = 0;
        uint32_t pd_number = 0;
        QpState state = QpState::Active;
    };

    struct MrEntry {
        uint32_t id = 0;
        uint32_t pd_number = 0;
        uint64_t virtual_address = 0;
        uint64_t length = 0;
        Access access = Access::None;
        MrState state = MrState::Registered;
        uint32_t key = 0;
        uint32_t key_slot = 0;
    };

    struct MwEntry {
        uint32_t id = 0;
        uint32_t pd_number = 0;
        uint32_t key = 0;
        uint32_t key_slot = 0;
        MwType type = MwType::Type1;
        MwState state = MwState::Unbound;
        uint32_t parent_mr_id = 0;
        uint32_t bound_qp_number = 0;
        uint64_t virtual_address = 0;
        uint64_t length = 0;
        Access access = Access::None;
    };

    struct KeySlot {
        enum Owner : uint8_t { OwnerNone = 0, OwnerMr = 1, OwnerMw = 2 } owner = OwnerNone;
        uint32_t owner_id = 0;  // MrEntry::id or MwEntry::id
        uint8_t tag = 0;         // current 8-bit key tag for this slot
    };

    struct ObjectView {
        uint32_t pd_number = 0;
        Access access = Access::None;
        uint64_t base = 0;
        uint64_t length = 0;
        const MwEntry* mw = nullptr;  // non-null when the key resolves to an MW
    };

    const PdEntry* find_pd_locked(uint32_t number) const;
    const QpEntry* find_qp_locked(uint32_t number) const;
    const MrEntry* find_mr_locked(uint32_t id) const;
    const MwEntry* find_mw_locked(uint32_t id) const;

    Result<uint32_t> allocate_key_locked(KeySlot::Owner owner, uint32_t owner_id);
    void release_key_locked(uint32_t slot_index);
    Status resolve_key_locked(uint32_t key, const KeySlot*& slot) const;
    Status resolve_object_locked(uint32_t key, ObjectView& view) const;
    static Status check_range_within(uint64_t region_base,
                                     uint64_t region_length,
                                     uint64_t address,
                                     uint64_t length,
                                     bool zero_length_allowed);
    static Access required_access_for(RemoteOperation operation);

    GuardConfig config_;
    mutable std::mutex mutex_;

    std::vector<PdEntry> pds_;
    std::vector<QpEntry> qps_;
    std::vector<MrEntry> mrs_;
    std::vector<MwEntry> mws_;
    std::vector<KeySlot> key_slots_;
    std::vector<uint32_t> free_key_slots_;
};

} // namespace rdma_guard
