#include <algorithm>
#include <random>
#include <stdexcept>
#include <vector>

#include "mcbin/protocol.h"
#include "test_util.h"

using namespace mcbin;
using namespace mctest;

namespace {

void test_endianness_helpers() {
    uint8_t buf[8];
    write_be16(buf, 0x1234);
    CHECK_EQ(buf[0], 0x12);
    CHECK_EQ(buf[1], 0x34);
    CHECK_EQ(read_be16(buf), 0x1234u);

    write_be32(buf, 0xDEADBEEF);
    CHECK_EQ(read_be32(buf), 0xDEADBEEFu);

    write_be64(buf, 0x0102030405060708ULL);
    CHECK_EQ(read_be64(buf), 0x0102030405060708ULL);
    CHECK_EQ(read_be32(buf), 0x01020304u);
    CHECK_EQ(read_be32(buf + 4), 0x05060708u);
}

void test_request_header_layout() {
    std::vector<uint8_t> frame =
        mctest::make_store(Opcode::Set, "hello", "world", 0xCAFEBABE, 123, 0x99, 42);
    CHECK_EQ(frame.size(), kHeaderSize + 8 + 5 + 5);
    CHECK_EQ(frame[0], static_cast<uint8_t>(Magic::Request));
    CHECK_EQ(frame[1], static_cast<uint8_t>(Opcode::Set));
    CHECK_EQ(read_be16(frame.data() + 2), 5u); // key length
    CHECK_EQ(frame[4], 8);                     // extras length
    CHECK_EQ(read_be32(frame.data() + 8), static_cast<uint32_t>(8 + 5 + 5));
    CHECK_EQ(read_be32(frame.data() + 12), 42u); // opaque
    CHECK_EQ(read_be64(frame.data() + 16), 0x99u);
    CHECK_EQ(read_be32(frame.data() + 24), 0xCAFEBABEu);
    CHECK_EQ(read_be32(frame.data() + 28), 123u);
}

void test_decoder_basic() {
    std::vector<uint8_t> stream;
    encode_request(stream, Opcode::Get, "k1", {}, {}, 0, 1);
    encode_request(stream, Opcode::GetK, "key-two", {}, {}, 0, 2);

    RequestDecoder decoder;
    Request req;
    CHECK(!decoder.next(req)); // empty stream

    decoder.feed(stream);
    CHECK(decoder.has_frame());
    CHECK(decoder.next(req));
    CHECK(req.opcode == Opcode::Get);
    CHECK(req.key == "k1");
    CHECK(req.opaque == 1u);
    CHECK(req.extras.empty());
    CHECK(req.value.empty());

    CHECK(decoder.next(req));
    CHECK(req.opcode == Opcode::GetK);
    CHECK(req.key == "key-two");
    CHECK(req.opaque == 2u);
    CHECK(!decoder.next(req));
    CHECK_EQ(decoder.buffered_bytes(), 0u);
}

// Feed one byte at a time: the harshest fragmentation case.
void test_decoder_byte_by_byte() {
    std::vector<uint8_t> stream =
        mctest::make_store(Opcode::Set, "fragment", "payload", 7, 9, 55, 99);
    RequestDecoder decoder;
    Request req;
    bool got = false;
    for (uint8_t byte : stream) {
        decoder.feed(&byte, 1);
        if (decoder.next(req)) {
            got = true;
            break;
        }
    }
    CHECK(got);
    CHECK(req.opcode == Opcode::Set);
    CHECK(req.key == "fragment");
    CHECK(req.value == "payload");
    CHECK(req.cas == 55u);
    CHECK(req.opaque == 99u);
    CHECK_EQ(read_be32(reinterpret_cast<const uint8_t*>(req.extras.data())), 7u);
}

// Random split boundaries across many frames must never lose a frame.
void test_decoder_random_splits() {
    std::mt19937 rng(20261203);
    std::vector<uint8_t> stream;
    constexpr int kFrames = 200;
    for (int i = 0; i < kFrames; ++i) {
        std::string key = "key-" + std::to_string(i);
        std::string value(i % 7, static_cast<char>('a' + (i % 26)));
        std::vector<uint8_t> frame =
            mctest::make_store(Opcode::SetQ, key, value, i, i * 2, 0, i);
        stream.insert(stream.end(), frame.begin(), frame.end());
    }

    RequestDecoder decoder;
    std::size_t pos = 0;
    int seen = 0;
    Request req;
    while (pos < stream.size()) {
        std::size_t chunk = 1 + rng() % 13;
        chunk = std::min(chunk, stream.size() - pos);
        decoder.feed(stream.data() + pos, chunk);
        pos += chunk;
        while (decoder.next(req)) {
            CHECK(req.opcode == Opcode::SetQ);
            CHECK_EQ(req.opaque, static_cast<uint32_t>(seen));
            CHECK(req.key == "key-" + std::to_string(seen));
            ++seen;
        }
    }
    CHECK_EQ(seen, kFrames);
    CHECK_EQ(decoder.buffered_bytes(), 0u);
}

// Header may arrive fully before the body; body may span multiple feeds.
void test_decoder_header_body_split() {
    std::vector<uint8_t> frame = make_noop(777);
    RequestDecoder decoder;
    Request req;
    // No-op has an empty body: split header across two feeds instead.
    decoder.feed(frame.data(), kHeaderSize - 1);
    CHECK(!decoder.has_frame());
    CHECK(!decoder.next(req));
    decoder.feed(frame.data() + kHeaderSize - 1, frame.size() - (kHeaderSize - 1));
    CHECK(decoder.next(req));
    CHECK(req.opcode == Opcode::Noop);
    CHECK_EQ(req.opaque, 777u);
}

void test_decoder_bad_magic() {
    std::vector<uint8_t> junk(24, 0);
    junk[0] = 0x00;
    RequestDecoder decoder;
    decoder.feed(junk);
    Request req;
    bool threw = false;
    try {
        decoder.next(req);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_decoder_reuse_after_compaction() {
    RequestDecoder decoder;
    Request req;
    for (int round = 0; round < 10; ++round) {
        std::vector<uint8_t> frame =
            mctest::make_simple(Opcode::Noop, {}, 0, static_cast<uint32_t>(round));
        decoder.feed(frame);
        CHECK(decoder.next(req));
        CHECK_EQ(req.opaque, static_cast<uint32_t>(round));
        CHECK(!decoder.next(req));
    }
}

} // namespace

int main() {
    test_endianness_helpers();
    test_request_header_layout();
    test_decoder_basic();
    test_decoder_byte_by_byte();
    test_decoder_random_splits();
    test_decoder_header_body_split();
    test_decoder_bad_magic();
    test_decoder_reuse_after_compaction();
    return mctest::report("framing");
}
