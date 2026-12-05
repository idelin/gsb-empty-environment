#include "minitest.hpp"

#include "szguard/real_uint64.hpp"

#include <cstdint>
#include <vector>

using szguard::decodeRealU64;
using szguard::encodeRealU64;
using szguard::RealU64Decode;

namespace {

std::vector<uint8_t> bytes(std::initializer_list<unsigned> values) {
    std::vector<uint8_t> result;
    for (unsigned value : values) result.push_back(static_cast<uint8_t>(value));
    return result;
}

void checkRoundTrip(uint64_t value, size_t expectedLength) {
    uint8_t encoded[9] = {0};
    const size_t length = encodeRealU64(value, encoded);
    CHECK_EQ(length, expectedLength);
    const RealU64Decode decoded =
        decodeRealU64(encoded, length, /*enforceCanonical=*/true);
    CHECK(decoded.status == RealU64Decode::Status::Ok);
    CHECK_EQ(decoded.value, value);
    CHECK_EQ(decoded.length, length);
}

}  // namespace

TEST_CASE(number_short_form_covers_zero_to_127) {
    for (uint64_t value = 0; value < 128; ++value) {
        uint8_t wire = static_cast<uint8_t>(value);
        const RealU64Decode decoded =
            decodeRealU64(&wire, 1, /*enforceCanonical=*/true);
        CHECK(decoded.status == RealU64Decode::Status::Ok);
        CHECK_EQ(decoded.value, value);
        CHECK_EQ(decoded.length, 1u);
        CHECK_EQ(decoded.leadingOnes, 0);

        uint8_t encoded[9];
        CHECK_EQ(encodeRealU64(value, encoded), 1u);
        CHECK_EQ(encoded[0], static_cast<uint8_t>(value));
    }
}

TEST_CASE(number_known_wire_vectors_match_spec_table) {
    struct Vector {
        std::vector<uint8_t> wire;
        uint64_t value;
        int leadingOnes;
    };
    const Vector vectors[] = {
        {bytes({0x00}), 0, 0},
        {bytes({0x7F}), 127, 0},
        {bytes({0x80, 0x80}), 128, 1},
        {bytes({0x81, 0x00}), 256, 1},
        {bytes({0xBF, 0xFF}), 16383, 1},          // 2^14 - 1
        {bytes({0xC0, 0x40, 0x00}), 16384, 2},   // 2^14
        {bytes({0xDF, 0xFF, 0xFF}), 2097151, 2},  // 2^21 - 1
        {bytes({0xE0, 0x20, 0x00, 0x00}), 2097152, 3},  // 2^21
        {bytes({0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}),
         (1ULL << 56) - 1, 7},
        {bytes({0xFF, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
         1ULL << 56, 8},
        {bytes({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}),
         UINT64_MAX, 8},
    };
    for (const Vector& vector : vectors) {
        const RealU64Decode decoded = decodeRealU64(
            vector.wire.data(), vector.wire.size(), true);
        CHECK(decoded.status == RealU64Decode::Status::Ok);
        CHECK_EQ(decoded.value, vector.value);
        CHECK_EQ(decoded.length, vector.wire.size());
        CHECK_EQ(decoded.leadingOnes, vector.leadingOnes);
    }
}

TEST_CASE(number_canonical_encoder_boundary_lengths) {
    checkRoundTrip(127, 1);
    checkRoundTrip(128, 2);
    checkRoundTrip(16383, 2);
    checkRoundTrip(16384, 3);
    checkRoundTrip((1ULL << 21) - 1, 3);
    checkRoundTrip(1ULL << 21, 4);
    checkRoundTrip((1ULL << 49) - 1, 7);
    checkRoundTrip(1ULL << 49, 8);
    checkRoundTrip((1ULL << 56) - 1, 8);
    checkRoundTrip(1ULL << 56, 9);
    checkRoundTrip(UINT64_MAX, 9);
    checkRoundTrip(0x123456789ABCDEF0ULL, 9);
}

TEST_CASE(number_truncated_inputs_rejected) {
    const std::vector<std::vector<uint8_t>> truncated = {
        {},
        bytes({0x80}),                 // k=1 needs one extra byte
        bytes({0xC0, 0x00}),           // k=2 needs two extra, got one
        bytes({0xE0, 0x00, 0x00}),     // k=3 needs three extra
        bytes({0xFE, 0xFF, 0xFF}),     // k=7 needs seven extra
        bytes({0xFF, 0x00, 0x00}),     // k=8 needs eight extra
    };
    for (const auto& wire : truncated) {
        const RealU64Decode decoded =
            decodeRealU64(wire.data(), wire.size(), true);
        CHECK(decoded.status == RealU64Decode::Status::Truncated);
    }

    // With len == declared length everything decodes.
    const auto full = bytes({0xFF, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                             0x00, 0x00});
    CHECK(decodeRealU64(full.data(), full.size(), true).status ==
          RealU64Decode::Status::Ok);
}

TEST_CASE(number_non_canonical_encodings_rejected) {
    const std::vector<std::vector<uint8_t>> nonCanonical = {
        bytes({0x80, 0x00}),  // value 0 via k=1 (should be 0x00)
        bytes({0x80, 0x7F}),  // value 127 via k=1 (should be 0x7F)
        bytes({0x81, 0x00}),  // value 256? No: (1<<8)|0 = 256 canonical
    };
    // The third vector above is actually canonical; verify it separately.
    CHECK(decodeRealU64(nonCanonical[2].data(), nonCanonical[2].size(), true)
              .status == RealU64Decode::Status::Ok);

    const std::vector<std::vector<uint8_t>> bad = {
        bytes({0x80, 0x00}),
        bytes({0x80, 0x7F}),
        bytes({0xC0, 0x00, 0x00}),  // value 0 via k=2
        bytes({0xC0, 0x00, 0x7F}),  // value 127 via k=2
        bytes({0xFE, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),  // 0 k=7
        bytes({0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0x00}),  // 0 k=8
        bytes({0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0xFF}),  // 255 k=8 (fits one byte)
    };
    for (const auto& wire : bad) {
        const RealU64Decode strict =
            decodeRealU64(wire.data(), wire.size(), true);
        CHECK(strict.status == RealU64Decode::Status::NonCanonical);
        // Lenient mode still decodes the same value and consumes the prefix.
        const RealU64Decode lenient =
            decodeRealU64(wire.data(), wire.size(), false);
        CHECK(lenient.status == RealU64Decode::Status::Ok);
        CHECK_EQ(lenient.length, wire.size());
        CHECK_EQ(lenient.value, strict.value);
    }
}

TEST_CASE(number_decoder_never_overreads) {
    const auto wire = bytes({0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                             0xFF, 0xFF});
    // Ask for only part of the buffer; truncation must be reported.
    for (size_t len = 0; len < wire.size(); ++len) {
        const RealU64Decode decoded =
            decodeRealU64(wire.data(), len, true);
        CHECK(decoded.status == RealU64Decode::Status::Truncated ||
              decoded.status == RealU64Decode::Status::NonCanonical);
    }
}
