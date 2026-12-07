#include "cbke/common.hpp"

#include <cstring>

namespace cbke {

std::uint16_t load_be16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t load_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t load_be64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

void store_be16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    p[1] = static_cast<std::uint8_t>(value & 0xffu);
}

void store_be32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    p[3] = static_cast<std::uint8_t>(value & 0xffu);
}

void store_be64(std::uint8_t* p, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xffULL);
    }
}

namespace {

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

char hex_digit(int value) {
    return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
}

} // namespace

Bytes hex_decode(std::string_view hex) {
    Bytes out;
    out.reserve(hex.size() / 2);
    unsigned int nibble_index = 0;
    std::uint8_t byte_value = 0;
    for (char c : hex) {
        if (c == ' ' || c == ':' || c == '-' || c == '\n' || c == '\r' || c == '\t') {
            continue;
        }
        int nibble = hex_nibble(c);
        if (nibble < 0) {
            return Bytes{};
        }
        if ((nibble_index & 1u) == 0) {
            byte_value = static_cast<std::uint8_t>(nibble << 4);
        } else {
            byte_value |= static_cast<std::uint8_t>(nibble);
            out.push_back(byte_value);
            byte_value = 0;
        }
        ++nibble_index;
    }
    if ((nibble_index & 1u) != 0) {
        return Bytes{};
    }
    return out;
}

std::string hex_encode(const std::uint8_t* data, std::size_t length) {
    std::string out;
    out.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out[2 * i] = hex_digit(data[i] >> 4);
        out[2 * i + 1] = hex_digit(data[i] & 0x0f);
    }
    return out;
}

std::string hex_encode(const Bytes& data) {
    return hex_encode(data.data(), data.size());
}

Bytes bytes_from_string(std::string_view text) {
    return Bytes(text.begin(), text.end());
}

bool ct_equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference ^ (a[i] ^ b[i]));
    }
    return difference == 0;
}

bool ct_equal(const Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) {
        return false;
    }
    return ct_equal(a.data(), b.data(), a.size());
}

void append_bytes(Bytes& out, const void* data, std::size_t length) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + length);
}

void append_u8(Bytes& out, std::uint8_t value) {
    out.push_back(value);
}

void append_be16(Bytes& out, std::uint16_t value) {
    std::uint8_t buffer[2];
    store_be16(buffer, value);
    append_bytes(out, buffer, sizeof(buffer));
}

void append_be32(Bytes& out, std::uint32_t value) {
    std::uint8_t buffer[4];
    store_be32(buffer, value);
    append_bytes(out, buffer, sizeof(buffer));
}

void append_be64(Bytes& out, std::uint64_t value) {
    std::uint8_t buffer[8];
    store_be64(buffer, value);
    append_bytes(out, buffer, sizeof(buffer));
}

Bytes concat_bytes(const Bytes& a, const Bytes& b) {
    Bytes out;
    out.reserve(a.size() + b.size());
    out.insert(out.end(), a.begin(), a.end());
    out.insert(out.end(), b.begin(), b.end());
    return out;
}

Eui64 eui64_from_hex(std::string_view hex) {
    Bytes raw = hex_decode(hex);
    Eui64 eui{};
    if (raw.size() == 8) {
        std::memcpy(eui.data(), raw.data(), 8);
    }
    return eui;
}

std::string eui64_to_hex(const Eui64& eui) {
    return hex_encode(eui.data(), eui.size());
}

const char* error_string(Error error) {
    switch (error) {
    case Error::Ok: return "ok";
    case Error::InvalidEncoding: return "malformed binary encoding";
    case Error::UnsupportedSuite: return "unsupported curve/hash suite";
    case Error::BadPointEncoding: return "invalid EC point encoding";
    case Error::PointOutOfRange: return "EC coordinate out of field range";
    case Error::PointNotOnCurve: return "EC point is not on P-256 curve";
    case Error::PointAtInfinity: return "EC point at infinity";
    case Error::BadCertificate: return "malformed ECQV certificate";
    case Error::UntrustedIssuer: return "certificate issuer is not a trust anchor";
    case Error::CertificateRevoked: return "certificate has been revoked";
    case Error::CertificateExpired: return "certificate outside validity window";
    case Error::IdentityMismatch: return "certificate identity/key mismatch";
    case Error::ReconstructionFailed: return "ECQV public key reconstruction failed";
    case Error::ReflectionAttack: return "reflection attack: peer echoed our ephemeral key";
    case Error::MacVerificationFailed: return "confirmation MAC verification failed";
    case Error::StateViolation: return "illegal state-machine transition or early key export";
    case Error::InvalidConfiguration: return "invalid endpoint configuration";
    case Error::RandomFailure: return "random number generator failure";
    case Error::InternalError: return "internal cryptographic error";
    }
    return "unknown error";
}

} // namespace cbke
