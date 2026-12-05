#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ti::secure {

class ByteView {
public:
    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    explicit ByteView(const std::vector<std::uint8_t>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    template <std::size_t N>
    explicit ByteView(const std::array<std::uint8_t, N>& bytes) noexcept
        : data_(bytes.data()), size_(bytes.size()) {}

    [[nodiscard]] const std::uint8_t* data() const noexcept { return data_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

    [[nodiscard]] const std::uint8_t* begin() const noexcept { return data_; }
    [[nodiscard]] const std::uint8_t* end() const noexcept {
        return size_ == 0 ? data_ : data_ + size_;
    }

    [[nodiscard]] ByteView subview(std::size_t offset, std::size_t length) const noexcept {
        if (offset > size_ || length > size_ - offset) {
            return {};
        }
        return ByteView(length == 0 ? (data_ == nullptr ? nullptr : data_ + offset)
                                   : data_ + offset,
                        length);
    }

    [[nodiscard]] const std::uint8_t& operator[](std::size_t index) const noexcept {
        return data_[index];
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

inline std::vector<std::uint8_t> to_bytes(ByteView view) {
    if (view.empty()) {
        return {};
    }
    return std::vector<std::uint8_t>(view.begin(), view.end());
}

}  // namespace ti::secure
