// SPDX-License-Identifier: MIT
//
// Vendor / Protocol-ID whitelist and length policy for DOE objects.

#pragma once

#include "doe/types.hpp"

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace doe {

enum class Direction { Request, Response };

// Configurable boundary limits. Defaults follow the PCIe DOE spec ceiling;
// embedded agents are expected to tighten max_total_dwords to their needs.
struct PolicyLimits {
    std::uint32_t max_total_dwords = spec::kMaxLengthDwords;

    std::uint32_t max_payload_bytes() const {
        return (max_total_dwords > spec::kHeaderDwords
                    ? max_total_dwords - spec::kHeaderDwords
                    : 0U) *
               4U;
    }

    // A defensive embedded profile: at most 1024 DWs (4 KiB) per object.
    static PolicyLimits embedded(std::uint32_t max_total_dwords = 1024U) {
        PolicyLimits limits;
        limits.max_total_dwords = max_total_dwords;
        return limits;
    }
};

// Pair-based authorization table. A DOE protocol is authorized only when the
// exact (Vendor ID, Data Object Type) pair is present. The table also tracks
// known vendors so rejection reasons can distinguish an unknown Vendor from
// an unauthorized Protocol ID.
class ProtocolWhitelist {
public:
    ProtocolWhitelist() = default;

    // PCI-SIG canonical security/management protocols:
    //   0001:00 DOE Discovery
    //   0001:01 SPDM (device authentication / secure session negotiation)
    //   0001:02 CMA (Component Measurement and Authentication)
    static ProtocolWhitelist secureDefaults();

    void allow(ProtocolId id);
    void allow(std::uint16_t vendor_id, std::uint8_t type) {
        allow(ProtocolId{vendor_id, type});
    }

    // Removes a pair; returns true if it was present.
    bool revoke(ProtocolId id);

    bool allows(ProtocolId id) const;
    bool allows(std::uint16_t vendor_id, std::uint8_t type) const {
        return allows(ProtocolId{vendor_id, type});
    }
    bool hasVendor(std::uint16_t vendor_id) const;

    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }
    std::vector<ProtocolId> entries() const;

    // Returns Ok, VendorNotAllowed or ProtocolNotAllowed (with a message).
    Status checkProtocol(ProtocolId id) const;

private:
    std::unordered_set<std::uint32_t> entries_; // ProtocolId::key()
    std::unordered_set<std::uint16_t> vendors_;
};

// Combined wire-boundary and protocol-authorization policy enforced on every
// inbound and outbound DOE object crossing the agent boundary.
struct SecurityPolicy {
    ProtocolWhitelist whitelist = ProtocolWhitelist::secureDefaults();
    PolicyLimits limits{};

    // Validates header length against the configured boundary and the
    // (Vendor, Type) pair against the whitelist.
    Status inspectHeader(const DoeHeader& header, Direction direction) const;

    // Full-object inspection (payload size is expected to match the header,
    // as guaranteed by FrameDecoder/parseFrame).
    Status inspectObject(const DoeDataObject& object, Direction direction) const;
};

} // namespace doe
