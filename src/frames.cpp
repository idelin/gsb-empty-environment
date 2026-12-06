#include "gsb/auth/frames.hpp"

#include <cstring>

namespace gsb::auth {

namespace {

constexpr std::uint8_t kFixedMagic[4] = {'G', 'S', 'B', 'F'};
constexpr std::uint8_t kTlvMagic[4] = {'G', 'S', 'B', 'T'};
constexpr std::uint8_t kPayloadMagic[4] = {'G', 'S', 'P', '1'};

enum TlvTag : std::uint8_t {
  kTagVersion = 0x01,
  kTagStage = 0x02,
  kTagDirection = 0x03,
  kTagTimestamp = 0x04,
  kTagInitiatorId = 0x05,
  kTagResponderId = 0x06,
  kTagRA = 0x07,
  kTagRB = 0x08,
  kTagSealed = 0x09
};

void appendTlv(Bytes& out, std::uint8_t tag, ByteSpan value) {
  out.push_back(tag);
  appendBe16(out, static_cast<std::uint16_t>(value.size()));
  appendBytes(out, value);
}

bool hasMagic(ByteSpan bytes, const std::uint8_t magic[4]) {
  return bytes.size() >= 4 && std::memcmp(bytes.data(), magic, 4) == 0;
}

AuthError validateFrameShape(const AuthFrame& frame) {
  if (frame.version != kProtocolVersion) {
    return AuthError::UnsupportedVersion;
  }
  if (frame.stage != Stage::Init && frame.stage != Stage::Respond &&
      frame.stage != Stage::Confirm) {
    return AuthError::InvalidStage;
  }
  if (frame.direction != Direction::InitiatorToResponder &&
      frame.direction != Direction::ResponderToInitiator) {
    return AuthError::DirectionMismatch;
  }
  if (!stageMatchesDirection(frame.stage, frame.direction)) {
    return AuthError::DirectionMismatch;
  }
  if (!validEntityId(frame.initiator_id) || !validEntityId(frame.responder_id)) {
    return AuthError::InvalidConfig;
  }
  if (frame.stage == Stage::Init) {
    if (!frame.sealed.empty()) {
      return AuthError::InvalidConfig;
    }
  } else if (frame.sealed.size() != kSealedStepSize) {
    return AuthError::InvalidConfig;
  }
  return AuthError::Ok;
}

}  // namespace

bool validEntityId(const std::string& id) {
  if (id.empty() || id.size() > kEntityIdMax) {
    return false;
  }
  if (id.find('\0') != std::string::npos) {
    return false;
  }
  return isValidUtf8(ByteSpan(id));
}

bool stageMatchesDirection(Stage stage, Direction direction) {
  switch (stage) {
    case Stage::Init:
    case Stage::Confirm:
      return direction == Direction::InitiatorToResponder;
    case Stage::Respond:
      return direction == Direction::ResponderToInitiator;
  }
  return false;
}

const char* stageName(Stage stage) {
  switch (stage) {
    case Stage::Init: return "Init";
    case Stage::Respond: return "Respond";
    case Stage::Confirm: return "Confirm";
  }
  return "Unknown";
}

const char* directionName(Direction direction) {
  switch (direction) {
    case Direction::InitiatorToResponder: return "I2R";
    case Direction::ResponderToInitiator: return "R2I";
  }
  return "Unknown";
}

Bytes encodeFixedIdField(const std::string& id, std::size_t width) {
  Bytes field(width, 0);
  std::memcpy(field.data(), id.data(), id.size() < width ? id.size() : width);
  return field;
}

Result<std::string> decodeFixedIdField(ByteSpan field, std::size_t width) {
  if (field.size() != width) {
    return AuthError::MalformedFrame;
  }
  std::size_t nul_position = width;
  for (std::size_t i = 0; i < width; ++i) {
    if (field[i] == 0x00) {
      nul_position = i;
      break;
    }
  }
  if (nul_position == 0) {
    return AuthError::MalformedFrame;  // empty identifier
  }
  // Every byte after the NUL terminator must be zero: reject non-canonical
  // padding / trailing junk inside fixed identifier fields.
  for (std::size_t i = nul_position; i < width; ++i) {
    if (field[i] != 0x00) {
      return AuthError::MalformedFrame;
    }
  }
  const std::string id(reinterpret_cast<const char*>(field.data()), nul_position);
  if (!isValidUtf8(ByteSpan(id))) {
    return AuthError::MalformedFrame;
  }
  return id;
}

Bytes buildAad(const AuthFrame& frame) {
  Bytes aad;
  appendBytes(aad, ByteSpan::fromCString("GSB-AUTH-AAD/V1"));
  aad.push_back(kProtocolVersion);
  aad.push_back(static_cast<std::uint8_t>(frame.stage));
  aad.push_back(static_cast<std::uint8_t>(frame.direction));
  aad.push_back(0x00);  // reserved flags
  appendBe64(aad, frame.timestamp_ms);
  appendLengthString(aad, frame.initiator_id);
  appendLengthString(aad, frame.responder_id);
  appendBytes(aad, ByteSpan(frame.r_a));
  appendBytes(aad, ByteSpan(frame.r_b));
  return aad;
}

// ---------------------------------------------------------------------------
// Fixed-length codec
// ---------------------------------------------------------------------------

Result<Bytes> encodeFixedFrame(const AuthFrame& frame) {
  const AuthError shape = validateFrameShape(frame);
  if (shape != AuthError::Ok) {
    return shape;
  }

  const std::uint16_t total_size = frame.stage == Stage::Init
                                       ? kFixedInitFrameSize
                                       : kFixedAuthFrameSize;
  Bytes out;
  out.reserve(total_size);

  appendBytes(out, ByteSpan(kFixedMagic, 4));
  out.push_back(frame.version);
  out.push_back(static_cast<std::uint8_t>(frame.stage));
  out.push_back(static_cast<std::uint8_t>(frame.direction));
  out.push_back(0x00);  // flags
  appendBe16(out, total_size);
  appendBe64(out, frame.timestamp_ms);
  appendBytes(out, encodeFixedIdField(frame.initiator_id, kEntityIdMax));
  appendBytes(out, encodeFixedIdField(frame.responder_id, kEntityIdMax));
  appendBytes(out, ByteSpan(frame.r_a));
  appendBytes(out, ByteSpan(frame.r_b));
  appendBe16(out, static_cast<std::uint16_t>(frame.sealed.size()));
  appendBytes(out, frame.sealed);

  if (out.size() != total_size) {
    return AuthError::DecodeFailed;
  }
  return out;
}

Result<AuthFrame> decodeFixedFrame(ByteSpan bytes) {
  if (bytes.size() < kFixedHeaderSize) {
    return AuthError::MalformedFrame;  // truncated fixed header
  }
  if (!hasMagic(bytes, kFixedMagic)) {
    return AuthError::MalformedFrame;
  }

  const std::uint8_t version = bytes[4];
  if (version != kProtocolVersion) {
    return AuthError::UnsupportedVersion;
  }

  const std::uint8_t stage_raw = bytes[5];
  const std::uint8_t direction_raw = bytes[6];
  const std::uint8_t flags = bytes[7];
  if (flags != 0x00) {
    return AuthError::MalformedFrame;
  }
  if (stage_raw < 1 || stage_raw > 3) {
    return AuthError::InvalidStage;
  }
  if (direction_raw < 1 || direction_raw > 2) {
    return AuthError::MalformedFrame;
  }

  const Stage stage = static_cast<Stage>(stage_raw);
  const Direction direction = static_cast<Direction>(direction_raw);
  if (!stageMatchesDirection(stage, direction)) {
    return AuthError::DirectionMismatch;
  }

  const std::uint16_t declared_total = getBe16(bytes.data() + 8);
  const std::uint64_t timestamp = getBe64(bytes.data() + 10);

  Result<std::string> initiator_id =
      decodeFixedIdField(bytes.subspan(18, kEntityIdMax), kEntityIdMax);
  if (!initiator_id.ok()) {
    return initiator_id.error();
  }
  Result<std::string> responder_id =
      decodeFixedIdField(bytes.subspan(66, kEntityIdMax), kEntityIdMax);
  if (!responder_id.ok()) {
    return responder_id.error();
  }

  Nonce r_a{};
  Nonce r_b{};
  std::memcpy(r_a.data(), bytes.data() + 114, kNonceSize);
  std::memcpy(r_b.data(), bytes.data() + 130, kNonceSize);
  const std::uint16_t sealed_length = getBe16(bytes.data() + 146);

  std::size_t expected_size;
  if (stage == Stage::Init) {
    if (sealed_length != 0) {
      return AuthError::MalformedFrame;
    }
    expected_size = kFixedInitFrameSize;
  } else {
    if (sealed_length != kSealedStepSize) {
      return AuthError::MalformedFrame;
    }
    expected_size = kFixedAuthFrameSize;
  }

  // Exact-size enforcement rejects both truncation and trailing/padding bytes.
  if (declared_total != expected_size || bytes.size() != expected_size) {
    return AuthError::MalformedFrame;
  }

  AuthFrame frame;
  frame.version = version;
  frame.stage = stage;
  frame.direction = direction;
  frame.initiator_id = initiator_id.take();
  frame.responder_id = responder_id.take();
  frame.timestamp_ms = timestamp;
  frame.r_a = r_a;
  frame.r_b = r_b;
  if (stage != Stage::Init) {
    frame.sealed.assign(bytes.data() + kFixedHeaderSize,
                        bytes.data() + kFixedHeaderSize + sealed_length);
  }
  return frame;
}

// ---------------------------------------------------------------------------
// TLV codec
// ---------------------------------------------------------------------------

Result<Bytes> encodeTlvFrame(const AuthFrame& frame) {
  const AuthError shape = validateFrameShape(frame);
  if (shape != AuthError::Ok) {
    return shape;
  }

  Bytes out;
  out.reserve(16 + frame.initiator_id.size() + frame.responder_id.size() +
              frame.sealed.size() + 80);
  appendBytes(out, ByteSpan(kTlvMagic, 4));

  const std::uint8_t version_byte = frame.version;
  const std::uint8_t stage_byte = static_cast<std::uint8_t>(frame.stage);
  const std::uint8_t direction_byte = static_cast<std::uint8_t>(frame.direction);
  appendTlv(out, kTagVersion, ByteSpan(&version_byte, 1));
  appendTlv(out, kTagStage, ByteSpan(&stage_byte, 1));
  appendTlv(out, kTagDirection, ByteSpan(&direction_byte, 1));

  Bytes timestamp;
  appendBe64(timestamp, frame.timestamp_ms);
  appendTlv(out, kTagTimestamp, ByteSpan(timestamp));

  appendTlv(out, kTagInitiatorId, ByteSpan(frame.initiator_id));
  appendTlv(out, kTagResponderId, ByteSpan(frame.responder_id));
  appendTlv(out, kTagRA, ByteSpan(frame.r_a));
  appendTlv(out, kTagRB, ByteSpan(frame.r_b));
  if (!frame.sealed.empty()) {
    appendTlv(out, kTagSealed, ByteSpan(frame.sealed));
  }

  if (out.size() > kMaxFrameBytes) {
    return AuthError::FrameTooLarge;
  }
  return out;
}

Result<AuthFrame> decodeTlvFrame(ByteSpan bytes) {
  if (bytes.size() < 4 || !hasMagic(bytes, kTlvMagic)) {
    return AuthError::MalformedFrame;
  }
  if (bytes.size() > kMaxFrameBytes) {
    return AuthError::FrameTooLarge;
  }

  bool seen[10] = {false};
  std::uint8_t version = 0;
  std::uint8_t stage_raw = 0;
  std::uint8_t direction_raw = 0;
  std::uint64_t timestamp = 0;
  std::string initiator_id;
  std::string responder_id;
  Nonce r_a{};
  Nonce r_b{};
  Bytes sealed;

  std::size_t position = 4;
  while (position < bytes.size()) {
    if (bytes.size() - position < 3) {
      return AuthError::MalformedFrame;  // truncated TLV header
    }
    const std::uint8_t tag = bytes[position];
    const std::uint16_t length = getBe16(bytes.data() + position + 1);
    const std::size_t value_offset = position + 3;
    if (length > bytes.size() - value_offset) {
      return AuthError::MalformedFrame;  // TLV value overruns frame
    }
    const ByteSpan value = bytes.subspan(value_offset, length);

    if (tag == 0 || tag > kTagSealed || seen[tag]) {
      return AuthError::MalformedFrame;  // unknown or duplicated tag
    }
    seen[tag] = true;

    switch (tag) {
      case kTagVersion:
        if (length != 1) return AuthError::MalformedFrame;
        version = value[0];
        break;
      case kTagStage:
        if (length != 1) return AuthError::MalformedFrame;
        stage_raw = value[0];
        if (stage_raw < 1 || stage_raw > 3) return AuthError::InvalidStage;
        break;
      case kTagDirection:
        if (length != 1) return AuthError::MalformedFrame;
        direction_raw = value[0];
        if (direction_raw < 1 || direction_raw > 2) {
          return AuthError::MalformedFrame;
        }
        break;
      case kTagTimestamp:
        if (length != 8) return AuthError::MalformedFrame;
        timestamp = getBe64(value.data());
        break;
      case kTagInitiatorId:
        if (!validEntityId(
                std::string(reinterpret_cast<const char*>(value.data()), length))) {
          return AuthError::MalformedFrame;
        }
        initiator_id.assign(reinterpret_cast<const char*>(value.data()), length);
        break;
      case kTagResponderId:
        if (!validEntityId(
                std::string(reinterpret_cast<const char*>(value.data()), length))) {
          return AuthError::MalformedFrame;
        }
        responder_id.assign(reinterpret_cast<const char*>(value.data()), length);
        break;
      case kTagRA:
        if (length != kNonceSize) return AuthError::MalformedFrame;
        std::memcpy(r_a.data(), value.data(), kNonceSize);
        break;
      case kTagRB:
        if (length != kNonceSize) return AuthError::MalformedFrame;
        std::memcpy(r_b.data(), value.data(), kNonceSize);
        break;
      case kTagSealed:
        if (length < kGcmTagSize) return AuthError::MalformedFrame;
        sealed.assign(value.data(), value.data() + length);
        break;
      default:
        return AuthError::MalformedFrame;
    }

    position = value_offset + length;
  }

  for (std::uint8_t required = kTagVersion; required <= kTagRB; ++required) {
    if (!seen[required]) {
      return AuthError::MalformedFrame;  // missing mandatory TLV
    }
  }
  if (version != kProtocolVersion) {
    return AuthError::UnsupportedVersion;
  }

  const Stage stage = static_cast<Stage>(stage_raw);
  const Direction direction = static_cast<Direction>(direction_raw);
  if (!stageMatchesDirection(stage, direction)) {
    return AuthError::DirectionMismatch;
  }

  if (stage == Stage::Init) {
    if (seen[kTagSealed]) {
      return AuthError::MalformedFrame;
    }
  } else if (!seen[kTagSealed] || sealed.empty()) {
    return AuthError::MalformedFrame;
  }

  AuthFrame frame;
  frame.version = version;
  frame.stage = stage;
  frame.direction = direction;
  frame.initiator_id = std::move(initiator_id);
  frame.responder_id = std::move(responder_id);
  frame.timestamp_ms = timestamp;
  frame.r_a = r_a;
  frame.r_b = r_b;
  frame.sealed = std::move(sealed);
  return frame;
}

Result<Bytes> encodeFrame(const AuthFrame& frame, FrameCodec codec) {
  return codec == FrameCodec::Fixed ? encodeFixedFrame(frame)
                                    : encodeTlvFrame(frame);
}

Result<AuthFrame> decodeFrame(ByteSpan bytes, FrameCodec codec) {
  return codec == FrameCodec::Fixed ? decodeFixedFrame(bytes)
                                    : decodeTlvFrame(bytes);
}

// ---------------------------------------------------------------------------
// Inner sealed payload (fixed 102-byte canonical layout)
// ---------------------------------------------------------------------------

Result<Bytes> encodeStepPayload(const StepPayload& payload) {
  if (!validEntityId(payload.target_id)) {
    return AuthError::InvalidConfig;
  }
  if (payload.direction != Direction::InitiatorToResponder &&
      payload.direction != Direction::ResponderToInitiator) {
    return AuthError::InvalidConfig;
  }

  Bytes out(kStepPayloadSize, 0);
  std::memcpy(out.data(), kPayloadMagic, 4);
  out[4] = kProtocolVersion;
  out[5] = static_cast<std::uint8_t>(payload.direction);
  const Bytes target_field = encodeFixedIdField(payload.target_id, kEntityIdMax);
  std::memcpy(out.data() + 6, target_field.data(), kEntityIdMax);
  std::memcpy(out.data() + 54, payload.r_a.data(), kNonceSize);
  std::memcpy(out.data() + 70, payload.r_b.data(), kNonceSize);
  std::memcpy(out.data() + 86, payload.confirm.data(), kConfirmTagSize);
  return out;
}

Result<StepPayload> decodeStepPayload(ByteSpan bytes) {
  if (bytes.size() != kStepPayloadSize) {
    return AuthError::MalformedFrame;
  }
  if (!hasMagic(bytes, kPayloadMagic)) {
    return AuthError::MalformedFrame;
  }
  if (bytes[4] != kProtocolVersion) {
    return AuthError::UnsupportedVersion;
  }
  const std::uint8_t direction_raw = bytes[5];
  if (direction_raw < 1 || direction_raw > 2) {
    return AuthError::MalformedFrame;
  }

  Result<std::string> target_id =
      decodeFixedIdField(bytes.subspan(6, kEntityIdMax), kEntityIdMax);
  if (!target_id.ok()) {
    return target_id.error();
  }

  StepPayload payload;
  payload.direction = static_cast<Direction>(direction_raw);
  payload.target_id = target_id.take();
  std::memcpy(payload.r_a.data(), bytes.data() + 54, kNonceSize);
  std::memcpy(payload.r_b.data(), bytes.data() + 70, kNonceSize);
  std::memcpy(payload.confirm.data(), bytes.data() + 86, kConfirmTagSize);
  return payload;
}

}  // namespace gsb::auth
