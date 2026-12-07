#include "bissca/common.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bissca {

const char* errorCodeName(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::BadSync: return "BadSync";
        case ErrorCode::TruncatedPacket: return "TruncatedPacket";
        case ErrorCode::BadAdaptationField: return "BadAdaptationField";
        case ErrorCode::BadMagic: return "BadMagic";
        case ErrorCode::BadVersion: return "BadVersion";
        case ErrorCode::BadMessageType: return "BadMessageType";
        case ErrorCode::LengthMismatch: return "LengthMismatch";
        case ErrorCode::MessageTooShort: return "MessageTooShort";
        case ErrorCode::EmmTargetMismatch: return "EmmTargetMismatch";
        case ErrorCode::ReceiverRevoked: return "ReceiverRevoked";
        case ErrorCode::OaepDecodeFailed: return "OaepDecodeFailed";
        case ErrorCode::EswLengthInvalid: return "EswLengthInvalid";
        case ErrorCode::NoSessionKey: return "NoSessionKey";
        case ErrorCode::EcmMalformed: return "EcmMalformed";
        case ErrorCode::EcmMacFailed: return "EcmMacFailed";
        case ErrorCode::EcmCpReplay: return "EcmCpReplay";
        case ErrorCode::EcmPidMismatch: return "EcmPidMismatch";
        case ErrorCode::EcmDecryptFailed: return "EcmDecryptFailed";
        case ErrorCode::CleartextDowngrade: return "CleartextDowngrade";
        case ErrorCode::ReservedTsc: return "ReservedTsc";
        case ErrorCode::NoKeyForPid: return "NoKeyForPid";
        case ErrorCode::CrossPidKey: return "CrossPidKey";
        case ErrorCode::PayloadTooShort: return "PayloadTooShort";
        case ErrorCode::CryptoError: return "CryptoError";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

void throwError(ErrorCode code, const std::string& message) {
    throw BissCaError(code, std::string(errorCodeName(code)) + ": " + message);
}

std::string toHex(const uint8_t* data, size_t len) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[2 * i] = digits[(data[i] >> 4) & 0x0F];
        out[2 * i + 1] = digits[data[i] & 0x0F];
    }
    return out;
}

std::string toHex(const Bytes& bytes) {
    return toHex(bytes.data(), bytes.size());
}

Bytes fromHex(const std::string& hex) {
    if (hex.size() % 2 != 0) {
        throwError(ErrorCode::InvalidArgument, "hex string has odd length");
    }
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Bytes out;
    out.resize(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        int hi = nibble(hex[2 * i]);
        int lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            throwError(ErrorCode::InvalidArgument, "invalid hex character");
        }
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return out;
}

uint16_t readU16Be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readU32Be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t readU64Be(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

void writeU16Be(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

void writeU32Be(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

void writeU64Be(uint8_t* p, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(v & 0xFF);
        v >>= 8;
    }
}

uint8_t ByteReader::u8() {
    if (pos_ + 1 > n_) throwError(ErrorCode::MessageTooShort, "read u8 past end");
    return p_[pos_++];
}

uint16_t ByteReader::u16() {
    if (pos_ + 2 > n_) throwError(ErrorCode::MessageTooShort, "read u16 past end");
    uint16_t v = readU16Be(p_ + pos_);
    pos_ += 2;
    return v;
}

uint32_t ByteReader::u32() {
    if (pos_ + 4 > n_) throwError(ErrorCode::MessageTooShort, "read u32 past end");
    uint32_t v = readU32Be(p_ + pos_);
    pos_ += 4;
    return v;
}

Bytes ByteReader::takeBytes(size_t n) {
    if (pos_ + n > n_) throwError(ErrorCode::MessageTooShort, "read bytes past end");
    Bytes out(p_ + pos_, p_ + pos_ + n);
    pos_ += n;
    return out;
}

const uint8_t* ByteReader::peek(size_t n) {
    if (pos_ + n > n_) throwError(ErrorCode::MessageTooShort, "peek bytes past end");
    return p_ + pos_;
}

void ByteReader::skip(size_t n) {
    if (pos_ + n > n_) throwError(ErrorCode::MessageTooShort, "skip past end");
    pos_ += n;
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool constantTimeEqual(const Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) return false;
    return constantTimeEqual(a.data(), b.data(), a.size());
}

uint64_t Rng::nextU64() {
    uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void Rng::fill(uint8_t* out, size_t n) {
    size_t i = 0;
    while (i + 8 <= n) {
        uint64_t v = nextU64();
        std::memcpy(out + i, &v, 8); // little-endian host store; bytes are random either way
        i += 8;
    }
    if (i < n) {
        uint64_t v = nextU64();
        for (size_t j = 0; i < n; ++i, ++j) {
            out[i] = static_cast<uint8_t>((v >> (8 * j)) & 0xFF);
        }
    }
}

Bytes Rng::bytes(size_t n) {
    Bytes out(n);
    fill(out.data(), n);
    return out;
}

bool bitmapBitSet(const Bytes& bitmap, uint32_t index) {
    size_t byte = index / 8;
    unsigned bit = 7u - (index % 8); // MSB-first
    if (byte >= bitmap.size()) return false;
    return ((bitmap[byte] >> bit) & 0x01u) != 0;
}

void bitmapSetBit(Bytes& bitmap, uint32_t index) {
    size_t byte = index / 8;
    if (byte >= bitmap.size()) {
        bitmap.resize(byte + 1, 0);
    }
    unsigned bit = 7u - (index % 8);
    bitmap[byte] = static_cast<uint8_t>(bitmap[byte] | (1u << bit));
}

} // namespace bissca
