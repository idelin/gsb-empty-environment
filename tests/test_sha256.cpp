#include "test_framework.hpp"

#include "snapshot_scan/paths.hpp"
#include "snapshot_scan/sha256.hpp"
#include "snapshot_scan/types.hpp"

#include <string>

using namespace ss;

SS_TEST(sha256_known_vectors) {
    SS_CHECK_EQ(Sha256::hex(std::string_view("")),
                 std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    SS_CHECK_EQ(Sha256::hex(std::string_view("abc")),
                 std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    SS_CHECK_EQ(Sha256::hex(std::string_view(
                    "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
                 std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

SS_TEST(sha256_million_a_and_streaming) {
    const std::string million(1'000'000U, 'a');
    SS_CHECK_EQ(Sha256::hex(million),
                 std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    Sha256 hasher;
    hasher.update(std::string_view("ab"));
    const std::uint8_t c = 'c';
    hasher.update(&c, 1U);
    SS_CHECK_EQ(Sha256::hexDigest(hasher.digest()),
                 std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    // Reuse after finalize.
    SS_CHECK_EQ(Sha256::hexDigest(hasher.digest()),
                 std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
}

SS_TEST(path_helpers_join_and_normalize) {
    SS_CHECK_EQ(joinPath("", "a"), std::string("a"));
    SS_CHECK_EQ(joinPath("a", "b"), std::string("a/b"));
    SS_CHECK_EQ(joinPath("a/", "b"), std::string("a/b"));
    SS_CHECK_EQ(baseNameOf("a/b/c.txt"), std::string_view("c.txt"));
    SS_CHECK_EQ(baseNameOf("plain.txt"), std::string_view("plain.txt"));

    std::string normalized;
    SS_CHECK_TRUE(normalizeLogicalPath("a/b/../c/./d", normalized));
    SS_CHECK_EQ(normalized, std::string("a/c/d"));
    SS_CHECK_FALSE(normalizeLogicalPath("a/../../etc", normalized));
    SS_CHECK_TRUE(isSafeComponent("name", 255));
    SS_CHECK_FALSE(isSafeComponent("a/b", 255));
    SS_CHECK_FALSE(isSafeComponent("..", 255));
    SS_CHECK_FALSE(isSafeComponent(std::string(300, 'x'), 255));

    SS_CHECK_EQ(decodeMountInfoEscapes("a\\040b\\011c"), std::string("a b\tc"));
    SS_CHECK_EQ(makeClassId(2096, 12345), std::string("dev=2096|ino=12345"));
}
