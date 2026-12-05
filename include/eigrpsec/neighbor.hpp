// eigrpsec/neighbor.hpp - Anti-flap EIGRP adjacency state machine.
//
// Neighbor identity is (source IP address, AS Number, Virtual Router ID).
// Only packets that pass structural parsing, the RFC 1071 checksum and
// mandatory HMAC-SHA256 authentication may touch Hold Timer, K-values,
// Goodbye handling or adjacency state. State transitions:
//
//     Pending --(authenticated Hello, K1-K6/AS/VRID match)--> Up
//     Up      --(fresh authenticated Goodbye Hello)---------> Down
//     Up      --(hold timer expiry)------------------------> Down
//     Down    --(fresh authenticated matching Hello)-------> Up
//
// Init-flagged Updates and Goodbye Hellos must carry a control Sequence that
// advances the per-neighbor high-water mark; replayed (older/equal) control
// packets are rejected as STALE_SEQUENCE and never tear down an adjacency.
#pragma once

#include "eigrpsec/address.hpp"
#include "eigrpsec/authenticator.hpp"
#include "eigrpsec/kvalues.hpp"
#include "eigrpsec/keychain.hpp"
#include "eigrpsec/packet.hpp"
#include "eigrpsec/result.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace eigrpsec {

enum class NeighborState {
    Pending,
    Up,
    Down,
};

const char* neighborStateName(NeighborState state);

struct NeighborKey {
    IpAddress source;
    uint16_t asn = 0;
    uint16_t vrid = 0;

    bool operator<(const NeighborKey& other) const;
    bool operator==(const NeighborKey& other) const;
    std::string toString() const;
};

NeighborKey makeNeighborKey(const IpAddress& sourceAddress,
                            uint16_t asn,
                            uint16_t vrid);

struct NeighborContext {
    NeighborKey key;
    NeighborState state = NeighborState::Pending;

    // Last authenticated Parameters TLV values.
    KValues peerK;
    uint16_t lastHoldTimeSeconds = 15;
    uint64_t lastSeenMs = 0;
    uint64_t holdDeadlineMs = 0;

    // EIGRP header sequence/acknowledgement tracking.
    uint32_t lastPeerSequence = 0;
    uint32_t lastPeerAck = 0;
    uint32_t ourSentSequenceHigh = 0;

    // Monotonic high-water mark for state-changing control triggers
    // (Init Update / Goodbye Hello). Persists across Down/Up cycles so a
    // captured old Goodbye/Init cannot be replayed into a new adjacency.
    uint32_t triggerSequenceHigh = 0;
    bool triggerSequenceInitialized = false;

    // Conditional Receive (CR flag) mode sequence tracking.
    uint32_t crSequenceHigh = 0;
    bool crSequenceInitialized = false;

    // Authentication TLV Key Sequence metadata (HMAC-covered).
    uint32_t lastAuthKeySequence = 0;
    bool authKeySequenceInitialized = false;

    uint64_t acceptedPackets = 0;
    uint64_t routeUpdatePacketsAccepted = 0;
    uint64_t rejectedPackets = 0;

    RejectReason lastRejectReason = RejectReason::None;
    std::string lastRejectDetail;
    uint64_t lastRejectAtMs = 0;

    std::string lastEvent;
    uint64_t stateChangedAtMs = 0;
};

struct GuardConfig {
    uint16_t localAsn = 100;
    uint16_t localVrid = 0;
    bool requireVridMatch = true;
    KValues localK;
    AuthMode authMode = AuthMode::RequireSha256;
    uint16_t defaultHoldTimeSeconds = 15;
};

struct GuardDecision {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    std::string detail;
    NeighborKey key;
    NeighborState stateBefore = NeighborState::Pending;
    NeighborState stateAfter = NeighborState::Pending;
    std::string event;
    bool timerRefreshed = false;
    bool stateChanged = false;
};

class AdjacencyGuard {
public:
    explicit AdjacencyGuard(GuardConfig config = GuardConfig{});

    KeyChain& keyChain() { return keyChain_; }
    const KeyChain& keyChain() const { return keyChain_; }
    void addKey(Key key) { keyChain_.addKey(std::move(key)); }

    const GuardConfig& config() const { return config_; }
    void setLocalKValues(const KValues& kValues) { config_.localK = kValues; }

    GuardDecision handlePacket(const uint8_t* data, std::size_t length,
                               const IpAddress& sourceAddress, uint64_t nowMs);
    GuardDecision handlePacket(const std::vector<uint8_t>& packet,
                               const IpAddress& sourceAddress, uint64_t nowMs);

    // Records a reliable EIGRP sequence sent by this router to the neighbor so
    // incoming Ack fields can be validated.
    void noteOutgoingSequence(const NeighborKey& key, uint32_t sequence);

    // Sweeps hold timers; transitions expired Up neighbors to Down.
    std::size_t expireHoldTimers(uint64_t nowMs);

    const NeighborContext* findNeighbor(const NeighborKey& key) const;
    const std::map<NeighborKey, NeighborContext>& neighbors() const { return neighbors_; }
    std::size_t neighborCount() const { return neighbors_.size(); }

private:
    NeighborContext& contextFor(const NeighborKey& key);
    void recordRejection(NeighborContext& context, RejectReason reason,
                         const std::string& detail, uint64_t nowMs);

    GuardConfig config_;
    KeyChain keyChain_;
    std::map<NeighborKey, NeighborContext> neighbors_;
};

} // namespace eigrpsec
