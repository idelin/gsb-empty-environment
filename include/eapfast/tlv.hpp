#pragma once

#include "eapfast/types.hpp"

#include <cstdint>
#include <set>
#include <vector>

namespace eapfast::tlv {

constexpr std::uint16_t mandatory_mask = 0x8000;
constexpr std::uint16_t reserved_mask = 0x4000;
constexpr std::uint16_t type_mask = 0x3fff;

enum class Type : std::uint16_t {
    result = 1,
    nak = 2,
    error = 3,
    crypto_binding = 12,
    pac = 11
};

struct Tlv {
    std::uint16_t type = 0;
    bool mandatory = false;
    bool reserved = false;
    Bytes value;
};

Bytes encode(std::uint16_t type, ByteSpan value, bool mandatory = true);

// Rejects a set reserved bit, truncated values and trailing bytes. An
// unknown TLV carrying the mandatory bit is fatal. Unknown optional TLVs are
// returned so that callers can inspect them if desired.
std::vector<Tlv> parse(ByteSpan data,
                       const std::set<std::uint16_t>& known_types = {});

bool contains_type(const std::vector<Tlv>& values, std::uint16_t type);

struct PacAttribute {
    std::uint16_t type = 0;
    Bytes value;
};

enum class PacAttributeType : std::uint16_t {
    pac_key = 1,
    pac_opaque = 2,
    pac_lifetime = 3,
    authority_id = 4,
    identity = 5,
    authority_id_info = 7,
    pac_info = 9,
    pac_type = 10
};

Bytes encode_pac_attribute(std::uint16_t type, ByteSpan value);
std::vector<PacAttribute> parse_pac_attributes(ByteSpan data);

}  // namespace eapfast::tlv
