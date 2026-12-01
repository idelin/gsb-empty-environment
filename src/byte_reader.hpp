#pragma once

#include <cstddef>
#include <cstdint>

namespace ikev2guard::detail {

// Bounds-checked big-endian cursor over a fixed byte buffer. All reads are
// fail-closed: a read past the end leaves the reader in a failed state and
// the parser reports the corresponding truncation error.
class ByteReader {
public:
  ByteReader(const std::uint8_t* data, std::size_t length)
      : data_(data), length_(length) {}

  bool ok() const { return failed_ == false; }
  bool failed() const { return failed_; }
  std::size_t position() const { return position_; }
  std::size_t length() const { return length_; }
  std::size_t remaining() const { return length_ - position_; }
  const std::uint8_t* data() const { return data_; }

  bool readU8(std::uint8_t& value) {
    if (!ensure(1)) {
      return false;
    }
    value = data_[position_];
    advance(1);
    return true;
  }

  bool readU16(std::uint16_t& value) {
    if (!ensure(2)) {
      return false;
    }
    value = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data_[position_]) << 8) |
        static_cast<std::uint16_t>(data_[position_ + 1]));
    advance(2);
    return true;
  }

  bool readU32(std::uint32_t& value) {
    if (!ensure(4)) {
      return false;
    }
    value = (static_cast<std::uint32_t>(data_[position_]) << 24) |
            (static_cast<std::uint32_t>(data_[position_ + 1]) << 16) |
            (static_cast<std::uint32_t>(data_[position_ + 2]) << 8) |
            static_cast<std::uint32_t>(data_[position_ + 3]);
    advance(4);
    return true;
  }

  bool readU64(std::uint64_t& value) {
    if (!ensure(8)) {
      return false;
    }
    std::uint64_t result = 0;
    for (unsigned int i = 0; i < 8; ++i) {
      result = (result << 8) | static_cast<std::uint64_t>(data_[position_ + i]);
    }
    value = result;
    advance(8);
    return true;
  }

  bool readBytes(std::size_t count, const std::uint8_t*& out) {
    if (!ensure(count)) {
      return false;
    }
    out = data_ + position_;
    advance(count);
    return true;
  }

  bool skip(std::size_t count) {
    if (!ensure(count)) {
      return false;
    }
    advance(count);
    return true;
  }

private:
  bool ensure(std::size_t count) {
    if (failed_) {
      return false;
    }
    if (count > length_ - position_) {
      failed_ = true;
      return false;
    }
    return true;
  }

  void advance(std::size_t count) { position_ += count; }

  const std::uint8_t* data_;
  std::size_t length_;
  std::size_t position_ = 0;
  bool failed_ = false;
};

} // namespace ikev2guard::detail
