#include "smb311/engine.hpp"

#include <utility>

namespace smb311 {
namespace {

bool is_permitted_cipher(std::uint16_t cipher, bool gcm_only) noexcept {
    if (cipher == kCipherAes128Gcm || cipher == kCipherAes256Gcm) {
        return true;
    }
    return !gcm_only &&
           (cipher == kCipherAes128Ccm || cipher == kCipherAes256Ccm);
}

bool is_negotiate_or_session_setup(std::uint16_t command) noexcept {
    return command == kSmb2Negotiate || command == kSmb2SessionSetup;
}

}  // namespace

Smb311Guard::Smb311Guard(GuardPolicy policy)
    : policy_(std::move(policy)),
      decrypt_callback_(),
      preauth_(),
      nonce_registry_(policy_.max_nonces_per_session),
      sessions_(),
      offered_ciphers_(),
      negotiated_cipher_(),
      state_(HandshakeState::start),
      negotiate_request_seen_(false) {}

void Smb311Guard::set_decrypt_callback(DecryptCallback callback) {
    decrypt_callback_ = std::move(callback);
}

Result<ProcessedFrame> Smb311Guard::process(ByteSpan netbios_frame,
                                            Direction direction) {
    auto netbios_result = parse_netbios_frame(netbios_frame, policy_.frames);
    if (!netbios_result) {
        return netbios_result.error();
    }
    const NetbiosFrame& netbios = netbios_result.value();
    const WireFrameKind kind = classify_wire_frame(netbios.payload);

    if (kind == WireFrameKind::encrypted_smb2) {
        return process_encrypted(netbios.payload, direction);
    }
    if (kind == WireFrameKind::compressed_smb2) {
        auto compression = parse_compression_transform_frame(
            netbios.payload, policy_.transform);
        if (!compression) {
            return compression.error();
        }
        if (policy_.reject_plaintext_compression) {
            return make_error(
                ErrorCode::plaintext_downgrade, 0,
                "unencrypted compression transform is not allowed");
        }
        ProcessedFrame processed{};
        processed.kind = kind;
        processed.authenticated = false;
        processed.plaintext_inspected = false;
        return processed;
    }
    if (kind != WireFrameKind::plaintext_smb2) {
        return make_error(ErrorCode::invalid_magic, 0,
                          "wire payload is neither SMB2 nor a transform frame");
    }

    auto smb2_result = parse_smb2_frame(netbios.payload, policy_.frames);
    if (!smb2_result) {
        return smb2_result.error();
    }
    const Smb2Frame& smb2 = smb2_result.value();
    auto bindings = check_plaintext_bindings(smb2, direction);
    if (!bindings) {
        return bindings.error();
    }
    return process_plaintext(netbios.payload, smb2, direction);
}

Validation Smb311Guard::check_plaintext_bindings(const Smb2Frame& frame,
                                                 Direction direction) const {
    for (const Smb2Segment& segment : frame.messages) {
        auto direction_result = validate_direction(segment.header, direction);
        if (!direction_result) {
            return direction_result.error();
        }
        const auto binding = sessions_.find(segment.header.session_id);
        if (binding != sessions_.end() && binding->second.encryption_required) {
            return make_error(
                ErrorCode::plaintext_downgrade, segment.offset,
                "plaintext SMB2 frame is forbidden for an encrypted session");
        }
    }
    return success();
}

Validation Smb311Guard::validate_direction(const Smb2Header& header,
                                           Direction direction) const {
    const bool response = is_server_response(header);
    if (direction == Direction::server_to_client && !response) {
        return make_error(ErrorCode::invalid_state, 16,
                          "server-to-client direction lacks the response flag");
    }
    if (direction == Direction::client_to_server && response) {
        return make_error(ErrorCode::invalid_state, 16,
                          "client-to-server direction carries the response flag");
    }
    return success();
}

Result<ProcessedFrame> Smb311Guard::process_plaintext(
    ByteSpan smb2_message,
    const Smb2Frame& frame,
    Direction direction) {
    const Smb2Header& first = frame.messages.front().header;
    if (frame.messages.size() > 1U) {
        for (const Smb2Segment& segment : frame.messages) {
            if (is_negotiate_or_session_setup(segment.header.command)) {
                return make_error(
                    ErrorCode::invalid_context, segment.offset,
                    "NEGOTIATE and SESSION_SETUP must not be compound");
            }
        }
    }

    if (first.command == kSmb2Negotiate) {
        if (direction == Direction::client_to_server) {
            if (policy_.enforce_handshake_order &&
                (state_ != HandshakeState::start || negotiate_request_seen_)) {
                return make_error(ErrorCode::invalid_state, 0,
                                  "NEGOTIATE request is out of order");
            }
            auto request = parse_negotiate_request(smb2_message);
            if (!request) {
                return request.error();
            }
            auto validation =
                validate_negotiate_request(request.value(), policy_.negotiate);
            if (!validation) {
                return validation.error();
            }
            const NegotiateContext* encryption =
                find_context(request.value().contexts,
                             kNegotiateContextEncryption);
            if (encryption != nullptr) {
                auto ciphers =
                    parse_encryption_capabilities(encryption->data);
                if (!ciphers) {
                    return ciphers.error();
                }
                offered_ciphers_ = ciphers.value().ciphers;
            }

            preauth_.update(smb2_message);
            negotiate_request_seen_ = true;
            state_ = HandshakeState::negotiate_seen;
        } else {
            if (policy_.enforce_handshake_order &&
                state_ != HandshakeState::negotiate_seen) {
                return make_error(ErrorCode::invalid_state, 0,
                                  "NEGOTIATE response is out of order");
            }
            auto response = parse_negotiate_response(smb2_message);
            if (!response) {
                return response.error();
            }
            auto validation =
                validate_negotiate_response(response.value(), policy_.negotiate);
            if (!validation) {
                return validation.error();
            }
            const NegotiateContext* encryption =
                find_context(response.value().contexts,
                             kNegotiateContextEncryption);
            if (encryption == nullptr) {
                return make_error(ErrorCode::missing_context, 0,
                                  "server selected no encryption cipher");
            }
            auto ciphers = parse_encryption_capabilities(encryption->data);
            if (!ciphers) {
                return ciphers.error();
            }
            if (ciphers.value().ciphers.size() != 1U) {
                return make_error(ErrorCode::invalid_context, 0,
                                  "server must select exactly one cipher");
            }
            const std::uint16_t selected = ciphers.value().ciphers.front();
            if (!offered_ciphers_.empty()) {
                bool offered = false;
                for (const std::uint16_t cipher : offered_ciphers_) {
                    if (cipher == selected) {
                        offered = true;
                        break;
                    }
                }
                if (!offered) {
                    return make_error(
                        ErrorCode::unsupported_cipher, 0,
                        "server selected a cipher the client did not offer");
                }
            }

            preauth_.update(smb2_message);
            negotiated_cipher_ = selected;
            state_ = HandshakeState::negotiated;
        }
    } else if (first.command == kSmb2SessionSetup) {
        if (policy_.enforce_handshake_order &&
            state_ != HandshakeState::negotiated &&
            state_ != HandshakeState::session_setup &&
            state_ != HandshakeState::established) {
            return make_error(ErrorCode::invalid_state, 0,
                              "SESSION_SETUP arrived before SMB 3.1.1 negotiation");
        }

        if (direction == Direction::client_to_server) {
            preauth_.update(smb2_message);
            if (state_ != HandshakeState::established) {
                state_ = HandshakeState::session_setup;
            }
        } else if (first.status == kStatusSuccess) {
            if (first.session_id == 0U) {
                return make_error(ErrorCode::session_binding_violation, 40,
                                  "successful SESSION_SETUP has no SessionId");
            }
            if (!negotiated_cipher_.has_value()) {
                return make_error(ErrorCode::invalid_state, 0,
                                  "no negotiated cipher for the new session");
            }
            if (sessions_.size() >= policy_.max_sessions &&
                sessions_.find(first.session_id) == sessions_.end()) {
                return make_error(ErrorCode::resource_limit, 40,
                                  "session table limit reached");
            }
            SessionBinding binding{};
            binding.cipher = *negotiated_cipher_;
            binding.encryption_required =
                policy_.require_mandatory_encryption;
            sessions_[first.session_id] = binding;
            state_ = HandshakeState::established;
        } else {
            preauth_.update(smb2_message);
            if (state_ != HandshakeState::established) {
                state_ = HandshakeState::session_setup;
            }
        }
    } else if (policy_.enforce_handshake_order &&
               state_ != HandshakeState::established) {
        return make_error(ErrorCode::invalid_state, 0,
                          "command arrived before the handshake completed");
    }

    ProcessedFrame processed{};
    processed.kind = WireFrameKind::plaintext_smb2;
    processed.authenticated = false;
    processed.plaintext_inspected = true;
    return processed;
}

Result<ProcessedFrame> Smb311Guard::process_encrypted(ByteSpan wire_payload,
                                                      Direction direction) {
    auto transform = parse_transform_frame(wire_payload, policy_.transform);
    if (!transform) {
        return transform.error();
    }
    const TransformFrame& frame = transform.value();
    const std::uint64_t session_id = frame.header.session_id;

    const auto session = sessions_.find(session_id);
    if (session == sessions_.end()) {
        return make_error(ErrorCode::session_binding_violation, 44,
                          "encrypted frame references an unknown session");
    }
    if (!is_permitted_cipher(session->second.cipher,
                             policy_.negotiate.require_gcm_only)) {
        return make_error(ErrorCode::unsupported_cipher, 0,
                          "session has no permitted AEAD cipher");
    }
    if (nonce_registry_.contains(session_id, frame.header.nonce)) {
        return make_error(ErrorCode::nonce_reuse, 20,
                          "replayed transform nonce");
    }
    if (policy_.require_decrypt_callback && !decrypt_callback_) {
        return make_error(ErrorCode::decrypt_callback_missing, 0,
                          "an AES-GCM decrypt callback is required");
    }

    if (!decrypt_callback_) {
        auto nonce_result =
            nonce_registry_.check_and_record(session_id, frame.header.nonce);
        if (!nonce_result) {
            return nonce_result.error();
        }
        ProcessedFrame processed{};
        processed.kind = WireFrameKind::encrypted_smb2;
        processed.authenticated = false;
        processed.plaintext_inspected = false;
        return processed;
    }

    std::vector<std::uint8_t> plaintext;
    TransformCryptoContext context{};
    context.cipher = session->second.cipher;
    context.header = frame.header;
    context.header_bytes = wire_payload.subspan(0, kTransformHeaderSize);
    context.ciphertext = frame.encrypted_payload;
    auto decrypt_result = decrypt_callback_(context, plaintext);
    if (!decrypt_result) {
        return decrypt_result.error();
    }
    if (plaintext.size() !=
        static_cast<std::size_t>(frame.header.original_message_size)) {
        return make_error(
            ErrorCode::authenticated_size_mismatch, 36,
            "decrypted plaintext size differs from OriginalMessageSize");
    }

    auto inspected =
        inspect_plaintext(plaintext, session_id, true, direction);
    if (!inspected) {
        return inspected.error();
    }

    auto nonce_result =
        nonce_registry_.check_and_record(session_id, frame.header.nonce);
    if (!nonce_result) {
        return nonce_result.error();
    }
    return inspected.value();
}

Result<ProcessedFrame> Smb311Guard::inspect_plaintext(
    const std::vector<std::uint8_t>& bytes,
    std::uint64_t expected_session_id,
    bool authenticated,
    Direction direction) {
    const ByteSpan plaintext(bytes);
    if (classify_wire_frame(plaintext) != WireFrameKind::plaintext_smb2) {
        return make_error(ErrorCode::invalid_magic, 0,
                          "decrypted message is not SMB2");
    }
    auto frame_result = parse_smb2_frame(plaintext, policy_.frames);
    if (!frame_result) {
        return frame_result.error();
    }
    for (const Smb2Segment& segment : frame_result.value().messages) {
        auto direction_result = validate_direction(segment.header, direction);
        if (!direction_result) {
            return direction_result.error();
        }
        if (segment.header.session_id != expected_session_id) {
            return make_error(
                ErrorCode::session_binding_violation, segment.offset + 40U,
                "decrypted SMB2 SessionId differs from the transform SessionId");
        }
        if (is_negotiate_or_session_setup(segment.header.command)) {
            return make_error(ErrorCode::invalid_state, segment.offset,
                              "decrypted handshake message is not allowed");
        }
    }

    ProcessedFrame processed{};
    processed.kind = WireFrameKind::encrypted_smb2;
    processed.authenticated = authenticated;
    processed.plaintext_inspected = true;
    processed.plaintext = bytes;
    return processed;
}

Validation Smb311Guard::enforce_encryption(std::uint64_t session_id,
                                           std::uint16_t cipher) {
    if (session_id == 0U) {
        return make_error(ErrorCode::session_binding_violation, 0,
                          "SessionId zero cannot be encryption-bound");
    }
    if (!is_permitted_cipher(cipher, policy_.negotiate.require_gcm_only)) {
        return make_error(ErrorCode::unsupported_cipher, 0,
                          "cipher is not permitted by the negotiation policy");
    }
    if (sessions_.size() >= policy_.max_sessions &&
        sessions_.find(session_id) == sessions_.end()) {
        return make_error(ErrorCode::resource_limit, 0,
                          "session table limit reached");
    }
    SessionBinding binding{};
    binding.cipher = cipher;
    binding.encryption_required = true;
    sessions_[session_id] = binding;
    return success();
}

void Smb311Guard::close_session(std::uint64_t session_id) {
    sessions_.erase(session_id);
    nonce_registry_.clear_session(session_id);
}

bool Smb311Guard::encryption_required(std::uint64_t session_id) const {
    const auto session = sessions_.find(session_id);
    return session != sessions_.end() && session->second.encryption_required;
}

void Smb311Guard::reset() {
    preauth_.reset();
    nonce_registry_.clear();
    sessions_.clear();
    offered_ciphers_.clear();
    negotiated_cipher_.reset();
    state_ = HandshakeState::start;
    negotiate_request_seen_ = false;
}

}  // namespace smb311
