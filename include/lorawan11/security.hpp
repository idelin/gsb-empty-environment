// Top-level MAC-layer security verification engine.
//
// MacSecurityEngine is the embeddable facade used by the network server MAC
// engine. It wires together MHDR/FHDR parsing, safe FCnt restoration, the
// anti-replay window and the separated forwarding/service MIC checks.
#pragma once

#include "lorawan11/crypto.hpp"
#include "lorawan11/fcnt.hpp"
#include "lorawan11/frame.hpp"
#include "lorawan11/join.hpp"
#include "lorawan11/types.hpp"

#include <cstddef>
#include <cstdint>

namespace lorawan11 {

// Integrity mode for an uplink session.
enum class MicMode : uint8_t {
    // LoRaWAN 1.1: 4-byte wire MIC = service half (SNwkSIntKey/B1) ||
    // forwarding half (FNwkSIntKey/B0). Both halves are checked separately.
    Dual11 = 0,
    // LoRaWAN 1.0.x (or 1.1-device/1.0-NS interop): one full 4-byte B0 CMAC
    // with the network integrity key (NwkSKey, or FNwkSIntKey in interop).
    LegacySingle = 1,
    // Forwarding-edge gate only: verify the FNwkSIntKey B0 half of a 1.1
    // uplink MIC before the frame is forwarded to the serving MAC engine.
    ForwardingOnly = 2,
};

struct UplinkOptions {
    // ConfFCnt / radio metadata bound into the 1.1 service B1 block.
    uint16_t confFcnt = 0;
    uint8_t txDr = 0;
    uint8_t txCh = 0;
    bool checkReplay = true;
};

// Result of one full verification pass. All boolean MIC flags are reported
// independently so the forwarding and service stages can be audited.
struct SecurityReport {
    Status status = Status::Ok;
    bool frameParsed = false;
    ParsedFrame frame;

    FCntDecision fcntDecision;
    uint32_t fcnt32 = 0;

    bool forwardingMicValid = false;  // FNwkSIntKey B0 half / legacy network MIC
    bool serviceMicValid = false;      // SNwkSIntKey B1 half
    bool legacyMicValid = false;      // full B0 MIC with the legacy key

    bool counterAccepted = false;
    const char* reason = "";

    bool ok() const { return status == Status::Ok; }
};

class MacSecurityEngine {
public:
    explicit MacSecurityEngine(std::size_t uplinkWindowSize = 32,
                               std::size_t downlinkWindowSize = 32);

    // Session configuration.
    void setProtocol(ProtocolVersion version);
    void setMicMode(MicMode mode);
    MicMode micMode() const { return micMode_; }
    ProtocolVersion protocol() const { return protocol_; }

    void setSessionKeys11(const SessionKeys11& keys);
    void setLegacyNetworkKey(const Key128& nwkSKey);
    bool hasSessionKeys11() const { return hasKeys11_; }
    bool hasLegacyKey() const { return hasLegacyKey_; }

    // Per-direction replay state (exposed for diagnostics / persistence).
    ReplayWindow& uplinkWindow() { return uplink_; }
    ReplayWindow& downlinkWindow() { return downlink_; }

    void resetCounters(uint32_t initialFcntUp = 0, uint32_t initialFcntDown = 0);

    // Verify an uplink PHYPayload (MHDR ... MIC). The MIC is authenticated
    // before the replay window is committed, so unauthenticated frames can
    // never poison counter state.
    SecurityReport verifyUplink(const uint8_t* frame, std::size_t length,
                                const UplinkOptions& options = {});
    SecurityReport verifyUplink(ByteView frame, const UplinkOptions& options = {});

    // Verify a downlink data PHYPayload: parse + FCntDown window + the
    // SNwkSIntKey (1.1) / NwkSKey (1.0) full B0 MIC with Dir=Downlink.
    SecurityReport verifyDownlink(const uint8_t* frame, std::size_t length);
    SecurityReport verifyDownlink(ByteView frame);

    // JoinAccept negotiation entry point. Parses the frame, optionally checks
    // the JoinAccept MIC with `joinMicKey` (JSIntKey for 1.1, AppKey for
    // 1.0; pass nullptr to skip), then runs the downgrade guard.
    JoinEvaluation processJoinAccept(DowngradeGuard& guard,
                                     const uint8_t* frame, std::size_t length,
                                     const Key128* joinMicKey = nullptr);
    JoinEvaluation processJoinAccept(DowngradeGuard& guard, ByteView frame,
                                     const Key128* joinMicKey = nullptr);

private:
    SecurityReport verifyDataDirection(const uint8_t* frame, std::size_t length,
                                       bool uplink, const UplinkOptions* options);

    ProtocolVersion protocol_ = ProtocolVersion::V1_1;
    MicMode micMode_ = MicMode::Dual11;
    SessionKeys11 keys11_{};
    bool hasKeys11_ = false;
    Key128 legacyKey_{};
    bool hasLegacyKey_ = false;

    ReplayWindow uplink_;
    ReplayWindow downlink_;
};

// Umbrella convenience for the JoinAccept downgrade guard with an explicit
// policy, used by tests and integrations that do not need the full engine.
JoinEvaluation checkJoinAcceptNegotiation(const uint8_t* frame, std::size_t length,
                                          const JoinNegotiationPolicy& policy,
                                          ProtocolVersion sessionVersion);

}  // namespace lorawan11
