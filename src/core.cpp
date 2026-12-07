#include "seos/core.hpp"

#include <chrono>
#include <cstring>
#include <random>
#include <stdexcept>

namespace seos {

const char* statusName(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidArgument: return "InvalidArgument";
        case Status::MalformedPayload: return "MalformedPayload";
        case Status::ReflectionRejected: return "ReflectionRejected";
        case Status::CrossAdfRejected: return "CrossAdfRejected";
        case Status::AuthenticationFailed: return "AuthenticationFailed";
        case Status::NotAuthenticated: return "NotAuthenticated";
        case Status::HandshakeNotStarted: return "HandshakeNotStarted";
        case Status::SscRollback: return "SscRollback";
        case Status::ReplayDetected: return "ReplayDetected";
        case Status::MacInvalid: return "MacInvalid";
        case Status::PaddingInvalid: return "PaddingInvalid";
        case Status::SecureRejected: return "SecureRejected";
    }
    return "UnknownStatus";
}

namespace {

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

const char* kHexDigits = "0123456789abcdef";

}  // namespace

Bytes hexDecode(const std::string& hex) {
    if ((hex.size() & 1U) != 0) {
        throw std::invalid_argument("hex string must have even length");
    }
    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int high = hexNibble(hex[i]);
        int low = hexNibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("hex string contains a non-hex character");
        }
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::string hexEncode(const Bytes& data) {
    return hexEncode(data.data(), data.size());
}

std::string hexEncode(const std::uint8_t* data, std::size_t length) {
    std::string out;
    out.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out[2 * i] = kHexDigits[data[i] >> 4];
        out[2 * i + 1] = kHexDigits[data[i] & 0x0F];
    }
    return out;
}

void appendBe16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void appendBe32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void appendBe64(Bytes& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
    }
}

Bytes be64Bytes(std::uint64_t value) {
    Bytes out;
    out.reserve(8);
    appendBe64(out, value);
    return out;
}

std::uint16_t getBe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t getBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t getBe64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

Bytes concatBytes(std::initializer_list<Bytes> parts) {
    std::size_t total = 0;
    for (const Bytes& part : parts) total += part.size();
    Bytes out;
    out.reserve(total);
    for (const Bytes& part : parts) {
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

Bytes sliceBytes(const Bytes& data, std::size_t offset, std::size_t length) {
    if (offset > data.size() || length > data.size() - offset) {
        throw std::out_of_range("sliceBytes out of range");
    }
    return Bytes(data.begin() + static_cast<std::ptrdiff_t>(offset),
                 data.begin() + static_cast<std::ptrdiff_t>(offset + length));
}

Bytes randomBytes(std::size_t length) {
    Bytes out(length);
    if (length == 0) return out;

    std::random_device rd;
    std::mt19937_64 rng(
        static_cast<std::uint64_t>(rd()) ^
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()));

    for (std::size_t i = 0; i < length; i += 8) {
        std::uint64_t word = rng();
        std::size_t take = (length - i < 8) ? (length - i) : 8;
        std::memcpy(out.data() + i, &word, take);
    }
    return out;
}

bool constantTimeEqual(const std::uint8_t* a, std::size_t aSize,
                       const std::uint8_t* b, std::size_t bSize) {
    if (aSize != bSize) return false;
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < aSize; ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool constantTimeEqual(const Bytes& a, const Bytes& b) {
    return constantTimeEqual(a.data(), a.size(), b.data(), b.size());
}

void secureWipe(void* data, std::size_t length) {
    if (data == nullptr || length == 0) return;
    volatile std::uint8_t* p = static_cast<volatile std::uint8_t*>(data);
    while (length-- > 0) {
        *p++ = 0;
    }
}

void secureWipe(Bytes& data) {
    secureWipe(data.data(), data.size());
    data.clear();
}

}  // namespace seos
