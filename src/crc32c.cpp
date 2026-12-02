#include "ufs2_audit/ufs2_audit.hpp"

#include <array>

namespace ufs2audit {

namespace {

// Reflected Castagnoli polynomial.
constexpr std::uint32_t kCrc32cPolyReflected = 0x82F63B78u;

const std::array<std::uint32_t, 256>& crc32cTableArray() {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> entries{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int bit = 0; bit < 8; ++bit) {
                c = (c & 1u) != 0 ? (kCrc32cPolyReflected ^ (c >> 1))
                                  : (c >> 1);
            }
            entries[i] = c;
        }
        return entries;
    }();
    return table;
}

} // namespace

std::uint32_t crc32cCastagnoli(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr) {
        return 0;
    }
    const auto& table = crc32cTableArray();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < length; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

std::uint32_t crc32cCastagnoli(const std::vector<std::uint8_t>& data) {
    return crc32cCastagnoli(data.data(), data.size());
}

} // namespace ufs2audit
