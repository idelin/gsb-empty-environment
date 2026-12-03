#include <cstring>
#include <string>

#include "tdisp/sha256.hpp"
#include "test_macros.hpp"

using namespace tdisp;

namespace {

ConfigDigest digestFromHex(const std::string& hex) {
    ConfigDigest digest{};
    for (std::size_t i = 0; i < digest.size(); ++i) {
        const auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return c - 'A' + 10;
        };
        digest[i] = static_cast<uint8_t>((nibble(hex[i * 2]) << 4) |
                                         nibble(hex[i * 2 + 1]));
    }
    return digest;
}

void testKnownAnswerVectors() {
    const ConfigDigest empty =
        digestFromHex("e3b0c44298fc1c149afbf4c8996fb924"
                      "27ae41e4649b934ca495991b7852b855");
    CHECK_TRUE(Sha256::hash(Span<const uint8_t>(nullptr, 0)) == empty);

    const std::string abc = "abc";
    const ConfigDigest abcDigest =
        digestFromHex("ba7816bf8f01cfea414140de5dae2223"
                      "b00361a396177a9cb410ff61f20015ad");
    CHECK_TRUE(Sha256::hash(Span<const uint8_t>(
                   reinterpret_cast<const uint8_t*>(abc.data()),
                   abc.size())) == abcDigest);

    const std::string millionA(1000000, 'a');
    const ConfigDigest millionDigest =
        digestFromHex("cdc76e5c9914fb9281a1c7e284d73e67"
                      "f1809a48a497200e046d39ccc7112cd0");
    const ConfigDigest actual = digestConfigSpace(
        reinterpret_cast<const uint8_t*>(millionA.data()),
        millionA.size());
    CHECK_TRUE(actual == millionDigest);
    CHECK_TRUE(actual != abcDigest);
}

void testIncrementalEquivalence() {
    std::vector<uint8_t> image(300);
    for (std::size_t i = 0; i < image.size(); ++i) {
        image[i] = static_cast<uint8_t>(i * 7 + 3);
    }

    const ConfigDigest whole = digestConfigSpace(image);

    Sha256 engine;
    engine.update(Span<const uint8_t>(image.data(), 1));
    engine.update(Span<const uint8_t>(image.data() + 1, 63));
    engine.update(Span<const uint8_t>(image.data() + 64, 64));
    engine.update(Span<const uint8_t>(image.data() + 128, 172));
    CHECK_TRUE(engine.finish() == whole);

    // Any single-bit change must change the fingerprint.
    std::vector<uint8_t> mutated = image;
    mutated[137] ^= 0x01u;
    CHECK_TRUE(digestConfigSpace(mutated) != whole);
}

}  // namespace

int main() {
    testKnownAnswerVectors();
    testIncrementalEquivalence();
    return tdisp_test::finish("sha256");
}
