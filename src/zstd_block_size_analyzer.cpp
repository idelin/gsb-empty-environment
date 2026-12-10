#include "zstd_block_size_analyzer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace zstd_stream::detail {
namespace {

using Entry = CompressedBlockSizeAnalyzer::Entry;

constexpr std::uint32_t kBlockSizeLimit = 128u * 1024u;

constexpr std::array<Entry, 64> kPredefinedLiteral = {{
    {0, 0, 4, 0},       {0, 0, 4, 16},      {1, 0, 5, 32},     {3, 0, 5, 0},
    {4, 0, 5, 0},       {6, 0, 5, 0},       {7, 0, 5, 0},      {9, 0, 5, 0},
    {10, 0, 5, 0},      {12, 0, 5, 0},      {14, 0, 6, 0},     {16, 1, 5, 0},
    {20, 1, 5, 0},      {22, 1, 5, 0},      {28, 2, 5, 0},     {32, 3, 5, 0},
    {48, 4, 5, 0},      {64, 6, 5, 32},     {128, 7, 5, 0},    {256, 8, 6, 0},
    {1024, 10, 6, 0},   {4096, 12, 6, 0},   {0, 0, 4, 32},     {1, 0, 4, 0},
    {2, 0, 5, 0},       {4, 0, 5, 32},      {5, 0, 5, 0},      {7, 0, 5, 32},
    {8, 0, 5, 0},       {10, 0, 5, 32},     {11, 0, 5, 0},     {13, 0, 6, 0},
    {16, 1, 5, 32},     {18, 1, 5, 0},      {22, 1, 5, 32},    {24, 2, 5, 0},
    {32, 3, 5, 32},     {40, 3, 5, 0},      {64, 6, 4, 0},     {64, 6, 4, 16},
    {128, 7, 5, 32},    {512, 9, 6, 0},     {2048, 11, 6, 0},  {0, 0, 4, 48},
    {1, 0, 4, 16},      {2, 0, 5, 32},      {3, 0, 5, 32},     {5, 0, 5, 32},
    {6, 0, 5, 32},      {8, 0, 5, 32},      {9, 0, 5, 32},     {11, 0, 5, 32},
    {12, 0, 5, 32},     {15, 0, 6, 0},      {18, 1, 5, 32},    {20, 1, 5, 32},
    {24, 2, 5, 32},     {28, 2, 5, 32},     {40, 3, 5, 32},    {48, 4, 5, 32},
    {65536, 16, 6, 0},  {32768, 15, 6, 0},   {16384, 14, 6, 0}, {8192, 13, 6, 0},
}};

constexpr std::array<Entry, 32> kPredefinedOffset = {{
    {1, 0, 5, 0},         {61, 6, 4, 0},       {509, 9, 5, 0},
    {32765, 15, 5, 0},    {2097149, 21, 5, 0}, {5, 3, 5, 0},
    {125, 7, 4, 0},       {4093, 12, 5, 0},    {262141, 18, 5, 0},
    {8388605, 23, 5, 0},  {29, 5, 5, 0},       {253, 8, 4, 0},
    {16381, 14, 5, 0},    {1048573, 20, 5, 0}, {1, 2, 5, 0},
    {125, 7, 4, 16},      {2045, 11, 5, 0},    {131069, 17, 5, 0},
    {4194301, 22, 5, 0},  {13, 4, 5, 0},       {253, 8, 4, 16},
    {8189, 13, 5, 0},     {524285, 19, 5, 0},  {2, 1, 5, 0},
    {61, 6, 4, 16},       {1021, 10, 5, 0},    {65533, 16, 5, 0},
    {268435453, 28, 5, 0}, {134217725, 27, 5, 0}, {67108861, 26, 5, 0},
    {33554429, 25, 5, 0}, {16777213, 24, 5, 0},
}};

constexpr std::array<Entry, 64> kPredefinedMatch = {{
    {3, 0, 6, 0},      {4, 0, 4, 0},      {5, 0, 5, 32},     {6, 0, 5, 0},
    {8, 0, 5, 0},      {9, 0, 5, 0},      {11, 0, 5, 0},     {13, 0, 6, 0},
    {16, 0, 6, 0},     {19, 0, 6, 0},     {22, 0, 6, 0},     {25, 0, 6, 0},
    {28, 0, 6, 0},     {31, 0, 6, 0},     {34, 0, 6, 0},     {37, 1, 6, 0},
    {41, 1, 6, 0},     {47, 2, 6, 0},     {59, 3, 6, 0},     {83, 4, 6, 0},
    {131, 7, 6, 0},    {515, 9, 6, 0},    {4, 0, 4, 16},     {5, 0, 4, 0},
    {6, 0, 5, 32},     {7, 0, 5, 0},      {9, 0, 5, 32},     {10, 0, 5, 0},
    {12, 0, 6, 0},     {15, 0, 6, 0},     {18, 0, 6, 0},     {21, 0, 6, 0},
    {24, 0, 6, 0},     {27, 0, 6, 0},     {30, 0, 6, 0},     {33, 0, 6, 0},
    {35, 1, 6, 0},     {39, 1, 6, 0},     {43, 2, 6, 0},     {51, 3, 6, 0},
    {67, 4, 6, 0},     {99, 5, 6, 0},     {259, 8, 6, 0},    {4, 0, 4, 32},
    {4, 0, 4, 48},     {5, 0, 4, 16},     {7, 0, 5, 32},     {8, 0, 5, 32},
    {10, 0, 5, 32},    {11, 0, 5, 32},    {14, 0, 6, 0},     {17, 0, 6, 0},
    {20, 0, 6, 0},     {23, 0, 6, 0},     {26, 0, 6, 0},     {29, 0, 6, 0},
    {32, 0, 6, 0},     {65539, 16, 6, 0}, {32771, 15, 6, 0}, {16387, 14, 6, 0},
    {8195, 13, 6, 0},  {4099, 12, 6, 0},  {2051, 11, 6, 0},  {1027, 10, 6, 0},
}};

constexpr std::array<std::uint32_t, 20> kLiteralLengthBase = {
    16 | (1u << 24),   18 | (1u << 24),   20 | (1u << 24),
    22 | (1u << 24),   24 | (2u << 24),   28 | (2u << 24),
    32 | (3u << 24),   40 | (3u << 24),   48 | (4u << 24),
    64 | (6u << 24),   128 | (7u << 24),  256 | (8u << 24),
    512 | (9u << 24),  1024 | (10u << 24), 2048 | (11u << 24),
    4096 | (12u << 24), 8192 | (13u << 24), 16384 | (14u << 24),
    32768 | (15u << 24), 65536 | (16u << 24),
};

constexpr std::array<std::uint32_t, 21> kMatchLengthBase = {
    35 | (1u << 24),   37 | (1u << 24),   39 | (1u << 24),
    41 | (1u << 24),   43 | (2u << 24),   47 | (2u << 24),
    51 | (3u << 24),   59 | (3u << 24),   67 | (4u << 24),
    83 | (4u << 24),   99 | (5u << 24),   131 | (7u << 24),
    259 | (8u << 24),  515 | (9u << 24),  1027 | (10u << 24),
    2051 | (11u << 24), 4099 | (12u << 24), 8195 | (13u << 24),
    16387 | (14u << 24), 32771 | (15u << 24), 65539 | (16u << 24),
};

struct KindInfo {
    std::uint8_t max_symbol;
    std::uint8_t max_bits;
    const Entry* predefined;
    std::uint16_t predefined_size;
};

constexpr KindInfo kKindInfo[3] = {
    {35, 9, kPredefinedLiteral.data(), 64},
    {31, 8, kPredefinedOffset.data(), 32},
    {52, 9, kPredefinedMatch.data(), 64},
};

std::uint8_t highest_bit16(std::uint16_t value) noexcept {
    std::uint8_t bit = 15;
    while ((value & (std::uint16_t{1} << bit)) == 0) {
        --bit;
    }
    return bit;
}

Entry make_baseline(std::uint8_t kind, std::uint8_t symbol,
                    std::uint8_t bits, std::uint16_t base) noexcept {
    Entry entry{0, 0, bits, base};
    switch (kind) {
    case 0:
        if (symbol < 16) {
            entry.baseline = symbol;
        } else {
            const std::uint32_t packed = kLiteralLengthBase[symbol - 16];
            entry.baseline = packed & 0xFFFFFFu;
            entry.basebits = static_cast<std::uint8_t>(packed >> 24);
        }
        break;
    case 1:
        entry.baseline = std::uint32_t{1} << symbol;
        if (symbol >= 2) {
            entry.baseline -= 3;
        }
        entry.basebits = symbol;
        break;
    default:
        if (symbol < 32) {
            entry.baseline = std::uint32_t{symbol} + 3;
        } else {
            const std::uint32_t packed = kMatchLengthBase[symbol - 32];
            entry.baseline = packed & 0xFFFFFFu;
            entry.basebits = static_cast<std::uint8_t>(packed >> 24);
        }
        break;
    }
    return entry;
}

class ForwardBitReader {
public:
    ForwardBitReader(std::span<const std::uint8_t> data, std::size_t off)
        : data_(data), off_(off) {}

    bool more_bits() noexcept {
        while (count_ < 16) {
            if (off_ >= data_.size()) {
                return false;
            }
            bits_ |= static_cast<std::uint32_t>(data_[off_]) << count_;
            ++off_;
            count_ += 8;
        }
        return true;
    }

    std::uint32_t value(std::uint8_t width) noexcept {
        const std::uint32_t mask =
            (width == 0) ? 0u : ((std::uint32_t{1} << width) - 1u);
        const std::uint32_t result = bits_ & mask;
        bits_ >>= width;
        count_ -= width;
        return result;
    }

    std::size_t backup() noexcept {
        while (count_ >= 8) {
            --off_;
            count_ -= 8;
        }
        return off_;
    }

    std::uint32_t bits_ = 0;
    std::uint32_t count_ = 0;

private:
    std::span<const std::uint8_t> data_;
    std::size_t off_;
};

class ReverseBitReader {
public:
    ReverseBitReader(std::span<const std::uint8_t> data, std::size_t off,
                     std::size_t start)
        : data_(data), off_(off), start_(start) {
        const std::uint8_t first = data[off];
        bits_ = first;
        std::uint8_t high = 7;
        while ((first & (std::uint8_t{1} << high)) == 0) {
            --high;
        }
        count_ = high;
    }

    std::optional<std::uint32_t> value(std::uint8_t width) noexcept {
        if (!fetch(width)) {
            return std::nullopt;
        }
        count_ -= width;
        const std::uint64_t mask =
            (width == 0) ? 0u : ((std::uint64_t{1} << width) - 1u);
        return static_cast<std::uint32_t>((bits_ >> count_) & mask);
    }

    std::uint32_t remaining() const noexcept {
        return static_cast<std::uint32_t>(count_);
    }

private:
    bool fetch(std::uint8_t width) noexcept {
        while (count_ < width) {
            if (off_ <= start_) {
                return false;
            }
            --off_;
            bits_ <<= 8;
            bits_ |= data_[off_];
            count_ += 8;
        }
        return true;
    }

    std::span<const std::uint8_t> data_;
    std::size_t off_;
    std::size_t start_;
    std::uint64_t bits_ = 0;
    std::uint32_t count_ = 0;
};

struct FseEntry {
    std::uint8_t symbol = 0;
    std::uint8_t bits = 0;
    std::uint16_t base = 0;
};

bool read_fse(std::span<const std::uint8_t> data, std::size_t off,
              std::uint8_t max_symbol, std::uint8_t max_bits,
              std::span<FseEntry> table, std::uint8_t& table_bits,
              std::size_t& new_off) {
    ForwardBitReader reader(data, off);
    if (!reader.more_bits()) {
        return false;
    }

    const std::uint8_t accuracy_log =
        static_cast<std::uint8_t>(reader.value(4) + 5u);
    if (accuracy_log > max_bits) {
        return false;
    }

    std::uint32_t remaining = (std::uint32_t{1} << accuracy_log) + 1u;
    std::uint32_t threshold = std::uint32_t{1} << accuracy_log;
    std::uint8_t bits_needed = static_cast<std::uint8_t>(accuracy_log + 1u);

    std::array<std::int16_t, 256> norm{};
    std::uint16_t symbol = 0;
    bool previous_zero = false;

    while (remaining > 1 && symbol <= max_symbol) {
        if (!reader.more_bits()) {
            return false;
        }
        if (previous_zero) {
            std::uint16_t zero_symbol = symbol;
            while ((reader.bits_ & 0xFFFu) == 0xFFFu) {
                zero_symbol = static_cast<std::uint16_t>(zero_symbol + 18u);
                reader.bits_ >>= 12;
                reader.count_ -= 12;
                if (!reader.more_bits()) {
                    return false;
                }
            }
            while ((reader.bits_ & 3u) == 3u) {
                zero_symbol = static_cast<std::uint16_t>(zero_symbol + 3u);
                reader.bits_ >>= 2;
                reader.count_ -= 2;
                if (!reader.more_bits()) {
                    return false;
                }
            }
            zero_symbol = static_cast<std::uint16_t>(
                zero_symbol + reader.value(2));
            if (zero_symbol > max_symbol) {
                return false;
            }
            while (symbol < zero_symbol) {
                norm[symbol++] = 0;
            }
            previous_zero = false;
            continue;
        }

        const std::uint32_t max_value =
            (2u * threshold - 1u) - remaining;
        std::int16_t count = 0;
        if ((reader.bits_ & (threshold - 1u)) < max_value) {
            count = static_cast<std::int16_t>(
                reader.bits_ & (threshold - 1u));
            reader.bits_ >>= bits_needed - 1u;
            reader.count_ -= bits_needed - 1u;
        } else {
            count = static_cast<std::int16_t>(
                reader.bits_ & (2u * threshold - 1u));
            if (static_cast<std::uint32_t>(count) >= threshold) {
                count = static_cast<std::int16_t>(
                    count - static_cast<std::int16_t>(max_value));
            }
            reader.bits_ >>= bits_needed;
            reader.count_ -= bits_needed;
        }
        --count;
        if (count >= 0) {
            remaining -= static_cast<std::uint32_t>(count);
        } else {
            --remaining;
        }
        norm[symbol++] = count;
        previous_zero = count == 0;
        while (remaining < threshold) {
            --bits_needed;
            threshold >>= 1;
        }
    }

    if (remaining != 1) {
        return false;
    }
    while (symbol <= max_symbol) {
        norm[symbol++] = 0;
    }
    new_off = reader.backup();

    const std::uint16_t table_size =
        static_cast<std::uint16_t>(std::uint16_t{1} << accuracy_log);
    std::uint16_t high_threshold =
        static_cast<std::uint16_t>(table_size - 1);
    std::array<std::uint16_t, 256> next{};
    for (std::uint16_t i = 0; i <= max_symbol; ++i) {
        if (norm[i] >= 0) {
            next[i] = static_cast<std::uint16_t>(norm[i]);
        } else {
            table[high_threshold].symbol = static_cast<std::uint8_t>(i);
            --high_threshold;
            next[i] = 1;
        }
    }

    const std::uint16_t step = static_cast<std::uint16_t>(
        (table_size >> 1) + (table_size >> 3) + 3);
    const std::uint16_t mask = static_cast<std::uint16_t>(table_size - 1);
    std::uint16_t pos = 0;
    for (std::uint16_t i = 0; i <= max_symbol; ++i) {
        for (std::int16_t j = 0; j < norm[i]; ++j) {
            table[pos].symbol = static_cast<std::uint8_t>(i);
            pos = static_cast<std::uint16_t>((pos + step) & mask);
            while (pos > high_threshold) {
                pos = static_cast<std::uint16_t>((pos + step) & mask);
            }
        }
    }
    if (pos != 0) {
        return false;
    }

    for (std::uint16_t i = 0; i < table_size; ++i) {
        const std::uint8_t sym = table[i].symbol;
        const std::uint16_t next_state = next[sym];
        if (next_state == 0) {
            return false;
        }
        ++next[sym];
        const std::uint8_t high_bit = highest_bit16(next_state);
        const std::uint8_t bits =
            static_cast<std::uint8_t>(accuracy_log - high_bit);
        table[i].bits = bits;
        table[i].base = static_cast<std::uint16_t>(
            (next_state << bits) - table_size);
    }

    table_bits = accuracy_log;
    return true;
}

std::optional<std::uint64_t> literal_regenerated_size(
    std::span<const std::uint8_t> data, std::size_t& off) {
    if (off >= data.size()) {
        return std::nullopt;
    }
    const std::uint8_t header = data[off];
    ++off;
    const std::uint8_t type = header & 3u;
    const std::uint8_t size_format = static_cast<std::uint8_t>((header >> 2) & 3u);
    std::uint32_t regenerated = 0;
    std::uint32_t compressed = 0;

    if (type == 0 || type == 1) {
        switch (size_format) {
        case 0:
        case 2:
            regenerated = header >> 3;
            break;
        case 1:
            if (off >= data.size()) {
                return std::nullopt;
            }
            regenerated = (static_cast<std::uint32_t>(header) >> 4) |
                          (static_cast<std::uint32_t>(data[off]) << 4);
            ++off;
            break;
        case 3:
            if (off + 1 >= data.size()) {
                return std::nullopt;
            }
            regenerated = (static_cast<std::uint32_t>(header) >> 4) |
                          (static_cast<std::uint32_t>(data[off]) << 4) |
                          (static_cast<std::uint32_t>(data[off + 1]) << 12);
            off += 2;
            break;
        }
        if (regenerated > kBlockSizeLimit) {
            return std::nullopt;
        }
        if (type == 0) {
            if (off + regenerated > data.size()) {
                return std::nullopt;
            }
            off += regenerated;
        } else {
            if (off >= data.size()) {
                return std::nullopt;
            }
            ++off;
        }
        return static_cast<std::uint64_t>(regenerated);
    }

    switch (size_format) {
    case 0:
    case 1:
        if (off + 1 >= data.size()) {
            return std::nullopt;
        }
        regenerated = (static_cast<std::uint32_t>(header) >> 4) |
                      ((static_cast<std::uint32_t>(data[off]) & 0x3Fu) << 4);
        compressed = (static_cast<std::uint32_t>(data[off]) >> 6) |
                     (static_cast<std::uint32_t>(data[off + 1]) << 2);
        off += 2;
        break;
    case 2:
        if (off + 2 >= data.size()) {
            return std::nullopt;
        }
        regenerated = (static_cast<std::uint32_t>(header) >> 4) |
                      (static_cast<std::uint32_t>(data[off]) << 4) |
                      ((static_cast<std::uint32_t>(data[off + 1]) & 3u) << 12);
        compressed = (static_cast<std::uint32_t>(data[off + 1]) >> 2) |
                     (static_cast<std::uint32_t>(data[off + 2]) << 6);
        off += 3;
        break;
    case 3:
        if (off + 3 >= data.size()) {
            return std::nullopt;
        }
        regenerated = (static_cast<std::uint32_t>(header) >> 4) |
                      (static_cast<std::uint32_t>(data[off]) << 4) |
                      ((static_cast<std::uint32_t>(data[off + 1]) & 0x3Fu) << 12);
        compressed = (static_cast<std::uint32_t>(data[off + 1]) >> 6) |
                     (static_cast<std::uint32_t>(data[off + 2]) << 2) |
                     (static_cast<std::uint32_t>(data[off + 3]) << 10);
        off += 4;
        break;
    }
    if (regenerated > kBlockSizeLimit) {
        return std::nullopt;
    }
    if (compressed > data.size() - off ||
        off + compressed > data.size()) {
        return std::nullopt;
    }
    off += compressed;
    return static_cast<std::uint64_t>(regenerated);
}

} // namespace

void CompressedBlockSizeAnalyzer::reset() noexcept {
    for (auto& table : tables_) {
        table = Table{};
    }
}

std::optional<std::size_t> CompressedBlockSizeAnalyzer::set_table(
    std::span<const std::uint8_t> data, std::size_t off, Kind kind,
    std::uint8_t mode) {
    const std::size_t index = static_cast<std::size_t>(kind);
    const KindInfo& info = kKindInfo[index];
    Table& target = tables_[index];

    if (mode == 0) {
        const std::size_t count = info.predefined_size;
        for (std::size_t i = 0; i < count; ++i) {
            target.entries[i] = info.predefined[i];
        }
        target.size = static_cast<std::uint16_t>(count);
        target.bits = static_cast<std::uint8_t>(
            index == 1 ? 5 : 6);
        target.valid = true;
        return off;
    }

    if (mode == 1) {
        if (off >= data.size()) {
            return std::nullopt;
        }
        const std::uint8_t symbol = data[off];
        if (symbol > info.max_symbol) {
            return std::nullopt;
        }
        target.entries[0] = make_baseline(static_cast<std::uint8_t>(index),
                                         symbol, 0, 0);
        target.size = 1;
        target.bits = 0;
        target.valid = true;
        return off + 1;
    }

    if (mode == 2) {
        std::array<FseEntry, kEntries> scratch{};
        std::uint8_t table_bits = 0;
        std::size_t new_off = off;
        if (!read_fse(data, off, info.max_symbol, info.max_bits,
                      std::span<FseEntry>(scratch.data(),
                                          std::size_t{1} << info.max_bits),
                      table_bits, new_off)) {
            return std::nullopt;
        }
        const std::uint16_t table_size = static_cast<std::uint16_t>(
            std::uint16_t{1} << table_bits);
        for (std::uint16_t i = 0; i < table_size; ++i) {
            target.entries[i] = make_baseline(
                static_cast<std::uint8_t>(index), scratch[i].symbol,
                scratch[i].bits, scratch[i].base);
        }
        target.size = table_size;
        target.bits = table_bits;
        target.valid = true;
        return new_off;
    }

    if (mode == 3) {
        if (!target.valid) {
            return std::nullopt;
        }
        return off;
    }

    return std::nullopt;
}

std::optional<std::uint64_t> CompressedBlockSizeAnalyzer::analyze(
    std::span<const std::uint8_t> payload) {
    std::size_t off = 0;
    const auto literals = literal_regenerated_size(payload, off);
    if (!literals.has_value() || off >= payload.size()) {
        return std::nullopt;
    }

    const std::uint8_t sequence_header = payload[off];
    ++off;
    if (sequence_header == 0) {
        if (off != payload.size()) {
            return std::nullopt;
        }
        return literals;
    }

    std::uint32_t sequence_count = 0;
    if (sequence_header < 128) {
        sequence_count = sequence_header;
    } else if (sequence_header < 255) {
        if (off >= payload.size()) {
            return std::nullopt;
        }
        sequence_count =
            ((static_cast<std::uint32_t>(sequence_header) - 128u) << 8) |
            payload[off];
        ++off;
    } else {
        if (off + 1 >= payload.size()) {
            return std::nullopt;
        }
        sequence_count =
            static_cast<std::uint32_t>(payload[off]) +
            (static_cast<std::uint32_t>(payload[off + 1]) << 8) + 0x7F00u;
        off += 2;
    }

    if (off >= payload.size()) {
        return std::nullopt;
    }
    const std::uint8_t modes = payload[off];
    ++off;
    if ((modes & 3u) != 0) {
        return std::nullopt;
    }

    const std::uint8_t literal_mode = static_cast<std::uint8_t>((modes >> 6) & 3u);
    const std::uint8_t offset_mode = static_cast<std::uint8_t>((modes >> 4) & 3u);
    const std::uint8_t match_mode = static_cast<std::uint8_t>((modes >> 2) & 3u);

    const auto after_literal =
        set_table(payload, off, Kind::literal_length, literal_mode);
    if (!after_literal.has_value()) {
        return std::nullopt;
    }
    const auto after_offset =
        set_table(payload, *after_literal, Kind::offset, offset_mode);
    if (!after_offset.has_value()) {
        return std::nullopt;
    }
    const auto after_match =
        set_table(payload, *after_offset, Kind::match_length, match_mode);
    if (!after_match.has_value()) {
        return std::nullopt;
    }
    off = *after_match;
    if (off >= payload.size()) {
        return std::nullopt;
    }

    ReverseBitReader reader(payload, payload.size() - 1, off);
    const auto literal_state = reader.value(tables_[0].bits);
    const auto offset_state = reader.value(tables_[1].bits);
    const auto match_state = reader.value(tables_[2].bits);
    if (!literal_state.has_value() || !offset_state.has_value() ||
        !match_state.has_value() ||
        *literal_state >= tables_[0].size ||
        *offset_state >= tables_[1].size ||
        *match_state >= tables_[2].size) {
        return std::nullopt;
    }

    std::uint32_t literal_index = *literal_state;
    std::uint32_t offset_index = *offset_state;
    std::uint32_t match_index = *match_state;
    std::uint64_t decoded = *literals;

    for (std::uint32_t sequence = 0; sequence < sequence_count; ++sequence) {
        const Entry& offset_entry = tables_[1].entries[offset_index];
        const Entry& match_entry = tables_[2].entries[match_index];
        const Entry& literal_entry = tables_[0].entries[literal_index];

        if (!reader.value(offset_entry.basebits).has_value()) {
            return std::nullopt;
        }
        const auto match_extra = reader.value(match_entry.basebits);
        const auto literal_extra = reader.value(literal_entry.basebits);
        if (!match_extra.has_value() || !literal_extra.has_value()) {
            return std::nullopt;
        }
        const std::uint64_t match =
            static_cast<std::uint64_t>(match_entry.baseline) + *match_extra;
        if (match > kBlockSizeLimit ||
            decoded + match > kBlockSizeLimit) {
            return std::nullopt;
        }
        decoded += match;

        if (sequence + 1 < sequence_count) {
            const auto literal_update = reader.value(literal_entry.bits);
            const auto match_update = reader.value(match_entry.bits);
            const auto offset_update = reader.value(offset_entry.bits);
            if (!literal_update.has_value() || !match_update.has_value() ||
                !offset_update.has_value()) {
                return std::nullopt;
            }
            literal_index =
                static_cast<std::uint32_t>(literal_entry.base) + *literal_update;
            match_index =
                static_cast<std::uint32_t>(match_entry.base) + *match_update;
            offset_index =
                static_cast<std::uint32_t>(offset_entry.base) + *offset_update;
            if (literal_index >= tables_[0].size ||
                match_index >= tables_[2].size ||
                offset_index >= tables_[1].size) {
                return std::nullopt;
            }
        }
    }

    if (reader.remaining() != 0) {
        return std::nullopt;
    }
    return decoded;
}

} // namespace zstd_stream::detail
