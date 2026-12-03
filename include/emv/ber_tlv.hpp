#pragma once

#include "emv/types.hpp"

#include <cstddef>
#include <vector>

namespace emv {

struct Tlv {
    Bytes tag;
    Bytes value;
    bool constructed = false;
    std::vector<Tlv> children;
};

struct ParseOptions {
    std::size_t max_depth = 24;
    std::size_t max_nodes = 4096;
};

Result<std::vector<Tlv>> parse_ber_tlv(const Bytes& input,
                                       const ParseOptions& options = {});

Bytes encode_length(std::size_t length);
Bytes encode_tlv(const Bytes& tag, const Bytes& value);

bool is_constructed_tag(const Bytes& tag);
std::vector<const Tlv*> find_tags(const std::vector<Tlv>& roots,
                                  const Bytes& tag);
Result<Bytes> find_unique_tag(const std::vector<Tlv>& roots,
                              const Bytes& tag);
Result<std::vector<Bytes>> parse_tag_list(const Bytes& input);

}  // namespace emv
