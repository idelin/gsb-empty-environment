#include "nfcsec/bytes.hpp"
#include "nfcsec/error.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <chrono>

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
    defined(__NetBSD__)
#include <stdlib.h>
#define NFCSEC_HAS_ARC4RANDOM 1
#elif defined(__linux__)
#include <sys/random.h>
#define NFCSEC_HAS_GETRANDOM 1
#endif

namespace nfcsec {

Bytes bytes_from_hex(const std::string& hex) {
    if (hex.size() % 2 != 0) {
        fail(ErrorCode::InvalidArgument, "hex string has odd length");
    }
    Bytes out;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            fail(ErrorCode::InvalidArgument, "hex string contains a non-hex digit");
        }
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string bytes_to_hex(const Bytes& data) {
    return bytes_to_hex(data.data(), data.size());
}

std::string bytes_to_hex(const std::uint8_t* data, std::size_t length) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out[2 * i] = kDigits[data[i] >> 4];
        out[2 * i + 1] = kDigits[data[i] & 0x0F];
    }
    return out;
}

void append_u8(Bytes& out, std::uint8_t value) {
    out.push_back(value);
}

void append_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void append_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

void append_bytes(Bytes& out, const Bytes& input) {
    out.insert(out.end(), input.begin(), input.end());
}

void append_bytes(Bytes& out, const std::uint8_t* data, std::size_t length) {
    if (length == 0) return;
    out.insert(out.end(), data, data + length);
}

std::uint16_t read_be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                     static_cast<std::uint16_t>(p[1]));
}

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                         std::size_t length) noexcept {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < length; ++i) {
        diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool constant_time_equal(const Bytes& a, const Bytes& b) noexcept {
    if (a.size() != b.size()) return false;
    return constant_time_equal(a.data(), b.data(), a.size());
}

void secure_zero(void* data, std::size_t length) noexcept {
    if (length == 0 || data == nullptr) return;
    volatile std::uint8_t* p = static_cast<volatile std::uint8_t*>(data);
    for (std::size_t i = 0; i < length; ++i) p[i] = 0;
}

Bytes secure_random_bytes(std::size_t length) {
    Bytes out(length);
#if defined(NFCSEC_HAS_ARC4RANDOM)
    arc4random_buf(out.data(), out.size());
#elif defined(NFCSEC_HAS_GETRANDOM)
    std::size_t done = 0;
    while (done < length) {
        ssize_t n = getrandom(out.data() + done, length - done, 0);
        if (n < 0) {
            // Fall back to a userspace PRNG seeded from diverse sources.
            break;
        }
        done += static_cast<std::size_t>(n);
    }
    if (done < length) {
        std::mt19937_64 rng(
            static_cast<std::uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count()) ^
            static_cast<std::uint64_t>(std::random_device{}()));
        for (std::size_t i = done; i < length; ++i) {
            out[i] = static_cast<std::uint8_t>(rng() & 0xFF);
        }
    }
#else
    std::random_device rd;
    std::mt19937_64 rng(
        static_cast<std::uint64_t>(rd()) << 32 |
        static_cast<std::uint64_t>(rd()));
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = static_cast<std::uint8_t>(rng() & 0xFF);
    }
#endif
    return out;
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::MalformedPdu: return "MalformedPdu";
        case ErrorCode::BadSep: return "BadSep";
        case ErrorCode::BadPid: return "BadPid";
        case ErrorCode::DowngradeDetected: return "DowngradeDetected";
        case ErrorCode::InvalidState: return "InvalidState";
        case ErrorCode::KeyExchangeFailed: return "KeyExchangeFailed";
        case ErrorCode::KeyConfirmFailed: return "KeyConfirmFailed";
        case ErrorCode::AuthenticationFailed: return "AuthenticationFailed";
        case ErrorCode::SequenceReplay: return "SequenceReplay";
        case ErrorCode::SequenceWrap: return "SequenceWrap";
        case ErrorCode::SessionTerminated: return "SessionTerminated";
        case ErrorCode::CryptoError: return "CryptoError";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

}  // namespace nfcsec
