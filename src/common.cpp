#include "eap_ikev2/common.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace eap_ikev2 {

std::string errorCodeName(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InvalidEapFrame: return "InvalidEapFrame";
    case ErrorCode::UnsupportedEapCode: return "UnsupportedEapCode";
    case ErrorCode::UnsupportedEapType: return "UnsupportedEapType";
    case ErrorCode::IdentifierMismatch: return "IdentifierMismatch";
    case ErrorCode::FragmentProtocol: return "FragmentProtocol";
    case ErrorCode::LengthOverflow: return "LengthOverflow";
    case ErrorCode::TruncatedFrame: return "TruncatedFrame";
    case ErrorCode::InvalidIkeHeader: return "InvalidIkeHeader";
    case ErrorCode::UnsupportedSaProfile: return "UnsupportedSaProfile";
    case ErrorCode::CryptoFailure: return "CryptoFailure";
    case ErrorCode::AuthenticationFailed: return "AuthenticationFailed";
    case ErrorCode::IdentityMismatch: return "IdentityMismatch";
    case ErrorCode::ResultNotVerified: return "ResultNotVerified";
    case ErrorCode::PlaintextResultDowngrade: return "PlaintextResultDowngrade";
    case ErrorCode::ReplayDetected: return "ReplayDetected";
    case ErrorCode::InvalidState: return "InvalidState";
    case ErrorCode::ConfigurationError: return "ConfigurationError";
    }
    return "Unknown";
}

std::uint16_t loadBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t loadBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

void storeBe16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 8);
    data[1] = static_cast<std::uint8_t>(value);
}

void storeBe32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value >> 24);
    data[1] = static_cast<std::uint8_t>(value >> 16);
    data[2] = static_cast<std::uint8_t>(value >> 8);
    data[3] = static_cast<std::uint8_t>(value);
}

Bytes concatBytes(std::initializer_list<Bytes> parts) {
    std::size_t total = 0;
    for (const Bytes& part : parts) total += part.size();
    Bytes result;
    result.reserve(total);
    for (const Bytes& part : parts) result.insert(result.end(), part.begin(), part.end());
    return result;
}

Bytes concatBytes(const Bytes& a, const Bytes& b) {
    Bytes result;
    result.reserve(a.size() + b.size());
    result.insert(result.end(), a.begin(), a.end());
    result.insert(result.end(), b.begin(), b.end());
    return result;
}

std::string toHex(const std::uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        result[i * 2] = digits[data[i] >> 4];
        result[i * 2 + 1] = digits[data[i] & 0x0f];
    }
    return result;
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

Bytes fromHex(const std::string& text) {
    if (text.size() % 2 != 0) throw EngineError(ErrorCode::ConfigurationError, "odd-length hex string");
    Bytes result;
    result.reserve(text.size() / 2);
    auto nibble = [](char c) -> int {
        unsigned char uc = static_cast<unsigned char>(c);
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        (void)uc;
        throw EngineError(ErrorCode::ConfigurationError, "invalid hexadecimal character");
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        result.push_back(static_cast<std::uint8_t>((nibble(text[i]) << 4) | nibble(text[i + 1])));
    }
    return result;
}

Bytes bytesFromText(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right, std::size_t length) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < length; ++i) diff |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    return diff == 0;
}

bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) return false;
    return constantTimeEqual(left.data(), right.data(), left.size());
}

void secureWipe(Bytes& data) {
    if (!data.empty()) {
        std::memset(data.data(), 0, data.size());
        data.clear();
        data.shrink_to_fit();
    }
}

std::uint8_t Reader::readU8() {
    if (remaining() < 1) throw EngineError(ErrorCode::TruncatedFrame, "truncated u8 read");
    return data_[position_++];
}

std::uint16_t Reader::readBe16() {
    if (remaining() < 2) throw EngineError(ErrorCode::TruncatedFrame, "truncated u16 read");
    std::uint16_t value = loadBe16(data_ + position_);
    position_ += 2;
    return value;
}

std::uint32_t Reader::readBe32() {
    if (remaining() < 4) throw EngineError(ErrorCode::TruncatedFrame, "truncated u32 read");
    std::uint32_t value = loadBe32(data_ + position_);
    position_ += 4;
    return value;
}

Bytes Reader::readBytes(std::size_t length) {
    if (remaining() < length) throw EngineError(ErrorCode::TruncatedFrame, "truncated byte read");
    Bytes result(data_ + position_, data_ + position_ + length);
    position_ += length;
    return result;
}

void Reader::skip(std::size_t length) {
    if (remaining() < length) throw EngineError(ErrorCode::TruncatedFrame, "truncated skip");
    position_ += length;
}

const std::uint8_t* Reader::peek(std::size_t length) {
    if (remaining() < length) throw EngineError(ErrorCode::TruncatedFrame, "truncated peek");
    return data_ + position_;
}

void Writer::writeU8(std::uint8_t value) { bytes_.push_back(value); }

void Writer::writeBe16(std::uint16_t value) {
    std::uint8_t encoded[2];
    storeBe16(encoded, value);
    writeBytes(encoded, sizeof(encoded));
}

void Writer::writeBe32(std::uint32_t value) {
    std::uint8_t encoded[4];
    storeBe32(encoded, value);
    writeBytes(encoded, sizeof(encoded));
}

void Writer::writeBytes(const std::uint8_t* data, std::size_t length) {
    bytes_.insert(bytes_.end(), data, data + length);
}

void Writer::writeBytes(const Bytes& bytes) { writeBytes(bytes.data(), bytes.size()); }

void Writer::writeZero(std::size_t length) { bytes_.insert(bytes_.end(), length, 0); }

} // namespace eap_ikev2
