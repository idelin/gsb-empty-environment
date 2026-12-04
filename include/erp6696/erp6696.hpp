// SPDX-License-Identifier: MIT
//
// erp6696 - zero-dependency C++17 implementation of the EAP Re-authentication
// Protocol (EAP-ERP) server verification flow defined by RFC 6696
// (EAP Extensions for the EAP Re-authentication Protocol) together with the
// RFC 5295 EMSK key derivation (HMAC-SHA-256 PRF+).
//
// The library only uses the C++17 standard library.  It provides:
//   * big-endian wire parsing/building for Code 5 (EAP-Initiate/Re-auth) and
//     Code 6 (EAP-Finish/Re-auth) packets;
//   * TLV sequence validation (Type/Length/Value, RFC 6696 Section 4.3);
//   * Cryptosuite negotiation/allow-list and Authentication Tag verification
//     (HMAC-SHA256 truncated per suite, RFC 6696 Section 4.4);
//   * the DSRK -> rRK -> rIK -> rMSK key hierarchy (RFC 6696 Sections 4.5/4.6);
//   * keyName-NAI (keyName@realm) ownership binding;
//   * per-peer strictly monotonic 16-bit SEQ window with replay/rollback
//     rejection;
//   * the ErpServer front door that validates an Initiate and produces the
//     authenticated Finish/Re-auth response carrying the derived rMSK.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace erp6696 {

using Bytes = std::vector<std::uint8_t>;

// ---------------------------------------------------------------------------
// Protocol constants (RFC 6696)
// ---------------------------------------------------------------------------

constexpr std::uint8_t kCodeInitiateReauth = 5; // EAP-Initiate/Re-auth (peer -> server)
constexpr std::uint8_t kCodeFinishReauth = 6;  // EAP-Finish/Re-auth  (server -> peer)

// Flags octet bits.  In Code 5 (Initiate) only B/L are defined by RFC 6696
// (E=0x10 is the RFC 6630 early-authentication extension, intentionally not
// accepted by this engine).  In Code 6 (Finish) the 0x80 bit is the R
// Result flag: 0 = success, 1 = failure.
constexpr std::uint8_t kFlagResult = 0x80; // R, Code 6 result
constexpr std::uint8_t kFlagBootstrapping = 0x40; // B, Code 5
constexpr std::uint8_t kFlagLifetime = 0x20;      // L, Code 5 lifetime request
constexpr std::uint8_t kFlagEarlyAuth = 0x10;     // E, RFC 6630 (unsupported)

// Re-authentication Cryptosuites registry (RFC 6696, IANA).  The field is a
// single octet immediately followed by the Authentication Tag whose length is
// implied by the suite.
enum class Cryptosuite : std::uint8_t {
  Reserved = 0,
  HmacSha256_64 = 1,  // HMAC-SHA-256 truncated to 64  bits (8  octets)
  HmacSha256_128 = 2, // HMAC-SHA-256 truncated to 128 bits (16 octets), mandatory
  HmacSha256_256 = 3, // HMAC-SHA-256 full 256 bits (32 octets)
};

// Authentication Tag length in octets for a registered suite; 0 for unknown
// or reserved values.
std::size_t auth_tag_length(Cryptosuite suite) noexcept;
std::size_t auth_tag_length(std::uint8_t suite_value) noexcept;

// EAP Initiate and Finish Attributes (TLV types), RFC 6696 Section 4.3 and
// the IANA "EAP Initiate and Finish Attributes" registry.
enum class TlvType : std::uint8_t {
  Reserved = 0,
  KeyNameNai = 1,             // keyName-NAI, TLV
  RrkLifetime = 2,           // rRK lifetime, fixed 4-octet big-endian seconds
  RmskLifetime = 3,          // rMSK lifetime, fixed 4-octet big-endian seconds
  DomainName = 4,             // Domain name, TLV
  CryptosuiteList = 5,       // supported cryptosuite list, TLV
  AuthorizationIndication = 6 // Authorization indication, TLV
};

// All ERP root/session keys in this profile are 256-bit (32 octets), equal to
// the HMAC-SHA-256 output and to the parent key length as required by RFC 6696.
constexpr std::size_t kKeyLength = 32;

// RFC 5295 / RFC 6696 key labels (8-bit ASCII, IANA USRK Key Labels).
inline constexpr std::string_view kLabelDsrk = "dsrk@ietf.org";
inline constexpr std::string_view kLabelRrk =
    "EAP Re-authentication Root Key@ietf.org";
inline constexpr std::string_view kLabelRik =
    "Re-authentication Integrity Key@ietf.org";
inline constexpr std::string_view kLabelRmsk =
    "Re-authentication Master Session Key@ietf.org";

// ---------------------------------------------------------------------------
// Error model
// ---------------------------------------------------------------------------

enum class ErpError {
  Ok = 0,
  TruncatedPacket,        // buffer shorter than the fixed header / declared length
  LengthMismatch,         // EAP Length field inconsistent with the datagram
  BadCode,                // Code not 5 or 6
  IllegalFlags,           // reserved/undefined flag bits or code-invalid combination
  TlvLengthOutOfBounds,   // TLV Type/Length/Value walks outside the TLV region
  MissingKeyName,         // Code 5 without a keyName-NAI TLV
  DuplicateKeyName,       // more than one keyName-NAI TLV
  BadKeyNameNai,          // malformed keyName@realm
  UnknownPeer,            // keyName-NAI not bound to a provisioned peer/domain
  UnsupportedCryptosuite, // suite absent from the server allow-list (downgrade/unknown)
  BadTagLength,           // tag length inconsistent with the cryptosuite
  AuthTagMismatch,        // HMAC Authentication Tag verification failed
  SeqReplay,              // SEQ equal to the last accepted value
  SeqRollback,            // SEQ older than the per-peer monotonic watermark
  UnexpectedCode,         // server process() received Code 6
  InternalError           // impossible/internal failure
};

const char *error_string(ErpError error) noexcept;

// ---------------------------------------------------------------------------
// Cryptography (SHA-256 / HMAC-SHA-256 / RFC 5295 KDF)
// ---------------------------------------------------------------------------

Bytes sha256(const std::uint8_t *data, std::size_t length);
Bytes sha256(const Bytes &data);

Bytes hmac_sha256(const std::uint8_t *key, std::size_t key_length,
                  const std::uint8_t *message, std::size_t message_length);
Bytes hmac_sha256(const Bytes &key, const Bytes &message);

// Constant-time byte comparison (length-independent early return avoided).
bool constant_time_equal(const Bytes &a, const Bytes &b) noexcept;

// RFC 5295 default KDF: PRF+ built on HMAC-SHA-256.
//   S = Label | 0x00 | Context | u16be(output_length_octets)
//   T1 = HMAC(K, S | 0x01), T2 = HMAC(K, T1 | S | 0x02), ...
// Returns exactly output_length bytes (the ERP profile uses 32).
Bytes rfc5295_kdf(const Bytes &key, std::string_view label,
                  const Bytes &context, std::size_t output_length = kKeyLength);

// One step of the ERP hierarchy with explicit context pieces.
Bytes derive_dsrk(const Bytes &emsk, std::string_view realm);
Bytes derive_rrk(const Bytes &dsrk);
Bytes derive_rik(const Bytes &rrk, Cryptosuite suite);
Bytes derive_rmsk(const Bytes &rrk, std::uint16_t seq);

struct KeyHierarchy {
  Bytes dsrk;
  Bytes rrk;
  Bytes rik;
  Bytes rmsk;
};

// Full DSRK -> rRK -> rIK -> rMSK chain for one Initiate exchange.  The rIK
// context binds the cryptosuite and the rMSK context binds the 16-bit SEQ.
KeyHierarchy derive_key_hierarchy(const Bytes &emsk, std::string_view realm,
                                 std::uint16_t seq, Cryptosuite suite);

// ---------------------------------------------------------------------------
// Wire model
// ---------------------------------------------------------------------------

struct Tlv {
  std::uint8_t type = 0;
  Bytes value;
};

struct Packet {
  std::uint8_t code = 0;
  std::uint8_t identifier = 0;
  std::uint8_t flags = 0;
  std::uint16_t length = 0;
  std::uint16_t seq = 0;
  std::vector<Tlv> tlvs;
  std::uint8_t cryptosuite = static_cast<std::uint8_t>(Cryptosuite::Reserved);
  Bytes authentication_tag;
  std::size_t tag_offset = 0; // offset of the tag inside raw (== covered prefix length)
  Bytes raw;                   // exact EAP-ERP datagram (length == length field)

  const Tlv *find_tlv(std::uint8_t type) const;
  const Tlv *find_tlv(TlvType type) const;
  // Concatenated value of the first keyName-NAI TLV as UTF-8 (or nullopt).
  std::optional<std::string> key_name_nai() const;
};

struct ParseResult {
  bool ok = false;
  ErpError error = ErpError::Ok;
  std::string detail;
  Packet packet;
};

// Structural parse and strict flag/TLV/trailer validation.  Performs no key
// derivation and no tag verification.  `data` must contain at least the
// number of bytes declared by the EAP Length field.
ParseResult parse_packet(const std::uint8_t *data, std::size_t size);
ParseResult parse_packet(const Bytes &data);

// Verify the Authentication Tag of a parsed packet against rIK using the suite
// indicated in the packet (HMAC-SHA256 truncated to the suite tag length).
// The covered bytes run from the first byte of Code through the last byte of
// the Cryptosuite field (RFC 6696 Section 4.4).
bool verify_authentication_tag(const Packet &packet, const Bytes &rik);

// keyName-NAI = keyName "@" realm validation and splitting.
struct KeyNameNai {
  std::string key_name;
  std::string realm;
  std::string encoded() const { return key_name + "@" + realm; }
};
bool parse_key_name_nai(std::string_view encoded, KeyNameNai &out);

// Fluent builder for Code 5/6 ERP packets (used by the test peer and by the
// server to emit Finish messages).
class PacketBuilder {
public:
  PacketBuilder(std::uint8_t code, std::uint8_t identifier, std::uint8_t flags,
                std::uint16_t seq);

  PacketBuilder &add_tlv(std::uint8_t type, Bytes value);
  PacketBuilder &add_tlv(TlvType type, Bytes value);
  PacketBuilder &add_key_name_nai(std::string_view nai);
  // Adds a Type-Value lifetime attribute with a 4-octet big-endian value.
  PacketBuilder &add_lifetime_tlv(TlvType type, std::uint32_t seconds);

  // Serializes everything up to and including the Cryptosuite field and
  // patches the EAP Length to include the trailer of the given suite.
  Bytes build_unsigned(std::uint8_t cryptosuite) const;

  // Serializes the complete packet with the Authentication Tag computed as
  // the first tag-length bytes of HMAC-SHA256(rik, prefix-through-cs).
  Bytes build(const Bytes &rik, Cryptosuite cryptosuite = Cryptosuite::HmacSha256_128) const;

private:
  std::uint8_t code_;
  std::uint8_t identifier_;
  std::uint8_t flags_;
  std::uint16_t seq_;
  std::vector<Tlv> tlvs_;
};

// ---------------------------------------------------------------------------
// Per-peer SEQ monotonic window
// ---------------------------------------------------------------------------

class SeqWindow {
public:
  enum class Decision { Accept, Replay, Rollback };

  // Validates and commits the sequence number.  The first observed SEQ for a
  // peer initializes the watermark (any 16-bit value).  Afterwards acceptance
  // requires a strict forward move in modulo-2^16 arithmetic (supporting the
  // 65535 -> 0 wrap); equal values are replays and backward moves are
  // rollbacks.
  Decision accept(std::uint16_t seq) noexcept;
  void reset() noexcept;
  bool initialized() const noexcept { return initialized_; }
  std::uint16_t watermark() const noexcept { return watermark_; }

private:
  bool initialized_ = false;
  std::uint16_t watermark_ = 0;
};

// ---------------------------------------------------------------------------
// Server engine
// ---------------------------------------------------------------------------

struct PeerCredential {
  std::string key_name; // local part of keyName-NAI
  std::string realm;    // domain/realm part, also the DSRK context
  Bytes emsk;           // provisioned EMSK (RFC 5247); 32 bytes in this profile
};

struct ServerConfig {
  // Cryptosuites the server is willing to accept.  The secure default enables
  // only the RFC 6696 mandatory HMAC-SHA256-128 suite; HMAC-SHA256-64 is
  // treated as a disabled/weak algorithm and any unknown suite is rejected.
  std::vector<std::uint8_t> enabled_cryptosuites = {
      static_cast<std::uint8_t>(Cryptosuite::HmacSha256_128)};
  // When the L flag is set, include rRK/rMSK lifetime TLVs in the Finish.
  bool include_lifetimes = true;
  std::uint32_t rrk_lifetime_seconds = 24U * 60U * 60U; // 1 day
  std::uint32_t rmsk_lifetime_seconds = 10U * 60U;       // 10 minutes
};

struct ServerProcessResult {
  bool accepted = false;
  ErpError error = ErpError::Ok;
  std::string detail;

  // Populated only when accepted.
  Bytes finish_packet; // serialized Code 6 EAP-Finish/Re-auth to return
  KeyHierarchy keys;    // derived DSRK/rRK/rIK/rMSK
  std::string key_name_nai;
  std::uint16_t seq = 0;
  std::uint32_t rrk_lifetime_seconds = 0;
  std::uint32_t rmsk_lifetime_seconds = 0;
};

// RFC 6696 ER server verification engine.  Thread-compatible for sequential
// use; one instance keeps per-peer SEQ windows and the provisioned domain
// credentials.
class ErpServer {
public:
  ErpServer();
  explicit ErpServer(ServerConfig config);

  // Provisions a peer/domain root credential.  The lookup/binding key is
  // key_name + "@" + realm from the keyName-NAI TLV.
  void register_peer(PeerCredential credential);

  ServerProcessResult process(const Bytes &packet) {
    return process(packet.data(), packet.size());
  }
  ServerProcessResult process(const std::uint8_t *data, std::size_t size);

  // Test/operations helpers.
  void reset_sequence(std::string_view key_name_nai);
  std::size_t registered_peer_count() const;
  bool has_peer(std::string_view key_name_nai) const;

private:
  struct PeerState {
    PeerCredential credential;
    SeqWindow seq_window;
  };

  ServerConfig config_;
  std::map<std::string, PeerState> peers_;
};

// Convenience: hex encode/decode (used by tests and diagnostics).
std::string to_hex(const Bytes &data);
Bytes from_hex(std::string_view hex);

} // namespace erp6696
