#include "pace/pace.hpp"

#include <cctype>
#include <cstdio>

namespace pace {

Bytes hex_decode(const std::string& hex) {
    Bytes out;
    if (hex.size() % 2 != 0) {
        return out;
    }
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int high = nibble(hex[i]);
        int low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            return Bytes();
        }
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::string hex_encode(const Bytes& value) {
    return hex_encode(value.data(), value.size());
}

std::string hex_encode(const std::uint8_t* data, std::size_t length) {
    static const char kDigits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        result[2 * i] = kDigits[data[i] >> 4];
        result[2 * i + 1] = kDigits[data[i] & 0x0F];
    }
    return result;
}

void secure_zero(void* pointer, std::size_t length) noexcept {
    if (pointer == nullptr || length == 0) {
        return;
    }
    volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(pointer);
    for (std::size_t i = 0; i < length; ++i) {
        bytes[i] = 0;
    }
}

bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                        std::size_t n) noexcept {
    if (a == nullptr || b == nullptr) {
        return n == 0;
    }
    volatile std::uint8_t difference = 0;
    for (std::size_t i = 0; i < n; ++i) {
        difference = static_cast<std::uint8_t>(difference ^ (a[i] ^ b[i]));
    }
    return difference == 0;
}

bool constant_time_equal(const Bytes& a, const Bytes& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    return constant_time_equal(a.data(), b.data(), a.size());
}

const char* error_message(PaceError error) noexcept {
    switch (error) {
        case PaceError::Ok: return "ok";
        case PaceError::InvalidArgument: return "invalid argument";
        case PaceError::CallbackMissing: return "required crypto callback is missing";
        case PaceError::CryptoCallbackFailed: return "crypto callback reported failure";
        case PaceError::RandomFailed: return "random byte generation failed";
        case PaceError::DerTruncated: return "DER input is truncated";
        case PaceError::DerBadTag: return "DER tag is invalid";
        case PaceError::DerIndefiniteLength: return "DER indefinite length is not allowed";
        case PaceError::DerNonMinimalLength: return "DER length is not minimally encoded";
        case PaceError::DerLengthOverflow: return "DER length exceeds supported range";
        case PaceError::DerTrailingBytes: return "trailing bytes after DER TLV";
        case PaceError::OidMalformed: return "malformed OID encoding";
        case PaceError::OidNotWhitelisted: return "PACE OID is not in the allowed whitelist";
        case PaceError::OidDowngradeRejected: return "weak/downgraded PACE OID (3DES) rejected";
        case PaceError::OidKeyLengthMismatch: return "K_pi length does not match OID suite";
        case PaceError::AuthDataMalformed: return "malformed 7C Dynamic Authentication Data";
        case PaceError::AuthDataMissingTag: return "required 7C tag is missing";
        case PaceError::AuthDataDuplicateTag: return "duplicate tag inside 7C";
        case PaceError::AuthDataUnexpectedTag: return "unexpected tag in current handshake step";
        case PaceError::AuthDataWrongLength: return "7C field has wrong length";
        case PaceError::NonceZero: return "decrypted PACE nonce s is all zero";
        case PaceError::PointEncodingInvalid: return "elliptic point encoding is invalid";
        case PaceError::PointNotOnCurve: return "elliptic point is not on the curve";
        case PaceError::PointInfinity: return "elliptic point is the point at infinity";
        case PaceError::MappingBaseInfinity: return "mapped base point G' is infinity";
        case PaceError::ReflectionPublicKey: return "peer ephemeral key equals local key (reflection)";
        case PaceError::TokenLengthInvalid: return "authentication token must be 8 bytes";
        case PaceError::TokenMismatch: return "AES-CMAC authentication token verification failed";
        case PaceError::StepOutOfOrder: return "PACE message arrived out of step order";
        case PaceError::SessionCompleted: return "PACE session already completed";
        case PaceError::SessionFailed: return "PACE session is in failed state";
    }
    return "unknown error";
}

bool ReplayGuard::check_and_record(const Bytes& nonce) {
    return seen_.insert(nonce).second;
}

void ReplayGuard::clear() noexcept {
    seen_.clear();
}

std::size_t ReplayGuard::size() const noexcept {
    return seen_.size();
}

}  // namespace pace
