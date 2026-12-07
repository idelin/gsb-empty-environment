#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cbke {

using Bytes = std::vector<std::uint8_t>;
using Eui64 = std::array<std::uint8_t, 8>;

constexpr std::size_t EUI64_BYTES = 8;

std::uint16_t load_be16(const std::uint8_t* p);
std::uint32_t load_be32(const std::uint8_t* p);
std::uint64_t load_be64(const std::uint8_t* p);

void store_be16(std::uint8_t* p, std::uint16_t value);
void store_be32(std::uint8_t* p, std::uint32_t value);
void store_be64(std::uint8_t* p, std::uint64_t value);

Bytes hex_decode(std::string_view hex);
std::string hex_encode(const std::uint8_t* data, std::size_t length);
std::string hex_encode(const Bytes& data);

Bytes bytes_from_string(std::string_view text);

/// Constant-time comparison over `length` bytes. No secret-dependent short
/// circuit; returns true only when all bytes are equal.
bool ct_equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t length);
bool ct_equal(const Bytes& a, const Bytes& b);

void append_bytes(Bytes& out, const void* data, std::size_t length);
void append_u8(Bytes& out, std::uint8_t value);
void append_be16(Bytes& out, std::uint16_t value);
void append_be32(Bytes& out, std::uint32_t value);
void append_be64(Bytes& out, std::uint64_t value);

Bytes concat_bytes(const Bytes& a, const Bytes& b);

Eui64 eui64_from_hex(std::string_view hex);
std::string eui64_to_hex(const Eui64& eui);

enum class Error : std::uint8_t {
    Ok = 0,
    InvalidEncoding,
    UnsupportedSuite,
    BadPointEncoding,
    PointOutOfRange,
    PointNotOnCurve,
    PointAtInfinity,
    BadCertificate,
    UntrustedIssuer,
    CertificateRevoked,
    CertificateExpired,
    IdentityMismatch,
    ReconstructionFailed,
    ReflectionAttack,
    MacVerificationFailed,
    StateViolation,
    InvalidConfiguration,
    RandomFailure,
    InternalError,
};

const char* error_string(Error error);

/// Minimal expected-like container: either a value or an Error code.
template <typename T>
class Result {
public:
    Result(const T& value) : ok_(true), error_(Error::Ok), value_(value) {}
    Result(T&& value) : ok_(true), error_(Error::Ok), value_(std::move(value)) {}
    Result(Error error) : ok_(false), error_(error), value_() {}

    bool ok() const { return ok_; }
    explicit operator bool() const { return ok_; }

    const T& value() const { return value_; }
    T& value() { return value_; }
    const T& operator*() const { return value_; }
    T& operator*() { return value_; }

    Error error() const { return error_; }

private:
    bool ok_;
    Error error_;
    T value_;
};

using Status = Error;

} // namespace cbke
