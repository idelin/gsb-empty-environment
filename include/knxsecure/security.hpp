#pragma once

#include <cstdint>

#include "knxsecure/errors.hpp"
#include "knxsecure/types.hpp"

namespace knxsecure {

/// KNX Data Secure Security Control Field (SCF).
///
/// Bit layout:
///   7   Tool Access
///   6   reserved (0)
///   5   reserved (0)
///   4   Confidentiality (encrypted ASDU)
///   3   System Broadcast
///   2-0 Secure service (0 = S-A_Data, 2 = S-A_Sync_Req,
///        3 = S-A_Sync_Res)
///
/// Authentication is mandatory for all secure services; an SCF without the
/// tool access / system broadcast privilege is an ordinary authenticated
/// frame.  Keeping the service in the SCF means the APCI can stay at 0x03F1
/// for data, sync request and sync response alike, and the service value is
/// covered by the MAC.
struct SecurityControlField {
    bool toolAccess = false;
    bool confidentiality = true;
    bool systemBroadcast = false;
    SecurityService service = SecurityService::Data;

    static constexpr std::uint8_t kToolAccessMask = 0x80;
    static constexpr std::uint8_t kConfidentialityMask = 0x10;
    static constexpr std::uint8_t kSystemBroadcastMask = 0x08;
    static constexpr std::uint8_t kReservedMask = 0x60;
    static constexpr std::uint8_t kServiceMask = 0x07;

    std::uint8_t raw() const;
    static Error parse(std::uint8_t raw, SecurityControlField& out);

    bool operator==(const SecurityControlField& other) const;
    bool operator!=(const SecurityControlField& other) const { return !(*this == other); }
};

}  // namespace knxsecure
