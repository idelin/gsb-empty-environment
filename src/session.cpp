#include "dlms/auth/session.hpp"

#include <algorithm>

namespace dlms {
namespace auth {

Bytes build_authentication_proof_input(std::uint8_t raw_security_control,
                                       std::uint32_t invocation_counter,
                                       const Bytes& challenge) {
    Bytes input;
    input.reserve(1 + 4 + challenge.size());
    input.push_back(raw_security_control);
    Bytes counter = write_u32_be(invocation_counter);
    input.insert(input.end(), counter.begin(), counter.end());
    input.insert(input.end(), challenge.begin(), challenge.end());
    return input;
}

HlsGmacSession::HlsGmacSession(SessionConfig config)
    : config_(std::move(config)) {
    if (!config_.counter_store) {
        config_.counter_store = std::make_shared<MemoryInvocationCounterStore>();
    }
    counter_store_ = config_.counter_store;

    if (!config_.open_gcm) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "An AES-GCM open callback must be injected");
    } else if (!config_.compute_gmac) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "A GMAC compute callback must be injected");
    } else if (config_.authentication_key.empty()) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "Authentication Key must not be empty");
    } else if (config_.encryption_key.empty()) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "Encryption Key must not be empty");
    } else if ((config_.suite == SecuritySuite::Suite0 ||
                config_.suite == SecuritySuite::Suite1) &&
               config_.encryption_key.size() != 16) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "Suite 0 and Suite 1 require a 16-byte AES key");
    } else if (config_.suite == SecuritySuite::Suite2 &&
               config_.encryption_key.size() != 32) {
        configuration_status_ = Status::failure(
            ErrorCode::InvalidConfiguration,
            "Suite 2 uses a 32-byte key in this library");
    }
}

Status HlsGmacSession::require_configured() const {
    return configuration_status_;
}

Status HlsGmacSession::require_role(SessionRole expected) const {
    if (config_.role != expected) {
        return Status::failure(
            ErrorCode::InvalidState,
            "This authentication step is not valid for the configured session role");
    }
    return Status::success();
}

Status HlsGmacSession::fail(Status status) {
    phase_ = SessionPhase::Failed;
    return status;
}

Result<Bytes> HlsGmacSession::create_client_aarq(const Bytes& cto_s) {
    Status configured = require_configured();
    if (!configured) {
        return Result<Bytes>(configured);
    }
    Status role = require_role(SessionRole::Client);
    if (!role) {
        return Result<Bytes>(role);
    }
    if (phase_ != SessionPhase::Uninitialized) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidState, "Client AARQ is only valid in the uninitialized phase");
    }
    if (!challenge_length_is_valid(cto_s, config_.association_policy)) {
        if (cto_s.size() < config_.association_policy.minimum_challenge_length) {
            return Result<Bytes>::failure(
                ErrorCode::ChallengeTooShort, "CtoS challenge must be at least 8 bytes");
        }
        return Result<Bytes>::failure(
            ErrorCode::ChallengeTooLong, "CtoS challenge must not exceed 64 bytes");
    }

    Aarq aarq;
    aarq.application_context = config_.association_policy.expected_application_context;
    aarq.mechanism_name = config_.association_policy.expected_mechanism;
    aarq.sender_system_title = config_.client_system_title;
    aarq.receiver_system_title = config_.server_system_title;
    aarq.cto_s = cto_s;
    cto_s_ = cto_s;
    phase_ = SessionPhase::ClientAwaitingAare;
    return Result<Bytes>::success(build_aarq(aarq));
}

Result<Bytes> HlsGmacSession::accept_server_aare(const Bytes& aare) {
    Status configured = require_configured();
    if (!configured) {
        return Result<Bytes>(configured);
    }
    Status role = require_role(SessionRole::Client);
    if (!role) {
        return Result<Bytes>(role);
    }
    if (phase_ != SessionPhase::ClientAwaitingAare) {
        return Result<Bytes>::failure(
            ErrorCode::PassOrderViolation,
            "AARE must follow the client AARQ before Pass 3");
    }

    auto parsed = parse_aare(aare, config_.association_policy);
    if (!parsed) {
        return Result<Bytes>(fail(parsed.status));
    }
    if (config_.enforce_configured_titles &&
        parsed->sender_system_title != config_.server_system_title) {
        return Result<Bytes>(fail(Status::failure(
            ErrorCode::BadSystemTitle,
            "AARE responding System Title does not match the configured server title")));
    }
    if (parsed->receiver_system_title &&
        *parsed->receiver_system_title != config_.client_system_title) {
        return Result<Bytes>(fail(Status::failure(
            ErrorCode::BadSystemTitle,
            "AARE receiver System Title does not match the configured client title")));
    }

    sto_c_ = parsed->sto_c;
    phase_ = SessionPhase::ClientAwaitingPass4;
    return Result<Bytes>::success(sto_c_);
}

Result<SecurityControl> HlsGmacSession::decode_and_enforce_control(
    std::uint8_t raw_security_control) const {
    auto decoded = decode_security_control(raw_security_control);
    if (!decoded) {
        return decoded;
    }
    if (decoded->suite != config_.suite) {
        return Result<SecurityControl>::failure(
            ErrorCode::SecuritySuiteMismatch,
            "Protected frame security suite does not match the association");
    }
    Status policy = enforce_security_policy(decoded.value, config_.security_policy);
    if (!policy) {
        return Result<SecurityControl>(policy);
    }
    return decoded;
}

Result<Tag12> HlsGmacSession::compute_proof(
    const Bytes& challenge, std::uint8_t raw_security_control,
    std::uint32_t invocation_counter) const {
    auto control = decode_and_enforce_control(raw_security_control);
    if (!control) {
        return Result<Tag12>(control.status);
    }
    if (!control->authenticated) {
        return Result<Tag12>::failure(
            ErrorCode::AuthenticationBitRequired,
            "HLS-GMAC proof must be bound to an authenticated Security Control");
    }
    if (invocation_counter == UINT32_MAX) {
        return Result<Tag12>::failure(
            ErrorCode::InvocationCounterExhausted,
            "HLS-GMAC proof cannot use Invocation Counter 0xFFFFFFFF");
    }
    if (!challenge_length_is_valid(challenge, config_.association_policy)) {
        return Result<Tag12>::failure(
            ErrorCode::ChallengeTooShort, "HLS-GMAC challenge has an invalid length");
    }

    GmacRequest request;
    request.suite = config_.suite;
    request.authentication_key = config_.authentication_key;
    request.input = build_authentication_proof_input(
        raw_security_control, invocation_counter, challenge);

    Tag12 tag{};
    if (!config_.compute_gmac(request, tag)) {
        return Result<Tag12>::failure(
            ErrorCode::CryptoFailure, "Injected GMAC callback rejected the proof input");
    }
    return Result<Tag12>::success(tag);
}

Status HlsGmacSession::verify_proof(
    const Tag12& proof, const Bytes& challenge, std::uint8_t raw_security_control,
    std::uint32_t invocation_counter, Direction direction) {
    auto expected = compute_proof(challenge, raw_security_control, invocation_counter);
    if (!expected) {
        return expected.status;
    }
    if (!constant_time_equal(proof.data(), expected->data(), proof.size())) {
        return fail(Status::failure(
            ErrorCode::ProofMismatch,
            "HLS-GMAC bidirectional challenge response did not verify"));
    }

    auto key = counter_key(direction);
    std::optional<std::uint32_t> last_used;
    Status checked = check_invocation_counter(
        *counter_store_, key, invocation_counter, last_used);
    if (!checked) {
        return checked;
    }
    Status saved = counter_store_->save(key, invocation_counter);
    if (!saved) {
        return fail(Status::failure(
            ErrorCode::PersistenceFailure,
            "Unable to persist the authenticated Invocation Counter"));
    }
    return Status::success();
}

Result<Tag12> HlsGmacSession::create_client_pass3(
    std::uint8_t raw_security_control, std::uint32_t invocation_counter) {
    Status configured = require_configured();
    if (!configured) {
        return Result<Tag12>(configured);
    }
    Status role = require_role(SessionRole::Client);
    if (!role) {
        return Result<Tag12>(role);
    }
    if (phase_ != SessionPhase::ClientAwaitingPass4) {
        return Result<Tag12>::failure(
            ErrorCode::PassOrderViolation,
            "Pass 3 f(StoC) requires a verified AARE and server challenge");
    }
    auto proof = compute_proof(sto_c_, raw_security_control, invocation_counter);
    if (!proof) {
        return proof;
    }
    client_proof_verified_ = true;
    return proof;
}

Status HlsGmacSession::accept_server_pass4(
    const Tag12& proof, std::uint8_t raw_security_control,
    std::uint32_t invocation_counter) {
    Status configured = require_configured();
    if (!configured) {
        return configured;
    }
    Status role = require_role(SessionRole::Client);
    if (!role) {
        return role;
    }
    if (phase_ != SessionPhase::ClientAwaitingPass4 || !client_proof_verified_) {
        return fail(Status::failure(
            ErrorCode::PassOrderViolation,
            "Pass 4 f(CtoS) cannot precede a verified Pass 3"));
    }

    Status checked = verify_proof(
        proof, cto_s_, raw_security_control, invocation_counter,
        Direction::ServerToClient);
    if (!checked) {
        return checked;
    }
    server_proof_verified_ = true;
    if (both_proofs_verified()) {
        phase_ = SessionPhase::Authenticated;
    }
    return Status::success();
}

Result<Bytes> HlsGmacSession::accept_client_aarq(const Bytes& aarq,
                                                 const Bytes& sto_c) {
    Status configured = require_configured();
    if (!configured) {
        return Result<Bytes>(configured);
    }
    Status role = require_role(SessionRole::Server);
    if (!role) {
        return Result<Bytes>(role);
    }
    if (phase_ != SessionPhase::Uninitialized) {
        return Result<Bytes>::failure(
            ErrorCode::InvalidState, "Server AARQ is only valid in the uninitialized phase");
    }
    if (!challenge_length_is_valid(sto_c, config_.association_policy)) {
        if (sto_c.size() < config_.association_policy.minimum_challenge_length) {
            return Result<Bytes>::failure(
                ErrorCode::ChallengeTooShort, "StoC challenge must be at least 8 bytes");
        }
        return Result<Bytes>::failure(
            ErrorCode::ChallengeTooLong, "StoC challenge must not exceed 64 bytes");
    }

    auto parsed = parse_aarq(aarq, config_.association_policy);
    if (!parsed) {
        return Result<Bytes>(fail(parsed.status));
    }
    if (config_.enforce_configured_titles &&
        parsed->sender_system_title != config_.client_system_title) {
        return Result<Bytes>(fail(Status::failure(
            ErrorCode::BadSystemTitle,
            "AARQ calling System Title does not match the configured client title")));
    }
    if (parsed->receiver_system_title &&
        *parsed->receiver_system_title != config_.server_system_title) {
        return Result<Bytes>(fail(Status::failure(
            ErrorCode::BadSystemTitle,
            "AARQ receiver System Title does not match the configured server title")));
    }

    cto_s_ = parsed->cto_s;
    sto_c_ = sto_c;
    phase_ = SessionPhase::ServerAwaitingPass3;

    Aare response;
    response.application_context = config_.association_policy.expected_application_context;
    response.mechanism_name = config_.association_policy.expected_mechanism;
    response.sender_system_title = config_.server_system_title;
    response.receiver_system_title = config_.client_system_title;
    response.sto_c = sto_c;
    return Result<Bytes>::success(build_aare(response));
}

Status HlsGmacSession::accept_client_pass3(
    const Tag12& proof, std::uint8_t raw_security_control,
    std::uint32_t invocation_counter) {
    Status configured = require_configured();
    if (!configured) {
        return configured;
    }
    Status role = require_role(SessionRole::Server);
    if (!role) {
        return role;
    }
    if (phase_ != SessionPhase::ServerAwaitingPass3) {
        return fail(Status::failure(
            ErrorCode::PassOrderViolation,
            "Pass 3 f(StoC) is not valid in the current server phase"));
    }

    Status checked = verify_proof(
        proof, sto_c_, raw_security_control, invocation_counter,
        Direction::ClientToServer);
    if (!checked) {
        return checked;
    }
    client_proof_verified_ = true;
    phase_ = SessionPhase::ServerAwaitingPass4;
    return Status::success();
}

Result<Tag12> HlsGmacSession::create_server_pass4(
    std::uint8_t raw_security_control, std::uint32_t invocation_counter) {
    Status configured = require_configured();
    if (!configured) {
        return Result<Tag12>(configured);
    }
    Status role = require_role(SessionRole::Server);
    if (!role) {
        return Result<Tag12>(role);
    }
    if (phase_ != SessionPhase::ServerAwaitingPass4 || !client_proof_verified_) {
        return Result<Tag12>::failure(
            ErrorCode::PassOrderViolation,
            "Pass 4 f(CtoS) cannot be produced before Pass 3 verifies");
    }
    auto proof = compute_proof(cto_s_, raw_security_control, invocation_counter);
    if (!proof) {
        return proof;
    }
    server_proof_verified_ = true;
    if (both_proofs_verified()) {
        phase_ = SessionPhase::Authenticated;
    }
    return proof;
}

InvocationCounterKey HlsGmacSession::counter_key(Direction direction) const {
    InvocationCounterKey key;
    if (direction == Direction::ClientToServer) {
        key.sender_system_title = config_.client_system_title;
        key.receiver_system_title = config_.server_system_title;
    } else {
        key.sender_system_title = config_.server_system_title;
        key.receiver_system_title = config_.client_system_title;
    }
    key.suite = config_.suite;
    return key;
}

Status HlsGmacSession::validate_direction_titles(Direction direction,
                                                 SystemTitle& sender,
                                                 SystemTitle& receiver) const {
    if (direction == Direction::ClientToServer) {
        sender = config_.client_system_title;
        receiver = config_.server_system_title;
    } else {
        sender = config_.server_system_title;
        receiver = config_.client_system_title;
    }
    return Status::success();
}

Status HlsGmacSession::commit_counter(Direction direction,
                                      std::uint32_t invocation_counter) {
    auto key = counter_key(direction);
    return counter_store_->save(key, invocation_counter);
}

Result<AcceptedProtectedFrame> HlsGmacSession::accept_protected_frame(
    const Bytes& frame_bytes, Direction direction, FrameAdmission admission) {
    Status configured = require_configured();
    if (!configured) {
        return Result<AcceptedProtectedFrame>(configured);
    }
    if (phase_ == SessionPhase::Failed) {
        return Result<AcceptedProtectedFrame>::failure(
            ErrorCode::InvalidState, "Authentication session is failed closed");
    }

    auto parsed = parse_protected_frame(frame_bytes);
    if (!parsed) {
        return Result<AcceptedProtectedFrame>(parsed.status);
    }

    auto control = decode_and_enforce_control(parsed->control.raw);
    if (!control) {
        return Result<AcceptedProtectedFrame>(control.status);
    }

    SystemTitle sender;
    SystemTitle receiver;
    Status titles = validate_direction_titles(direction, sender, receiver);
    if (!titles) {
        return Result<AcceptedProtectedFrame>(titles);
    }

    auto key = counter_key(direction);
    std::optional<std::uint32_t> last_used;
    Status counter_state = check_invocation_counter(
        *counter_store_, key, parsed->invocation_counter, last_used);
    if (!counter_state) {
        return Result<AcceptedProtectedFrame>(counter_state);
    }

    GcmOpenRequest request;
    request.suite = config_.suite;
    request.encryption_key = config_.encryption_key;
    request.iv = build_gcm_iv(sender, parsed->invocation_counter);
    request.aad = build_gcm_aad(parsed->control.raw, config_.authentication_key);
    request.ciphertext = parsed->payload;
    request.authentication_tag = parsed->authentication_tag;
    request.encrypted = parsed->control.encrypted;

    Bytes plaintext;
    if (!config_.open_gcm(request, plaintext)) {
        return Result<AcceptedProtectedFrame>::failure(
            ErrorCode::CryptoFailure,
            "Injected AES-GCM callback rejected the protected payload or GMAC tag");
    }

    const ProtectedServiceClass service = classify_protected_tag(parsed->tag);
    if (phase_ != SessionPhase::Authenticated) {
        const bool initiation =
            service == ProtectedServiceClass::InitiateRequest ||
            service == ProtectedServiceClass::InitiateResponse;
        const bool authentication_action =
            admission == FrameAdmission::AuthenticationExchange &&
            (service == ProtectedServiceClass::ActionRequest ||
             service == ProtectedServiceClass::ActionResponse);
        if (!initiation && !authentication_action) {
            return Result<AcceptedProtectedFrame>::failure(
                ErrorCode::ServiceNotAllowedBeforeAuthentication,
                "Protected OBIS write/action cannot be released before both "
                "challenges are verified");
        }
    }

    if (phase_ == SessionPhase::Authenticated || admission == FrameAdmission::DataAccess) {
        Status saved = commit_counter(direction, parsed->invocation_counter);
        if (!saved) {
            return Result<AcceptedProtectedFrame>(saved);
        }
    }

    AcceptedProtectedFrame accepted;
    accepted.tag = parsed->tag;
    accepted.control = control.value;
    accepted.invocation_counter = parsed->invocation_counter;
    accepted.plaintext = std::move(plaintext);
    accepted.service = service;
    return Result<AcceptedProtectedFrame>::success(std::move(accepted));
}

}  // namespace auth
}  // namespace dlms
