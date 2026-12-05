#include "test_framework.hpp"

#include "mioty/frame.hpp"
#include "mioty/common.hpp"

using namespace mioty;

namespace {

const Bytes kKey = hexToBytes("000102030405060708090a0b0c0d0e0f");
const Eui64 kEui = euiFromHex("0200000000000001");
const std::uint16_t kShort = 0x1234;

Bytes samplePlaintext() {
    return Bytes{0x48, 0x45, 0x4c, 0x4c, 0x4f, 0x2d, 0x4d, 0x49,
                 0x4f, 0x54, 0x59, 0x2d, 0x54, 0x53, 0x2d, 0x55,
                 0x4e, 0x42};
}

} // namespace

MIOTY_TEST_CASE(frame_seal_open_roundtrip_and_layout) {
    const Bytes plain = samplePlaintext();
    auto sealed = sealFrame(kKey, FrameType::UplinkData, Direction::Uplink, kEui,
                            kShort, 0x01020304u, plain);
    MIOTY_CHECK(sealed.ok());
    const Bytes& wire = sealed.value();

    MIOTY_CHECK(wire.size() == FRAME_HEADER_SIZE + plain.size() + FRAME_TAG_SIZE);
    MIOTY_CHECK(wire[0] == PROTOCOL_VERSION);
    MIOTY_CHECK(wire[1] == static_cast<std::uint8_t>(FrameType::UplinkData));
    MIOTY_CHECK(wire[2] == 0x00); // uplink direction, reserved zero
    MIOTY_CHECK(loadBe16(wire.data() + 3) == kShort);
    for (int i = 0; i < 8; ++i) MIOTY_CHECK(wire[5 + i] == kEui[i]);
    MIOTY_CHECK(loadBe32(wire.data() + 13) == 0x01020304u);
    MIOTY_CHECK(loadBe16(wire.data() + 17) == static_cast<std::uint16_t>(plain.size()));

    auto opened = openFrame(kKey, wire);
    MIOTY_CHECK(opened.ok());
    MIOTY_CHECK(opened.value().plaintext == plain);
    MIOTY_CHECK(opened.value().header.counter == 0x01020304u);
    MIOTY_CHECK(opened.value().header.direction() == Direction::Uplink);

    // Downlink sets the direction bit.
    auto down = sealFrame(kKey, FrameType::DownlinkData, Direction::Downlink, kEui,
                          kShort, 9, plain);
    MIOTY_CHECK(down.ok());
    MIOTY_CHECK(down.value()[2] == FLAG_DIRECTION_DOWNLINK);
    auto downOpened = openFrame(kKey, down.value());
    MIOTY_CHECK(downOpened.ok());
    MIOTY_CHECK(downOpened.value().header.direction() == Direction::Downlink);
    MIOTY_CHECK(downOpened.value().plaintext == plain);
}

MIOTY_TEST_CASE(frame_empty_payload_roundtrip) {
    auto sealed = sealFrame(kKey, FrameType::AttachRequest, Direction::Uplink, kEui,
                            kShort, 0, Bytes{});
    MIOTY_CHECK(sealed.ok());
    MIOTY_CHECK(sealed.value().size() == FRAME_HEADER_SIZE + FRAME_TAG_SIZE);
    auto opened = openFrame(kKey, sealed.value());
    MIOTY_CHECK(opened.ok());
    MIOTY_CHECK(opened.value().plaintext.empty());
}

MIOTY_TEST_CASE(frame_tampering_is_cmac_invalid) {
    const Bytes plain = samplePlaintext();
    Bytes wire = sealFrame(kKey, FrameType::UplinkData, Direction::Uplink, kEui,
                           kShort, 1, plain).value();

    // Tag byte flip.
    Bytes badTag = wire;
    badTag.back() ^= 0x01;
    MIOTY_CHECK(openFrame(kKey, badTag).error() == Error::CmacInvalid);

    // Ciphertext byte flip.
    Bytes badCt = wire;
    badCt[FRAME_HEADER_SIZE + 2] ^= 0xFF;
    MIOTY_CHECK(openFrame(kKey, badCt).error() == Error::CmacInvalid);

    // Header counter flip.
    Bytes badHdr = wire;
    badHdr[13] ^= 0x01;
    MIOTY_CHECK(openFrame(kKey, badHdr).error() == Error::CmacInvalid);

    // Wrong key.
    MIOTY_CHECK(openFrame(hexToBytes("11111111111111111111111111111111"), wire)
                    .error() == Error::CmacInvalid);
}

MIOTY_TEST_CASE(frame_truncation_and_length_errors) {
    Bytes wire = sealFrame(kKey, FrameType::UplinkData, Direction::Uplink, kEui,
                           kShort, 1, samplePlaintext()).value();

    Bytes truncated(wire.begin(), wire.end() - 5);
    // Header still declares 18 payload bytes but the buffer lost 4 tag bytes
    // and 1 ciphertext byte -> exact-size check fails.
    MIOTY_CHECK(openFrame(kKey, truncated).error() == Error::FrameLengthMismatch);

    Bytes tooShortTag(wire.begin(), wire.begin() + FRAME_HEADER_SIZE + 2);
    MIOTY_CHECK(openFrame(kKey, tooShortTag).error() == Error::FrameTooShort);

    Bytes tooShortHeader(wire.begin(), wire.begin() + 10);
    MIOTY_CHECK(openFrame(kKey, tooShortHeader).error() == Error::FrameTooShort);

    Bytes appended = wire;
    appended.push_back(0x00);
    MIOTY_CHECK(openFrame(kKey, appended).error() == Error::FrameLengthMismatch);

    Bytes removedOne = wire;
    removedOne.pop_back();
    MIOTY_CHECK(openFrame(kKey, removedOne).error() == Error::FrameLengthMismatch);
}

MIOTY_TEST_CASE(frame_signed_reserved_bits_and_bad_version_rejected) {
    const Bytes plain = samplePlaintext();

    // A frame with reserved flag bits set but a valid CMAC (signed by a key
    // holder) must still be rejected by the header rules.
    FrameHeader reserved = makeHeader(FrameType::UplinkData, Direction::Uplink, kEui,
                                      kShort, 1);
    reserved.flags |= 0x04; // reserved bit 2
    Bytes reservedWire = sealFrame(kKey, reserved, plain).value();
    MIOTY_CHECK(openFrame(kKey, reservedWire).error() == Error::ReservedBitsSet);

    // Unsupported version, correctly authenticated.
    FrameHeader future = makeHeader(FrameType::UplinkData, Direction::Uplink, kEui,
                                    kShort, 1);
    future.version = 2;
    Bytes futureWire = sealFrame(kKey, future, plain).value();
    MIOTY_CHECK(openFrame(kKey, futureWire).error() == Error::BadVersion);

    // Unknown frame type byte, correctly authenticated.
    FrameHeader unknown = makeHeader(FrameType::UplinkData, Direction::Uplink, kEui,
                                     kShort, 1);
    unknown.type = static_cast<FrameType>(0x7F);
    Bytes unknownWire = sealFrame(kKey, unknown, plain).value();
    MIOTY_CHECK(openFrame(kKey, unknownWire).error() == Error::UnknownFrameType);

    // Type/direction inconsistency with valid tag.
    FrameHeader mixed = makeHeader(FrameType::UplinkData, Direction::Downlink, kEui,
                                   kShort, 1);
    Bytes mixedWire = sealFrame(kKey, mixed, plain).value();
    MIOTY_CHECK(openFrame(kKey, mixedWire).error() == Error::DirectionReflection);
}

MIOTY_TEST_CASE(frame_bad_key_length) {
    Bytes wire(32, 0);
    MIOTY_CHECK(openFrame(Bytes(15, 0), wire).error() == Error::BadKeyLength);
    MIOTY_CHECK(sealFrame(Bytes(15, 0), FrameType::UplinkData, Direction::Uplink,
                         kEui, kShort, 0, Bytes{}).error() == Error::BadKeyLength);
}
