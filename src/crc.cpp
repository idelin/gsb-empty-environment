#include "xz_audit/crc.hpp"

namespace xz_audit {

namespace {

const std::uint32_t kCrc32PolyReflected = 0xEDB88320u;
const std::uint64_t kCrc64PolyReflected = 0xC96C5795D7870F42ULL;

const std::uint32_t *crc32_table() {
    static std::uint32_t table[256];
    static const bool initialized = [] {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1u) ? (kCrc32PolyReflected ^ (crc >> 1))
                                 : (crc >> 1);
            }
            table[i] = crc;
        }
        return true;
    }();
    (void)initialized;
    return table;
}

const std::uint64_t *crc64_table() {
    static std::uint64_t table[256];
    static const bool initialized = [] {
        for (std::uint64_t i = 0; i < 256; ++i) {
            std::uint64_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1ULL) ? (kCrc64PolyReflected ^ (crc >> 1))
                                    : (crc >> 1);
            }
            table[i] = crc;
        }
        return true;
    }();
    (void)initialized;
    return table;
}

} // namespace

void Crc32::update(const std::uint8_t *data, std::size_t len) noexcept {
    const std::uint32_t *table = crc32_table();
    std::uint32_t crc = register_;
    for (std::size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    register_ = crc;
}

void Crc64::update(const std::uint8_t *data, std::size_t len) noexcept {
    const std::uint64_t *table = crc64_table();
    std::uint64_t crc = register_;
    for (std::size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ static_cast<std::uint64_t>(data[i])) & 0xFFULL]
              ^ (crc >> 8);
    }
    register_ = crc;
}

std::uint32_t crc32_ieee(const std::uint8_t *data, std::size_t len) {
    Crc32 crc;
    crc.update(data, len);
    return crc.finish();
}

std::uint64_t crc64_ecma(const std::uint8_t *data, std::size_t len) {
    Crc64 crc;
    crc.update(data, len);
    return crc.finish();
}

} // namespace xz_audit
