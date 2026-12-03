#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace nas5g {

// Extended protocol discriminator values (3GPP TS 24.501 clause 9.2.1).
// 0x7E identifies 5GS mobility management (5GMM) messages handled by an AMF.
inline constexpr uint8_t kEpd5gmm = 0x7E;
// 0x7F identifies 5GS session management (5GSM) messages; out of scope here.
inline constexpr uint8_t kEpd5gsm = 0x7F;

// 5GMM message type identifiers (TS 24.501 Table 9.4.1-1), subset used by
// the policy engine and the unit tests.
inline constexpr uint8_t kMsgRegistrationRequest = 0x41;
inline constexpr uint8_t kMsgRegistrationAccept = 0x42;
inline constexpr uint8_t kMsgRegistrationComplete = 0x43;
inline constexpr uint8_t kMsgRegistrationReject = 0x44;
inline constexpr uint8_t kMsgDeregistrationRequest = 0x45;
inline constexpr uint8_t kMsgDeregistrationAccept = 0x46;
inline constexpr uint8_t kMsgServiceRequest = 0x4D;
inline constexpr uint8_t kMsgServiceAccept = 0x4E;
inline constexpr uint8_t kMsgServiceReject = 0x4F;
inline constexpr uint8_t kMsgAuthenticationRequest = 0x56;
inline constexpr uint8_t kMsgAuthenticationResponse = 0x57;
inline constexpr uint8_t kMsgAuthenticationReject = 0x58;
inline constexpr uint8_t kMsgAuthenticationFailure = 0x59;
inline constexpr uint8_t kMsgIdentityRequest = 0x5A;
inline constexpr uint8_t kMsgIdentityResponse = 0x5B;
inline constexpr uint8_t kMsgSecurityModeCommand = 0x5D;
inline constexpr uint8_t kMsgSecurityModeComplete = 0x5E;
inline constexpr uint8_t kMsgSecurityModeReject = 0x5F;

// Security header type (TS 24.501 Table 9.3.1-1), carried in the low nibble of
// octet 2; the high nibble is a spare half octet coded as zero.
enum class SecurityHeaderType : uint8_t {
  Plain = 0x00,
  IntegrityProtected = 0x01,
  IntegrityProtectedAndCiphered = 0x02,
  IntegrityProtectedWithNewContext = 0x03,
  IntegrityProtectedAndCipheredWithNewContext = 0x04,
};

bool isDefinedSecurityHeaderType(uint8_t nibble);
const char* securityHeaderTypeName(SecurityHeaderType type);

// 3GPP DIRECTION bit used by the NAS integrity/ciphering algorithms
// (TS 33.401 / TS 35.215): 0 = uplink (UE -> AMF), 1 = downlink (AMF -> UE).
enum class Direction : uint8_t {
  Uplink = 0,
  Downlink = 1,
};

uint8_t directionBit(Direction direction);
const char* directionName(Direction direction);

// NAS security algorithm identifiers (TS 24.501 / TS 33.501). Identifier 0
// is the null algorithm (no integrity / no ciphering).
enum class IntegrityAlgorithm : uint8_t {
  Null = 0,
  EIA1_Snow3G = 1,
  EIA2_AesCmac = 2,
  EIA3_Zuc = 3,
};

enum class CipherAlgorithm : uint8_t {
  Null = 0,
  NEA1_Snow3G = 1,
  NEA2_AesCtr = 2,
  NEA3_Zuc = 3,
};

const char* integrityAlgorithmName(IntegrityAlgorithm algorithm);
const char* cipherAlgorithmName(CipherAlgorithm algorithm);

struct AlgorithmSelection {
  IntegrityAlgorithm integrity = IntegrityAlgorithm::EIA2_AesCmac;
  CipherAlgorithm cipher = CipherAlgorithm::NEA2_AesCtr;
};

// Encodes the "Selected NAS security algorithms" octet of a Security Mode
// Command (TS 24.501 clause 9.11.3.26): integrity algorithm id in the high
// nibble, ciphering algorithm id in the low nibble.
uint8_t encodeNasSecurityAlgorithms(IntegrityAlgorithm integrity,
                                    CipherAlgorithm cipher);
AlgorithmSelection decodeNasSecurityAlgorithms(uint8_t octet);

// Machine-readable verification outcome.
enum class NasError {
  Ok = 0,
  EmptyMessage,
  TruncatedMessage,
  BadExtendedProtocolDiscriminator,
  ReservedSecurityHeaderType,
  NonZeroSpareBits,
  TruncatedSecurityHeader,
  MalformedInnerMessage,
  NoSecurityContext,
  PlaintextAfterContext,
  PlaintextMessageTypeNotAllowed,
  NullCipheringDenied,
  NullIntegrityDenied,
  AlgorithmNotAllowed,
  UnsupportedIntegrityAlgorithm,
  MacMismatch,
  ReplayDetected,
  CountInitialMismatch,
  CountOverflowWrap,
  SecurityModeDowngrade,
  UnsupportedCipherAlgorithm,
  InternalError,
};

const char* nasErrorName(NasError error);
std::string nasErrorDescription(NasError error);

using ByteVector = std::vector<uint8_t>;
using Key128 = std::array<uint8_t, 16>;

// Non-owning view over a contiguous byte buffer.
class ByteSpan {
public:
  ByteSpan() = default;
  ByteSpan(const uint8_t* pointer, size_t length) : ptr_(pointer), len_(length) {}
  ByteSpan(const ByteVector& bytes) : ptr_(bytes.data()), len_(bytes.size()) {}
  ByteSpan(const Key128& key) : ptr_(key.data()), len_(key.size()) {}

  const uint8_t* data() const { return ptr_; }
  size_t size() const { return len_; }
  bool empty() const { return len_ == 0; }
  uint8_t operator[](size_t index) const { return ptr_[index]; }

  ByteSpan subspan(size_t offset, size_t count = static_cast<size_t>(-1)) const {
    if (offset >= len_) {
      return {};
    }
    size_t available = len_ - offset;
    size_t taken = (count == static_cast<size_t>(-1) || count > available)
                       ? available
                       : count;
    return ByteSpan(ptr_ + offset, taken);
  }

private:
  const uint8_t* ptr_ = nullptr;
  size_t len_ = 0;
};

}  // namespace nas5g
