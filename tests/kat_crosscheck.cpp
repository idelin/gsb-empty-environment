#include <cstdio>
#include <string>

#include "tpmattest/sha256.h"
#include "tpmattest/sha384.h"

namespace {

template <typename Container>
std::string hex(const Container& bytes) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    for (std::uint8_t byte : bytes) {
        out.push_back(kHex[(byte >> 4) & 0x0FU]);
        out.push_back(kHex[byte & 0x0FU]);
    }
    return out;
}

std::vector<std::uint8_t> fill(std::size_t length, std::uint8_t value) {
    return std::vector<std::uint8_t>(length, value);
}

}  // namespace

int main() {
    using tpmattest::Sha256;
    using tpmattest::Sha384;

    std::printf("sha256_100x62 %s\n",
                hex(Sha256::hash(fill(100U, 0x62U))).c_str());
    std::printf("sha256_64x61 %s\n",
                hex(Sha256::hash(fill(64U, 0x61U))).c_str());
    std::printf("sha256_55x61 %s\n",
                hex(Sha256::hash(fill(55U, 0x61U))).c_str());
    std::printf("sha256_56x61 %s\n",
                hex(Sha256::hash(fill(56U, 0x61U))).c_str());
    std::printf("sha384_200x63 %s\n",
                hex(Sha384::hash(fill(200U, 0x63U))).c_str());
    std::printf("sha384_112x61 %s\n",
                hex(Sha384::hash(fill(112U, 0x61U))).c_str());
    std::printf("sha384_128x61 %s\n",
                hex(Sha384::hash(fill(128U, 0x61U))).c_str());
    return 0;
}
