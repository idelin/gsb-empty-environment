// ikev2_guard: a dependency-free C++17 verification library for the
// unauthenticated front door of an SD-WAN edge gateway / VPN concentrator.
//
// It parses raw UDP payloads carrying IKEv2 (RFC 7296), including the
// 4-byte Non-ESP Marker used on UDP/4500, and enforces:
//   - strict wire framing and payload-chain closure / bounds;
//   - fail-closed handling of unknown critical payloads;
//   - SA / Proposal / Transform structural closure and crypto denylists
//     (no DES/3DES/NULL, no MD5/SHA-1, no MODP-768/1024/1536);
//   - IKE_SA_INIT request invariants (zero responder SPI, Message ID 0)
//     and stateless COOKIE (notify 16390) binding to source IP + SPI;
//   - Traffic Selector ordering and authorized-CIDR containment for
//     IKE_AUTH / CREATE_CHILD_SA, plus monotonic Message-ID replay checks.
//
// The library never allocates SA state as part of verification; every
// parse is bounded by the declared Length field and the supplied buffer.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ikev2guard {

// ---------------------------------------------------------------------------
// Wire constants (RFC 7296 / IANA IKEv2 registries)
// ---------------------------------------------------------------------------

constexpr std::uint8_t kIkeVersion = 0x20;          // major 2, minor 0
constexpr std::uint32_t kIkeHeaderSize = 28;
constexpr std::uint32_t kNonEspMarkerSize = 4;
constexpr std::uint16_t kCookieNotifyType = 16390; // COOKIE

constexpr std::uint8_t kPayloadNone = 0;
constexpr std::uint8_t kPayloadSa = 33;
constexpr std::uint8_t kPayloadKeyExchange = 34;
constexpr std::uint8_t kPayloadIdi = 35;
constexpr std::uint8_t kPayloadIdr = 36;
constexpr std::uint8_t kPayloadCert = 37;
constexpr std::uint8_t kPayloadCertReq = 38;
constexpr std::uint8_t kPayloadHash = 39;
constexpr std::uint8_t kPayloadNonce = 40;
constexpr std::uint8_t kPayloadNotify = 41;
constexpr std::uint8_t kPayloadDelete = 42;
constexpr std::uint8_t kPayloadVendorId = 43;
constexpr std::uint8_t kPayloadTsi = 44;
constexpr std::uint8_t kPayloadTsr = 45;
constexpr std::uint8_t kPayloadEncrypted = 46;
constexpr std::uint8_t kPayloadFragment = 49;

constexpr std::uint8_t kExchangeIkeSaInit = 34;
constexpr std::uint8_t kExchangeIkeAuth = 35;
constexpr std::uint8_t kExchangeCreateChildSa = 36;
constexpr std::uint8_t kExchangeInformational = 37;

constexpr std::uint8_t kTransformEncryption = 1;
constexpr std::uint8_t kTransformPrf = 2;
constexpr std::uint8_t kTransformIntegrity = 3;
constexpr std::uint8_t kTransformDh = 4;

constexpr std::uint8_t kTsIpv4AddrRange = 7;
constexpr std::uint8_t kTsIpv6AddrRange = 8;

// Weak algorithm identifiers from the IANA IKEv2 registries.
constexpr std::uint16_t kEncrDesIv64 = 1;
constexpr std::uint16_t kEncrDes = 2;
constexpr std::uint16_t kEncr3Des = 3;
constexpr std::uint16_t kEncrDesIv32 = 9;
constexpr std::uint16_t kEncrNull = 11;
constexpr std::uint16_t kIntegHmacMd596 = 1;
constexpr std::uint16_t kIntegHmacSha196 = 2;
constexpr std::uint16_t kDhModp768 = 1;
constexpr std::uint16_t kDhModp1024 = 2;
constexpr std::uint16_t kDhModp1536 = 5;

// Common modern identifiers used by positive fixtures and callers.
constexpr std::uint16_t kEncrAesCbc = 12;
constexpr std::uint16_t kEncrAesGcm16 = 20;
constexpr std::uint16_t kPrfHmacSha256 = 5;
constexpr std::uint16_t kIntegHmacSha256128 = 5;
constexpr std::uint16_t kDhEcp256 = 19;

// ---------------------------------------------------------------------------
// Error reporting
// ---------------------------------------------------------------------------

enum class ErrorCode : int {
  Ok = 0,
  DatagramTooShort,           // buffer shorter than the IKE header
  NonEspMarkerInvalid,        // UDP/4500 marker missing or non-zero
  IkeHeaderTruncated,
  BadVersion,                 // Version != 0x20
  LengthBelowHeader,          // IKE Length < 28
  LengthMismatch,             // IKE Length != parsed IKE buffer length
  UnknownExchangeType,
  BadInitiatorFlag,           // inbound request missing the Initiator bit
  PayloadHeaderTruncated,     // fewer than 4 bytes for a payload header
  PayloadLengthTooSmall,      // declared payload length < 4
  PayloadOutOfBounds,         // payload extends past the IKE Length
  ChainLengthNotClosed,       // chain does not end exactly at IKE Length
  UnknownCriticalPayload,     // unknown payload type with Critical=1
  DuplicateCorePayload,
  MalformedSaPayload,
  MalformedProposal,
  MalformedTransform,
  WeakCipherSuite,
  WeakIntegritySuite,
  WeakDhGroup,
  MissingSaPayload,
  MissingCorePayload,
  IkeSaInitResponderSpiNotZero,
  IkeSaInitMessageIdNotZero,
  CookieMissing,
  CookieNotFirstPayload,
  CookieNotifyMalformed,
  CookieInvalid,
  CookieBindingMismatch,
  TsPayloadMalformed,
  TsTypeUnsupported,
  TsRangeReversed,            // start address > end address
  TsPortRangeReversed,        // start port > end port
  TsAddressNotAuthorized,     // range outside the CIDR whitelist
  ReplayMessageId,
  InternalError,
};

const char* errorCodeName(ErrorCode code);
const char* errorDescription(ErrorCode code);

struct Error {
  ErrorCode code = ErrorCode::Ok;
  std::string detail;

  bool ok() const { return code == ErrorCode::Ok; }
  explicit operator bool() const { return ok(); }
};

// ---------------------------------------------------------------------------
// IP addresses, CIDR policy and flow context
// ---------------------------------------------------------------------------

struct IpAddress {
  // family is 4 or 6; for IPv4 only the first 4 bytes of `bytes` are used.
  std::uint8_t family = 0;
  std::array<std::uint8_t, 16> bytes{};

  static IpAddress ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c,
                        std::uint8_t d);
  static IpAddress ipv4(const std::array<std::uint8_t, 4>& raw);
  static IpAddress ipv6(const std::array<std::uint8_t, 16>& raw);
  // Parses dotted-quad IPv4 or RFC 5952-ish IPv6 (with optional ::).
  // Returns family 0 on failure.
  static IpAddress parse(const std::string& text);

  bool isIpv4() const { return family == 4; }
  bool isIpv6() const { return family == 6; }
  // Lexicographic comparison over the address bytes of equal family.
  // Returns -1/0/1; families must match.
  int compareTo(const IpAddress& other) const;
  bool operator==(const IpAddress& other) const;
  std::string toString() const;
};

struct Cidr {
  IpAddress network;
  std::uint8_t prefix = 0; // 0..32 for IPv4, 0..128 for IPv6

  static bool parse(const std::string& text, Cidr& out);
  bool contains(const IpAddress& address) const;
};

struct FlowEndpoint {
  IpAddress source_ip;
  std::uint16_t source_port = 0;
  // UDP destination port of the datagram: 500 (plain IKE) or 4500
  // (Non-ESP Marker encapsulated).
  std::uint16_t destination_port = 500;
};

// ---------------------------------------------------------------------------
// Parsed IKEv2 structures (all owning their byte spans)
// ---------------------------------------------------------------------------

struct IkeHeader {
  std::uint64_t initiator_spi = 0;
  std::uint64_t responder_spi = 0;
  std::uint8_t next_payload = kPayloadNone;
  std::uint8_t version = 0;
  std::uint8_t exchange_type = 0;
  std::uint8_t flags = 0;
  std::uint32_t message_id = 0;
  std::uint32_t length = 0;
};

struct TransformInfo {
  std::uint8_t last_substruc = 0;
  std::uint16_t length = 0;
  std::uint8_t type = 0; // kTransform*
  std::uint16_t id = 0;
};

struct ProposalInfo {
  std::uint8_t last_substruc = 0;
  std::uint16_t length = 0;
  std::uint8_t number = 0;
  std::uint8_t protocol_id = 0; // 1=IKE, 2=AH, 3=ESP
  std::uint8_t spi_size = 0;
  std::uint8_t num_transforms = 0;
  std::vector<std::uint8_t> spi;
  std::vector<TransformInfo> transforms;
};

struct SaPayloadInfo {
  std::vector<ProposalInfo> proposals;
};

struct NotifyInfo {
  std::uint8_t protocol_id = 0;
  std::uint8_t spi_size = 0;
  std::uint16_t notify_type = 0;
  bool critical = false;
  std::vector<std::uint8_t> spi;
  std::vector<std::uint8_t> data;
};

struct KeyExchangeInfo {
  std::uint16_t dh_group = 0;
  std::vector<std::uint8_t> key_data;
};

struct NonceInfo {
  std::vector<std::uint8_t> data;
};

struct IdentityInfo {
  std::uint8_t id_type = 0;
  std::vector<std::uint8_t> data;
};

struct TrafficSelector {
  std::uint8_t ts_type = 0; // kTsIpv4AddrRange / kTsIpv6AddrRange
  std::uint8_t ip_protocol = 0;
  std::uint16_t selector_length = 0;
  std::uint16_t start_port = 0;
  std::uint16_t end_port = 0;
  IpAddress start_address;
  IpAddress end_address;
};

struct TsPayloadInfo {
  std::vector<TrafficSelector> selectors;
};

struct PayloadRecord {
  std::uint8_t type = kPayloadNone;
  bool critical = false;
  std::uint16_t length = 0; // wire length including the 4-byte header
  std::size_t offset = 0;   // offset inside the IKE message buffer
  bool known = true;
};

struct ParsedMessage {
  IkeHeader header;
  std::size_t marker_bytes = 0; // 0 or 4 when a Non-ESP Marker was stripped
  std::vector<PayloadRecord> payloads;
  SaPayloadInfo sa;
  std::vector<NotifyInfo> notifies; // in chain order
  std::unique_ptr<KeyExchangeInfo> key_exchange;
  std::unique_ptr<NonceInfo> nonce;
  std::unique_ptr<IdentityInfo> idi;
  std::unique_ptr<IdentityInfo> idr;
  std::unique_ptr<TsPayloadInfo> tsi;
  std::unique_ptr<TsPayloadInfo> tsr;
  // Present only when the first chain payload is a Notify; owns the COOKIE
  // candidate used by the cookie check.
  std::unique_ptr<NotifyInfo> leading_notify;
};

struct GuardVerdict {
  ErrorCode code = ErrorCode::Ok;
  std::string detail;
  ParsedMessage message;

  bool accepted() const { return code == ErrorCode::Ok; }
  explicit operator bool() const { return accepted(); }
};

// ---------------------------------------------------------------------------
// Policy configuration
// ---------------------------------------------------------------------------

struct CryptoPolicy {
  // Transform IDs that must never be negotiated through the gate.
  std::vector<std::uint16_t> forbidden_encryption;
  std::vector<std::uint16_t> forbidden_integrity;
  std::vector<std::uint16_t> forbidden_dh;

  // RFC 7296 / modern-hardening defaults required by the task:
  // DENY DES/3DES/NULL, MD5/SHA-1 integrity, MODP-768/1024/1536.
  static CryptoPolicy hardenedDefaults();

  bool isForbiddenEncryption(std::uint16_t transform_id) const;
  bool isForbiddenIntegrity(std::uint16_t transform_id) const;
  bool isForbiddenDh(std::uint16_t group_id) const;
};

struct TrafficPolicy {
  // Authorized tunnel subnet CIDR whitelist. Every claimed TS interval must
  // be fully contained in one entry; an empty list fails closed.
  std::vector<Cidr> authorized_cidrs;

  // Convenience whitelist for a site with 10/8, RFC1918 and ULA IPv6.
  static TrafficPolicy privateNetworkDefaults();

  // Returns true when the whole [start,end] interval is inside an allowed
  // CIDR of the same address family.
  bool selectorIsAuthorized(const TrafficSelector& selector,
                            std::string* reason_out = nullptr) const;
};

// Stateless COOKIE authority. The cookie is an HMAC-SHA256 over a canonical
// binding of (domain separator, source IP family + address, source port,
// Initiator SPI); verification needs no per-peer state, which is what makes
// the IKE_SA_INIT cookie challenge immune to state-exhaustion floods.
class CookieAuthority {
public:
  static constexpr std::size_t kCookieLength = 32;

  // Ephemeral random secret (suitable for a process-local gate).
  CookieAuthority();
  // Installs an explicit 32-byte secret (e.g. from a key-management service
  // or a per-boot random value shared by gateway replicas).
  explicit CookieAuthority(std::array<std::uint8_t, 32> secret);

  std::vector<std::uint8_t> issue(const FlowEndpoint& flow,
                                   std::uint64_t initiator_spi) const;

  enum class VerifyStatus { Valid, WrongLength, BadSignature };
  VerifyStatus verify(const std::vector<std::uint8_t>& cookie,
                      const FlowEndpoint& flow,
                      std::uint64_t initiator_spi) const;

  const std::array<std::uint8_t, 32>& secret() const { return secret_; }

private:
  std::array<std::uint8_t, 32> secret_{};
};

// Monotonic Message-ID replay guard keyed by the IKE SA SPIs. A Message ID
// that does not advance the high-water mark for its SA is rejected as a
// replay of an old request.
class MessageIdReplayTracker {
public:
  struct Key {
    std::uint64_t initiator_spi = 0;
    std::uint64_t responder_spi = 0;

    bool operator<(const Key& other) const {
      if (initiator_spi != other.initiator_spi) {
        return initiator_spi < other.initiator_spi;
      }
      return responder_spi < other.responder_spi;
    }
  };

  enum class Decision { Accepted, Replayed };

  Decision observe(std::uint64_t initiator_spi, std::uint64_t responder_spi,
                   std::uint32_t message_id);
  void clear();
  std::size_t trackedSaCount() const;

private:
  std::map<Key, std::uint32_t> high_water_;
};

struct GuardConfig {
  // When true, IKE_SA_INIT requests must lead with a valid COOKIE notify
  // whose MAC binds the packet flow to the Initiator SPI.
  bool cookie_protection = true;
  // Require the IKE Initiator flag (0x08) on inbound requests.
  bool require_initiator_flag = true;
  // Require SA + KE + Nonce on IKE_SA_INIT requests.
  bool enforce_init_shape = true;

  CryptoPolicy crypto = CryptoPolicy::hardenedDefaults();
  TrafficPolicy traffic = TrafficPolicy::privateNetworkDefaults();
  CookieAuthority cookie_authority{};

  // Optional external replay store; when null the gate keeps its own.
  MessageIdReplayTracker* replay_tracker = nullptr;
};

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

// Stateful gate: owns the default replay tracker when the config does not
// supply one. Safe for sequential use from a data-plane worker; callers
// needing concurrency should gate access per worker or supply a shared,
// externally synchronized tracker.
class Ikev2Gate {
public:
  explicit Ikev2Gate(GuardConfig config = GuardConfig{});

  // Validates a raw UDP payload (everything after the UDP header).
  // flow.destination_port selects Non-ESP Marker handling (4500).
  GuardVerdict inspectUdpPayload(const std::uint8_t* data, std::size_t length,
                                 const FlowEndpoint& flow);
  GuardVerdict inspectUdpPayload(const std::vector<std::uint8_t>& datagram,
                                 const FlowEndpoint& flow);

  // Validates an already-unwrapped IKE message buffer (marker stripped or
  // UDP/500). The IKE Length must equal `length`.
  GuardVerdict inspectIkeMessage(const std::uint8_t* data, std::size_t length,
                                 const FlowEndpoint& flow);
  GuardVerdict inspectIkeMessage(const std::vector<std::uint8_t>& message,
                                 const FlowEndpoint& flow);

  GuardConfig& config() { return config_; }
  const GuardConfig& config() const { return config_; }
  MessageIdReplayTracker& replayTracker();

private:
  GuardConfig config_;
  MessageIdReplayTracker own_replay_;
};

// Stateless convenience entry point. When replay is null, no Message-ID
// high-water tracking is performed (structural/policy checks still run).
GuardVerdict inspectUdpDatagram(const std::uint8_t* data, std::size_t length,
                               const FlowEndpoint& flow,
                               const GuardConfig& config,
                               MessageIdReplayTracker* replay = nullptr);

GuardVerdict inspectIkeBuffer(const std::uint8_t* data, std::size_t length,
                              const FlowEndpoint& flow,
                              const GuardConfig& config,
                              MessageIdReplayTracker* replay = nullptr);

} // namespace ikev2guard
