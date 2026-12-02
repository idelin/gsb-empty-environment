#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace gsb {

inline constexpr std::uint64_t kCptrBitWidth = 64;

// The host implementation stores one dense slot vector per CNode.  Keeping the
// maximum at 20 radix bits makes the largest supported CNode use about 4 MiB
// for its capability-id table while still covering ordinary CSpace layouts.
inline constexpr std::uint8_t kMaxRadixBits = 20;
inline constexpr std::uint32_t kDefaultMaxLookupSteps = 64;
inline constexpr std::uint32_t kInvalidId = 0;

using CPtr = std::uint64_t;
using CapId = std::uint32_t;
using CNodeId = std::uint32_t;
using UntypedId = std::uint32_t;
using ObjectId = std::uint32_t;
using SlotIndex = std::uint64_t;

enum class Rights : std::uint32_t {
    None = 0,
    Read = std::uint32_t{1} << 0,
    Write = std::uint32_t{1} << 1,
    Grant = std::uint32_t{1} << 2,
    GrantReply = std::uint32_t{1} << 3,
    All = Read | Write | Grant | GrantReply,
};

inline constexpr Rights operator|(Rights lhs, Rights rhs) noexcept {
    return static_cast<Rights>(static_cast<std::uint32_t>(lhs) |
                                static_cast<std::uint32_t>(rhs));
}

inline constexpr Rights operator&(Rights lhs, Rights rhs) noexcept {
    return static_cast<Rights>(static_cast<std::uint32_t>(lhs) &
                                static_cast<std::uint32_t>(rhs));
}

inline constexpr Rights& operator|=(Rights& lhs, Rights rhs) noexcept {
    lhs = lhs | rhs;
    return lhs;
}

inline constexpr bool has_all_rights(Rights actual, Rights required) noexcept {
    const auto actual_bits = static_cast<std::uint32_t>(actual);
    const auto required_bits = static_cast<std::uint32_t>(required);
    return (actual_bits & required_bits) == required_bits;
}

// Returns true when every bit in candidate is also present in source.
inline constexpr bool rights_are_subset(Rights candidate, Rights source) noexcept {
    const auto candidate_bits = static_cast<std::uint32_t>(candidate);
    const auto source_bits = static_cast<std::uint32_t>(source);
    return (candidate_bits & ~source_bits) == 0;
}

enum class CapabilityType : std::uint8_t {
    None = 0,
    CNode,
    Untyped,
    TCB,
    Endpoint,
    Notification,
    Frame,
    PageTable,
    OtherKernelObject,
};

// Exact parser failure codes.  A successful lookup has LookupError::Ok.
enum class LookupError : std::uint8_t {
    Ok = 0,
    InvalidRoot,
    InvalidCNodeConfiguration,
    GuardMismatch,
    InsufficientRemainingBits,
    DepthLimitExceeded,
    CNodeCycle,
    SlotEmpty,
    NotCNode,
};

const char* lookup_error_name(LookupError error) noexcept;

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    InvalidCNodeConfiguration,
    InvalidObjectLayout,
    InvalidCount,
    UnknownCNode,
    UnknownCapability,
    UnknownUntyped,
    LookupFailed,
    NotUntyped,
    SlotOutOfRange,
    SlotOccupied,
    SlotRangeTooLarge,
    Overflow,
    OutOfSpace,
    RightsEscalation,
    BadgeModification,
    WatermarkBusy,
    AlreadyRevoked,
    IntegrityViolation,
};

const char* error_code_name(ErrorCode error) noexcept;

struct LookupOptions {
    std::uint32_t max_steps = kDefaultMaxLookupSteps;
};

struct CNodeConfig {
    std::uint8_t radix_bits = 0;
    std::uint8_t guard_bits = 0;
    std::uint64_t guard_value = 0;

    constexpr bool valid() const noexcept {
        if (radix_bits > kMaxRadixBits || guard_bits > kCptrBitWidth) {
            return false;
        }
        const std::uint64_t guard_mask =
            (guard_bits == kCptrBitWidth)
                ? ~std::uint64_t{0}
                : ((std::uint64_t{1} << guard_bits) - 1);
        return (guard_value & ~guard_mask) == 0;
    }

    constexpr std::uint64_t slot_count() const noexcept {
        if (radix_bits >= 64) {
            return 0;
        }
        return std::uint64_t{1} << radix_bits;
    }
};

struct CPtrStep {
    std::uint8_t guard_bits = 0;
    std::uint64_t guard_value = 0;
    std::uint8_t radix_bits = 0;
    SlotIndex slot = 0;
};

struct CPtrPackingResult {
    ErrorCode error = ErrorCode::Ok;
    CPtr cptr = 0;
};

// Packs high-order-first descriptors into a 64-bit CPtr.  The packing order
// is exactly the order consumed by CapabilitySystem::lookup.
CPtrPackingResult encode_cptr(const std::vector<CPtrStep>& path);
CPtrPackingResult encode_cptr(std::initializer_list<CPtrStep> path);

struct ObjectLayout {
    std::uint64_t size_bytes = 0;
    std::uint64_t alignment = 0;

    bool valid() const noexcept {
        if (size_bytes == 0 || alignment == 0) {
            return false;
        }
        if ((alignment & (alignment - 1)) != 0) {
            return false;
        }
        return (size_bytes % alignment) == 0;
    }
};

ObjectLayout default_object_layout(CapabilityType type,
                                  std::uint8_t cnode_radix_bits = 0) noexcept;

struct LookupResult {
    LookupError error = LookupError::Ok;
    CapId cap_id = kInvalidId;
    CNodeId cnode_id = kInvalidId;
    SlotIndex slot = 0;
    std::uint32_t level = 0;
    std::uint64_t remaining_bits = kCptrBitWidth;

    bool ok() const noexcept { return error == LookupError::Ok; }
};

struct CapabilityInfo {
    CapId id = kInvalidId;
    CapabilityType type = CapabilityType::None;
    Rights rights = Rights::None;
    std::uint64_t badge = 0;
    CNodeId cnode_id = kInvalidId;
    SlotIndex slot = 0;
    CapId parent = kInvalidId;
    ObjectId object_id = kInvalidId;
    UntypedId untyped_id = kInvalidId;
    bool alive = false;
};

struct CNodeInfo {
    CNodeId id = kInvalidId;
    CNodeConfig config{};
    std::uint64_t slot_count = 0;
    std::uint64_t occupied_slots = 0;
};

struct UntypedInfo {
    UntypedId id = kInvalidId;
    std::uint64_t physical_base = 0;
    std::uint8_t size_bits = 0;
    std::uint64_t size_bytes = 0;
    std::uint64_t free_index = 0;
    bool all_child_objects_revoked = false;
};

struct RetypeRequest {
    CPtr untyped_cptr = 0;
    CapabilityType target_type = CapabilityType::Frame;
    std::uint64_t count = 1;
    CNodeId destination_cnode = kInvalidId;
    SlotIndex first_slot = 0;
    ObjectLayout layout{};
    std::uint8_t cnode_radix_bits = 0;
};

struct RetypeOutcome {
    ErrorCode error = ErrorCode::Ok;
    LookupError lookup_error = LookupError::Ok;
    std::string message;
    UntypedId untyped_id = kInvalidId;
    std::uint64_t aligned_offset = 0;
    std::uint64_t end_offset = 0;
    std::vector<ObjectId> object_ids;
    std::vector<CapId> cap_ids;

    bool ok() const noexcept { return error == ErrorCode::Ok; }
};

struct CopyRequest {
    CPtr source_cptr = 0;
    CNodeId destination_cnode = kInvalidId;
    SlotIndex destination_slot = 0;
    Rights rights = Rights::All;
};

struct MintRequest {
    CPtr source_cptr = 0;
    CNodeId destination_cnode = kInvalidId;
    SlotIndex destination_slot = 0;
    Rights rights = Rights::All;
    std::uint64_t badge = 0;
};

struct DeriveOutcome {
    ErrorCode error = ErrorCode::Ok;
    LookupError lookup_error = LookupError::Ok;
    std::string message;
    CapId cap_id = kInvalidId;

    bool ok() const noexcept { return error == ErrorCode::Ok; }
};

struct RevokeOutcome {
    ErrorCode error = ErrorCode::Ok;
    LookupError lookup_error = LookupError::Ok;
    std::string message;
    std::vector<CapId> revoked_capabilities;
    std::vector<UntypedId> watermarks_now_reclaimable;

    bool ok() const noexcept { return error == ErrorCode::Ok; }
};

struct IntegrityReport {
    bool ok = true;
    std::vector<std::string> issues;
};

// Owns the CSpace, capability records, CDT parent/child edges, Untyped
// watermarks, and allocated kernel objects.  All operations are synchronous
// and the object is intended to be embedded behind the host's own locking.
class CapabilitySystem {
public:
    CapabilitySystem();
    explicit CapabilitySystem(LookupOptions lookup_options);

    CNodeId create_cnode(const CNodeConfig& config,
                         ErrorCode* error = nullptr);
    ErrorCode set_root(CNodeId id);
    CNodeId root() const noexcept;
    const CNodeConfig* cnode_config(CNodeId id) const noexcept;

    CapId install_cnode(CNodeId owner,
                        SlotIndex slot,
                        CNodeId child,
                        Rights rights = Rights::All,
                        std::uint64_t badge = 0,
                        ErrorCode* error = nullptr);
    CapId install_untyped(CNodeId owner,
                          SlotIndex slot,
                          std::uint64_t physical_base,
                          std::uint8_t size_bits,
                          ErrorCode* error = nullptr);

    LookupResult lookup(CPtr cptr) const;
    LookupResult lookup(CNodeId root,
                        CPtr cptr,
                        LookupOptions options) const;

    RetypeOutcome retype(const RetypeRequest& request);
    DeriveOutcome copy(const CopyRequest& request);
    DeriveOutcome mint(const MintRequest& request);
    RevokeOutcome revoke(CPtr target);
    RevokeOutcome revoke_capability(CapId target);

    ErrorCode reset_untyped_watermark(UntypedId id);
    ErrorCode reset_untyped_watermark(CPtr untyped_cptr);
    bool untyped_watermark_reclaimable(UntypedId id) const;

    CapabilityInfo capability(CapId id) const;
    CNodeInfo cnode(CNodeId id) const;
    UntypedInfo untyped(UntypedId id) const;
    std::vector<CapId> derivation_descendants(CapId id) const;
    IntegrityReport verify_integrity() const;

private:
    struct CNode {
        CNodeId id = kInvalidId;
        CNodeConfig config{};
        std::vector<CapId> slots;
    };

    struct Capability {
        CapId id = kInvalidId;
        CapabilityType type = CapabilityType::None;
        Rights rights = Rights::None;
        std::uint64_t badge = 0;
        CNodeId cnode_id = kInvalidId;
        SlotIndex slot = 0;
        CapId parent = kInvalidId;
        ObjectId object_id = kInvalidId;
        UntypedId untyped_id = kInvalidId;
        bool alive = false;
        std::vector<CapId> children;
    };

    struct Allocation {
        ObjectId object_id = kInvalidId;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        CapId root_capability = kInvalidId;
        bool revoked = false;
    };

    struct UntypedObject {
        UntypedId id = kInvalidId;
        std::uint64_t physical_base = 0;
        std::uint8_t size_bits = 0;
        std::uint64_t size_bytes = 0;
        std::uint64_t free_index = 0;
        std::vector<Allocation> allocations;
    };

    struct KernelObject {
        ObjectId id = kInvalidId;
        CapabilityType type = CapabilityType::None;
        UntypedId untyped_id = kInvalidId;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        std::uint64_t alignment = 0;
        std::uint64_t physical_address = 0;
        CapId root_capability = kInvalidId;
        bool revoked = false;
    };

    CNode* find_cnode(CNodeId id);
    const CNode* find_cnode(CNodeId id) const;
    Capability* find_capability(CapId id);
    const Capability* find_capability(CapId id) const;
    UntypedObject* find_untyped(UntypedId id);
    const UntypedObject* find_untyped(UntypedId id) const;
    KernelObject* find_object(ObjectId id);
    const KernelObject* find_object(ObjectId id) const;

    LookupResult resolve(CNodeId root,
                         CPtr cptr,
                         LookupOptions options) const;
    CapId add_capability(const Capability& initial);
    void clear_slot_reference(const Capability& capability);
    void mark_allocation_revoked(Capability& root_capability);
    void collect_reclaimable_untyped(const std::vector<CapId>& revoked,
                                     std::vector<UntypedId>& reclaimable) const;

    std::vector<CNode> c_nodes_;
    std::vector<Capability> capabilities_;
    std::vector<UntypedObject> untypeds_;
    std::vector<KernelObject> objects_;
    CNodeId root_ = kInvalidId;
    LookupOptions lookup_options_;
};

} // namespace gsb
