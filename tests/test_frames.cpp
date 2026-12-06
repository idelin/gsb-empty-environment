#include <cstring>

#include "gsb/auth/gsb_auth.hpp"
#include "test_util.hpp"

using namespace gsb::auth;

namespace {

AuthFrame makeFrame(Stage stage, FrameCodec /*codec*/) {
  AuthFrame frame;
  frame.version = kProtocolVersion;
  frame.stage = stage;
  frame.direction = stage == Stage::Respond
                        ? Direction::ResponderToInitiator
                        : Direction::InitiatorToResponder;
  frame.initiator_id = "GW-G01";
  frame.responder_id = "DCU-B02";
  frame.timestamp_ms = 1700000000123ULL;
  frame.r_a = gsb::test::hexArray<kNonceSize>("000102030405060708090a0b0c0d0e0f");
  frame.r_b = gsb::test::hexArray<kNonceSize>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
  if (stage != Stage::Init) {
    // A structurally valid sealed block of the exact fixed-codec size.
    frame.sealed.resize(kSealedStepSize);
    for (std::size_t i = 0; i < frame.sealed.size(); ++i) {
      frame.sealed[i] = static_cast<std::uint8_t>((i * 31 + 7) & 0xFF);
    }
  }
  return frame;
}

void checkFrameEquality(const AuthFrame& expected, const AuthFrame& actual) {
  GSB_CHECK_EQ(actual.version, expected.version);
  GSB_CHECK_EQ(static_cast<int>(actual.stage), static_cast<int>(expected.stage));
  GSB_CHECK_EQ(static_cast<int>(actual.direction),
               static_cast<int>(expected.direction));
  GSB_CHECK_EQ(actual.initiator_id, expected.initiator_id);
  GSB_CHECK_EQ(actual.responder_id, expected.responder_id);
  GSB_CHECK_EQ(actual.timestamp_ms, expected.timestamp_ms);
  GSB_CHECK(std::memcmp(actual.r_a.data(), expected.r_a.data(), kNonceSize) == 0);
  GSB_CHECK(std::memcmp(actual.r_b.data(), expected.r_b.data(), kNonceSize) == 0);
  GSB_CHECK(actual.sealed == expected.sealed);
}

void test_fixed_roundtrip_all_stages() {
  const Stage stages[] = {Stage::Init, Stage::Respond, Stage::Confirm};
  for (Stage stage : stages) {
    AuthFrame frame = makeFrame(stage, FrameCodec::Fixed);
    Result<Bytes> encoded = encodeFixedFrame(frame);
    GSB_CHECK(encoded.ok());
    const Bytes& wire = encoded.value();
    if (stage == Stage::Init) {
      GSB_CHECK_EQ(wire.size(), static_cast<std::size_t>(kFixedInitFrameSize));
    } else {
      GSB_CHECK_EQ(wire.size(), static_cast<std::size_t>(kFixedAuthFrameSize));
    }
    GSB_CHECK(wire[0] == 'G' && wire[1] == 'S' && wire[2] == 'B' && wire[3] == 'F');

    Result<AuthFrame> decoded = decodeFixedFrame(ByteSpan(wire));
    GSB_CHECK(decoded.ok());
    if (decoded.ok()) {
      checkFrameEquality(frame, decoded.value());
    }
  }
}

void test_tlv_roundtrip_all_stages() {
  const Stage stages[] = {Stage::Init, Stage::Respond, Stage::Confirm};
  for (Stage stage : stages) {
    AuthFrame frame = makeFrame(stage, FrameCodec::Tlv);
    Result<Bytes> encoded = encodeTlvFrame(frame);
    GSB_CHECK(encoded.ok());
    const Bytes& wire = encoded.value();
    GSB_CHECK(wire.size() > 4);
    GSB_CHECK(wire[0] == 'G' && wire[1] == 'S' && wire[2] == 'B' && wire[3] == 'T');

    Result<AuthFrame> decoded = decodeTlvFrame(ByteSpan(wire));
    GSB_CHECK(decoded.ok());
    if (decoded.ok()) {
      checkFrameEquality(frame, decoded.value());
    }
  }

  // TLV also accepts longer (but policy-bounded) identifiers.
  AuthFrame long_id = makeFrame(Stage::Init, FrameCodec::Tlv);
  long_id.initiator_id = "VEHICLE-GATEWAY-CONTROLLER-NODE-0001";  // 38 chars
  GSB_CHECK(long_id.initiator_id.size() <= kEntityIdMax);
  Bytes wire = encodeTlvFrame(long_id).take();
  Result<AuthFrame> decoded = decodeTlvFrame(ByteSpan(wire));
  GSB_CHECK(decoded.ok());
  GSB_CHECK_EQ(decoded.value().initiator_id, long_id.initiator_id);
}

void test_step_payload_roundtrip() {
  StepPayload payload;
  payload.direction = Direction::InitiatorToResponder;
  payload.target_id = "DCU-B02";
  payload.r_a = gsb::test::hexArray<kNonceSize>("0102030405060708090a0b0c0d0e0f10");
  payload.r_b = gsb::test::hexArray<kNonceSize>("1112131415161718191a1b1c1d1e1f20");
  payload.confirm = gsb::test::hexArray<kConfirmTagSize>("2122232425262728292a2b2c2d2e2f30");

  Result<Bytes> encoded = encodeStepPayload(payload);
  GSB_CHECK(encoded.ok());
  GSB_CHECK_EQ(encoded.value().size(), kStepPayloadSize);
  Result<StepPayload> decoded = decodeStepPayload(ByteSpan(encoded.value()));
  GSB_CHECK(decoded.ok());
  if (decoded.ok()) {
    GSB_CHECK_EQ(decoded.value().direction, payload.direction);
    GSB_CHECK_EQ(decoded.value().target_id, payload.target_id);
    GSB_CHECK(std::memcmp(decoded.value().r_a.data(), payload.r_a.data(), 16) == 0);
    GSB_CHECK(std::memcmp(decoded.value().r_b.data(), payload.r_b.data(), 16) == 0);
    GSB_CHECK(std::memcmp(decoded.value().confirm.data(), payload.confirm.data(), 16) == 0);
  }
}

void test_fixed_rejects_truncation_padding_and_garbage() {
  const Bytes init_wire = encodeFixedFrame(makeFrame(Stage::Init, FrameCodec::Fixed)).take();
  const Bytes auth_wire = encodeFixedFrame(makeFrame(Stage::Respond, FrameCodec::Fixed)).take();

  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan()), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(init_wire.data(), 1)), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(init_wire.data(), 10)), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(init_wire.data(), kFixedHeaderSize - 1)),
                  AuthError::MalformedFrame);

  // Truncated stage-2 frame (sealed block cut short).
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(auth_wire.data(), auth_wire.size() - 5)),
                  AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(auth_wire.data(), kFixedHeaderSize + 10)),
                  AuthError::MalformedFrame);

  // Trailing / padding bytes beyond the exact fixed size.
  Bytes trailing = init_wire;
  trailing.push_back(0x00);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(trailing)), AuthError::MalformedFrame);
  Bytes trailing2 = auth_wire;
  trailing2.insert(trailing2.end(), 16, 0xAA);
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(trailing2)), AuthError::MalformedFrame);

  // Bad magic.
  Bytes bad_magic = init_wire;
  bad_magic[0] = 'X';
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_magic)), AuthError::MalformedFrame);

  // Unsupported version.
  Bytes bad_version = init_wire;
  bad_version[4] = 99;
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_version)), AuthError::UnsupportedVersion);

  // Unknown stage value.
  Bytes bad_stage = init_wire;
  bad_stage[5] = 9;
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_stage)), AuthError::InvalidStage);

  // Stage/direction inconsistency.
  Bytes bad_direction = init_wire;
  bad_direction[6] = 2;  // Init must be I2R
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_direction)), AuthError::DirectionMismatch);

  // Non-zero padding inside a fixed identifier field (id "GW-G01" occupies
  // bytes 18..23; the zero padding starts at 24; corrupt a padding byte).
  Bytes bad_id_padding = init_wire;
  bad_id_padding[18 + 20] = 0x01;
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_id_padding)), AuthError::MalformedFrame);

  // Declared total length mismatch.
  Bytes bad_total = init_wire;
  putBe16(bad_total.data() + 8, static_cast<std::uint16_t>(kFixedInitFrameSize + 4));
  GSB_CHECK_ERROR(decodeFixedFrame(ByteSpan(bad_total)), AuthError::MalformedFrame);

  // All-zero identifier field is an empty id.
  GSB_CHECK_ERROR(decodeFixedIdField(ByteSpan(Bytes(48, 0)), 48),
                  AuthError::MalformedFrame);
}

void test_tlv_rejects_truncation_and_malformed_tlv() {
  const Bytes init_wire = encodeTlvFrame(makeFrame(Stage::Init, FrameCodec::Tlv)).take();
  const Bytes auth_wire = encodeTlvFrame(makeFrame(Stage::Confirm, FrameCodec::Tlv)).take();

  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan()), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(init_wire.data(), 3)), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(init_wire.data(), 4)), AuthError::MalformedFrame);

  // Truncated TLV header mid-stream.
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(init_wire.data(), init_wire.size() - 1)),
                  AuthError::MalformedFrame);

  // TLV length overruns the frame. First TLV is version at offset 4.
  Bytes overrun = init_wire;
  putBe16(overrun.data() + 5, 0x0100);
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(overrun)), AuthError::MalformedFrame);

  // Unknown tag appended.
  Bytes unknown_tag = init_wire;
  unknown_tag.push_back(0x77);
  appendBe16(unknown_tag, 1);
  unknown_tag.push_back(0x01);
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(unknown_tag)), AuthError::MalformedFrame);

  // Duplicate mandatory tag (copy the version TLV right after the magic).
  Bytes duplicate;
  duplicate.insert(duplicate.end(), init_wire.begin(), init_wire.begin() + 4);
  duplicate.insert(duplicate.end(), init_wire.begin() + 4, init_wire.begin() + 9);
  duplicate.insert(duplicate.end(), init_wire.begin() + 4, init_wire.end());
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(duplicate)), AuthError::MalformedFrame);

  // Bad magic.
  Bytes bad_magic = auth_wire;
  bad_magic[3] = 'X';
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(bad_magic)), AuthError::MalformedFrame);

  // Oversized frame policy.
  Bytes huge(kMaxFrameBytes + 16, 0);
  huge[0] = 'G';
  huge[1] = 'S';
  huge[2] = 'B';
  huge[3] = 'T';
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(huge)), AuthError::FrameTooLarge);

  // Cross-codec feeds must be rejected by the wrong decoder.
  GSB_CHECK_ERROR(decodeTlvFrame(ByteSpan(encodeFixedFrame(makeFrame(Stage::Init,
                                                                      FrameCodec::Fixed))
                                            .value())),
                  AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeFixedFrame(
                      ByteSpan(encodeTlvFrame(makeFrame(Stage::Init, FrameCodec::Tlv)).value())),
                  AuthError::MalformedFrame);
}

void test_aad_and_payload_mutation() {
  AuthFrame frame = makeFrame(Stage::Respond, FrameCodec::Fixed);
  const Bytes aad1 = buildAad(frame);
  const Bytes aad2 = buildAad(frame);
  GSB_CHECK(aad1 == aad2);

  AuthFrame mutated = frame;
  mutated.initiator_id = "GW-G99";
  GSB_CHECK(buildAad(mutated) != aad1);

  mutated = frame;
  mutated.r_a[0] ^= 0x01;
  GSB_CHECK(buildAad(mutated) != aad1);

  mutated = frame;
  mutated.timestamp_ms += 1;
  GSB_CHECK(buildAad(mutated) != aad1);

  StepPayload payload_input;
  payload_input.direction = Direction::ResponderToInitiator;
  payload_input.target_id = "GW-G01";
  payload_input.r_a = gsb::test::hexArray<kNonceSize>("000102030405060708090a0b0c0d0e0f");
  payload_input.r_b = gsb::test::hexArray<kNonceSize>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
  payload_input.confirm =
      gsb::test::hexArray<kConfirmTagSize>("0102030405060708090a0b0c0d0e0f10");
  const Bytes payload = encodeStepPayload(payload_input).take();
  GSB_CHECK(payload.size() == kStepPayloadSize);
  Bytes bad_payload = payload;
  bad_payload[0] ^= 0xFF;
  GSB_CHECK_ERROR(decodeStepPayload(ByteSpan(bad_payload)), AuthError::MalformedFrame);
  GSB_CHECK_ERROR(decodeStepPayload(ByteSpan(payload.data(), payload.size() - 3)),
                  AuthError::MalformedFrame);
}

}  // namespace

int main() {
  GSB_RUN(test_fixed_roundtrip_all_stages);
  GSB_RUN(test_tlv_roundtrip_all_stages);
  GSB_RUN(test_step_payload_roundtrip);
  GSB_RUN(test_fixed_rejects_truncation_padding_and_garbage);
  GSB_RUN(test_tlv_rejects_truncation_and_malformed_tlv);
  GSB_RUN(test_aad_and_payload_mutation);
  return gsb::test::runSummary("test_frames");
}
