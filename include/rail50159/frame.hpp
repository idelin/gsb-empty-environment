#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "rail50159/common.hpp"

namespace rail50159 {

// Little-endian binary frame. The four magic bytes serialize as "EN50".
constexpr std::uint32_t kFrameMagic = 0x30354E45U;
constexpr std::uint8_t kFrameVersion = 1U;

constexpr std::size_t kMacSize = 32U;
constexpr std::size_t kCrcFieldOffset = 54U;
constexpr std::size_t kCrcCoveredSize = 54U;
constexpr std::size_t kMacInputHeaderSize = 58U;
constexpr std::size_t kMacFieldOffset = 58U;
constexpr std::size_t kWireHeaderSize = 90U;

enum class FrameType : std::uint8_t {
    Hello = 1,
    HelloAck = 2,
    HandshakeConfirm = 3,
    Data = 4,
    Ack = 5,
    CloseRequest = 6,
    CloseAck = 7
};

enum class AuthSuite : std::uint8_t {
    None = 0,
    Crc32 = 1,
    HmacSha256 = 2
};

enum class FrameFlags : std::uint16_t {
    None = 0,
    Retransmitted = 1U << 0
};

struct SecurityHeader {
    std::uint32_t magic = kFrameMagic;
    std::uint8_t version = kFrameVersion;
    FrameType type = FrameType::Data;
    std::uint16_t header_length = static_cast<std::uint16_t>(kWireHeaderSize);
    std::uint16_t flags = 0;
    AuthSuite auth_suite = AuthSuite::HmacSha256;
    std::uint32_t sender_etcs_id = 0;
    std::uint32_t receiver_etcs_id = 0;
    std::uint32_t connection_instance = 0;
    std::uint32_t sequence = 0;
    std::uint64_t local_timestamp_us = 0;
    std::uint64_t echo_timestamp_us = 0;
    std::uint64_t nonce = 0;
    std::uint32_t crc32 = 0;
};

struct DecodedFrame {
    SecurityHeader header;
    Bytes payload;
    std::array<std::uint8_t, kMacSize> mac{};
};

std::string frameTypeName(FrameType type);
std::string authSuiteName(AuthSuite suite);

Bytes encodeU64Payload(std::uint64_t value);
ErrorCode decodeU64Payload(const Bytes& payload, std::uint64_t& value);

Bytes encodeHelloPayload(std::uint64_t client_nonce);
ErrorCode decodeHelloPayload(const Bytes& payload, std::uint64_t& client_nonce);

Bytes encodeHelloAckPayload(std::uint64_t server_nonce, std::uint64_t client_nonce_echo);
ErrorCode decodeHelloAckPayload(const Bytes& payload, std::uint64_t& server_nonce,
                                std::uint64_t& client_nonce_echo);

Bytes encodeConfirmPayload(std::uint64_t server_nonce_echo);
ErrorCode decodeConfirmPayload(const Bytes& payload, std::uint64_t& server_nonce_echo);

Bytes encodeAckPayload(std::uint32_t acknowledged_sequence);
ErrorCode decodeAckPayload(const Bytes& payload, std::uint32_t& acknowledged_sequence);

}  // namespace rail50159
