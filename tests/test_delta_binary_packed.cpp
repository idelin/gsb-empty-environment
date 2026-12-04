#include "delta_binary_packed.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {

using delta_packed::DeltaError;

int g_failures = 0;
int g_checks = 0;

std::vector<std::uint8_t> Bytes(std::initializer_list<int> values) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(values.size());
    for (int value : values) {
        bytes.push_back(static_cast<std::uint8_t>(value));
    }
    return bytes;
}

#define CHECK_TRUE(cond)                                                  \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ' '    \
                      << #cond << '\n';                                   \
        }                                                                 \
    } while (0)

#define CHECK_EQ(actual, expected)                                        \
    do {                                                                  \
        ++g_checks;                                                       \
        auto actual_value = (actual);                                    \
        auto expected_value = (expected);                                \
        if (!(actual_value == expected_value)) {                         \
            ++g_failures;                                                 \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << ' '    \
                      << #actual << " != " << #expected << '\n';         \
        }                                                                 \
    } while (0)

std::string Hex(const std::vector<std::uint8_t>& bytes) {
    static const char* kDigits = "0123456789ABCDEF";
    std::string text;
    for (std::uint8_t byte : bytes) {
        if (!text.empty()) {
            text.push_back(' ');
        }
        text.push_back(kDigits[byte >> 4U]);
        text.push_back(kDigits[byte & 0x0FU]);
    }
    return text;
}

void CheckExactBytes(const std::vector<std::uint8_t>& actual,
                     const std::vector<std::uint8_t>& expected,
                     const char* name) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::cerr << "FAIL byte vector " << name << "\n  expected: "
                  << Hex(expected) << "\n  actual:   " << Hex(actual)
                  << '\n';
    }
}

template <typename T>
void RoundTrip(const std::vector<T>& values, std::uint32_t block_size,
               std::uint32_t miniblocks, const char* name) {
    std::vector<std::uint8_t> encoded;
    const DeltaError encode_error =
        delta_packed::Encode<T>(values, encoded, block_size, miniblocks);
    CHECK_TRUE(encode_error == DeltaError::kOk);

    std::vector<T> decoded;
    const DeltaError decode_error =
        delta_packed::Decode<T>(encoded, decoded);
    CHECK_TRUE(decode_error == DeltaError::kOk);
    CHECK_EQ(decoded.size(), values.size());
    CHECK_TRUE(decoded == values);
    if (decode_error != DeltaError::kOk || decoded != values) {
        std::cerr << "  round-trip case: " << name << '\n';
    }
}

// Canonical DELTA_BINARY_PACKED vectors, matching the byte layout emitted by
// parquet-mr / Apache Arrow reference implementations.
void TestStandardByteVectors() {
    {
        const std::vector<std::int64_t> values = {1, 2, 3, 4, 5};
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(encoded,
                        Bytes({0x80, 0x01, 4, 5, 2, 2, 0}),
                        "int64 1..5 zero-width miniblock");
        std::vector<std::int64_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
    {
        const std::vector<std::int64_t> values = {7, 5, 3, 1, -2};
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(
            encoded,
            Bytes({0x80, 0x01, 4, 5, 14, 5, 1, 7, 0, 0, 0}),
            "int64 7,5,3,1,-2 width-3 miniblock");
        std::vector<std::int64_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
    {
        const std::vector<std::int32_t> values = {1, 2, 3, 4, 5};
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int32_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(encoded,
                        Bytes({0x80, 0x01, 4, 5, 2, 2, 0}),
                        "int32 1..5 zero-width miniblock");
        std::vector<std::int32_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int32_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
    {
        std::vector<std::int64_t> empty;
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(empty, encoded),
                 DeltaError::kOk);
        CheckExactBytes(encoded, Bytes({0x80, 0x01, 4, 0}), "empty stream");
        std::vector<std::int64_t> decoded = {123};
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded.empty());
    }
    {
        const std::vector<std::int64_t> values = {42};
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(encoded, Bytes({0x80, 0x01, 4, 1, 84}),
                        "single value 42");
        std::vector<std::int64_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
    {
        const std::vector<std::int64_t> values = {-1};
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(encoded, Bytes({0x80, 0x01, 4, 1, 1}),
                        "single value -1");
        std::vector<std::int64_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
    {
        // Values 0..129 -> 129 deltas: one full block of 128 plus a tail
        // miniblock holding one valid delta padded with seven zeros.
        std::vector<std::int64_t> values(130);
        for (std::int64_t i = 0; i < 130; ++i) {
            values[static_cast<std::size_t>(i)] = i;
        }
        std::vector<std::uint8_t> encoded;
        CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
                 DeltaError::kOk);
        CheckExactBytes(
            encoded,
            Bytes({0x80, 0x01, 4, 130, 1, 0, 2, 0, 0, 0, 0, 2, 0}),
            "130 values crossing into a padded tail miniblock");
        std::vector<std::int64_t> decoded;
        CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
                 DeltaError::kOk);
        CHECK_TRUE(decoded == values);
    }
}

void TestExtremeInt64() {
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    const std::vector<std::int64_t> values = {
        0, kMax, kMin, kMax, kMin, 0, -1, 1, kMin, kMax, kMax, kMin};

    std::vector<std::uint8_t> encoded;
    CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
             DeltaError::kOk);
    std::vector<std::int64_t> decoded;
    CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
             DeltaError::kOk);
    CHECK_TRUE(decoded == values);

    // Every delta is a 64-bit magnitude, so the miniblock must use width 64.
    bool has_width_64 = false;
    for (std::uint8_t byte : encoded) {
        if (byte == 64U) {
            has_width_64 = true;
        }
    }
    CHECK_TRUE(has_width_64);
}

void TestExtremeInt32() {
    constexpr std::int32_t kMin = std::numeric_limits<std::int32_t>::min();
    constexpr std::int32_t kMax = std::numeric_limits<std::int32_t>::max();
    const std::vector<std::int32_t> values = {
        0, kMax, kMin, kMax, kMin, 0, -1, 1, kMin, kMax, kMax, kMin};

    std::vector<std::uint8_t> encoded;
    CHECK_EQ(delta_packed::Encode<std::int32_t>(values, encoded),
             DeltaError::kOk);

    bool has_width_32 = false;
    for (std::uint8_t byte : encoded) {
        if (byte == 32U) {
            has_width_32 = true;
        }
    }
    CHECK_TRUE(has_width_32);

    std::vector<std::int32_t> decoded;
    CHECK_EQ(delta_packed::Decode<std::int32_t>(encoded, decoded),
             DeltaError::kOk);
    CHECK_TRUE(decoded == values);
}

void TestZeroWidthBlocks() {
    std::vector<std::int64_t> values(300, 777);
    std::vector<std::uint8_t> encoded;
    CHECK_EQ(delta_packed::Encode<std::int64_t>(values, encoded),
             DeltaError::kOk);
    // Every delta is zero, so every miniblock width byte must be zero and no
    // packed payload bytes follow the width arrays.  Decode the layout to
    // locate the width section instead of assuming fixed header offsets.
    std::vector<std::int64_t> decoded;
    CHECK_EQ(delta_packed::Decode<std::int64_t>(encoded, decoded),
             DeltaError::kOk);
    CHECK_TRUE(decoded == values);

    // Header: block_size(2) + miniblocks(1) + count(2) + first_value(2).
    // Full block: min_delta(1, zigzag(0)) + four zero widths + no body.
    // Tail block holds 171 deltas -> 6 miniblocks (last padded), all width 0.
    const std::vector<std::uint8_t> expected = {
        0x80, 0x01, 4, 0xAC, 0x02, 0x92, 0x0C,
        0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0};
    CheckExactBytes(encoded, expected, "all-equal zero-width layout");
}

void TestUnalignedLengthsAndGeometries() {
    const std::uint32_t block_sizes[] = {128U, 256U, 512U};
    const std::uint32_t miniblock_sets[][2] = {
        {128U, 16U}, {256U, 8U}, {512U, 4U}};
    for (int geometry = 0; geometry < 3; ++geometry) {
        for (std::int64_t length = 0; length <= 400;
             length += static_cast<std::int64_t>(geometry + 1)) {
            std::vector<std::int32_t> values(static_cast<std::size_t>(length));
            for (std::int64_t i = 0; i < length; ++i) {
                values[static_cast<std::size_t>(i)] =
                    static_cast<std::int32_t>((i * 37) - 1000);
            }
            RoundTrip<std::int32_t>(
                values, block_sizes[geometry],
                miniblock_sets[geometry][1], "unaligned geometry sweep");
        }
    }
}

void TestRandomRoundTrips() {
    std::mt19937_64 rng(0xDE17AB17ULL);
    for (int iteration = 0; iteration < 200; ++iteration) {
        const std::size_t length =
            static_cast<std::size_t>(rng() % 600U);
        std::vector<std::int64_t> values(length);
        const std::uint64_t mode = rng() % 4U;
        std::int64_t rolling =
            static_cast<std::int64_t>(rng());
        for (std::size_t i = 0; i < length; ++i) {
            switch (mode) {
                case 0U:
                    rolling += static_cast<std::int64_t>(rng() % 7U);
                    values[i] = rolling;
                    break;
                case 1U:
                    values[i] =
                        static_cast<std::int64_t>(rng() % 2000U) - 1000;
                    break;
                case 2U:
                    values[i] = static_cast<std::int64_t>(rng());
                    break;
                default:
                    values[i] = (rng() & 1U)
                                    ? std::numeric_limits<
                                          std::int64_t>::max()
                                    : std::numeric_limits<
                                          std::int64_t>::min();
                    break;
            }
        }
        RoundTrip<std::int64_t>(values, 128U, 4U, "random int64 fuzz");

        std::vector<std::int32_t> narrow(length);
        for (std::size_t i = 0; i < length; ++i) {
            narrow[i] = static_cast<std::int32_t>(rng());
        }
        RoundTrip<std::int32_t>(narrow, 128U, 4U, "random int32 fuzz");
    }
}

void TestMalformedStreams() {
    const std::vector<std::int64_t> values = {7, 5, 3, 1, -2};
    std::vector<std::uint8_t> good;
    CHECK_EQ(delta_packed::Encode<std::int64_t>(values, good),
             DeltaError::kOk);

    std::vector<std::int64_t> decoded;
    for (std::size_t cut = 0; cut < good.size(); ++cut) {
        std::vector<std::uint8_t> truncated(good.begin(),
                                            good.begin() +
                                                static_cast<std::ptrdiff_t>(cut));
        decoded.clear();
        const DeltaError error =
            delta_packed::Decode<std::int64_t>(truncated, decoded);
        CHECK_TRUE(error != DeltaError::kOk);
    }

    {
        std::vector<std::uint8_t> bad = good;
        bad.push_back(0x00);
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kUnexpectedTrailingData);
    }
    {
        // block_size 129 is not a multiple of 128.
        const auto bad = Bytes({129, 4, 0});  // 129 fits one varint byte
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kBlockSizeOutOfRange);
    }
    {
        // block_size above the hard cap.
        const auto bad = Bytes({0x80, 0x80, 0x80, 0x40, 4, 0});
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kBlockSizeOutOfRange);
    }
    {
        // per-miniblock size 128 / 3 is not a multiple of eight.
        const auto bad = Bytes({0x80, 0x01, 3, 0});
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kInvalidArgument);
    }
    {
        // miniblock count zero.
        const auto bad = Bytes({0x80, 0x01, 0, 0});
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kInvalidArgument);
    }
    {
        // Illegal bit width 65 in the sole miniblock of a one-delta block;
        // 256 padding bytes keep the subsequent length check satisfied so the
        // width validation itself fires.
        std::vector<std::uint8_t> bad =
            Bytes({0x80, 0x01, 4, 2, 0, 2, 65});
        bad.insert(bad.end(), 256U, 0U);
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kBitWidthOutOfRange);
    }
    {
        // Ten continuation bytes followed by a terminator: an eleventh byte
        // is reached, which exceeds the 64-bit varint length limit.
        const auto bad =
            Bytes({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                   0x80, 0x80, 0x01});
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kMalformedUleb128);
    }
    {
        // Tenth varint byte (index 9) carries payload 0x02, which sets bits
        // above position 63 and must be rejected.
        const auto bad =
            Bytes({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                   0x82});
        CHECK_EQ(delta_packed::Decode<std::int64_t>(bad, decoded),
                 DeltaError::kMalformedUleb128);
    }
    {
        // A null buffer is invalid even when the advertised length is zero.
        CHECK_EQ(delta_packed::Decode<std::int64_t>(nullptr, 1, decoded),
                 DeltaError::kInvalidArgument);
        CHECK_EQ(delta_packed::Decode<std::int64_t>(nullptr, 0, decoded),
                 DeltaError::kInvalidArgument);
    }
}

void TestInvalidEncoderGeometry() {
    std::vector<std::uint8_t> out;
    const std::vector<std::int32_t> values = {1, 2, 3};
    CHECK_EQ(delta_packed::Encode<std::int32_t>(values, out, 129, 4),
             DeltaError::kBlockSizeOutOfRange);
    CHECK_EQ(delta_packed::Encode<std::int32_t>(values, out, 128, 3),
             DeltaError::kInvalidArgument);
    CHECK_EQ(delta_packed::Encode<std::int32_t>(
                 values, out, delta_packed::kMaxBlockSize + 128U, 4),
             DeltaError::kBlockSizeOutOfRange);
}

}  // namespace

int main() {
    TestStandardByteVectors();
    TestExtremeInt64();
    TestExtremeInt32();
    TestZeroWidthBlocks();
    TestUnalignedLengthsAndGeometries();
    TestRandomRoundTrips();
    TestMalformedStreams();
    TestInvalidEncoderGeometry();

    if (g_failures == 0) {
        std::cout << "All " << g_checks << " checks passed.\n";
    } else {
        std::cout << g_failures << " failures out of " << g_checks
                  << " checks.\n";
    }
    return g_failures == 0 ? 0 : 1;
}
