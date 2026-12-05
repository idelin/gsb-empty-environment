#include "eap_potp/eap_potp.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <random>
#include <utility>

namespace eap_potp {

namespace {

constexpr std::string_view kPurposeServerChallenge =
    "eap-potp/v1/server-challenge-mac";
constexpr std::string_view kPurposeClientResponse =
    "eap-potp/v1/client-response-mac";
constexpr std::string_view kPurposeServerSuccess =
    "eap-potp/v1/server-success-mac";

void appendBytes(Bytes& output, const Bytes& value) {
  output.insert(output.end(), value.begin(), value.end());
}

void appendRaw(Bytes& output, const char* value, std::size_t length) {
  output.insert(output.end(), reinterpret_cast<const std::uint8_t*>(value),
                reinterpret_cast<const std::uint8_t*>(value) + length);
}

Bytes concatenate(const Bytes& left, const Bytes& right) {
  Bytes result;
  result.reserve(left.size() + right.size());
  appendBytes(result, left);
  appendBytes(result, right);
  return result;
}

Bytes labeledContext(std::string_view label, const Bytes& context) {
  Bytes result = bytesFromText(label);
  appendBytes(result, context);
  return result;
}

void validateGatewayConfig(const GatewayConfig& config) {
  if (config.otp_digits < 6 || config.otp_digits > 9) {
    throw EapPotpError("OTP digits must be between 6 and 9");
  }
  if (config.minimum_iterations == 0 ||
      config.maximum_iterations < config.minimum_iterations) {
    throw EapPotpError("invalid PRF iteration policy");
  }
  if (config.prf_iterations < config.minimum_iterations ||
      config.prf_iterations > config.maximum_iterations) {
    throw EapPotpError("default PRF iterations are outside policy");
  }
  if (config.lookahead_window == 0 || config.lock_threshold == 0) {
    throw EapPotpError("window and lock threshold must be positive");
  }
  if (config.nonce_length < 16 || config.session_id_length < 8) {
    throw EapPotpError("nonce and session identifiers are too short");
  }
}

class Sha256 {
 public:
  Sha256() {
    state_[0] = 0x6a09e667U;
    state_[1] = 0xbb67ae85U;
    state_[2] = 0x3c6ef372U;
    state_[3] = 0xa54ff53aU;
    state_[4] = 0x510e527fU;
    state_[5] = 0x9b05688cU;
    state_[6] = 0x1f83d9abU;
    state_[7] = 0x5be0cd19U;
  }

  void update(const std::uint8_t* data, std::size_t length) {
    for (std::size_t i = 0; i < length; ++i) {
      buffer_[buffer_length_++] = data[i];
      if (buffer_length_ == 64) {
        transform(buffer_.data());
        buffer_length_ = 0;
      }
    }
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;
  }

  Bytes finish() {
    Bytes digest(32);
    buffer_[buffer_length_++] = 0x80U;
    if (buffer_length_ > 56) {
      while (buffer_length_ < 64) {
        buffer_[buffer_length_++] = 0;
      }
      transform(buffer_.data());
      buffer_length_ = 0;
    }
    while (buffer_length_ < 56) {
      buffer_[buffer_length_++] = 0;
    }
    for (int i = 7; i >= 0; --i) {
      buffer_[buffer_length_++] =
          static_cast<std::uint8_t>(bit_length_ >> (i * 8));
    }
    transform(buffer_.data());

    for (std::uint32_t i = 0; i < 8; ++i) {
      digest[i * 4] = static_cast<std::uint8_t>(state_[i] >> 24);
      digest[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
      digest[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
      digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    return digest;
  }

 private:
  static std::uint32_t rotateRight(std::uint32_t value, std::uint32_t bits) {
    return (value >> bits) | (value << (32U - bits));
  }

  void transform(const std::uint8_t* block) {
    static constexpr std::array<std::uint32_t, 64> kRoundConstants = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

    std::array<std::uint32_t, 64> words{};
    for (std::uint32_t i = 0; i < 16; ++i) {
      words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                 (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                 (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                 static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (std::uint32_t i = 16; i < 64; ++i) {
      const std::uint32_t sigma0 =
          rotateRight(words[i - 15], 7) ^ rotateRight(words[i - 15], 18) ^
          (words[i - 15] >> 3);
      const std::uint32_t sigma1 =
          rotateRight(words[i - 2], 17) ^ rotateRight(words[i - 2], 19) ^
          (words[i - 2] >> 10);
      words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::uint32_t i = 0; i < 64; ++i) {
      const std::uint32_t sum1 =
          rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
      const std::uint32_t choice = (e & f) ^ (~e & g);
      const std::uint32_t temporary1 = h + sum1 + choice +
                                      kRoundConstants[i] + words[i];
      const std::uint32_t sum0 =
          rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
      const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temporary2 = sum0 + majority;

      h = g;
      g = f;
      f = e;
      e = d + temporary1;
      d = c;
      c = b;
      b = a;
      a = temporary1 + temporary2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<std::uint32_t, 8> state_{};
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_length_ = 0;
  std::uint64_t bit_length_ = 0;
};

Bytes hkdfExpand(const Bytes& pseudo_random_key, std::string_view info,
                 std::size_t output_length) {
  Bytes output;
  Bytes previous;
  std::uint8_t counter = 1;
  while (output.size() < output_length) {
    Bytes message = previous;
    appendBytes(message, bytesFromText(info));
    message.push_back(counter);
    previous = hmacSha256(pseudo_random_key, message);
    const std::size_t take =
        std::min(previous.size(), output_length - output.size());
    output.insert(output.end(), previous.begin(),
                  previous.begin() + static_cast<std::ptrdiff_t>(take));
    ++counter;
  }
  return output;
}

const Attribute* findAttribute(const Frame& frame, AttributeType type) {
  for (const Attribute& attribute : frame.attributes) {
    if (attribute.type == type) {
      return &attribute;
    }
  }
  return nullptr;
}

ErrorCode validateFrameAttributes(
    const Frame& frame, std::initializer_list<AttributeType> required) {
  std::map<AttributeType, std::size_t> counts;
  for (const Attribute& attribute : frame.attributes) {
    if (++counts[attribute.type] > 1) {
      return ErrorCode::DuplicateAttribute;
    }
  }
  for (AttributeType type : required) {
    if (counts.find(type) == counts.end()) {
      return ErrorCode::MissingAttribute;
    }
  }
  return ErrorCode::None;
}

Frame makeFailureFrame(const Bytes& session_id, ErrorCode code) {
  Frame frame;
  frame.state = FrameState::Failure;
  if (!session_id.empty()) {
    frame.attributes.push_back({AttributeType::SessionId, session_id});
  }
  frame.attributes.push_back({AttributeType::Version, Bytes{kFrameVersion}});
  frame.attributes.push_back(
      {AttributeType::ErrorInfo, encodeBe32(static_cast<std::uint32_t>(code))});
  return frame;
}

}  // namespace

std::uint8_t FrameFlags::bits() const noexcept {
  return static_cast<std::uint8_t>(
      (long_length ? kLongLength : 0) |
      (more_fragments ? kMoreFragments : 0) |
      (resync ? kResynchronization : 0));
}

FrameFlags FrameFlags::fromBits(std::uint8_t bits) noexcept {
  return FrameFlags{
      (bits & kLongLength) != 0,
      (bits & kMoreFragments) != 0,
      (bits & kResynchronization) != 0,
  };
}

std::string_view frameStateName(FrameState state) {
  switch (state) {
    case FrameState::Challenge: return "Challenge";
    case FrameState::Response: return "Response";
    case FrameState::Success: return "Success";
    case FrameState::Failure: return "Failure";
    case FrameState::Notification: return "Notification";
  }
  return "Unknown";
}

std::string_view attributeTypeName(AttributeType type) {
  switch (type) {
    case AttributeType::Version: return "Version";
    case AttributeType::Otp: return "OTP";
    case AttributeType::UserIdentifier: return "User-Identifier";
    case AttributeType::Counter: return "Counter";
    case AttributeType::SNonce: return "SNonce";
    case AttributeType::PNonce: return "PNonce";
    case AttributeType::NextOtp: return "Next-OTP";
    case AttributeType::Mac: return "MAC";
    case AttributeType::ChannelBinding: return "Channel-Binding";
    case AttributeType::SessionId: return "Session-ID";
    case AttributeType::IterationCount: return "Iteration-Count";
    case AttributeType::ErrorInfo: return "Error-Info";
  }
  return "Unknown";
}

std::string_view errorCodeName(ErrorCode code) {
  switch (code) {
    case ErrorCode::None: return "None";
    case ErrorCode::MalformedFrame: return "MalformedFrame";
    case ErrorCode::UnsupportedVersion: return "UnsupportedVersion";
    case ErrorCode::MissingAttribute: return "MissingAttribute";
    case ErrorCode::DuplicateAttribute: return "DuplicateAttribute";
    case ErrorCode::UnknownSession: return "UnknownSession";
    case ErrorCode::InvalidState: return "InvalidState";
    case ErrorCode::InvalidNonce: return "InvalidNonce";
    case ErrorCode::InvalidCounter: return "InvalidCounter";
    case ErrorCode::InvalidIteration: return "InvalidIteration";
    case ErrorCode::OtpMismatch: return "OtpMismatch";
    case ErrorCode::CounterReplayed: return "CounterReplayed";
    case ErrorCode::CounterOutsideWindow: return "CounterOutsideWindow";
    case ErrorCode::ResyncRequired: return "ResyncRequired";
    case ErrorCode::ResyncPairInvalid: return "ResyncPairInvalid";
    case ErrorCode::MacMismatch: return "MacMismatch";
    case ErrorCode::ServerMacMismatch: return "ServerMacMismatch";
    case ErrorCode::ChannelBindingMismatch: return "ChannelBindingMismatch";
    case ErrorCode::TokenLocked: return "TokenLocked";
    case ErrorCode::AlreadyAuthenticated: return "AlreadyAuthenticated";
    case ErrorCode::UnknownUser: return "UnknownUser";
    case ErrorCode::SessionMismatch: return "SessionMismatch";
    case ErrorCode::CounterMismatch: return "CounterMismatch";
    case ErrorCode::CodecError: return "CodecError";
    case ErrorCode::AuthenticationFailed: return "AuthenticationFailed";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
  }
  return "Unknown";
}

Bytes defaultRandomBytes(std::size_t length) {
  Bytes result(length);
  std::random_device device;
  std::mt19937_64 generator(
      device() ^ static_cast<std::uint64_t>(
                     std::chrono::steady_clock::now().time_since_epoch().count()));
  for (std::uint8_t& byte : result) {
    byte = static_cast<std::uint8_t>(generator() & 0xffU);
  }
  return result;
}

Bytes sha256Digest(const Bytes& data) {
  Sha256 hasher;
  if (!data.empty()) {
    hasher.update(data.data(), data.size());
  }
  return hasher.finish();
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
  Bytes normalized_key = key;
  if (normalized_key.size() > 64) {
    normalized_key = sha256Digest(normalized_key);
  }
  normalized_key.resize(64, 0);

  Bytes ipad(64);
  Bytes opad(64);
  for (std::size_t i = 0; i < 64; ++i) {
    ipad[i] = normalized_key[i] ^ 0x36U;
    opad[i] = normalized_key[i] ^ 0x5cU;
  }

  Bytes inner_message = concatenate(ipad, message);
  Bytes inner_digest = sha256Digest(inner_message);
  Bytes outer_message = concatenate(opad, inner_digest);
  return sha256Digest(outer_message);
}

bool constantTimeEquals(const Bytes& left, const Bytes& right) {
  if (left.size() != right.size()) {
    return false;
  }
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < left.size(); ++i) {
    difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
  }
  return difference == 0;
}

bool constantTimeEquals(std::string_view left, std::string_view right) {
  if (left.size() != right.size()) {
    return false;
  }
  std::uint8_t difference = 0;
  for (std::size_t i = 0; i < left.size(); ++i) {
    difference |= static_cast<std::uint8_t>(
        static_cast<unsigned char>(left[i]) ^
        static_cast<unsigned char>(right[i]));
  }
  return difference == 0;
}

Bytes encodeBe16(std::uint16_t value) {
  return {static_cast<std::uint8_t>(value >> 8),
          static_cast<std::uint8_t>(value)};
}

Bytes encodeBe32(std::uint32_t value) {
  return {static_cast<std::uint8_t>(value >> 24),
          static_cast<std::uint8_t>(value >> 16),
          static_cast<std::uint8_t>(value >> 8),
          static_cast<std::uint8_t>(value)};
}

Bytes encodeBe64(std::uint64_t value) {
  return {static_cast<std::uint8_t>(value >> 56),
          static_cast<std::uint8_t>(value >> 48),
          static_cast<std::uint8_t>(value >> 40),
          static_cast<std::uint8_t>(value >> 32),
          static_cast<std::uint8_t>(value >> 24),
          static_cast<std::uint8_t>(value >> 16),
          static_cast<std::uint8_t>(value >> 8),
          static_cast<std::uint8_t>(value)};
}

std::uint16_t readBe16(const Bytes& data, std::size_t offset) {
  if (offset + 2 > data.size()) {
    throw FrameCodecError("truncated uint16");
  }
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[offset]) << 8) |
                                   data[offset + 1]);
}

std::uint32_t readBe32(const Bytes& data, std::size_t offset) {
  if (offset + 4 > data.size()) {
    throw FrameCodecError("truncated uint32");
  }
  return (static_cast<std::uint32_t>(data[offset]) << 24) |
         (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 8) |
         static_cast<std::uint32_t>(data[offset + 3]);
}

std::uint64_t readBe64(const Bytes& data, std::size_t offset) {
  if (offset + 8 > data.size()) {
    throw FrameCodecError("truncated uint64");
  }
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value = (value << 8) | data[offset + i];
  }
  return value;
}

Bytes bytesFromText(std::string_view text) {
  return Bytes(text.begin(), text.end());
}

std::string textFromBytes(const Bytes& data) {
  return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

Bytes encodeFrame(const Frame& frame) {
  if (frame.attributes.size() > std::numeric_limits<std::uint16_t>::max()) {
    throw FrameCodecError("too many attributes");
  }
  Bytes wire;
  appendRaw(wire, "EPP1", 4);
  wire.push_back(frame.version);
  wire.push_back(frame.flags.bits());
  wire.push_back(static_cast<std::uint8_t>(frame.state));
  appendBytes(wire, encodeBe16(static_cast<std::uint16_t>(frame.attributes.size())));

  for (const Attribute& attribute : frame.attributes) {
    appendBytes(wire, encodeBe16(static_cast<std::uint16_t>(attribute.type)));
    if (frame.flags.long_length) {
      if (attribute.value.size() >
          std::numeric_limits<std::uint32_t>::max()) {
        throw FrameCodecError("attribute value is too large");
      }
      appendBytes(wire,
                  encodeBe32(static_cast<std::uint32_t>(attribute.value.size())));
    } else {
      if (attribute.value.size() >
          std::numeric_limits<std::uint16_t>::max()) {
        throw FrameCodecError("attribute value requires L flag");
      }
      appendBytes(wire,
                  encodeBe16(static_cast<std::uint16_t>(attribute.value.size())));
    }
    appendBytes(wire, attribute.value);
  }
  return wire;
}

Frame decodeFrame(const Bytes& wire) {
  if (wire.size() < 9 || std::string_view(reinterpret_cast<const char*>(wire.data()), 4) !=
                            std::string_view("EPP1", 4)) {
    throw FrameCodecError("invalid EAP-POTP frame magic or length");
  }
  Frame frame;
  frame.version = wire[4];
  if (frame.version != kFrameVersion) {
    throw FrameCodecError("unsupported EAP-POTP frame version");
  }
  frame.flags = FrameFlags::fromBits(wire[5]);
  const std::uint8_t state_code = wire[6];
  if (state_code < static_cast<std::uint8_t>(FrameState::Challenge) ||
      state_code > static_cast<std::uint8_t>(FrameState::Notification)) {
    throw FrameCodecError("unknown frame state");
  }
  frame.state = static_cast<FrameState>(state_code);

  std::size_t offset = 7;
  const std::uint16_t attribute_count = readBe16(wire, offset);
  offset += 2;
  for (std::uint16_t index = 0; index < attribute_count; ++index) {
    const AttributeType type = static_cast<AttributeType>(readBe16(wire, offset));
    offset += 2;
    std::size_t length = 0;
    if (frame.flags.long_length) {
      length = readBe32(wire, offset);
      offset += 4;
    } else {
      length = readBe16(wire, offset);
      offset += 2;
    }
    if (length > wire.size() - offset) {
      throw FrameCodecError("attribute value exceeds frame");
    }
    Attribute attribute;
    attribute.type = type;
    attribute.value.assign(wire.begin() + static_cast<std::ptrdiff_t>(offset),
                            wire.begin() +
                                static_cast<std::ptrdiff_t>(offset + length));
    frame.attributes.push_back(std::move(attribute));
    offset += length;
  }
  if (offset != wire.size()) {
    throw FrameCodecError("trailing bytes after EAP-POTP frame");
  }
  return frame;
}

std::string generateHotpOtp(const Bytes& seed, std::uint64_t counter,
                           std::uint32_t digits) {
  if (digits == 0) {
    digits = 8;
  }
  const Bytes counter_bytes = encodeBe64(counter);
  const Bytes mac = hmacSha256(seed, counter_bytes);
  const std::size_t offset = mac.back() & 0x0fU;
  const std::uint32_t binary =
      (static_cast<std::uint32_t>(mac[offset] & 0x7fU) << 24) |
      (static_cast<std::uint32_t>(mac[offset + 1]) << 16) |
      (static_cast<std::uint32_t>(mac[offset + 2]) << 8) |
      static_cast<std::uint32_t>(mac[offset + 3]);

  std::uint64_t modulus = 1;
  for (std::uint32_t i = 0; i < digits; ++i) {
    modulus *= 10U;
  }
  const std::string code = std::to_string(static_cast<std::uint64_t>(binary) % modulus);
  if (code.size() >= digits) {
    return code;
  }
  return std::string(digits - code.size(), '0') + code;
}

bool verifyHotpOtp(const Bytes& seed, std::uint64_t counter,
                   std::string_view otp, std::uint32_t digits) {
  const std::string expected = generateHotpOtp(seed, counter, digits);
  return constantTimeEquals(otp, expected);
}

Bytes ChannelBinding::encode() const {
  return bytesFromText(nas_identifier);
}

ChannelBinding ChannelBinding::decode(const Bytes& value) {
  return ChannelBinding{textFromBytes(value)};
}

namespace {

Bytes encodeKeyContext(const KeyContext& context) {
  Bytes message;
  appendBytes(message, encodeBe16(static_cast<std::uint16_t>(
                          context.user_identifier.size())));
  appendBytes(message, bytesFromText(context.user_identifier));
  appendBytes(message, encodeBe32(static_cast<std::uint32_t>(
                          context.server_nonce.size())));
  appendBytes(message, context.server_nonce);
  appendBytes(message, encodeBe32(static_cast<std::uint32_t>(
                          context.peer_nonce.size())));
  appendBytes(message, context.peer_nonce);
  appendBytes(message, encodeBe32(static_cast<std::uint32_t>(
                          context.session_id.size())));
  appendBytes(message, context.session_id);
  appendBytes(message, encodeBe64(context.counter));
  appendBytes(message, encodeBe32(context.iteration_count));
  return message;
}

}  // namespace

KeyBundle deriveKeyBundle(std::string_view otp, const KeyContext& context,
                         std::uint32_t prf_iterations) {
  Bytes root = hmacSha256(bytesFromText(otp),
                          bytesFromText("EAP-POTP/OTP-ROOT/v1"));
  for (std::uint32_t iteration = 0; iteration < prf_iterations; ++iteration) {
    Bytes chain_message = bytesFromText("EAP-POTP/PRF-ITERATION/v1");
    appendBytes(chain_message, encodeBe32(iteration));
    root = hmacSha256(root, chain_message);
  }

  const Bytes context_bytes = encodeKeyContext(context);
  KeyBundle bundle;
  bundle.server_mac_key = hmacSha256(
      root, labeledContext("EAP-POTP/server-mac-key/v1", context_bytes));
  bundle.client_mac_key = hmacSha256(
      root, labeledContext("EAP-POTP/client-mac-key/v1", context_bytes));
  bundle.session_seed = hmacSha256(
      root, labeledContext("EAP-POTP/session-seed/v1", context_bytes));
  return bundle;
}

SessionKeys deriveSessionKeys(const std::vector<KeyBundle>& bundles,
                             const KeyContext& context) {
  if (bundles.empty()) {
    throw EapPotpError("cannot derive session keys without OTP key bundles");
  }

  Bytes combined_seed = bundles.front().session_seed;
  for (std::size_t i = 1; i < bundles.size(); ++i) {
    combined_seed = hmacSha256(
        combined_seed,
        labeledContext("EAP-POTP/resync-combine/v1", bundles[i].session_seed));
  }

  SessionKeys keys;
  keys.msk = hkdfExpand(combined_seed, "EAP-POTP/MSK/v1", kMskSize);
  keys.emsk = hkdfExpand(combined_seed, "EAP-POTP/EMSK/v1", kEmskSize);
  keys.session_id = context.session_id;
  return keys;
}

Bytes computeFrameMac(const Bytes& key, std::string_view purpose,
                      const Frame& frame) {
  Frame mac_frame = frame;
  mac_frame.attributes.erase(
      std::remove_if(mac_frame.attributes.begin(), mac_frame.attributes.end(),
                     [](const Attribute& attribute) {
                       return attribute.type == AttributeType::Mac;
                     }),
      mac_frame.attributes.end());
  const Bytes transcript = encodeFrame(mac_frame);
  Bytes message = bytesFromText(purpose);
  appendBytes(message, encodeBe64(transcript.size()));
  appendBytes(message, transcript);
  return hmacSha256(key, message);
}

TokenRecord& TokenStore::provision(std::string user_identifier, Bytes seed,
                                   std::uint64_t last_counter,
                                   const GatewayConfig& config) {
  TokenRecord record;
  record.user_identifier = user_identifier;
  record.seed = std::move(seed);
  record.last_counter = last_counter;
  record.otp_digits = config.otp_digits;
  record.lookahead_window = config.lookahead_window;
  record.lock_threshold = config.lock_threshold;
  records_[user_identifier] = std::move(record);
  return records_[user_identifier];
}

const TokenRecord* TokenStore::find(
    const std::string& user_identifier) const {
  const auto iterator = records_.find(user_identifier);
  return iterator == records_.end() ? nullptr : &iterator->second;
}

TokenRecord* TokenStore::findMutable(const std::string& user_identifier) {
  const auto iterator = records_.find(user_identifier);
  return iterator == records_.end() ? nullptr : &iterator->second;
}

bool TokenStore::commitSuccess(const std::string& user_identifier,
                               std::uint64_t consumed_counter) {
  TokenRecord* record = findMutable(user_identifier);
  if (record == nullptr) {
    return false;
  }
  record->last_counter = std::max(record->last_counter, consumed_counter);
  record->failure_count = 0;
  record->locked = false;
  return true;
}

void TokenStore::recordFailure(const std::string& user_identifier) {
  TokenRecord* record = findMutable(user_identifier);
  if (record == nullptr || record->locked) {
    return;
  }
  ++record->failure_count;
  if (record->failure_count >= record->lock_threshold) {
    record->locked = true;
  }
}

void TokenStore::unlock(const std::string& user_identifier) {
  TokenRecord* record = findMutable(user_identifier);
  if (record != nullptr) {
    record->failure_count = 0;
    record->locked = false;
  }
}

Bytes TokenStore::serialize() const {
  Bytes data;
  appendRaw(data, "EPOTPTS1", 8);
  appendBytes(data, encodeBe32(1));
  appendBytes(data, encodeBe32(static_cast<std::uint32_t>(records_.size())));
  for (const auto& [user_identifier, record] : records_) {
    appendBytes(data,
                 encodeBe32(static_cast<std::uint32_t>(user_identifier.size())));
    appendBytes(data, bytesFromText(user_identifier));
    appendBytes(data, encodeBe32(static_cast<std::uint32_t>(record.seed.size())));
    appendBytes(data, record.seed);
    appendBytes(data, encodeBe64(record.last_counter));
    appendBytes(data, encodeBe32(record.otp_digits));
    appendBytes(data, encodeBe32(record.lookahead_window));
    appendBytes(data, encodeBe32(record.lock_threshold));
    appendBytes(data, encodeBe32(record.failure_count));
    data.push_back(record.locked ? 1 : 0);
  }
  return data;
}

TokenStore TokenStore::deserialize(const Bytes& data) {
  std::size_t offset = 0;
  auto require = [&](std::size_t length) {
    if (offset + length > data.size()) {
      throw TokenStoreError("truncated token store snapshot");
    }
  };
  require(8);
  if (std::string_view(reinterpret_cast<const char*>(data.data()), 8) !=
      std::string_view("EPOTPTS1", 8)) {
    throw TokenStoreError("invalid token store snapshot magic");
  }
  offset += 8;
  require(4);
  const std::uint32_t version = readBe32(data, offset);
  offset += 4;
  if (version != 1) {
    throw TokenStoreError("unsupported token store snapshot version");
  }
  require(4);
  const std::uint32_t record_count = readBe32(data, offset);
  offset += 4;

  TokenStore store;
  for (std::uint32_t i = 0; i < record_count; ++i) {
    require(4);
    const std::uint32_t user_length = readBe32(data, offset);
    offset += 4;
    require(user_length);
    const std::string user = textFromBytes(
        Bytes(data.begin() + static_cast<std::ptrdiff_t>(offset),
              data.begin() +
                  static_cast<std::ptrdiff_t>(offset + user_length)));
    offset += user_length;

    require(4);
    const std::uint32_t seed_length = readBe32(data, offset);
    offset += 4;
    require(seed_length);
    Bytes seed(data.begin() + static_cast<std::ptrdiff_t>(offset),
               data.begin() +
                   static_cast<std::ptrdiff_t>(offset + seed_length));
    offset += seed_length;

    require(8 + 4 * 4 + 1);
    TokenRecord record;
    record.user_identifier = user;
    record.seed = std::move(seed);
    record.last_counter = readBe64(data, offset);
    offset += 8;
    record.otp_digits = readBe32(data, offset);
    offset += 4;
    record.lookahead_window = readBe32(data, offset);
    offset += 4;
    record.lock_threshold = readBe32(data, offset);
    offset += 4;
    record.failure_count = readBe32(data, offset);
    offset += 4;
    record.locked = data[offset] != 0;
    offset += 1;
    store.records_[user] = std::move(record);
  }
  if (offset != data.size()) {
    throw TokenStoreError("trailing bytes in token store snapshot");
  }
  return store;
}

namespace {

enum class ServerPhase {
  AwaitFirstResponse,
  AwaitResyncResponse,
  AwaitClientProof,
  Authenticated,
  Failed,
};

struct ServerSession {
  Bytes session_id;
  Bytes server_nonce;
  Bytes peer_nonce;
  std::string user_identifier;
  std::uint32_t iterations = 1;
  std::uint64_t base_counter = 0;
  std::string base_otp;
  std::vector<KeyBundle> bundles;
  ServerPhase phase = ServerPhase::AwaitFirstResponse;
  Bytes request_digest;
  ServerOutcome cached_outcome;
  bool has_cached_outcome = false;
};

Frame baseChallengeFrame(const Bytes& session_id) {
  Frame frame;
  frame.state = FrameState::Challenge;
  frame.attributes.push_back({AttributeType::Version, Bytes{kFrameVersion}});
  frame.attributes.push_back({AttributeType::SessionId, session_id});
  return frame;
}

ServerOutcome rejectSession(ServerSession& session, ErrorCode code) {
  session.phase = ServerPhase::Failed;
  ServerOutcome outcome;
  outcome.error = code;
  outcome.frame = makeFailureFrame(session.session_id, code);
  return outcome;
}

ErrorCode parseIterationAttribute(const Frame& frame,
                                   const GatewayConfig& config,
                                   std::uint32_t* iterations) {
  const Attribute* attribute = findAttribute(frame, AttributeType::IterationCount);
  if (attribute == nullptr || attribute->value.size() != 4) {
    return ErrorCode::InvalidIteration;
  }
  *iterations = readBe32(attribute->value);
  if (*iterations < config.minimum_iterations ||
      *iterations > config.maximum_iterations) {
    return ErrorCode::InvalidIteration;
  }
  return ErrorCode::None;
}

}  // namespace

struct GatewayServer::Impl {
  TokenStore& store;
  GatewayConfig config;
  RandomBytesSource random_bytes;
  std::map<Bytes, std::unique_ptr<ServerSession>> sessions;

  Impl(TokenStore& token_store, GatewayConfig server_config,
       RandomBytesSource random_source)
      : store(token_store),
        config(std::move(server_config)),
        random_bytes(std::move(random_source)) {}

  Frame start(const std::string& user_identifier) {
    if (user_identifier.empty()) {
      throw EapPotpError("user identifier must not be empty");
    }
    Bytes session_id;
    for (int attempt = 0; attempt < 16; ++attempt) {
      session_id = random_bytes(config.session_id_length);
      if (session_id.size() != config.session_id_length) {
        throw EapPotpError("random source returned an invalid session id");
      }
      if (sessions.find(session_id) == sessions.end()) {
        break;
      }
    }
    if (sessions.find(session_id) != sessions.end()) {
      throw EapPotpError("failed to allocate unique session identifier");
    }

    Bytes server_nonce = random_bytes(config.nonce_length);
    if (server_nonce.size() != config.nonce_length) {
      throw EapPotpError("random source returned an invalid server nonce");
    }

    auto session = std::make_unique<ServerSession>();
    session->session_id = session_id;
    session->server_nonce = server_nonce;
    session->user_identifier = user_identifier;
    session->iterations = config.prf_iterations;

    Frame challenge = baseChallengeFrame(session_id);
    challenge.attributes.push_back(
        {AttributeType::SNonce, std::move(server_nonce)});
    challenge.attributes.push_back(
        {AttributeType::IterationCount, encodeBe32(config.prf_iterations)});

    sessions.emplace(session_id, std::move(session));
    return challenge;
  }

  ServerOutcome handleFirstResponse(ServerSession& session,
                                    const Frame& frame) {
    if (frame.state != FrameState::Response) {
      return rejectSession(session, ErrorCode::InvalidState);
    }

    const ErrorCode shape_error = validateFrameAttributes(
        frame, {AttributeType::Version, AttributeType::SessionId,
                AttributeType::SNonce, AttributeType::PNonce,
                AttributeType::Counter, AttributeType::Otp,
                AttributeType::IterationCount});
    if (shape_error != ErrorCode::None) {
      return rejectSession(session, shape_error);
    }

    if (findAttribute(frame, AttributeType::SessionId)->value !=
        session.session_id) {
      return rejectSession(session, ErrorCode::SessionMismatch);
    }
    if (findAttribute(frame, AttributeType::SNonce)->value !=
        session.server_nonce) {
      return rejectSession(session, ErrorCode::InvalidNonce);
    }

    std::uint32_t iterations = 0;
    const ErrorCode iteration_error =
        parseIterationAttribute(frame, config, &iterations);
    if (iteration_error != ErrorCode::None) {
      return rejectSession(session, iteration_error);
    }

    const Attribute* peer_nonce_attribute =
        findAttribute(frame, AttributeType::PNonce);
    const Attribute* counter_attribute =
        findAttribute(frame, AttributeType::Counter);
    const Attribute* otp_attribute = findAttribute(frame, AttributeType::Otp);
    if (peer_nonce_attribute->value.size() < 16 ||
        counter_attribute->value.size() != 8) {
      return rejectSession(session, ErrorCode::InvalidNonce);
    }
    const Bytes& peer_nonce = peer_nonce_attribute->value;
    const std::uint64_t counter = readBe64(counter_attribute->value);
    const std::string otp = textFromBytes(otp_attribute->value);

    TokenRecord* record = store.findMutable(session.user_identifier);
    if (record == nullptr) {
      return rejectSession(session, ErrorCode::UnknownUser);
    }
    if (record->locked) {
      return rejectSession(session, ErrorCode::TokenLocked);
    }

    if (counter <= record->last_counter) {
      store.recordFailure(session.user_identifier);
      return rejectSession(session, ErrorCode::CounterReplayed);
    }

    const std::uint64_t window_end =
        record->last_counter +
        std::min<std::uint64_t>(record->lookahead_window,
                                 std::numeric_limits<std::uint64_t>::max() -
                                     record->last_counter);

    if (counter > window_end) {
      if (!verifyHotpOtp(record->seed, counter, otp, record->otp_digits)) {
        store.recordFailure(session.user_identifier);
        return rejectSession(session, ErrorCode::OtpMismatch);
      }

      session.peer_nonce = peer_nonce;
      session.base_counter = counter;
      session.base_otp = otp;
      session.iterations = iterations;

      Frame resync_challenge = baseChallengeFrame(session.session_id);
      resync_challenge.flags.resync = true;
      resync_challenge.attributes.push_back(
          {AttributeType::SNonce, session.server_nonce});
      resync_challenge.attributes.push_back(
          {AttributeType::PNonce, peer_nonce});
      resync_challenge.attributes.push_back(
          {AttributeType::Counter, encodeBe64(counter)});
      resync_challenge.attributes.push_back(
          {AttributeType::IterationCount, encodeBe32(iterations)});

      session.phase = ServerPhase::AwaitResyncResponse;
      ServerOutcome outcome;
      outcome.frame = std::move(resync_challenge);
      outcome.resync_requested = true;
      return outcome;
    }

    if (!verifyHotpOtp(record->seed, counter, otp, record->otp_digits)) {
      store.recordFailure(session.user_identifier);
      return rejectSession(session, ErrorCode::OtpMismatch);
    }

    KeyContext context;
    context.user_identifier = session.user_identifier;
    context.server_nonce = session.server_nonce;
    context.peer_nonce = peer_nonce;
    context.session_id = session.session_id;
    context.counter = counter;
    context.iteration_count = iterations;
    KeyBundle bundle = deriveKeyBundle(otp, context, iterations);

    session.peer_nonce = peer_nonce;
    session.base_counter = counter;
    session.base_otp = otp;
    session.iterations = iterations;
    session.bundles.clear();
    session.bundles.push_back(std::move(bundle));

    Frame server_challenge = baseChallengeFrame(session.session_id);
    server_challenge.attributes.push_back(
        {AttributeType::SNonce, session.server_nonce});
    server_challenge.attributes.push_back(
        {AttributeType::PNonce, peer_nonce});
    server_challenge.attributes.push_back(
        {AttributeType::Counter, encodeBe64(counter)});
    server_challenge.attributes.push_back(
        {AttributeType::IterationCount, encodeBe32(iterations)});
    const Bytes server_mac =
        computeFrameMac(session.bundles.front().server_mac_key,
                         kPurposeServerChallenge, server_challenge);
    server_challenge.attributes.push_back(
        {AttributeType::Mac, server_mac});

    session.phase = ServerPhase::AwaitClientProof;
    ServerOutcome outcome;
    outcome.frame = std::move(server_challenge);
    return outcome;
  }

  ServerOutcome handleResyncResponse(ServerSession& session,
                                      const Frame& frame) {
    if (frame.state != FrameState::Response) {
      return rejectSession(session, ErrorCode::InvalidState);
    }
    const ErrorCode shape_error = validateFrameAttributes(
        frame, {AttributeType::Version, AttributeType::SessionId,
                AttributeType::SNonce, AttributeType::PNonce,
                AttributeType::Counter, AttributeType::Otp,
                AttributeType::NextOtp, AttributeType::IterationCount});
    if (shape_error != ErrorCode::None) {
      return rejectSession(session, shape_error);
    }
    if (findAttribute(frame, AttributeType::SessionId)->value !=
        session.session_id ||
        findAttribute(frame, AttributeType::SNonce)->value !=
            session.server_nonce) {
      return rejectSession(session, ErrorCode::SessionMismatch);
    }

    std::uint32_t iterations = 0;
    const ErrorCode iteration_error =
        parseIterationAttribute(frame, config, &iterations);
    if (iteration_error != ErrorCode::None) {
      return rejectSession(session, iteration_error);
    }

    const Attribute* peer_nonce_attribute =
        findAttribute(frame, AttributeType::PNonce);
    const Attribute* counter_attribute =
        findAttribute(frame, AttributeType::Counter);
    const Attribute* otp_attribute = findAttribute(frame, AttributeType::Otp);
    const Attribute* next_otp_attribute =
        findAttribute(frame, AttributeType::NextOtp);
    if (peer_nonce_attribute->value.size() < 16 ||
        counter_attribute->value.size() != 8) {
      return rejectSession(session, ErrorCode::InvalidNonce);
    }
    const Bytes& peer_nonce = peer_nonce_attribute->value;
    const std::uint64_t counter = readBe64(counter_attribute->value);
    if (counter != session.base_counter) {
      return rejectSession(session, ErrorCode::CounterMismatch);
    }
    if (counter == std::numeric_limits<std::uint64_t>::max()) {
      return rejectSession(session, ErrorCode::InvalidCounter);
    }

    TokenRecord* record = store.findMutable(session.user_identifier);
    if (record == nullptr) {
      return rejectSession(session, ErrorCode::UnknownUser);
    }
    if (record->locked) {
      return rejectSession(session, ErrorCode::TokenLocked);
    }

    const std::string otp = textFromBytes(otp_attribute->value);
    const std::string next_otp = textFromBytes(next_otp_attribute->value);
    const std::uint64_t next_counter = counter + 1;

    const bool current_valid =
        verifyHotpOtp(record->seed, counter, otp, record->otp_digits);
    const bool next_valid =
        verifyHotpOtp(record->seed, next_counter, next_otp,
                      record->otp_digits);
    if (!current_valid || !next_valid) {
      store.recordFailure(session.user_identifier);
      return rejectSession(session, ErrorCode::ResyncPairInvalid);
    }

    KeyContext context;
    context.user_identifier = session.user_identifier;
    context.server_nonce = session.server_nonce;
    context.peer_nonce = peer_nonce;
    context.session_id = session.session_id;
    context.counter = counter;
    context.iteration_count = iterations;

    KeyBundle current_bundle = deriveKeyBundle(otp, context, iterations);
    KeyContext next_context = context;
    next_context.counter = next_counter;
    KeyBundle next_bundle =
        deriveKeyBundle(next_otp, next_context, iterations);

    session.peer_nonce = peer_nonce;
    session.iterations = iterations;
    session.bundles.clear();
    session.bundles.push_back(std::move(current_bundle));
    session.bundles.push_back(std::move(next_bundle));

    Frame server_challenge = baseChallengeFrame(session.session_id);
    server_challenge.flags.resync = true;
    server_challenge.attributes.push_back(
        {AttributeType::SNonce, session.server_nonce});
    server_challenge.attributes.push_back(
        {AttributeType::PNonce, peer_nonce});
    server_challenge.attributes.push_back(
        {AttributeType::Counter, encodeBe64(counter)});
    server_challenge.attributes.push_back(
        {AttributeType::IterationCount, encodeBe32(iterations)});

    Bytes mac_value;
    for (const KeyBundle& bundle : session.bundles) {
      appendBytes(mac_value, computeFrameMac(
                                 bundle.server_mac_key,
                                 kPurposeServerChallenge, server_challenge));
    }
    server_challenge.attributes.push_back({AttributeType::Mac, mac_value});

    session.phase = ServerPhase::AwaitClientProof;
    ServerOutcome outcome;
    outcome.frame = std::move(server_challenge);
    return outcome;
  }

  ServerOutcome handleClientProof(ServerSession& session,
                                  const Frame& frame,
                                  std::string_view outer_nas) {
    if (frame.state != FrameState::Response) {
      return rejectSession(session, ErrorCode::InvalidState);
    }
    const ErrorCode shape_error = validateFrameAttributes(
        frame, {AttributeType::Version, AttributeType::SessionId,
                AttributeType::SNonce, AttributeType::PNonce,
                AttributeType::Counter, AttributeType::Mac,
                AttributeType::ChannelBinding});
    if (shape_error != ErrorCode::None) {
      return rejectSession(session, shape_error);
    }
    if (findAttribute(frame, AttributeType::SessionId)->value !=
            session.session_id ||
        findAttribute(frame, AttributeType::SNonce)->value !=
            session.server_nonce ||
        findAttribute(frame, AttributeType::PNonce)->value !=
            session.peer_nonce) {
      return rejectSession(session, ErrorCode::SessionMismatch);
    }
    const Attribute* counter_attribute =
        findAttribute(frame, AttributeType::Counter);
    if (counter_attribute->value.size() != 8 ||
        readBe64(counter_attribute->value) != session.base_counter) {
      return rejectSession(session, ErrorCode::CounterMismatch);
    }

    const Attribute* mac_attribute = findAttribute(frame, AttributeType::Mac);
    const Attribute* binding_attribute =
        findAttribute(frame, AttributeType::ChannelBinding);
    const std::size_t expected_mac_size =
        session.bundles.size() * kMacSize;
    if (session.bundles.empty() || mac_attribute->value.size() != expected_mac_size) {
      return rejectSession(session, ErrorCode::MacMismatch);
    }

    for (std::size_t i = 0; i < session.bundles.size(); ++i) {
      const Bytes actual_mac(
          mac_attribute->value.begin() +
              static_cast<std::ptrdiff_t>(i * kMacSize),
          mac_attribute->value.begin() +
              static_cast<std::ptrdiff_t>((i + 1) * kMacSize));
      const Bytes expected_mac = computeFrameMac(
          session.bundles[i].client_mac_key, kPurposeClientResponse, frame);
      if (!constantTimeEquals(actual_mac, expected_mac)) {
        store.recordFailure(session.user_identifier);
        return rejectSession(session, ErrorCode::MacMismatch);
      }
    }

    const ChannelBinding binding =
        ChannelBinding::decode(binding_attribute->value);
    if (binding.nas_identifier != std::string(outer_nas)) {
      store.recordFailure(session.user_identifier);
      return rejectSession(session, ErrorCode::ChannelBindingMismatch);
    }

    TokenRecord* record = store.findMutable(session.user_identifier);
    if (record == nullptr) {
      return rejectSession(session, ErrorCode::UnknownUser);
    }
    if (record->locked) {
      return rejectSession(session, ErrorCode::TokenLocked);
    }
    if (session.base_counter <= record->last_counter) {
      store.recordFailure(session.user_identifier);
      return rejectSession(session, ErrorCode::CounterReplayed);
    }

    const std::uint64_t consumed_counter =
        session.base_counter +
        static_cast<std::uint64_t>(session.bundles.size() - 1);
    store.commitSuccess(session.user_identifier, consumed_counter);

    KeyContext context;
    context.user_identifier = session.user_identifier;
    context.server_nonce = session.server_nonce;
    context.peer_nonce = session.peer_nonce;
    context.session_id = session.session_id;
    context.counter = session.base_counter;
    context.iteration_count = session.iterations;
    SessionKeys keys = deriveSessionKeys(session.bundles, context);
    keys.session_id = session.session_id;
    keys.consumed_counter = consumed_counter;

    Frame success = baseChallengeFrame(session.session_id);
    success.state = FrameState::Success;
    success.attributes.push_back(
        {AttributeType::SNonce, session.server_nonce});
    success.attributes.push_back({AttributeType::PNonce, session.peer_nonce});
    success.attributes.push_back(
        {AttributeType::Counter, encodeBe64(session.base_counter)});
    success.attributes.push_back(
        {AttributeType::IterationCount, encodeBe32(session.iterations)});

    Bytes success_mac;
    for (const KeyBundle& bundle : session.bundles) {
      appendBytes(success_mac,
                  computeFrameMac(bundle.server_mac_key,
                                   kPurposeServerSuccess, success));
    }
    success.attributes.push_back({AttributeType::Mac, success_mac});

    session.phase = ServerPhase::Authenticated;
    ServerOutcome outcome;
    outcome.frame = std::move(success);
    outcome.authenticated = true;
    outcome.keys = std::move(keys);
    return outcome;
  }

  ServerOutcome handle(const Frame& frame, std::string_view outer_nas) {
    const Attribute* session_attribute =
        findAttribute(frame, AttributeType::SessionId);
    Bytes session_id = session_attribute == nullptr ? Bytes{}
                                                   : session_attribute->value;
    const auto session_iterator = sessions.find(session_id);
    if (session_iterator == sessions.end()) {
      ServerOutcome outcome;
      outcome.error = ErrorCode::UnknownSession;
      outcome.frame = makeFailureFrame(session_id, ErrorCode::UnknownSession);
      return outcome;
    }

    ServerSession& session = *session_iterator->second;
    const Bytes request_digest = sha256Digest(encodeFrame(frame));
    if (session.has_cached_outcome &&
        constantTimeEquals(session.request_digest, request_digest)) {
      return session.cached_outcome;
    }
    session.request_digest = request_digest;

    ServerOutcome outcome;
    switch (session.phase) {
      case ServerPhase::AwaitFirstResponse:
        outcome = handleFirstResponse(session, frame);
        break;
      case ServerPhase::AwaitResyncResponse:
        outcome = handleResyncResponse(session, frame);
        break;
      case ServerPhase::AwaitClientProof:
        outcome = handleClientProof(session, frame, outer_nas);
        break;
      case ServerPhase::Authenticated:
      case ServerPhase::Failed:
        outcome = session.cached_outcome;
        if (!outcome.frame.attributes.empty()) {
          return outcome;
        }
        return rejectSession(session, ErrorCode::InvalidState);
    }

    session.cached_outcome = outcome;
    session.has_cached_outcome = true;
    return outcome;
  }

  ServerOutcome handleWire(const Bytes& wire, std::string_view outer_nas) {
    try {
      Frame frame = decodeFrame(wire);
      return handle(frame, outer_nas);
    } catch (const EapPotpError&) {
      ServerOutcome outcome;
      outcome.error = ErrorCode::CodecError;
      outcome.frame = makeFailureFrame(Bytes{}, ErrorCode::CodecError);
      return outcome;
    }
  }
};

GatewayServer::GatewayServer(TokenStore& store, GatewayConfig config,
                             RandomBytesSource random)
    : impl_(std::make_unique<Impl>(store, std::move(config),
                                    std::move(random))) {
  validateGatewayConfig(impl_->config);
}

GatewayServer::~GatewayServer() = default;

Frame GatewayServer::start(const std::string& user_identifier) {
  return impl_->start(user_identifier);
}

ServerOutcome GatewayServer::handle(const Frame& frame,
                                    std::string_view outer_nas_identifier) {
  return impl_->handle(frame, outer_nas_identifier);
}

ServerOutcome GatewayServer::handleWire(
    const Bytes& wire, std::string_view outer_nas_identifier) {
  return impl_->handleWire(wire, outer_nas_identifier);
}

namespace {

enum class PeerPhase {
  Init,
  AwaitServerProof,
  AwaitSuccess,
  Authenticated,
  Failed,
};

struct PeerSessionState {
  TokenCredential credential;
  std::string nas_identifier;
  GatewayConfig config;
  RandomBytesSource random_bytes;
  PeerPhase phase = PeerPhase::Init;
  Bytes session_id;
  Bytes server_nonce;
  Bytes peer_nonce;
  std::uint32_t iterations = 1;
  std::uint64_t base_counter = 0;
  std::string base_otp;
  std::vector<KeyBundle> bundles;
  ErrorCode last_error = ErrorCode::None;
  bool server_authenticated = false;
  SessionKeys keys;
};

ClientOutcome peerFailure(PeerSessionState& peer, ErrorCode code) {
  peer.phase = PeerPhase::Failed;
  peer.last_error = code;
  ClientOutcome outcome;
  outcome.error = code;
  return outcome;
}

ErrorCode failureCodeFromFrame(const Frame& frame) {
  const Attribute* error_attribute =
      findAttribute(frame, AttributeType::ErrorInfo);
  if (error_attribute != nullptr && error_attribute->value.size() == 4) {
    const auto code = static_cast<ErrorCode>(readBe32(error_attribute->value));
    if (code >= ErrorCode::None && code <= ErrorCode::InvalidArgument) {
      return code;
    }
  }
  return ErrorCode::AuthenticationFailed;
}

Frame buildPeerResponseBase(const PeerSessionState& peer, FrameState state) {
  Frame frame;
  frame.state = state;
  frame.attributes.push_back({AttributeType::Version, Bytes{kFrameVersion}});
  frame.attributes.push_back(
      {AttributeType::UserIdentifier,
       bytesFromText(peer.credential.user_identifier)});
  frame.attributes.push_back({AttributeType::SessionId, peer.session_id});
  frame.attributes.push_back(
      {AttributeType::SNonce, peer.server_nonce});
  frame.attributes.push_back({AttributeType::PNonce, peer.peer_nonce});
  return frame;
}

ClientOutcome processInitialChallenge(PeerSessionState& peer,
                                     const Frame& frame) {
  if (frame.state != FrameState::Challenge) {
    return peerFailure(peer, ErrorCode::InvalidState);
  }
  const ErrorCode shape_error = validateFrameAttributes(
      frame, {AttributeType::Version, AttributeType::SessionId,
              AttributeType::SNonce, AttributeType::IterationCount});
  if (shape_error != ErrorCode::None) {
    return peerFailure(peer, shape_error);
  }

  const Attribute* session_attribute =
      findAttribute(frame, AttributeType::SessionId);
  const Attribute* nonce_attribute =
      findAttribute(frame, AttributeType::SNonce);
  const Attribute* iteration_attribute =
      findAttribute(frame, AttributeType::IterationCount);
  if (session_attribute->value.size() < 8 ||
      nonce_attribute->value.size() < 16 ||
      iteration_attribute->value.size() != 4) {
    return peerFailure(peer, ErrorCode::InvalidNonce);
  }
  const std::uint32_t iterations = readBe32(iteration_attribute->value);
  if (iterations < peer.config.minimum_iterations ||
      iterations > peer.config.maximum_iterations) {
    return peerFailure(peer, ErrorCode::InvalidIteration);
  }

  Bytes peer_nonce = peer.random_bytes(peer.config.nonce_length);
  if (peer_nonce.size() != peer.config.nonce_length) {
    return peerFailure(peer, ErrorCode::InvalidNonce);
  }

  peer.session_id = session_attribute->value;
  peer.server_nonce = nonce_attribute->value;
  peer.peer_nonce = peer_nonce;
  peer.iterations = iterations;
  peer.base_counter = peer.credential.counter;
  peer.base_otp = generateHotpOtp(peer.credential.seed, peer.base_counter,
                                   peer.credential.otp_digits);

  Frame response = buildPeerResponseBase(peer, FrameState::Response);
  response.attributes.push_back(
      {AttributeType::Counter, encodeBe64(peer.base_counter)});
  response.attributes.push_back(
      {AttributeType::Otp, bytesFromText(peer.base_otp)});
  response.attributes.push_back(
      {AttributeType::IterationCount, encodeBe32(iterations)});

  KeyContext context;
  context.user_identifier = peer.credential.user_identifier;
  context.server_nonce = peer.server_nonce;
  context.peer_nonce = peer.peer_nonce;
  context.session_id = peer.session_id;
  context.counter = peer.base_counter;
  context.iteration_count = iterations;
  peer.bundles.clear();
  peer.bundles.push_back(deriveKeyBundle(peer.base_otp, context, iterations));
  peer.phase = PeerPhase::AwaitServerProof;

  ClientOutcome outcome;
  outcome.reply = std::move(response);
  return outcome;
}

ClientOutcome processResyncChallenge(PeerSessionState& peer,
                                    const Frame& frame) {
  if (!frame.flags.resync || frame.state != FrameState::Challenge) {
    return peerFailure(peer, ErrorCode::InvalidState);
  }
  const ErrorCode shape_error = validateFrameAttributes(
      frame, {AttributeType::Version, AttributeType::SessionId,
              AttributeType::SNonce, AttributeType::PNonce,
              AttributeType::Counter, AttributeType::IterationCount});
  if (shape_error != ErrorCode::None) {
    return peerFailure(peer, shape_error);
  }
  if (findAttribute(frame, AttributeType::SessionId)->value !=
          peer.session_id ||
      findAttribute(frame, AttributeType::SNonce)->value !=
          peer.server_nonce ||
      findAttribute(frame, AttributeType::PNonce)->value != peer.peer_nonce ||
      findAttribute(frame, AttributeType::Counter)->value.size() != 8 ||
      readBe64(findAttribute(frame, AttributeType::Counter)->value) !=
          peer.base_counter) {
    return peerFailure(peer, ErrorCode::SessionMismatch);
  }
  if (peer.base_counter == std::numeric_limits<std::uint64_t>::max()) {
    return peerFailure(peer, ErrorCode::InvalidCounter);
  }

  const std::string next_otp = generateHotpOtp(
      peer.credential.seed, peer.base_counter + 1,
      peer.credential.otp_digits);

  Frame response = buildPeerResponseBase(peer, FrameState::Response);
  response.attributes.push_back(
      {AttributeType::Counter, encodeBe64(peer.base_counter)});
  response.attributes.push_back(
      {AttributeType::Otp, bytesFromText(peer.base_otp)});
  response.attributes.push_back(
      {AttributeType::NextOtp, bytesFromText(next_otp)});
  response.attributes.push_back(
      {AttributeType::IterationCount, encodeBe32(peer.iterations)});

  KeyContext next_context;
  next_context.user_identifier = peer.credential.user_identifier;
  next_context.server_nonce = peer.server_nonce;
  next_context.peer_nonce = peer.peer_nonce;
  next_context.session_id = peer.session_id;
  next_context.counter = peer.base_counter + 1;
  next_context.iteration_count = peer.iterations;
  peer.bundles.push_back(
      deriveKeyBundle(next_otp, next_context, peer.iterations));

  ClientOutcome outcome;
  outcome.reply = std::move(response);
  return outcome;
}

ClientOutcome processServerProof(PeerSessionState& peer,
                                 const Frame& frame) {
  if (frame.state != FrameState::Challenge) {
    return peerFailure(peer, ErrorCode::InvalidState);
  }
  const ErrorCode shape_error = validateFrameAttributes(
      frame, {AttributeType::Version, AttributeType::SessionId,
              AttributeType::SNonce, AttributeType::PNonce,
              AttributeType::Counter, AttributeType::Mac,
              AttributeType::IterationCount});
  if (shape_error != ErrorCode::None) {
    return peerFailure(peer, shape_error);
  }
  if (findAttribute(frame, AttributeType::SessionId)->value !=
          peer.session_id ||
      findAttribute(frame, AttributeType::SNonce)->value !=
          peer.server_nonce ||
      findAttribute(frame, AttributeType::PNonce)->value != peer.peer_nonce ||
      findAttribute(frame, AttributeType::Counter)->value.size() != 8 ||
      readBe64(findAttribute(frame, AttributeType::Counter)->value) !=
          peer.base_counter) {
    return peerFailure(peer, ErrorCode::SessionMismatch);
  }

  const Attribute* mac_attribute = findAttribute(frame, AttributeType::Mac);
  const std::size_t expected_size = peer.bundles.size() * kMacSize;
  if (mac_attribute->value.size() != expected_size) {
    return peerFailure(peer, ErrorCode::ServerMacMismatch);
  }
  for (std::size_t i = 0; i < peer.bundles.size(); ++i) {
    const Bytes actual_mac(
        mac_attribute->value.begin() +
            static_cast<std::ptrdiff_t>(i * kMacSize),
        mac_attribute->value.begin() +
            static_cast<std::ptrdiff_t>((i + 1) * kMacSize));
    const Bytes expected_mac = computeFrameMac(
        peer.bundles[i].server_mac_key, kPurposeServerChallenge, frame);
    if (!constantTimeEquals(actual_mac, expected_mac)) {
      return peerFailure(peer, ErrorCode::ServerMacMismatch);
    }
  }
  peer.server_authenticated = true;

  Frame response = buildPeerResponseBase(peer, FrameState::Response);
  response.attributes.push_back(
      {AttributeType::Counter, encodeBe64(peer.base_counter)});
  response.attributes.push_back(
      {AttributeType::ChannelBinding,
       ChannelBinding{peer.nas_identifier}.encode()});

  Bytes client_mac;
  for (const KeyBundle& bundle : peer.bundles) {
    appendBytes(client_mac,
                computeFrameMac(bundle.client_mac_key,
                                kPurposeClientResponse, response));
  }
  response.attributes.push_back({AttributeType::Mac, client_mac});

  peer.phase = PeerPhase::AwaitSuccess;
  ClientOutcome outcome;
  outcome.reply = std::move(response);
  outcome.server_authenticated = true;
  return outcome;
}

ClientOutcome processSuccess(PeerSessionState& peer, const Frame& frame) {
  if (frame.state != FrameState::Success) {
    return peerFailure(peer, ErrorCode::InvalidState);
  }
  const ErrorCode shape_error = validateFrameAttributes(
      frame, {AttributeType::Version, AttributeType::SessionId,
              AttributeType::SNonce, AttributeType::PNonce,
              AttributeType::Counter, AttributeType::Mac,
              AttributeType::IterationCount});
  if (shape_error != ErrorCode::None) {
    return peerFailure(peer, shape_error);
  }
  if (findAttribute(frame, AttributeType::SessionId)->value !=
          peer.session_id ||
      findAttribute(frame, AttributeType::SNonce)->value !=
          peer.server_nonce ||
      findAttribute(frame, AttributeType::PNonce)->value != peer.peer_nonce ||
      findAttribute(frame, AttributeType::Counter)->value.size() != 8 ||
      readBe64(findAttribute(frame, AttributeType::Counter)->value) !=
          peer.base_counter) {
    return peerFailure(peer, ErrorCode::SessionMismatch);
  }

  const Attribute* mac_attribute = findAttribute(frame, AttributeType::Mac);
  if (mac_attribute->value.size() != peer.bundles.size() * kMacSize) {
    return peerFailure(peer, ErrorCode::ServerMacMismatch);
  }
  for (std::size_t i = 0; i < peer.bundles.size(); ++i) {
    const Bytes actual_mac(
        mac_attribute->value.begin() +
            static_cast<std::ptrdiff_t>(i * kMacSize),
        mac_attribute->value.begin() +
            static_cast<std::ptrdiff_t>((i + 1) * kMacSize));
    const Bytes expected_mac = computeFrameMac(
        peer.bundles[i].server_mac_key, kPurposeServerSuccess, frame);
    if (!constantTimeEquals(actual_mac, expected_mac)) {
      return peerFailure(peer, ErrorCode::ServerMacMismatch);
    }
  }

  KeyContext context;
  context.user_identifier = peer.credential.user_identifier;
  context.server_nonce = peer.server_nonce;
  context.peer_nonce = peer.peer_nonce;
  context.session_id = peer.session_id;
  context.counter = peer.base_counter;
  context.iteration_count = peer.iterations;
  peer.keys = deriveSessionKeys(peer.bundles, context);
  peer.keys.session_id = peer.session_id;
  peer.keys.consumed_counter =
      peer.base_counter +
      static_cast<std::uint64_t>(peer.bundles.size() - 1);
  peer.phase = PeerPhase::Authenticated;

  ClientOutcome outcome;
  outcome.authenticated = true;
  outcome.server_authenticated = true;
  outcome.keys = peer.keys;
  return outcome;
}

}  // namespace

struct TokenPeer::Impl {
  std::unique_ptr<PeerSessionState> session;
};

TokenPeer::TokenPeer(TokenCredential credential, std::string nas_identifier,
                     GatewayConfig config, RandomBytesSource random)
    : impl_(std::make_unique<Impl>()) {
  validateGatewayConfig(config);
  if (credential.user_identifier.empty() || credential.seed.empty()) {
    throw EapPotpError("token credential requires user and seed");
  }
  if (credential.otp_digits < 6 || credential.otp_digits > 9) {
    throw EapPotpError("token OTP digits must be between 6 and 9");
  }
  impl_->session = std::make_unique<PeerSessionState>();
  impl_->session->credential = std::move(credential);
  impl_->session->nas_identifier = std::move(nas_identifier);
  impl_->session->config = std::move(config);
  impl_->session->random_bytes = std::move(random);
}

TokenPeer::~TokenPeer() = default;

void TokenPeer::setCounter(std::uint64_t counter) {
  impl_->session->credential.counter = counter;
}

std::uint64_t TokenPeer::counter() const {
  return impl_->session->credential.counter;
}

ClientOutcome TokenPeer::handle(const Frame& frame) {
  PeerSessionState& peer = *impl_->session;
  if (peer.phase == PeerPhase::Authenticated) {
    ClientOutcome outcome;
    outcome.error = ErrorCode::AlreadyAuthenticated;
    outcome.authenticated = true;
    outcome.server_authenticated = true;
    outcome.keys = peer.keys;
    return outcome;
  }
  if (peer.phase == PeerPhase::Failed) {
    return peerFailure(peer, peer.last_error);
  }
  if (frame.state == FrameState::Failure) {
    return peerFailure(peer, failureCodeFromFrame(frame));
  }

  try {
    switch (peer.phase) {
      case PeerPhase::Init:
        return processInitialChallenge(peer, frame);
      case PeerPhase::AwaitServerProof:
        if (frame.flags.resync && findAttribute(frame, AttributeType::Mac) == nullptr) {
          return processResyncChallenge(peer, frame);
        }
        return processServerProof(peer, frame);
      case PeerPhase::AwaitSuccess:
        return processSuccess(peer, frame);
      case PeerPhase::Authenticated:
      case PeerPhase::Failed:
        break;
    }
  } catch (const EapPotpError&) {
    return peerFailure(peer, ErrorCode::CodecError);
  }
  return peerFailure(peer, ErrorCode::InvalidState);
}

}  // namespace eap_potp
