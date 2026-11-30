#include "dnssec/base32hex.hpp"

#include <array>

namespace dnssec {
namespace {

constexpr char kAlphabet[] = "0123456789abcdefghijklmnopqrstuv";

// Returns the 5-bit value of a Base32Hex character, or -1 if it is invalid.
int decode_char(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'v') {
        return (ch - 'a') + 10;
    }
    if (ch >= 'A' && ch <= 'V') {
        return (ch - 'A') + 10;
    }
    return -1;
}

}  // namespace

Result<std::string> base32_hex_encode(const std::uint8_t* data,
                                      std::size_t length) {
    if (data == nullptr && length > 0) {
        return Result<std::string>::failure(ErrorCode::kEmptyInput);
    }

    std::string output;
    if (length == 0) {
        return Result<std::string>::success(std::string());
    }
    output.reserve(((length * 8) + 4) / 5);

    unsigned int accumulator = 0;
    unsigned int bits = 0;
    for (std::size_t i = 0; i < length; ++i) {
        accumulator = (accumulator << 8U) | static_cast<unsigned int>(data[i]);
        bits += 8U;
        while (bits >= 5U) {
            bits -= 5U;
            const unsigned int index = (accumulator >> bits) & 0x1FU;
            output.push_back(kAlphabet[index]);
        }
    }

    // Encode the final partial 5-bit group, padded on the right with zeros.
    if (bits > 0U) {
        const unsigned int index = (accumulator << (5U - bits)) & 0x1FU;
        output.push_back(kAlphabet[index]);
    }

    return Result<std::string>::success(std::move(output));
}

Result<std::string> base32_hex_encode(const std::vector<std::uint8_t>& data) {
    return base32_hex_encode(data.data(), data.size());
}

Result<std::vector<std::uint8_t>> base32_hex_decode(const std::string& encoded) {
    std::vector<std::uint8_t> output;
    output.reserve((encoded.size() * 5U) / 8U);

    unsigned int accumulator = 0;
    unsigned int bits = 0;
    for (char ch : encoded) {
        if (ch == '=') {
            continue;  // Padding is tolerated but not required.
        }
        const int value = decode_char(ch);
        if (value < 0) {
            return Result<std::vector<std::uint8_t>>::failure(
                ErrorCode::kInvalidBase32Hex);
        }
        accumulator = (accumulator << 5U) | static_cast<unsigned int>(value);
        bits += 5U;
        if (bits >= 8U) {
            bits -= 8U;
            output.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xFFU));
        }
    }

    // Any residual bits must be padding zeros; otherwise the input carried
    // extra information and is malformed.
    if (bits > 0U && (accumulator & ((1U << bits) - 1U)) != 0U) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::kInvalidBase32Hex);
    }

    return Result<std::vector<std::uint8_t>>::success(std::move(output));
}

}  // namespace dnssec
