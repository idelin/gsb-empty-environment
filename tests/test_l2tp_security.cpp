#include <l2tp_security/l2tpv3.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace l2tpsec;

namespace {

int g_checkCount = 0;
int g_failureCount = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checkCount;                                                                          \
        if (!(condition)) {                                                                      \
            ++g_failureCount;                                                                    \
            std::cerr << "CHECK failed: " << __FILE__ << ':' << __LINE__ << " " #condition       \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (false)

ByteString hexBytes(const std::string& hexadecimal) {
    ByteString bytes;
    bytes.reserve(hexadecimal.size() / 2);
    for (std::size_t index = 0; index + 1 < hexadecimal.size(); index += 2) {
        const std::string part = hexadecimal.substr(index, 2);
        bytes.push_back(static_cast<Byte>(std::stoul(part, nullptr, 16)));
    }
    return bytes;
}

ByteString textBytes(const std::string& text) {
    return ByteString(text.begin(), text.end());
}

std::string hexString(const ByteString& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (Byte value : bytes) {
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 0x0F]);
    }
    return result;
}

template <typename Function>
bool throwsAny(Function function) {
    try {
        function();
    } catch (...) {
        return true;
    }
    return false;
}

ControlChannelConfig testChannelConfig(const ByteString& localNonce) {
    ControlChannelConfig config;
    config.sharedSecret = textBytes("pair-wise-l2tpv3-shared-secret");
    config.localNonce = localNonce;
    return config;
}

ByteString buildDataPacket(std::uint32_t sessionId, const ByteString& cookie,
                           const ByteString& frame) {
    ByteString packet = encodeBe32(sessionId);
    packet.insert(packet.end(), cookie.begin(), cookie.end());
    packet.insert(packet.end(), frame.begin(), frame.end());
    return packet;
}

void testSha256AndHmacKnownVectors() {
    CHECK(hexString(Sha256::hash(textBytes("abc"))) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hexString(Sha256::hash(ByteString{})) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const ByteString hmac = hmacSha256(
        textBytes("key"), textBytes("The quick brown fox jumps over the lazy dog"));
    CHECK(hexString(hmac) ==
          "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
    CHECK(constantTimeEqual(hmac, hmac));
    ByteString mutated = hmac;
    mutated[0] ^= 1;
    CHECK(!constantTimeEqual(hmac, mutated));
}

void testControlHeaderAndAvpBoundaries() {
    ControlMessage message;
    message.header.controlConnectionId = 0x11223344U;
    message.header.ns = 0x1234U;
    message.header.nr = 0x5678U;

    Avp messageType = messageTypeAvp(kSccrqMessageType);
    Avp vendorAvp;
    vendorAvp.mandatory = false;
    vendorAvp.vendorId = 0x1234U;
    vendorAvp.attributeType = 0x4321U;
    vendorAvp.value = {0x01, 0x02, 0x03, 0x04};
    Avp emptyValueAvp;
    emptyValueAvp.vendorId = 0;
    emptyValueAvp.attributeType = 9;

    message.avps.push_back(messageType);
    message.avps.push_back(vendorAvp);
    message.avps.push_back(emptyValueAvp);

    const ByteString packet = encodeControlMessage(message);
    CHECK(packet.size() == 12U + 8U + 10U + 6U);
    CHECK(readBe16(packet.data()) == kControlRequiredWord);
    CHECK(readBe16(packet.data() + 2) == static_cast<std::uint16_t>(packet.size()));
    CHECK(readBe32(packet.data() + 4) == 0x11223344U);
    CHECK(readBe16(packet.data() + 8) == 0x1234U);
    CHECK(readBe16(packet.data() + 10) == 0x5678U);

    const ControlParseResult parsed = parseControlPacket(packet);
    CHECK(parsed.ok);
    CHECK(parsed.error.empty());
    CHECK(parsed.message.avps.size() == 3U);
    CHECK(parsed.message.header.controlConnectionId == 0x11223344U);
    CHECK(parsed.message.header.ns == 0x1234U);
    CHECK(parsed.message.header.nr == 0x5678U);
    CHECK(parsed.message.avps[0].attributeType == kMessageTypeAvpType);
    CHECK(parsed.message.avps[0].mandatory);
    CHECK(parsed.message.avps[0].value == encodeBe16(kSccrqMessageType));
    CHECK(parsed.message.avps[1].vendorId == 0x1234U);
    CHECK(parsed.message.avps[1].attributeType == 0x4321U);
    CHECK(parsed.message.avps[1].value == ByteString({1, 2, 3, 4}));
    CHECK(parsed.message.avps[1].wireOffset == 20U);
    CHECK(parsed.message.avps[2].value.empty());
    CHECK(encodeControlMessage(parsed.message) == packet);

    ByteString truncatedHeader(10, 0);
    const ControlParseResult truncated = parseControlPacket(truncatedHeader);
    CHECK(!truncated.ok);
    CHECK(truncated.hasAlert(AlertCode::MalformedControlHeader));

    ByteString badVersion = packet;
    writeBe16(badVersion.data(), kControlFlagT | kControlFlagL | kControlFlagS | 2U);
    CHECK(!parseControlPacket(badVersion).ok);

    ByteString missingSBit = packet;
    writeBe16(missingSBit.data(), kControlFlagT | kControlFlagL | kControlVersion3);
    CHECK(!parseControlPacket(missingSBit).ok);

    ByteString badLength = packet;
    writeBe16(badLength.data() + 2, static_cast<std::uint16_t>(packet.size() - 1));
    const ControlParseResult lengthMismatch = parseControlPacket(badLength);
    CHECK(!lengthMismatch.ok);
    CHECK(lengthMismatch.hasAlert(AlertCode::ControlLengthOutOfRange));

    ByteString shortAvpLength = packet;
    writeBe16(shortAvpLength.data() + 12, kAvpFlagMandatory | 5U);
    const ControlParseResult shortAvp = parseControlPacket(shortAvpLength);
    CHECK(!shortAvp.ok);
    CHECK(shortAvp.hasAlert(AlertCode::AvpLengthTooSmall));

    ByteString overlongAvp = packet;
    writeBe16(overlongAvp.data() + 12, 1000U & kAvpLengthMask);
    const ControlParseResult overlong = parseControlPacket(overlongAvp);
    CHECK(!overlong.ok);
    CHECK(overlong.hasAlert(AlertCode::AvpLengthExceedsPacket));

    ByteString truncatedAvpHeader(kControlHeaderSize + 1, 0);
    writeBe16(truncatedAvpHeader.data(), kControlRequiredWord);
    writeBe16(truncatedAvpHeader.data() + 2, kControlHeaderSize + 1U);
    const ControlParseResult truncatedAvp = parseControlPacket(truncatedAvpHeader);
    CHECK(!truncatedAvp.ok);
    CHECK(truncatedAvp.hasAlert(AlertCode::AvpHeaderTruncated));

    Avp maximumAvp;
    maximumAvp.attributeType = 777U;
    maximumAvp.value.assign(kAvpLengthMaximum - kAvpHeaderSize, 0x7E);
    ControlMessage maximumMessage;
    maximumMessage.avps.push_back(maximumAvp);
    const ByteString maximumPacket = encodeControlMessage(maximumMessage);
    CHECK(maximumPacket.size() == kControlHeaderSize + kAvpLengthMaximum);
    const ControlParseResult maximumParsed = parseControlPacket(maximumPacket);
    CHECK(maximumParsed.ok);
    CHECK(maximumParsed.message.avps[0].value.size() ==
          kAvpLengthMaximum - kAvpHeaderSize);

    Avp tooLargeAvp = maximumAvp;
    tooLargeAvp.value.push_back(0x7F);
    CHECK(throwsAny([&] { return encodeAvp(tooLargeAvp); }));
}

void testUnknownMandatoryAvpAndZeroControlConnectionId() {
    ControlMessage unknownMandatory;
    unknownMandatory.header.controlConnectionId = 0;
    unknownMandatory.avps.push_back(messageTypeAvp(kSccrqMessageType));
    Avp unknown;
    unknown.mandatory = true;
    unknown.attributeType = 9999U;
    unknown.value = {0x01};
    unknownMandatory.avps.push_back(unknown);
    const ByteString packet = encodeControlMessage(unknownMandatory);

    const ControlParseResult parsed = parseControlPacket(packet);
    CHECK(parsed.ok);
    CHECK(parsed.hasTunnelTerminationAlert());
    CHECK(parsed.hasAlert(AlertCode::UnknownMandatoryAvp));

    ControlChannel channel(testChannelConfig(hexBytes(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")));
    const ControlChannel::ReceiveOutcome outcome = channel.receive(packet);
    CHECK(outcome.status == ControlChannel::ReceiveStatus::Terminated);
    CHECK(outcome.reason.find("termination") != std::string::npos);

    ControlMessage zeroCcidReply;
    zeroCcidReply.header.controlConnectionId = 0;
    zeroCcidReply.avps.push_back(messageTypeAvp(kSccrpMessageType));
    const ByteString replyPacket = encodeControlMessage(zeroCcidReply);
    const ControlParseResult replyParsed = parseControlPacket(replyPacket);
    CHECK(replyParsed.hasTunnelTerminationAlert());
    CHECK(replyParsed.hasAlert(AlertCode::ZeroControlConnectionId));

    ControlChannel replyChannel(testChannelConfig(hexBytes(
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")));
    const ControlChannel::ReceiveOutcome replyOutcome = replyChannel.receive(replyPacket);
    CHECK(replyOutcome.status == ControlChannel::ReceiveStatus::Terminated);

    ControlMessage permittedFirstSccrq;
    permittedFirstSccrq.header.controlConnectionId = 0;
    permittedFirstSccrq.avps.push_back(messageTypeAvp(kSccrqMessageType));
    permittedFirstSccrq.avps.push_back(
        controlNonceAvp(hexBytes("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc")));
    const ByteString firstPacket = encodeControlMessage(permittedFirstSccrq);
    const ControlParseResult firstParsed = parseControlPacket(firstPacket);
    CHECK(firstParsed.ok);
    CHECK(!firstParsed.hasAlert(AlertCode::ZeroControlConnectionId));
}

void testMessageDigestTamperingMissingAndReplay() {
    const ByteString secret = textBytes("pair-wise-l2tpv3-shared-secret");
    const ByteString nonceA = hexBytes(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    const ByteString nonceB = hexBytes(
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");

    ControlChannel initiator(testChannelConfig(nonceA));
    ControlChannel responder(testChannelConfig(nonceB));

    const ByteString sccrq = initiator.buildSccrq(0);
    const ControlChannel::ReceiveOutcome sccrqOutcome = responder.receive(sccrq);
    CHECK(sccrqOutcome.status == ControlChannel::ReceiveStatus::Accepted);
    CHECK(responder.peerNonce() == nonceA);
    CHECK(responder.nextReceiveSequence() == 1);
    CHECK(initiator.nextSendSequence() == 1);

    const ByteString sccrp = responder.buildControlMessage(
        0x1000U, kSccrpMessageType, {controlNonceAvp(responder.localNonce())});
    const ControlParseResult sccrpParsed = parseControlPacket(sccrp);
    CHECK(sccrpParsed.ok);
    CHECK(sccrpParsed.message.avps.front().attributeType == kMessageDigestAvpType);
    CHECK(sccrpParsed.message.avps.front().value[0] == kDigestAlgorithmHmacSha256);
    CHECK(sccrpParsed.message.avps.front().value.size() == 33U);

    const ControlChannel::ReceiveOutcome sccrpOutcome = initiator.receive(sccrp);
    CHECK(sccrpOutcome.status == ControlChannel::ReceiveStatus::Accepted);
    CHECK(initiator.peerNonce() == nonceB);
    CHECK(initiator.nextReceiveSequence() == 1);
    CHECK(initiator.lastReceivedNr() == 1);

    const ByteString scccn = initiator.buildControlMessage(0x1000U, kScccnMessageType, {});
    const ControlParseResult scccnParsed = parseControlPacket(scccn);
    CHECK(scccnParsed.ok);
    CHECK(scccnParsed.message.avps.front().attributeType == kMessageDigestAvpType);
    CHECK(scccnParsed.message.header.ns == 1);
    CHECK(scccnParsed.message.header.nr == 1);

    DigestLocation digestLocation;
    CHECK(locateDigestInRaw(scccn, digestLocation));
    CHECK(digestLocation.digestLength == kSha256DigestSize);
    ByteString zeroedScccn = scccn;
    std::fill(zeroedScccn.begin() + static_cast<std::ptrdiff_t>(digestLocation.digestOffset),
              zeroedScccn.begin() +
                  static_cast<std::ptrdiff_t>(digestLocation.digestOffset +
                                              digestLocation.digestLength),
              0);
    const ByteString expectedDigest =
        computeControlDigest(secret, nonceA, nonceB, zeroedScccn);
    const ByteString actualDigest(
        scccn.begin() + static_cast<std::ptrdiff_t>(digestLocation.digestOffset),
        scccn.begin() +
            static_cast<std::ptrdiff_t>(digestLocation.digestOffset +
                                         digestLocation.digestLength));
    CHECK(constantTimeEqual(expectedDigest, actualDigest));

    const ControlChannel::ReceiveOutcome scccnOutcome = responder.receive(scccn);
    CHECK(scccnOutcome.status == ControlChannel::ReceiveStatus::Accepted);
    CHECK(responder.nextReceiveSequence() == 2);
    CHECK(scccnOutcome.message.header.nr == 1);

    const ControlChannel::ReceiveOutcome replayOutcome = responder.receive(scccn);
    CHECK(replayOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(replayOutcome.reason.find("Replayed") != std::string::npos);
    CHECK(responder.nextReceiveSequence() == 2);

    ByteString tamperedMessageType = scccn;
    tamperedMessageType.back() ^= 0x01;
    const ControlChannel::ReceiveOutcome tamperedOutcome =
        responder.receive(tamperedMessageType);
    CHECK(tamperedOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(tamperedOutcome.reason.find("authentication") != std::string::npos);
    CHECK(responder.nextReceiveSequence() == 2);

    ByteString tamperedDigest = scccn;
    DigestLocation tamperedLocation;
    CHECK(locateDigestInRaw(tamperedDigest, tamperedLocation));
    tamperedDigest[tamperedLocation.digestOffset] ^= 0x01;
    const ControlChannel::ReceiveOutcome digestTamperOutcome =
        responder.receive(tamperedDigest);
    CHECK(digestTamperOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(digestTamperOutcome.hasAlert(AlertCode::BadMessageDigest));
    CHECK(responder.nextReceiveSequence() == 2);

    ControlChannelConfig wrongSecretConfig = testChannelConfig(nonceB);
    wrongSecretConfig.sharedSecret = textBytes("attacker-controlled-secret");
    ControlChannel wrongSecretResponder(wrongSecretConfig);
    wrongSecretResponder.setPeerNonce(nonceA);
    const ControlChannel::ReceiveOutcome wrongSecretOutcome =
        wrongSecretResponder.receive(scccn);
    CHECK(wrongSecretOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(wrongSecretOutcome.hasAlert(AlertCode::BadMessageDigest));
    CHECK(wrongSecretResponder.nextReceiveSequence() == 0);

    ControlMessage missingDigestMessage;
    missingDigestMessage.header.controlConnectionId = 0x1000U;
    missingDigestMessage.header.ns = 20;
    missingDigestMessage.avps.push_back(messageTypeAvp(kScccnMessageType));
    const ByteString missingDigestPacket = encodeControlMessage(missingDigestMessage);
    const ControlChannel::ReceiveOutcome missingDigestOutcome =
        responder.receive(missingDigestPacket);
    CHECK(missingDigestOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(missingDigestOutcome.hasAlert(AlertCode::MessageDigestNotFirst));
    CHECK(responder.nextReceiveSequence() == 2);

    ControlMessage digestAfterMessageType;
    digestAfterMessageType.header.controlConnectionId = 0x1000U;
    digestAfterMessageType.header.ns = 21;
    digestAfterMessageType.avps.push_back(messageTypeAvp(kScccnMessageType));
    digestAfterMessageType.avps.push_back(
        messageDigestAvp(kDigestAlgorithmHmacSha256, ByteString(kSha256DigestSize, 0)));
    const ByteString digestAfterPacket = encodeControlMessage(digestAfterMessageType);
    const ControlChannel::ReceiveOutcome wrongPositionOutcome =
        responder.receive(digestAfterPacket);
    CHECK(wrongPositionOutcome.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(wrongPositionOutcome.hasAlert(AlertCode::MessageDigestNotFirst));
    CHECK(responder.nextReceiveSequence() == 2);
}

void testRfc1982SequenceWrapAndReplay() {
    CHECK(serialLess(0, 1));
    CHECK(serialLess(65535U, 0));
    CHECK(!serialLess(100U, 0));
    CHECK(serialGreater(0U, 65535U));

    ReplayWindow window(0, 64);
    CHECK(window.accept(0).accepted);
    CHECK(!window.accept(0).accepted);
    CHECK(window.expected() == 1);
    CHECK(window.accept(1).accepted);
    CHECK(!window.accept(1).accepted);

    CHECK(window.accept(2).accepted);
    CHECK(!window.accept(2).accepted);
    CHECK(window.accept(3).accepted);
    CHECK(window.expected() == 4);

    ReplayWindow wrapWindow(65535, 64);
    SequenceAcceptResult wrapFirst = wrapWindow.accept(65535);
    CHECK(wrapFirst.accepted);
    CHECK(wrapFirst.advanced);
    CHECK(wrapWindow.expected() == 0);
    CHECK(!wrapWindow.accept(65535).accepted);
    CHECK(wrapWindow.accept(0).accepted);
    CHECK(wrapWindow.expected() == 1);
    CHECK(!wrapWindow.accept(0).accepted);
    CHECK(wrapWindow.accept(1).accepted);

    ReplayWindow oldWindow(100, 64);
    CHECK(!oldWindow.accept(99).accepted);
    CHECK(oldWindow.accept(100).accepted);
    CHECK(!oldWindow.accept(100).accepted);
    CHECK(oldWindow.accept(101).accepted);

    ReplayWindow limitWindow(0, 64);
    CHECK(limitWindow.accept(63).accepted);
    CHECK(!limitWindow.accept(64).accepted);
    CHECK(limitWindow.expected() == 0);

    const ByteString nonceA = hexBytes(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    ControlChannelConfig config = testChannelConfig(hexBytes(
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
    config.initialReceiveSequence = 65535;
    ControlChannel channel(config);

    ControlMessage wrappedSccrq;
    wrappedSccrq.header.controlConnectionId = 0;
    wrappedSccrq.header.ns = 65535;
    wrappedSccrq.avps.push_back(messageTypeAvp(kSccrqMessageType));
    wrappedSccrq.avps.push_back(controlNonceAvp(nonceA));
    const ByteString wrappedPacket = encodeControlMessage(wrappedSccrq);

    const ControlChannel::ReceiveOutcome first = channel.receive(wrappedPacket);
    CHECK(first.status == ControlChannel::ReceiveStatus::Accepted);
    CHECK(channel.nextReceiveSequence() == 0);

    const ControlChannel::ReceiveOutcome replay = channel.receive(wrappedPacket);
    CHECK(replay.status == ControlChannel::ReceiveStatus::Dropped);
    CHECK(replay.hasAlert(AlertCode::SequenceReplay));
    CHECK(channel.nextReceiveSequence() == 0);

    ControlMessage wrappedNext = wrappedSccrq;
    wrappedNext.header.ns = 0;
    const ByteString nextPacket = encodeControlMessage(wrappedNext);
    const ControlChannel::ReceiveOutcome next = channel.receive(nextPacket);
    CHECK(next.status == ControlChannel::ReceiveStatus::Accepted);
    CHECK(channel.nextReceiveSequence() == 1);
    CHECK(channel.receive(nextPacket).status == ControlChannel::ReceiveStatus::Dropped);
}

void testHiddenAvpChainRandomVectorAndPadding() {
    const ByteString secret = textBytes("pair-wise-l2tpv3-shared-secret");
    const ByteString randomVector = hexBytes("000102030405060708090a0b0c0d0e0f");
    HiddenAvpCodec codec(secret);

    ByteString longPlainValue(73);
    for (std::size_t index = 0; index < longPlainValue.size(); ++index) {
        longPlainValue[index] = static_cast<Byte>('A' + (index % 26));
    }

    const ByteString multiBlockCipher =
        codec.encodeValue(1234U, randomVector, longPlainValue);
    CHECK(multiBlockCipher.size() == 2U + longPlainValue.size());
    HiddenDecodeResult multiBlockDecoded =
        codec.decodeValue(1234U, randomVector, multiBlockCipher);
    CHECK(multiBlockDecoded.ok);
    CHECK(multiBlockDecoded.value == longPlainValue);
    CHECK(multiBlockDecoded.paddingLength == 0);

    const ByteString padding(9, 0x5AU);
    const ByteString paddedCipher =
        codec.encodeValue(4321U, randomVector, longPlainValue, padding);
    CHECK(paddedCipher.size() == 2U + longPlainValue.size() + padding.size());
    HiddenDecodeResult paddedDecoded =
        codec.decodeValue(4321U, randomVector, paddedCipher);
    CHECK(paddedDecoded.ok);
    CHECK(paddedDecoded.value == longPlainValue);
    CHECK(paddedDecoded.paddingLength == padding.size());

    ByteString badLengthSubformat = encodeBe16(1000U);
    badLengthSubformat.insert(badLengthSubformat.end(), 10, 0xAA);
    const ByteString badLengthCipher =
        codec.encryptSubformat(200U, randomVector, badLengthSubformat);
    const HiddenDecodeResult badLengthDecoded =
        codec.decodeValue(200U, randomVector, badLengthCipher);
    CHECK(!badLengthDecoded.ok);

    const HiddenDecodeResult missingVectorDecoded =
        codec.decodeValue(1234U, ByteString{}, multiBlockCipher);
    CHECK(!missingVectorDecoded.ok);

    std::vector<Avp> missingVectorMessage;
    Avp orphanHidden;
    orphanHidden.hidden = true;
    orphanHidden.attributeType = 9001U;
    orphanHidden.value = {0x01, 0x02, 0x03};
    missingVectorMessage.push_back(orphanHidden);
    const HiddenMessageResult missingProcessor =
        decodeHiddenAvps(missingVectorMessage, secret);
    CHECK(!missingProcessor.ok);
    CHECK(!missingProcessor.alerts.empty());
    CHECK(missingProcessor.alerts.front().code == AlertCode::MissingRandomVector);

    Avp sensitive;
    sensitive.mandatory = true;
    sensitive.attributeType = 100U;
    sensitive.value = textBytes("username=operator;password=supersecret");
    const Avp hiddenSensitive = codec.hideAvp(sensitive, randomVector);
    CHECK(hiddenSensitive.hidden);
    CHECK(hiddenSensitive.value.size() >= sensitive.value.size() + 2U);

    std::vector<Avp> hiddenMessage;
    hiddenMessage.push_back(randomVectorAvp(randomVector));
    hiddenMessage.push_back(hiddenSensitive);
    const HiddenMessageResult decoded = decodeHiddenAvps(hiddenMessage, secret);
    CHECK(decoded.ok);
    CHECK(decoded.decodedValues.size() == 1U);
    CHECK(!hiddenMessage[1].hidden);
    CHECK(hiddenMessage[1].value == sensitive.value);

    Avp secondSensitive;
    secondSensitive.attributeType = 101U;
    secondSensitive.value = longPlainValue;
    const Avp hiddenSecond = codec.hideAvp(secondSensitive, randomVector);
    std::vector<Avp> multipleHidden;
    multipleHidden.push_back(randomVectorAvp(randomVector));
    multipleHidden.push_back(hiddenSensitive);
    multipleHidden.push_back(hiddenSecond);
    const HiddenMessageResult multipleDecoded =
        decodeHiddenAvps(multipleHidden, secret);
    CHECK(multipleDecoded.ok);
    CHECK(multipleDecoded.decodedValues.size() == 2U);
    CHECK(multipleHidden[2].value == longPlainValue);

    const ByteString secondVector = hexBytes("101112131415161718191a1b1c1d1e1f");
    const Avp hiddenWithSecondVector = codec.hideAvp(secondSensitive, secondVector);
    std::vector<Avp> vectorChange;
    vectorChange.push_back(randomVectorAvp(randomVector));
    vectorChange.push_back(hiddenSensitive);
    vectorChange.push_back(randomVectorAvp(secondVector));
    vectorChange.push_back(hiddenWithSecondVector);
    const HiddenMessageResult vectorChangeResult =
        decodeHiddenAvps(vectorChange, secret);
    CHECK(vectorChangeResult.ok);
    CHECK(vectorChange[3].value == longPlainValue);

    std::vector<Avp> rvAfterHidden;
    rvAfterHidden.push_back(hiddenSensitive);
    rvAfterHidden.push_back(randomVectorAvp(randomVector));
    const HiddenMessageResult rvAfterResult =
        decodeHiddenAvps(rvAfterHidden, secret);
    CHECK(!rvAfterResult.ok);
    CHECK(rvAfterResult.alerts.front().code == AlertCode::MissingRandomVector);

    ControlMessage wireMessage;
    wireMessage.header.controlConnectionId = 0x4242U;
    wireMessage.avps.push_back(messageTypeAvp(kScccnMessageType));
    wireMessage.avps.push_back(randomVectorAvp(randomVector));
    wireMessage.avps.push_back(hiddenSensitive);
    const ByteString wirePacket = encodeControlMessage(wireMessage);
    ControlParseResult wireParsed = parseControlPacket(wirePacket);
    CHECK(wireParsed.ok);
    CHECK(wireParsed.message.avps[2].hidden);
    const HiddenMessageResult wireDecoded =
        decodeHiddenAvps(wireParsed.message.avps, secret);
    CHECK(wireDecoded.ok);
    CHECK(wireParsed.message.avps[2].value == sensitive.value);

    AvpRegistry customRegistry = standardAvpRegistry();
    customRegistry.registerAvp(0, 100U);
    ControlChannelConfig senderConfig = testChannelConfig(
        hexBytes("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
    senderConfig.avpRegistry = customRegistry;
    ControlChannel hiddenSender(senderConfig);
    hiddenSender.setPeerNonce(hexBytes(
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
    ControlChannelConfig receiverConfig = testChannelConfig(
        hexBytes("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
    receiverConfig.avpRegistry = customRegistry;
    ControlChannel hiddenReceiver(receiverConfig);
    hiddenReceiver.setPeerNonce(hexBytes(
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));

    const ByteString integratedPacket = hiddenSender.buildControlMessage(
        0x7777U, 10U, {randomVectorAvp(randomVector), hiddenSensitive});
    const ControlChannel::ReceiveOutcome integrated =
        hiddenReceiver.receive(integratedPacket);
    CHECK(integrated.status == ControlChannel::ReceiveStatus::Accepted);
    const Avp* decodedSensitive = findAvp(integrated.message, 100U);
    CHECK(decodedSensitive != nullptr);
    CHECK(decodedSensitive->value == sensitive.value);
    CHECK(!decodedSensitive->hidden);
}

void testDataPlaneCookieBlindInjectionAndRotation() {
    CookieRegistry registry;
    const std::uint32_t session32 = 0x12345678U;
    const ByteString cookie32 = hexBytes("01020304");
    CHECK(registry.addSession(session32, cookie32));

    const std::uint32_t session64 = 0xABCDEF01U;
    const std::uint64_t cookie64Value = 0x0102030405060708ULL;
    const ByteString cookie64 = encodeBe64(cookie64Value);
    CHECK(registry.addSession(session64, cookie64Value, 8));

    ByteString ethernetFrame(64);
    for (std::size_t index = 0; index < ethernetFrame.size(); ++index) {
        ethernetFrame[index] = static_cast<Byte>(index);
    }

    const ByteString packet32 = buildDataPacket(session32, cookie32, ethernetFrame);
    const DataHeaderView view32 = registry.validate(packet32);
    CHECK(view32.ok);
    CHECK(view32.sessionId == session32);
    CHECK(view32.cookie == cookie32);
    CHECK(view32.headerLength == 8);
    CHECK(view32.payloadSize == ethernetFrame.size());
    CHECK(view32.payload[0] == 0);

    const ByteString packet64 = buildDataPacket(session64, cookie64, ethernetFrame);
    const DataHeaderView view64 = registry.validate(packet64);
    CHECK(view64.ok);
    CHECK(view64.sessionId == session64);
    CHECK(view64.cookie == cookie64);
    CHECK(view64.headerLength == 12);
    CHECK(view64.payloadSize == ethernetFrame.size());
    CHECK(view64.payload[63] == 63);

    ByteString wrongCookiePacket = packet64;
    wrongCookiePacket[4] ^= 0xFF;
    const DataHeaderView wrongCookie = registry.validate(wrongCookiePacket);
    CHECK(!wrongCookie.ok);
    CHECK(wrongCookie.error == "Cookie binding mismatch");

    const ByteString unknownSessionPacket =
        buildDataPacket(0x99999999U, cookie64, ethernetFrame);
    const DataHeaderView unknownSession = registry.validate(unknownSessionPacket);
    CHECK(!unknownSession.ok);
    CHECK(unknownSession.error == "Unknown Session ID");

    const ByteString zeroSessionPacket = buildDataPacket(0U, cookie64, ethernetFrame);
    CHECK(!registry.validate(zeroSessionPacket).ok);

    ByteString truncatedCookiePacket = encodeBe32(session64);
    truncatedCookiePacket.insert(truncatedCookiePacket.end(), cookie64.begin(),
                                 cookie64.begin() + 6);
    CHECK(!registry.validate(truncatedCookiePacket).ok);

    for (std::uint64_t guess = 0; guess < 256; ++guess) {
        const ByteString guessedCookie = encodeBe64(guess);
        const ByteString guessedPacket =
            buildDataPacket(session64, guessedCookie, ethernetFrame);
        CHECK(!registry.validate(guessedPacket).ok);
    }

    std::uint64_t splitMixState = 0x123456789ABCDEF0ULL;
    for (int iteration = 0; iteration < 1000; ++iteration) {
        splitMixState += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = splitMixState;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^= z >> 31;
        const ByteString guessedCookie = encodeBe64(z);
        const ByteString guessedPacket =
            buildDataPacket(session64, guessedCookie, ethernetFrame);
        CHECK(!registry.validate(guessedPacket).ok);
    }

    for (std::uint32_t guessedSession = 1; guessedSession <= 1000; ++guessedSession) {
        const ByteString guessedPacket =
            buildDataPacket(guessedSession, cookie64, ethernetFrame);
        CHECK(!registry.validate(guessedPacket).ok);
    }

    CookieRegistry rotationRegistry;
    const std::uint32_t rotationSession = 0x55AA55AAU;
    const std::uint64_t oldCookie = 0x1111111111111111ULL;
    const std::uint64_t newCookie = 0x2222222222222222ULL;
    const std::uint64_t newerCookie = 0x3333333333333333ULL;
    CHECK(rotationRegistry.addSession(rotationSession, oldCookie, 8));

    const ByteString oldPacket =
        buildDataPacket(rotationSession, encodeBe64(oldCookie), ethernetFrame);
    const ByteString newPacket =
        buildDataPacket(rotationSession, encodeBe64(newCookie), ethernetFrame);
    const ByteString newerPacket =
        buildDataPacket(rotationSession, encodeBe64(newerCookie), ethernetFrame);

    CHECK(rotationRegistry.validate(oldPacket).ok);
    CHECK(rotationRegistry.rotateCookie(rotationSession, newCookie, true));
    CHECK(rotationRegistry.validate(newPacket).ok);
    CHECK(rotationRegistry.validate(oldPacket).ok);
    CHECK(rotationRegistry.retirePreviousCookies(rotationSession));
    CHECK(!rotationRegistry.validate(oldPacket).ok);
    CHECK(rotationRegistry.validate(newPacket).ok);

    CHECK(rotationRegistry.rotateCookie(rotationSession, newerCookie, false));
    CHECK(!rotationRegistry.validate(newPacket).ok);
    CHECK(rotationRegistry.validate(newerPacket).ok);

    CHECK(!rotationRegistry.addSession(0U, 1U, 8));
    CHECK(!rotationRegistry.addSession(1U, 0U, 5));
    CHECK(!rotationRegistry.addSession(1U, 0x100000000ULL, 4));
    CHECK(rotationRegistry.sessionCount() == 1);
    CHECK(rotationRegistry.removeSession(rotationSession));
    CHECK(rotationRegistry.sessionCount() == 0);
    CHECK(!rotationRegistry.validate(newerPacket).ok);
}

} // namespace

int main() {
    testSha256AndHmacKnownVectors();
    testControlHeaderAndAvpBoundaries();
    testUnknownMandatoryAvpAndZeroControlConnectionId();
    testMessageDigestTamperingMissingAndReplay();
    testRfc1982SequenceWrapAndReplay();
    testHiddenAvpChainRandomVectorAndPadding();
    testDataPlaneCookieBlindInjectionAndRotation();

    std::cout << "L2TPv3 security component tests: " << g_checkCount << " checks, "
              << g_failureCount << " failures\n";
    if (g_failureCount != 0) {
        return 1;
    }
    std::cout << "All L2TPv3 security tests passed\n";
    return 0;
}
