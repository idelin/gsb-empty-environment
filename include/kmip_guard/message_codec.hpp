// SPDX-License-Identifier: MIT
// Mapping between the domain engine model and KMIP v2.1 binary TTLV messages.
// The generic TTLV codec in ttlv.hpp is standards-generic; this layer gives
// the lifecycle/batch engine a concrete request/response-shaped wire mapping.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "kmip_guard/batch.hpp"
#include "kmip_guard/ttlv.hpp"

namespace kmip_guard {

// Serialize a KeyRecord's governed attributes as a TemplateAttribute-style
// Structure (one item per canonical tag; Link items repeat).
TtlvItem encodeKeyAttributes(const KeyRecord& record);

// Inverse of encodeKeyAttributes. Unknown tags are ignored for forward
// compatibility; missing optional attributes keep their defaults.
KeyRecord decodeKeyAttributes(const TtlvItem& attributeStructure);

// Encode a batch of engine requests as a KMIP RequestMessage byte stream.
std::vector<uint8_t> encodeLifecycleRequestBatch(
    const std::vector<BatchItemRequest>& requests);

// Decode a RequestMessage TTLV stream into engine batch requests.
// Throws TtlvParseError for wire malformation and std::invalid_argument for
// schema/operation values this profile does not model.
std::vector<BatchItemRequest> decodeLifecycleRequestBatch(
    const std::vector<uint8_t>& bytes,
    const TtlvParseOptions& options = TtlvParseOptions::kmipStrict());

// Convenience round-trip helper used by tests/diagnostics.
std::vector<BatchItemRequest> roundTripBatch(
    const std::vector<BatchItemRequest>& requests);

// Human-readable TTLV tree dump (diagnostics / the inspection CLI).
std::string dumpTtlvTree(const TtlvItem& item, size_t indent = 0);

} // namespace kmip_guard
