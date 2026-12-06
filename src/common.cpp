#include "p25_security/common.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace p25sec {

const char* error_name(Error error) {
    switch (error) {
        case Error::Ok: return "Ok";
        case Error::InvalidArgument: return "InvalidArgument";
        case Error::BufferTooSmall: return "BufferTooSmall";
        case Error::InvalidBitLayout: return "InvalidBitLayout";
        case Error::InvalidNac: return "InvalidNac";
        case Error::InvalidUnitId: return "InvalidUnitId";
        case Error::InvalidRs: return "InvalidRs";
        case Error::InvalidMi: return "InvalidMi";
        case Error::UnsupportedAlgid: return "UnsupportedAlgid";
        case Error::PlaintextDowngrade: return "PlaintextDowngrade";
        case Error::NacMismatch: return "NacMismatch";
        case Error::UnitMismatch: return "UnitMismatch";
        case Error::SyncDesynchronization: return "SyncDesynchronization";
        case Error::MiReplay: return "MiReplay";
        case Error::ChallengeReplay: return "ChallengeReplay";
        case Error::BadResponse: return "BadResponse";
        case Error::UnknownPrincipal: return "UnknownPrincipal";
        case Error::InvalidKeyLength: return "InvalidKeyLength";
        case Error::CryptoFailure: return "CryptoFailure";
    }
    return "UnknownError";
}

std::string error_description(Error error) {
    switch (error) {
        case Error::Ok: return "OK";
        case Error::InvalidArgument: return "invalid argument";
        case Error::BufferTooSmall: return "buffer is too small";
        case Error::InvalidBitLayout: return "bit layout does not contain the requested fields";
        case Error::InvalidNac: return "NAC is outside the 12-bit range";
        case Error::InvalidUnitId: return "Unit ID is outside the 24-bit range";
        case Error::InvalidRs: return "RS must be exactly 80 bits (10 octets)";
        case Error::InvalidMi: return "MI is not a valid nonzero 72-bit sync vector";
        case Error::UnsupportedAlgid: return "ALGID is not enabled by the active policy";
        case Error::PlaintextDowngrade: return "cleartext ALGID 0x80 is rejected by strong policy";
        case Error::NacMismatch: return "NAC does not match the authenticated session";
        case Error::UnitMismatch: return "Unit ID does not match the authenticated principal";
        case Error::SyncDesynchronization: return "MI is not on the expected LFSR superframe sequence";
        case Error::MiReplay: return "MI belongs to an already observed superframe";
        case Error::ChallengeReplay: return "RS challenge seed has already been consumed";
        case Error::BadResponse: return "LLA RES1 response does not match the shared key";
        case Error::UnknownPrincipal: return "no LLA key is provisioned for this Unit ID and NAC";
        case Error::InvalidKeyLength: return "key length does not match the selected algorithm";
        case Error::CryptoFailure: return "cryptographic operation failed";
    }
    return error_name(error);
}

bool constant_time_equal(const Byte* left, const Byte* right, std::size_t length) noexcept {
    Byte difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<Byte>(difference ^ static_cast<Byte>(left[index] ^ right[index]));
    }
    return difference == 0;
}

bool constant_time_equal(const Bytes& left, const Bytes& right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    return constant_time_equal(left.data(), right.data(), left.size());
}

bool constant_time_equal(const AesBlock& left, const AesBlock& right) noexcept {
    return constant_time_equal(left.data(), right.data(), left.size());
}

std::string hex_encode(const Byte* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2] = digits[(data[index] >> 4) & 0x0F];
        result[index * 2 + 1] = digits[data[index] & 0x0F];
    }
    return result;
}

std::string hex_encode(const Bytes& data) {
    return hex_encode(data.data(), data.size());
}

std::string hex_encode(const Mi& data) {
    return hex_encode(data.data(), data.size());
}

std::string hex_encode(const Rs& data) {
    return hex_encode(data.data(), data.size());
}

Bytes hex_decode(const std::string& text) {
    auto nibble = [](char character) -> int {
        if (character >= '0' && character <= '9') return character - '0';
        if (character >= 'a' && character <= 'f') return character - 'a' + 10;
        if (character >= 'A' && character <= 'F') return character - 'A' + 10;
        return -1;
    };

    Bytes result;
    result.reserve(text.size() / 2);
    for (std::size_t index = 0; index + 1 < text.size(); index += 2) {
        const int high = nibble(text[index]);
        const int low = nibble(text[index + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<Byte>((high << 4) | low));
    }
    return result;
}

std::uint16_t load_be16(const Byte* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

std::uint32_t load_be24(const Byte* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 16) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           static_cast<std::uint32_t>(data[2]);
}

std::uint32_t load_be32(const Byte* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load_be64(const Byte* data) noexcept {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value = (value << 8) | data[index];
    }
    return value;
}

void store_be16(Byte* data, std::uint16_t value) noexcept {
    data[0] = static_cast<Byte>(value >> 8);
    data[1] = static_cast<Byte>(value);
}

void store_be24(Byte* data, std::uint32_t value) noexcept {
    data[0] = static_cast<Byte>(value >> 16);
    data[1] = static_cast<Byte>(value >> 8);
    data[2] = static_cast<Byte>(value);
}

void store_be32(Byte* data, std::uint32_t value) noexcept {
    data[0] = static_cast<Byte>(value >> 24);
    data[1] = static_cast<Byte>(value >> 16);
    data[2] = static_cast<Byte>(value >> 8);
    data[3] = static_cast<Byte>(value);
}

void store_be64(Byte* data, std::uint64_t value) noexcept {
    for (int index = 7; index >= 0; --index) {
        data[index] = static_cast<Byte>(value & 0xFFU);
        value >>= 8;
    }
}

bool is_valid_nac(std::uint16_t nac) noexcept {
    return (nac & ~kNacMask) == 0;
}

bool is_valid_unit_id(std::uint32_t unit_id) noexcept {
    return (unit_id & ~kUnitIdMask) == 0;
}

} // namespace p25sec
