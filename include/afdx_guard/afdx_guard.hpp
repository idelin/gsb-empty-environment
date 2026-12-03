// afdx_guard.hpp - Embeddable AFDX (ARINC 664 Part 7) virtual-link
// security verification library for end-system receive stacks and
// IMA switching nodes.
//
// The library is C++17, depends only on the standard library, performs no
// system calls and takes all timing as explicit monotonic timestamps, so it
// can be embedded in bare-metal / RTOS / Linux receive tasks.
//
// Verification pipeline per frame:
//   1. descriptor sanity
//   2. VL id <-> destination port whitelist (cross-network injection block)
//   3. BAG token-bucket traffic policing (burst confinement)
//   4. per-VL 8-bit sequence dedup across redundant networks A/B and
//      reorder-window adjudication

#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>

namespace afdx_guard {

// ARINC 664 Part 7 sequence-number conventions.
inline constexpr uint8_t kSequenceReset = 0;   // 0 signals ES start-up/reset
inline constexpr uint8_t kSequenceFirst = 1;  // first live sequence value
inline constexpr uint8_t kSequenceMax = 255;  // counter wraps 255 -> 1

inline constexpr uint32_t kNanosecondsPerMillisecond = 1'000'000U;
inline constexpr uint32_t kDefaultBagMs = 8;          // typical AFDX BAG
inline constexpr uint32_t kDefaultBurstFrames = 2;    // BAG jitter allowance
inline constexpr uint8_t kDefaultReorderWindow = 2;    // canonical {+0,+1,+2}
inline constexpr uint8_t kMaxReorderWindow = 32;       // mask-shift safety bound
inline constexpr uint32_t kMaxBurstFrames = 64;        // policy sanity bound

// The two independent redundant AFDX networks.
enum class Network : uint8_t {
    A = 0,
    B = 1,
};

// Final disposition handed to the receive stack.
enum class Disposition : uint8_t {
    Deliver = 0,          // New in-order frame: forward to application.
    DeliverReordered = 1, // New frame inside the reorder window.
    SuppressDuplicate = 2, // Redundant copy / retransmit: discard, do not deliver.
    Drop = 3,              // Policy violation or injection: discard and count.
};

// Reason for a disposition.
enum class Reason : uint8_t {
    Ok = 0,
    InvalidFrame,
    VlNotConfigured,      // VL id absent from the whitelist.
    PortMismatch,         // VL is bound to a different destination port.
    BagExceeded,          // BAG bucket exhausted by an over-burst.
    SequenceWindow,       // SN outside the accepted dedup/reorder window.
    DuplicateRedundant,   // Same (VL, SN) observed on the other network.
    DuplicateRetransmit,  // Same (VL, SN) already seen on this network.
    SequenceReset,        // SN=0 restart epoch established.
};

// Outcome of the sequence subsystem for one observation.
enum class SequenceOutcome : uint8_t {
    FirstSeen,
    InOrder,
    Reordered,
    DuplicateRedundant,
    DuplicateRetransmit,
    Reset,
    WindowViolation,
};

// Parsed frame descriptor supplied by the caller's Ethernet/UDP stack.
// The library never touches the raw wire buffer; the caller extracts the VL
// id (e.g. with extractVlIdFromDestinationMac), the UDP destination port,
// the one-byte AFDX sequence suffix and a monotonic timestamp.
struct Frame {
    uint16_t vl_id = 0;
    uint16_t dst_port = 0;
    Network network = Network::A;
    uint8_t sequence = kSequenceFirst;
    int64_t timestamp_ns = 0;
    uint32_t length = 0;
};

// Result of VlSecurityGate::inspect.
struct Verdict {
    Disposition disposition = Disposition::Drop;
    Reason reason = Reason::InvalidFrame;
    bool reordered = false;
    bool sequence_reset = false;
    const char* message = nullptr;

    bool accepted() const {
        return disposition == Disposition::Deliver ||
               disposition == Disposition::DeliverReordered;
    }
    bool duplicate() const { return disposition == Disposition::SuppressDuplicate; }
    bool dropped() const { return disposition == Disposition::Drop; }
};

// Stable textual names for logging / test output.
const char* toString(Network network);
const char* toString(Disposition disposition);
const char* toString(Reason reason);
const char* toString(SequenceOutcome outcome);

// ---------------------------------------------------------------------------
// AFDX destination-MAC / VL-id addressing helper.
//
// ARINC 664 Part 7 encodes the 16-bit VL identifier in the destination MAC:
//   +---------------------------+------------------+
//   | 32-bit integrator const   | 16-bit VL id     |
//   +---------------------------+------------------+
//   octets 0..3 (default 03 00 00 00)   octets 4..5 big-endian
// The first octet must have its group (multicast) and locally-administered
// bits set (low two bits == 11). The constant prefix is integrator-defined
// and therefore configurable.
// ---------------------------------------------------------------------------
struct MacAddressLayout {
    std::array<uint8_t, 4> constant_prefix{0x03U, 0x00U, 0x00U, 0x00U};
};

bool isValidAfdxDestinationMac(const uint8_t dst_mac[6],
                               const MacAddressLayout& layout = MacAddressLayout{});

bool extractVlIdFromDestinationMac(const uint8_t dst_mac[6], uint16_t& vl_id,
                                  const MacAddressLayout& layout = MacAddressLayout{});

void buildDestinationMac(uint16_t vl_id, uint8_t dst_mac[6],
                        const MacAddressLayout& layout = MacAddressLayout{});

// ---------------------------------------------------------------------------
// VL <-> destination-port whitelist.
// ---------------------------------------------------------------------------
struct PortBinding {
    uint16_t vl_id = 0;
    uint16_t dst_port = 0;
};

class Whitelist {
public:
    Whitelist() = default;
    explicit Whitelist(std::vector<PortBinding> bindings);

    // Adds a binding. Returns false when the VL is already bound to a
    // different port (the existing binding is kept).
    bool addBinding(uint16_t vl_id, uint16_t dst_port);

    // Inserts or replaces the port of a VL.
    void setBinding(uint16_t vl_id, uint16_t dst_port);

    bool removeVl(uint16_t vl_id);
    void clear();

    // Ok on exact (vl, port) match; VlNotConfigured for unknown VL;
    // PortMismatch when the VL maps to another port.
    Reason check(uint16_t vl_id, uint16_t dst_port) const;

    bool hasVl(uint16_t vl_id) const;
    bool portForVl(uint16_t vl_id, uint16_t& dst_port) const;

    std::size_t size() const { return bindings_.size(); }
    const std::vector<PortBinding>& bindings() const { return bindings_; }

private:
    const PortBinding* find(uint16_t vl_id) const;
    std::vector<PortBinding> bindings_;
};

// ---------------------------------------------------------------------------
// BAG traffic policing.
//
// A token bucket with one frame costing one BAG interval of credit:
// credit accrues at real elapsed time (integer nanoseconds), the bucket
// capacity is burst_frames * bag_interval, and a frame is admitted only when
// at least one interval of credit is available. Capacity > 1 models the
// ARINC 664 BAG jitter / bounded burst allowance; an over-burst frame is
// rejected and does not consume state.
// ---------------------------------------------------------------------------
struct BagPolicy {
    uint32_t bag_ms = kDefaultBagMs;       // BAG in milliseconds (1..128 typical)
    uint32_t burst_frames = kDefaultBurstFrames; // Max immediately-back-to-back frames.
};

class BagPolicer {
public:
    explicit BagPolicer(BagPolicy policy = BagPolicy{});

    // Advances the bucket and returns true when the frame at timestamp_ns
    // conforms to the BAG profile. Timestamps must be monotonic.
    bool allow(int64_t timestamp_ns);

    // Restores the cold-start full-bucket state.
    void reset();

    const BagPolicy& policy() const { return policy_; }
    // Current credit as a fraction of capacity (diagnostics only).
    double creditRatio() const;

    BagPolicer(const BagPolicer&) = default;
    BagPolicer& operator=(const BagPolicer&) = default;
    BagPolicer(BagPolicer&&) noexcept = default;
    BagPolicer& operator=(BagPolicer&&) noexcept = default;

private:
    BagPolicy policy_;
    int64_t bag_interval_ns_ = 0;
    int64_t capacity_ns_ = 0;
    int64_t balance_ns_ = 0;
    int64_t last_refill_ns_ = 0;
    bool started_ = false;
};

// Holds one independent BagPolicer per (VL, network). The two redundant
// channels each carry the full VL stream and are shaped independently.
class BagRegistry {
public:
    BagRegistry() = default;
    explicit BagRegistry(BagPolicy default_policy);

    void setDefaultPolicy(BagPolicy policy);
    void setPolicy(uint16_t vl_id, BagPolicy policy);

    bool allow(const Frame& frame);
    void resetVl(uint16_t vl_id);
    void resetAll();

private:
    struct PolicyEntry {
        uint16_t vl_id;
        BagPolicy policy;
    };
    struct PolicerEntry {
        uint16_t vl_id;
        Network network;
        BagPolicer policer;
    };

    BagPolicy policyFor(uint16_t vl_id) const;
    BagPolicer& policerFor(const Frame& frame);

    BagPolicy default_policy_{};
    std::vector<PolicyEntry> policy_overrides_;
    std::vector<PolicerEntry> policers_;
};

// ---------------------------------------------------------------------------
// Per-VL sequence tracking across the two redundant networks.
//
// The AFDX one-byte suffix SN is shared by the A/B copies of one VL frame.
// The tracker keeps a small modular history bitmap keyed by offset from the
// highest accepted SN, so it can:
//   * recognize the second network copy as a redundant duplicate,
//   * recognize same-network retransmissions,
//   * accept forward jumps and late fills inside reorder_window,
//   * reject SN jumps / stale SNs outside the window,
//   * re-baseline on the SN=0 reset marker.
// ---------------------------------------------------------------------------
struct SequenceConfig {
    uint8_t reorder_window = kDefaultReorderWindow;
};

struct SequenceResult {
    SequenceOutcome outcome = SequenceOutcome::WindowViolation;
    Reason reason = Reason::SequenceWindow;
    uint8_t highest_sn = 0;
    bool reset_epoch = false;
};

class VlSequenceTracker {
public:
    explicit VlSequenceTracker(SequenceConfig config = SequenceConfig{});

    SequenceResult observe(Network network, uint8_t sequence);
    void reset();
    void setReorderWindow(uint8_t window);

    bool started() const { return started_; }
    uint8_t highest() const { return high_sn_; }
    uint8_t reorderWindow() const { return window_; }

private:
    uint8_t window_;
    bool started_ = false;
    uint8_t high_sn_ = kSequenceFirst;
    uint64_t seen_any_ = 0;
    uint64_t seen_on_a_ = 0;
    uint64_t seen_on_b_ = 0;
};

// One VlSequenceTracker per configured/observed VL.
class SequenceRegistry {
public:
    explicit SequenceRegistry(SequenceConfig config = SequenceConfig{});

    SequenceResult observe(const Frame& frame);
    void setReorderWindow(uint8_t window);
    void resetVl(uint16_t vl_id);
    void resetAll();

    std::size_t vlCount() const { return states_.size(); }

private:
    struct State {
        uint16_t vl_id;
        VlSequenceTracker tracker;
    };

    SequenceConfig default_config_;
    std::vector<State> states_;

    VlSequenceTracker& trackerFor(uint16_t vl_id);
};

// ---------------------------------------------------------------------------
// Aggregated counters.
// ---------------------------------------------------------------------------
struct Statistics {
    uint64_t total = 0;
    uint64_t delivered = 0;
    uint64_t reordered = 0;
    uint64_t reset_epochs = 0;
    uint64_t duplicate_redundant = 0;
    uint64_t duplicate_retransmit = 0;
    uint64_t rejected_invalid = 0;
    uint64_t rejected_whitelist = 0;
    uint64_t rejected_bag = 0;
    uint64_t rejected_sequence = 0;

    void reset();
};

struct GateConfig {
    SequenceConfig sequence{};
    BagPolicy default_bag{};
};

// Facade combining whitelist, BAG policing and redundancy sequence checks.
// Instances are intended for a single receive task; external synchronization
// is required if called from multiple threads.
class VlSecurityGate {
public:
    explicit VlSecurityGate(GateConfig config = GateConfig{});

    Whitelist& whitelist() { return whitelist_; }
    const Whitelist& whitelist() const { return whitelist_; }

    void addBinding(uint16_t vl_id, uint16_t dst_port);
    void setBinding(uint16_t vl_id, uint16_t dst_port);
    void setBagPolicy(uint16_t vl_id, BagPolicy policy);
    void setSequenceWindow(uint8_t window);

    // Runs the full verification pipeline and updates all runtime state and
    // counters. Never throws for malformed policy data.
    Verdict inspect(const Frame& frame);

    // Stage-level entry points for stacks that compose their own pipeline.
    Reason checkWhitelist(const Frame& frame) const;
    bool checkBag(const Frame& frame);
    SequenceResult checkSequence(const Frame& frame);

    const Statistics& statistics() const { return stats_; }
    void resetStatistics();

    // Clears BAG buckets and sequence history while keeping whitelist and
    // policy configuration (used on link re-initialization).
    void resetRuntime();

private:
    GateConfig config_;
    Whitelist whitelist_;
    BagRegistry bag_;
    SequenceRegistry sequence_;
    Statistics stats_;
};

} // namespace afdx_guard
