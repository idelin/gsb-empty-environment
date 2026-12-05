#ifndef EAP_POTP_EAP_POTP_HPP
#define EAP_POTP_EAP_POTP_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace eap_potp {

using Bytes = std::vector<std::uint8_t>;
using RandomBytesSource = std::function<Bytes(std::size_t)>;

inline constexpr std::uint8_t kFrameVersion = 1;
inline constexpr std::size_t kMacSize = 32;
inline constexpr std::size_t kMskSize = 64;
inline constexpr std::size_t kEmskSize = 64;

enum class FrameState : std::uint8_t {
  Challenge = 1,
  Response = 2,
  Success = 3,
  Failure = 4,
  Notification = 5,
};

enum class AttributeType : std::uint16_t {
  Version = 0x0001,
  Otp = 0x0003,
  UserIdentifier = 0x0009,
  Counter = 0x000c,
  SNonce = 0x0101,
  PNonce = 0x0102,
  NextOtp = 0x0103,
  Mac = 0x0104,
  ChannelBinding = 0x0105,
  SessionId = 0x0106,
  IterationCount = 0x0107,
  ErrorInfo = 0x0108,
};

enum class ErrorCode : std::uint32_t {
  None = 0,
  MalformedFrame = 1,
  UnsupportedVersion = 2,
  MissingAttribute = 3,
  DuplicateAttribute = 4,
  UnknownSession = 5,
  InvalidState = 6,
  InvalidNonce = 7,
  InvalidCounter = 8,
  InvalidIteration = 9,
  OtpMismatch = 10,
  CounterReplayed = 11,
  CounterOutsideWindow = 12,
  ResyncRequired = 13,
  ResyncPairInvalid = 14,
  MacMismatch = 15,
  ServerMacMismatch = 16,
  ChannelBindingMismatch = 17,
  TokenLocked = 18,
  AlreadyAuthenticated = 19,
  UnknownUser = 20,
  SessionMismatch = 21,
  CounterMismatch = 22,
  CodecError = 23,
  AuthenticationFailed = 24,
  InvalidArgument = 25,
};

struct FrameFlags {
  bool long_length = false;
  bool more_fragments = false;
  bool resync = false;

  static constexpr std::uint8_t kLongLength = 0x01;  // L: 32-bit TLV length
  static constexpr std::uint8_t kMoreFragments = 0x02;  // M: fragment continuation
  static constexpr std::uint8_t kResynchronization = 0x04;  // S: resync exchange

  std::uint8_t bits() const noexcept;
  static FrameFlags fromBits(std::uint8_t bits) noexcept;
};

struct Attribute {
  AttributeType type = AttributeType::Version;
  Bytes value;
};

struct Frame {
  std::uint8_t version = kFrameVersion;
  FrameFlags flags{};
  FrameState state = FrameState::Challenge;
  std::vector<Attribute> attributes;
};

class EapPotpError : public std::runtime_error {
 public:
  explicit EapPotpError(const std::string& message) : std::runtime_error(message) {}
};

class FrameCodecError : public EapPotpError {
 public:
  explicit FrameCodecError(const std::string& message) : EapPotpError(message) {}
};

class TokenStoreError : public EapPotpError {
 public:
  explicit TokenStoreError(const std::string& message) : EapPotpError(message) {}
};

std::string_view frameStateName(FrameState state);
std::string_view attributeTypeName(AttributeType type);
std::string_view errorCodeName(ErrorCode code);

Bytes defaultRandomBytes(std::size_t length);

Bytes sha256Digest(const Bytes& data);
Bytes hmacSha256(const Bytes& key, const Bytes& message);
bool constantTimeEquals(const Bytes& left, const Bytes& right);
bool constantTimeEquals(std::string_view left, std::string_view right);

Bytes encodeBe16(std::uint16_t value);
Bytes encodeBe32(std::uint32_t value);
Bytes encodeBe64(std::uint64_t value);
std::uint16_t readBe16(const Bytes& data, std::size_t offset = 0);
std::uint32_t readBe32(const Bytes& data, std::size_t offset = 0);
std::uint64_t readBe64(const Bytes& data, std::size_t offset = 0);

Bytes bytesFromText(std::string_view text);
std::string textFromBytes(const Bytes& data);

Bytes encodeFrame(const Frame& frame);
Frame decodeFrame(const Bytes& wire);

std::string generateHotpOtp(const Bytes& seed, std::uint64_t counter,
                           std::uint32_t digits = 8);
bool verifyHotpOtp(const Bytes& seed, std::uint64_t counter,
                    std::string_view otp, std::uint32_t digits = 8);

struct ChannelBinding {
  std::string nas_identifier;

  Bytes encode() const;
  static ChannelBinding decode(const Bytes& value);
};

struct KeyContext {
  std::string user_identifier;
  Bytes server_nonce;
  Bytes peer_nonce;
  Bytes session_id;
  std::uint64_t counter = 0;
  std::uint32_t iteration_count = 1;
};

struct KeyBundle {
  Bytes server_mac_key;
  Bytes client_mac_key;
  Bytes session_seed;
};

KeyBundle deriveKeyBundle(std::string_view otp, const KeyContext& context,
                         std::uint32_t prf_iterations);

struct SessionKeys {
  Bytes msk;
  Bytes emsk;
  Bytes session_id;
  std::uint64_t consumed_counter = 0;
};

SessionKeys deriveSessionKeys(const std::vector<KeyBundle>& bundles,
                              const KeyContext& context);

Bytes computeFrameMac(const Bytes& key, std::string_view purpose,
                      const Frame& frame);

struct GatewayConfig {
  std::uint32_t otp_digits = 8;
  std::uint32_t prf_iterations = 1;
  std::uint32_t minimum_iterations = 1;
  std::uint32_t maximum_iterations = 10000;
  std::uint32_t lookahead_window = 4;
  std::uint32_t lock_threshold = 5;
  std::size_t nonce_length = 32;
  std::size_t session_id_length = 16;
};

struct TokenCredential {
  std::string user_identifier;
  Bytes seed;
  std::uint64_t counter = 1;
  std::uint32_t otp_digits = 8;
};

struct TokenRecord {
  std::string user_identifier;
  Bytes seed;
  std::uint64_t last_counter = 0;
  std::uint32_t otp_digits = 8;
  std::uint32_t lookahead_window = 4;
  std::uint32_t lock_threshold = 5;
  std::uint32_t failure_count = 0;
  bool locked = false;
};

class TokenStore {
 public:
  TokenRecord& provision(std::string user_identifier, Bytes seed,
                         std::uint64_t last_counter,
                         const GatewayConfig& config);

  const TokenRecord* find(const std::string& user_identifier) const;
  TokenRecord* findMutable(const std::string& user_identifier);

  bool commitSuccess(const std::string& user_identifier,
                     std::uint64_t consumed_counter);
  void recordFailure(const std::string& user_identifier);
  void unlock(const std::string& user_identifier);

  Bytes serialize() const;
  static TokenStore deserialize(const Bytes& data);

 private:
  std::map<std::string, TokenRecord> records_;
};

struct ServerOutcome {
  Frame frame;
  ErrorCode error = ErrorCode::None;
  bool authenticated = false;
  bool resync_requested = false;
  SessionKeys keys;
};

class GatewayServer {
 public:
  GatewayServer(TokenStore& store, GatewayConfig config = GatewayConfig{},
                RandomBytesSource random = defaultRandomBytes);
  ~GatewayServer();

  Frame start(const std::string& user_identifier);
  ServerOutcome handle(const Frame& frame, std::string_view outer_nas_identifier);
  ServerOutcome handleWire(const Bytes& wire,
                           std::string_view outer_nas_identifier);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

struct ClientOutcome {
  ErrorCode error = ErrorCode::None;
  std::optional<Frame> reply;
  bool server_authenticated = false;
  bool authenticated = false;
  SessionKeys keys;
};

class TokenPeer {
 public:
  TokenPeer(TokenCredential credential, std::string nas_identifier,
             GatewayConfig config = GatewayConfig{},
             RandomBytesSource random = defaultRandomBytes);
  ~TokenPeer();

  void setCounter(std::uint64_t counter);
  std::uint64_t counter() const;
  ClientOutcome handle(const Frame& frame);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace eap_potp

#endif
