#include "test_framework.h"

#include <string>

#include "tpmattest/sha256.h"
#include "tpmattest/sha384.h"

namespace tpmattest_test {

namespace {

std::string toHex(const std::vector<std::uint8_t>& bytes) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2U);
    for (std::uint8_t byte : bytes) {
        out.push_back(kHex[(byte >> 4) & 0x0FU]);
        out.push_back(kHex[byte & 0x0FU]);
    }
    return out;
}

std::vector<std::uint8_t> vectorDigest(const tpmattest::Sha256::Digest& d) {
    return std::vector<std::uint8_t>(d.begin(), d.end());
}

std::vector<std::uint8_t> vectorDigest(const tpmattest::Sha384::Digest& d) {
    return std::vector<std::uint8_t>(d.begin(), d.end());
}

std::vector<std::uint8_t> takeBytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

}  // namespace

void groupSha256KnownAnswers() {
    // NIST FIPS 180-4 examples.
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha256::hash(takeBytes("")))),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha256::hash(takeBytes("abc")))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string one_million(1000000U, 'a');
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha256::hash(takeBytes(one_million)))),
             std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    // Streaming updates across block boundaries must match one-shot hashing.
    tpmattest::Sha256 ctx;
    const auto abc = takeBytes("abc");
    ctx.update(abc.data(), 1);
    ctx.update(abc.data() + 1, 2);
    CHECK_EQ(toHex(vectorDigest(ctx.finish())),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));

    const std::string across_blocks(100U, 'b');
    tpmattest::Sha256 split;
    const auto block_bytes = takeBytes(across_blocks);
    split.update(block_bytes.data(), 63);
    split.update(block_bytes.data() + 63, block_bytes.size() - 63U);
    CHECK_TRUE(toHex(vectorDigest(split.finish())) ==
               toHex(vectorDigest(tpmattest::Sha256::hash(block_bytes))));
}

void groupSha384KnownAnswers() {
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha384::hash(takeBytes("")))),
             std::string("38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
                         "274edebfe76f65fbd51ad2f14898b95b"));
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha384::hash(takeBytes("abc")))),
             std::string("cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                         "8086072ba1e7cc2358baeca134c825a7"));

    const std::string one_million(1000000U, 'a');
    CHECK_EQ(toHex(vectorDigest(tpmattest::Sha384::hash(takeBytes(one_million)))),
             std::string("9d0e1809716474cb086e834e310a4a1ced149e9c00f248527972cec5704c2a5b"
                         "07b8b3dc38ecc4ebae97ddd87f3d8985"));

    const std::string across_blocks(200U, 'c');
    tpmattest::Sha384 split;
    const auto block_bytes = takeBytes(across_blocks);
    split.update(block_bytes.data(), 127);
    split.update(block_bytes.data() + 127, block_bytes.size() - 127U);
    CHECK_TRUE(toHex(vectorDigest(split.finish())) ==
               toHex(vectorDigest(tpmattest::Sha384::hash(block_bytes))));

    tpmattest::Sha384 ctx;
    const auto abc = takeBytes("abc");
    ctx.update(abc.data(), 1);
    ctx.update(abc.data() + 1, 2);
    CHECK_EQ(toHex(vectorDigest(ctx.finish())),
             std::string("cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                         "8086072ba1e7cc2358baeca134c825a7"));
}

}  // namespace tpmattest_test
