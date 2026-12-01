#include "tls13_guard/tls13_guard.hpp"

#include <utility>

namespace tls13_guard {

Tls13Guard::Tls13Guard(GuardPolicy policy)
    : policy_(std::move(policy)),
      owned_replay_(policy_.replay),
      tickets_(nullptr),
      replay_(&owned_replay_),
      client_framer_(policy_.max_record_length),
      server_framer_(policy_.max_record_length),
      client_handshake_(policy_.max_handshake_message_length),
      server_handshake_(policy_.max_handshake_message_length) {}

Tls13Guard::Tls13Guard(GuardPolicy policy,
                       TicketRegistry& tickets,
                       ReplayWindow& replay_window)
    : policy_(std::move(policy)),
      owned_replay_(policy_.replay),
      tickets_(&tickets),
      replay_(&replay_window),
      client_framer_(policy_.max_record_length),
      server_framer_(policy_.max_record_length),
      client_handshake_(policy_.max_handshake_message_length),
      server_handshake_(policy_.max_handshake_message_length) {}

void Tls13Guard::reset() {
    client_framer_.reset();
    server_framer_.reset();
    client_handshake_.reset();
    server_handshake_.reset();
    client_state_ = DirectionState{};
    server_state_ = DirectionState{};
    report_ = GuardReport{};
    failed_ = false;
}

Status Tls13Guard::feed_client_to_server(ByteSpan data, std::uint64_t now_ms) {
    return process_chunk(Direction::ClientToServer, data, now_ms);
}

Status Tls13Guard::feed_server_to_client(ByteSpan data, std::uint64_t now_ms) {
    return process_chunk(Direction::ServerToClient, data, now_ms);
}

Status Tls13Guard::check_request(std::string_view method, bool in_early_data) const {
    return evaluate_request_method(method, in_early_data, policy_.early_data);
}

Status Tls13Guard::check_early_data_request(std::string_view method) const {
    return check_request(method, report_.early_data_gate_passed);
}

Status Tls13Guard::mark_handshake_completed() {
    if (failed_) {
        return Status::failure(ErrorCode::GuardFailed, "guard is in failed state");
    }
    if (report_.stage != SessionStage::ClientProtectedFlight &&
        report_.stage != SessionStage::Completed) {
        return Status::failure(ErrorCode::IllegalHandshakeOrder,
                               "handshake cannot be marked complete before protected client flight");
    }
    report_.handshake_completed = true;
    report_.stage = SessionStage::Completed;
    return Status::success();
}

Status Tls13Guard::fail(ErrorCode code, std::string message) {
    failed_ = true;
    report_.failed = true;
    report_.stage = SessionStage::Failed;
    report_.last_error = code;
    report_.last_message = message;
    return Status::failure(code, std::move(message));
}

Status Tls13Guard::process_chunk(Direction direction, ByteSpan data, std::uint64_t now_ms) {
    if (failed_) {
        return Status::failure(ErrorCode::GuardFailed,
                               "guard already rejected the flow; reset() before reuse");
    }

    RecordFramer& framer =
        direction == Direction::ClientToServer ? client_framer_ : server_framer_;
    std::vector<Record> records;
    Status framing_status = framer.feed(data, records);
    if (!framing_status.ok()) {
        return fail(framing_status.code, framing_status.message);
    }

    for (const Record& record : records) {
        Status record_status = process_record(direction, record, now_ms);
        if (!record_status.ok()) {
            return record_status;
        }
    }
    return Status::success();
}

Status Tls13Guard::process_record(Direction direction,
                                 const Record& record,
                                 std::uint64_t now_ms) {
    ++report_.records_processed;

    if (policy_.enforce_legacy_record_version &&
        record.header.legacy_record_version != 0x0301U &&
        record.header.legacy_record_version != 0x0303U) {
        return fail(ErrorCode::InvalidLegacyVersion,
                    "TLS record legacy_record_version must be 0x0301 or 0x0303");
    }

    switch (static_cast<ContentType>(record.header.content_type)) {
        case ContentType::ChangeCipherSpec:
            return process_change_cipher_spec(direction, record);
        case ContentType::Alert:
            return Status::success();
        case ContentType::Handshake:
            return process_handshake_record(direction, record, now_ms);
        case ContentType::ApplicationData:
            return process_protected_record(direction, record);
        default:
            return fail(ErrorCode::UnknownContentType,
                       "unknown TLS record content type " +
                           std::to_string(record.header.content_type));
    }
}

Status Tls13Guard::process_change_cipher_spec(Direction direction, const Record& record) {
    if (record.payload.size() != 1U || record.payload[0] != 0x01U) {
        return fail(ErrorCode::InvalidChangeCipherSpec,
                    "ChangeCipherSpec must contain exactly one 0x01 byte");
    }

    DirectionState& state = direction_state(direction);
    ++state.change_cipher_spec_count;
    if (direction == Direction::ClientToServer) {
        report_.client_change_cipher_spec_count = state.change_cipher_spec_count;
    } else {
        report_.server_change_cipher_spec_count = state.change_cipher_spec_count;
    }

    if (state.change_cipher_spec_count > policy_.max_change_cipher_spec_per_direction) {
        return fail(ErrorCode::ChangeCipherSpecFlood,
                    "ChangeCipherSpec count exceeds the single compatibility message limit");
    }

    if (direction == Direction::ServerToClient) {
        if (!report_.client_hello_seen || !report_.server_hello_seen) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "server ChangeCipherSpec must follow ServerHello");
        }
    } else {
        if (!report_.client_hello_seen || !report_.server_hello_seen ||
            !report_.server_protected_flight_seen) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "client ChangeCipherSpec must follow the server protected flight");
        }
    }

    state.protection_phase = ProtectionPhase::Protected;
    return Status::success();
}

Status Tls13Guard::process_handshake_record(Direction direction,
                                            const Record& record,
                                            std::uint64_t now_ms) {
    DirectionState& state = direction_state(direction);
    if (state.protection_phase == ProtectionPhase::Protected) {
        return fail(ErrorCode::PlaintextAfterCipherSpec,
                    "plaintext handshake record after ChangeCipherSpec crosses key phase");
    }
    if (record.payload.empty()) {
        return fail(ErrorCode::TruncatedHandshakeHeader,
                    "handshake record payload is empty");
    }
    if (direction == Direction::ServerToClient && !report_.client_hello_seen) {
        return fail(ErrorCode::IllegalHandshakeOrder,
                    "server handshake data arrived before ClientHello");
    }

    HandshakeReassembler& reassembler =
        direction == Direction::ClientToServer ? client_handshake_ : server_handshake_;
    std::vector<HandshakeMessage> messages;
    Status reassembly_status =
        reassembler.append(ByteSpan(record.payload), ProtectionPhase::Plaintext, messages);
    if (!reassembly_status.ok()) {
        return fail(reassembly_status.code, reassembly_status.message);
    }

    for (const HandshakeMessage& message : messages) {
        ++report_.handshake_messages_processed;
        Status message_status = process_handshake_message(direction, message, now_ms);
        if (!message_status.ok()) {
            return message_status;
        }
    }
    return Status::success();
}

Status Tls13Guard::process_protected_record(Direction direction, const Record&) {
    DirectionState& state = direction_state(direction);
    state.protection_phase = ProtectionPhase::Protected;

    if (direction == Direction::ClientToServer) {
        if (!report_.client_hello_seen) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "client protected record arrived before ClientHello");
        }

        if (!report_.server_hello_seen) {
            if (report_.early_data_offered && report_.early_data_gate_passed) {
                report_.early_data_record_seen = true;
                return Status::success();
            }
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "client protected record before ServerHello requires accepted 0-RTT");
        }

        if (!report_.server_protected_flight_seen) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "client protected record arrived before server protected flight");
        }

        report_.client_protected_record_seen = true;
        if (report_.stage == SessionStage::ServerProtectedFlight) {
            report_.stage = SessionStage::ClientProtectedFlight;
        }
        return Status::success();
    }

    if (!report_.client_hello_seen) {
        return fail(ErrorCode::IllegalHandshakeOrder,
                    "server protected record arrived before ClientHello");
    }
    if (!report_.server_hello_seen) {
        return fail(ErrorCode::IllegalHandshakeOrder,
                    "server protected record arrived before ServerHello");
    }

    report_.server_protected_flight_seen = true;
    if (report_.stage == SessionStage::ServerHelloSeen ||
        report_.stage == SessionStage::HelloRetryRequestSeen) {
        report_.stage = SessionStage::ServerProtectedFlight;
    }
    return Status::success();
}

Status Tls13Guard::process_handshake_message(Direction direction,
                                            const HandshakeMessage& message,
                                            std::uint64_t now_ms) {
    if (message.type == static_cast<Byte>(HandshakeType::ClientHello)) {
        if (direction != Direction::ClientToServer) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "ClientHello arrived from server direction");
        }

        ++report_.client_hello_count;
        const bool retry_after_hello_retry_request =
            report_.hello_retry_request_seen && !report_.server_hello_seen &&
            report_.client_hello_count == 2U;
        if (report_.client_hello_seen && !retry_after_hello_retry_request) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "duplicate ClientHello outside HelloRetryRequest flow");
        }

        ClientHelloInfo client_hello;
        Status parse_status = parse_client_hello(message, client_hello);
        if (!parse_status.ok()) {
            return fail(parse_status.code, parse_status.message);
        }

        report_.client_hello_seen = true;
        report_.stage = SessionStage::ClientHelloSeen;
        return assess_client_hello(client_hello, now_ms);
    }

    if (message.type == static_cast<Byte>(HandshakeType::ServerHello)) {
        if (direction != Direction::ServerToClient) {
            return fail(ErrorCode::IllegalHandshakeOrder,
                        "ServerHello arrived from client direction");
        }

        ServerHelloInfo server_hello;
        Status parse_status = parse_server_hello(message, server_hello);
        if (!parse_status.ok()) {
            return fail(parse_status.code, parse_status.message);
        }

        if (server_hello.hello_retry_request) {
            if (report_.hello_retry_request_seen || report_.server_hello_seen) {
                return fail(ErrorCode::IllegalHandshakeOrder,
                            "duplicate HelloRetryRequest/ServerHello");
            }
            report_.hello_retry_request_seen = true;
            report_.stage = SessionStage::HelloRetryRequestSeen;
        } else {
            if (report_.server_hello_seen) {
                return fail(ErrorCode::IllegalHandshakeOrder,
                            "duplicate ServerHello");
            }
            report_.server_hello_seen = true;
            report_.stage = SessionStage::ServerHelloSeen;
        }

        return assess_server_hello(server_hello);
    }

    return fail(ErrorCode::IllegalHandshakeOrder,
                "plaintext handshake message type " + std::to_string(message.type) +
                    " is not legal before the TLS 1.3 protected flight");
}

Status Tls13Guard::assess_client_hello(const ClientHelloInfo& client_hello,
                                      std::uint64_t now_ms) {
    if (policy_.require_tls13_client_supported_version) {
        if (!client_hello.supported_versions_present) {
            return fail(ErrorCode::MissingSupportedVersions,
                        "ClientHello supported_versions extension is missing");
        }
        bool supports_tls13 = false;
        for (const std::uint16_t version : client_hello.supported_versions) {
            if (version == 0x0304U) {
                supports_tls13 = true;
                break;
            }
        }
        if (!supports_tls13) {
            return fail(ErrorCode::UnsupportedTlsVersion,
                        "ClientHello does not offer TLS 1.3 (0x0304)");
        }
    }

    if (client_hello.psk_present) {
        if (policy_.enforce_psk_last_extension &&
            (!client_hello.psk_extension_index_valid ||
             client_hello.psk_extension_index + 1U != client_hello.extensions.size())) {
            return fail(ErrorCode::PskNotLastExtension,
                        "pre_shared_key must be the last ClientHello extension");
        }
        if (policy_.require_psk_key_exchange_modes && !client_hello.psk_modes_present) {
            return fail(ErrorCode::MissingPskKeyExchangeModes,
                        "psk_key_exchange_modes extension is required with pre_shared_key");
        }
    }

    if (client_hello.early_data_present) {
        if (!client_hello.psk_present || client_hello.psk_identities.empty() ||
            client_hello.psk_binders.empty() ||
            client_hello.psk_identities.size() != client_hello.psk_binders.size()) {
            return fail(ErrorCode::EarlyDataWithoutPsk,
                        "early_data requires a paired pre_shared_key ticket and binder");
        }

        report_.early_data_offered = true;
        for (std::size_t index = 0; index < client_hello.psk_identities.size(); ++index) {
            const PskIdentity& identity = client_hello.psk_identities[index];
            const PskBinder& binder = client_hello.psk_binders[index];

            TicketInfo ticket;
            if (!tickets_->find(identity.ticket_id, ticket)) {
                return fail(ErrorCode::UnknownTicket,
                            "no server ticket metadata for PSK identity");
            }

            TicketAgeAssessment age_assessment;
            Status age_status = validate_ticket_age(
                ticket, identity.obfuscated_ticket_age, now_ms, policy_.age, age_assessment);
            if (!age_status.ok()) {
                return fail(age_status.code, age_status.message);
            }

            if (replay_->check_and_remember(identity.ticket_id, binder.binder, now_ms)) {
                return fail(ErrorCode::ReplayDetected,
                            "0-RTT PSK ticket/binder pair is inside the replay window");
            }
        }
        report_.early_data_gate_passed = true;
    }

    return Status::success();
}

Status Tls13Guard::assess_server_hello(const ServerHelloInfo& server_hello) {
    if (policy_.reject_downgrade_sentinel && server_hello.downgrade_sentinel) {
        report_.downgrade_sentinel_detected = true;
        return fail(ErrorCode::DowngradeSentinel,
                    "ServerHello.random contains an RFC 8446 downgrade protection sentinel");
    }

    if (policy_.require_tls13_server_selected_version) {
        if (!server_hello.supported_versions_present) {
            return fail(ErrorCode::MissingSupportedVersions,
                        "ServerHello supported_versions extension is missing");
        }
        if (server_hello.selected_version != 0x0304U) {
            return fail(ErrorCode::UnsupportedTlsVersion,
                        "ServerHello selected a version other than TLS 1.3 (0x0304)");
        }
    }

    return Status::success();
}

}  // namespace tls13_guard
