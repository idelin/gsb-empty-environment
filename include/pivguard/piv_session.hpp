// PIV single-card session state machine and GENERAL AUTHENTICATE (INS=0x87)
// message handling.
//
// The session enforces the required ordering for the PIN-protected flow:
//
//   SELECT PIV AID (A0 00 00 03 08 00 00 10 00 01 00)
//     -> VERIFY PIN (INS=0x20, P2=0x80)
//     -> GENERAL AUTHENTICATE (INS=0x87, 7C {80 Witness? 81 Challenge})
//     -> response 7C {82 Response} verified via injected callback
//
// Slots 9A/9C/9D are PIN-protected and are refused unless the current session
// has a successful VERIFY and the PIN is not locked (retries != 0 / SW 69 83).
// Slot 9E (Card Authentication) is PIN-free and may run after SELECT only.
//
// The class is transport-agnostic: it builds command APDUs and consumes raw
// response APDUs; the host performs the PC/SC exchange and injects crypto.
#pragma once

#include "pivguard/apdu.hpp"
#include "pivguard/ber_tlv.hpp"
#include "pivguard/chuid.hpp"
#include "pivguard/crypto.hpp"
#include "pivguard/piv_policy.hpp"

#include <cstdint>
#include <string>

namespace pivguard {

// Parsed tag-0x7C dynamic authentication template.
struct GaTemplate {
    Bytes rawTemplate;                 // complete 7C TLV bytes
    std::vector<BerTlvNode> children;  // direct 80/81/82 children

    bool hasWitness = false;   // 0x80
    bool hasChallenge = false; // 0x81
    bool hasResponse = false;  // 0x82
    Bytes witness;             // 0x80 value
    Bytes challenge;          // 0x81 value
    Bytes response;            // 0x82 value
};

// Strictly parse a 7C template TLV (the GA response/command data body).
// Rejects BER structural errors and duplicate critical sub-tags.
VerifyResult parseGaTemplate(const Bytes& templateTlv, GaTemplate& out);

enum class SessionState {
    Idle,        // no successful SELECT
    Selected,    // PIV AID selected; PIN not (yet) verified
    PinVerified,  // VERIFY PIN succeeded in this session
    PinLocked,    // PIN blocked (retries exhausted or 69 83)
    GaVerified,   // last GA response passed callback verification
};

struct PinStatus {
    bool verified = false;
    bool locked = false;
    int retriesRemaining = -1;  // -1 = unknown / success (no counter)
};

struct PivSessionConfig {
    Bytes pivAid = pivDefaultAid();
    // Optional fixed "today" (YYYYMMDD) used by handleChuidResponse when the
    // caller does not pass an explicit date. 0 => system clock.
    std::uint32_t todayYyyymmdd = 0;
};

struct GaRequest {
    std::uint8_t algorithmId = 0x07;  // P1: 0x07 RSA-2048 / 0x11 P-256 / 0x14 P-384
    std::uint8_t keyReference = 0x9A; // P2: 9A / 9C / 9D / 9E
    bool mutual = false;             // true => emit 80 Witness alongside 81 Challenge
    Bytes witness;                   // 80 value (required when mutual)
    Bytes challenge;                 // 81 value (always required)
};

struct GaOutcome {
    std::uint8_t algorithmId = 0;
    std::uint8_t keyReference = 0;
    bool mutual = false;
    Bytes challenge;
    Bytes witness;
    Bytes transcript;  // canonical bytes passed to the verifier
    Bytes responseSignature;  // 82 value
};

// Canonical bytes signed by the card inside the 7C template: the concatenation
// of the encoded 0x80 Witness (if mutual) and 0x81 Challenge TLVs in order.
// This is exactly the transcript passed to GaResponseVerifier.
Bytes buildGaTranscript(const GaRequest& request);

class PivSession {
public:
    explicit PivSession(PivSessionConfig config = {});

    // Reset all session state (new card / new reader session). A configured
    // custom AID is retained.
    void reset();

    SessionState state() const noexcept { return state_; }
    const PinStatus& pin() const noexcept { return pin_; }
    const Bytes& selectedAid() const noexcept { return config_.pivAid; }
    bool gaPending() const noexcept { return gaPending_; }
    const GaRequest& pendingRequest() const { return pendingRequest_; }

    // ---- Step 1: SELECT PIV AID ----
    Bytes buildSelectAidCommand() const;
    VerifyResult handleSelectResponse(const Bytes& responseApdu);

    // ---- Step 2: VERIFY PIN (INS=0x20) ----
    Bytes buildVerifyPinCommand(const std::string& pin) const;
    VerifyResult handleVerifyResponse(const Bytes& responseApdu);

    // ---- CHUID retrieval/verification (can follow SELECT) ----
    Bytes buildGetChuidCommand() const;
    VerifyResult handleChuidResponse(const Bytes& responseApdu,
                                     const ChuidSignatureVerifier& verifier,
                                     ChuidDocument* document = nullptr,
                                     std::uint32_t todayYyyymmdd = 0);

    // ---- Step 3: GENERAL AUTHENTICATE (INS=0x87) ----
    // Validates state + P1/P2 policy, builds the 7C command APDU and records
    // the pending challenge/witness transcript. The host transports the command
    // over PC/SC and feeds the response to handleGeneralAuthenticateResponse.
    VerifyResult beginGeneralAuthenticate(const GaRequest& request,
                                          Bytes& commandApdu);

    // Parse/verify the GA response APDU using the injected crypto callback.
    VerifyResult handleGeneralAuthenticateResponse(
        const Bytes& responseApdu, const GaResponseVerifier& verifier,
        GaOutcome* outcome = nullptr);

    // Policy + state gate shared by all slot operations.
    VerifyResult ensureSlotAllowed(std::uint8_t algorithmId,
                                    std::uint8_t keyReference) const;

private:
    PivSessionConfig config_;
    SessionState state_ = SessionState::Idle;
    PinStatus pin_;

    bool gaPending_ = false;
    GaRequest pendingRequest_;
    Bytes pendingTranscript_;  // canonical 80/81 TLV body inside 7C
};

}  // namespace pivguard
