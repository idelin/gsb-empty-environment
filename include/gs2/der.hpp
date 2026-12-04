#ifndef GS2_DER_HPP
#define GS2_DER_HPP

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "gs2/gs2_error.hpp"

namespace gs2 {

struct DerTlv {
    std::uint8_t tag = 0;
    std::size_t headerLength = 0;  // tag + length octets
    std::size_t contentLength = 0;
    std::size_t totalLength = 0;
};

// Reads one DER TLV from the front of `data`. Multi-byte tags, indefinite
// length and non-minimal length encodings are rejected.
Gs2Error readTlv(std::string_view data, DerTlv& tlv);

// Views into the content octets of a previously read TLV.
std::string_view tlvContent(std::string_view data, const DerTlv& tlv) noexcept;

}  // namespace gs2

#endif  // GS2_DER_HPP
