// Secure Wrapper (KNXnet/IP Service Type 0x0950, ISO 22510) decoding,
// ISO 22510 Nonce/Associated-Data assembly, the injected AES-128-CCM
// verify/decrypt callback contract and the per-(SessionID, SerialNumber)
// 48-bit replay window.

#pragma once

#include "knx_firewall/common.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace knxfw {

// --- Wire constants ---------------------------------------------------------

constexpr Byte kKnxnetIpHeaderLength = 0x06;
constexpr Byte kKnxnetIpProtocolVersion = 0x10;
constexpr std::uint16_t kServiceTypeSecureWrapper = 0x0950;

constexpr std::size_t kKnxnetIpHeaderSize = 6;
constexpr std::size_t kSessionIdSize = 2;
constexpr std::size_t kSequenceIdSize = 6;    // 48-bit Sequence Identifier
constexpr std::size_t kSerialNumberSize = 6;  // 48-bit device Serial Number
constexpr std::size_t kMessageTagSize = 2;
constexpr std::size_t kCcmMacSize = 16;        // AES-128-CCM MIC (128 bit)

// The complete unencrypted outer header is the CCM Associated Data:
//   6-byte KNXnet/IP header
// + 2-byte Session ID
// + 6-byte Sequence Identifier
// + 6-byte Serial Number
// + 2-byte Message Tag
// = 22 octets, i.e. every byte preceding the encrypted frame body.
constexpr std::size_t kOuterHeaderSize =
    kKnxnetIpHeaderSize + kSessionIdSize + kSequenceIdSize +
    kSerialNumberSize + kMessageTagSize;

// ISO 22510 / KNX Secure CCM Nonce value:
//   48-bit Sequence Identifier (6) || 48-bit Serial Number (6) ||
//   16-bit Message Tag (2)  => 14 octets.
//
// Note: the task brief text mentions a "13-byte Nonce", but the three
// mandated identifiers sum to 6+6+2 = 14 octets and the normative KNX Secure
// wrapper construction (as implemented by independent stacks such as the
// Wireshark KNX dissector, which invokes its CCM routine with nonce_length 14
// and CCM length field L = 1) is exactly this 14-octet concatenation. The
// library therefore follows the normative field composition; the CCM mode
// itself is supplied by the caller callback.
constexpr std::size_t kIso22510NonceSize =
    kSequenceIdSize + kSerialNumberSize + kMessageTagSize;

// 48-bit unsigned saturation value 0xFFFFFFFFFFFF.
constexpr std::uint64_t kSequenceIdentifierMax = 0xFFFFFFFFFFFFULL;

constexpr std::size_t kDefaultReplayToleranceWindow = 16;

// --- Parsed structures ------------------------------------------------------

struct KnxNetIpHeader {
    Byte headerLength = kKnxnetIpHeaderLength;
    Byte protocolVersion = kKnxnetIpProtocolVersion;
    std::uint16_t serviceType = 0;
    std::uint16_t totalLength = 0;
};

struct SecureWrapperFields {
    std::uint16_t sessionId = 0;
    std::uint64_t sequence = 0;  // 48-bit, always <= kSequenceIdentifierMax
    std::array<Byte, kSerialNumberSize> serial{};
    std::uint16_t messageTag = 0;
};

inline std::uint64_t serialNumberValue(
    const std::array<Byte, kSerialNumberSize>& serial) {
    return beLoadU48(serial.data());
}

// Everything the injected CCM callback needs. The views remain valid only for
// the duration of the callback call (they reference the caller's frame buffer
// and the parser-owned nonce array).
struct CcmVerificationRequest {
    ByteView nonce;              // 14 octets: Sequence || Serial || MessageTag
    ByteView associatedData;     // complete 22-octet outer header
    ByteView ciphertext;         // encrypted frame body (MIC excluded)
    ByteView mac;                // trailing 16-octet CCM MIC
};

// Caller-injected AES-128-CCM verify-and-decrypt routine.
//
// Implementations MUST verify the CCM MIC over (nonce, associatedData,
// ciphertext) before returning success. Return true only when the integrity
// check passes and fill plaintext with the decrypted body (same length as
// ciphertext). Return false for any authentication failure. The callback owns
// all key material; this library never sees or stores keys.
using CcmVerifyDecryptCallback =
    std::function<bool(const CcmVerificationRequest& request,
                       ByteVector& plaintext)>;

struct ParsedSecureWrapper {
    KnxNetIpHeader header;
    SecureWrapperFields fields;
    std::array<Byte, kIso22510NonceSize> nonce{};
    ByteView outerHeader;  // first kOuterHeaderSize bytes of the input buffer
    ByteView ciphertext;   // encrypted body between outer header and MAC
    ByteView mac;          // final kCcmMacSize bytes
    ByteView raw;          // the complete input buffer
};

struct SecureWrapperParseResult {
    ErrorCode error = ErrorCode::Ok;
    ParsedSecureWrapper frame;
};

// Strict structural decode of a 0x0950 Secure Wrapper. Performs no
// cryptography and no replay-state updates. All big-endian fields are
// decoded with explicit bounds checks.
SecureWrapperParseResult parseSecureWrapper(ByteView buffer);

// Build the canonical ISO 22510 nonce: Sequence(6) || Serial(6) || Tag(2).
std::array<Byte, kIso22510NonceSize> buildIso22510Nonce(
    const SecureWrapperFields& fields);

// --- Replay protection ------------------------------------------------------

struct ReplayKey {
    std::uint16_t sessionId = 0;
    std::array<Byte, kSerialNumberSize> serial{};

    bool operator<(const ReplayKey& other) const;
    bool operator==(const ReplayKey& other) const;
};

struct ReplayWindowConfig {
    // Number of recent sequence slots retained to absorb clock drift and
    // small reordering. Sequences older than highWater - (window-1) are
    // treated as stale replays.
    std::size_t toleranceWindow = kDefaultReplayToleranceWindow;
};

// Maintains a 48-bit monotonic sequence high-water mark plus a bounded
// duplicate window for every (SessionID, SerialNumber) pair.
//
// Accepted sequences are strictly monotonic in the sense that a larger value
// always advances the high-water mark; smaller values are accepted only when
// they fall inside the drift window and have not been seen before. The
// saturated value 0xFFFFFFFFFFFF is always rejected (no wrap to zero is
// possible). State is per composite key, so replay windows never leak across
// sessions or devices.
class ReplayGuard {
public:
    explicit ReplayGuard(std::size_t toleranceWindow = kDefaultReplayToleranceWindow);
    explicit ReplayGuard(const ReplayWindowConfig& config);

    // Validates the sequence and, on success, records it in the window.
    ErrorCode checkAndCommit(std::uint16_t sessionId,
                             const std::array<Byte, kSerialNumberSize>& serial,
                             std::uint64_t sequence);

    void reset();
    std::size_t trackedKeyCount() const;
    std::size_t acceptedCountFor(
        std::uint16_t sessionId,
        const std::array<Byte, kSerialNumberSize>& serial) const;

private:
    struct Window {
        bool initialized = false;
        std::uint64_t highWater = 0;
        std::vector<std::uint64_t> recent;
    };

    void pruneWindow(Window& window) const;

    std::map<ReplayKey, Window> windows_;
    std::size_t windowSize_;
};

// --- Combined wrapper verification -----------------------------------------

// Runs parseSecureWrapper -> injected CCM verify/decrypt -> ReplayGuard.
// On ErrorCode::Ok, outFrame is populated and outPlaintext contains the
// decrypted inner frame (expected to be a cEMI frame). On failure the replay
// state is not updated for unauthentic or replayed frames.
ErrorCode verifySecureWrapper(ByteView buffer,
                              const CcmVerifyDecryptCallback& ccm,
                              ReplayGuard& replayGuard,
                              ParsedSecureWrapper& outFrame,
                              ByteVector& outPlaintext);

}  // namespace knxfw
