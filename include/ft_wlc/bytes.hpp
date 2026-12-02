#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace ft_wlc {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

class ByteView {
public:
    ByteView() noexcept : data_(nullptr), size_(0) {}
    ByteView(const Byte* data, std::size_t size) noexcept : data_(data), size_(size) {}
    ByteView(const Bytes& bytes) noexcept : data_(bytes.data()), size_(bytes.size()) {}
    template <std::size_t N>
    ByteView(const std::array<Byte, N>& array) noexcept : data_(array.data()), size_(N) {}

    const Byte* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    Byte operator[](std::size_t index) const noexcept { return data_[index]; }
    const Byte* begin() const noexcept { return data_; }
    const Byte* end() const noexcept { return data_ + size_; }

    ByteView subspan(std::size_t offset, std::size_t length) const;
    ByteView subspan(std::size_t offset) const;

private:
    const Byte* data_;
    std::size_t size_;
};

Bytes toBytes(ByteView view);
Bytes concatBytes(std::initializer_list<ByteView> parts);

std::uint16_t loadLe16(const Byte* p) noexcept;
std::uint16_t loadBe16(const Byte* p) noexcept;
std::uint32_t loadLe32(const Byte* p) noexcept;
void storeLe16(Byte* p, std::uint16_t value) noexcept;
void storeBe16(Byte* p, std::uint16_t value) noexcept;
void storeLe32(Byte* p, std::uint32_t value) noexcept;

std::string hexEncode(ByteView data);
Bytes hexDecode(const std::string& text, bool* valid = nullptr);

bool constantTimeEqual(ByteView left, ByteView right) noexcept;

struct MacAddress {
    std::array<Byte, 6> octets{};

    MacAddress() = default;
    explicit MacAddress(const std::array<Byte, 6>& value) : octets(value) {}
    explicit MacAddress(ByteView view);

    bool isZero() const noexcept;
    std::string toString() const;
    Bytes toBytes() const;

    bool operator==(const MacAddress& other) const noexcept { return octets == other.octets; }
    bool operator!=(const MacAddress& other) const noexcept { return !(*this == other); }
    bool operator<(const MacAddress& other) const noexcept { return octets < other.octets; }
};

MacAddress parseMacAddress(const std::string& text, bool* valid = nullptr);

}  // namespace ft_wlc
