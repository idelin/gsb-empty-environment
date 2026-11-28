#include "pgp/crypto.hpp"

#include "test_util.hpp"

#include <string>
#include <vector>

int main() {
    using pgp::ByteView;

    const auto sha1_empty = pgp::sha1(ByteView(""));
    CHECK_TRUE(pgp::to_hex(sha1_empty) ==
               "da39a3ee5e6b4b0d3255bfef95601890afd80709");

    const auto sha1_abc = pgp::sha1(ByteView(std::string("abc")));
    CHECK_TRUE(pgp::to_hex(sha1_abc) ==
               "a9993e364706816aba3e25717850c26c9cd0d89d");

    const auto sha256_empty = pgp::sha256(ByteView(""));
    CHECK_TRUE(pgp::to_hex(sha256_empty) ==
               "e3b0c44298fc1c149afbf4c8996fb924"
               "27ae41e4649b934ca495991b7852b855");

    const auto sha256_abc = pgp::sha256(ByteView(std::string("abc")));
    CHECK_TRUE(pgp::to_hex(sha256_abc) ==
               "ba7816bf8f01cfea414140de5dae2223"
               "b00361a396177a9cb410ff61f20015ad");

    const auto bytes = test::bytes({0x00, 0x01, 0xAB, 0xFF});
    CHECK_TRUE(pgp::to_hex(ByteView(bytes)) == "0001abff");

    const std::string long_message =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK_TRUE(pgp::to_hex(pgp::sha1(ByteView(long_message))) ==
               "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK_TRUE(pgp::to_hex(pgp::sha256(ByteView(long_message))) ==
               "248d6a61d20638b8e5c026930c3e6039"
               "a33ce45964ff2167f6ecedd419db06c1");

    const std::vector<std::uint8_t> million_a(1000000U, 'a');
    CHECK_TRUE(pgp::to_hex(pgp::sha1(ByteView(million_a))) ==
               "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    CHECK_TRUE(pgp::to_hex(pgp::sha256(ByteView(million_a))) ==
               "cdc76e5c9914fb9281a1c7e284d73e67"
               "f1809a48a497200e046d39ccc7112cd0");

    return test::finish();
}
