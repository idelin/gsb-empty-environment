// SPDX-License-Identifier: MIT
//
// FIPS 180-4 known-answer tests and streaming boundary tests for the
// self-contained SHA implementations.

#include <string>
#include <vector>

#include "dmverity/sha.hpp"
#include "test_framework.hpp"

namespace {

std::string to_hex(const std::uint8_t* data, std::size_t length) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        out.push_back(kHex[data[index] >> 4]);
        out.push_back(kHex[data[index] & 0x0F]);
    }
    return out;
}

}  // namespace

TEST_CASE("sha256/empty-and-abc-known-answers") {
    std::uint8_t digest[dmverity::Sha256::kDigestSize];
    dmverity::Sha256::hash(nullptr, 0, digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const std::string abc = "abc";
    dmverity::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size(),
        digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("sha256/long-message-known-answer") {
    const std::string message(1000000, 'a');
    std::uint8_t digest[dmverity::Sha256::kDigestSize];
    dmverity::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(message.data()), message.size(),
        digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("sha256/streaming-chunk-boundaries") {
    const std::string message =
        "the quick brown fox jumps over the lazy dog; padding boundary probe";
    std::uint8_t whole[dmverity::Sha256::kDigestSize];
    dmverity::Sha256::hash(
        reinterpret_cast<const std::uint8_t*>(message.data()), message.size(),
        whole);

    for (std::size_t chunk = 1; chunk <= message.size(); ++chunk) {
        dmverity::Sha256 hasher;
        std::size_t offset = 0;
        while (offset < message.size()) {
            const std::size_t take =
                std::min(chunk, message.size() - offset);
            hasher.update(reinterpret_cast<const std::uint8_t*>(
                              message.data() + offset),
                          take);
            offset += take;
        }
        std::uint8_t partial[dmverity::Sha256::kDigestSize];
        hasher.finish(partial);
        CHECK(std::memcmp(whole, partial, sizeof(whole)) == 0);
    }
}

TEST_CASE("sha512/empty-and-abc-known-answers") {
    std::uint8_t digest[dmverity::Sha512::kDigestSize];
    dmverity::Sha512::hash(nullptr, 0, digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
             "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");

    const std::string abc = "abc";
    dmverity::Sha512::hash(
        reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size(),
        digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
             "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

TEST_CASE("sha512/long-message-known-answer") {
    const std::string message(1000000, 'a');
    std::uint8_t digest[dmverity::Sha512::kDigestSize];
    dmverity::Sha512::hash(
        reinterpret_cast<const std::uint8_t*>(message.data()), message.size(),
        digest);
    CHECK_EQ(to_hex(digest, sizeof(digest)),
             "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
             "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
}

TEST_CASE("sha512/streaming-chunk-boundaries") {
    const std::string message(300, '\x5A');
    std::uint8_t whole[dmverity::Sha512::kDigestSize];
    dmverity::Sha512::hash(
        reinterpret_cast<const std::uint8_t*>(message.data()), message.size(),
        whole);

    for (std::size_t chunk = 1; chunk <= 130; ++chunk) {
        dmverity::Sha512 hasher;
        std::size_t offset = 0;
        while (offset < message.size()) {
            const std::size_t take =
                std::min(chunk, message.size() - offset);
            hasher.update(reinterpret_cast<const std::uint8_t*>(
                              message.data() + offset),
                          take);
            offset += take;
        }
        std::uint8_t partial[dmverity::Sha512::kDigestSize];
        hasher.finish(partial);
        CHECK(std::memcmp(whole, partial, sizeof(whole)) == 0);
    }
}

int main() { return dmverity::testing::run_all(); }
