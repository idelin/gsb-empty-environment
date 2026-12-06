#include "rail50159/frame_codec.hpp"

#include <cstring>

#include "rail50159/byte_codec.hpp"
#include "rail50159/crc32.hpp"
#include "rail50159/hmac_sha256.hpp"

namespace rail50159 {

FrameCodec::FrameCodec(Bytes key) : key_(std::move(key)) {}

FrameCodec::FrameCodec(const std::string& key) : key_(bytesFromString(key)) {}

const Bytes& FrameCodec::key() const noexcept {
    return key_;
}

Bytes FrameCodec::seal(const SecurityHeader& header_template, const Bytes& payload) const {
    return buildFrame(header_template, payload, AuthSuite::HmacSha256, &key_);
}

Bytes FrameCodec::seal(const SecurityHeader& header_template, const std::string& payload) const {
    return seal(header_template, bytesFromString(payload));
}

Bytes FrameCodec::encodeCrcOnly(const SecurityHeader& header_template, const Bytes& payload) {
    return buildFrame(header_template, payload, AuthSuite::Crc32, nullptr);
}

ErrorCode FrameCodec::parseWire(const Bytes& wire, SecurityHeader& header,
                                std::array<std::uint8_t, kMacSize>& mac, Bytes& payload) {
    if (wire.size() < kWireHeaderSize) {
        return ErrorCode::FrameTooShort;
    }

    if (readU32Le(wire.data()) != kFrameMagic) {
        return ErrorCode::MagicMismatch;
    }
    if (wire[4] != kFrameVersion) {
        return ErrorCode::VersionMismatch;
    }
    if (readU16Le(wire.data() + 6U) != kWireHeaderSize) {
        return ErrorCode::HeaderLengthMismatch;
    }

    header = SecurityHeader{};
    header.magic = readU32Le(wire.data());
    header.version = wire[4];
    header.type = static_cast<FrameType>(wire[5]);
    header.header_length = readU16Le(wire.data() + 6U);
    header.flags = readU16Le(wire.data() + 8U);
    header.auth_suite = static_cast<AuthSuite>(wire[10]);
    header.sender_etcs_id = readU32Le(wire.data() + 14U);
    header.receiver_etcs_id = readU32Le(wire.data() + 18U);
    header.connection_instance = readU32Le(wire.data() + 22U);
    header.sequence = readU32Le(wire.data() + 26U);
    header.local_timestamp_us = readU64Le(wire.data() + 30U);
    header.echo_timestamp_us = readU64Le(wire.data() + 38U);
    header.nonce = readU64Le(wire.data() + 46U);
    header.crc32 = readU32Le(wire.data() + kCrcFieldOffset);

    std::memcpy(mac.data(), wire.data() + kMacFieldOffset, kMacSize);
    payload.assign(wire.begin() + static_cast<std::ptrdiff_t>(kWireHeaderSize), wire.end());
    return ErrorCode::Ok;
}

ErrorCode FrameCodec::open(const Bytes& wire, DecodedFrame& decoded) const {
    ErrorCode parse_code = parseWire(wire, decoded.header, decoded.mac, decoded.payload);
    if (parse_code != ErrorCode::Ok) {
        return parse_code;
    }

    Crc32 crc;
    crc.update(wire.data(), kCrcCoveredSize);
    crc.update(decoded.payload);
    if (crc.value() != decoded.header.crc32) {
        return ErrorCode::CrcMismatch;
    }

    if (decoded.header.auth_suite != AuthSuite::HmacSha256) {
        return ErrorCode::DowngradeRejected;
    }

    HmacSha256 hmac(key_);
    hmac.update(wire.data(), kMacInputHeaderSize);
    hmac.update(decoded.payload);
    const auto expected_mac = hmac.finalize();
    if (!constantTimeEqual(expected_mac.data(), decoded.mac.data(), kMacSize)) {
        return ErrorCode::MacMismatch;
    }

    return ErrorCode::Ok;
}

Bytes FrameCodec::buildFrame(const SecurityHeader& header_template, const Bytes& payload,
                              AuthSuite suite, const Bytes* mac_key) {
    Bytes header(kWireHeaderSize, 0U);

    writeU32Le(header.data() + 0U, kFrameMagic);
    header[4] = kFrameVersion;
    header[5] = static_cast<std::uint8_t>(header_template.type);
    writeU16Le(header.data() + 6U, kWireHeaderSize);
    writeU16Le(header.data() + 8U, header_template.flags);
    header[10] = static_cast<std::uint8_t>(suite);
    // Bytes 11..13 are reserved and remain zero.
    writeU32Le(header.data() + 14U, header_template.sender_etcs_id);
    writeU32Le(header.data() + 18U, header_template.receiver_etcs_id);
    writeU32Le(header.data() + 22U, header_template.connection_instance);
    writeU32Le(header.data() + 26U, header_template.sequence);
    writeU64Le(header.data() + 30U, header_template.local_timestamp_us);
    writeU64Le(header.data() + 38U, header_template.echo_timestamp_us);
    writeU64Le(header.data() + 46U, header_template.nonce);

    Crc32 crc;
    crc.update(header.data(), kCrcCoveredSize);
    crc.update(payload);
    const std::uint32_t safety_code = crc.value();
    writeU32Le(header.data() + kCrcFieldOffset, safety_code);

    if (suite == AuthSuite::HmacSha256 && mac_key != nullptr) {
        HmacSha256 hmac(*mac_key);
        hmac.update(header.data(), kMacInputHeaderSize);
        hmac.update(payload);
        const auto tag = hmac.finalize();
        std::memcpy(header.data() + kMacFieldOffset, tag.data(), kMacSize);
    }

    Bytes wire = std::move(header);
    wire.insert(wire.end(), payload.begin(), payload.end());
    return wire;
}

}  // namespace rail50159
