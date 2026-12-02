#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace u2f {

// Non-owning view over a contiguous byte buffer. Implicitly constructs from
// `std::vector<uint8_t>` and `std::string_view` so callers can pass raw
// APDU payloads without copying.
class Bytes {
public:
    Bytes() noexcept = default;
    Bytes(const uint8_t* data, std::size_t size) noexcept : data_(data), size_(size) {}

    Bytes(const std::vector<uint8_t>& value) noexcept
        : data_(value.empty() ? nullptr : value.data()), size_(value.size()) {}

    Bytes(std::string_view value) noexcept
        : data_(reinterpret_cast<const uint8_t*>(value.data())), size_(value.size()) {}

    const uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

    uint8_t operator[](std::size_t index) const noexcept { return data_[index]; }

    // Construct a view into an already bounds-validated sub-range.
    Bytes subspan_view(std::size_t offset, std::size_t count) const noexcept {
        return Bytes(data_ + offset, count);
    }

    const uint8_t* begin() const noexcept { return data_; }
    const uint8_t* end() const noexcept { return data_ + size_; }

private:
    const uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

// Constant-time byte comparison. Length differences are reported in O(1) but
// do not short-circuit the accumulator for equal-length inputs.
bool constant_time_equal(const uint8_t* left, std::size_t left_size,
                         const uint8_t* right, std::size_t right_size) noexcept;

bool constant_time_equal(Bytes left, Bytes right) noexcept;

bool constant_time_equal(std::string_view left, std::string_view right) noexcept;

} // namespace u2f
