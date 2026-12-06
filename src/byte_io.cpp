#include "ptp_security/byte_io.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>

namespace ptpsec {

std::string toHex(const std::uint8_t* data, std::size_t length) {
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < length; ++i) {
        output << std::setw(2) << static_cast<unsigned>(data[i]);
    }
    return output.str();
}

std::string toHex(const ByteVector& value) {
    return toHex(value.data(), value.size());
}

ByteVector fromHex(std::string_view text) {
    ByteVector result;
    result.reserve(text.size() / 2);

    auto nibble = [](char character) -> int {
        if (character >= '0' && character <= '9') return character - '0';
        if (character >= 'a' && character <= 'f') return character - 'a' + 10;
        if (character >= 'A' && character <= 'F') return character - 'A' + 10;
        return -1;
    };

    for (std::size_t i = 0; i + 1 < text.size(); i += 2) {
        const int high = nibble(text[i]);
        const int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

bool constantTimeEquals(const std::uint8_t* left, const std::uint8_t* right,
                        std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool constantTimeEquals(const ByteVector& left, const ByteVector& right) {
    if (left.size() != right.size()) {
        return false;
    }
    return constantTimeEquals(left.data(), right.data(), left.size());
}

} // namespace ptpsec
