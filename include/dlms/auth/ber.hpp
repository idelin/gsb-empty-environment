#pragma once

#include <cstddef>
#include <cstdint>

#include "dlms/auth/common.hpp"

namespace dlms {
namespace auth {

struct BerElement {
    std::uint8_t tag = 0;
    Bytes value;
    std::size_t offset = 0;
    std::size_t total_length = 0;
};

struct BerPolicy {
    bool reject_indefinite_length = true;
    bool reject_noncanonical_length = true;
    bool reject_high_tag_numbers = true;
    std::size_t maximum_length_octets = 4;
};

Result<BerElement> parse_ber_element(const Bytes& input, std::size_t offset,
                                     const BerPolicy& policy);

Result<BerElement> parse_ber_element(const Bytes& input);

Result<BerElement> parse_ber_element_at(const Bytes& input, std::size_t offset);

Result<std::vector<BerElement>> parse_ber_children(const Bytes& content,
                                                   const BerPolicy& policy);

Result<std::vector<BerElement>> parse_ber_children(const Bytes& content);

Result<Oid> decode_oid_content(const Bytes& content);

Bytes encode_oid_content(const Oid& oid);

Bytes encode_length(std::size_t length);

Bytes encode_tlv(std::uint8_t tag, const Bytes& value);

Bytes encode_tlv(std::uint8_t tag, const Oid& value);

std::uint32_t read_u32_be(const std::uint8_t* data);

Bytes write_u32_be(std::uint32_t value);

}  // namespace auth
}  // namespace dlms
