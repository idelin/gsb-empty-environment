#ifndef GS2_OID_HPP
#define GS2_OID_HPP

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "gs2/gs2_error.hpp"

namespace gs2 {

// Object identifier held as DER content bytes (tag and length excluded)
// together with its dotted-decimal representation.
class Oid {
public:
    Oid() = default;

    static Gs2Error fromDotted(std::string_view dotted, Oid& oid);
    static Gs2Error fromContent(std::vector<std::uint8_t> content, Oid& oid);

    const std::vector<std::uint8_t>& content() const noexcept { return content_; }
    const std::string& dotted() const noexcept { return dotted_; }

    bool operator==(const Oid& other) const noexcept {
        return content_ == other.content_;
    }
    bool operator!=(const Oid& other) const noexcept {
        return !(*this == other);
    }

private:
    std::vector<std::uint8_t> content_;
    std::string dotted_;
};

}  // namespace gs2

#endif  // GS2_OID_HPP
