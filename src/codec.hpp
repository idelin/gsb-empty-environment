#pragma once

#include "hab_audit/hab_audit.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace habaudit::codec {

inline std::uint8_t load_u8(const std::uint8_t* pointer) {
  return *pointer;
}

inline std::uint16_t load_be16(const std::uint8_t* pointer) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(pointer[0])
                                    << 8) |
                                   pointer[1]);
}

inline std::uint32_t load_be32(const std::uint8_t* pointer) {
  return (static_cast<std::uint32_t>(pointer[0]) << 24) |
         (static_cast<std::uint32_t>(pointer[1]) << 16) |
         (static_cast<std::uint32_t>(pointer[2]) << 8) |
         static_cast<std::uint32_t>(pointer[3]);
}

inline std::uint32_t load_le32(const std::uint8_t* pointer) {
  return static_cast<std::uint32_t>(pointer[0]) |
         (static_cast<std::uint32_t>(pointer[1]) << 8) |
         (static_cast<std::uint32_t>(pointer[2]) << 16) |
         (static_cast<std::uint32_t>(pointer[3]) << 24);
}

inline void store_be16(std::vector<std::uint8_t>& buffer, std::size_t offset,
                       std::uint16_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 1] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void store_be32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                       std::uint32_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value >> 24);
  buffer[offset + 1] = static_cast<std::uint8_t>(value >> 16);
  buffer[offset + 2] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 3] = static_cast<std::uint8_t>(value & 0xffu);
}

inline void store_le32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                       std::uint32_t value) {
  buffer[offset] = static_cast<std::uint8_t>(value & 0xffu);
  buffer[offset + 1] = static_cast<std::uint8_t>(value >> 8);
  buffer[offset + 2] = static_cast<std::uint8_t>(value >> 16);
  buffer[offset + 3] = static_cast<std::uint8_t>(value >> 24);
}

class Cursor {
 public:
  Cursor(const std::vector<std::uint8_t>& image, std::size_t offset = 0)
      : data_(image.data()), size_(image.size()), position_(offset) {}

  Cursor(const std::uint8_t* data, std::size_t size, std::size_t offset = 0)
      : data_(data), size_(size), position_(offset) {}

  bool read_u8(std::uint8_t& value) {
    if (position_ >= size_) {
      return false;
    }
    value = data_[position_++];
    return true;
  }

  bool read_be16(std::uint16_t& value) {
    if (position_ + 2 > size_) {
      return false;
    }
    value = load_be16(data_ + position_);
    position_ += 2;
    return true;
  }

  bool read_be32(std::uint32_t& value) {
    if (position_ + 4 > size_) {
      return false;
    }
    value = load_be32(data_ + position_);
    position_ += 4;
    return true;
  }

  bool read_le32(std::uint32_t& value) {
    if (position_ + 4 > size_) {
      return false;
    }
    value = load_le32(data_ + position_);
    position_ += 4;
    return true;
  }

  bool read_bytes(std::size_t length, const std::uint8_t*& value) {
    if (length > size_ - position_) {
      return false;
    }
    value = data_ + position_;
    position_ += length;
    return true;
  }

  std::size_t position() const { return position_; }
  std::size_t remaining() const { return size_ - position_; }
  const std::uint8_t* data() const { return data_; }

 private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t position_;
};

struct AddressMapper {
  std::size_t image_size = 0;
  std::uint64_t ivt_file_offset = 0;
  std::uint32_t ivt_self_address = 0;

  bool map(std::uint32_t physical_address,
           std::uint64_t& file_offset) const {
    if (physical_address < ivt_self_address) {
      return false;
    }
    const std::uint64_t delta =
        static_cast<std::uint64_t>(physical_address - ivt_self_address);
    file_offset = ivt_file_offset + delta;
    return file_offset < image_size;
  }

  bool map_range(std::uint32_t physical_address, std::uint32_t length,
                 std::uint64_t& file_offset) const {
    if (!map(physical_address, file_offset)) {
      return false;
    }
    const std::uint64_t end = file_offset + static_cast<std::uint64_t>(length);
    return end >= file_offset && end <= image_size;
  }

  bool offset_to_address(std::uint64_t file_offset,
                         std::uint32_t& physical_address) const {
    if (file_offset < ivt_file_offset) {
      return false;
    }
    const std::uint64_t delta = file_offset - ivt_file_offset;
    if (delta > std::numeric_limits<std::uint32_t>::max()) {
      return false;
    }
    physical_address =
        ivt_self_address + static_cast<std::uint32_t>(delta);
    return true;
  }
};

}  // namespace habaudit::codec
