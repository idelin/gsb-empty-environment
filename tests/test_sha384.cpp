#include "minitest.hpp"

#include "rot_verify/sha384.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace rot_verify;

namespace {

std::vector<uint8_t> repeated(uint8_t value, std::size_t count) {
    return std::vector<uint8_t>(count, value);
}

void expect_digest(const std::vector<uint8_t>& data, const std::string& expected_hex) {
    Digest48 digest = sha384_hash(ByteSpan(data.data(), data.size()));
    std::string got_hex = to_hex(digest);
    ++minitest::check_count();
    if (got_hex != expected_hex) {
        minitest::report_failure("sha384 expected vector", __FILE__, __LINE__,
                                 "\n    got      = " + got_hex +
                                     "\n    expected = " + expected_hex);
    }
}

}  // namespace

MT_TEST(sha384_known_answer_vectors) {
    expect_digest({},
                  "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7"
                  "bf63f6e1da274edebfe76f65fbd51ad2f14898b95b");

    expect_digest(std::vector<uint8_t>{'a', 'b', 'c'},
                  "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b"
                  "605a43ff5bed8086072ba1e7cc2358baeca134c825a7");

    const std::string long_message =
        "abcdbcdecdefdefgefghighijhijkijkljklmklmnlmnomnopnopq";
    expect_digest(std::vector<uint8_t>(long_message.begin(), long_message.end()),
                  // Independent oracle (Node crypto / LibreSSL) value for the
                  // exact 53-byte literal above.
                  "473244cc07e64a7eca95342666b65c02b103d5b290383fece307dcdd"
                  "930649b2dcf34a13a727a48837447cbaa453c5e5");
}

MT_TEST(sha384_block_boundary_vectors) {
    // Lengths around the 112-byte padding threshold and the 128-byte block.
    expect_digest(repeated(0x61, 111),
                  "3c37955051cb5c3026f94d551d5b5e2ac38d572ae4e07172085fed"
                  "81f8466b8f90dc23a8ffcdea0b8d8e58e8fdacc80a");
    expect_digest(repeated(0x61, 112),
                  "187d4e07cb306103c69967bf544d0dfbe9042577599c73c330abc0"
                  "cb64c61236d5ed565ee19119d8c31779a38f791fcd");
    expect_digest(repeated(0x61, 113),
                  "1d6bed01626682961b50da078a6b1da707c1da0c8a0a3226f15923"
                  "5bd45ed724a0622fa6f39fd70007a6c72a5cda43ae");
    expect_digest(repeated(0x61, 127),
                  "9bd06b1763c2cf7aef40e795dc65bc96d59c41b537f3ad72ebdefd"
                  "485476b5717c1aeb37c327fe9c1831b12b9efd08ae");
    expect_digest(repeated(0x61, 128),
                  "edb12730a366098b3b2beac75a3bef1b0969b15c48e2163c23d9699"
                  "4f8d1bef760c7e27f3c464d3829f56c0d53808b0b");
    expect_digest(repeated(0x61, 129),
                  "39b6f5a7b0e781dbc419f72e49b30eaac10f2c98c4403bc610da310"
                  "67fd1b48f324138c8615d2b496d08d73d5e865326");
    expect_digest(repeated(0x61, 1000),
                  "f54480689c6b0b11d0303285d9a81b21a93bca6ba5a1b4472765dca4"
                  "da45ee328082d469c650cd3b61b16d3266ab8ced");
}

MT_TEST(sha384_streaming_matches_one_shot) {
    std::vector<uint8_t> data(5000);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<uint8_t>((i * 31u + 5u) & 0xffu);
    }
    Digest48 one_shot = sha384_hash(ByteSpan(data.data(), data.size()));

    Sha384 hasher;
    for (std::size_t offset = 0; offset < data.size();) {
        std::size_t chunk = 1 + (offset % 137);
        if (chunk > data.size() - offset) {
            chunk = data.size() - offset;
        }
        hasher.update(data.data() + offset, chunk);
        offset += chunk;
    }
    Digest48 streamed = hasher.finalize();
    MT_CHECK(constant_time_equal(one_shot, streamed));
}

MT_TEST(constant_time_compare_detects_single_bit) {
    Digest48 left{};
    Digest48 right{};
    MT_CHECK(constant_time_equal(left, right));
    right[31] = 0x01;
    MT_CHECK(!constant_time_equal(left, right));
    right[31] = 0x00;
    right[47] = 0x80;
    MT_CHECK(!constant_time_equal(left, right));
}
