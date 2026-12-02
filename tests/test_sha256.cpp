#include "test_framework.hpp"

#include "u2f/sha256.hpp"

#include <algorithm>
#include <string>

namespace {

std::string digest_hex(const std::string& input) {
    return u2f::to_hex(u2f::sha256(input));
}

} // namespace

U2F_TEST("sha256 FIPS known-answer vectors") {
    CHECK_EQ(digest_hex(""),
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK_EQ(digest_hex("abc"),
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK_EQ(digest_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK_EQ(digest_hex(std::string(55, 'a')),
             "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    CHECK_EQ(digest_hex(std::string(1000, 'a')),
             "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

U2F_TEST("sha256 streaming matches one-shot for arbitrary chunking") {
    const std::string input =
        "The quick brown fox jumps over the lazy dog. U2F CTAP1 verification core.";
    const std::string expected = digest_hex(input);

    u2f::Sha256 hasher;
    for (std::size_t i = 0; i < input.size(); ++i) {
        hasher.update(reinterpret_cast<const uint8_t*>(input.data() + i), 1);
    }
    CHECK_EQ(u2f::to_hex(hasher.finalize()), expected);

    u2f::Sha256 chunked;
    for (std::size_t i = 0; i < input.size(); i += 7) {
        const std::size_t chunk = std::min<std::size_t>(7, input.size() - i);
        chunked.update(reinterpret_cast<const uint8_t*>(input.data() + i), chunk);
    }
    CHECK_EQ(u2f::to_hex(chunked.finalize()), expected);
}

U2F_TEST("sha256 reset produces empty-input digest again") {
    u2f::Sha256 hasher;
    hasher.update(std::string_view("abc"));
    hasher.reset();
    CHECK_EQ(u2f::to_hex(hasher.finalize()),
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}
