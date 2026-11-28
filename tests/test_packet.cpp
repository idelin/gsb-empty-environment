#include "pgp/packet.hpp"

#include "test_util.hpp"

#include <cstdint>

namespace {

pgp::PacketStreamResult parse(const pgp::Bytes& data,
                               const pgp::PacketLimits& limits = {}) {
    return pgp::parse_packet_stream(pgp::ByteView(data), limits);
}

}  // namespace

int main() {
    {
        const pgp::Bytes input = test::bytes({0xAC, 0x03, 'a', 'b', 'c'});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].tag == pgp::PacketTag::LiteralData);
        CHECK_TRUE(result.packets[0].old_format);
        CHECK_TRUE(result.packets[0].body == test::bytes({'a', 'b', 'c'}));
    }
    {
        const pgp::Bytes input = test::bytes({0xAD, 0x00, 0x03, 'a', 'b', 'c'});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].body.size() == 3U);
    }
    {
        const pgp::Bytes input =
            test::bytes({0xAE, 0x00, 0x00, 0x00, 0x03, 'a', 'b', 'c'});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].body.size() == 3U);
    }
    {
        const pgp::Bytes input = test::bytes({0xA3, 1, 2, 3});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].indeterminate_length);
        CHECK_TRUE(result.packets[0].body == test::bytes({1, 2, 3}));
    }
    {
        const pgp::Bytes input = test::bytes({0xCB, 0x03, 'a', 'b', 'c'});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_FALSE(result.packets[0].old_format);
        CHECK_TRUE(result.packets[0].body == test::bytes({'a', 'b', 'c'}));
    }
    {
        pgp::Bytes input = test::bytes({0xCB, 0xC0, 0x08});
        input.resize(input.size() + 200U, 0x5AU);
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].body.size() == 200U);
    }
    {
        const pgp::Bytes input =
            test::bytes({0xCB, 0xFF, 0x00, 0x00, 0x00, 0x03, 'a', 'b', 'c'});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].body.size() == 3U);
    }
    {
        const pgp::Bytes input = test::bytes(
            {0xCB, 0xE1, 0xAA, 0xBB, 0xE2, 0xCC, 0xDD, 0xEE, 0xFF,
             0x01, 0x11});
        const auto result = parse(input);
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        CHECK_TRUE(result.packets[0].partial_length);
        CHECK_TRUE(result.packets[0].segment_count == 3U);
        CHECK_TRUE(result.packets[0].body ==
                   test::bytes({0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11}));
    }
    {
        const pgp::Bytes input =
            test::bytes({0xC6, 0xE1, 0xAA, 0xBB, 0x00});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::PartialBodyNotAllowed);
    }
    {
        const pgp::Bytes input = test::bytes({0xCB, 0xE2, 0xAA, 0xBB});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::Truncated);
    }
    {
        const pgp::Bytes input = test::bytes(
            {0xCB, 0xE1, 0xAA, 0xBB, 0xE2, 0xCC, 0xDD, 0xEE, 0xFF,
             0x01, 0x11});
        pgp::PacketLimits limits;
        limits.max_partial_segments = 2;
        const auto result = parse(input, limits);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::TooManyPartialSegments);
    }
    {
        const pgp::Bytes input =
            test::bytes({0xAE, 0x00, 0x00, 0x00, 0x04, 1, 2, 3, 4});
        pgp::PacketLimits limits;
        limits.max_packet_body_size = 3;
        const auto result = parse(input, limits);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::BodyTooLarge);
    }
    {
        const pgp::Bytes input =
            test::bytes({0xCB, 0xFE});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::BodyTooLarge);
    }
    {
        const pgp::Bytes input = test::bytes({0x0B, 0x00});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::InvalidPacketHeader);
    }
    {
        const pgp::Bytes input = test::bytes({0xC0, 0x00});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::InvalidPacketTag);
    }
    {
        const pgp::Bytes input = test::bytes({0x9F, 0x00});
        const auto result = parse(input);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::PartialBodyNotAllowed);
    }
    {
        const pgp::Bytes input = test::bytes({0xCB, 0x01, 'a', 0xCB, 0x01, 'b'});
        pgp::PacketLimits limits;
        limits.max_packets = 1;
        const auto result = parse(input, limits);
        CHECK_FALSE(result.ok());
        CHECK_CODE(result.error.code, pgp::ErrorCode::TooManyPackets);
    }

    return test::finish();
}
