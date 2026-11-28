#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pgp {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr ByteView() = default;

    constexpr ByteView(const std::uint8_t* input_data, std::size_t input_size)
        : data(input_data), size(input_size) {}

    explicit ByteView(const std::vector<std::uint8_t>& bytes)
        : data(bytes.data()), size(bytes.size()) {}

    explicit ByteView(const std::string& bytes)
        : data(reinterpret_cast<const std::uint8_t*>(bytes.data())), size(bytes.size()) {}

    [[nodiscard]] constexpr bool empty() const noexcept { return size == 0; }

    [[nodiscard]] constexpr std::uint8_t operator[](std::size_t index) const {
        return data[index];
    }
};

using Bytes = std::vector<std::uint8_t>;

}  // namespace pgp
