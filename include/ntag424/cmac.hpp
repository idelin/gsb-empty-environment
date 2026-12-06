#pragma once

#include "ntag424/bytes.hpp"

#include <array>

namespace ntag424 {

enum class CmacTruncation {
    NxpEvenIndexedBytes,
    FirstEightBytes
};

Bytes aesCmac(const Bytes& key, const Bytes& message);

std::array<Byte, 8> truncateCmacTag(
    const Bytes& fullMac,
    CmacTruncation mode = CmacTruncation::NxpEvenIndexedBytes);

Bytes truncatedCmac(const Bytes& fullMac,
                    CmacTruncation mode = CmacTruncation::NxpEvenIndexedBytes);

} // namespace ntag424
