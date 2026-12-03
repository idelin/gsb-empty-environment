#pragma once

#include <array>

#include "tcg_opal/types.hpp"

namespace tcg::opal::uid {

// Well-known TCG Opal / Storage Core object UIDs. Byte sequences match the
// tables in the TCG Opal SSC v2.01 and the Linux kernel opal_proto.h
// (opaluid[]). UIDs travel as 8-byte byte-string tokens (short atom 0xA8).

// Authority / SM UID (the implicit authority object).
constexpr std::array<Byte, 8> kAuthority = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
// This SP.
constexpr std::array<Byte, 8> kThisSp = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
// Admin SP.
constexpr std::array<Byte, 8> kAdminSp = {0x00, 0x00, 0x02, 0x05, 0x00, 0x00, 0x00, 0x01};
// Locking SP.
constexpr std::array<Byte, 8> kLockingSp = {0x00, 0x00, 0x02, 0x02, 0x00, 0x00, 0x00, 0x01};
// Locking table.
constexpr std::array<Byte, 8> kLocking = {0x00, 0x00, 0x08, 0x01, 0x00, 0x00, 0x00, 0x01};
// Locking Range 0 (global range).
constexpr std::array<Byte, 8> kLockingGlobalRange = {0x00, 0x00, 0x08, 0x02, 0x00, 0x00, 0x00, 0x01};
// First per-user Locking Range object (Range 1); Range N uses byte [3] = 0x02 + N.
constexpr std::array<Byte, 8> kLockingRange1 = {0x00, 0x00, 0x08, 0x03, 0x00, 0x00, 0x00, 0x01};
// MBR object (shadowing).
constexpr std::array<Byte, 8> kMbr = {0x00, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x01};

// Build the UID of Locking Range N (N >= 1) from the range base.
constexpr std::array<Byte, 8> lockingRange(std::uint32_t rangeId) {
    std::array<Byte, 8> uid = kLockingRange1;
    uid[3] = static_cast<Byte>(0x02 + rangeId);
    return uid;
}

} // namespace tcg::opal::uid
