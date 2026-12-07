#include "uwb_sts/codec.h"

#include <array>

namespace uwb_sts {

void beStore16(std::uint8_t* out, std::uint16_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void beStore32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    out[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

void beStore64(std::uint8_t* out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFFu);
    }
}

std::uint16_t beLoad16(const std::uint8_t* in) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[0]) << 8) |
                                      static_cast<std::uint16_t>(in[1]));
}

std::uint32_t beLoad32(const std::uint8_t* in) {
    return (static_cast<std::uint32_t>(in[0]) << 24) |
           (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) |
           static_cast<std::uint32_t>(in[3]);
}

std::uint64_t beLoad64(const std::uint8_t* in) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | static_cast<std::uint64_t>(in[i]);
    }
    return value;
}

std::string hexEncode(const std::uint8_t* data, std::size_t length) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t i = 0; i < length; ++i) {
        result[i * 2] = kDigits[(data[i] >> 4) & 0x0Fu];
        result[i * 2 + 1] = kDigits[data[i] & 0x0Fu];
    }
    return result;
}

std::string hexEncode(const std::vector<std::uint8_t>& data) {
    return hexEncode(data.data(), data.size());
}

namespace {

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

std::optional<std::vector<std::uint8_t>> hexDecode(std::string_view text) {
    if ((text.size() % 2) != 0) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = hexNibble(text[i]);
        const int low = hexNibble(text[i + 1]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t length, std::uint64_t basis) {
    constexpr std::uint64_t kPrime = 0x100000001b3ULL;
    std::uint64_t hash = basis;
    for (std::size_t i = 0; i < length; ++i) {
        hash ^= static_cast<std::uint64_t>(data[i]);
        hash *= kPrime;
    }
    return hash;
}

} // namespace uwb_sts
