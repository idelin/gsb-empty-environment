#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <algorithm>
#include <unordered_set>

using namespace uwb_sts;
using namespace uwb_test;

// Independent vectors produced with LibreSSL `openssl enc -aes-128-ecb`
// (FIPS-197 key/block and the exact V_upper || BE32(V_lower) counter blocks).
UWB_TEST_CASE(drbg_sts_block_known_answer_vectors) {
    const Aes128Key key = testKey();
    const VUpper upper = testUpper();

    UWB_CHECK_EQ(hexEncode(makeStsCounterBlock(upper, 1)),
                 std::string("0102030405060708090a0b0c00000001"));
    UWB_CHECK_EQ(hexEncode(deriveStsBlock(key, upper, 1)),
                 std::string("93e3cc7525121b934ef608c1537c1159"));
    UWB_CHECK_EQ(hexEncode(deriveStsBlock(key, upper, 2)),
                 std::string("0605682633f55fc5385c0d45add86d35"));
}

UWB_TEST_CASE(drbg_ctr_full128_matches_sp800_38a_keystream) {
    const Aes128Key key = hexArray<16>("2b7e151628aed2a6abf7158809cf4f3c");
    const AesBlock initial = hexArray<16>("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");

    AesCtrDrbg drbg(key, initial, CounterMode::Full128);
    const AesBlock block0 = drbg.nextKeystreamBlock();
    UWB_CHECK_EQ(hexEncode(block0),
                 std::string("ec8cdf7398607cb0f2d21675ea9ea1e4"));
    // Big-endian 128-bit counter increment carries the final 0xff byte.
    UWB_CHECK_EQ(hexEncode(drbg.counter()),
                 std::string("f0f1f2f3f4f5f6f7f8f9fafbfcfdff00"));
}

UWB_TEST_CASE(drbg_low32_policy_matches_consecutive_v_lower) {
    const Aes128Key key = testKey();
    const VUpper upper = testUpper();
    AesCtrDrbg drbg(key, makeStsCounterBlock(upper, 1), CounterMode::Low32Word);

    UWB_CHECK_EQ(hexEncode(drbg.nextKeystreamBlock()),
                 std::string("93e3cc7525121b934ef608c1537c1159"));
    UWB_CHECK_EQ(hexEncode(drbg.nextKeystreamBlock()),
                 std::string("0605682633f55fc5385c0d45add86d35"));
    UWB_CHECK_EQ(hexEncode(drbg.counter()),
                 std::string("0102030405060708090a0b0c00000003"));

    const std::vector<std::uint8_t> stream = deriveStsStream(key, upper, 1, 2);
    UWB_CHECK_EQ(hexEncode(stream),
                 std::string("93e3cc7525121b934ef608c1537c1159"
                             "0605682633f55fc5385c0d45add86d35"));
}

UWB_TEST_CASE(drbg_derivation_is_deterministic_and_session_bound) {
    const Aes128Key key = testKey();
    const VUpper upper = testUpper();
    const VUpper other_upper = hexArray<12>("ffffffffffffffffffffffff");
    const Aes128Key other_key = hexArray<16>("ffeeddccbbaa99887766554433221100");

    const std::vector<std::uint8_t> first = deriveStsStream(key, upper, 7, 4);
    const std::vector<std::uint8_t> repeat = deriveStsStream(key, upper, 7, 4);
    UWB_CHECK(first == repeat);

    UWB_CHECK(deriveStsStream(key, upper, 8, 4) != first);
    UWB_CHECK(deriveStsStream(key, other_upper, 7, 4) != first);
    UWB_CHECK(deriveStsStream(other_key, upper, 7, 4) != first);
    UWB_CHECK_EQ(deriveStsStream(key, upper, 7, 0).size(), 0u);
    UWB_CHECK_EQ(deriveStsStream(key, upper, 7, 3).size(), 48u);
}

UWB_TEST_CASE(drbg_many_counters_produce_distinct_blocks) {
    const Aes128Key key = testKey();
    const VUpper upper = testUpper();
    std::unordered_set<std::string> blocks;
    for (std::uint32_t lower = 1; lower <= 512; ++lower) {
        blocks.insert(hexEncode(deriveStsBlock(key, upper, lower)));
    }
    UWB_CHECK_EQ(blocks.size(), 512u);
}

UWB_TEST_CASE(drbg_32bit_counter_wrap_is_defined) {
    const Aes128Key key = testKey();
    const VUpper upper = testUpper();
    const std::vector<std::uint8_t> wrapped = deriveStsStream(key, upper, 0xFFFFFFFEu, 3);
    UWB_CHECK_EQ(wrapped.size(), 48u);
    UWB_CHECK(std::equal(wrapped.begin(), wrapped.begin() + 16,
                         deriveStsBlock(key, upper, 0xFFFFFFFEu).begin()));
    UWB_CHECK(std::equal(wrapped.begin() + 16, wrapped.begin() + 32,
                         deriveStsBlock(key, upper, 0xFFFFFFFFu).begin()));
    UWB_CHECK(std::equal(wrapped.begin() + 32, wrapped.end(),
                         deriveStsBlock(key, upper, 0x00000000u).begin()));
}
