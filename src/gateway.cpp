#include "eap_aka_prime/gateway.hpp"

#include <cstring>

namespace eapaka {

GatewayAuthenticator::GatewayAuthenticator(GatewayConfig config, GatewayCallbacks callbacks)
    : config_(std::move(config)),
      callbacks_(std::move(callbacks)),
      sqn_window_(config_.sqn_index_bits, config_.sqn_delta),
      resync_budget_(config_.max_resyncs) {}

void GatewayAuthenticator::set_identity(std::string identity) {
    identity_ = std::move(identity);
}

Status GatewayAuthenticator::create_challenge(Byte identifier,
                                              const ChallengeCreationRequest& request,
                                              Bytes& outbound) {
    if (!callbacks_.hmac) {
        return Status::failure(Error::CallbackFailed, "HMAC-SHA-256 callback is missing");
    }
    if (!callbacks_.milenage) {
        return Status::failure(Error::CallbackFailed, "Milenage callback is missing");
    }
    if ((request.amf & 0x8000U) == 0) {
        return Status::failure(Error::AmfSeparationBitClear,
                               "generated AMF must have the EAP-AKA' separation bit set");
    }
    const std::string& identity = request.identity.empty() ? identity_ : request.identity;
    if (identity.empty()) {
        return Status::failure(Error::InvalidArgument, "peer identity is not configured");
    }
    return issue_challenge_locked(identifier, request, outbound);
}

Status GatewayAuthenticator::issue_challenge_locked(Byte identifier,
                                                    const ChallengeCreationRequest& request,
                                                    Bytes& outbound) {
    const std::string identity =
        request.identity.empty() ? identity_ : request.identity;
    const Bytes identity_bytes = as_bytes(identity);
    const Bytes network_bytes = as_bytes(config_.kdf.expected_network_name);

    MilenageChallengeRequest milenage_request;
    milenage_request.identity = ByteView{identity_bytes};
    milenage_request.rand = request.rand;
    milenage_request.sqn48 = request.sqn48;
    milenage_request.amf = request.amf;

    ChallengeVector vector;
    Status milenage_status = callbacks_.milenage(milenage_request, vector);
    if (!milenage_status.ok()) {
        return milenage_status;
    }
    if (vector.res.size() < 4 || vector.res.size() > 16) {
        return Status::failure(Error::CallbackFailed, "Milenage RES length must be 4..16 bytes");
    }

    FixedBytes<6> sqn_bytes{};
    encode_sqn_bytes(request.sqn48, sqn_bytes.data());
    FixedBytes<6> sqn_xor_ak{};
    for (std::size_t i = 0; i < 6; ++i) {
        sqn_xor_ak[i] = static_cast<Byte>(sqn_bytes[i] ^ vector.ak[i]);
    }

    Bytes autn;
    autn.reserve(kAutnLength);
    autn.insert(autn.end(), sqn_xor_ak.begin(), sqn_xor_ak.end());
    FixedBytes<2> amf_bytes{};
    store_be16(amf_bytes.data(), request.amf);
    autn.insert(autn.end(), amf_bytes.begin(), amf_bytes.end());
    autn.insert(autn.end(), vector.mac_a.begin(), vector.mac_a.end());

    KdfSelection kdf_selection;
    Status kdf_status = evaluate_kdf_bid(config_.kdf.canonical_bid, config_.kdf,
                                           kdf_selection);
    if (!kdf_status.ok()) {
        return kdf_status;
    }

    DeriveKeysRequest key_request;
    key_request.ck = vector.ck;
    key_request.ik = vector.ik;
    key_request.network_name = ByteView{network_bytes};
    key_request.sqn_xor_ak = ByteView{sqn_xor_ak};
    key_request.identity = ByteView{identity_bytes};
    key_request.kdf = kdf_selection.selected;

    PendingChallenge pending;
    pending.identifier = identifier;
    pending.rand = request.rand;
    pending.autn = std::move(autn);
    pending.network_name = network_bytes;
    pending.kdf_bid = config_.kdf.canonical_bid;
    pending.selected_kdf = kdf_selection.selected;
    pending.identity = identity;
    pending.expected_res = vector.res;
    pending.sqn48 = request.sqn48;
    pending.amf = request.amf;

    Status key_status = derive_aka_prime_keys(callbacks_.hmac, key_request, pending.keys);
    if (!key_status.ok()) {
        return key_status;
    }

    FrameEncoder encoder(EapCode::Request, identifier, AkaSubtype::Challenge);
    encoder.add_attribute(AttributeType::Rand, ByteView{request.rand});
    encoder.add_attribute(AttributeType::Autn, ByteView{pending.autn});
    encoder.add_kdf_input(ByteView{pending.network_name});
    for (std::uint16_t kdf : pending.kdf_bid) {
        encoder.add_kdf(kdf);
    }
    encoder.add_mac_placeholder();
    outbound = encoder.finish();

    Status mac_status = seal_frame_mac(outbound, ByteView{pending.keys.k_aut},
                                        callbacks_.hmac);
    if (!mac_status.ok()) {
        return mac_status;
    }

    pending_ = std::move(pending);
    pending_identifier_ = identifier;
    has_pending_ = true;
    state_ = GatewayState::ChallengePending;
    session_keys_.reset();
    return Status::success();
}

void GatewayAuthenticator::fail(Status status, GatewayReply& reply) {
    state_ = GatewayState::Failed;
    reply.status = std::move(status);
    reply.resync_count = resync_budget_.used();
}

Status GatewayAuthenticator::handle_frame(ByteView wire, GatewayReply& reply) {
    reply = GatewayReply{};
    reply.resync_count = resync_budget_.used();

    ParsedFrame frame;
    Status decode_status = decode_frame(wire, frame);
    if (!decode_status.ok()) {
        fail(decode_status, reply);
        return decode_status;
    }
    if (frame.code != static_cast<Byte>(EapCode::Response)) {
        Status status = Status::failure(Error::InvalidState,
                                        "gateway expects EAP-Response frames");
        fail(status, reply);
        return status;
    }

    const auto subtype = static_cast<AkaSubtype>(frame.subtype);
    if (subtype != AkaSubtype::Identity &&
        (!has_pending_ || frame.identifier != pending_identifier_)) {
        Status status = Status::failure(Error::InvalidState,
                                        "response identifier does not match pending challenge");
        fail(status, reply);
        return status;
    }

    switch (subtype) {
        case AkaSubtype::Challenge:
            return handle_challenge_response(frame, reply);
        case AkaSubtype::SyncFailure:
            return handle_sync_failure(frame, reply);
        case AkaSubtype::Identity:
            return handle_identity_response(frame, reply);
        case AkaSubtype::Notification:
            return handle_notification(frame, reply);
        case AkaSubtype::ClientError:
            return handle_client_error(frame, reply);
        case AkaSubtype::Reject: {
            state_ = GatewayState::Failed;
            reply.frame = build_eap_failure(frame.identifier);
            reply.status = Status::failure(Error::PeerReject, "peer rejected AKA' challenge");
            return reply.status;
        }
    }

    Status status = Status::failure(Error::UnsupportedSubtype, "unhandled subtype");
    fail(status, reply);
    return status;
}

Status GatewayAuthenticator::handle_identity_response(const ParsedFrame& frame,
                                                     GatewayReply& reply) {
    const Attribute* identity_attribute = frame.find(
        static_cast<Byte>(AttributeType::Identity));
    if (identity_attribute != nullptr) {
        Bytes identity = identity_attribute->value;
        while (!identity.empty() && identity.back() == 0) {
            identity.pop_back();
        }
        identity_.assign(identity.begin(), identity.end());
    }
    reply.status = Status::success();
    return reply.status;
}

Status GatewayAuthenticator::handle_notification(const ParsedFrame& frame,
                                                GatewayReply& reply) {
    const Attribute* notification = frame.find(
        static_cast<Byte>(AttributeType::Notification));
    if (notification != nullptr && notification->value.size() == 2) {
        reply.notification_code = load_be16(notification->value.data());
    }
    reply.status = Status::success();
    return reply.status;
}

Status GatewayAuthenticator::handle_client_error(const ParsedFrame& frame,
                                                 GatewayReply& reply) {
    const Attribute* error_attribute = frame.find(
        static_cast<Byte>(AttributeType::ClientErrorCode));
    if (error_attribute != nullptr && error_attribute->value.size() == 2) {
        reply.client_error_code = load_be16(error_attribute->value.data());
    }
    state_ = GatewayState::Failed;
    reply.frame = build_eap_failure(frame.identifier);
    reply.status = Status::failure(Error::PeerClientError, "peer reported a client error");
    return reply.status;
}

Status GatewayAuthenticator::verify_res_attribute(const Attribute& attribute,
                                                 const Bytes& expected_res) const {
    if (expected_res.size() < 4 || expected_res.size() > 16) {
        return Status::failure(Error::CallbackFailed, "expected RES length is invalid");
    }
    const std::size_t expected_value_size =
        padded_attribute_total(expected_res.size()) - 2U;
    if (attribute.value.size() != expected_value_size) {
        return Status::failure(Error::ResMismatch, "AT_RES length does not match XRES");
    }
    const std::size_t padding_size = attribute.value.size() - expected_res.size();
    if (padding_size > 3 ||
        !all_zero(attribute.value.data() + expected_res.size(), padding_size)) {
        return Status::failure(Error::NonZeroPadding, "AT_RES padding is not zero");
    }
    if (!constant_time_equal(attribute.value.data(), expected_res.data(),
                              expected_res.size())) {
        return Status::failure(Error::ResMismatch, "AT_RES does not match XRES");
    }
    return Status::success();
}

Status GatewayAuthenticator::handle_challenge_response(const ParsedFrame& frame,
                                                        GatewayReply& reply) {
    if (state_ != GatewayState::ChallengePending || !has_pending_) {
        Status status = Status::failure(Error::InvalidState, "no challenge is pending");
        fail(status, reply);
        return status;
    }
    const Attribute* res_attribute = frame.res();
    const Attribute* mac_attribute = frame.mac();
    if (res_attribute == nullptr || mac_attribute == nullptr) {
        Status status = Status::failure(Error::MissingAttribute,
                                        "Response requires AT_RES and AT_MAC");
        fail(status, reply);
        return status;
    }

    std::vector<std::uint16_t> response_kdfs;
    Status response_kdf_status = parse_kdf_attributes(frame, response_kdfs);
    if (!response_kdf_status.ok()) {
        reply.frame = build_eap_failure(frame.identifier);
        fail(response_kdf_status, reply);
        return response_kdf_status;
    }
    if (!response_kdfs.empty()) {
        KdfSelection response_selection;
        Status bid_status =
            evaluate_kdf_bid(response_kdfs, config_.kdf, response_selection);
        if (!bid_status.ok()) {
            reply.frame = build_eap_failure(frame.identifier);
            fail(bid_status, reply);
            return bid_status;
        }
        if (response_selection.selected != pending_.selected_kdf) {
            Status downgrade = Status::failure(
                Error::KdfDowngrade, "response KDF selection differs from the validated bid");
            reply.frame = build_eap_failure(frame.identifier);
            fail(downgrade, reply);
            return downgrade;
        }
    }

    Status res_status = verify_res_attribute(*res_attribute, pending_.expected_res);
    if (!res_status.ok()) {
        reply.frame = build_eap_failure(frame.identifier);
        fail(res_status, reply);
        return res_status;
    }

    ByteView received_mac(mac_attribute->value.data(), kMacLength);
    bool mac_valid = false;
    Status mac_status = verify_frame_mac(
        callbacks_.hmac, ByteView{pending_.keys.k_aut}, ByteView{frame.wire},
        received_mac, mac_valid);
    if (!mac_status.ok()) {
        reply.frame = build_eap_failure(frame.identifier);
        fail(mac_status, reply);
        return mac_status;
    }
    if (!mac_valid) {
        Status status = Status::failure(Error::MacMismatch, "response AT_MAC mismatch");
        reply.frame = build_eap_failure(frame.identifier);
        fail(status, reply);
        return status;
    }

    state_ = GatewayState::Authenticated;
    session_keys_ = pending_.keys;
    reply.authentication_succeeded = true;
    reply.keys = session_keys_;
    reply.frame = build_eap_success(frame.identifier);
    reply.status = Status::success();
    return reply.status;
}

Status GatewayAuthenticator::handle_sync_failure(const ParsedFrame& frame,
                                                 GatewayReply& reply) {
    if (state_ != GatewayState::ChallengePending || !has_pending_) {
        Status status = Status::failure(Error::InvalidState, "no challenge is pending");
        fail(status, reply);
        return status;
    }
    if (!resync_budget_.consume()) {
        Status status = Status::failure(Error::ResyncLimitExceeded,
                                        "single-session resynchronization hard limit reached");
        reply.frame = build_eap_failure(frame.identifier);
        fail(status, reply);
        return status;
    }
    reply.resync_count = resync_budget_.used();

    const Attribute* auts_attribute = frame.auts();
    if (auts_attribute == nullptr || auts_attribute->value.size() != kAutsLength) {
        Status status = Status::failure(Error::InvalidAuts, "AT_AUTS is required and must be 14 bytes");
        reply.frame = build_eap_failure(frame.identifier);
        fail(status, reply);
        return status;
    }
    if (!callbacks_.verify_auts) {
        Status status = Status::failure(Error::CallbackFailed, "Milenage AUTS callback is missing");
        fail(status, reply);
        return status;
    }

    AutsRecovery recovery;
    Status auts_status = callbacks_.verify_auts(
        ByteView{pending_.rand}, ByteView{auts_attribute->value}, recovery);
    if (!auts_status.ok()) {
        reply.frame = build_eap_failure(frame.identifier);
        fail(auts_status, reply);
        return auts_status;
    }
    if (!recovery.mac_valid) {
        Status status = Status::failure(Error::AutsMacInvalid, "AUTS MAC-S verification failed");
        reply.frame = build_eap_failure(frame.identifier);
        fail(status, reply);
        return status;
    }

    SqnComponents recovered = parse_sqn_bytes(ByteView{recovery.sqn_ms},
                                               config_.sqn_index_bits);
    sqn_window_.set_last_seq(recovered.ind, recovered.seq);
    reply.recovered_sqn = recovered;
    state_ = GatewayState::ResyncPending;

    if (config_.auto_issue_challenge_after_resync && callbacks_.random_bytes) {
        Status next_status = issue_next_resync_challenge(recovered, reply);
        if (!next_status.ok()) {
            fail(next_status, reply);
            return next_status;
        }
        reply.challenge_issued = true;
    } else {
        reply.status = Status::success();
    }
    return reply.status;
}

Status GatewayAuthenticator::issue_next_resync_challenge(const SqnComponents& recovered,
                                                         GatewayReply& reply) {
    FixedBytes<16> next_rand{};
    Status random_status = callbacks_.random_bytes(next_rand);
    if (!random_status.ok()) {
        return random_status;
    }
    const std::uint64_t next_sqn =
        compose_sqn(recovered.seq + 1, recovered.ind, config_.sqn_index_bits);
    ChallengeCreationRequest request;
    request.rand = next_rand;
    request.sqn48 = next_sqn;
    request.amf = 0x8000;
    request.identity = pending_.identity;

    const Byte next_identifier = static_cast<Byte>(pending_.identifier + 1U);
    Bytes next_frame;
    Status challenge_status = create_challenge(next_identifier, request, next_frame);
    if (!challenge_status.ok()) {
        return challenge_status;
    }
    reply.frame = std::move(next_frame);
    return Status::success();
}

}  // namespace eapaka
