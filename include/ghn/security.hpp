#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ghn::security {

using Byte = std::uint8_t;
using Key128 = std::array<Byte, 16>;
using Block128 = std::array<Byte, 16>;
using Digest256 = std::array<Byte, 32>;
using Nonce13 = std::array<Byte, 13>;

inline constexpr std::size_t kAesBlockSize = 16;
inline constexpr std::size_t kNonceSize = 13;
inline constexpr std::size_t kHeaderPreambleSize = 15;
inline constexpr std::size_t kAuthenticationTagSize = 16;
inline constexpr std::size_t kSecurityHeaderSize =
    kHeaderPreambleSize + kAuthenticationTagSize;
inline constexpr std::size_t kAadSize = 9;
inline constexpr std::uint64_t kMaxFrameCounter = 0xFFFFFFFFFFFFULL;

// EM is serialized as a 16-bit big-endian value. Only Encrypted is accepted
// on the receive path; a secure frame must never be silently downgraded.
enum class EncryptionMode : std::uint16_t {
  Unencrypted = 0x0000,
  Encrypted = 0x0001,
};

enum class Status {
  Ok,
  InvalidArgument,
  FrameTooShort,
  ReservedBitsSet,
  InvalidKeyIndex,
  InvalidFrameCounter,
  EncryptionDowngrade,
  DomainMismatch,
  DestinationMismatch,
  NoActiveKey,
  NoNextKey,
  UnknownKey,
  AuthenticationFailed,
  ReplayDetected,
  ReplayOutOfWindow,
  CounterRegression,
  CounterExhausted,
};

const char* statusToString(Status status);

// ---------------------------------------------------------------------------
// AES-128, SHA-256, HMAC-SHA-256 and AES-128-CCM
// ---------------------------------------------------------------------------

Block128 aes128EncryptBlock(const Key128& key, const Block128& input);
Block128 aes128DecryptBlock(const Key128& key, const Block128& input);

Digest256 sha256(const Byte* data, std::size_t size);
Digest256 sha256(const std::vector<Byte>& data);

Digest256 hmacSha256(const Byte* key, std::size_t key_size, const Byte* data,
                     std::size_t data_size);
Digest256 hmacSha256(const std::vector<Byte>& key,
                     const std::vector<Byte>& data);

// CCM with a 13-byte nonce, hence L=2 and a maximum message size of 65535
// bytes. tag_length must be an even value in [4, 16]; the default is the G.hn
// module's 16-byte tag. The first tag_length bytes are significant.
bool aes128CcmEncrypt(const Key128& key, const Nonce13& nonce,
                      const std::vector<Byte>& aad,
                      const std::vector<Byte>& plaintext,
                      std::vector<Byte>& ciphertext,
                      std::array<Byte, kAuthenticationTagSize>& tag,
                      std::size_t tag_length = kAuthenticationTagSize,
                      std::string* error = nullptr);

bool aes128CcmDecrypt(const Key128& key, const Nonce13& nonce,
                      const std::vector<Byte>& aad,
                      const std::vector<Byte>& ciphertext,
                      const std::array<Byte, kAuthenticationTagSize>& tag,
                      std::size_t tag_length,
                      std::vector<Byte>& plaintext, std::string* error = nullptr);

// Convenience application-level TEK derivation. This is an HMAC-SHA-256 based
// KDF for host provisioning; it is not a replacement for the G.hn AKM.
Key128 deriveTek(const std::vector<Byte>& master_key, std::uint32_t dod,
                 Byte source_did, Byte destination_did, Byte kid,
                 std::uint64_t generation);

// ---------------------------------------------------------------------------
// G.hn security frame header
// ---------------------------------------------------------------------------
//
// Serialized header (31 bytes, network byte order):
//
//   offset  size  field
//   0       4     DOD
//   4       1     Source DID
//   5       1     Destination DID
//   6       2     EM
//   8       1     KID[7:4] | reserved[3:0], reserved must be zero
//   9       6     FC (low 48 bits)
//   15      16    AES-128-CCM authentication tag
//
// A protected frame is the 31-byte header followed by the encrypted payload.
//
// CCM nonce (13 bytes): DOD(4) | Source DID(1) | FC(6) | EM(2)
// CCM AAD   (9 bytes): DOD(4) | Source DID(1) | Destination DID(1) |
//                     EM(2) | KID-and-reserved byte(1)

struct SecurityHeader {
  std::uint32_t dod{};
  Byte source_did{};
  Byte dest_did{};
  EncryptionMode em{EncryptionMode::Encrypted};
  Byte kid{};
  std::uint64_t fc{};
  std::array<Byte, kAuthenticationTagSize> tag{};
};

Status encodeSecurityHeader(const SecurityHeader& header,
                            std::vector<Byte>& encoded);
Status decodeSecurityHeader(const Byte* data, std::size_t size,
                            SecurityHeader& header);
Status decodeSecurityHeader(const std::vector<Byte>& data,
                            SecurityHeader& header);

Nonce13 makeCcmNonce(std::uint32_t dod, Byte source_did, std::uint64_t fc,
                     EncryptionMode em);
Nonce13 makeCcmNonce(const SecurityHeader& header);
std::array<Byte, kAadSize> makeCcmAad(const SecurityHeader& header);

// Low-level authenticated frame primitives. encryptFrame fills header.tag;
// decryptFrame authenticates before returning any plaintext.
Status encryptFrame(const Key128& key, SecurityHeader header,
                    const std::vector<Byte>& plaintext,
                    std::vector<Byte>& frame);
Status decryptFrame(const Key128& key, const std::vector<Byte>& frame,
                    SecurityHeader& header, std::vector<Byte>& plaintext);

// ---------------------------------------------------------------------------
// Per-peer TEK slots and receive-side anti-replay
// ---------------------------------------------------------------------------

struct ProtectResult {
  Status status{Status::InvalidArgument};
  SecurityHeader header{};
  std::vector<Byte> frame;
};

struct UnprotectResult {
  Status status{Status::InvalidArgument};
  SecurityHeader header{};
  std::vector<Byte> plaintext;
  bool key_rotated{false};
};

struct ReplayWindowSnapshot {
  bool initialized{false};
  std::uint64_t highest{};
};

// One SecurityNode represents one local G.hn device in one domain. TEK state
// is maintained independently for every remote Source DID. Each peer owns an
// active slot and an optional pre-installed next-generation slot. A valid
// frame authenticated with the next KID atomically promotes that slot and
// revokes the old KID.
class SecurityNode {
 public:
  SecurityNode(std::uint32_t dod, Byte local_did);
  ~SecurityNode();

  SecurityNode(SecurityNode&&) noexcept;
  SecurityNode& operator=(SecurityNode&&) noexcept;
  SecurityNode(const SecurityNode&) = delete;
  SecurityNode& operator=(const SecurityNode&) = delete;

  std::uint32_t domainId() const;
  Byte localDid() const;

  Status installActiveTek(Byte peer_did, Byte kid, const Key128& key);
  Status preloadNextTek(Byte peer_did, Byte kid, const Key128& key);
  Status promoteNextForTransmit(Byte peer_did);
  Status revokeKey(Byte peer_did, Byte kid);
  Status removePeer(Byte peer_did);

  std::optional<Byte> activeKid(Byte peer_did) const;
  std::optional<Byte> nextKid(Byte peer_did) const;
  std::optional<ReplayWindowSnapshot> replayWindow(Byte source_did,
                                                   Byte kid) const;

  // Uses the per-peer auto-incrementing transmit counter. The first frame is
  // addressed with FC=0. Once FC reaches 0xFFFFFFFFFFFF the key is exhausted.
  ProtectResult protect(Byte peer_did, const std::vector<Byte>& plaintext);

  // Uses an explicitly supplied FC. Counters must increase within a key slot;
  // this prevents accidental nonce reuse. The maximum counter is allowed once.
  ProtectResult protectWithCounter(Byte peer_did, std::uint64_t fc,
                                   const std::vector<Byte>& plaintext);

  UnprotectResult unprotect(const Byte* data, std::size_t size);
  UnprotectResult unprotect(const std::vector<Byte>& frame);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ghn::security
