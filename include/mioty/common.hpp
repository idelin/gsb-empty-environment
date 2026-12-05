// MIOTY (ETSI TS 103 357 / TS-UNB) secure frame component.
// Pure C++17 standard library, zero external dependencies.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mioty {

using Bytes = std::vector<std::uint8_t>;
using Eui64 = std::array<std::uint8_t, 8>;
using Tag32 = std::array<std::uint8_t, 4>;

constexpr std::size_t EUI64_SIZE = 8;
constexpr std::size_t AES_BLOCK_SIZE = 16;
constexpr std::size_t AES_KEY_SIZE = 16;
constexpr std::size_t CMAC_FULL_SIZE = 16;
constexpr std::size_t TAG32_SIZE = 4;
// Packet Counter exhaustion sentinel: a counter touching 0xFFFFFFFF is never
// accepted and never wrapped; the session must be re-attached.
constexpr std::uint32_t COUNTER_EXHAUSTED = 0xFFFFFFFFu;

// Direction of a telegram on the air interface. The bit is bound into the
// CTR counter block and covered by CMAC.
enum class Direction : std::uint8_t {
    Uplink = 0,   // terminal -> base station
    Downlink = 1, // base station -> terminal
};

std::uint16_t loadBe16(const std::uint8_t* p);
std::uint32_t loadBe32(const std::uint8_t* p);
void storeBe16(std::uint8_t* p, std::uint16_t value);
void storeBe32(std::uint8_t* p, std::uint32_t value);

// Constant-time comparison of n bytes.
bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b, std::size_t n);

Bytes hexToBytes(const std::string& hex);
std::string bytesToHex(const std::uint8_t* p, std::size_t n);
std::string bytesToHex(const Bytes& b);
std::string euiToHex(const Eui64& eui);
Eui64 euiFromHex(const std::string& hex);

enum class Error : int {
    Ok = 0,

    // Wire / framing
    FrameTooShort,
    FrameLengthMismatch,
    BadVersion,
    UnknownFrameType,
    ReservedBitsSet,
    CmacInvalid,
    PayloadTooLarge,

    // Addressing / direction
    UnknownEui,
    AddressMappingMismatch,
    DirectionReflection,

    // Session / replay
    SessionNotAttached,
    IllegalStateTransition,
    CounterReplay,
    CounterTooOld,
    CounterExhausted,
    ReattachRequired,

    // Fragments / reassembly
    FragmentTotalInvalid,
    FragmentIndexOutOfRange,
    FragmentLengthMismatch,
    DuplicateFragment,
    DuplicateFragmentConflict,
    ReassemblyTimeout,

    // Crypto / usage
    BadKeyLength,
    BlockIndexOverflow,
    Internal,
};

const char* errorToString(Error error);

// Minimal expected-style result for operations that produce a value.
template <typename T>
class Result {
public:
    Result(Error error) : error_(error) {}
    Result(T value) : value_(std::move(value)), error_(Error::Ok) {}

    bool ok() const { return error_ == Error::Ok; }
    explicit operator bool() const { return ok(); }
    Error error() const { return error_; }

    const T& value() const& { return value_; }
    T& value() & { return value_; }
    T&& value() && { return std::move(value_); }

private:
    T value_{};
    Error error_;
};

} // namespace mioty
