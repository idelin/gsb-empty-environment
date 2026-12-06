#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "s2/ccm.hpp"
#include "s2/ctr_drbg.hpp"
#include "s2/error.hpp"
#include "s2/security_level.hpp"
#include "s2/s2_frame.hpp"

namespace s2 {

enum class SpanState : std::uint8_t {
    NoSpan = 0,
    WaitNonceReport = 1,
    SpanEstablished = 2
};

enum class MpanState : std::uint8_t {
    Absent = 0,
    Synchronizing = 1,
    Established = 2
};

struct S2FrameInfo {
    FrameKind kind = FrameKind::Unicast;
    SecurityLevel level = SecurityLevel::Unauthenticated;
    std::uint32_t home_id = 0;
    std::uint8_t source_node = 0;
    std::uint8_t destination_node = 0;
    std::uint8_t sequence = 0;
    bool span_resynchronized = false;
    bool mpan_resynchronized = false;
    bool mos = false;
    std::uint8_t mgrp = 0;
};

struct MulticastSealOptions {
    SecurityLevel level = SecurityLevel::AccessControl;
    bool mos = false;
    std::optional<MpanExtensionValue> new_mpan;
};

struct S2EndpointConfig {
    std::uint32_t home_id = 0;
    std::uint8_t local_node = 0;
    SecurityLevel required_level = SecurityLevel::Unauthenticated;
    std::uint8_t sequence_window_size = 32;
};

class S2Endpoint {
public:
    explicit S2Endpoint(S2EndpointConfig config);

    S2Status setKey(SecurityLevel level, const Aes128Key& key);
    bool hasKey(SecurityLevel level) const;

    void setRequiredLevel(SecurityLevel level);
    SecurityLevel requiredLevel() const;
    S2Status raiseRequiredLevel(SecurityLevel level);

    S2Status startUnicastSpan(std::uint8_t sender, std::uint8_t receiver);
    S2Status completeUnicastSpan(std::uint8_t sender, std::uint8_t receiver,
                                 const SpanEntropy& span, SecurityLevel level);
    S2Status installUnicastSpan(std::uint8_t sender, std::uint8_t receiver,
                                const SpanEntropy& span, SecurityLevel level);
    S2Status restartUnicastSpan(std::uint8_t sender, std::uint8_t receiver);
    S2Status clearUnicastSpan(std::uint8_t sender, std::uint8_t receiver);
    SpanState unicastSpanState(std::uint8_t sender, std::uint8_t receiver) const;
    void setUnicastTxSequence(std::uint8_t sender, std::uint8_t receiver,
                              std::uint8_t sequence);
    std::uint8_t unicastTxSequence(std::uint8_t sender, std::uint8_t receiver) const;

    S2Status installMpan(std::uint8_t owner, std::uint8_t group,
                         const MpanInnerState& state, SecurityLevel level);
    S2Status beginMpanRenegotiation(std::uint8_t owner, std::uint8_t group);
    S2Status completeMpanRenegotiation(std::uint8_t owner, std::uint8_t group,
                                       const MpanInnerState& state, SecurityLevel level);
    MpanState mpanState(std::uint8_t owner, std::uint8_t group) const;
    void setMulticastTxSequence(std::uint8_t owner, std::uint8_t group,
                                std::uint8_t sequence);
    std::uint8_t multicastTxSequence(std::uint8_t owner, std::uint8_t group) const;

    S2Status sealUnicast(std::uint8_t peer, SecurityLevel level, ByteSpan plaintext,
                         ByteVector& wire, std::uint8_t* used_sequence = nullptr);
    S2Status sealUnicastResync(std::uint8_t peer, SecurityLevel level,
                               const SpanEntropy& new_span, ByteSpan plaintext,
                               ByteVector& wire, std::uint8_t* used_sequence = nullptr);
    S2Status sealMulticast(std::uint8_t group, SecurityLevel level, ByteSpan plaintext,
                           ByteVector& wire,
                           const MulticastSealOptions& options = MulticastSealOptions{},
                           std::uint8_t* used_sequence = nullptr);

    S2Status openFrame(ByteSpan wire, ByteVector& plaintext, S2FrameInfo* info = nullptr);

    struct UnicastDiagnostics {
        SpanState state = SpanState::NoSpan;
        SecurityLevel high_water = SecurityLevel::Unauthenticated;
        std::uint8_t tx_sequence = 0;
        std::uint8_t rx_newest = 0;
        std::uint32_t rx_bitmap = 0;
        bool drbg_ready = false;
    };

    struct MulticastDiagnostics {
        MpanState state = MpanState::Absent;
        SecurityLevel high_water = SecurityLevel::Unauthenticated;
        std::uint8_t tx_sequence = 0;
        std::uint8_t rx_newest = 0;
        std::uint32_t rx_bitmap = 0;
        bool drbg_ready = false;
        bool mos_pending = false;
        std::uint64_t generation = 0;
    };

    bool unicastDiagnostics(std::uint8_t sender, std::uint8_t receiver,
                            UnicastDiagnostics& diagnostics) const;
    bool multicastDiagnostics(std::uint8_t owner, std::uint8_t group,
                               MulticastDiagnostics& diagnostics) const;

private:
    using NodePair = std::pair<std::uint8_t, std::uint8_t>;

    struct UnicastSession {
        std::uint8_t sender = 0;
        std::uint8_t receiver = 0;
        SpanState span_state = SpanState::NoSpan;
        SecurityLevel high_water = SecurityLevel::Unauthenticated;
        SpanEntropy span{};
        CtrDrbgAes128 drbg;
        SequenceWindow8 rx_window{32};
        std::uint8_t tx_sequence = 0;
        std::uint64_t generation = 0;
    };

    struct MulticastSession {
        std::uint8_t owner = 0;
        std::uint8_t group = 0;
        MpanState mpan_state = MpanState::Absent;
        SecurityLevel high_water = SecurityLevel::Unauthenticated;
        MpanInnerState mpan{};
        CtrDrbgAes128 drbg;
        SequenceWindow8 rx_window{32};
        std::uint8_t tx_sequence = 0;
        bool mos_pending = false;
        std::uint64_t generation = 0;
    };

    UnicastSession* findUnicast(std::uint8_t sender, std::uint8_t receiver);
    MulticastSession* findMulticast(std::uint8_t owner, std::uint8_t group);

    ByteVector buildSpanSeed(std::uint8_t sender, std::uint8_t receiver,
                              const SpanEntropy& span, SecurityLevel level) const;
    ByteVector buildMpanSeed(std::uint8_t owner, std::uint8_t group,
                             const MpanInnerState& state, SecurityLevel level) const;

    S2Status seedSpanDrbg(UnicastSession& session, SecurityLevel level);
    S2Status seedMpanDrbg(MulticastSession& session, SecurityLevel level);
    S2Status selectKey(SecurityLevel level, Aes128Key& key) const;
    S2Status checkLevelPolicy(SecurityLevel candidate, SecurityLevel high_water) const;

    S2Status sealUnicastInternal(std::uint8_t peer, SecurityLevel level,
                                 const SpanEntropy* resync_span, ByteSpan plaintext,
                                 ByteVector& wire, std::uint8_t* used_sequence);
    S2Status openUnicast(const ParsedS2Frame& frame, ByteVector& plaintext,
                         S2FrameInfo* info);
    S2Status openMulticast(const ParsedS2Frame& frame, std::uint8_t group,
                           ByteVector& plaintext, S2FrameInfo* info);

    S2EndpointConfig config_;
    std::array<Aes128Key, 3> keys_{};
    std::array<bool, 3> key_configured_{};
    std::map<NodePair, UnicastSession> unicast_sessions_;
    std::map<NodePair, MulticastSession> multicast_sessions_;
};

}  // namespace s2
