#include "nfcsec/session.hpp"

#include <cstring>
#include <exception>
#include <utility>

namespace nfcsec {

namespace {

Bytes label_bytes(const char* label) {
    return Bytes(reinterpret_cast<const std::uint8_t*>(label),
                 reinterpret_cast<const std::uint8_t*>(label) + std::strlen(label));
}

const char* kSaltLabel = "NFCSEC-01-KDF-SALT-v1";
const char* kInfoKI2R = "NFCSEC-01-KEY-K_IR-I2R-AES128GCM-v1";
const char* kInfoKRI2 = "NFCSEC-01-KEY-K_RI-R2I-AES128GCM-v1";
const char* kInfoVfyI = "NFCSEC-01-VFY-KEY-INITIATOR-HMACSHA256-v1";
const char* kInfoVfyR = "NFCSEC-01-VFY-KEY-RESPONDER-HMACSHA256-v1";
const char* kVfyLabel = "NFCSEC-01-VFY-CONFIRMATION-v1";

}  // namespace

const char* session_state_name(SessionState state) noexcept {
    switch (state) {
        case SessionState::Created: return "Created";
        case SessionState::ActReqSent: return "ActReqSent";
        case SessionState::ActResSent: return "ActResSent";
        case SessionState::VfyReqSent: return "VfyReqSent";
        case SessionState::Established: return "Established";
        case SessionState::Terminated: return "Terminated";
        case SessionState::Failed: return "Failed";
    }
    return "Unknown";
}

KexCallbacks kex_callbacks(IKeyExchange& kex) {
    KexCallbacks callbacks;
    callbacks.generate_local_public = [&kex]() { return kex.local_public(); };
    callbacks.compute_shared_secret =
        [&kex](const Bytes& peer_public) { return kex.shared_secret(peer_public); };
    return callbacks;
}

SecureChannel::SecureChannel(SessionConfig config) : config_(std::move(config)) {
    if (config_.pid != PID_NFC_SEC_01) {
        fail(ErrorCode::InvalidArgument,
             "this build implements the hardened NFC-SEC-01 profile (PID 0x01)");
    }
    if (config_.random) {
        rng_ = std::move(config_.random);
    } else {
        rng_ = [](std::size_t length) { return secure_random_bytes(length); };
    }
    send_counter_ = config_.initial_send_sequence;
    recv_next_ = config_.initial_recv_sequence;
}

std::uint32_t SecureChannel::next_send_sequence() const {
    return static_cast<std::uint32_t>(send_counter_);
}

std::uint32_t SecureChannel::next_recv_sequence() const {
    return static_cast<std::uint32_t>(recv_next_);
}

Frame SecureChannel::decode_and_check(const Bytes& pdu) {
    Frame frame = decode_frame(pdu);
    check_policy(frame);
    return frame;
}

void SecureChannel::check_policy(const Frame& frame) {
    if (frame.service() != SepService::Sch) {
        mark_failed();
        fail(ErrorCode::BadSep,
             "SecureChannel only carries SCH (secure channel) PDUs");
    }
    if (frame.pid != config_.pid) {
        mark_failed();
        if (frame.pid == PID_PLAINTEXT_PASSTHROUGH) {
            fail(ErrorCode::DowngradeDetected,
                 "PID downgrade to plaintext passthrough (PID 0x00) rejected");
        }
        fail(ErrorCode::BadPid,
             "frame PID does not match the negotiated NFC-SEC-01 protocol");
    }
}

Bytes SecureChannel::random_challenge() {
    Bytes challenge = rng_(CHALLENGE_LEN);
    if (challenge.size() != CHALLENGE_LEN) {
        fail(ErrorCode::CryptoError,
             "random source must return exactly 16 challenge bytes");
    }
    return challenge;
}

Bytes SecureChannel::invoke_local_public() {
    if (!config_.kex.generate_local_public) {
        fail(ErrorCode::InvalidArgument,
             "KEX generate_local_public callback is not configured");
    }
    try {
        return config_.kex.generate_local_public();
    } catch (const NfcSecError&) {
        throw;
    } catch (const std::exception& error) {
        fail(ErrorCode::KeyExchangeFailed,
             std::string("KEX local public callback failed: ") + error.what());
    }
}

Bytes SecureChannel::invoke_shared_secret(const Bytes& peer_public) {
    if (!config_.kex.compute_shared_secret) {
        fail(ErrorCode::InvalidArgument,
             "KEX compute_shared_secret callback is not configured");
    }
    Bytes shared;
    try {
        shared = config_.kex.compute_shared_secret(peer_public);
    } catch (const NfcSecError&) {
        throw;
    } catch (const std::exception& error) {
        fail(ErrorCode::KeyExchangeFailed,
             std::string("KEX shared-secret callback failed: ") + error.what());
    }
    if (shared.size() < 16) {
        fail(ErrorCode::KeyExchangeFailed,
             "KEX shared secret must be at least 16 bytes");
    }
    return shared;
}

void SecureChannel::derive_keys(const Bytes& ecdh_shared_secret) {
    Bytes salt = label_bytes(kSaltLabel);
    salt.push_back(config_.pid);
    append_bytes(salt, challenge_i_);
    append_bytes(salt, challenge_r_);

    keys_.master_prk = hkdf_extract(salt, ecdh_shared_secret);
    keys_.key_initiator_to_responder =
        hkdf_expand(keys_.master_prk, label_bytes(kInfoKI2R), AES128_KEY_LEN);
    keys_.key_responder_to_initiator =
        hkdf_expand(keys_.master_prk, label_bytes(kInfoKRI2), AES128_KEY_LEN);
    keys_.vfy_key_initiator =
        hkdf_expand(keys_.master_prk, label_bytes(kInfoVfyI), SHA256_DIGEST_LEN);
    keys_.vfy_key_responder =
        hkdf_expand(keys_.master_prk, label_bytes(kInfoVfyR), SHA256_DIGEST_LEN);

    secure_zero(const_cast<std::uint8_t*>(ecdh_shared_secret.data()),
                ecdh_shared_secret.size());
}

Bytes SecureChannel::confirmation_tag(const Bytes& mac_key,
                                     const Bytes& transcript_prefix,
                                     Role tagger,
                                     SepMessage message) const {
    Bytes mac_input = label_bytes(kVfyLabel);
    append_u8(mac_input, static_cast<std::uint8_t>(tagger));
    append_u8(mac_input, static_cast<std::uint8_t>(message));
    append_be32(mac_input, static_cast<std::uint32_t>(transcript_prefix.size()));
    append_bytes(mac_input, transcript_prefix);
    return hmac_sha256(mac_key, mac_input);
}

Bytes SecureChannel::start_activation() {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "session already terminated");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (config_.role != Role::Initiator) {
        fail(ErrorCode::InvalidState, "only the initiator may send ACT_REQ");
    }
    if (state_ != SessionState::Created) {
        fail(ErrorCode::InvalidState, "ACT_REQ has already been sent");
    }

    challenge_i_ = random_challenge();
    public_i_ = invoke_local_public();

    ActRequestPayload request;
    request.offered_pids = {PID_NFC_SEC_01};  // Never offer plaintext PID 0x00
    request.challenge = challenge_i_;
    request.ephemeral_public = public_i_;

    Bytes body = encode_act_request(request);
    Bytes frame =
        encode_frame(SepService::Sch, SepMessage::ActReq, config_.pid, body);
    append_bytes(transcript_, frame);
    state_ = SessionState::ActReqSent;
    return frame;
}

Bytes SecureChannel::handle_act_request(const Bytes& pdu) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot process ACT_REQ after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (config_.role != Role::Responder) {
        fail(ErrorCode::InvalidState, "only the responder processes ACT_REQ");
    }
    if (state_ != SessionState::Created) {
        fail(ErrorCode::InvalidState, "ACT_REQ is not expected in this state");
    }

    Frame frame = decode_and_check(pdu);
    if (frame.message() != SepMessage::ActReq) {
        fail(ErrorCode::InvalidState, "expected an ACT_REQ PDU");
    }

    ActRequestPayload request = decode_act_request(frame.body);
    bool offers_strong_suite = false;
    bool offers_plaintext = false;
    for (std::uint8_t offered : request.offered_pids) {
        if (offered == PID_NFC_SEC_01) offers_strong_suite = true;
        if (offered == PID_PLAINTEXT_PASSTHROUGH) offers_plaintext = true;
    }
    if (!offers_strong_suite) {
        mark_failed();
        if (offers_plaintext) {
            fail(ErrorCode::DowngradeDetected,
                 "ACT_REQ negotiates plaintext passthrough PID 0x00; "
                 "algorithm downgrade blocked");
        }
        fail(ErrorCode::BadPid, "ACT_REQ offers no supported NFC-SEC-01 PID");
    }

    challenge_i_ = request.challenge;
    public_i_ = request.ephemeral_public;
    challenge_r_ = random_challenge();
    public_r_ = invoke_local_public();

    Bytes shared_secret = invoke_shared_secret(public_i_);
    derive_keys(shared_secret);

    ActResponsePayload response;
    response.selected_pid = config_.pid;  // Always select the strong suite
    response.challenge = challenge_r_;
    response.ephemeral_public = public_r_;

    Bytes body = encode_act_response(response);
    Bytes reply =
        encode_frame(SepService::Sch, SepMessage::ActRes, config_.pid, body);

    // Transcript unit is the exact wire bytes, identical on both peers.
    append_bytes(transcript_, pdu);
    append_bytes(transcript_, reply);
    state_ = SessionState::ActResSent;
    return reply;
}

Bytes SecureChannel::handle_act_response(const Bytes& pdu) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot process ACT_RES after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (config_.role != Role::Initiator) {
        fail(ErrorCode::InvalidState, "only the initiator processes ACT_RES");
    }
    if (state_ != SessionState::ActReqSent) {
        fail(ErrorCode::InvalidState, "ACT_RES is not expected in this state");
    }

    Frame frame = decode_and_check(pdu);
    if (frame.message() != SepMessage::ActRes) {
        fail(ErrorCode::InvalidState, "expected an ACT_RES PDU");
    }

    ActResponsePayload response = decode_act_response(frame.body);
    if (response.selected_pid != config_.pid) {
        mark_failed();
        if (response.selected_pid == PID_PLAINTEXT_PASSTHROUGH) {
            fail(ErrorCode::DowngradeDetected,
                 "ACT_RES selected plaintext passthrough PID 0x00; "
                 "algorithm downgrade blocked");
        }
        fail(ErrorCode::BadPid, "ACT_RES selected an unsupported PID");
    }

    challenge_r_ = response.challenge;
    public_r_ = response.ephemeral_public;

    Bytes shared_secret = invoke_shared_secret(public_r_);
    derive_keys(shared_secret);

    // Bind the confirmation tag to the full activation transcript so far
    // (ACT_REQ || ACT_RES) and to the initiator role/direction.
    append_bytes(transcript_, pdu);
    Bytes tag = confirmation_tag(keys_.vfy_key_initiator, transcript_,
                                 Role::Initiator, SepMessage::VfyReq);

    Bytes body = encode_vfy_tag(tag);
    Bytes reply =
        encode_frame(SepService::Sch, SepMessage::VfyReq, config_.pid, body);
    append_bytes(transcript_, reply);
    state_ = SessionState::VfyReqSent;
    return reply;
}

Bytes SecureChannel::handle_vfy_request(const Bytes& pdu) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot process VFY_REQ after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (config_.role != Role::Responder) {
        fail(ErrorCode::InvalidState, "only the responder processes VFY_REQ");
    }
    if (state_ != SessionState::ActResSent) {
        fail(ErrorCode::InvalidState, "VFY_REQ is not expected in this state");
    }

    Frame frame = decode_and_check(pdu);
    if (frame.message() != SepMessage::VfyReq) {
        fail(ErrorCode::InvalidState, "expected a VFY_REQ PDU");
    }

    Bytes peer_tag = decode_vfy_tag(frame.body);
    Bytes expected_tag = confirmation_tag(
        keys_.vfy_key_initiator, transcript_, Role::Initiator,
        SepMessage::VfyReq);
    if (!constant_time_equal(peer_tag, expected_tag)) {
        mark_failed();
        fail(ErrorCode::KeyConfirmFailed,
             "VFY_REQ confirmation tag mismatch: key confirmation, transcript "
             "binding or direction/role separation failed");
    }

    // The responder tag now covers the full transcript including VFY_REQ.
    append_bytes(transcript_, pdu);
    Bytes response_tag = confirmation_tag(
        keys_.vfy_key_responder, transcript_, Role::Responder,
        SepMessage::VfyRes);

    Bytes body = encode_vfy_tag(response_tag);
    Bytes reply =
        encode_frame(SepService::Sch, SepMessage::VfyRes, config_.pid, body);
    append_bytes(transcript_, reply);
    state_ = SessionState::Established;
    return reply;
}

void SecureChannel::handle_vfy_response(const Bytes& pdu) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot process VFY_RES after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (config_.role != Role::Initiator) {
        fail(ErrorCode::InvalidState, "only the initiator processes VFY_RES");
    }
    if (state_ != SessionState::VfyReqSent) {
        fail(ErrorCode::InvalidState, "VFY_RES is not expected in this state");
    }

    Frame frame = decode_and_check(pdu);
    if (frame.message() != SepMessage::VfyRes) {
        fail(ErrorCode::InvalidState, "expected a VFY_RES PDU");
    }

    Bytes peer_tag = decode_vfy_tag(frame.body);
    Bytes expected_tag = confirmation_tag(
        keys_.vfy_key_responder, transcript_, Role::Responder,
        SepMessage::VfyRes);
    if (!constant_time_equal(peer_tag, expected_tag)) {
        mark_failed();
        fail(ErrorCode::KeyConfirmFailed,
             "VFY_RES confirmation tag mismatch: reflected/forged tag or "
             "divergent handshake transcript");
    }

    append_bytes(transcript_, pdu);
    state_ = SessionState::Established;
}

ReceivedMessage SecureChannel::receive(const Bytes& pdu) {
    // Any frame arriving after TER (or after a terminal handshake failure) is
    // rejected before parsing: residual-frame injection is impossible.
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated,
             "frame injected after TER; session is closed");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session terminated by protocol failure");
    }

    Frame frame = decode_and_check(pdu);

    switch (frame.message()) {
        case SepMessage::ActReq: {
            Bytes reply = handle_act_request(pdu);
            return ReceivedMessage{SepMessage::ActRes, std::move(reply), {}, 0};
        }
        case SepMessage::ActRes: {
            Bytes reply = handle_act_response(pdu);
            return ReceivedMessage{SepMessage::VfyReq, std::move(reply), {}, 0};
        }
        case SepMessage::VfyReq: {
            Bytes reply = handle_vfy_request(pdu);
            return ReceivedMessage{SepMessage::VfyRes, std::move(reply), {}, 0};
        }
        case SepMessage::VfyRes: {
            handle_vfy_response(pdu);
            return ReceivedMessage{SepMessage::VfyRes, {}, {}, 0};
        }
        case SepMessage::Enc: {
            Bytes plaintext = open(pdu);
            return ReceivedMessage{SepMessage::Enc, {}, std::move(plaintext), 0};
        }
        case SepMessage::Tmn: {
            std::uint8_t reason = decode_ter_reason(frame.body);
            state_ = SessionState::Terminated;
            term_reason_ = reason;
            return ReceivedMessage{SepMessage::Tmn, {}, {}, reason};
        }
        case SepMessage::Error:
            fail(ErrorCode::InvalidState, "peer sent an NFC-SEC ERROR PDU");
    }
    fail(ErrorCode::BadSep, "unhandled SEP message code");
}

Bytes SecureChannel::seal(const Bytes& plaintext) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot send ENC after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (state_ != SessionState::Established) {
        fail(ErrorCode::InvalidState,
             "ENC send blocked: ACT -> VFY handshake is not complete");
    }
    if (send_counter_ > 0xFFFFFFFFULL) {
        fail(ErrorCode::SequenceWrap,
             "32-bit send sequence space exhausted; wrap is prohibited");
    }

    std::uint32_t sequence = static_cast<std::uint32_t>(send_counter_);
    Direction direction = config_.role == Role::Initiator
                              ? Direction::InitiatorToResponder
                              : Direction::ResponderToInitiator;
    const Bytes& traffic_key = config_.role == Role::Initiator
                                   ? keys_.key_initiator_to_responder
                                   : keys_.key_responder_to_initiator;

    Bytes iv = build_iv(sequence, direction);
    std::uint8_t sep = make_sep(SepService::Sch, SepMessage::Enc);
    Bytes aad;
    aad.reserve(6);
    append_u8(aad, sep);
    append_u8(aad, config_.pid);
    append_be32(aad, sequence);

    GcmSealed sealed = aes128gcm_seal(traffic_key, iv, plaintext, aad);
    Bytes body = encode_enc_payload(sequence, sealed.ciphertext, sealed.tag);
    Bytes frame = encode_frame(sep, config_.pid, body);

    ++send_counter_;
    return frame;
}

Bytes SecureChannel::open(const Bytes& pdu) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "cannot open ENC after TER");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (state_ != SessionState::Established) {
        fail(ErrorCode::InvalidState,
             "ENC receive blocked: ACT -> VFY handshake is not complete");
    }

    Frame frame = decode_and_check(pdu);
    if (frame.message() != SepMessage::Enc) {
        fail(ErrorCode::InvalidState, "open() expects an ENC PDU");
    }

    EncPayload enc = decode_enc_payload(frame.body);

    // Strict in-order 32-bit sequence check. Any old, rolled-back, skipped or
    // wrapped sequence is rejected before cryptographic processing.
    if (static_cast<std::uint64_t>(enc.sequence) != recv_next_) {
        fail(ErrorCode::SequenceReplay,
             "ENC sequence check failed: received " +
                 std::to_string(enc.sequence) + ", expected " +
                 std::to_string(recv_next_));
    }

    Direction direction = config_.role == Role::Initiator
                              ? Direction::ResponderToInitiator
                              : Direction::InitiatorToResponder;
    const Bytes& traffic_key = config_.role == Role::Initiator
                                   ? keys_.key_responder_to_initiator
                                   : keys_.key_initiator_to_responder;

    Bytes iv = build_iv(enc.sequence, direction);
    Bytes aad;
    aad.reserve(6);
    append_u8(aad, frame.sep);
    append_u8(aad, frame.pid);
    append_be32(aad, enc.sequence);

    Bytes plaintext = aes128gcm_open(traffic_key, iv, enc.ciphertext,
                                      enc.tag, aad);

    ++recv_next_;
    return plaintext;
}

Bytes SecureChannel::terminate(std::uint8_t reason) {
    if (state_ == SessionState::Terminated) {
        fail(ErrorCode::SessionTerminated, "session already terminated");
    }
    if (state_ == SessionState::Failed) {
        fail(ErrorCode::SessionTerminated, "session is in Failed state");
    }
    if (state_ != SessionState::Established) {
        fail(ErrorCode::InvalidState,
             "TER can only be emitted after the channel is Established");
    }

    Bytes body = encode_ter(reason);
    Bytes frame =
        encode_frame(SepService::Sch, SepMessage::Tmn, config_.pid, body);
    state_ = SessionState::Terminated;
    term_reason_ = reason;
    return frame;
}

}  // namespace nfcsec
