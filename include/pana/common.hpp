// PANA (RFC 5191) engine - common primitives.
// Pure C++17 standard library only; zero external dependencies.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace pana {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

// ---------------------------------------------------------------------------
// Big-endian wire helpers (PANA uses network byte order).
// ---------------------------------------------------------------------------
inline std::uint16_t readBe16(const Byte* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t readBe32(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline void putBe16(Byte* p, std::uint16_t value) {
    p[0] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[1] = static_cast<Byte>(value & 0xFFu);
}

inline void putBe32(Byte* p, std::uint32_t value) {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

inline void writeBe16(Bytes& out, std::uint16_t value) {
    const std::size_t offset = out.size();
    out.resize(offset + 2);
    putBe16(out.data() + offset, value);
}

inline void writeBe32(Bytes& out, std::uint32_t value) {
    const std::size_t offset = out.size();
    out.resize(offset + 4);
    putBe32(out.data() + offset, value);
}

inline Bytes makeBe32(std::uint32_t value) {
    Bytes out;
    out.reserve(4);
    writeBe32(out, value);
    return out;
}

// ---------------------------------------------------------------------------
// Encoding helpers
// ---------------------------------------------------------------------------
std::string toHex(const Byte* data, std::size_t length);
std::string toHex(const Bytes& data);
Bytes fromHex(const std::string& hex);

// Constant-time comparison of equal-or-different length buffers.
bool constantTimeEqual(const Byte* a, std::size_t na, const Byte* b, std::size_t nb);
bool constantTimeEqual(const Bytes& a, const Bytes& b);

// ---------------------------------------------------------------------------
// Error model
// ---------------------------------------------------------------------------
enum class PanaError {
    Ok = 0,
    Truncated,            // datagram shorter than the fixed header / AVP header
    BadReserved,          // fixed-header Reserved field nonzero
    BadLength,            // Message Length / AVP Length out of bounds or inconsistent
    BadFlags,             // reserved flag bits set or illegal flag combination
    BadMessageType,       // unknown / unsupported Message Type
    BadAvpLength,         // AVP length crosses the message or list boundary
    BadAvpPadding,        // AVP alignment padding is nonzero
    BadVendorFlag,        // V flag / Vendor-Id framing inconsistency
    BadAvpReserved,       // AVP header Reserved byte nonzero
    DuplicateAvp,         // repeated standard AVP / repeated AUTH
    MissingAvp,            // mandatory AVP absent (Nonce/Key-Id/Result-Code/...)
    UnsupportedAlgorithm, // negotiated algorithm profile is not implemented
    AuthMissing,          // protected / completion message without AUTH AVP
    AuthInvalid,          // AUTH AVP MAC mismatch or malformed length
    SessionMismatch,      // Session Identifier does not bind to the session
    SequenceOutOfOrder,    // request sequence not exactly lockstep +1
    SequenceMismatch,      // response sequence does not match outstanding request
    ReplayDetected,       // stale / duplicate datagram or AVP replay
    StateTransition,       // message not legal in the current FSM state
    CryptoFailure,        // internal crypto failure
    EncodingFailure        // message cannot be encoded (e.g. length overflow)
};

const char* errorText(PanaError error);

class PanaException : public std::runtime_error {
public:
    PanaException(PanaError error, const std::string& message)
        : std::runtime_error(message), error_(error) {}

    PanaError error() const noexcept { return error_; }

private:
    PanaError error_;
};

[[noreturn]] void fail(PanaError error, const std::string& message);

// ---------------------------------------------------------------------------
// Random source for nonces / session identifiers.
// ---------------------------------------------------------------------------
class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual Bytes generate(std::size_t length) = 0;
};

// Default source backed by std::random_device + mt19937_64.
class SystemRandom : public RandomSource {
public:
    SystemRandom();
    explicit SystemRandom(std::uint64_t seed);
    Bytes generate(std::size_t length) override;

private:
    std::mt19937_64 rng_;
};

// Deterministic source used by unit tests and the demo: byte i is
// (seed + i) mod 256, which keeps transcript hashes reproducible.
class DeterministicRandom : public RandomSource {
public:
    explicit DeterministicRandom(std::uint8_t seed = 0x10) : seed_(seed) {}
    Bytes generate(std::size_t length) override;

private:
    std::uint8_t seed_;
};

}  // namespace pana
