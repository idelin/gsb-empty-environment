#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dukpt {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

class ByteView {
 public:
  ByteView() : data_(nullptr), size_(0) {}
  ByteView(const Byte* data, std::size_t size) : data_(data), size_(size) {}
  ByteView(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}
  ByteView(const std::vector<char>& bytes)
      : data_(reinterpret_cast<const Byte*>(bytes.data())), size_(bytes.size()) {}

  const Byte* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }
  const Byte& operator[](std::size_t index) const { return data_[index]; }

 private:
  const Byte* data_;
  std::size_t size_;
};

Bytes hex_decode(std::string_view hex);
std::string hex_encode(ByteView bytes, bool upper_case = true);

std::uint16_t load_be16(const Byte* pointer);
std::uint32_t load_be32(const Byte* pointer);
void store_be16(Byte* pointer, std::uint16_t value);
void store_be32(Byte* pointer, std::uint32_t value);

bool constant_time_equal(ByteView left, ByteView right);
void zeroize(Bytes& bytes) noexcept;

}  // namespace dukpt
