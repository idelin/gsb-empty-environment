#include "dlms/session.hpp"
#include "dlms/constants.hpp"

#include <optional>
#include <utility>

namespace dlms {

const char* hls_phase_name(HlsPhase phase) {
    switch (phase) {
        case HlsPhase::Created: return "Created";
        case HlsPhase::AarqValidated: return "AarqValidated";
        case HlsPhase::AareValidated: return "AareValidated";
        case HlsPhase::Pass3Verified: return "Pass3Verified";
        case HlsPhase::Authenticated: return "Authenticated";
    }
    return "Unknown";
}

HlsGmacSession::HlsGmacSession(SessionConfig config)
    : config_(std::move(config)), ic_tracker_(config_.persistence) {
    client_title_ = config_.client_title;
    server_title_ = config_.server_title;
}

IcScope HlsGmacSession::make_scope() const {
    IcScope scope;
    scope.client_title = client_title_;
    scope.server_title = server_title_;
    scope.suite = config_.suite;
    return scope;
}

Status HlsGmacSession::ensure_keys_and_callback() const {
    if (!config_.gcm_open) {
        return fail_status(ErrorCode::MissingCryptoCallback,
                           "no AES-GCM verification callback injected (SessionConfig::gcm_open)");
    }
    if (config_.authentication_key.empty()) {
        return fail_status(ErrorCode::InvalidArgument,
                           "SessionConfig::authentication_key (AK) is required for HLS-GMAC");
    }
    return ok_status();
}

namespace {

// Shared association-context policy used for both AARQ and AARE.
Status validate_ciphering_context(const AssociationData& data, const char* pdu_name) {
    if (data.application_context_oid.empty()) {
        return fail_status(ErrorCode::MissingField,
                           std::string(pdu_name) + " missing Application Context Name OID");
    }
    ApplicationContextKind context =
        classify_application_context(data.application_context_oid);
    switch (context) {
        case ApplicationContextKind::LnWithCiphering:
            return ok_status();
        case ApplicationContextKind::LnNoCiphering:
        case ApplicationContextKind::SnNoCiphering:
            return fail_status(
                ErrorCode::PlaintextContextDowngrade,
                std::string(pdu_name) + " declares plaintext application context " +
                    data.application_context_oid +
                    "; LN_referencing_with_ciphering (" + constants::kOidLnWithCiphering +
                    ") is mandatory and plaintext fallback is rejected");
        case ApplicationContextKind::SnWithCiphering:
            return fail_status(
                ErrorCode::BadApplicationContext,
                std::string(pdu_name) + " uses SN referencing with ciphering " +
                    data.application_context_oid +
                    "; this library requires LN_referencing_with_ciphering " +
                    constants::kOidLnWithCiphering);
        case ApplicationContextKind::Unknown:
            return fail_status(ErrorCode::BadApplicationContext,
                               std::string(pdu_name) + " unrecognized Application Context OID: " +
                                   data.application_context_oid);
    }
    return fail_status(ErrorCode::BadApplicationContext, "unreachable context classification");
}

Status validate_gmac_mechanism(const AssociationData& data, const char* pdu_name) {
    if (data.mechanism_oid.empty()) {
        return fail_status(ErrorCode::MissingField,
                           std::string(pdu_name) + " missing Authentication Mechanism Name OID");
    }
    if (classify_mechanism(data.mechanism_oid) != MechanismKind::HlsGmacMechanism5) {
        return fail_status(ErrorCode::UnsupportedMechanism,
                           std::string(pdu_name) + " mechanism " + data.mechanism_oid +
                               " is not HLS-GMAC authentication-mechanism 5 (" +
                               constants::kOidHlsGmacMechanism5 + ")");
    }
    return ok_status();
}

}  // namespace

Status HlsGmacSession::ingest_aarq(ByteView apdu) {
    if (phase_ != HlsPhase::Created) {
        return fail_status(ErrorCode::UnexpectedPhase,
                           std::string("ingest_aarq called in phase ") +
                               hls_phase_name(phase_));
    }

    auto parsed = parse_aarq(apdu);
    if (!parsed.ok()) {
        return fail_status(parsed.error().code, parsed.error().message);
    }
    AarqMessage aarq = std::move(parsed.value());
    const AssociationData& d = aarq.data;

    Status status = validate_ciphering_context(d, "AARQ");
    if (!status.ok()) return status;
    status = validate_gmac_mechanism(d, "AARQ");
    if (!status.ok()) return status;

    status = validate_system_title(d.calling_ap_title, "AARQ calling-AP-title (client)");
    if (!status.ok()) return status;
    status = validate_system_title(d.called_ap_title, "AARQ called-AP-title (server)");
    if (!status.ok()) return status;

    if (!config_.client_title.empty() && config_.client_title != d.calling_ap_title) {
        return fail_status(ErrorCode::TitleMismatch,
                           "AARQ client System Title " + hex_encode(d.calling_ap_title) +
                               " does not match session binding " +
                               hex_encode(config_.client_title));
    }
    if (!config_.server_title.empty() && config_.server_title != d.called_ap_title) {
        return fail_status(ErrorCode::TitleMismatch,
                           "AARQ server System Title " + hex_encode(d.called_ap_title) +
                               " does not match session binding " +
                               hex_encode(config_.server_title));
    }

    status = validate_challenge(d.calling_authentication_value, "CtoS");
    if (!status.ok()) return status;

    client_title_ = d.calling_ap_title;
    server_title_ = d.called_ap_title;
    ctos_ = d.calling_authentication_value;
    aarq_ = std::move(aarq);
    phase_ = HlsPhase::AarqValidated;
    return ok_status();
}

Status HlsGmacSession::ingest_aare(ByteView apdu) {
    if (phase_ != HlsPhase::AarqValidated) {
        return fail_status(ErrorCode::UnexpectedPhase,
                           std::string("ingest_aare requires AARQ validated; current phase ") +
                               hls_phase_name(phase_));
    }

    auto parsed = parse_aare(apdu);
    if (!parsed.ok()) {
        return fail_status(parsed.error().code, parsed.error().message);
    }
    AareMessage aare = std::move(parsed.value());
    const AssociationData& d = aare.data;

    Status status = validate_ciphering_context(d, "AARE");
    if (!status.ok()) return status;
    status = validate_gmac_mechanism(d, "AARE");
    if (!status.ok()) return status;

    if (!d.has_result || d.association_result != 0) {
        return fail_status(ErrorCode::BadAssociationResult,
                           "AARE AssociationResult is not accepted (result=" +
                               std::to_string(d.association_result) + ")");
    }

    status = validate_system_title(d.responding_ap_title, "AARE responding-AP-title (server)");
    if (!status.ok()) return status;
    if (d.responding_ap_title != server_title_) {
        return fail_status(ErrorCode::TitleMismatch,
                           "AARE responder System Title " + hex_encode(d.responding_ap_title) +
                               " does not match AARQ called title " + hex_encode(server_title_));
    }

    status = validate_challenge(d.responding_authentication_value, "StoC");
    if (!status.ok()) return status;

    if (config_.reject_equal_challenges &&
        ByteView(d.responding_authentication_value).equals(ctos_)) {
        return fail_status(ErrorCode::EqualChallenges,
                           "StoC equals CtoS; the spec requires aborting the association");
    }

    stoc_ = d.responding_authentication_value;
    aare_ = std::move(aare);
    phase_ = HlsPhase::AareValidated;
    return ok_status();
}

Status HlsGmacSession::verify_protected_frame(ByteView frame, Direction direction,
                                             std::uint8_t expected_tag,
                                             const Bytes& sender_title,
                                             GloFrame& out_frame, Bytes& inner_apdu) {
    Status keys = ensure_keys_and_callback();
    if (!keys.ok()) return keys;

    auto frame_result = parse_glo_frame(frame);
    if (!frame_result.ok()) {
        return fail_status(frame_result.error().code, frame_result.error().message);
    }
    GloFrame glo = std::move(frame_result.value());

    if (glo.apdu_tag != expected_tag) {
        return fail_status(ErrorCode::BadFrameTag,
                          "expected glo tag 0x" + hex_encode(ByteView(&expected_tag, 1)) +
                              " but frame starts with 0x" +
                              hex_encode(ByteView(&glo.apdu_tag, 1)));
    }

    if (glo.control.suite != config_.suite) {
        return fail_status(ErrorCode::BadSecurityControl,
                            "Security Control suite " + std::to_string(glo.control.suite) +
                                " does not match session suite " + std::to_string(config_.suite));
    }

    // Security policy / downgrade interception.
    if (config_.policy.require_authentication && !glo.control.authentication) {
        return fail_status(ErrorCode::SecurityDowngrade,
                           "protected frame SC=0x" + hex_encode(ByteView(&glo.control.raw, 1)) +
                               " lacks the authentication bit required by policy");
    }
    if (config_.policy.require_encryption && !glo.control.encryption) {
        return fail_status(
            ErrorCode::SecurityDowngrade,
            "policy requires authenticate-and-encrypt but SC=0x" +
                hex_encode(ByteView(&glo.control.raw, 1)) +
                " sets only the authentication bit (security downgrade rejected)");
    }

    // Monotonic IC check against the persisted high-water mark (no commit yet).
    Status ic_status = ic_tracker_.check(make_scope(), direction, glo.ic);
    if (!ic_status.ok()) return ic_status;

    auto iv_result = build_gcm_iv(sender_title, glo.ic);
    if (!iv_result.ok()) {
        return fail_status(iv_result.error().code, iv_result.error().message);
    }
    Bytes iv = std::move(iv_result.value());
    Bytes aad = build_gcm_aad(glo.control.raw, config_.authentication_key);
    const Bytes& frame_key = config_.encryption_key.empty()
                                 ? config_.authentication_key
                                 : config_.encryption_key;

    GcmRequest request;
    request.key = ByteView(frame_key);
    request.iv = ByteView(iv);
    request.aad = ByteView(aad);
    request.ciphertext = glo.payload;
    request.tag = glo.tag;

    Bytes plaintext;
    bool crypto_ok = false;
    try {
        crypto_ok = config_.gcm_open(request, plaintext);
    } catch (const std::exception& ex) {
        return fail_status(ErrorCode::CryptoVerifyFailed,
                           std::string("AES-GCM callback raised: ") + ex.what());
    }
    if (!crypto_ok) {
        return fail_status(ErrorCode::CryptoVerifyFailed,
                           "AES-GCM tag/payload verification failed for glo frame IC=" +
                               std::to_string(glo.ic));
    }

    out_frame = std::move(glo);
    inner_apdu = std::move(plaintext);
    return ok_status();
}

namespace {

Status check_and_verify_token(const GloFrame& frame, const Bytes& sender_title,
                             const Bytes& ak, const Bytes& challenge,
                             ByteView token_bytes, const GcmOpenCallback& gcm_open,
                             Bytes& token_out, Bytes& tag_out) {
    auto token_result = parse_hls_token(token_bytes);
    if (!token_result.ok()) {
        return fail_status(token_result.error().code, token_result.error().message);
    }
    HlsToken token = token_result.value();

    if (token.security_control != frame.control.raw || token.ic != frame.ic) {
        return fail_status(ErrorCode::TokenBindingMismatch,
                           "HLS token SC/IC (0x" + hex_encode(ByteView(&token.security_control, 1)) +
                               ", IC=" + std::to_string(token.ic) +
                               ") does not bind to enclosing frame SC/IC (0x" +
                               hex_encode(ByteView(&frame.control.raw, 1)) + ", IC=" +
                               std::to_string(frame.ic) + ")");
    }

    auto iv_result = build_gcm_iv(sender_title, token.ic);
    if (!iv_result.ok()) {
        return fail_status(iv_result.error().code, iv_result.error().message);
    }
    Bytes iv = std::move(iv_result.value());

    // f(challenge) = AES-GMAC(AK, IV = SenderTitle||IC,
    //                          AAD = SC || AK || challenge)
    // The challenge is bound into the GMAC authenticated data; the callback
    // verifies the 12-byte T with empty ciphertext (pure GMAC).
    Bytes gmac_aad;
    gmac_aad.push_back(token.security_control);
    gmac_aad.insert(gmac_aad.end(), ak.begin(), ak.end());
    gmac_aad.insert(gmac_aad.end(), challenge.begin(), challenge.end());

    GcmRequest request;
    request.key = ByteView(ak);
    request.iv = ByteView(iv);
    request.aad = ByteView(gmac_aad);
    request.ciphertext = ByteView{};
    request.tag = token.tag;

    Bytes unused_plaintext;
    bool ok = false;
    try {
        ok = gcm_open(request, unused_plaintext);
    } catch (const std::exception& ex) {
        return fail_status(ErrorCode::ChallengeTagMismatch,
                           std::string("GMAC callback raised: ") + ex.what());
    }
    if (!ok) {
        return fail_status(ErrorCode::ChallengeTagMismatch,
                           "f(" + hex_encode(challenge, false).substr(0, 16) +
                               "...) GMAC response tag does not match");
    }

    token_out = token_bytes.to_bytes();
    tag_out = token.tag.to_bytes();
    return ok_status();
}

}  // namespace

Status HlsGmacSession::ingest_pass3(ByteView frame) {
    if (phase_ != HlsPhase::AareValidated) {
        return fail_status(ErrorCode::UnexpectedPhase,
                           "ingest_pass3 requires AARQ+AARE validated; phase=" +
                               std::string(hls_phase_name(phase_)));
    }

    GloFrame glo;
    Bytes inner;
    Status status = verify_protected_frame(frame, Direction::ClientToServer,
                                         constants::kGloActionRequest, client_title_,
                                         glo, inner);
    if (!status.ok()) return status;

    auto action = parse_action_request(ByteView(inner));
    if (!action.ok()) {
        return fail_status(action.error().code,
                           "Pass3 inner APDU: " + action.error().message);
    }
    if (action.value().class_id != constants::kClassIdAssociationLn ||
        !ByteView(action.value().instance_id).equals(
            ByteView(constants::kObisAssociationLn, 6)) ||
        action.value().method_id != constants::kMethodReplyToHlsAuthentication) {
        return fail_status(ErrorCode::MalformedApdu,
                            "Pass3 must target Association LN class 15 / 0.0.40.0.0.255 / "
                            "reply_to_HLS_authentication method 1");
    }

    auto token_result = extract_hls_token_from_parameters(action.value().parameters);
    if (!token_result.ok()) {
        return fail_status(token_result.error().code, token_result.error().message);
    }
    Bytes token_bytes = std::move(token_result.value());

    Bytes token_out, tag_out;
    status = check_and_verify_token(glo, client_title_, config_.authentication_key,
                                   stoc_, ByteView(token_bytes), config_.gcm_open,
                                   token_out, tag_out);
    if (!status.ok()) return status;

    Status commit = ic_tracker_.commit(make_scope(), Direction::ClientToServer, glo.ic);
    if (!commit.ok()) return commit;

    PassVerification pass;
    pass.security_control = glo.control.raw;
    pass.ic = glo.ic;
    pass.challenge = stoc_;
    pass.token = std::move(token_out);
    pass.tag = std::move(tag_out);
    pass3_ = std::move(pass);
    phase_ = HlsPhase::Pass3Verified;
    return ok_status();
}

Status HlsGmacSession::ingest_pass4(ByteView frame) {
    if (phase_ != HlsPhase::Pass3Verified) {
        return fail_status(ErrorCode::UnexpectedPhase,
                           "ingest_pass4 requires Pass3 verified; phase=" +
                               std::string(hls_phase_name(phase_)));
    }

    GloFrame glo;
    Bytes inner;
    Status status = verify_protected_frame(frame, Direction::ServerToClient,
                                         constants::kGloActionResponse, server_title_,
                                         glo, inner);
    if (!status.ok()) return status;

    auto response = parse_action_response(ByteView(inner));
    if (!response.ok()) {
        return fail_status(response.error().code,
                           "Pass4 inner APDU: " + response.error().message);
    }
    if (response.value().result != 0) {
        return fail_status(ErrorCode::BadAssociationResult,
                           "Pass4 action response reports failure result=" +
                               std::to_string(response.value().result));
    }

    auto token_result = extract_hls_token_from_parameters(response.value().parameters);
    if (!token_result.ok()) {
        return fail_status(token_result.error().code, token_result.error().message);
    }
    Bytes token_bytes = std::move(token_result.value());

    Bytes token_out, tag_out;
    status = check_and_verify_token(glo, server_title_, config_.authentication_key,
                                   ctos_, ByteView(token_bytes), config_.gcm_open,
                                   token_out, tag_out);
    if (!status.ok()) return status;

    Status commit = ic_tracker_.commit(make_scope(), Direction::ServerToClient, glo.ic);
    if (!commit.ok()) return commit;

    PassVerification pass;
    pass.security_control = glo.control.raw;
    pass.ic = glo.ic;
    pass.challenge = ctos_;
    pass.token = std::move(token_out);
    pass.tag = std::move(tag_out);
    pass4_ = std::move(pass);
    phase_ = HlsPhase::Authenticated;
    return ok_status();
}

Result<AuthorizedClientRequest> HlsGmacSession::authorize_client_request(ByteView frame) {
    if (phase_ != HlsPhase::Authenticated) {
        return make_fail<AuthorizedClientRequest>(
            ErrorCode::AuthIncomplete,
            "protected OBIS request blocked: HLS-GMAC mutual authentication not completed "
            "(phase=" + std::string(hls_phase_name(phase_)) +
                "); both Pass 3 f(StoC) and Pass 4 f(CtoS) tags must verify first");
    }

    GloFrame glo;
    Bytes inner;
    Status status = verify_protected_frame(frame, Direction::ClientToServer,
                                         constants::kGloActionRequest, client_title_,
                                         glo, inner);
    if (!status.ok()) {
        return make_fail<AuthorizedClientRequest>(status.error().code, status.error().message);
    }

    auto action = parse_action_request(ByteView(inner));
    if (!action.ok()) {
        return make_fail<AuthorizedClientRequest>(action.error().code,
                                                 "protected request inner APDU: " +
                                                     action.error().message);
    }

    Status commit = ic_tracker_.commit(make_scope(), Direction::ClientToServer, glo.ic);
    if (!commit.ok()) {
        return make_fail<AuthorizedClientRequest>(commit.error().code, commit.error().message);
    }

    AuthorizedClientRequest authorized;
    authorized.apdu_tag = glo.apdu_tag;
    authorized.security_control = glo.control.raw;
    authorized.ic = glo.ic;
    authorized.class_id = action.value().class_id;
    authorized.obis = action.value().instance_id;
    authorized.method_id = action.value().method_id;
    authorized.inner_apdu = std::move(inner);
    authorized.action_parameters = action.value().parameters.to_bytes();
    return make_ok(std::move(authorized));
}

void HlsGmacSession::reset_authentication() {
    phase_ = HlsPhase::Created;
    ctos_.clear();
    stoc_.clear();
    aarq_.reset();
    aare_.reset();
    pass3_.reset();
    pass4_.reset();
}

}  // namespace dlms
