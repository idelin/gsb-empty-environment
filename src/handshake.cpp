#include "zrtp/handshake.hpp"

#include <algorithm>
#include <cstring>

#include "zrtp/aes_cfb.hpp"
#include "zrtp/auth.hpp"

namespace zrtp {

namespace {

bool all_zero(ByteView value) noexcept {
    return std::all_of(value.begin(), value.end(),
                       [](std::uint8_t byte) { return byte == 0; });
}

std::string algorithm_or_unknown(const std::string& value) {
    return value.empty() ? "<empty>" : value;
}

}  // namespace

HandshakeVerifier::HandshakeVerifier(VerifierConfig config)
    : config_(std::move(config)) {
    if (!config_.crypto.sha256 && !config_.crypto.hmac_sha256) {
        config_.crypto = default_crypto();
    }
}

Status HandshakeVerifier::fail(ErrorCode code, std::string message,
                               std::size_t offset) {
    failed_ = true;
    state_ = HandshakeState::Failed;
    return Status::failure(code, std::move(message), offset);
}

Status HandshakeVerifier::ingest(Speaker speaker, const Packet& packet) {
    if (failed_) {
        return Status::failure(ErrorCode::InvalidTransition,
                               "verifier is already in a failed state");
    }
    switch (packet.type) {
        case MessageType::Hello:
            return accept_hello(speaker, packet);
        case MessageType::Commit:
            return accept_commit(speaker, packet);
        case MessageType::DhPart1:
            return speaker == Speaker::Responder
                       ? accept_dh_part1(packet)
                       : fail(ErrorCode::RoleConflict,
                              "DHPart1 must be sent by the responder");
        case MessageType::DhPart2:
            return speaker == Speaker::Initiator
                       ? accept_dh_part2(packet)
                       : fail(ErrorCode::RoleConflict,
                              "DHPart2 must be sent by the initiator");
        case MessageType::Confirm1: {
            if (speaker != Speaker::Responder) {
                return fail(ErrorCode::RoleConflict,
                            "Confirm1 must be sent by the responder");
            }
            auto confirm = parse_confirm(packet, config_.crypto);
            if (!confirm) return fail(confirm.error().code,
                                      confirm.error().message,
                                      confirm.error().offset);
            if (!confirm.value().has_hash_image) {
                ConfirmMessage decrypted = confirm.value();
                const Status status =
                    decrypt_rfc_confirm(Speaker::Responder, decrypted);
                if (!status) {
                    return fail(status.error().code, status.error().message);
                }
                return accept_confirm1(packet, decrypted);
            }
            return accept_confirm1(packet, confirm.value());
        }
        case MessageType::Confirm2: {
            if (speaker != Speaker::Initiator) {
                return fail(ErrorCode::RoleConflict,
                            "Confirm2 must be sent by the initiator");
            }
            auto confirm = parse_confirm(packet, config_.crypto);
            if (!confirm) return fail(confirm.error().code,
                                      confirm.error().message,
                                      confirm.error().offset);
            if (!confirm.value().has_hash_image) {
                ConfirmMessage decrypted = confirm.value();
                const Status status =
                    decrypt_rfc_confirm(Speaker::Initiator, decrypted);
                if (!status) {
                    return fail(status.error().code, status.error().message);
                }
                return accept_confirm2(packet, decrypted);
            }
            return accept_confirm2(packet, confirm.value());
        }
        case MessageType::Unknown:
        default:
            return fail(ErrorCode::UnsupportedMessageType,
                        "unsupported ZRTP message type");
    }
}

Status HandshakeVerifier::accept_hello(Speaker speaker, const Packet& packet) {
    auto parsed = parse_hello(packet, config_.crypto);
    if (!parsed) {
        return fail(parsed.error().code, parsed.error().message,
                    parsed.error().offset);
    }
    HelloMessage hello = std::move(parsed.value());

    if (config_.local_zid && constant_time_equal(hello.zid, *config_.local_zid)) {
        return fail(ErrorCode::SameZid,
                    "peer Hello carries this endpoint's own ZID");
    }
    if (config_.expected_peer_zid &&
        !constant_time_equal(hello.zid, *config_.expected_peer_zid)) {
        return fail(ErrorCode::ZidMismatch,
                    "peer ZID does not match the configured expectation");
    }
    if (!algorithm_offered(hello.hash_algorithms, "S256")) {
        return fail(ErrorCode::InvalidAlgorithm,
                    "peer does not offer the mandatory SHA-256 suite");
    }

    if (speaker == Speaker::Initiator) {
        if (raw_hello_i_) {
            if (constant_time_equal(ByteView(packet.raw),
                                    ByteView(raw_hello_i_->raw))) {
                return Status::success();
            }
            return fail(ErrorCode::DuplicateMessage,
                        "a different initiator Hello overwrote the cached one");
        }
        raw_hello_i_ = packet;
        hello_i_ = std::move(hello);
    } else {
        if (raw_hello_r_) {
            if (constant_time_equal(ByteView(packet.raw),
                                    ByteView(raw_hello_r_->raw))) {
                return Status::success();
            }
            return fail(ErrorCode::DuplicateMessage,
                        "a different responder Hello overwrote the cached one");
        }
        raw_hello_r_ = packet;
        hello_r_ = std::move(hello);
    }

    if (hello_i_ && hello_r_) {
        if (constant_time_equal(hello_i_->zid, hello_r_->zid)) {
            return fail(ErrorCode::SameZid,
                        "initiator and responder report the same 96-bit ZID");
        }
        if (state_ == HandshakeState::AwaitingHellos) {
            state_ = HandshakeState::AwaitingCommit;
        }
    }
    return Status::success();
}

Status HandshakeVerifier::accept_commit(Speaker speaker,
                                        const Packet& packet) {
    if (raw_commit_ &&
        constant_time_equal(ByteView(packet.raw), ByteView(raw_commit_->raw)) &&
        !failed_) {
        return Status::success();
    }
    if (speaker != Speaker::Initiator) {
        return fail(ErrorCode::RoleConflict,
                    "standard handshake accepts Commit only from initiator");
    }
    if (state_ != HandshakeState::AwaitingCommit || !hello_i_ || !hello_r_) {
        return fail(ErrorCode::InvalidTransition,
                    "Commit arrived before both Hello messages");
    }
    auto parsed = parse_commit(packet, config_.crypto);
    if (!parsed) {
        return fail(parsed.error().code, parsed.error().message,
                    parsed.error().offset);
    }
    CommitMessage commit = std::move(parsed.value());

    if (!constant_time_equal(commit.zid, hello_i_->zid)) {
        return fail(ErrorCode::ZidMismatch,
                    "Commit ZID differs from the initiator's Hello ZID");
    }
    if (all_zero(commit.h2)) {
        return fail(ErrorCode::HashChainMismatch,
                    "Commit H2 must not be zero");
    }

    auto h3 = hash_sha256(config_.crypto, commit.h2);
    if (!h3) return fail(h3.error().code, h3.error().message);
    if (!constant_time_equal(h3.value(), hello_i_->h3)) {
        return fail(ErrorCode::HashChainMismatch,
                    "SHA-256(H2) does not match the initiator Hello H3");
    }

    const Status hello_mac =
        verify_mac8(config_.crypto, ByteView(commit.h2),
                    ByteView(hello_i_->mac_input), hello_i_->mac);
    if (!hello_mac) {
        return fail(hello_mac.error().code,
                    "Hello MAC failed under H2: " + hello_mac.error().message);
    }

    if (!is_sha256(commit.hash_algorithm)) {
        return fail(ErrorCode::InvalidAlgorithm,
                    "Commit must select S256 for the four-level SHA-256 chain");
    }
    if (!is_diffie_hellman(commit.key_agreement_algorithm)) {
        return fail(ErrorCode::InvalidAlgorithm,
                    "this verifier supports RFC 6189 DH/ECDH commit modes only");
    }
    const std::pair<std::string, const std::vector<std::string>*> selections[] = {
        {commit.hash_algorithm, &hello_i_->hash_algorithms},
        {commit.cipher_algorithm, &hello_i_->cipher_algorithms},
        {commit.auth_tag_algorithm, &hello_i_->auth_tag_algorithms},
        {commit.key_agreement_algorithm, &hello_i_->key_agreement_algorithms},
        {commit.sas_algorithm, &hello_i_->sas_algorithms}};
    for (const auto& selection : selections) {
        if (!algorithm_offered(*selection.second, selection.first)) {
            return fail(ErrorCode::InvalidAlgorithm,
                        "Commit selected an algorithm absent from Hello: " +
                            algorithm_or_unknown(selection.first));
        }
    }
    const std::pair<std::string, const std::vector<std::string>*>
        responder_selections[] = {
            {commit.hash_algorithm, &hello_r_->hash_algorithms},
            {commit.cipher_algorithm, &hello_r_->cipher_algorithms},
            {commit.auth_tag_algorithm, &hello_r_->auth_tag_algorithms},
            {commit.key_agreement_algorithm,
             &hello_r_->key_agreement_algorithms},
            {commit.sas_algorithm, &hello_r_->sas_algorithms}};
    for (const auto& selection : responder_selections) {
        if (!algorithm_offered(*selection.second, selection.first)) {
            return fail(
                ErrorCode::InvalidAlgorithm,
                "Commit selected an algorithm absent from responder Hello: " +
                    algorithm_or_unknown(selection.first));
        }
    }

    if (config_.replay_guard &&
        config_.replay_guard->seen(hello_r_->zid, commit.hvi)) {
        return fail(ErrorCode::ReplayDetected,
                    "replayed Commit hvi was observed for this peer ZID");
    }

    raw_commit_ = packet;
    commit_ = std::move(commit);
    state_ = HandshakeState::AwaitingDhPart1;
    return Status::success();
}

Status HandshakeVerifier::accept_dh_part1(const Packet& packet) {
    if (raw_dh_r_ &&
        constant_time_equal(ByteView(packet.raw), ByteView(raw_dh_r_->raw))) {
        return Status::success();
    }
    if (state_ != HandshakeState::AwaitingDhPart1 || !hello_r_) {
        return fail(ErrorCode::InvalidTransition,
                    "DHPart1 arrived out of order");
    }
    auto parsed = parse_dh_part(packet, config_.crypto);
    if (!parsed) {
        return fail(parsed.error().code, parsed.error().message,
                    parsed.error().offset);
    }
    DhPartMessage dhpart = std::move(parsed.value());
    if (all_zero(dhpart.h1)) {
        return fail(ErrorCode::HashChainMismatch,
                    "responder DHPart1 H1 must not be zero");
    }

    // The responder's Hello H3 is checked against its revealed H1 through
    // H2 = H(H1), H3 = H(H2). Confirm1 later closes the H1 -> H0 link.
    auto h2 = hash_sha256(config_.crypto, dhpart.h1);
    if (!h2) return fail(h2.error().code, h2.error().message);
    auto h3 = hash_sha256(config_.crypto, h2.value());
    if (!h3) return fail(h3.error().code, h3.error().message);
    if (!constant_time_equal(h3.value(), hello_r_->h3)) {
        return fail(ErrorCode::HashChainMismatch,
                    "responder H1 does not chain back to responder Hello H3");
    }

    raw_dh_r_ = packet;
    dh_r_ = std::move(dhpart);
    state_ = HandshakeState::AwaitingDhPart2;
    return Status::success();
}

Status HandshakeVerifier::accept_dh_part2(const Packet& packet) {
    if (raw_dh_i_ &&
        constant_time_equal(ByteView(packet.raw), ByteView(raw_dh_i_->raw))) {
        return Status::success();
    }
    if (state_ != HandshakeState::AwaitingDhPart2 || !commit_ || !dh_r_) {
        return fail(ErrorCode::InvalidTransition,
                    "DHPart2 arrived out of order");
    }
    auto parsed = parse_dh_part(packet, config_.crypto);
    if (!parsed) {
        return fail(parsed.error().code, parsed.error().message,
                    parsed.error().offset);
    }
    DhPartMessage dhpart = std::move(parsed.value());
    if (all_zero(dhpart.h1)) {
        return fail(ErrorCode::HashChainMismatch,
                    "DHPart2 H1 must not be zero");
    }

    auto h2 = hash_sha256(config_.crypto, dhpart.h1);
    if (!h2) return fail(h2.error().code, h2.error().message);
    if (!constant_time_equal(h2.value(), commit_->h2)) {
        return fail(ErrorCode::HashChainMismatch,
                    "SHA-256(H1) does not match Commit H2");
    }
    const Status commit_mac =
        verify_mac8(config_.crypto, ByteView(dhpart.h1),
                    ByteView(commit_->mac_input), commit_->mac);
    if (!commit_mac) {
        return fail(commit_mac.error().code,
                    "Commit MAC failed under H1: " + commit_mac.error().message);
    }

    auto hvi = compute_hvi(config_.crypto, ByteView(packet.message),
                           ByteView(raw_hello_r_->message));
    if (!hvi) return fail(hvi.error().code, hvi.error().message);
    if (!constant_time_equal(hvi.value(), commit_->hvi)) {
        return fail(ErrorCode::HviMismatch,
                    "Commit hvi != SHA-256(DHPart2 || responder Hello)");
    }

    raw_dh_i_ = packet;
    dh_i_ = std::move(dhpart);

    const Status retained = select_retained_secret();
    if (!retained) {
        return fail(retained.error().code, retained.error().message);
    }

    auto total = compute_total_hash(
        config_.crypto, ByteView(raw_hello_r_->message),
        ByteView(raw_commit_->message), ByteView(raw_dh_r_->message),
        ByteView(packet.message));
    if (!total) return fail(total.error().code, total.error().message);
    total_hash_ = total.value();

    if (config_.replay_guard) {
        const Status consumed =
            config_.replay_guard->consume(hello_r_->zid, commit_->hvi);
        if (!consumed) {
            return fail(consumed.error().code, consumed.error().message);
        }
    }

    state_ = HandshakeState::AwaitingConfirm1;
    return Status::success();
}

Status HandshakeVerifier::select_retained_secret() {
    retained_secret_matched_ = false;
    matched_s1_.clear();
    if (!config_.retained_secrets || !hello_r_ || !dh_i_ || !dh_r_) {
        if (config_.require_retained_secret) {
            return Status::failure(
                ErrorCode::RetainedSecretMismatch,
                "retained secret is required but no cache is configured");
        }
        return Status::success();
    }
    const RetainedSecretRecord* record =
        config_.retained_secrets->find(hello_r_->zid);
    if (record == nullptr) {
        if (config_.require_retained_secret) {
            return Status::failure(
                ErrorCode::RetainedSecretMismatch,
                "no retained secret exists for the peer ZID");
        }
        return Status::success();
    }

    auto initiator_secret = RetainedSecretCache::select_shared_secret(
        config_.crypto, *record, true, *dh_i_);
    if (!initiator_secret) {
        return Status(initiator_secret.error());
    }
    auto responder_secret = RetainedSecretCache::select_shared_secret(
        config_.crypto, *record, false, *dh_r_);
    if (!responder_secret) {
        return Status(responder_secret.error());
    }

    if (initiator_secret.value().empty() && responder_secret.value().empty()) {
        if (config_.require_retained_secret) {
            return Status::failure(
                ErrorCode::RetainedSecretMismatch,
                "both DHPart halves supplied identifiers for no retained secret");
        }
        return Status::success();
    }
    if (initiator_secret.value().empty() != responder_secret.value().empty() ||
        !constant_time_equal(ByteView(initiator_secret.value()),
                             ByteView(responder_secret.value()))) {
        return Status::failure(
            ErrorCode::RetainedSecretMismatch,
            "the two endpoints referenced different retained secrets");
    }

    retained_secret_matched_ = true;
    matched_s1_ = std::move(initiator_secret.value());
    return Status::success();
}

Status HandshakeVerifier::ingest_confirm(Speaker speaker, const Packet& packet,
                                         const Digest& h0,
                                         std::uint32_t flags_word,
                                         std::uint32_t cache_expiry) {
    if (failed_) {
        return Status::failure(ErrorCode::InvalidTransition,
                               "verifier is already in a failed state");
    }
    if (flags_word & ~0xFFu) {
        return fail(ErrorCode::ReservedBitsSet,
                    "decrypted Confirm flags contain reserved bits");
    }
    auto parsed = parse_confirm(packet, config_.crypto);
    if (!parsed) {
        return fail(parsed.error().code, parsed.error().message,
                    parsed.error().offset);
    }
    ConfirmMessage confirm = std::move(parsed.value());
    confirm.has_hash_image = true;
    confirm.h0 = h0;
    confirm.flags_word = flags_word;
    confirm.cache_expiry = cache_expiry;
    if (confirm.format == ConfirmFormat::RfcEncrypted) {
        const Status keys_status = ensure_internal_keys();
        if (!keys_status) {
            return fail(keys_status.error().code, keys_status.error().message);
        }
        const Bytes& mac_key = speaker == Speaker::Responder
                                   ? derived_keys_->mac_key_responder
                                   : derived_keys_->mac_key_initiator;
        const Status mac_status =
            verify_mac8(config_.crypto, ByteView(mac_key),
                        ByteView(confirm.encrypted_body), confirm.mac);
        if (!mac_status) {
            return fail(ErrorCode::MacMismatch,
                        "Confirm ciphertext MAC failed under mackey");
        }
    }
    if (speaker == Speaker::Responder) {
        return accept_confirm1(packet, confirm);
    }
    if (speaker == Speaker::Initiator) {
        return accept_confirm2(packet, confirm);
    }
    return fail(ErrorCode::RoleConflict, "invalid Confirm speaker role");
}

Status HandshakeVerifier::accept_confirm1(const Packet& packet,
                                          const ConfirmMessage& confirm) {
    if (raw_confirm_r_ &&
        constant_time_equal(ByteView(packet.raw),
                            ByteView(raw_confirm_r_->raw))) {
        return Status::success();
    }
    if (state_ != HandshakeState::AwaitingConfirm1 || !dh_r_) {
        return fail(ErrorCode::InvalidTransition,
                    "Confirm1 arrived out of order");
    }
    if (!confirm.has_hash_image) {
        return fail(ErrorCode::KeysUnavailable,
                    "Confirm1 H0 is unavailable");
    }
    if (all_zero(confirm.h0)) {
        return fail(ErrorCode::HashChainMismatch,
                    "Confirm1 H0 must not be zero");
    }
    const auto h1 = hash_sha256(config_.crypto, confirm.h0);
    if (!h1) return fail(h1.error().code, h1.error().message);
    if (!constant_time_equal(h1.value(), dh_r_->h1)) {
        return fail(ErrorCode::HashChainMismatch,
                    "SHA-256(H0) does not match responder DHPart1 H1");
    }
    const Status dhpart_mac =
        verify_mac8(config_.crypto, ByteView(confirm.h0),
                    ByteView(dh_r_->mac_input), dh_r_->mac);
    if (!dhpart_mac) {
        return fail(dhpart_mac.error().code,
                    "responder DHPart MAC failed under H0: " +
                        dhpart_mac.error().message);
    }
    if (confirm.format == ConfirmFormat::PlainVerification) {
        const Status confirm_mac =
            verify_mac8(config_.crypto, ByteView(confirm.h0),
                        ByteView(confirm.mac_input), confirm.mac);
        if (!confirm_mac) {
            return fail(confirm_mac.error().code,
                        "Confirm1 MAC failed: " + confirm_mac.error().message);
        }
    }
    remember_confirm(packet, confirm, Speaker::Responder);
    state_ = HandshakeState::AwaitingConfirm2;
    return Status::success();
}

Status HandshakeVerifier::accept_confirm2(const Packet& packet,
                                          const ConfirmMessage& confirm) {
    if (raw_confirm_i_ &&
        constant_time_equal(ByteView(packet.raw),
                            ByteView(raw_confirm_i_->raw))) {
        return Status::success();
    }
    if (state_ != HandshakeState::AwaitingConfirm2 || !dh_i_ ||
        !raw_hello_r_ || !raw_commit_ || !raw_dh_r_ || !raw_dh_i_) {
        return fail(ErrorCode::InvalidTransition,
                    "Confirm2 arrived out of order");
    }
    if (!confirm.has_hash_image) {
        return fail(ErrorCode::KeysUnavailable,
                    "Confirm2 H0 is unavailable");
    }
    if (all_zero(confirm.h0)) {
        return fail(ErrorCode::HashChainMismatch,
                    "Confirm2 H0 must not be zero");
    }
    const auto h1 = hash_sha256(config_.crypto, confirm.h0);
    if (!h1) return fail(h1.error().code, h1.error().message);
    if (!constant_time_equal(h1.value(), dh_i_->h1)) {
        return fail(ErrorCode::HashChainMismatch,
                    "SHA-256(H0) does not match initiator DHPart2 H1");
    }
    const Status dhpart_mac =
        verify_mac8(config_.crypto, ByteView(confirm.h0),
                    ByteView(dh_i_->mac_input), dh_i_->mac);
    if (!dhpart_mac) {
        return fail(dhpart_mac.error().code,
                    "initiator DHPart MAC failed under H0: " +
                        dhpart_mac.error().message);
    }
    if (confirm.format == ConfirmFormat::PlainVerification) {
        const Status confirm_mac =
            verify_mac8(config_.crypto, ByteView(confirm.h0),
                        ByteView(confirm.mac_input), confirm.mac);
        if (!confirm_mac) {
            return fail(confirm_mac.error().code,
                        "Confirm2 MAC failed: " + confirm_mac.error().message);
        }
    }

    auto total = compute_total_hash(
        config_.crypto, ByteView(raw_hello_r_->message),
        ByteView(raw_commit_->message), ByteView(raw_dh_r_->message),
        ByteView(raw_dh_i_->message));
    if (!total) return fail(total.error().code, total.error().message);
    total_hash_ = total.value();
    remember_confirm(packet, confirm, Speaker::Initiator);
    state_ = HandshakeState::Complete;

    if (!config_.supplied_s0.empty() || !config_.dh_result.empty()) {
        auto keys = derive_keys();
        if (!keys) {
            return fail(keys.error().code, keys.error().message);
        }
    }
    return Status::success();
}

Status HandshakeVerifier::ensure_internal_keys() {
    if (derived_keys_) {
        return Status::success();
    }
    if (!total_hash_ || !hello_i_ || !hello_r_) {
        return Status::failure(ErrorCode::NotComplete,
                               "key context is not available yet");
    }
    if (!s0_) {
        if (!config_.supplied_s0.empty()) {
            s0_.emplace(config_.supplied_s0);
        } else if (!config_.dh_result.empty()) {
            auto calculated = compute_s0(
                config_.crypto, ByteView(config_.dh_result), hello_i_->zid,
                hello_r_->zid, *total_hash_, ByteView(matched_s1_), ByteView(),
                ByteView());
            if (!calculated) {
                return Status(calculated.error());
            }
            s0_.emplace(calculated.value().begin(), calculated.value().end());
        } else {
            return Status::failure(
                ErrorCode::KeysUnavailable,
                "encrypted Confirm requires s0 or DHResult");
        }
    }
    auto derived = derive_from_secret();
    if (!derived) {
        return Status(derived.error());
    }
    derived_keys_ = derived.value();
    return Status::success();
}

Status HandshakeVerifier::decrypt_rfc_confirm(Speaker speaker,
                                              ConfirmMessage& confirm) {
    if (confirm.format != ConfirmFormat::RfcEncrypted) {
        return Status::success();
    }
    if (confirm.encrypted_body.size() < 40) {
        return Status::failure(ErrorCode::MalformedMessage,
                               "RFC Confirm encrypted body is shorter than H0+flags+expiry");
    }
    const Status keys_status = ensure_internal_keys();
    if (!keys_status) {
        return keys_status;
    }
    const Bytes& zrtp_key = speaker == Speaker::Responder
                                ? derived_keys_->zrtp_key_responder
                                : derived_keys_->zrtp_key_initiator;
    const Bytes& mac_key = speaker == Speaker::Responder
                               ? derived_keys_->mac_key_responder
                               : derived_keys_->mac_key_initiator;
    const Status mac_status =
        verify_mac8(config_.crypto, ByteView(mac_key),
                    ByteView(confirm.encrypted_body), confirm.mac);
    if (!mac_status) {
        return Status::failure(ErrorCode::MacMismatch,
                               "Confirm ciphertext MAC failed under mackey");
    }
    auto plaintext =
        aes_cfb128_decrypt(ByteView(zrtp_key), confirm.cfb_iv,
                           ByteView(confirm.encrypted_body));
    if (!plaintext) {
        return Status(plaintext.error());
    }
    if (plaintext.value().size() < 40) {
        return Status::failure(ErrorCode::MalformedMessage,
                               "decrypted Confirm body is truncated");
    }
    std::copy(plaintext.value().begin(),
              plaintext.value().begin() + 32, confirm.h0.begin());
    const std::uint32_t word_after_h0 =
        read_be32(ByteView(plaintext.value()), 32);
    const std::uint32_t other_word =
        read_be32(ByteView(plaintext.value()), 36);
    // RFC 6189 field order has evolved across drafts. Accept either of the
    // two final plaintext words as the flag octet container, but never accept
    // a flag container with reserved bits set.
    if ((word_after_h0 & ~0xFFu) == 0) {
        confirm.flags_word = word_after_h0;
        confirm.cache_expiry = other_word;
    } else if ((other_word & ~0xFFu) == 0) {
        confirm.flags_word = other_word;
        confirm.cache_expiry = word_after_h0;
    } else {
        confirm.flags_word = word_after_h0;
        confirm.cache_expiry = other_word;
    }
    if ((confirm.flags_word & ~0xFFu) != 0) {
        return Status::failure(
            ErrorCode::ReservedBitsSet,
            "decrypted Confirm flags contain nonzero reserved bits");
    }
    confirm.has_hash_image = true;
    confirm.mac_input = confirm.encrypted_body;
    return Status::success();
}

void HandshakeVerifier::remember_confirm(const Packet& packet,
                                         const ConfirmMessage& confirm,
                                         Speaker speaker) {
    if (speaker == Speaker::Initiator) {
        raw_confirm_i_ = packet;
        confirm_i_ = confirm;
    } else {
        raw_confirm_r_ = packet;
        confirm_r_ = confirm;
    }
}

Status HandshakeVerifier::provide_dh_result(ByteView dh_result) {
    if (dh_result.empty()) {
        return Status::failure(ErrorCode::KeysUnavailable,
                               "DHResult must not be empty");
    }
    config_.dh_result.assign(dh_result.begin(), dh_result.end());
    return Status::success();
}

Status HandshakeVerifier::provide_s0(ByteView s0) {
    if (s0.empty()) {
        return Status::failure(ErrorCode::KeysUnavailable,
                               "s0 must not be empty");
    }
    s0_.emplace(s0.begin(), s0.end());
    return Status::success();
}

Result<DerivedKeys> HandshakeVerifier::derive_from_secret() const {
    if (!total_hash_ || !hello_i_ || !hello_r_) {
        return Result<DerivedKeys>::failure(
            ErrorCode::NotComplete,
            "total_hash and both ZIDs are required before key derivation");
    }
    const Bytes* secret = nullptr;
    if (s0_) {
        secret = &*s0_;
    } else if (!config_.supplied_s0.empty()) {
        secret = &config_.supplied_s0;
    }
    if (secret == nullptr) {
        return Result<DerivedKeys>::failure(
            ErrorCode::KeysUnavailable,
            "s0 has not been provided or derived from DHResult");
    }
    KdfContext context;
    context.initiator_zid = hello_i_->zid;
    context.responder_zid = hello_r_->zid;
    context.total_hash = *total_hash_;
    DerivationOptions options = config_.derivation_options;
    if (commit_) {
        if (commit_->cipher_algorithm == "AES3") {
            options.zrtp_key_bits = 256;
        } else if (commit_->cipher_algorithm == "AES1") {
            options.zrtp_key_bits = 128;
        }
    }
    return derive_session_keys(config_.crypto, *secret, context, options);
}

Result<DerivedKeys> HandshakeVerifier::derive_keys() {
    if (state_ != HandshakeState::Complete) {
        return Result<DerivedKeys>::failure(
            ErrorCode::NotComplete,
            "key derivation is forbidden until both Confirm messages verify");
    }
    if (!s0_) {
        if (!config_.supplied_s0.empty()) {
            s0_.emplace(config_.supplied_s0);
        } else if (!config_.dh_result.empty()) {
            if (!total_hash_ || !hello_i_ || !hello_r_) {
                return Result<DerivedKeys>::failure(
                    ErrorCode::NotComplete, "s0 context is incomplete");
            }
            auto calculated = compute_s0(
                config_.crypto, ByteView(config_.dh_result), hello_i_->zid,
                hello_r_->zid, *total_hash_, ByteView(matched_s1_), ByteView(),
                ByteView());
            if (!calculated) {
                return Result<DerivedKeys>(calculated.error());
            }
            s0_.emplace(calculated.value().begin(), calculated.value().end());
        } else {
            return Result<DerivedKeys>::failure(
                ErrorCode::KeysUnavailable,
                "no s0 or DHResult is available for key derivation");
        }
    }
    if (!derived_keys_) {
        auto derived = derive_from_secret();
        if (!derived) {
            return derived;
        }
        derived_keys_ = derived.value();
    }
    return Result<DerivedKeys>::success(*derived_keys_);
}

Result<Bytes> HandshakeVerifier::new_retained_secret() const {
    if (state_ != HandshakeState::Complete || !s0_ || !total_hash_ ||
        !hello_i_ || !hello_r_) {
        return Result<Bytes>::failure(
            ErrorCode::NotComplete,
            "retained secret cannot be derived before handshake completion");
    }
    KdfContext context;
    context.initiator_zid = hello_i_->zid;
    context.responder_zid = hello_r_->zid;
    context.total_hash = *total_hash_;
    return derive_retained_secret(config_.crypto, ByteView(*s0_), context, 256);
}

Result<VerifiedHandshake> HandshakeVerifier::verified_handshake() const {
    if (state_ != HandshakeState::Complete || !derived_keys_ || !s0_ ||
        !total_hash_ || !hello_i_ || !hello_r_) {
        return Result<VerifiedHandshake>::failure(
            ErrorCode::NotComplete,
            "the handshake and key derivation are not complete");
    }
    VerifiedHandshake result;
    result.initiator_zid = hello_i_->zid;
    result.responder_zid = hello_r_->zid;
    result.total_hash = *total_hash_;
    result.s0 = *s0_;
    result.keys = *derived_keys_;
    result.retained_secret_matched = retained_secret_matched_;
    return Result<VerifiedHandshake>::success(std::move(result));
}

int compare_zid(const Zid& lhs, const Zid& rhs) noexcept {
    return std::memcmp(lhs.data(), rhs.data(), lhs.size());
}

int compare_digest(const Digest& lhs, const Digest& rhs) noexcept {
    return std::memcmp(lhs.data(), rhs.data(), lhs.size());
}

Result<CommitTieResult> arbitrate_commit_conflict(
    const CommitMessage& first, const HelloFlags& first_hello_flags,
    const CommitMessage& second, const HelloFlags& second_hello_flags) {
    if (constant_time_equal(first.zid, second.zid)) {
        return Result<CommitTieResult>::failure(
            ErrorCode::SameZid,
            "dual-initiator arbitration requires two distinct 96-bit ZIDs");
    }
    CommitTieResult result;
    const bool first_dh = is_diffie_hellman(first.key_agreement_algorithm);
    const bool second_dh = is_diffie_hellman(second.key_agreement_algorithm);

    if (first_dh != second_dh) {
        result.winner = first_dh ? CommitTieResult::Winner::First
                                 : CommitTieResult::Winner::Second;
        return Result<CommitTieResult>::success(result);
    }
    if (!first_dh) {
        if (first_hello_flags.mitm != second_hello_flags.mitm) {
            result.winner = first_hello_flags.mitm
                                ? CommitTieResult::Winner::Second
                                : CommitTieResult::Winner::First;
            return Result<CommitTieResult>::success(result);
        }
    }

    const int hvi_order = compare_digest(first.hvi, second.hvi);
    if (hvi_order > 0) {
        result.winner = CommitTieResult::Winner::First;
        return Result<CommitTieResult>::success(result);
    }
    if (hvi_order < 0) {
        result.winner = CommitTieResult::Winner::Second;
        return Result<CommitTieResult>::success(result);
    }

    result.decided_by_zid = true;
    const int zid_order = compare_zid(first.zid, second.zid);
    if (zid_order == 0) {
        return Result<CommitTieResult>::failure(
            ErrorCode::RoleConflict,
            "cannot break an exact hvi/ZID commit tie");
    }
    result.winner = zid_order > 0 ? CommitTieResult::Winner::First
                                  : CommitTieResult::Winner::Second;
    return Result<CommitTieResult>::success(result);
}

Result<CommitTieResult> arbitrate_commit_conflict(
    const Packet& first_packet, const HelloFlags& first_hello_flags,
    const Packet& second_packet, const HelloFlags& second_hello_flags,
    const CryptoCallbacks& crypto) {
    const CryptoCallbacks& callbacks =
        (crypto.sha256 || crypto.hmac_sha256) ? crypto : default_crypto();
    auto first = parse_commit(first_packet, callbacks);
    if (!first) {
        return Result<CommitTieResult>(first.error());
    }
    auto second = parse_commit(second_packet, callbacks);
    if (!second) {
        return Result<CommitTieResult>(second.error());
    }
    return arbitrate_commit_conflict(first.value(), first_hello_flags,
                                     second.value(), second_hello_flags);
}

}  // namespace zrtp

