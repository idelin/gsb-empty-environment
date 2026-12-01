// ECH (Encrypted Client Hello) server-side verification library.
//
// Implements the verification logic required of a TLS 1.3 client-facing
// (ECH) server described in RFC 9849 ("Encrypted Client Hello", ECH
// version 0xfe0d). The library performs strict wire-protocol parsing of
// ECHConfigList/ECHConfig, the outer ClientHello and the decrypted
// EncodedClientHelloInner, reconstructs ClientHelloInner and enforces every
// anti-downgrade / anti-confusion invariant. HPKE AEAD decryption is supplied
// by the embedding engine through a callback; this library never performs any
// cryptographic operation itself and depends on nothing beyond the C++17
// standard library.
#ifndef ECH_VERIFY_ECH_VERIFY_H
#define ECH_VERIFY_ECH_VERIFY_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ech_verify {

// ---- Wire constants -------------------------------------------------------

inline constexpr std::uint16_t kECHVersionDraft14 = 0xfe0d;
inline constexpr std::uint16_t kExtTypeECH = 0xfe0d;
inline constexpr std::uint16_t kExtTypeEchOuterExtensions = 0xfd00;
inline constexpr std::uint16_t kExtTypeServerName = 0x0000;
inline constexpr std::uint16_t kExtTypeSupportedVersions = 0x002b;
inline constexpr std::uint16_t kTlsLegacyVersion12 = 0x0303;
inline constexpr std::uint16_t kTls13Version = 0x0304;

inline constexpr std::uint8_t kECHOuterMessage = 0;
inline constexpr std::uint8_t kECHInnerMessage = 1;

inline constexpr std::uint8_t kContentTypeHandshake = 22;

// ---- Byte span ------------------------------------------------------------

// Non-owning view over a contiguous byte buffer. The pointed-to memory must
// outlive the view (and any structure that embeds a view).
struct ByteView {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;

  ByteView() = default;
  ByteView(const std::uint8_t* d, std::size_t s) : data(d), size(s) {}
  ByteView(const std::vector<std::uint8_t>& v) : data(v.data()), size(v.size()) {}
};

// ---- Status codes ---------------------------------------------------------

enum class EchStatus {
  kOk = 0,

  // Generic framing / truncation failures.
  kTruncated,
  kTrailingGarbage,
  kLengthOverflow,

  // ECHConfigList / ECHConfig failures.
  kBadConfigVersion,
  kBadConfigLength,
  kEmptyConfigList,
  kUnsupportedKem,
  kUnsupportedKdf,
  kUnsupportedAead,
  kBadHpkeSuite,
  kBadMaximumNameLength,
  kBadPublicName,
  kNoMatchingConfigId,

  // Record / outer ClientHello failures.
  kBadRecord,
  kBadHandshake,
  kNotClientHello,
  kBadLegacyVersion,
  kBadRandomLength,
  kBadSessionId,
  kBadCipherSuites,
  kBadCompressionMethods,
  kBadExtensions,
  kDuplicateExtension,
  kEchExtensionMissing,
  kEchExtensionMultiple,
  kEchMessageType,
  kEchBadCipherSuite,
  kEchBadEnc,
  kEchBadPayload,
  kOuterSniMismatch,
  kOuterSniMissing,

  // Inner ClientHello / reconstruction failures.
  kHpkeDecryptFailed,
  kInnerTruncated,
  kInnerLegacyVersion,
  kInnerSessionIdNotEmpty,
  kInnerEchMissing,
  kInnerEchNotEmpty,
  kInnerDuplicateExtension,
  kTlsDowngrade,
  kOuterExtensionUnknown,
  kOuterExtensionOrder,
  kOuterExtensionDuplicate,
  kOuterExtensionForbidden,
  kInnerOuterExtensionConflict,
  kBadPadding
};

const char* echStatusString(EchStatus status) noexcept;

// ---- Parsed structures ----------------------------------------------------

// A single TLS extension exactly as carried on the wire (type + raw body).
struct Extension {
  std::uint16_t type = 0;
  ByteView data;
};

struct ParsedClientHello {
  std::uint16_t legacy_version = 0;
  ByteView random;                 // always 32 bytes when parsing succeeded
  ByteView legacy_session_id;
  ByteView cipher_suites;          // raw uint16 list
  ByteView compression_methods;    // raw uint8 list
  std::vector<Extension> extensions;
  ByteView raw;                    // complete ClientHello body (post-handshake header)
  bool reconstructed = false;      // true for a rebuilt ClientHelloInner
};

struct HpkeCipherSuite {
  std::uint16_t kdf_id = 0;
  std::uint16_t aead_id = 0;
};

// One ECHConfig (ECHConfigContentECH). All views reference the input buffer.
struct EchConfig {
  std::uint8_t config_id = 0;
  std::uint16_t kem_id = 0;
  ByteView raw_public_key;
  ByteView raw_key_config;  // full HpkeKeyConfig, keyed by the HPKE callback
  std::vector<HpkeCipherSuite> cipher_suites;
  std::uint8_t maximum_name_length = 0;
  std::string public_name;
  std::vector<Extension> extensions;
};

// Request handed to the embedding engine's HPKE decryptor. The engine
// implements setup_base_s / HPKE open using its own crypto stack.
struct HpkeDecryptRequest {
  const EchConfig* config = nullptr;
  std::uint16_t kem_id = 0;
  std::uint16_t kdf_id = 0;
  std::uint16_t aead_id = 0;
  ByteView enc;                 // encapsulated key (from outer ECH extension)
  ByteView aead_encrypted_ch;   // payload (from outer ECH extension)
  ByteView key_config;          // config->raw_key_config for convenience
  ByteView info;                // "tls ech" + 0x00 (HPKE info)
  ByteView aad;                 // serialized ClientHelloOuter (HPKE AAD)
};

// Callback signature. On success write the decrypted
// EncodedClientHelloInner bytes to *plaintext and return true; return false
// to signal an authentication/decryption failure.
using HpkeDecryptFn = bool (*)(void* context,
                               const HpkeDecryptRequest& request,
                               std::vector<std::uint8_t>* plaintext);

struct VerifyOptions {
  HpkeDecryptFn decrypt_fn = nullptr;
  void* decrypt_context = nullptr;
  // When false, reject cipher-suite identifiers not on the RFC 9180 registry.
  bool allow_unknown_hpke_ids = false;
};

struct VerifyResult {
  EchStatus status = EchStatus::kOk;
  std::string detail;
  // Valid only when status == kOk.
  ParsedClientHello inner;
  const EchConfig* selected_config = nullptr;
  std::vector<std::uint8_t> reconstructed_inner;  // canonical serialized inner
  std::vector<std::uint8_t> plaintext;            // raw decrypted ECH inner bytes

  bool ok() const noexcept { return status == EchStatus::kOk; }
  explicit operator bool() const noexcept { return ok(); }
};

// ---- HPKE identifier whitelist (RFC 9180 registry) ------------------------

bool isKnownKemId(std::uint16_t kem_id) noexcept;
bool isKnownKdfId(std::uint16_t kdf_id) noexcept;
bool isKnownAeadId(std::uint16_t aead_id) noexcept;

// ---- Parsing entry points -------------------------------------------------

// Strictly parse an ECHConfigList. Rejects wrong version, unknown HPKE
// identifiers (unless allow_unknown), malformed public_name and any trailing
// byte. Output views alias `list`.
EchStatus parseEchConfigList(ByteView list,
                             bool allow_unknown_hpke_ids,
                             std::vector<EchConfig>* out);

// Parse one ClientHello body (the handshake fragment following the
// 1-byte type + 3-byte length header). `allow_trailing` permits unused bytes
// (used for the inner message whose padding lives outside the body).
EchStatus parseClientHello(ByteView body,
                           bool allow_trailing,
                           ParsedClientHello* out);

// Parse a single TLS record that must be handshake(22) containing one
// ClientHello. Returns the body and the full record span for AAD use.
EchStatus parseTlsRecordClientHello(ByteView record,
                                    ByteView* outer_body,
                                    ByteView* record_spanning);

// Re-serialize a parsed ClientHello (used to produce the canonical inner CH).
std::vector<std::uint8_t> serializeClientHello(const ParsedClientHello& ch);

// ---- Top-level verification -----------------------------------------------

// Full client-facing server path: validate the ECHConfigList, locate the
// outer ECH extension, verify the outer SNI/public_name invariant, invoke the
// HPKE callback, validate padding and reconstruct ClientHelloInner.
// `outer_record` is the raw TLS record carrying ClientHelloOuter; the library
// derives the AAD from the handshake message itself.
VerifyResult verifyEch(ByteView ech_config_list,
                       ByteView outer_record,
                       const VerifyOptions& options);

}  // namespace ech_verify

#endif  // ECH_VERIFY_ECH_VERIFY_H
