#ifndef DNSSEC_WIRE_NAME_HPP
#define DNSSEC_WIRE_NAME_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "dnssec/common.hpp"

namespace dnssec {

// A parsed, canonicalized DNS domain name.  Labels are stored without their
// length octets and are lower-cased (ASCII case folding).  The root name has
// zero labels.
class WireName {
public:
    WireName() = default;

    // Parse an uncompressed, length-prefixed wire name ending in a zero byte.
    // Compression pointers, extended label types and all malformed encodings
    // are rejected (see ErrorCode).
    static Result<WireName> parse(const std::uint8_t* data, std::size_t length);
    static Result<WireName> parse(const std::vector<std::uint8_t>& data);

    // Construct from a presentation-form name such as "www.Example.COM".
    // A trailing dot is optional; "." denotes the root.
    static Result<WireName> from_dotted(const std::string& dotted);

    // Re-emit the canonical lower-case wire encoding (including the final
    // zero length octet).
    std::vector<std::uint8_t> to_wire() const;

    // Presentation form with a trailing dot ("www.example.com."; "." for root).
    std::string to_dotted() const;

    const std::vector<std::vector<std::uint8_t>>& labels() const noexcept {
        return labels_;
    }

    std::size_t label_count() const noexcept { return labels_.size(); }
    bool is_root() const noexcept { return labels_.empty(); }

    // Length of the wire encoding in bytes (including the terminating zero).
    std::size_t wire_length() const noexcept;

    bool equals(const WireName& other) const noexcept;

    // Parent name (drop the left-most label).  Parent of the root is root.
    WireName parent() const;

    // "*.<this name>" used for wildcard proof construction.
    WireName wildcard_child() const;

private:
    static std::uint8_t fold_lower(std::uint8_t ch) noexcept;

    std::vector<std::vector<std::uint8_t>> labels_;
};

}  // namespace dnssec

#endif  // DNSSEC_WIRE_NAME_HPP
