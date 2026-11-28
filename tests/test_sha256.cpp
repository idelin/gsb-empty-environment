#include <cstring>
#include <string>
#include <vector>

#include "test_framework.h"
#include "zfsv/sha256.h"

namespace {

std::string hex_of(const zfsv::Sha256::Digest& d) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (uint8_t b : d) {
        out.push_back(kHex[(b >> 4) & 0xF]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

} // namespace

TEST_CASE(sha256_empty) {
    const auto d = zfsv::Sha256::hash("", 0);
    CHECK(hex_of(d) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE(sha256_abc) {
    const auto d = zfsv::Sha256::hash("abc", 3);
    CHECK(hex_of(d) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE(sha256_million_a) {
    std::vector<uint8_t> data(1000000, 'a');
    const auto d = zfsv::Sha256::hash(data.data(), data.size());
    CHECK(hex_of(d) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE(sha256_streaming_matches_one_shot) {
    std::vector<uint8_t> data(1000);
    for (size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    zfsv::Sha256 s;
    s.update(data.data(), 100);   // split across buffer boundary
    s.update(data.data() + 100, 900);
    CHECK(s.final() == zfsv::Sha256::hash(data.data(), data.size()));
}

TEST_CASE(sha256_56_byte_edge) {
    // 55/56/64-byte inputs exercise the padding boundary; feed them one
    // byte at a time and require equality with the one-shot result.
    for (const size_t n : {55UL, 56UL, 64UL, 119UL, 128UL}) {
        std::vector<uint8_t> data(n, 0x5A);
        zfsv::Sha256 s;
        for (size_t i = 0; i < n; ++i) {
            s.update(data.data() + i, 1);
        }
        CHECK(s.final() == zfsv::Sha256::hash(data.data(), data.size()));
    }
}
