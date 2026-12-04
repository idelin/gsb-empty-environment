#include "pana/common.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>

namespace pana {

std::string toHex(const Byte* data, std::size_t length) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0x0F]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

Bytes fromHex(const std::string& hex) {
    if ((hex.size() % 2) != 0) {
        throw PanaException(PanaError::EncodingFailure, "hex string has odd length");
    }
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int high = nibble(hex[i]);
        int low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            throw PanaException(PanaError::EncodingFailure, "invalid hex character");
        }
        out.push_back(static_cast<Byte>((high << 4) | low));
    }
    return out;
}

bool constantTimeEqual(const Byte* a, std::size_t na, const Byte* b, std::size_t nb) {
    if (na != nb) {
        return false;
    }
    unsigned char diff = 0;
    for (std::size_t i = 0; i < na; ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool constantTimeEqual(const Bytes& a, const Bytes& b) {
    return constantTimeEqual(a.data(), a.size(), b.data(), b.size());
}

const char* errorText(PanaError error) {
    switch (error) {
        case PanaError::Ok: return "ok";
        case PanaError::Truncated: return "message truncated";
        case PanaError::BadReserved: return "reserved header field nonzero";
        case PanaError::BadLength: return "invalid message/AVP length";
        case PanaError::BadFlags: return "invalid flag bits or combination";
        case PanaError::BadMessageType: return "unknown message type";
        case PanaError::BadAvpLength: return "AVP length crosses boundary";
        case PanaError::BadAvpPadding: return "AVP padding bytes are not zero";
        case PanaError::BadVendorFlag: return "invalid Vendor flag / Vendor-Id";
        case PanaError::BadAvpReserved: return "AVP reserved byte nonzero";
        case PanaError::DuplicateAvp: return "duplicate AVP";
        case PanaError::MissingAvp: return "mandatory AVP missing";
        case PanaError::UnsupportedAlgorithm: return "unsupported negotiated algorithm";
        case PanaError::AuthMissing: return "AUTH AVP missing";
        case PanaError::AuthInvalid: return "AUTH verification failed";
        case PanaError::SessionMismatch: return "session identifier mismatch";
        case PanaError::SequenceOutOfOrder: return "sequence number lockstep violation";
        case PanaError::SequenceMismatch: return "response sequence does not match request";
        case PanaError::ReplayDetected: return "replayed message";
        case PanaError::StateTransition: return "illegal state transition";
        case PanaError::CryptoFailure: return "cryptographic failure";
        case PanaError::EncodingFailure: return "encoding failure";
    }
    return "unknown error";
}

void fail(PanaError error, const std::string& message) {
    throw PanaException(error, message.empty() ? std::string(errorText(error)) : message);
}

SystemRandom::SystemRandom() : rng_(std::random_device{}()) {}

SystemRandom::SystemRandom(std::uint64_t seed) : rng_(seed) {}

Bytes SystemRandom::generate(std::size_t length) {
    Bytes out(length);
    std::uniform_int_distribution<unsigned int> dist(0, 255);
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = static_cast<Byte>(dist(rng_));
    }
    return out;
}

Bytes DeterministicRandom::generate(std::size_t length) {
    Bytes out(length);
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = static_cast<Byte>(static_cast<unsigned>(seed_) + i);
    }
    return out;
}

}  // namespace pana
