#include "zt_test.hpp"

#include "zmtp/command.hpp"
#include "zmtp/greeting.hpp"

#include <algorithm>
#include <cstring>
#include <cstdio>

using namespace zmtp;

namespace {

Bytes fromHex(const char* hex) {
    Bytes out;
    for (const char* p = hex; p[0] && p[1]; p += 2) {
        unsigned int value = 0;
        std::sscanf(p, "%2x", &value);
        out.push_back(static_cast<Byte>(value));
    }
    return out;
}

}  // namespace

void testGreetingExactWireBytes() {
    std::printf("  testGreetingExactWireBytes\n");

    Greeting greeting;
    const Bytes wire = greeting.encode();
    ZT_CHECK_EQ(wire.size(), Greeting::SIZE);

    // Full canonical ZMTP 3.1 NULL client greeting (64 octets -> 128 hex).
    const std::string expectedHex =
        "ff00000000000000000103014e554c4c"
        "00000000000000000000000000000000"
        "00000000000000000000000000000000"
        "00000000000000000000000000000000";
    ZT_CHECK_EQ(expectedHex.size(), 128u);
    ZT_CHECK(zt::hex(wire) == expectedHex);

    ZT_CHECK_EQ(wire[0], 0xFF);
    ZT_CHECK_EQ(wire[9], 0x01);
    ZT_CHECK_EQ(wire[10], 0x03);
    ZT_CHECK_EQ(wire[11], 0x01);
    ZT_CHECK(std::memcmp(wire.data() + 12, "NULL", 4) == 0);
    ZT_CHECK_EQ(wire[32], 0x00);
    for (std::size_t i = 33; i < 64; ++i) ZT_CHECK_EQ(wire[i], 0x00);
}

void testGreetingParseVariants() {
    std::printf("  testGreetingParseVariants\n");

    Greeting greeting;
    Bytes wire = Greeting{}.encode();
    std::string error;
    Greeting parsed;
    ZT_CHECK(Greeting::parse(wire, parsed, error));
    ZT_CHECK_EQ(parsed.major, 3);
    ZT_CHECK_EQ(parsed.minor, 1);
    ZT_CHECK(parsed.mechanism == "NULL");
    ZT_CHECK(!parsed.asServer);

    Greeting plain;
    plain.mechanism = "PLAIN";
    plain.asServer = true;
    Bytes plainWire = plain.encode();
    ZT_CHECK_EQ(plainWire.size(), 64u);
    ZT_CHECK(Greeting::parse(plainWire, parsed, error));
    ZT_CHECK(parsed.mechanism == "PLAIN");
    ZT_CHECK(parsed.asServer);
    ZT_CHECK_EQ(plainWire[32], 0x01);
    ZT_CHECK(std::memcmp(plainWire.data() + 12, "PLAIN", 5) == 0);
    for (std::size_t i = 17; i < 32; ++i) ZT_CHECK_EQ(plainWire[i], 0x00);

    Bytes badSignature = wire;
    badSignature[0] = 0x00;
    ZT_CHECK(!Greeting::parse(badSignature, parsed, error));

    Bytes badVersion = wire;
    badVersion[10] = 0x02;
    ZT_CHECK(!Greeting::parse(badVersion, parsed, error));

    ZT_CHECK(!Greeting::parse(wire.data(), 63, parsed, error));
    ZT_CHECK(!Greeting::parse(nullptr, 64, parsed, error));
}

void testGreetingReaderIncremental() {
    std::printf("  testGreetingReaderIncremental\n");
    const Bytes wire = Greeting{}.encode();

    for (std::size_t step : {1u, 2u, 3u, 7u, 64u}) {
        GreetingReader reader;
        for (std::size_t offset = 0; offset < wire.size(); offset += step) {
            const std::size_t length = std::min(step, wire.size() - offset);
            reader.feed(wire.data() + offset, length);
            if (offset + length < wire.size()) ZT_CHECK(!reader.ready());
        }
        ZT_CHECK(reader.ready());
        ZT_CHECK(!reader.failed());
        ZT_CHECK(reader.greeting().mechanism == "NULL");
    }

    GreetingReader bad;
    Bytes corrupt = wire;
    corrupt[9] = 0x7F;
    bad.feed(corrupt);
    ZT_CHECK(bad.failed());
    ZT_CHECK(!bad.error().empty());
}

void testMetadataAndReadyBytes() {
    std::printf("  testMetadataAndReadyBytes\n");

    Metadata meta;
    meta.set("Socket-Type", "DEALER");
    const Bytes encodedMeta = meta.encode();
    // 0x0b "Socket-Type" 00 00 00 06 "DEALER"
    ZT_CHECK_BYTES_EQ(encodedMeta,
                      fromHex("0b536f636b65742d54797065000000064445414c4552"));

    Metadata decoded;
    std::string error;
    ZT_CHECK(Metadata::decode(encodedMeta, decoded, error));
    ZT_CHECK(decoded.getOr("Socket-Type") == "DEALER");
    ZT_CHECK(decoded.get("Missing") == nullptr);

    const ReadyCommand ready = ReadyCommand::forSocket("DEALER", {});
    const Bytes frame = ready.encodeFrame();
    // flags=0x04 COMMAND; body length 28 = 0x1c; name len 5 "READY"; metadata.
    const std::string expectedFrameHex =
        "041c055245414459"
        "0b536f636b65742d54797065000000064445414c4552";
    ZT_CHECK(zt::hex(frame) == expectedFrameHex);

    FrameDecoder decoder;
    decoder.feed(frame);
    Frame parsedFrame;
    ZT_CHECK(decoder.nextFrame(parsedFrame));
    ZT_CHECK(parsedFrame.command);
    ReadyCommand parsedReady;
    ZT_CHECK(ReadyCommand::parseFrame(parsedFrame, parsedReady, error));
    ZT_CHECK(parsedReady.socketType() == "DEALER");
    ZT_CHECK(parsedReady.routingId().empty());

    const ReadyCommand identified = ReadyCommand::forSocket("ROUTER", "alice");
    const Bytes idFrame = identified.encodeFrame();
    FrameDecoder idDecoder;
    idDecoder.feed(idFrame);
    Frame idParsed;
    ZT_CHECK(idDecoder.nextFrame(idParsed));
    ReadyCommand idReady;
    ZT_CHECK(ReadyCommand::parseFrame(idParsed, idReady, error));
    ZT_CHECK(idReady.socketType() == "ROUTER");
    ZT_CHECK(idReady.routingId() == "alice");

    Metadata both;
    both.set("Identity", "old-id");
    both.set("Routing-Id", "new-id");
    ReadyCommand bothReady(both);
    ZT_CHECK(bothReady.routingId() == "new-id");
}

int main() {
    testGreetingExactWireBytes();
    testGreetingParseVariants();
    testGreetingReaderIncremental();
    testMetadataAndReadyBytes();
    std::printf("Greeting/command tests: %d checks, %d failures\n",
                zt::checkCount(), zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
