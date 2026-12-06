#include <cstring>

#include "bacnet/clause24/key_ring.hpp"
#include "bacnet/clause24/wrapper.hpp"

#include "test_framework.hpp"

using namespace bacnet::clause24;

namespace {

KeySet makeTestKey(std::uint16_t id) {
    KeySet key;
    key.keyIdentifier = id;
    const Byte seed = static_cast<Byte>(id & 0xFFu);
    for (unsigned i = 0; i < 16; ++i) key.aesKey[i] = static_cast<Byte>(seed + i);
    for (unsigned i = 0; i < 32; ++i) key.hmacKey[i] = static_cast<Byte>(seed + 0x40 + i);
    return key;
}

WrapperHeader sampleHeader() {
    WrapperHeader header;
    header.control = Control::make(false, true, false, false, true, true);
    header.keyRevision = 7;
    header.keyIdentifier = 0x0102;
    header.sourceDeviceInstance = 0x01020304u;
    header.messageId = 0x05060708u;
    header.timestamp = 0x090A0B0Cu;
    header.destination.network = 0x0D0E;
    header.destination.mac = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    header.source.network = 0x0F10;
    header.source.mac = {0xAA, 0xBB};
    return header;
}

} // namespace

TEST_CASE("wrapper wire layout is big-endian with exact field offsets") {
    KeySet key = makeTestKey(0x0102);
    WrapperHeader header = sampleHeader();
    const Bytes payload = {0xDE, 0xAD, 0xBE, 0xEF};

    Result<Bytes> frameResult = encodeWrapper(header, ByteView(payload), &key.hmacKey);
    CHECK(frameResult.ok());
    Bytes frame = frameResult.take();

    // Fixed header is 16 octets; control = auth|dest|src = 0x40|0x08|0x04.
    CHECK_EQ(static_cast<unsigned>(frame[0]), 0x4Cu);
    CHECK_EQ(static_cast<unsigned>(frame[1]), 7u);
    CHECK_EQ(getU16BE(frame.data() + 2), 0x0102u);
    CHECK_EQ(getU32BE(frame.data() + 4), 0x01020304u);
    CHECK_EQ(getU32BE(frame.data() + 8), 0x05060708u);
    CHECK_EQ(getU32BE(frame.data() + 12), 0x090A0B0Cu);

    // Destination address: DNET(2) + DLEN(1) + 6 MAC bytes.
    std::size_t offset = 16;
    CHECK_EQ(getU16BE(frame.data() + offset), 0x0D0Eu);
    offset += 2;
    CHECK_EQ(static_cast<unsigned>(frame[offset]), 6u);
    offset += 1;
    CHECK(std::memcmp(frame.data() + offset, header.destination.mac.data(), 6) == 0);
    offset += 6;

    // Source address: SNET(2) + SLEN(1) + 2 MAC bytes.
    CHECK_EQ(getU16BE(frame.data() + offset), 0x0F10u);
    offset += 2;
    CHECK_EQ(static_cast<unsigned>(frame[offset]), 2u);
    offset += 1;
    CHECK(std::memcmp(frame.data() + offset, header.source.mac.data(), 2) == 0);
    offset += 2;

    // Payload follows the addresses.
    CHECK(std::memcmp(frame.data() + offset, payload.data(), payload.size()) == 0);
    offset += payload.size();

    // Exactly 16 signature bytes remain at the tail.
    CHECK_EQ(frame.size() - offset, kSignatureLength);
    CHECK_EQ(frame.size(), offset + 16);

    // The tail equals the truncated HMAC over the prefix.
    std::array<Byte, 16> expected = computeWrapperSignature(
        ByteView(frame.data(), offset), key.hmacKey);
    CHECK(constantTimeEqual(frame.data() + offset, expected.data(), 16));
}

TEST_CASE("wrapper parse roundtrips plaintext authenticated frame") {
    KeySet key = makeTestKey(1);
    WrapperHeader header = sampleHeader();
    const Bytes payload = Bytes(64, 0x5A);
    Bytes frame = encodeWrapper(header, ByteView(payload), &key.hmacKey).take();

    Result<ParsedWrapper> parsedResult = parseWrapper(ByteView(frame));
    CHECK(parsedResult.ok());
    ParsedWrapper parsed = parsedResult.take();

    CHECK_EQ(parsed.header.control.raw, header.control.raw);
    CHECK(parsed.header.control.authenticationIncluded);
    CHECK(parsed.header.control.destinationSpecified);
    CHECK(parsed.header.control.sourceSpecified);
    CHECK_EQ(parsed.header.keyRevision, header.keyRevision);
    CHECK_EQ(parsed.header.keyIdentifier, header.keyIdentifier);
    CHECK_EQ(parsed.header.sourceDeviceInstance, header.sourceDeviceInstance);
    CHECK_EQ(parsed.header.messageId, header.messageId);
    CHECK_EQ(parsed.header.timestamp, header.timestamp);
    CHECK_EQ(parsed.header.destination.network, header.destination.network);
    CHECK_EQ(parsed.header.destination.mac, header.destination.mac);
    CHECK_EQ(parsed.header.source.network, header.source.network);
    CHECK_EQ(parsed.header.source.mac, header.source.mac);
    CHECK_EQ(parsed.body, payload);
    CHECK_EQ(parsed.signature.size(), kSignatureLength);
    CHECK_EQ(parsed.macCoveredLength, frame.size() - 16);

    CHECK(verifyWrapperSignature(ByteView(frame.data(), parsed.macCoveredLength),
                                 parsed.signature, key.hmacKey));
}

TEST_CASE("wrapper supports unsigned plaintext and address-less frames") {
    WrapperHeader header;
    header.control = Control::make(false, false, false, false, false, false);
    header.keyRevision = 1;
    header.keyIdentifier = 0;
    header.sourceDeviceInstance = 99;
    header.messageId = 1;
    header.timestamp = 1234;
    const Bytes payload = {0x01, 0x02, 0x03};

    Bytes frame = encodeWrapper(header, ByteView(payload), nullptr).take();
    CHECK_EQ(frame.size(), kFixedHeaderLength + payload.size());

    ParsedWrapper parsed = parseWrapper(ByteView(frame)).take();
    CHECK_FALSE(parsed.header.control.authenticationIncluded);
    CHECK(parsed.signature.empty());
    CHECK_EQ(parsed.body, payload);
}

TEST_CASE("wrapper parser rejects truncated and malformed frames") {
    WrapperHeader header = sampleHeader();
    KeySet key = makeTestKey(1);
    Bytes frame = encodeWrapper(header, ByteView(Bytes{1, 2, 3}), &key.hmacKey).take();

    CHECK_EQ(parseWrapper(ByteView(frame.data(), 10)).error(), Error::Truncated);
    CHECK_EQ(parseWrapper(ByteView(frame.data(), kFixedHeaderLength - 1)).error(),
             Error::Truncated);

    // Auth flag set but fewer than 16 bytes left for the signature.
    Bytes cutSignature = frame;
    cutSignature.resize(frame.size() - 8);
    CHECK_EQ(parseWrapper(ByteView(cutSignature)).error(), Error::SignatureMissing);

    // Destination address length claims more bytes than remain.
    Bytes badAddress = frame;
    // The DLEN octet sits at offset 16 + 2 = 18 in the sample layout.
    badAddress[18] = 200;
    CHECK_EQ(parseWrapper(ByteView(badAddress)).error(), Error::BadAddressLength);

    // Empty input.
    CHECK_EQ(parseWrapper(ByteView()).error(), Error::Truncated);
}

TEST_CASE("control combination validation enforces security invariants") {
    CHECK(validateControl(Control::fromByte(0xCC)).ok()); // enc+auth+dest+src
    CHECK(validateControl(Control::fromByte(0x4C)).ok()); // auth+dest+src plaintext
    CHECK(validateControl(Control::fromByte(0x00)).ok()); // bare plaintext

    // Encrypted without authentication is always rejected.
    CHECK_EQ(validateControl(Control::fromByte(kControlPayloadEncrypted)).error(),
             Error::EncryptedWithoutAuthentication);
    CHECK_EQ(validateControl(Control::fromByte(0x88)).error(),
             Error::EncryptedWithoutAuthentication); // enc + dest, no auth

    // DoNotDecrypt without encryption is an illegal/downgrade combination.
    CHECK_EQ(validateControl(Control::fromByte(kControlDoNotDecrypt)).error(),
             Error::IllegalControlCombination);
    CHECK_EQ(validateControl(Control::fromByte(0x14)).error(),
             Error::IllegalControlCombination); // DoNotDecrypt + SourceSpecified

    // DoNotDecrypt with encrypted+authenticated is legal (forward path).
    CHECK(validateControl(Control::fromByte(0xD0)).ok()); // enc+auth+DoNotDecrypt
    CHECK(validateControl(Control::fromByte(0xF0)).ok());  // all high flags
}

TEST_CASE("signature verification is constant-time and detects any mutation") {
    KeySet key = makeTestKey(42);
    WrapperHeader header;
    header.control = Control::make(true, true, false, false, false, false);
    header.keyRevision = 2;
    header.keyIdentifier = 9;
    header.sourceDeviceInstance = 7;
    header.messageId = 1;
    header.timestamp = 555;
    const Bytes body(32, 0x33);
    Bytes frame = encodeWrapper(header, ByteView(body), &key.hmacKey).take();

    ParsedWrapper parsed = parseWrapper(ByteView(frame)).take();
    CHECK(verifyWrapperSignature(ByteView(frame.data(), parsed.macCoveredLength),
                                 parsed.signature, key.hmacKey));

    Bytes tamperedHeader = frame;
    tamperedHeader[12] ^= 0x01; // flip a Timestamp byte
    ParsedWrapper tampered = parseWrapper(ByteView(tamperedHeader)).take();
    CHECK_FALSE(verifyWrapperSignature(
        ByteView(tamperedHeader.data(), tampered.macCoveredLength),
        tampered.signature, key.hmacKey));

    Bytes tamperedSignature = frame;
    tamperedSignature.back() ^= 0xFF;
    ParsedWrapper sigTampered = parseWrapper(ByteView(tamperedSignature)).take();
    CHECK_FALSE(verifyWrapperSignature(
        ByteView(tamperedSignature.data(), sigTampered.macCoveredLength),
        sigTampered.signature, key.hmacKey));

    KeySet other = makeTestKey(43);
    CHECK_FALSE(verifyWrapperSignature(
        ByteView(frame.data(), parsed.macCoveredLength), parsed.signature,
        other.hmacKey));
}
