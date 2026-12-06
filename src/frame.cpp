#include "rail50159/frame.hpp"

#include "rail50159/byte_codec.hpp"

namespace rail50159 {

std::string frameTypeName(FrameType type) {
    switch (type) {
        case FrameType::Hello: return "Hello";
        case FrameType::HelloAck: return "HelloAck";
        case FrameType::HandshakeConfirm: return "HandshakeConfirm";
        case FrameType::Data: return "Data";
        case FrameType::Ack: return "Ack";
        case FrameType::CloseRequest: return "CloseRequest";
        case FrameType::CloseAck: return "CloseAck";
    }
    return "Unknown";
}

std::string authSuiteName(AuthSuite suite) {
    switch (suite) {
        case AuthSuite::None: return "None";
        case AuthSuite::Crc32: return "Crc32";
        case AuthSuite::HmacSha256: return "HmacSha256";
    }
    return "Unknown";
}

Bytes encodeU64Payload(std::uint64_t value) {
    Bytes payload;
    appendU64Le(payload, value);
    return payload;
}

ErrorCode decodeU64Payload(const Bytes& payload, std::uint64_t& value) {
    if (payload.size() != 8U) {
        return ErrorCode::PayloadTooShort;
    }
    value = readU64Le(payload.data());
    return ErrorCode::Ok;
}

Bytes encodeHelloPayload(std::uint64_t client_nonce) {
    return encodeU64Payload(client_nonce);
}

ErrorCode decodeHelloPayload(const Bytes& payload, std::uint64_t& client_nonce) {
    return decodeU64Payload(payload, client_nonce);
}

Bytes encodeHelloAckPayload(std::uint64_t server_nonce, std::uint64_t client_nonce_echo) {
    Bytes payload;
    appendU64Le(payload, server_nonce);
    appendU64Le(payload, client_nonce_echo);
    return payload;
}

ErrorCode decodeHelloAckPayload(const Bytes& payload, std::uint64_t& server_nonce,
                                std::uint64_t& client_nonce_echo) {
    if (payload.size() != 16U) {
        return ErrorCode::PayloadTooShort;
    }
    server_nonce = readU64Le(payload.data());
    client_nonce_echo = readU64Le(payload.data() + 8U);
    return ErrorCode::Ok;
}

Bytes encodeConfirmPayload(std::uint64_t server_nonce_echo) {
    return encodeU64Payload(server_nonce_echo);
}

ErrorCode decodeConfirmPayload(const Bytes& payload, std::uint64_t& server_nonce_echo) {
    return decodeU64Payload(payload, server_nonce_echo);
}

Bytes encodeAckPayload(std::uint32_t acknowledged_sequence) {
    Bytes payload;
    appendU32Le(payload, acknowledged_sequence);
    return payload;
}

ErrorCode decodeAckPayload(const Bytes& payload, std::uint32_t& acknowledged_sequence) {
    if (payload.size() != 4U) {
        return ErrorCode::PayloadTooShort;
    }
    acknowledged_sequence = readU32Le(payload.data());
    return ErrorCode::Ok;
}

}  // namespace rail50159
