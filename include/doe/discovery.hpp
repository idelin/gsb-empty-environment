// SPDX-License-Identifier: MIT
//
// DOE Discovery (Vendor 0x0001, Type 0x00) request/response codec.
//
// A Discovery request carries one payload DW whose low byte is the requested
// entry index (0-based). A Discovery response carries one protocol entry DW:
// Vendor ID [15:0], Data Object Type [23:16], Next Index [31:24]; Next Index
// 0xFF terminates the listing. Walking the index chain enumerates the device's
// supported (Vendor, Type) pairs, which the agent cross-checks against its
// local whitelist before any security negotiation.

#pragma once

#include "doe/types.hpp"

#include <cstdint>
#include <vector>

namespace doe {

struct DiscoveryEntry {
    ProtocolId protocol;
    std::uint8_t next_index = spec::kDiscEndIndex;
};

// Build a Discovery request object asking for entry `index`.
Result<DoeDataObject> makeDiscoveryRequest(std::uint8_t index);

// Decode one Discovery response entry.
Result<DiscoveryEntry> parseDiscoveryResponse(const DoeDataObject& response);

// Build the Discovery response for `requested_index` from a supported list:
// returns the entry at that index (with the next index chained) or a
// terminating entry (Next Index = 0xFF) when the index is out of range.
DoeDataObject makeDiscoveryResponse(const std::vector<ProtocolId>& protocols,
                                     std::uint8_t requested_index);

} // namespace doe
