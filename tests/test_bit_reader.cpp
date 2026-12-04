#include "bit_reader.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <vector>

using hevc_guard::detail::BitReader;
using hevc_guard::detail::UeStatus;

namespace {

std::vector<std::uint8_t> bytesFromBits(const std::vector<int>& bits) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i < bits.size(); i += 8) {
        std::uint8_t byte = 0;
        for (std::size_t j = 0; j < 8 && i + j < bits.size(); ++j) {
            byte = static_cast<std::uint8_t>((byte << 1) | (bits[i + j] & 1));
        }
        // Pad remaining low bits with zeros.
        const std::size_t used = std::min<std::size_t>(8, bits.size() - i);
        for (std::size_t j = used; j < 8; ++j) {
            byte = static_cast<std::uint8_t>(byte << 1);
        }
        out.push_back(byte);
    }
    return out;
}

}  // namespace

HG_TEST(bitreader_ue_known_codewords) {
    // ue(0)=1, ue(1)=010, ue(2)=011, ue(3)=00100, ue(7)=0001000.
    const std::vector<int> bits = {
        1,                       // ue(0)
        0, 1, 0,                 // ue(1)
        0, 1, 1,                 // ue(2)
        0, 0, 1, 0, 0,           // ue(3)
        0, 0, 0, 1, 0, 0, 0,    // ue(7)
    };
    const auto data = bytesFromBits(bits);
    BitReader reader(data.data(), data.size());
    const std::uint32_t expected[] = {0, 1, 2, 3, 7};
    for (std::uint32_t want : expected) {
        std::uint32_t got = 0;
        HG_CHECK_EQ(reader.readUe(got), UeStatus::Ok);
        HG_CHECK_EQ(got, want);
    }
    // bytesFromBits pads the final partial byte with zero bits; at most 7
    // padding bits remain unconsumed.
    HG_CHECK(reader.remainingBits() <= 7);
}

HG_TEST(bitreader_se_mapping) {
    // se(0)=1, se(+1)=010 (codeNum 1), se(-1)=011 (codeNum 2),
    // se(+2)=00100 (codeNum 3), se(-2)=00101 (codeNum 4).
    const std::vector<int> bits = {1, 0, 1, 0, 0, 1, 1,
                                   0, 0, 1, 0, 0, 0, 0, 1, 0, 1};
    const auto data = bytesFromBits(bits);
    BitReader reader(data.data(), data.size());
    const std::int32_t expected[] = {0, 1, -1, 2, -2};
    for (std::int32_t want : expected) {
        std::int32_t got = 0;
        HG_CHECK_EQ(reader.readSe(got), UeStatus::Ok);
        HG_CHECK_EQ(got, want);
    }
}

HG_TEST(bitreader_ue_long_zero_run_overflows) {
    // 40 leading zero bits followed by a 1: must report ExpGolombOverflow
    // as soon as the 32nd consecutive zero is observed.
    std::vector<int> bits;
    for (int i = 0; i < 40; ++i) {
        bits.push_back(0);
    }
    bits.push_back(1);
    const auto data = bytesFromBits(bits);
    BitReader reader(data.data(), data.size());
    std::uint32_t value = 0xDEADBEEFu;
    HG_CHECK_EQ(reader.readUe(value), UeStatus::ExpGolombOverflow);
}

HG_TEST(bitreader_ue_exactly_31_leading_zeros_is_accepted) {
    // m=31 with suffix all zeros encodes codeNum = 2^31 - 1. The reader
    // must accept zeros == 31 (the cap is "more than 31").
    std::vector<int> bits;
    for (int i = 0; i < 31; ++i) {
        bits.push_back(0);
    }
    bits.push_back(1);
    for (int i = 0; i < 31; ++i) {
        bits.push_back(0);  // suffix
    }
    const auto data = bytesFromBits(bits);
    BitReader reader(data.data(), data.size());
    std::uint32_t value = 0;
    HG_CHECK_EQ(reader.readUe(value), UeStatus::Ok);
    HG_CHECK_EQ(value, std::uint32_t{0x7FFFFFFFu});
}

HG_TEST(bitreader_truncated_ue_reports_end_of_stream) {
    const std::uint8_t data[] = {0x00, 0x00};  // only zero bits
    BitReader reader(data, sizeof(data));
    std::uint32_t value = 0;
    HG_CHECK_EQ(reader.readUe(value), UeStatus::EndOfStream);
}

HG_TEST(bitreader_fixed_bits_and_overrun) {
    const std::uint8_t data[] = {0b10110010, 0b11000000};
    BitReader reader(data, sizeof(data));
    std::uint64_t value = 0;
    HG_CHECK(reader.readBits(3, value));
    HG_CHECK_EQ(value, 0b101u);
    HG_CHECK(reader.readBits(5, value));
    HG_CHECK_EQ(value, 0b10010u);
    HG_CHECK(reader.readBits(8, value));
    HG_CHECK_EQ(value, 0b11000000u);
    HG_CHECK(!reader.readBits(1, value));
}
