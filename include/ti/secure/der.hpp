#pragma once

#include "ti/secure/byte_view.hpp"
#include "ti/secure/error.hpp"
#include "ti/secure/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ti::secure::der {

enum class TagClass : std::uint8_t {
    Universal = 0,
    Application = 1,
    Context = 2,
    Private = 3,
};

struct Node {
    TagClass tag_class = TagClass::Universal;
    bool constructed = false;
    std::uint32_t tag_number = 0;
    ByteView raw;
    ByteView content;
    std::vector<Node> children;

    [[nodiscard]] bool is_universal(std::uint32_t number) const noexcept {
        return tag_class == TagClass::Universal && tag_number == number;
    }

    [[nodiscard]] bool is_context(std::uint32_t number) const noexcept {
        return tag_class == TagClass::Context && tag_number == number;
    }
};

constexpr std::uint32_t kMaxNestingDepth = 16;

Result<Node> parse(ByteView input);
Result<Node> parse_prefix(ByteView input, std::size_t& consumed);

bool parse_uint64(const Node& node, std::uint64_t& value, Error& error);
bool parse_oid(const Node& node, std::string& value, Error& error);

bool has_unused_bits(const Node& bit_string);
ByteView bit_string_bytes(const Node& bit_string);

}  // namespace ti::secure::der
