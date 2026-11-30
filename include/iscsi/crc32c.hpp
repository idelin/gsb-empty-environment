#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace iscsi {
namespace detail {

constexpr std::array<std::uint32_t, 256> make_crc32c_table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::size_t index = 0; index < table.size(); ++index) {
        std::uint32_t crc = static_cast<std::uint32_t>(index);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0u ? (crc >> 1u) ^ 0x82f63b78u : (crc >> 1u);
        }
        table[index] = crc;
    }
    return table;
}

inline constexpr std::array<std::uint32_t, 256> kCrc32cTable = make_crc32c_table();

} // namespace detail

class Crc32c {
public:
    Crc32c() noexcept = default;

    void update(const std::uint8_t* data, std::size_t size) noexcept {
        for (std::size_t index = 0; index < size; ++index) {
            const std::uint32_t table_index =
                (state_ ^ static_cast<std::uint32_t>(data[index])) & 0xffu;
            state_ = detail::kCrc32cTable[table_index] ^ (state_ >> 8u);
        }
    }

    std::uint32_t finish() const noexcept {
        return state_ ^ 0xffffffffu;
    }

    void reset() noexcept {
        state_ = 0xffffffffu;
    }

private:
    std::uint32_t state_ = 0xffffffffu;
};

inline std::uint32_t crc32c(const std::uint8_t* data, std::size_t size) noexcept {
    Crc32c crc;
    crc.update(data, size);
    return crc.finish();
}

} // namespace iscsi
