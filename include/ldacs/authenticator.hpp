#pragma once

#include <cstdint>
#include <map>
#include <memory>

#include "ldacs/common.hpp"
#include "ldacs/frame.hpp"
#include "ldacs/handover.hpp"
#include "ldacs/session.hpp"

namespace ldacs {

// Deployment role of the host embedding this library. The cryptographic
// pipeline is symmetric; the role only documents the provisioning pattern
// (one session per aircraft on a GS, one own session on the aircraft).
enum class Role : uint8_t {
    GroundStation,
    Aircraft
};

struct SealResult {
    Bytes frame;
    AuthError error = AuthError::Ok;

    bool ok() const { return error == AuthError::Ok; }
};

struct VerifyOutcome {
    AuthError error = AuthError::Ok;
    ParsedFrame frame;                 // parsed header + wire payload + tag
    Bytes plaintext;                   // opened DCH plaintext; equals payload for control
    bool handoverCommand = false;      // an authenticated HO command was accepted
    HandoverCommand handover;          // decoded HO command

    bool ok() const { return error == AuthError::Ok; }
    const char* errorMessage() const { return errorString(error); }
};

// Main embeddable facade: frame protection, verification, replay protection
// and handover session state for all registered aircraft.
class LdacsAuthenticator {
public:
    explicit LdacsAuthenticator(Role role, uint16_t localGsId = 0);

    // Provision (or replace) the MAKE session/profile for an aircraft.
    void addAircraft(const AircraftProfile& profile);
    bool hasAircraft(uint32_t icaoAddress) const;
    size_t aircraftCount() const;

    AircraftSession* session(uint32_t icaoAddress);
    const AircraftSession* session(uint32_t icaoAddress) const;

    // Protect a control-plane frame (BCCH/CCCH/DCCH) with HMAC-SHA-256.
    // The header's payloadLength is set from `payload`; security flags are
    // forced to authenticated/non-encrypted.
    SealResult sealControl(FrameHeader header, const Bytes& payload) const;

    // Protect a DCH user-plane frame with AES-128-GCM. The header type is
    // forced to DCH and the authenticated+encrypted flags are set.
    SealResult sealData(FrameHeader header, const Bytes& plaintext) const;

    // Build an authenticated BCCH/DCCH handover command frame.
    SealResult sealHandoverCommand(FrameHeader header,
                                 const HandoverCommand& command) const;

    // Parse, authenticate, replay-check and apply handover policy to a raw
    // received frame. State (replay window / handover) is only mutated after
    // successful cryptographic verification.
    VerifyOutcome verify(const Bytes& rawFrame);

    // Host-driven handover transitions after the radio link has switched.
    AuthError completeHandover(uint32_t icaoAddress, uint16_t targetGsId,
                             uint8_t targetChannelId);
    AuthError cancelHandover(uint32_t icaoAddress);

    Role role() const { return role_; }
    uint16_t localGsId() const { return localGsId_; }

private:
    AircraftSession* findSession(uint32_t icaoAddress);
    const AircraftSession* findSession(uint32_t icaoAddress) const;

    VerifyOutcome verifyAuthenticated(ParsedFrame parsed);

    Role role_;
    uint16_t localGsId_;
    std::map<uint32_t, std::unique_ptr<AircraftSession>> sessions_;
};

} // namespace ldacs
