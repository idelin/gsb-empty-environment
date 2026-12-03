#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rdma_guard {

// RoCEv2 listens on UDP destination port 4791 (IANA assigned to RoCE).
inline constexpr uint16_t kRoceV2UdpPort = 4791;

// InfiniBand PSN is a 24-bit wrap-around sequence number.
inline constexpr uint32_t kPsnModulus = 1u << 24;
inline constexpr uint32_t kPsnMask = kPsnModulus - 1u;  // 0x00FFFFFF
inline constexpr uint32_t kMaxQpNumber = kPsnMask;       // QP number is 24 bit

inline constexpr uint32_t kDefaultPsnWindowSlots = 1024;
inline constexpr uint32_t kMaxPsnWindowSlots = 1u << 23;  // keep forward/behind regions disjoint
inline constexpr uint32_t kMinPsnWindowSlots = 2;

// IB access permission mask, values match the verbs access flags.
enum AccessFlag : uint32_t {
    kAccessNone = 0,
    kAccessLocalWrite = 1u << 0,   // IB_ACCESS_LOCAL_WRITE
    kAccessRemoteRead = 1u << 1,   // IB_ACCESS_REMOTE_READ
    kAccessRemoteWrite = 1u << 2,  // IB_ACCESS_REMOTE_WRITE
    kAccessRemoteAtomic = 1u << 3, // IB_ACCESS_REMOTE_ATOMIC
    kAccessMwBind = 1u << 4,       // IB_ACCESS_MW_BIND
    kAccessRemoteAll = kAccessRemoteRead | kAccessRemoteWrite | kAccessRemoteAtomic,
};

enum class QpState : uint8_t {
    Reset = 0,
    Init = 1,
    Rtr = 2,
    Rts = 3,
    SqDrain = 4,
    SqError = 5,
    Error = 6,
};

const char* qpStateName(QpState state);

// RTR/RTS (and SQ draining, which still receives) may process inbound requests.
bool qpAcceptsInbound(QpState state, bool requireRts);

enum class Decision : uint8_t {
    Allow = 0,
    Deny = 1,
};

enum class Reason : uint16_t {
    Ok = 0,
    PacketTruncated,            // frame shorter than the headers the opcode needs
    UdpLengthMismatch,          // UDP length field disagrees with the frame buffer
    UdpPortMismatch,            // UDP destination port is not the configured RoCE port
    UnknownQp,                  // destination QP is not registered
    QpNotReady,                 // QP state cannot accept inbound traffic
    UnknownRkey,                // R_Key does not identify a registered memory region
    RkeyQpNotBound,            // R_Key/MR is not bound to the target QP
    PermissionDenied,           // opcode requires an access bit the MR/QP policy lacks
    AtomicAlignmentFault,       // atomic VA is not 8-byte aligned
    AddressOverflow,            // va + length wraps 64-bit address space
    RangeOutOfBounds,           // [va, va+length) escapes the registered MR
    PsnDuplicate,               // PSN already seen inside the sliding window
    PsnReplay,                  // PSN is behind the window (replayed/stale)
    PsnOutsideWindow,           // PSN too far ahead of the window base (injection)
    ContinuationWithoutTransfer,// middle/last packet has no verified transfer chain
    OpcodePolicyDenied,         // opcode rejected by the local opcode policy
    InternalError,
    Count,
};

const char* reasonName(Reason reason);
const char* decisionName(Decision decision);

enum class FrameFormat : uint8_t {
    RoceV2Udp = 0,  // frame starts at the 8-byte UDP header
    Bth = 1,        // frame starts directly at the 12-byte BTH
};

// Policy knobs. Defaults implement strict fail-closed verification.
struct VerifierConfig {
    uint16_t roce_udp_port = kRoceV2UdpPort;
    bool enforce_udp_port = true;
    bool enforce_udp_length = true;

    // Number of PSN slots in the per-QP sliding bitmap. Must be in
    // [kMinPsnWindowSlots, kMaxPsnWindowSlots]; out-of-range values are clamped.
    uint32_t psn_window_slots = kDefaultPsnWindowSlots;

    // Correlate multi-packet RDMA Write middle/last packets with the
    // RETH-bearing first/only packet that authorized the transfer.
    bool track_multipacket_transfers = true;

    // false: accept QP in RTR or RTS; true: require RTS exactly.
    bool require_qp_rts = false;

    // When false (default), known non-memory opcodes (SEND/ACK/CNP/...) are
    // still checked for QP state and PSN. When true, any opcode not in the
    // built-in known table is denied with OpcodePolicyDenied.
    bool deny_unknown_opcode = false;

    // Maximum number of unmatched in-flight transfer chains kept per QP.
    uint32_t max_transfers_per_qp = 256;

    VerifierConfig normalized() const;
};

// Snapshot of one verification decision, suitable for audit logging.
struct Verdict {
    Decision decision = Decision::Deny;
    Reason reason = Reason::InternalError;

    bool parsed = false;
    uint8_t opcode = 0;
    uint32_t destination_qp = 0;
    uint32_t psn = 0;

    bool has_reth = false;
    uint64_t virtual_address = 0;
    uint32_t rkey = 0;
    uint32_t transfer_length = 0;

    uint32_t mr_rkey = 0;
    uint32_t pd_id = 0;
    uint32_t required_access = 0;
    uint32_t granted_access = 0;
    uint64_t mr_base = 0;
    uint64_t mr_length = 0;
    uint64_t offset_in_mr = 0;

    bool allowed() const noexcept { return decision == Decision::Allow; }

    std::string describe() const;
};

// Cumulative counters; reason_counts indexed by static_cast<size_t>(Reason).
struct Stats {
    uint64_t frames_seen = 0;
    uint64_t allowed = 0;
    uint64_t denied = 0;
    std::array<uint64_t, static_cast<size_t>(Reason::Count)> reason_counts{};
    std::array<uint64_t, 256> opcode_counts{};

    void record(Reason reason, uint8_t opcode, bool have_opcode);
    void reset();
};

struct QpDescriptor {
    uint32_t qp_number = 0;                 // 24-bit QP number, must be nonzero
    uint32_t protection_domain = 0;         // PD identifier
    QpState state = QpState::Rts;
    // QP-local operation mask intersected with the MR access mask.
    uint32_t allowed_access = kAccessRemoteAll | kAccessLocalWrite;
};

struct MrDescriptor {
    uint64_t base_address = 0;              // registered remote virtual address
    uint64_t length = 0;                    // registered region size in bytes
    uint32_t access = kAccessRemoteRead | kAccessRemoteWrite;
    uint32_t protection_domain = 0;
    uint32_t rkey = 0;                      // 0 => verifier allocates a unique R_Key
    uint32_t lkey = 0;
    std::string name;
    // QP numbers explicitly allowed to present this R_Key. Empty means the
    // region is registered but no QP may use it until a binding is added.
    std::vector<uint32_t> bind_qps;
};

}  // namespace rdma_guard
