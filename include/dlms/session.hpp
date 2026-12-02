#pragma once

// HlsGmacSession: offline verification of the complete DLMS/COSEM
// HLS-GMAC (Mechanism 5) four-step mutual authentication and of protected
// APDU transactions.
//
// State machine:
//
//   Created --ingestAarq(Pass 1, 0x60)--> AarqValidated
//   AarqValidated --ingestAare(Pass 2, 0x61)--> AareValidated
//   AareValidated --ingestPass3(glo_actionRequest 0xCB, f(StoC))--> Pass3Verified
//   Pass3Verified --ingestPass4(glo_actionResponse 0xCF, f(CtoS))--> Authenticated
//
// No protected OBIS write/action request is released through
// authorizeClientRequest() before the Authenticated state. Every global frame
// additionally passes Security Control policy checks, the persistent
// monotonic IC tracker and the caller-injected AES-GCM callback.

#include "dlms/aarq.hpp"
#include "dlms/crypto.hpp"
#include "dlms/ic_tracker.hpp"
#include "dlms/security.hpp"

#include <cstdint>
#include <optional>

namespace dlms {

enum class HlsPhase {
    Created,
    AarqValidated,
    AareValidated,
    Pass3Verified,
    Authenticated
};

const char* hls_phase_name(HlsPhase phase);

struct SecurityPolicy {
    // Every accepted protected frame must carry the authentication bit.
    bool require_authentication = true;
    // The deployment policy for breaker/control traffic requires
    // authenticated encryption; an auth-only SC is a downgrade and is blocked.
    bool require_encryption = true;
};

struct SessionConfig {
    // Expected binding tuple. Titles may be left empty to learn them from
    // the AARQ; when provided they are cross-checked against the messages.
    Bytes client_title;  // 8-byte sender System Title of the client
    Bytes server_title;  // 8-byte responder System Title of the server
    std::uint8_t suite = 0;  // Security Suite 0/1/2 (must match SC low nibble)

    Bytes authentication_key;  // AK: used for f(StoC)/f(CtoS) GMAC tags and AAD
    Bytes encryption_key;      // EK: AES-GCM key for frame payloads; empty -> AK

    SecurityPolicy policy;

    // Optional persistent IC store; nullptr uses an in-memory store.
    IcPersistence* persistence = nullptr;

    // Required AES-GCM/GMAC verification callback.
    GcmOpenCallback gcm_open;

    // Reject CtoS == StoC (spec: identical challenges must abort the AA).
    bool reject_equal_challenges = true;
};

// Information returned for an authorized protected client request.
struct AuthorizedClientRequest {
    std::uint8_t apdu_tag = 0;          // outer glo tag (0xCB ...)
    std::uint8_t security_control = 0;  // raw SC byte
    std::uint32_t ic = 0;
    std::uint16_t class_id = 0;         // inner ACTION_REQUEST class id
    Bytes obis;                         // 6-byte instance id / OBIS
    std::uint8_t method_id = 0;
    Bytes inner_apdu;                   // decrypted/verified inner APDU
    Bytes action_parameters;            // raw A-XDR parameters
};

struct PassVerification {
    std::uint8_t security_control = 0;
    std::uint32_t ic = 0;
    Bytes challenge;        // challenge whose f() tag was checked
    Bytes token;             // 17-byte SC||IC||T token
    Bytes tag;               // 12-byte T
};

class HlsGmacSession {
public:
    explicit HlsGmacSession(SessionConfig config);

    // Pass 1: parse and validate AARQ (context OID, mechanism OID, titles,
    // CtoS challenge).
    Status ingest_aarq(ByteView apdu);

    // Pass 2: parse and validate AARE (context OID, result, responder title,
    // mechanism OID, StoC challenge) and bind it to the AARQ.
    Status ingest_aare(ByteView apdu);

    // Pass 3: verify the client's glo_actionRequest (0xCB) carrying the
    // 17-byte `SC||IC||f(StoC)` token (reply_to_HLS_authentication).
    Status ingest_pass3(ByteView frame);

    // Pass 4: verify the server's glo_actionResponse (0xCF) carrying the
    // 17-byte `SC||IC||f(CtoS)` token. Completes mutual authentication.
    Status ingest_pass4(ByteView frame);

    // Verify and authorize a protected client OBIS write/action request
    // (e.g. a glo_actionRequest 0xCB targeting the disconnect control).
    // Returns AuthIncomplete until both Pass 3 and Pass 4 are verified.
    Result<AuthorizedClientRequest> authorize_client_request(ByteView frame);

    HlsPhase phase() const { return phase_; }
    bool authenticated() const { return phase_ == HlsPhase::Authenticated; }

    const Bytes& client_title() const { return client_title_; }
    const Bytes& server_title() const { return server_title_; }
    const Bytes& ctos() const { return ctos_; }
    const Bytes& stoc() const { return stoc_; }

    const AarqMessage* aarq() const { return aarq_.has_value() ? &*aarq_ : nullptr; }
    const AareMessage* aare() const { return aare_.has_value() ? &*aare_ : nullptr; }

    IcTracker& ic_tracker() { return ic_tracker_; }
    const IcTracker& ic_tracker() const { return ic_tracker_; }

    const SessionConfig& config() const { return config_; }

    // Reverts the session to Created while retaining the IC tracker and its
    // persisted high-water marks (used by tests / re-association on the same
    // security context).
    void reset_authentication();

private:
    // Shared pipeline for a protected frame in a known direction. On success
    // returns the parsed frame and the decrypted inner APDU. Does NOT commit
    // the IC (caller commits after all checks).
    Status verify_protected_frame(ByteView frame, Direction direction,
                                  std::uint8_t expected_tag,
                                  const Bytes& sender_title,
                                  GloFrame& out_frame, Bytes& inner_apdu);

    IcScope make_scope() const;
    Status ensure_keys_and_callback() const;

    SessionConfig config_;
    IcTracker ic_tracker_;
    HlsPhase phase_ = HlsPhase::Created;

    Bytes client_title_;
    Bytes server_title_;
    Bytes ctos_;
    Bytes stoc_;

    std::optional<AarqMessage> aarq_;
    std::optional<AareMessage> aare_;

    std::optional<PassVerification> pass3_;
    std::optional<PassVerification> pass4_;
};

}  // namespace dlms
