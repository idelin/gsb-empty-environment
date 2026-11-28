#include "test_support.hpp"

#include "quic_gateway/crypto.hpp"
#include "quic_gateway/quic.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

using quic_gateway::ByteView;

void test_sha256_vectors() {
    CHECK(quic_gateway::to_hex(ByteView(quic_gateway::sha256(ByteView{}))) ==
          "e3b0c44298fc1c149afbf4c8996fb924"
          "27ae41e4649b934ca495991b7852b855");
    CHECK(quic_gateway::to_hex(
              ByteView(quic_gateway::sha256(
                  test_support::string_view_bytes("abc")))) ==
          "ba7816bf8f01cfea414140de5dae2223"
          "b00361a396177a9cb410ff61f20015ad");
}

void test_hmac_sha256_vectors() {
    std::array<quic_gateway::Byte, 20> key{};
    key.fill(0x0bU);
    const quic_gateway::Sha256Digest digest = quic_gateway::hmac_sha256(
        ByteView(key.data(), key.size()),
        test_support::string_view_bytes("Hi There"));
    CHECK(quic_gateway::to_hex(
              ByteView(digest.data(), digest.size())) ==
          "b0344c61d8db38535ca8afceaf0bf12b"
          "881dc200c9833da726e9376c2e32cff7");

    const quic_gateway::Sha256Digest jefe = quic_gateway::hmac_sha256(
        test_support::string_view_bytes("Jefe"),
        test_support::string_view_bytes("what do ya want for nothing?"));
    CHECK(quic_gateway::to_hex(ByteView(jefe.data(), jefe.size())) ==
          "5bdcc146bf60754e6a042426089575c7"
          "5a003f089d2739839dec58b964ec3843");

    std::array<quic_gateway::Byte, 131> long_key{};
    long_key.fill(0xaaU);
    const quic_gateway::Sha256Digest long_key_digest =
        quic_gateway::hmac_sha256(
            ByteView(long_key.data(), long_key.size()),
            test_support::string_view_bytes(
                "Test Using Larger Than Block-Size Key - Hash Key First"));
    CHECK(quic_gateway::to_hex(
              ByteView(long_key_digest.data(), long_key_digest.size())) ==
          "60e431591ee0b67f0d8a26aacbf5b77f"
          "8e0bc6213728c5140546040f0ee37f54");
}

void test_constant_time_equal() {
    const std::array<quic_gateway::Byte, 3> lhs{{1U, 2U, 3U}};
    const std::array<quic_gateway::Byte, 3> rhs{{1U, 2U, 3U}};
    const std::array<quic_gateway::Byte, 3> different{{1U, 2U, 4U}};
    CHECK(quic_gateway::constant_time_equal(
        ByteView(lhs.data(), lhs.size()),
        ByteView(rhs.data(), rhs.size())));
    CHECK(!quic_gateway::constant_time_equal(
        ByteView(lhs.data(), lhs.size()),
        ByteView(different.data(), different.size())));
    CHECK(!quic_gateway::constant_time_equal(
        ByteView(lhs.data(), lhs.size()),
        ByteView(lhs.data(), 2U)));
}

void test_varint_lengths() {
    CHECK(quic_gateway::varint_encoded_length(0U) == 1U);
    CHECK(quic_gateway::varint_encoded_length(63U) == 1U);
    CHECK(quic_gateway::varint_encoded_length(64U) == 2U);
    CHECK(quic_gateway::varint_encoded_length(16383U) == 2U);
    CHECK(quic_gateway::varint_encoded_length(16384U) == 4U);
    CHECK(quic_gateway::varint_encoded_length((1ULL << 30U) - 1U) == 4U);
    CHECK(quic_gateway::varint_encoded_length(1ULL << 30U) == 8U);
    CHECK(quic_gateway::varint_encoded_length((1ULL << 62U) - 1U) == 8U);
}

void test_varint_decode() {
    const std::array<quic_gateway::Byte, 1> one{{0x3fU}};
    const auto decoded_one = quic_gateway::decode_varint(
        ByteView(one.data(), one.size()), 0U, true);
    CHECK(decoded_one.ok());
    CHECK(decoded_one.varint.value == 63U);
    CHECK(decoded_one.varint.encoded_length == 1U);

    const std::array<quic_gateway::Byte, 2> two{{0x7fU, 0xffU}};
    const auto decoded_two = quic_gateway::decode_varint(
        ByteView(two.data(), two.size()), 0U, true);
    CHECK(decoded_two.ok());
    CHECK(decoded_two.varint.value == 16383U);
    CHECK(decoded_two.varint.encoded_length == 2U);

    const std::array<quic_gateway::Byte, 4> four{{
        0xbfU, 0xffU, 0xffU, 0xffU}};
    const auto decoded_four = quic_gateway::decode_varint(
        ByteView(four.data(), four.size()), 0U, true);
    CHECK(decoded_four.ok());
    CHECK(decoded_four.varint.value == (1ULL << 30U) - 1U);
    CHECK(decoded_four.varint.encoded_length == 4U);

    std::array<quic_gateway::Byte, 8> eight{};
    eight.fill(0xffU);
    const auto decoded_eight = quic_gateway::decode_varint(
        ByteView(eight.data(), eight.size()), 0U, true);
    CHECK(decoded_eight.ok());
    CHECK(decoded_eight.varint.value == (1ULL << 62U) - 1U);
    CHECK(decoded_eight.varint.encoded_length == 8U);
}

void test_varint_rejects_non_minimal_and_truncated() {
    const std::array<quic_gateway::Byte, 4> non_minimal{{
        0x80U, 0x00U, 0x00U, 0x01U}};
    const auto decoded = quic_gateway::decode_varint(
        ByteView(non_minimal.data(), non_minimal.size()), 0U, true);
    CHECK(!decoded.ok());
    CHECK(decoded.error == quic_gateway::VarintError::NonMinimal);
    CHECK(decoded.varint.value == 1U);
    CHECK(decoded.varint.encoded_length == 4U);

    const auto permissive = quic_gateway::decode_varint(
        ByteView(non_minimal.data(), non_minimal.size()), 0U, false);
    CHECK(permissive.ok());
    CHECK(permissive.varint.value == 1U);

    const std::array<quic_gateway::Byte, 1> truncated{{0x40U}};
    const auto decoded_truncated = quic_gateway::decode_varint(
        ByteView(truncated.data(), truncated.size()), 0U, true);
    CHECK(!decoded_truncated.ok());
    CHECK(decoded_truncated.error == quic_gateway::VarintError::Truncated);
    CHECK(decoded_truncated.varint.encoded_length == 2U);

    const auto empty = quic_gateway::decode_varint(ByteView{});
    CHECK(!empty.ok());
    CHECK(empty.error == quic_gateway::VarintError::Truncated);
}

}  // namespace

void run_crypto_varint_tests() {
    test_sha256_vectors();
    test_hmac_sha256_vectors();
    test_constant_time_equal();
    test_varint_lengths();
    test_varint_decode();
    test_varint_rejects_non_minimal_and_truncated();
}
