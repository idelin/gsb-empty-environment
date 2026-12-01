#ifndef COSE_DETAIL_CBOR_DETERMINISTIC_H
#define COSE_DETAIL_CBOR_DETERMINISTIC_H

#include "cose/encrypt0.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cose::detail {

enum class CborKind : std::uint8_t {
    unsigned_integer,
    negative_integer,
    byte_string,
    text_string,
    array,
    map,
    tag,
    simple,
    floating_point
};

struct CborValue {
    CborKind kind = CborKind::simple;
    std::uint64_t argument = 0;
    std::vector<std::uint8_t> encoded;
    std::vector<std::uint8_t> bytes;
    std::string text;
    std::vector<CborValue> items;
    std::vector<std::pair<CborValue, CborValue>> entries;
};

struct ParseError {
    ErrorCode code = ErrorCode::malformed_cbor;
    std::string message;
    std::size_t offset = 0;
};

class CborReader {
public:
    CborReader(ByteView input, std::size_t max_depth);

    bool parse_value(CborValue& value, ParseError& error);
    bool read_head(
        std::uint8_t& major_type,
        std::uint64_t& argument,
        std::uint8_t& additional_info,
        ParseError& error);
    bool read_span(std::uint64_t length, ByteView& out, ParseError& error);

    std::size_t position() const noexcept { return position_; }
    bool at_end() const noexcept { return position_ == input_.size; }

private:
    bool parse_value_impl(CborValue& value, std::size_t depth, ParseError& error);
    bool fail(
        ParseError& error,
        ErrorCode code,
        const char* message,
        std::size_t offset) const;

    ByteView input_;
    std::size_t position_ = 0;
    std::size_t max_depth_;
};

}  // namespace cose::detail

#endif  // COSE_DETAIL_CBOR_DETERMINISTIC_H
