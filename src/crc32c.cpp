// SPDX-License-Identifier: MIT

#include "xfsguard/crc32c.hpp"

#include "xfsguard/endian.hpp"

namespace xfsguard {

namespace {

constexpr uint32_t kCastagnoliReflectedPoly = 0x82F63B78u;

uint32_t crcTable[256];
bool tableInitialized = false;

void initializeTable() {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t crc = i;
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ kCastagnoliReflectedPoly;
            } else {
                crc >>= 1;
            }
        }
        crcTable[i] = crc;
    }
    tableInitialized = true;
}

} // namespace

uint32_t crc32cUpdateRaw(uint32_t registerValue, const uint8_t* data,
                         size_t length) {
    if (!tableInitialized) {
        initializeTable();
    }
    uint32_t crc = registerValue;
    for (size_t i = 0; i < length; ++i) {
        crc = crcTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

uint32_t crc32c(const uint8_t* data, size_t length) {
    return crc32cUpdateRaw(0xFFFFFFFFu, data, length) ^ 0xFFFFFFFFu;
}

uint32_t crc32cZeroedField(const uint8_t* block, size_t blockLength,
                           size_t crcOffset) {
    if (crcOffset + 4 > blockLength) {
        return 0;
    }

    uint32_t crc = 0xFFFFFFFFu;
    crc = crc32cUpdateRaw(crc, block, crcOffset);

    static const uint8_t kZeroField[4] = {0, 0, 0, 0};
    crc = crc32cUpdateRaw(crc, kZeroField, sizeof(kZeroField));

    const size_t tailOffset = crcOffset + 4;
    crc = crc32cUpdateRaw(crc, block + tailOffset,
                          blockLength - tailOffset);

    return crc ^ 0xFFFFFFFFu;
}

bool crc32cVerifyBe(const uint8_t* block, size_t blockLength,
                     size_t crcOffset) {
    if (block == nullptr || crcOffset + 4 > blockLength) {
        return false;
    }
    const uint32_t stored = beLoad32(block + crcOffset);
    const uint32_t computed = crc32cZeroedField(block, blockLength, crcOffset);
    return stored == computed;
}

} // namespace xfsguard
