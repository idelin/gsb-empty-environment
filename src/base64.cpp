#include "u2f/base64.hpp"

namespace u2f {

namespace {

constexpr char kEncodeTable[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int decode_value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '-') {
        return 62;
    }
    if (c == '_') {
        return 63;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

} // namespace

std::string base64url_encode(Bytes input) {
    std::string encoded;
    const std::size_t length = input.size();
    encoded.reserve(((length + 2u) / 3u) * 4u);

    const uint8_t* data = input.data();
    std::size_t i = 0;
    while (i + 3 <= length) {
        const uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                                (static_cast<uint32_t>(data[i + 1]) << 8) |
                                static_cast<uint32_t>(data[i + 2]);
        encoded.push_back(kEncodeTable[(triple >> 18) & 0x3Fu]);
        encoded.push_back(kEncodeTable[(triple >> 12) & 0x3Fu]);
        encoded.push_back(kEncodeTable[(triple >> 6) & 0x3Fu]);
        encoded.push_back(kEncodeTable[triple & 0x3Fu]);
        i += 3;
    }

    const std::size_t remaining = length - i;
    if (remaining == 1) {
        const uint32_t value = static_cast<uint32_t>(data[i]) << 16;
        encoded.push_back(kEncodeTable[(value >> 18) & 0x3Fu]);
        encoded.push_back(kEncodeTable[(value >> 12) & 0x3Fu]);
    } else if (remaining == 2) {
        const uint32_t value = (static_cast<uint32_t>(data[i]) << 16) |
                               (static_cast<uint32_t>(data[i + 1]) << 8);
        encoded.push_back(kEncodeTable[(value >> 18) & 0x3Fu]);
        encoded.push_back(kEncodeTable[(value >> 12) & 0x3Fu]);
        encoded.push_back(kEncodeTable[(value >> 6) & 0x3Fu]);
    }
    return encoded;
}

bool base64url_decode(std::string_view input, std::vector<uint8_t>& output) {
    output.clear();

    std::string_view text = input;
    std::size_t padding = 0;
    while (!text.empty() && text.back() == '=') {
        ++padding;
        text.remove_suffix(1);
    }
    if (padding > 2) {
        return false;
    }

    std::uint32_t accumulator = 0;
    int bits = 0;
    for (char c : text) {
        const int value = decode_value(c);
        if (value < 0) {
            return false;
        }
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            output.push_back(static_cast<uint8_t>((accumulator >> bits) & 0xFFu));
            accumulator &= (1u << bits) - 1u;
        }
    }

    const std::size_t remainder = text.size() % 4u;
    if (padding > 0) {
        const std::size_t expected_padding = (4u - remainder) % 4u;
        if (padding != expected_padding) {
            return false;
        }
    } else if (remainder == 1u) {
        // A base64 quantum stream can never have a data length congruent to 1 mod 4.
        return false;
    }
    // Reject non-canonical trailing bits in the final quantum.
    if (bits != 0 && (accumulator & ((1u << bits) - 1u)) != 0) {
        return false;
    }
    return true;
}

} // namespace u2f
