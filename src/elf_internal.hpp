#ifndef ELF_LINKER_SRC_ELF_INTERNAL_HPP
#define ELF_LINKER_SRC_ELF_INTERNAL_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

#include "elf_linker/elf_linker.hpp"

namespace elf_linker::detail {

constexpr std::size_t ELF64_HEADER_SIZE = 64;
constexpr std::size_t ELF64_SHDR_SIZE = 64;
constexpr std::size_t ELF64_SYM_SIZE = 24;
constexpr std::size_t ELF64_RELA_SIZE = 24;

inline std::uint16_t read_le16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(pointer[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(pointer[1]) << 8));
}

inline std::uint32_t read_le32(const std::uint8_t* pointer) {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

inline std::uint64_t read_le64(const std::uint8_t* pointer) {
    return static_cast<std::uint64_t>(pointer[0]) |
           (static_cast<std::uint64_t>(pointer[1]) << 8) |
           (static_cast<std::uint64_t>(pointer[2]) << 16) |
           (static_cast<std::uint64_t>(pointer[3]) << 24) |
           (static_cast<std::uint64_t>(pointer[4]) << 32) |
           (static_cast<std::uint64_t>(pointer[5]) << 40) |
           (static_cast<std::uint64_t>(pointer[6]) << 48) |
           (static_cast<std::uint64_t>(pointer[7]) << 56);
}

inline void write_le16(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
}

inline void write_le32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>(value & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[2] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    pointer[3] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
}

inline void write_le64(std::uint8_t* pointer, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        pointer[index] = static_cast<std::uint8_t>(
            (value >> static_cast<unsigned>(index * 8U)) & 0xffU);
    }
}

inline void require_range(std::size_t offset,
                          std::size_t length,
                          std::size_t total,
                          const std::string& what) {
    if (offset > total || length > total - offset) {
        throw ElfLinkError("ELF bounds check failed for " + what);
    }
}

inline std::string read_c_string(const std::uint8_t* table,
                                 std::size_t table_size,
                                 std::uint64_t offset,
                                 const std::string& what) {
    if (offset >= table_size) {
        throw ElfLinkError("invalid string offset in " + what);
    }
    const std::size_t start = static_cast<std::size_t>(offset);
    const std::uint8_t* begin = table + start;
    const std::uint8_t* end = table + table_size;
    const std::uint8_t* nul = std::find(begin, end, static_cast<std::uint8_t>(0));
    if (nul == end) {
        throw ElfLinkError("unterminated string in " + what);
    }
    return std::string(reinterpret_cast<const char*>(begin),
                       static_cast<std::size_t>(nul - begin));
}

inline bool is_power_of_two(std::uint64_t value) {
    return value != 0 && (value & (value - 1U)) == 0;
}

inline std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment) {
    if (alignment <= 1) {
        return value;
    }
    if (!is_power_of_two(alignment)) {
        throw ElfLinkError("alignment is not a power of two: " +
                           std::to_string(alignment));
    }
    const std::uint64_t mask = alignment - 1U;
    if (value > UINT64_MAX - mask) {
        throw ElfLinkError("address alignment overflow");
    }
    return (value + mask) & ~mask;
}

}  // namespace elf_linker::detail

#endif
