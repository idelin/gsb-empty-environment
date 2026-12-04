#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dwarf_line/error.hpp"

namespace dwarf_line {

struct Uleb128Value {
    std::uint64_t value = 0;
    std::size_t encoded_length = 0;
};

struct Sleb128Value {
    std::int64_t value = 0;
    std::size_t encoded_length = 0;
};

inline Uleb128Value decode_uleb128(const std::uint8_t* data, std::size_t size,
                                   std::size_t offset = 0) {
    if (data == nullptr) {
        throw DwarfLineError("ULEB128 decode received a null data pointer");
    }
    if (offset > size) {
        throw DwarfLineError("ULEB128 decode offset is outside the input");
    }

    std::uint64_t value = 0;
    const std::size_t initial_offset = offset;

    for (unsigned byte_index = 0; byte_index < 10U; ++byte_index) {
        if (offset >= size) {
            throw DwarfLineError("truncated ULEB128 value");
        }

        const std::uint8_t byte = data[offset++];
        const std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7FU);
        const unsigned shift = byte_index * 7U;

        if (byte_index == 9U) {
            if ((byte & 0x80U) != 0) {
                throw DwarfLineError("ULEB128 value exceeds 64 bits");
            }
            if (payload > 1U) {
                throw DwarfLineError("ULEB128 value overflows uint64_t");
            }
            value |= (payload & 1U) << 63;
        } else {
            value |= payload << shift;
        }

        if ((byte & 0x80U) == 0) {
            return Uleb128Value{value, offset - initial_offset};
        }
    }

    throw DwarfLineError("ULEB128 value is longer than ten bytes");
}

inline Sleb128Value decode_sleb128(const std::uint8_t* data, std::size_t size,
                                   std::size_t offset = 0) {
    if (data == nullptr) {
        throw DwarfLineError("SLEB128 decode received a null data pointer");
    }
    if (offset > size) {
        throw DwarfLineError("SLEB128 decode offset is outside the input");
    }

    std::uint64_t bits = 0;
    const std::size_t initial_offset = offset;

    for (unsigned byte_index = 0; byte_index < 10U; ++byte_index) {
        if (offset >= size) {
            throw DwarfLineError("truncated SLEB128 value");
        }

        const std::uint8_t byte = data[offset++];
        const std::uint64_t payload = static_cast<std::uint64_t>(byte & 0x7FU);
        const unsigned shift = byte_index * 7U;

        if (byte_index == 9U) {
            if ((byte & 0x80U) != 0) {
                throw DwarfLineError("SLEB128 value is longer than ten bytes");
            }
            if (payload != 0x00U && payload != 0x7FU) {
                throw DwarfLineError("SLEB128 value overflows int64_t");
            }
            bits |= (payload & 1U) << 63;
        } else {
            bits |= payload << shift;
        }

        if ((byte & 0x80U) == 0) {
            if (byte_index < 9U && (payload & 0x40U) != 0) {
                const unsigned sign_extension_shift = shift + 7U;
                bits |= (~std::uint64_t{0}) << sign_extension_shift;
            }

            std::int64_t value = 0;
            std::memcpy(&value, &bits, sizeof(value));
            return Sleb128Value{value, offset - initial_offset};
        }
    }

    throw DwarfLineError("SLEB128 value is longer than ten bytes");
}

inline std::size_t encode_uleb128(std::uint64_t value, std::uint8_t* output,
                                  std::size_t capacity) {
    if (output == nullptr && capacity != 0) {
        throw DwarfLineError("ULEB128 encode received a null output pointer");
    }

    std::size_t length = 0;
    do {
        if (length >= capacity) {
            throw DwarfLineError("ULEB128 output buffer is too small");
        }

        std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7FU);
        value >>= 7;
        if (value != 0) {
            byte = static_cast<std::uint8_t>(byte | 0x80U);
        }
        output[length++] = byte;
    } while (value != 0);

    return length;
}

inline std::size_t encode_sleb128(std::int64_t value, std::uint8_t* output,
                                   std::size_t capacity) {
    if (output == nullptr && capacity != 0) {
        throw DwarfLineError("SLEB128 encode received a null output pointer");
    }

    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    std::size_t length = 0;

    while (true) {
        if (length >= capacity) {
            throw DwarfLineError("SLEB128 output buffer is too small");
        }

        const std::uint8_t payload = static_cast<std::uint8_t>(bits & 0x7FU);
        std::uint64_t shifted = bits >> 7;
        if ((bits & (std::uint64_t{1} << 63)) != 0) {
            shifted |= (~std::uint64_t{0}) << 57;
        }

        const bool sign_bit = (payload & 0x40U) != 0;
        const bool finished_positive = !sign_bit && shifted == 0;
        const bool finished_negative = sign_bit && shifted == ~std::uint64_t{0};
        const bool finished = finished_positive || finished_negative;

        std::uint8_t byte = payload;
        if (!finished) {
            byte = static_cast<std::uint8_t>(byte | 0x80U);
        }
        output[length++] = byte;

        bits = shifted;
        if (finished) {
            break;
        }
    }

    return length;
}

inline std::vector<std::uint8_t> encode_uleb128(std::uint64_t value) {
    std::array<std::uint8_t, 16> buffer{};
    const std::size_t length = encode_uleb128(value, buffer.data(), buffer.size());
    return std::vector<std::uint8_t>(buffer.begin(), buffer.begin() + length);
}

inline std::vector<std::uint8_t> encode_sleb128(std::int64_t value) {
    std::array<std::uint8_t, 16> buffer{};
    const std::size_t length = encode_sleb128(value, buffer.data(), buffer.size());
    return std::vector<std::uint8_t>(buffer.begin(), buffer.begin() + length);
}

}  // namespace dwarf_line
