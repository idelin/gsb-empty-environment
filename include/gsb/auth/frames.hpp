#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "gsb/auth/bytes.hpp"
#include "gsb/auth/error.hpp"
#include "gsb/auth/gcm.hpp"

namespace gsb::auth {

// Protocol constants for the ISO/IEC 11770-2 Mechanism 6 style 3-pass flow.
constexpr std::size_t kNonceSize = 16;          // 128-bit high-entropy challenge
constexpr std::size_t kConfirmTagSize = 16;     // truncated HMAC-SHA256 tag
constexpr std::size_t kEntityIdMax = 48;        // fixed identifier field width
constexpr std::uint8_t kProtocolVersion = 1;
constexpr std::size_t kMaxFrameBytes = 4096;    // embedded size policy

using Nonce = std::array<std::uint8_t, kNonceSize>;
using ConfirmTag = std::array<std::uint8_t, kConfirmTagSize>;

// Three authentication stages (messages).
enum class Stage : std::uint8_t {
  Init = 1,      // step 1: initiator -> responder, challenge rA
  Respond = 2,   // step 2: responder -> initiator, challenge rB + confirmation
  Confirm = 3    // step 3: initiator -> responder, confirmation
};

// Direction domain-separation labels. They are bound into the KDF info, the
// GCM AAD and the encrypted payload.
enum class Direction : std::uint8_t {
  InitiatorToResponder = 1,
  ResponderToInitiator = 2
};

enum class FrameCodec : std::uint8_t {
  Fixed = 0,  // exact-size binary frames with fixed-width id fields
  Tlv = 1     // tag-length-value frames
};

// Fixed wire geometry (big-endian).
constexpr std::uint16_t kFixedHeaderSize = 148;
constexpr std::size_t kStepPayloadSize = 102;  // fixed inner plaintext layout
constexpr std::size_t kSealedStepSize = kStepPayloadSize + kGcmTagSize;  // 118
constexpr std::uint16_t kFixedInitFrameSize = kFixedHeaderSize;          // 148
constexpr std::uint16_t kFixedAuthFrameSize =
    kFixedHeaderSize + static_cast<std::uint16_t>(kSealedStepSize);      // 266

// Canonical in-memory representation of any of the three frames.
struct AuthFrame {
  std::uint8_t version = kProtocolVersion;
  Stage stage = Stage::Init;
  Direction direction = Direction::InitiatorToResponder;
  std::string initiator_id;  // entity A (originator of the session)
  std::string responder_id;   // entity B (peer answering the challenge)
  std::uint64_t timestamp_ms = 0;
  Nonce r_a{};  // initiator challenge (present in every transcript)
  Nonce r_b{};  // responder challenge (zero in step 1)
  Bytes sealed;  // step 2/3: AES-GCM ciphertext || tag; empty in step 1
};

// Plaintext carried inside the AES-GCM sealed block of step 2/3. Every binding
// element required by the protocol is replicated here in addition to the AAD.
struct StepPayload {
  Direction direction = Direction::ResponderToInitiator;
  std::string target_id;  // the entity this message is addressed to
  Nonce r_a{};
  Nonce r_b{};
  ConfirmTag confirm{};  // key-confirmation tag (truncated HMAC-SHA256)
};

bool validEntityId(const std::string& id);
bool stageMatchesDirection(Stage stage, Direction direction);
const char* stageName(Stage stage);
const char* directionName(Direction direction);

// Fixed-width NUL-padded identifier field helpers with strict padding rules.
Bytes encodeFixedIdField(const std::string& id, std::size_t width);
Result<std::string> decodeFixedIdField(ByteSpan field, std::size_t width);

// Outer frame codecs.
Result<Bytes> encodeFixedFrame(const AuthFrame& frame);
Result<AuthFrame> decodeFixedFrame(ByteSpan bytes);
Result<Bytes> encodeTlvFrame(const AuthFrame& frame);
Result<AuthFrame> decodeTlvFrame(ByteSpan bytes);
Result<Bytes> encodeFrame(const AuthFrame& frame, FrameCodec codec);
Result<AuthFrame> decodeFrame(ByteSpan bytes, FrameCodec codec);

// Canonical AEAD associated data covering every cleartext transcript field.
Bytes buildAad(const AuthFrame& frame);

// Inner sealed payload codec (fixed 102-byte layout).
Result<Bytes> encodeStepPayload(const StepPayload& payload);
Result<StepPayload> decodeStepPayload(ByteSpan bytes);

}  // namespace gsb::auth
