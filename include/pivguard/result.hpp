// SPDX-License-Identifier: MIT
// PIVGuard — strict PIV/CHUID/GENERAL AUTHENTICATE message verification.
//
// Core result type and structured rejection codes. Every verification entry
// point returns a VerifyResult instead of throwing, so an embeddable middleware
// can turn a rejection into a precise APDU/audit decision.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pivguard {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

// Structured rejection reasons. Keep names stable: callers (and the unit
// tests) branch on the code, while `reason` carries a human-readable audit
// string and `detail` carries protocol context (tag, offset, SW).
enum class ErrorCode : int {
    Ok = 0,

    // Strict BER-TLV / ISO/IEC 7816-4 decoding.
    BerTruncated,           // declared TLV runs past the buffer / missing tag/length octets
    BerInvalidTag,          // malformed or over-long multi-byte tag
    BerNonMinimalLength,    // e.g. 81 05 encoding length 5
    BerIndefiniteLength,    // 0x80 indefinite length is not accepted
    BerLengthOverflow,      // length octet count / value unsupported or absurd
    BerTrailingBytes,       // bytes left after a root/container TLV sequence
    BerDuplicateTag,        // duplicate critical sub-tag inside one container
    BerUnexpectedTag,       // tag not allowed in this template
    BerMissingTag,          // required tag absent
    BerInvalidValue,        // tag value fails domain constraints

    // FASC-N / CHUID.
    FascnLength,            // 30 value is not exactly 25 bytes
    FascnParity,            // a 5-bit character fails odd parity
    FascnStartSentinel,     // first 5-bit character is not SS (11010)
    FascnEndSentinel,       // end sentinel (11111) missing/misplaced
    FascnSeparator,         // field separator (10110) misplaced
    FascnLrc,               // longitudinal redundancy check mismatch
    FascnDigit,             // a data character is not a decodable BCD digit
    ChuidNotContainer,      // 53 object missing / wrong root tag
    ChuidMissingFascn,
    ChuidMissingGuid,
    ChuidMissingExpiry,
    ChuidMissingSignature,
    ChuidDuplicateField,
    ChuidFieldOrder,        // critical fields not in canonical 30/34/35/3E order
    ChuidBadExpiry,         // 35 is not 8 ASCII YYYYMMDD or not a real date
    ChuidExpired,           // card expiration date strictly before today
    SignatureCallbackMissing,
    SignatureRejected,      // caller-injected verifier returned failure

    // APDU / session state machine.
    ApduTooShort,           // response has no SW1/SW2
    ApduStatusWord,         // card returned a non-9000 status word
    SessionNotSelected,     // no successful SELECT PIV AID in this session
    SessionOrderViolation,  // operation attempted outside the required order
    SessionPinNotVerified,  // current session has not passed VERIFY PIN
    SessionPinLocked,       // PIN retries exhausted / 69 83
    SessionGaPending,       // a GA exchange is already awaiting its response
    SessionNoPendingGa,      // GA response arrived without a preceding request

    // 7C dynamic authentication template.
    GaTemplateMalformed,
    GaDuplicateSubtag,      // repeated 80/81/82 inside 7C
    GaMissingChallenge,
    GaMissingWitness,
    GaMissingResponse,
    GaTranscriptMismatch,   // response cannot be bound to the sent challenge/witness
    CryptoCallbackMissing,

    // Key slot / algorithm policy.
    UnknownKeyReference,     // P2 not in the PIV slot policy table
    UnknownAlgorithm,       // P1 not in the algorithm table
    SlotAlgorithmMismatch,  // P1/P2 combination not allowed by policy
    SlotPinRequired,        // PIN-protected slot used without verified PIN
    SlotImpersonation,       // a PIN-free slot response replayed as a PIN slot

    InvalidArgument,
    InternalError,
};

const char* errorCodeName(ErrorCode code) noexcept;

struct VerifyResult {
    ErrorCode code = ErrorCode::Ok;
    std::string reason;
    std::string detail;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static VerifyResult success(std::string reason = "ok");
    static VerifyResult failure(ErrorCode code, std::string reason,
                                std::string detail = {});

    // Returns "OK" or "<CodeName>: reason [detail]".
    std::string toString() const;
};

// Injectable date source so expiry tests are deterministic. The middleware
// may supply a clock backed by its trusted system time / PC service.
class DateClock {
public:
    virtual ~DateClock() = default;
    // Current date as YYYYMMDD (e.g. 20261203).
    virtual std::uint32_t todayYyyymmdd() const = 0;
};

// Local-wall-clock implementation used when no clock is injected.
std::uint32_t systemTodayYyyymmdd();

// Parse an 8-digit YYYYMMDD value into a valid calendar date. Returns false
// for malformed strings or impossible dates (e.g. 20260230).
bool parseYyyymmdd(const std::string& text, std::uint32_t& yyyymmdd);
bool isExpired(std::uint32_t expiryYyyymmdd, std::uint32_t todayYyyymmdd);

// Hex helpers (used by fixtures, diagnostics and tests).
std::string toHex(const Byte* data, std::size_t length);
std::string toHex(const Bytes& data);

// Decode hex; throws std::invalid_argument on odd length or non-hex chars.
Bytes bytesFromHex(const std::string& hex);

}  // namespace pivguard
