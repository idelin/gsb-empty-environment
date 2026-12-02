#include "zt_test.hpp"

#include "zmtp/codec.hpp"
#include "zmtp/pipe.hpp"

#include <algorithm>
#include <cstring>
#include <random>

using namespace zmtp;

namespace {

Bytes hexBytes(const char* hex) {
    Bytes out;
    for (const char* p = hex; p[0] && p[1]; p += 2) {
        unsigned int value = 0;
        std::sscanf(p, "%2x", &value);
        out.push_back(static_cast<Byte>(value));
    }
    return out;
}

Bytes filledBytes(std::size_t size, Byte fill) {
    return Bytes(size, fill);
}

std::vector<Message> buildExpectedMessages() {
    std::vector<Message> messages;

    Message emptyOnly;
    emptyOnly.push(Bytes{});
    messages.push_back(std::move(emptyOnly));

    Message twoParts;
    twoParts.push(toBytes("hello"));
    twoParts.push(toBytes("world"));
    messages.push_back(std::move(twoParts));

    Message longFirst;
    Bytes big(300);
    for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<Byte>((i * 7 + 3) & 0xFF);
    longFirst.push(std::move(big));
    longFirst.push(toBytes("tail"));
    messages.push_back(std::move(longFirst));

    Message fourParts;
    fourParts.pushString("a");
    fourParts.pushString("b");
    fourParts.pushString("c");
    fourParts.pushString("d");
    messages.push_back(std::move(fourParts));

    Message huge;
    huge.push(filledBytes(10000, 0x33));
    messages.push_back(std::move(huge));

    return messages;
}

Bytes buildStream(const std::vector<Message>& messages) {
    Bytes stream;
    for (const Message& message : messages) {
        Bytes frames = encodeMessageFrames(message);
        stream.insert(stream.end(), frames.begin(), frames.end());
    }
    return stream;
}

void assertMessagesEqual(const std::vector<Message>& actual,
                         const std::vector<Message>& expected,
                         const char* context) {
    ZT_CHECK_EQ(actual.size(), expected.size());
    const std::size_t count = std::min(actual.size(), expected.size());
    for (std::size_t i = 0; i < count; ++i) {
        ZT_CHECK_EQ(actual[i].size(), expected[i].size());
        const std::size_t parts = std::min(actual[i].size(), expected[i].size());
        for (std::size_t j = 0; j < parts; ++j) {
            if (actual[i][j] != expected[i][j]) {
                std::fprintf(stderr, "  [%s] message %zu part %zu mismatch\n",
                             context, i, j);
                ZT_CHECK_BYTES_EQ(actual[i][j], expected[i][j]);
            }
        }
    }
}

}  // namespace

void testFrameHeaderEncoding() {
    std::printf("  testFrameHeaderEncoding\n");

    ZT_CHECK_BYTES_EQ(encodeFrame(Bytes{'A'}, false, false), hexBytes("000141"));
    ZT_CHECK_BYTES_EQ(encodeFrame(toBytes("AB"), true, false), hexBytes("01024142"));
    ZT_CHECK_BYTES_EQ(encodeFrame(toBytes("READY"), false, true),
                      hexBytes("04055245414459"));

    Bytes payload256 = filledBytes(256, 0x5A);
    Bytes longFrame = encodeFrame(payload256, false, false);
    ZT_CHECK_EQ(longFrame.size(), 9u + 256u);
    ZT_CHECK_EQ(longFrame[0], 0x02);
    ZT_CHECK_BYTES_EQ(Bytes(longFrame.begin() + 1, longFrame.begin() + 9),
                      hexBytes("0000000000000100"));
    ZT_CHECK_BYTES_EQ(Bytes(longFrame.begin() + 9, longFrame.end()), payload256);

    Bytes longMoreCommand = encodeFrame(payload256, true, true);
    ZT_CHECK_EQ(longMoreCommand[0], static_cast<Byte>(frame_flag::MORE |
                                                       frame_flag::LONG |
                                                       frame_flag::COMMAND));
    ZT_CHECK_EQ(longMoreCommand[1], 0x00);
    ZT_CHECK_EQ(longMoreCommand[7], 0x01);  // Length 256 = ...00 01 00.
    ZT_CHECK_EQ(longMoreCommand[8], 0x00);
    ZT_CHECK_EQ(longMoreCommand[9], 0x5A);   // First payload byte.

    Bytes payload255 = filledBytes(255, 0x11);
    Bytes shortMax = encodeFrame(payload255, false, false);
    ZT_CHECK_EQ(shortMax.size(), 2u + 255u);
    ZT_CHECK_EQ(shortMax[0], 0x00);
    ZT_CHECK_EQ(shortMax[1], 0xFF);

    Bytes empty = encodeFrame(Bytes{}, true, false);
    ZT_CHECK_BYTES_EQ(empty, hexBytes("0100"));
}

void testRoundTripSizes() {
    std::printf("  testRoundTripSizes\n");
    const std::size_t sizes[] = {0, 1, 2, 127, 255, 256, 257, 1000, 70000};
    for (std::size_t size : sizes) {
        Bytes payload(size);
        for (std::size_t i = 0; i < size; ++i) {
            payload[i] = static_cast<Byte>((i * 13 + size) & 0xFF);
        }
        Bytes wire = encodeFrame(payload, (size % 2 == 0), false);
        FrameDecoder decoder;
        decoder.feed(wire);
        Frame frame;
        ZT_CHECK(decoder.nextFrame(frame));
        ZT_CHECK(!decoder.nextFrame(frame));
        ZT_CHECK(!decoder.hasError());
        ZT_CHECK_BYTES_EQ(frame.payload, payload);
        ZT_CHECK_EQ(frame.more, (size % 2 == 0));
        ZT_CHECK(!frame.command);
    }
}

void testIncrementalFragmentation() {
    std::printf("  testIncrementalFragmentation\n");
    const std::vector<Message> expected = buildExpectedMessages();
    const Bytes stream = buildStream(expected);

    for (std::size_t chunkSize = 1; chunkSize <= 48; ++chunkSize) {
        std::vector<Message> got;
        MessageAssembler assembler([&](Message message) {
            got.push_back(std::move(message));
        });
        for (std::size_t offset = 0; offset < stream.size(); offset += chunkSize) {
            const std::size_t length = std::min(chunkSize, stream.size() - offset);
            assembler.feed(stream.data() + offset, length);
        }
        ZT_CHECK_EQ(assembler.messagesDelivered(), expected.size());
        assertMessagesEqual(got, expected, ("fixed-" + std::to_string(chunkSize)).c_str());
    }

    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        Rng rng(seed * 0x9e3779b97f4a7c15ULL);
        std::vector<Message> got;
        MessageAssembler assembler([&](Message message) {
            got.push_back(std::move(message));
        });
        std::size_t offset = 0;
        while (offset < stream.size()) {
            const std::size_t chunkSize = rng.bounded(1, 13);
            const std::size_t length = std::min(chunkSize, stream.size() - offset);
            assembler.feed(stream.data() + offset, length);
            offset += length;
        }
        assertMessagesEqual(got, expected, ("random-" + std::to_string(seed)).c_str());
    }
}

void testAtomicGroupDelivery() {
    std::printf("  testAtomicGroupDelivery\n");

    int delivered = 0;
    Message last;
    MessageAssembler assembler([&](Message message) {
        ++delivered;
        last = std::move(message);
    });

    Bytes first = encodeFrame(toBytes("part0"), true, false);
    Bytes second = encodeFrame(toBytes("part1"), false, false);

    assembler.feed(first);
    ZT_CHECK_EQ(delivered, 0);  // Group incomplete: nothing delivered.
    assembler.feed(second);
    ZT_CHECK_EQ(delivered, 1);
    ZT_CHECK_EQ(last.size(), 2u);
    ZT_CHECK(toString(last[0]) == "part0");
    ZT_CHECK(toString(last[1]) == "part1");

    // Byte-at-a-time delivery of a fresh group.
    delivered = 0;
    last = Message();
    MessageAssembler byteAssembler([&](Message message) {
        ++delivered;
        last = std::move(message);
    });
    Bytes groupWire;
    Bytes f1 = encodeFrame(toBytes("x"), true, false);
    Bytes f2 = encodeFrame(toBytes("y"), false, false);
    groupWire.insert(groupWire.end(), f1.begin(), f1.end());
    groupWire.insert(groupWire.end(), f2.begin(), f2.end());
    for (Byte byte : groupWire) byteAssembler.feed(&byte, 1);
    ZT_CHECK_EQ(delivered, 1);
    ZT_CHECK_EQ(last.size(), 2u);
}

void testDecoderErrorHandling() {
    std::printf("  testDecoderErrorHandling\n");

    {
        FrameDecoder decoder(16);
        Bytes header = hexBytes("020000000000000064");  // LONG, length 100 > 16
        decoder.feed(header);
        ZT_CHECK(decoder.hasError());
        ZT_CHECK_EQ(decoder.errorCode(), DecodeError::FrameTooLarge);
        decoder.reset();
        ZT_CHECK(!decoder.hasError());
        Bytes ok = encodeFrame(toBytes("ok"), false, false);
        decoder.feed(ok);
        Frame frame;
        ZT_CHECK(decoder.nextFrame(frame));
        ZT_CHECK(toString(frame.payload) == "ok");
    }

    {
        FrameDecoder strict(64u * 1024u * 1024u, true);
        strict.feed(hexBytes("0800"));  // Reserved bit 3 set, zero length.
        ZT_CHECK(strict.hasError());
        ZT_CHECK_EQ(strict.errorCode(), DecodeError::ReservedFlags);
    }

    {
        FrameDecoder lenient(64u * 1024u * 1024u, false);
        lenient.feed(hexBytes("080158"));  // Reserved bit ignored.
        Frame frame;
        ZT_CHECK(lenient.nextFrame(frame));
        ZT_CHECK(toString(frame.payload) == "X");
        ZT_CHECK(!frame.more);
        ZT_CHECK(!frame.command);
    }

    {
        FrameDecoder decoder;
        decoder.feed(hexBytes("01"));  // Flag byte only; header incomplete.
        Frame frame;
        ZT_CHECK(!decoder.nextFrame(frame));
        decoder.feed(hexBytes("024142"));  // length 2 + "AB"
        ZT_CHECK(decoder.nextFrame(frame));
        ZT_CHECK(frame.more);
        ZT_CHECK(toString(frame.payload) == "AB");
    }
}

void testCommandAndDataFrameMix() {
    std::printf("  testCommandAndDataFrameMix\n");
    Bytes stream;
    Bytes ready = encodeFrame(toBytes("READY"), false, true);
    Bytes dataMore = encodeFrame(toBytes("d0"), true, false);
    Bytes dataFinal = encodeFrame(toBytes("d1"), false, false);
    stream.insert(stream.end(), ready.begin(), ready.end());
    stream.insert(stream.end(), dataMore.begin(), dataMore.end());
    stream.insert(stream.end(), dataFinal.begin(), dataFinal.end());

    FrameDecoder decoder;
    decoder.feed(stream);
    Frame frame;
    ZT_CHECK(decoder.nextFrame(frame));
    ZT_CHECK(frame.command);
    ZT_CHECK(!frame.more);
    ZT_CHECK(toString(frame.payload) == "READY");
    ZT_CHECK(decoder.nextFrame(frame));
    ZT_CHECK(!frame.command);
    ZT_CHECK(frame.more);
    ZT_CHECK(toString(frame.payload) == "d0");
    ZT_CHECK(decoder.nextFrame(frame));
    ZT_CHECK(!frame.command);
    ZT_CHECK(!frame.more);
    ZT_CHECK(toString(frame.payload) == "d1");
    ZT_CHECK(!decoder.nextFrame(frame));
}

int main() {
    testFrameHeaderEncoding();
    testRoundTripSizes();
    testIncrementalFragmentation();
    testAtomicGroupDelivery();
    testDecoderErrorHandling();
    testCommandAndDataFrameMix();
    std::printf("Codec tests: %d checks, %d failures\n", zt::checkCount(),
                zt::failureCount());
    return zt::failureCount() == 0 ? 0 : 1;
}
