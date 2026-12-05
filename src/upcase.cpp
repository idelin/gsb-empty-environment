#include "exfat/upcase.hpp"

#include <algorithm>

#include "exfat/checksum.hpp"

namespace exfat {

UpCaseTable::UpCaseTable() = default;

void UpCaseTable::add_range(std::uint16_t first,
                            std::uint16_t last,
                            std::int32_t delta) {
    for (std::uint32_t code_unit = first;
         code_unit <= static_cast<std::uint32_t>(last); ++code_unit) {
        const std::int32_t target =
            static_cast<std::int32_t>(code_unit) + delta;
        if (target < 0 || target > 65535) {
            continue;
        }
        const std::uint16_t mapped = static_cast<std::uint16_t>(target);
        if (mapped != static_cast<std::uint16_t>(code_unit)) {
            mappings_.push_back(Mapping{static_cast<std::uint16_t>(code_unit),
                                        mapped});
        }
    }
}

void UpCaseTable::sort_mappings() {
    std::sort(mappings_.begin(), mappings_.end(),
              [](const Mapping& lhs, const Mapping& rhs) {
                  return lhs.from < rhs.from;
              });
    mappings_.erase(
        std::unique(mappings_.begin(), mappings_.end(),
                    [](const Mapping& lhs, const Mapping& rhs) {
                        return lhs.from == rhs.from && lhs.to == rhs.to;
                    }),
        mappings_.end());
}

UpCaseTable UpCaseTable::standard() {
    UpCaseTable table;
    table.add_range(0x0061u, 0x007Au, -0x20); // ASCII a-z
    table.add_range(0x00E0u, 0x00F6u, -0x20); // Latin-1 agrave-ouml
    table.add_range(0x00F8u, 0x00FEu, -0x20); // Latin-1 oslash-thorn
    table.add_range(0x03B1u, 0x03C1u, -0x20); // Greek alpha-rho
    table.add_range(0x03C3u, 0x03C9u, -0x20); // Greek sigma-omega
    table.add_range(0x0430u, 0x044Fu, -0x20); // Cyrillic a-ya
    table.add_range(0x0450u, 0x045Fu, -0x50); // Cyrillic extended
    table.add_range(0xFF41u, 0xFF5Au, -0x20); // Fullwidth a-z

    table.mappings_.push_back(Mapping{0x00FFu, 0x0178u});
    table.mappings_.push_back(Mapping{0x03C2u, 0x03A3u});
    table.sort_mappings();
    return table;
}

std::uint16_t UpCaseTable::to_upper(std::uint16_t code_unit) const noexcept {
    const auto it = std::lower_bound(
        mappings_.begin(), mappings_.end(), code_unit,
        [](const Mapping& mapping, std::uint16_t value) {
            return mapping.from < value;
        });
    if (it != mappings_.end() && it->from == code_unit) {
        return it->to;
    }
    return code_unit;
}

void UpCaseTable::set_mapping(std::uint16_t from, std::uint16_t to) {
    const auto it = std::lower_bound(
        mappings_.begin(), mappings_.end(), from,
        [](const Mapping& mapping, std::uint16_t value) {
            return mapping.from < value;
        });
    if (it != mappings_.end() && it->from == from) {
        it->to = to;
        return;
    }
    mappings_.insert(it, Mapping{from, to});
}

Result<UpCaseTable> UpCaseTable::from_table_bytes(
    const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 4u || ((bytes.size() - 4u) % 2u) != 0u) {
        return Error::InvalidArgument;
    }
    const std::uint32_t expected = read_le32(bytes.data());
    const std::size_t word_count = (bytes.size() - 4u) / 2u;
    const std::uint32_t actual =
        checksum32_bytes(bytes.data() + 4u, bytes.size() - 4u);
    if (actual != expected) {
        return Error::ChecksumMismatch;
    }

    UpCaseTable table;
    table.mappings_.reserve(word_count);
    std::size_t position = 4u;
    std::uint32_t code_unit = 0u;
    while (position < bytes.size()) {
        if ((position + 2u) > bytes.size()) {
            return Error::EntryLayoutMismatch;
        }
        const std::uint16_t word = read_le16(bytes.data() + position);
        position += 2u;
        if (word == 0xFFFFu) {
            if ((position + 2u) > bytes.size()) {
                return Error::EntryLayoutMismatch;
            }
            const std::uint16_t run = read_le16(bytes.data() + position);
            position += 2u;
            code_unit += run;
            if (code_unit > 65536u) {
                return Error::EntryLayoutMismatch;
            }
            continue;
        }
        if (code_unit >= 65536u) {
            return Error::EntryLayoutMismatch;
        }
        if (word != static_cast<std::uint16_t>(code_unit)) {
            table.mappings_.push_back(
                Mapping{static_cast<std::uint16_t>(code_unit), word});
        }
        ++code_unit;
    }
    if (code_unit != 65536u) {
        return Error::EntryLayoutMismatch;
    }
    table.sort_mappings();
    return table;
}

std::vector<std::uint8_t> UpCaseTable::to_table_bytes() const {
    std::uint32_t code_unit = 0u;
    std::vector<std::uint16_t> words;
    words.reserve(16384u);
    while (code_unit < 65536u) {
        const std::uint16_t current = static_cast<std::uint16_t>(code_unit);
        const std::uint16_t upper = to_upper(current);
        if (upper == current) {
            std::uint32_t run = 0u;
            while ((code_unit + run) < 65536u && run < 65535u) {
                const std::uint16_t probe =
                    static_cast<std::uint16_t>(code_unit + run);
                if (to_upper(probe) != probe) {
                    break;
                }
                ++run;
            }
            words.push_back(0xFFFFu);
            words.push_back(static_cast<std::uint16_t>(run));
            code_unit += run;
        } else {
            words.push_back(upper);
            ++code_unit;
        }
    }

    std::vector<std::uint8_t> bytes(4u + (words.size() * 2u), 0u);
    for (std::size_t i = 0; i < words.size(); ++i) {
        write_le16(bytes.data() + 4u + (i * 2u), words[i]);
    }
    const std::uint32_t checksum =
        checksum32_bytes(bytes.data() + 4u, bytes.size() - 4u);
    write_le32(bytes.data(), checksum);
    return bytes;
}

} // namespace exfat
