#include "internal.hpp"

#include <array>

namespace msixaudit {
namespace detail {

namespace {

class BitReader {
public:
    explicit BitReader(ByteView input) : input_(input) {}

    bool read_bits(unsigned count, std::uint32_t& value) {
        if (count > 24U) {
            return false;
        }
        while (bit_count_ < count) {
            if (byte_position_ >= input_.size) {
                return false;
            }
            buffer_ |= static_cast<std::uint64_t>(input_.data[byte_position_])
                       << bit_count_;
            ++byte_position_;
            bit_count_ += 8U;
        }
        const std::uint64_t mask =
            count == 0U ? 0U : ((static_cast<std::uint64_t>(1U) << count) - 1U);
        value = static_cast<std::uint32_t>(buffer_ & mask);
        buffer_ >>= count;
        bit_count_ -= count;
        return true;
    }

    bool align_to_byte() {
        const unsigned drop = bit_count_ % 8U;
        buffer_ >>= drop;
        bit_count_ -= drop;
        return true;
    }

    // Number of bytes wholly consumed. Prefetched bytes still in the bit
    // buffer are not counted as consumed.
    std::size_t consumed_bytes() const {
        return byte_position_ - static_cast<std::size_t>(bit_count_ / 8U);
    }

private:
    ByteView input_;
    std::size_t byte_position_ = 0;
    std::uint64_t buffer_ = 0;
    unsigned bit_count_ = 0;
};

struct HuffmanTable {
    std::array<unsigned, 16> counts{};
    std::vector<std::uint16_t> symbols;
    bool valid = false;
};

bool build_huffman(const std::vector<unsigned>& lengths, HuffmanTable& table,
                   unsigned max_bits) {
    table.counts.fill(0U);
    table.symbols.assign(lengths.size(), 0U);
    for (unsigned length : lengths) {
        if (length > max_bits) {
            return false;
        }
        if (length != 0U) {
            ++table.counts[length];
        }
    }

    std::uint32_t left = 1;
    for (unsigned bits = 1; bits <= max_bits; ++bits) {
        left = (left << 1U) - table.counts[bits];
        if (static_cast<std::int32_t>(left) < 0) {
            return false;
        }
    }

    std::array<unsigned, 16> offsets{};
    for (unsigned bits = 1; bits < max_bits; ++bits) {
        offsets[bits + 1U] = offsets[bits] + table.counts[bits];
    }
    for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
        const unsigned length = lengths[symbol];
        if (length != 0U) {
            table.symbols[offsets[length]++] = static_cast<std::uint16_t>(symbol);
        }
    }
    table.valid = true;
    return true;
}

bool decode_symbol(BitReader& reader, const HuffmanTable& table,
                   unsigned max_bits, std::uint32_t& symbol) {
    if (!table.valid) {
        return false;
    }
    std::uint32_t code = 0;
    std::uint32_t first = 0;
    std::uint32_t index = 0;
    for (unsigned length = 1; length <= max_bits; ++length) {
        std::uint32_t bit = 0;
        if (!reader.read_bits(1U, bit)) {
            return false;
        }
        code = (code << 1U) | bit;
        const std::uint32_t count = table.counts[length];
        if (code >= first && code - first < count) {
            const std::uint32_t position = index + (code - first);
            if (position >= table.symbols.size()) {
                return false;
            }
            symbol = table.symbols[position];
            return true;
        }
        index += count;
        first = (first + count) << 1U;
    }
    return false;
}

constexpr std::array<unsigned, 29> kLengthBase = {
    3U,   4U,   5U,   6U,   7U,   8U,   9U,   10U,  11U,  13U,
    15U,  17U,  19U,  23U,  27U,  31U,  35U,  43U,  51U,  59U,
    67U,  83U,  99U,  115U, 131U, 163U, 195U, 227U, 258U,
};

constexpr std::array<unsigned, 29> kLengthExtra = {
    0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 1U, 1U, 1U, 2U, 2U, 2U,
    2U, 3U, 3U, 3U, 3U, 4U, 4U, 4U, 4U, 5U, 5U, 5U, 5U, 0U,
};

constexpr std::array<unsigned, 30> kDistanceBase = {
    1U,     2U,     3U,     4U,     5U,     7U,     9U,     13U,
    17U,    25U,    33U,    49U,    65U,    97U,    129U,   193U,
    257U,   385U,   513U,   769U,   1025U,  1537U,  2049U,  3073U,
    4097U,  6145U,  8193U,  12289U, 16385U, 24577U,
};

constexpr std::array<unsigned, 30> kDistanceExtra = {
    0U, 0U, 0U, 0U, 1U, 1U, 2U, 2U, 3U, 3U, 4U, 4U, 5U, 5U, 6U,
    6U, 7U, 7U, 8U, 8U, 9U, 9U, 10U, 10U, 11U, 11U, 12U, 12U, 13U, 13U,
};

bool ensure_capacity(std::vector<std::uint8_t>& output, std::size_t extra,
                     std::size_t max_output, std::string& error) {
    std::size_t next = 0;
    if (!checked_add(output.size(), extra, next)) {
        error = "inflate output size overflow";
        return false;
    }
    if (next > max_output) {
        error = "inflate output exceeds configured limit";
        return false;
    }
    return true;
}

bool decode_dynamic_tables(BitReader& reader, HuffmanTable& literal,
                           HuffmanTable& distance, std::string& error) {
    std::uint32_t hlit = 0;
    std::uint32_t hdist = 0;
    std::uint32_t hclen = 0;
    if (!reader.read_bits(5U, hlit) || !reader.read_bits(5U, hdist) ||
        !reader.read_bits(4U, hclen)) {
        error = "truncated dynamic Huffman header";
        return false;
    }
    const unsigned literal_count = static_cast<unsigned>(hlit) + 257U;
    const unsigned distance_count = static_cast<unsigned>(hdist) + 1U;
    const unsigned code_length_count = static_cast<unsigned>(hclen) + 4U;
    if (literal_count > 286U || distance_count > 32U) {
        error = "invalid dynamic Huffman alphabet size";
        return false;
    }

    static constexpr std::array<unsigned, 19> kCodeLengthOrder = {
        16U, 17U, 18U, 0U, 8U, 7U, 9U, 6U, 10U, 5U,
        11U, 4U, 12U, 3U, 13U, 2U, 14U, 1U, 15U,
    };
    std::vector<unsigned> code_length_lengths(19U, 0U);
    for (unsigned index = 0; index < code_length_count; ++index) {
        std::uint32_t value = 0;
        if (!reader.read_bits(3U, value)) {
            error = "truncated code length alphabet";
            return false;
        }
        code_length_lengths[kCodeLengthOrder[index]] = value;
    }

    HuffmanTable code_length_table;
    if (!build_huffman(code_length_lengths, code_length_table, 7U)) {
        error = "invalid code length Huffman tree";
        return false;
    }

    std::vector<unsigned> lengths;
    lengths.reserve(literal_count + distance_count);
    while (lengths.size() < literal_count + distance_count) {
        std::uint32_t symbol = 0;
        if (!decode_symbol(reader, code_length_table, 7U, symbol)) {
            error = "invalid code length symbol";
            return false;
        }
        if (symbol <= 15U) {
            lengths.push_back(symbol);
            continue;
        }
        if (symbol == 16U) {
            if (lengths.empty()) {
                error = "repeat code without preceding length";
                return false;
            }
            std::uint32_t repeat = 0;
            if (!reader.read_bits(2U, repeat)) {
                error = "truncated repeat code";
                return false;
            }
            const unsigned count = 3U + repeat;
            const unsigned value = lengths.back();
            for (unsigned index = 0; index < count; ++index) {
                lengths.push_back(value);
            }
        } else if (symbol == 17U) {
            std::uint32_t repeat = 0;
            if (!reader.read_bits(3U, repeat)) {
                error = "truncated zero repeat code";
                return false;
            }
            const unsigned count = 3U + repeat;
            for (unsigned index = 0; index < count; ++index) {
                lengths.push_back(0U);
            }
        } else if (symbol == 18U) {
            std::uint32_t repeat = 0;
            if (!reader.read_bits(7U, repeat)) {
                error = "truncated long zero repeat code";
                return false;
            }
            const unsigned count = 11U + repeat;
            for (unsigned index = 0; index < count; ++index) {
                lengths.push_back(0U);
            }
        } else {
            error = "invalid code length symbol";
            return false;
        }
        if (lengths.size() > literal_count + distance_count) {
            error = "code length repeat exceeds alphabet";
            return false;
        }
    }

    std::vector<unsigned> literal_lengths(lengths.begin(),
                                          lengths.begin() + literal_count);
    std::vector<unsigned> distance_lengths(lengths.begin() + literal_count,
                                           lengths.end());
    if (!build_huffman(literal_lengths, literal, 15U)) {
        error = "invalid literal/length Huffman tree";
        return false;
    }
    if (!build_huffman(distance_lengths, distance, 15U)) {
        error = "invalid distance Huffman tree";
        return false;
    }
    return true;
}

bool decode_compressed_block(BitReader& reader, const HuffmanTable& literal,
                             const HuffmanTable& distance,
                             std::vector<std::uint8_t>& output,
                             std::size_t max_output, std::string& error) {
    for (;;) {
        std::uint32_t symbol = 0;
        if (!decode_symbol(reader, literal, 15U, symbol)) {
            error = "invalid literal/length symbol";
            return false;
        }
        if (symbol < 256U) {
            if (!ensure_capacity(output, 1U, max_output, error)) {
                return false;
            }
            output.push_back(static_cast<std::uint8_t>(symbol));
            continue;
        }
        if (symbol == 256U) {
            return true;
        }
        if (symbol < 257U || symbol > 285U) {
            error = "reserved length symbol";
            return false;
        }
        const std::size_t length_index = static_cast<std::size_t>(symbol - 257U);
        std::uint32_t extra = 0;
        if (kLengthExtra[length_index] != 0U &&
            !reader.read_bits(kLengthExtra[length_index], extra)) {
            error = "truncated length extra bits";
            return false;
        }
        const std::size_t length =
            static_cast<std::size_t>(kLengthBase[length_index] + extra);

        std::uint32_t distance_symbol = 0;
        if (!decode_symbol(reader, distance, 15U, distance_symbol)) {
            error = "invalid distance symbol";
            return false;
        }
        if (distance_symbol >= 30U) {
            error = "reserved distance symbol";
            return false;
        }
        std::uint32_t distance_extra = 0;
        if (kDistanceExtra[distance_symbol] != 0U &&
            !reader.read_bits(kDistanceExtra[distance_symbol], distance_extra)) {
            error = "truncated distance extra bits";
            return false;
        }
        const std::size_t distance_value =
            static_cast<std::size_t>(kDistanceBase[distance_symbol] + distance_extra);
        if (distance_value == 0U || distance_value > output.size()) {
            error = "distance exceeds produced output";
            return false;
        }
        if (!ensure_capacity(output, length, max_output, error)) {
            return false;
        }
        for (std::size_t index = 0; index < length; ++index) {
            output.push_back(output[output.size() - distance_value]);
        }
    }
}

}  // namespace

bool inflate_raw_checked(ByteView compressed, std::size_t max_output,
                         std::vector<std::uint8_t>& output, std::string& error) {
    output.clear();
    error.clear();
    BitReader reader(compressed);
    bool final_block = false;

    while (!final_block) {
        std::uint32_t final = 0;
        std::uint32_t type = 0;
        if (!reader.read_bits(1U, final) || !reader.read_bits(2U, type)) {
            error = "truncated deflate block header";
            return false;
        }
        final_block = final != 0U;

        if (type == 0U) {
            reader.align_to_byte();
            std::uint32_t length = 0;
            std::uint32_t complement = 0;
            if (!reader.read_bits(16U, length) || !reader.read_bits(16U, complement)) {
                error = "truncated stored block header";
                return false;
            }
            if ((length ^ 0xFFFFU) != complement) {
                error = "stored block length check failed";
                return false;
            }
            if (!ensure_capacity(output, length, max_output, error)) {
                return false;
            }
            for (std::uint32_t index = 0; index < length; ++index) {
                std::uint32_t value = 0;
                if (!reader.read_bits(8U, value)) {
                    error = "truncated stored block payload";
                    return false;
                }
                output.push_back(static_cast<std::uint8_t>(value));
            }
        } else if (type == 1U) {
            std::vector<unsigned> literal_lengths(288U, 0U);
            for (std::size_t index = 0; index <= 143U; ++index) {
                literal_lengths[index] = 8U;
            }
            for (std::size_t index = 144U; index <= 255U; ++index) {
                literal_lengths[index] = 9U;
            }
            for (std::size_t index = 256U; index <= 279U; ++index) {
                literal_lengths[index] = 7U;
            }
            for (std::size_t index = 280U; index <= 287U; ++index) {
                literal_lengths[index] = 8U;
            }
            std::vector<unsigned> distance_lengths(32U, 5U);
            HuffmanTable literal;
            HuffmanTable distance;
            if (!build_huffman(literal_lengths, literal, 15U) ||
                !build_huffman(distance_lengths, distance, 15U)) {
                error = "failed to construct fixed Huffman trees";
                return false;
            }
            if (!decode_compressed_block(reader, literal, distance, output, max_output,
                                         error)) {
                return false;
            }
        } else if (type == 2U) {
            HuffmanTable literal;
            HuffmanTable distance;
            if (!decode_dynamic_tables(reader, literal, distance, error)) {
                return false;
            }
            if (!decode_compressed_block(reader, literal, distance, output, max_output,
                                         error)) {
                return false;
            }
        } else {
            error = "reserved deflate block type";
            return false;
        }
    }

    reader.align_to_byte();
    if (reader.consumed_bytes() != compressed.size) {
        error = "trailing bytes after final deflate block";
        return false;
    }
    return true;
}

}  // namespace detail

std::vector<std::uint8_t> inflate_raw(ByteView compressed, std::size_t max_output) {
    std::vector<std::uint8_t> output;
    std::string error;
    if (!detail::inflate_raw_checked(compressed, max_output, output, error)) {
        return {};
    }
    return output;
}

}  // namespace msixaudit
