#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "exfat/common.hpp"

namespace exfat {

class UpCaseTable {
public:
    // A compact built-in table covering ASCII, Latin-1, Greek, Cyrillic and
    // fullwidth forms. Real volumes should normally load their on-disk
    // \UpCase table through from_table_bytes().
    UpCaseTable();

    static UpCaseTable standard();
    static Result<UpCaseTable> from_table_bytes(
        const std::vector<std::uint8_t>& bytes);

    std::uint16_t to_upper(std::uint16_t code_unit) const noexcept;
    void set_mapping(std::uint16_t from, std::uint16_t to);

    std::vector<std::uint8_t> to_table_bytes() const;

private:
    struct Mapping {
        std::uint16_t from;
        std::uint16_t to;
    };

    void add_range(std::uint16_t first,
                   std::uint16_t last,
                   std::int32_t delta);
    void sort_mappings();

    std::vector<Mapping> mappings_;
};

} // namespace exfat
