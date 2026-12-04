// SPDX-License-Identifier: MIT
//
// nvme_dhchap — pure C++17, zero-dependency NVMe-oF DH-HMAC-CHAP
// (NVM Express Base Specification 2.0c) message codec and mutual
// authentication verification library.
//
// The library is structured in three layers:
//   1. Wire codec      — strict little-endian parse/build of the seven
//                        AUTH messages (Negotiate/Challenge/Reply/
//                        Success1/Success2/Failure1/Failure2).
//   2. Crypto core     — transcript construction, augmented challenge
//                        C_a = H(C || dhv), HMAC response R/R2 and
//                        constant-time comparison.  All primitives are
//                        accessed through the CryptoProvider callback
//                        interface; a self-contained software provider
//                        (SHA-2/ HMAC / big-integer FFDHE) is shipped.
//   3. State machines  — ControllerAuthSession (storage gateway side) and
//                        HostAuthSession (reference initiator/peer and
//                        the host-side R2 verifier).

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace nvme_dhchap {

// ---------------------------------------------------------------------------
// Basic types
// ---------------------------------------------------------------------------

using Bytes = std::vector<std::uint8_t>;

// Every DH-HMAC-CHAP authentication message carries auth_type == 0x01 in
// byte 0.  Byte 1 is the message identifier below (the task's
// AUTH_Negotiate=0x00 .. AUTH_Success2=0x04 plus failure codes 0x05/0x06).
constexpr std::uint8_t kAuthTypeDhChap = 0x01;
// Authentication Protocol ID carried inside a Negotiate descriptor.
constexpr std::uint8_t kDhChapProtocolId = 0x01;

// Wire sizes (bytes).
constexpr std::size_t kCommonHeaderSize = 8;   // auth_type..napd / t_id
constexpr std::size_t kMessageHeaderSize = 16; // Challenge/Reply/Success1
constexpr std::size_t kDescriptorSize = 64;    // 4-byte desc header + 30 + 30
constexpr std::size_t kIdListCapacity = 30;
constexpr std::size_t kMaxNqnLength = 256;

enum class MsgType : std::uint8_t {
  Negotiate = 0x00,
  Challenge = 0x01,
  Reply = 0x02,
  Success1 = 0x03,
  Success2 = 0x04,
  Failure1 = 0x05,
  Failure2 = 0x06,
};

// Hash algorithm identifiers (Negotiate Hash ID list / Challenge hash_id).
enum class HashId : std::uint8_t {
  Sha256 = 0x01,
  Sha384 = 0x02,
  Sha512 = 0x03,
};

// Diffie-Hellman group identifiers (Negotiate DH group list / Challenge
// dhg_id).  0x00 is the explicit NULL (no-DH) group.
enum class DhGroupId : std::uint8_t {
  Null = 0x00,
  Ffdhe2048 = 0x01,
  Ffdhe3072 = 0x02,
  Ffdhe4096 = 0x03,
  Ffdhe6144 = 0x04,
  Ffdhe8192 = 0x05,
};

// Secure Channel Concatenation values (SC_C field in AUTH_Negotiate).
enum class ScC : std::uint8_t {
  NoSecureChannel = 0x00,
  SecureChannel = 0x01,
  NewTlsPsk = 0x02,
  ReplaceTlsPsk = 0x03,
};

// AUTH_Failure reason codes (spec "AUTH_Failure reason code").
enum class FailureReason : std::uint8_t {
  AuthFailed = 0x01,
  ProtocolUnusable = 0x02,
  ScCMismatch = 0x03,
  HashUnusable = 0x04,
  DhGroupUnusable = 0x05,
  IncorrectPayload = 0x06,
  IncorrectProtocolMessage = 0x07,
};

// Direction domain-separation tag appended to the HMAC transcript.  The two
// roles use distinct tags so a response from one direction can never be
// replayed/reflected into the other direction.
enum class Direction : std::uint8_t {
  HostToController = 0x00, // R  in AUTH_Reply  (host proves to controller)
  ControllerToHost = 0x01, // R2 in AUTH_Success1 (controller proves to host)
};

// Structured error codes.  The numeric value is stable for embedders.
enum class Error : int {
  Ok = 0,
  TruncatedMessage,
  BadAuthType,
  UnknownMessageType,
  ReservedBitsNonZero,
  MissingDescriptor,
  BadDescriptorLength,
  UnknownProtocolId,
  UnknownHashId,
  UnknownDhGroupId,
  DuplicateHashId,
  DuplicateDhGroupId,
  EmptyIdList,
  UnsupportedHash,
  UnsupportedDhGroup,
  NullDhForbidden,
  StateOutOfOrder,
  TidMismatch,
  SeqnumReplay,
  ScCMismatch,
  BadLength,
  CvalidMissing,
  ReflectionChallenge,
  RvalidMissing,
  ResponseMismatch,
  CryptoFailure,
  InvalidNqn,
  InvalidArgument,
  MessageTooLong,
  NotAuthenticated,
  PeerFailure,
};

const char* error_string(Error code);

// Small result wrapper used by the parser and session API.
template <typename T>
class Result {
public:
  Result(const T& value) : has_value_(true), error_(Error::Ok), value_(value) {}
  Result(T&& value) : has_value_(true), error_(Error::Ok),
                      value_(std::move(value)) {}
  Result(Error code, std::string message = {})
      : has_value_(false), error_(code), message_(std::move(message)) {}

  bool ok() const { return has_value_; }
  explicit operator bool() const { return has_value_; }
  Error error() const { return error_; }
  const std::string& error_message() const { return message_; }
  const T& value() const { return value_; }
  T& value() { return value_; }
  T take() { return std::move(value_); }

private:
  bool has_value_;
  Error error_;
  std::string message_;
  T value_;
};

// Void-returning status.
class Status {
public:
  Status() : code_(Error::Ok) {}
  Status(Error code, std::string message = {})
      : code_(code), message_(std::move(message)) {}
  bool ok() const { return code_ == Error::Ok; }
  explicit operator bool() const { return ok(); }
  Error error() const { return code_; }
  const std::string& error_message() const { return message_; }

private:
  Error code_;
  std::string message_;
};

// ---------------------------------------------------------------------------
// Algorithm helpers
// ---------------------------------------------------------------------------

std::size_t hash_length(HashId alg);                 // 32 / 48 / 64
const char* hash_name(HashId alg);                   // "SHA-256" ...
const char* dh_group_name(DhGroupId group);           // "NULL" / "ffdhe2048" ...
std::size_t dh_group_prime_bytes(DhGroupId group);   // 0 / 256 / 384 / 512 / 768 / 1024

// Returns false for reserved/unknown identifiers.
bool hash_id_from_value(std::uint8_t value, HashId& out);
bool dh_group_id_from_value(std::uint8_t value, DhGroupId& out);

// NQN validation per NVMe (UTF-8, 1..256 bytes, no NUL).
bool valid_nqn(const std::string& nqn);

// Constant-time byte-array comparison (length is not secret for HMAC outputs).
bool constant_time_equal(const Bytes& expected, const Bytes& actual);

// Hex helpers (used by tests/tools and the example).
std::string to_hex(const Bytes& data);
Bytes from_hex(const std::string& hex);

// ---------------------------------------------------------------------------
// Parsed message structures
// ---------------------------------------------------------------------------

struct AuthDescriptor {
  std::uint8_t protocol_id = kDhChapProtocolId;
  std::vector<HashId> hash_ids;       // valid entries of hash_id_list[halen]
  std::vector<DhGroupId> dh_groups;   // valid entries of dhg_id_list[dhlen]
};

struct NegotiateMessage {
  std::uint16_t t_id = 0;
  std::uint8_t sc_c = static_cast<std::uint8_t>(ScC::NoSecureChannel);
  std::uint8_t napd = 0;
  std::vector<AuthDescriptor> descriptors;
};

struct ChallengeMessage {
  std::uint16_t t_id = 0;
  std::uint8_t hl = 0;
  HashId hash_id = HashId::Sha256;
  DhGroupId dh_group_id = DhGroupId::Null;
  std::uint16_t dhvlen = 0;
  std::uint32_t seqnum = 0;
  Bytes c1;    // hl bytes: controller challenge
  Bytes dhv_c; // dhvlen bytes: controller DH public value (empty for NULL)
};

struct ReplyMessage {
  std::uint16_t t_id = 0;
  std::uint8_t hl = 0;
  std::uint8_t cvalid = 0;
  std::uint16_t dhvlen = 0;
  std::uint32_t seqnum = 0;
  Bytes r;     // hl bytes: host response R to C1
  Bytes dhv_h; // dhvlen bytes: host DH public value
  Bytes c2;    // hl bytes: host challenge to controller (cvalid == 1)
};

struct Success1Message {
  std::uint16_t t_id = 0;
  std::uint8_t hl = 0;
  std::uint8_t rvalid = 0;
  Bytes r2; // hl bytes: controller response to C2 (rvalid == 1)
};

struct Success2Message {
  std::uint16_t t_id = 0;
};

struct FailureMessage {
  std::uint16_t t_id = 0;
  std::uint8_t reason = static_cast<std::uint8_t>(FailureReason::AuthFailed);
  std::uint8_t reason_ext = 0;
  MsgType kind = MsgType::Failure1; // 0x05 or 0x06
};

// Minimal header inspection for dispatch / logging.
struct MessageHeader {
  std::uint8_t auth_type;
  MsgType type;
  std::uint16_t t_id; // LE u16 at offset 4 for all message classes
};

Result<MessageHeader> parse_header(const Bytes& message);

// Strict parsers.  They reject truncation, bad auth_type, unknown message
// identifiers, non-zero reserved bits, unknown/duplicate descriptor entries
// and length overruns.
Result<NegotiateMessage> parse_negotiate(const Bytes& message);
Result<ChallengeMessage> parse_challenge(const Bytes& message);
Result<ReplyMessage> parse_reply(const Bytes& message);
Result<Success1Message> parse_success1(const Bytes& message);
Result<Success2Message> parse_success2(const Bytes& message);
Result<FailureMessage> parse_failure(const Bytes& message);

// Builders produce canonical little-endian wire bytes (reserved bits zero).
Bytes build_negotiate(std::uint16_t t_id, std::uint8_t sc_c,
                      const std::vector<HashId>& hashes,
                      const std::vector<DhGroupId>& dh_groups);
Bytes build_negotiate(const NegotiateMessage& message);
Bytes build_challenge(const ChallengeMessage& message);
Bytes build_reply(const ReplyMessage& message);
Bytes build_success1(const Success1Message& message);
Bytes build_success2(std::uint16_t t_id);
Bytes build_failure(MsgType kind, std::uint16_t t_id,
                    FailureReason reason, std::uint8_t reason_ext = 0);

// ---------------------------------------------------------------------------
// Cryptographic provider callback seam
// ---------------------------------------------------------------------------

// The verification core never calls a specific crypto library: hash, HMAC
// and FFDHE shared-secret computation are supplied by the integrator (host
// crypto / OpenSSL / Linux KPP).  The shipped SoftwareCryptoProvider is a
// complete pure-C++17 implementation used by the tests and as a fallback.
class CryptoProvider {
public:
  virtual ~CryptoProvider() = default;

  virtual Bytes hash(HashId alg, const std::uint8_t* data,
                     std::size_t length) = 0;
  virtual Bytes hmac(HashId alg, const std::uint8_t* key,
                     std::size_t key_length, const std::uint8_t* message,
                     std::size_t message_length) = 0;

  // Generate an ephemeral FFDHE keypair for @group.  Returns the private
  // scalar as big-endian bytes and writes the public value (big-endian) to
  // @public_out.  For DhGroupId::Null this is never called.
  virtual Bytes dh_generate(DhGroupId group, Bytes& public_out) = 0;

  // Derive the shared secret dhv = peer_public^priv (mod p), returned as a
  // fixed-width big-endian string of dh_group_prime_bytes(group) with
  // leading zero bytes preserved.
  virtual Bytes dh_shared(DhGroupId group, const Bytes& private_scalar,
                           const Bytes& peer_public) = 0;

  // Cryptographically suitable random bytes for challenges/nonces.
  virtual Bytes random_bytes(std::size_t length) = 0;
};

// Adapter that turns plain std::function callbacks into a CryptoProvider.
// This is the explicit "host hash/HMAC/FFDHE callback" integration point.
struct CryptoCallbacks {
  std::function<Bytes(HashId, const Bytes&)> hash;
  std::function<Bytes(HashId, const Bytes& key, const Bytes& message)> hmac;
  std::function<Bytes(DhGroupId group, Bytes& public_out)> dh_generate;
  std::function<Bytes(DhGroupId group, const Bytes& priv,
                      const Bytes& peer_public)> dh_shared;
  std::function<Bytes(std::size_t)> random;
};

class CallbackCryptoProvider : public CryptoProvider {
public:
  explicit CallbackCryptoProvider(CryptoCallbacks callbacks)
      : callbacks_(std::move(callbacks)) {}
  Bytes hash(HashId alg, const std::uint8_t* data, std::size_t length) override;
  Bytes hmac(HashId alg, const std::uint8_t* key, std::size_t key_length,
             const std::uint8_t* message, std::size_t message_length) override;
  Bytes dh_generate(DhGroupId group, Bytes& public_out) override;
  Bytes dh_shared(DhGroupId group, const Bytes& priv,
                  const Bytes& peer_public) override;
  Bytes random_bytes(std::size_t length) override;

private:
  CryptoCallbacks callbacks_;
};

// Self-contained software crypto: SHA-256/384/512, RFC 2104 HMAC and a
// big-integer FFDHE engine.  No external dependencies.
class SoftwareCryptoProvider : public CryptoProvider {
public:
  Bytes hash(HashId alg, const std::uint8_t* data, std::size_t length) override;
  Bytes hmac(HashId alg, const std::uint8_t* key, std::size_t key_length,
             const std::uint8_t* message, std::size_t message_length) override;
  Bytes dh_generate(DhGroupId group, Bytes& public_out) override;
  Bytes dh_shared(DhGroupId group, const Bytes& priv,
                  const Bytes& peer_public) override;
  Bytes random_bytes(std::size_t length) override;
};

// ---------------------------------------------------------------------------
// DH-HMAC-CHAP transcript
// ---------------------------------------------------------------------------

struct TranscriptParams {
  HashId hash = HashId::Sha256;
  Bytes augmented_challenge; // C_a = H(C || dhv), or C for the NULL group
  std::uint16_t t_id = 0;
  std::uint8_t sc_c = 0;
  std::uint32_t seqnum = 0;
  std::string host_nqn;
  std::string controller_nqn;
  Direction direction = Direction::HostToController;
};

// Builds the canonical HMAC message
//   M = C_a || t_id(LE16) || SC_C(u8) || SEQNUM(LE32) ||
//       NQN_host || NQN_controller || Direction(u8)
// with raw NQN bytes (no length prefix, no NUL terminator).
Bytes build_response_transcript(const TranscriptParams& params);

// C_a = H(C || dhv) for a non-NULL group; returns C verbatim when dhv is
// empty (NULL DH).
Bytes augment_challenge(CryptoProvider& crypto, HashId alg,
                        const Bytes& challenge, const Bytes& dhv);

// R/R2 = HMAC-H(K, M).
Bytes compute_response(CryptoProvider& crypto, const Bytes& key,
                       const TranscriptParams& params);

// ---------------------------------------------------------------------------
// Policy and algorithm selection / downgrade protection
// ---------------------------------------------------------------------------

struct Policy {
  // Hashes the gateway is willing to accept, strongest-first preference is
  // derived from the identifier order (SHA-512 > SHA-384 > SHA-256).
  std::vector<HashId> allowed_hashes = {HashId::Sha256, HashId::Sha384,
                                        HashId::Sha512};
  // Minimum accepted hash identifier; raise to Sha384/Sha512 to forbid the
  // weaker SHA-256 during negotiation.
  HashId min_hash = HashId::Sha256;
  // DH groups the gateway is willing to accept.  The RFC 7919 FFDHE groups
  // are all non-NULL; NULL is intentionally absent.
  std::vector<DhGroupId> allowed_dh_groups = {
      DhGroupId::Ffdhe2048, DhGroupId::Ffdhe3072, DhGroupId::Ffdhe4096,
      DhGroupId::Ffdhe6144, DhGroupId::Ffdhe8192};
  // When false (secure default) an AUTH_Negotiate that only proposes the
  // NULL DH group is rejected as a downgrade attack.
  bool allow_null_dh = false;
  // Mandatory bidirectional authentication: AUTH_Reply must carry
  // cvalid == 1 and a fresh C2 distinct from C1.
  bool require_mutual = true;
  // Strict seqnum monotonicity across Challenge(seqnum s1) and
  // Reply(seqnum s2): s2 must be strictly greater than s1.  The HMAC
  // transcript binds the seqnum regardless of this flag.
  bool require_seqnum_increase = true;
};

struct AlgorithmSelection {
  HashId hash;
  DhGroupId dh_group;
};

// Intersects the Negotiate offers with @policy and selects the strongest
// mutually acceptable pair.  Returns NullDhForbidden / UnsupportedDhGroup /
// UnsupportedHash on downgrade or policy mismatch.
Result<AlgorithmSelection> select_algorithms(const NegotiateMessage& negotiate,
                                              const Policy& policy);

struct NqnPair {
  std::string host;
  std::string controller;
};

enum class SessionState {
  Idle,          // no Negotiate processed
  ChallengeSent, // Negotiate accepted, AUTH_Challenge emitted
  ReplyAccepted, // AUTH_Reply verified, AUTH_Success1 emitted
  Authenticated, // AUTH_Success2 received (controller side: handshake done)
  Failed,        // terminal authentication/protocol failure
};

const char* session_state_string(SessionState state);

// Sequence-number source for locally generated messages.  Deterministic
// implementations are used by tests; the default software provider supplies
// randomness-backed values through the session constructor helper.
using SeqNumSource = std::function<std::uint32_t()>;
using TidSource = std::function<std::uint16_t()>;

struct ControllerConfig {
  NqnPair nqns;
  Policy policy;
  SeqNumSource seqnum_source; // if empty, a random monotonic source is used
};

// ---------------------------------------------------------------------------
// Controller (storage gateway) side state machine
//
//   host -> Controller: AUTH_Negotiate
//   Controller -> host: AUTH_Challenge   (C1, selected algos, DH public, s1)
//   host -> Controller: AUTH_Reply       (R over C1, host DH public, C2, s2)
//   Controller -> host: AUTH_Success1    (R2 over C2, controller key)
//   host -> Controller: AUTH_Success2     (final acknowledgement)
//
// Every inbound message is bound to the negotiated t_id and the fixed
// state order; duplicate/replayed/out-of-order messages are rejected.
// ---------------------------------------------------------------------------
class ControllerAuthSession {
public:
  ControllerAuthSession(CryptoProvider& crypto, ControllerConfig config);

  // Processes AUTH_Negotiate and returns the serialized AUTH_Challenge.
  Result<Bytes> on_negotiate(const Bytes& message);

  // Processes AUTH_Reply: verifies R with @host_key (constant time),
  // enforces the mutual policy (cvalid/C2 freshness), derives dhv and
  // returns the serialized AUTH_Success1 carrying R2 computed with
  // @controller_key.  @controller_key may be empty when the policy does
  // not require mutual authentication.
  Result<Bytes> on_reply(const Bytes& message, const Bytes& host_key,
                         const Bytes& controller_key);

  // Processes the final AUTH_Success2.
  Status on_success2(const Bytes& message);

  // Processes an inbound AUTH_Failure1/2 and moves the session to Failed.
  Status on_failure(const Bytes& message);

  SessionState state() const { return state_; }
  Error last_error() const { return last_error_; }
  const std::string& last_error_message() const { return last_message_; }
  const NegotiateMessage& negotiate() const { return negotiate_; }
  const ChallengeMessage& challenge() const { return challenge_; }
  const ReplyMessage& reply() const { return reply_; }
  std::uint16_t t_id() const { return tid_; }

private:
  void fail(Error code, std::string message);
  Status check_tid_and_state(MsgType expected_stage,
                              std::uint16_t message_tid) const;

  CryptoProvider& crypto_;
  ControllerConfig config_;
  SessionState state_ = SessionState::Idle;
  Error last_error_ = Error::Ok;
  std::string last_message_;

  NegotiateMessage negotiate_;
  ChallengeMessage challenge_;
  ReplyMessage reply_;
  AlgorithmSelection selection_{HashId::Sha256, DhGroupId::Null};

  std::uint16_t tid_ = 0;
  std::uint8_t sc_c_ = 0;
  std::uint32_t challenge_seqnum_ = 0; // s1
  std::uint32_t reply_seqnum_ = 0;     // s2

  Bytes controller_private_; // DH private scalar (non-NULL group)
  Bytes controller_dhv_;    // cached shared secret
  Bytes c1_;
  Bytes c2_;
};

// ---------------------------------------------------------------------------
// Host (initiator) side reference state machine.  It drives the same wire
// protocol with the library codec/crypto and additionally verifies R2 in
// AUTH_Success1 before emitting AUTH_Success2 — the host-side half of the
// mutual handshake used by the end-to-end tests and by initiator embedders.
// ---------------------------------------------------------------------------
struct HostConfig {
  NqnPair nqns;
  std::vector<HashId> offered_hashes = {HashId::Sha256, HashId::Sha384,
                                        HashId::Sha512};
  std::vector<DhGroupId> offered_dh_groups = {
      DhGroupId::Null, DhGroupId::Ffdhe2048, DhGroupId::Ffdhe3072,
      DhGroupId::Ffdhe4096, DhGroupId::Ffdhe6144, DhGroupId::Ffdhe8192};
  std::uint8_t sc_c = 0;
  bool mutual = true;
  TidSource tid_source;   // if empty, t_id starts at 0x1000 and increments
  SeqNumSource seq_source; // if empty, a deterministic counter is used
};

class HostAuthSession {
public:
  HostAuthSession(CryptoProvider& crypto, HostConfig config);

  // Builds the AUTH_Negotiate for this transaction.
  Bytes build_negotiate();
  std::uint16_t negotiated_tid() const { return tid_; }

  // Processes AUTH_Challenge and returns the serialized AUTH_Reply.
  Result<Bytes> on_challenge(const Bytes& message, const Bytes& host_key);

  // Verifies R2 in AUTH_Success1 with @controller_key (rvalid must be set
  // in mutual mode) and returns the serialized AUTH_Success2.
  Result<Bytes> on_success1(const Bytes& message,
                            const Bytes& controller_key);

  Status on_failure(const Bytes& message);
  SessionState state() const { return state_; }
  Error last_error() const { return last_error_; }
  const std::string& last_error_message() const { return last_message_; }
  const ReplyMessage& reply() const { return reply_; }

private:
  void fail(Error code, std::string message);
  std::uint32_t next_seqnum();
  std::uint16_t next_tid();

  CryptoProvider& crypto_;
  HostConfig config_;
  SessionState state_ = SessionState::Idle;
  Error last_error_ = Error::Ok;
  std::string last_message_;

  std::uint16_t tid_ = 0;
  std::uint32_t seq_counter_ = 0x0100;
  ChallengeMessage challenge_;
  ReplyMessage reply_;

  Bytes host_private_;
  Bytes host_dhv_;
  Bytes c1_;
  Bytes c2_;
  std::uint32_t s1_ = 0;
  std::uint32_t s2_ = 0;
};

} // namespace nvme_dhchap
