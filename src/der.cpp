#include "gs2/der.hpp"

namespace gs2 {

Gs2Error readTlv(std::string_view data, DerTlv& tlv) {
    if (data.size() < 2) {
        return Gs2Error::Truncated;
    }

    const std::uint8_t tag = static_cast<std::uint8_t>(data[0]);
    if ((tag & 0x1F) == 0x1F) {
        return Gs2Error::InvalidDer;  // high-tag-number form unsupported
    }

    std::size_t pos = 1;
    const std::uint8_t firstLength = static_cast<std::uint8_t>(data[pos++]);
    std::size_t contentLength = 0;
    std::size_t lengthOctets = 1;

    if (firstLength == 0x80) {
        return Gs2Error::InvalidDer;  // indefinite length forbidden in DER
    }
    if ((firstLength & 0x80) == 0) {
        contentLength = firstLength;
    } else {
        const unsigned count = firstLength & 0x7F;
        if (count == 0 || count > sizeof(std::size_t)) {
            return Gs2Error::InvalidDer;
        }
        lengthOctets = 1 + count;
        if (data.size() < pos + count) {
            return Gs2Error::Truncated;
        }
        std::size_t value = 0;
        for (unsigned i = 0; i < count; ++i) {
            value = (value << 8) |
                    static_cast<std::uint8_t>(data[pos + i]);
        }
        // Non-minimal long form: the same length fits in fewer octets.
        if (value < 0x80) {
            return Gs2Error::InvalidDer;
        }
        contentLength = value;
        pos += count;
    }

    const std::size_t headerLength = lengthOctets + 1;
    if (data.size() - headerLength < contentLength) {
        return Gs2Error::Truncated;
    }

    tlv.tag = tag;
    tlv.headerLength = headerLength;
    tlv.contentLength = contentLength;
    tlv.totalLength = headerLength + contentLength;
    return Gs2Error::Ok;
}

std::string_view tlvContent(std::string_view data,
                            const DerTlv& tlv) noexcept {
    return data.substr(tlv.headerLength, tlv.contentLength);
}

}  // namespace gs2
