#include <cstdint>

#include "ldacs/frame.hpp"
#include "ldacs/nonce.hpp"
#include "ldacs/replay_window.hpp"

#include "ldacs_test.hpp"

using namespace ldacs;
using ldacs::test::toHex;

namespace {

FrameHeader sampleHeader(FrameType type, Direction direction) {
    FrameHeader header;
    header.type = type;
    header.direction = direction;
    header.authPresent = true;
    header.encrypted = (type == FrameType::DCH);
    header.handover = (type == FrameType::BCCH);
    header.keyEpoch = 0;
    header.icaoAddress = 0x7C8A12;
    header.gsId = 0x1101;
    header.channelId = 7;
    header.superframe = 0x123456;
    header.multiframe = 0xABCD;
    header.payloadLength = 4;
    return header;
}

} // namespace

LDACS_TEST(frame_header_roundtrip_all_types) {
    const FrameType types[] = {FrameType::BCCH, FrameType::CCCH,
                               FrameType::DCCH, FrameType::DCH};
    for (FrameType type : types) {
        Direction direction = (type == FrameType::BCCH || type == FrameType::CCCH)
                                  ? Direction::Downlink
                                  : Direction::Uplink;
        FrameHeader header = sampleHeader(type, direction);

        uint8_t encoded[FRAME_HEADER_SIZE] = {};
        LDACS_CHECK_EQ(FrameCodec::encodeHeader(header, encoded), AuthError::Ok);

        LDACS_CHECK(encoded[0] == static_cast<uint8_t>((PROTOCOL_VERSION << 4) |
                                                      static_cast<uint8_t>(type)));
        LDACS_CHECK(encoded[2] == 0x7C);
        LDACS_CHECK(encoded[3] == 0x8A);
        LDACS_CHECK(encoded[4] == 0x12);
        LDACS_CHECK(encoded[5] == 0x11);
        LDACS_CHECK(encoded[6] == 0x01);
        LDACS_CHECK(encoded[7] == 0x07);
        LDACS_CHECK(encoded[8] == 0x12);
        LDACS_CHECK(encoded[9] == 0x34);
        LDACS_CHECK(encoded[10] == 0x56);
        LDACS_CHECK(encoded[11] == 0xAB);
        LDACS_CHECK(encoded[12] == 0xCD);
        LDACS_CHECK(encoded[13] == 0x00);
        LDACS_CHECK(encoded[14] == 0x00);
        LDACS_CHECK(encoded[15] == 0x04);

        uint8_t expectedSecctl = SECCTL_AUTH;
        if (type == FrameType::DCH) expectedSecctl |= SECCTL_ENC;
        if (type == FrameType::BCCH) expectedSecctl |= SECCTL_HANDOVER;
        if (direction == Direction::Uplink) expectedSecctl |= SECCTL_DIR_UL;
        LDACS_CHECK(encoded[1] == expectedSecctl);

        Bytes payload = {0xDE, 0xAD, 0xBE, 0xEF};
        Bytes tag(FrameCodec::tagSizeFor(header), 0x42);
        Bytes raw = FrameCodec::assemble(encoded, payload, tag);

        FrameParseResult parsed = FrameCodec::parse(raw);
        LDACS_CHECK(parsed.ok());
        const FrameHeader& decoded = parsed.frame.header;
        LDACS_CHECK(decoded.version == PROTOCOL_VERSION);
        LDACS_CHECK(decoded.type == type);
        LDACS_CHECK(decoded.direction == direction);
        LDACS_CHECK(decoded.authPresent == true);
        LDACS_CHECK(decoded.encrypted == (type == FrameType::DCH));
        LDACS_CHECK(decoded.handover == (type == FrameType::BCCH));
        LDACS_CHECK(decoded.icaoAddress == 0x7C8A12u);
        LDACS_CHECK(decoded.gsId == 0x1101u);
        LDACS_CHECK(decoded.channelId == 7u);
        LDACS_CHECK(decoded.superframe == 0x123456u);
        LDACS_CHECK(decoded.multiframe == 0xABCDu);
        LDACS_CHECK(decoded.payloadLength == 4u);
        LDACS_CHECK(parsed.frame.payload == payload);
        LDACS_CHECK(parsed.frame.tag == tag);
        LDACS_CHECK(frameSequence(decoded) == (uint64_t{0x123456} << 16 | 0xABCD));
    }
}

LDACS_TEST(frame_parser_rejects_malformed_structures) {
    FrameHeader header = sampleHeader(FrameType::DCCH, Direction::Uplink);
    Bytes payload(3, 0x11);
    Bytes tag(HMAC_TAG_SIZE, 0x22);
    header.payloadLength = static_cast<uint16_t>(payload.size());
    uint8_t encoded[FRAME_HEADER_SIZE] = {};
    LDACS_CHECK_EQ(FrameCodec::encodeHeader(header, encoded), AuthError::Ok);
    Bytes good = FrameCodec::assemble(encoded, payload, tag);

    // Truncated header.
    LDACS_CHECK_EQ(FrameCodec::parse(Bytes(good.begin(), good.begin() + 8)).error,
                   AuthError::MalformedFrame);

    // Truncated tag.
    LDACS_CHECK_EQ(FrameCodec::parse(Bytes(good.begin(), good.end() - 4)).error,
                   AuthError::MalformedFrame);

    // Wrong protocol version nibble.
    Bytes badVersion = good;
    badVersion[0] = static_cast<uint8_t>((2 << 4) | static_cast<uint8_t>(FrameType::DCCH));
    LDACS_CHECK_EQ(FrameCodec::parse(badVersion).error, AuthError::MalformedFrame);

    // Unknown frame type nibble.
    Bytes badType = good;
    badType[0] = static_cast<uint8_t>((PROTOCOL_VERSION << 4) | 0x0F);
    LDACS_CHECK_EQ(FrameCodec::parse(badType).error, AuthError::MalformedFrame);

    // Reserved security-control bit set.
    Bytes reservedSec = good;
    reservedSec[1] |= 0x02;
    LDACS_CHECK_EQ(FrameCodec::parse(reservedSec).error, AuthError::MalformedFrame);

    // Reserved flags byte bit set.
    Bytes reservedFlags = good;
    reservedFlags[13] |= 0x02;
    LDACS_CHECK_EQ(FrameCodec::parse(reservedFlags).error, AuthError::MalformedFrame);

    // Payload length field inconsistent with actual bytes.
    Bytes badLength = good;
    badLength[14] = 0x00;
    badLength[15] = 0x04; // claims 4 payload bytes but only 3 follow
    LDACS_CHECK_EQ(FrameCodec::parse(badLength).error, AuthError::MalformedFrame);

    // Trailing bytes after the tag.
    Bytes trailing = good;
    trailing.push_back(0x00);
    LDACS_CHECK_EQ(FrameCodec::parse(trailing).error, AuthError::MalformedFrame);

    // Zero ICAO address is invalid.
    Bytes zeroIcao = good;
    zeroIcao[2] = zeroIcao[3] = zeroIcao[4] = 0x00;
    LDACS_CHECK_EQ(FrameCodec::parse(zeroIcao).error, AuthError::MalformedFrame);

    // Encoder rejects an over-wide superframe.
    FrameHeader badCounter = header;
    badCounter.superframe = 0x01000000u;
    LDACS_CHECK_EQ(FrameCodec::encodeHeader(badCounter, encoded),
                   AuthError::InvalidArgument);
}

LDACS_TEST(nonce_embeds_all_identity_fields_uniquely) {
    FrameHeader header = sampleHeader(FrameType::DCH, Direction::Uplink);
    header.keyEpoch = 1;
    Nonce nonce = buildNonce(header);

    LDACS_CHECK(toHex(nonce.data(), nonce.size()) ==
                "7c8a1211010703123456abcd");

    auto differs = [&](const FrameHeader& other) {
        return buildNonce(other) != nonce;
    };
    FrameHeader changedIcao = header;
    changedIcao.icaoAddress = 0x7C8A13;
    LDACS_CHECK(differs(changedIcao));

    FrameHeader changedGs = header;
    changedGs.gsId = 0x1102;
    LDACS_CHECK(differs(changedGs));

    FrameHeader changedChannel = header;
    changedChannel.channelId = 8;
    LDACS_CHECK(differs(changedChannel));

    FrameHeader changedDirection = header;
    changedDirection.direction = Direction::Downlink;
    LDACS_CHECK(differs(changedDirection));

    FrameHeader changedEpoch = header;
    changedEpoch.keyEpoch = 0;
    LDACS_CHECK(differs(changedEpoch));

    FrameHeader changedSuperframe = header;
    changedSuperframe.superframe = 0x123457;
    LDACS_CHECK(differs(changedSuperframe));

    FrameHeader changedMultiframe = header;
    changedMultiframe.multiframe = 0xABCE;
    LDACS_CHECK(differs(changedMultiframe));

    // Same tuple yields the same deterministic nonce.
    LDACS_CHECK(buildNonce(header) == nonce);
}

LDACS_TEST(replay_sliding_window_detects_duplicates_and_rollback) {
    SlidingWindow window(64);
    LDACS_CHECK(window.check(1000) == ReplayDecision::Fresh);
    LDACS_CHECK(window.check(1001) == ReplayDecision::Fresh);
    LDACS_CHECK(window.check(1000) == ReplayDecision::Duplicate);
    LDACS_CHECK(window.check(1001) == ReplayDecision::Duplicate);

    // A small rollback inside the window is an unseen old counter -> Fresh?
    // No: sequence 999 is below highest 1001 by distance 2 and was never
    // seen, so the window accepts it as a legitimate out-of-order frame.
    LDACS_CHECK(window.check(999) == ReplayDecision::Fresh);
    // Replaying that late frame is now a duplicate.
    LDACS_CHECK(window.check(999) == ReplayDecision::Duplicate);

    // A counter far behind the window floor is rejected as rollback.
    LDACS_CHECK(window.check(100) == ReplayDecision::TooOld);

    // Advancing far ahead evicts old bits; the window keeps working.
    LDACS_CHECK(window.check(5000) == ReplayDecision::Fresh);
    LDACS_CHECK(window.check(4900) == ReplayDecision::TooOld);
    LDACS_CHECK(window.check(5001) == ReplayDecision::Fresh);

    AntiReplayTracker tracker(64);
    ReplayDecision first = tracker.checkAndRecord(
        0x7C8A12, 0x1101, 7, Direction::Downlink, ChannelClass::Control, 5);
    LDACS_CHECK(first == ReplayDecision::Fresh);
    LDACS_CHECK(tracker.checkAndRecord(0x7C8A12, 0x1101, 7, Direction::Downlink,
                                     ChannelClass::Control, 5) ==
                ReplayDecision::Duplicate);
    // A different aircraft / context has an independent window.
    LDACS_CHECK(tracker.checkAndRecord(0x3D2F9B, 0x1101, 7, Direction::Downlink,
                                     ChannelClass::Control, 5) ==
                ReplayDecision::Fresh);
    LDACS_CHECK(tracker.checkAndRecord(0x7C8A12, 0x2202, 12, Direction::Downlink,
                                     ChannelClass::Control, 5) ==
                ReplayDecision::Fresh);
    LDACS_CHECK(tracker.contextCount() == 3u);
}
