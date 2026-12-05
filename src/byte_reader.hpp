#ifndef HEIF_GUARD_BYTE_READER_HPP
#define HEIF_GUARD_BYTE_READER_HPP

#include <cstdint>
#include <cstddef>

namespace heif_guard::detail {

// Big-endian readers for absolute file offsets. All helpers are branchless-ish
// and safe because callers must ensure [p, p+n) lies inside the buffer; the
// BoxWalker only calls them after range checks.
inline std::uint16_t read_u16_be(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                    static_cast<std::uint16_t>(p[1]));
}

inline std::uint32_t read_u24_be(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 16) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         static_cast<std::uint32_t>(p[2]);
}

inline std::uint32_t read_u32_be(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t read_u64_be(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value = (value << 8) | static_cast<std::uint64_t>(p[i]);
  }
  return value;
}

// Reads an unsigned integer encoded in `width` big-endian bytes. Width is
// expected to be 0, 4 or 8 by the iloc parser (the only widths accepted by
// the detector); the helper also handles 1..3 for defensive parsing.
inline std::uint64_t read_uint_be(const std::uint8_t* p, std::uint8_t width) {
  std::uint64_t value = 0;
  for (std::uint8_t i = 0; i < width; ++i) {
    value = (value << 8) | static_cast<std::uint64_t>(p[i]);
  }
  return value;
}

// Checked unsigned addition. Returns true when the mathematical result does
// not fit in uint64 (the wrapped result is still written to `result`).
inline bool checked_add_u64(std::uint64_t a, std::uint64_t b,
                            std::uint64_t& result) {
  result = a + b;
  return result < a;
}

// Checked unsigned multiplication. Returns true on overflow.
inline bool checked_mul_u64(std::uint64_t a, std::uint64_t b,
                            std::uint64_t& result) {
  if (a != 0 && b > (std::uint64_t{0xFFFFFFFFFFFFFFFFULL} / a)) {
    result = 0;
    return true;
  }
  result = a * b;
  return false;
}

// Cursor over a byte span with fail-closed reads. A failed read sticks; the
// parser checks failed() after each structural field group.
class ByteReader {
public:
  ByteReader(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}

  bool failed() const { return failed_; }
  std::size_t pos() const { return pos_; }
  std::size_t remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }
  const std::uint8_t* data() const { return data_; }
  std::size_t size() const { return size_; }

  bool skip(std::size_t count) {
    if (count > remaining()) {
      failed_ = true;
      return false;
    }
    pos_ += count;
    return true;
  }

  std::uint8_t u8() {
    if (remaining() < 1) {
      failed_ = true;
      return 0;
    }
    return data_[pos_++];
  }

  std::uint16_t u16() {
    if (remaining() < 2) {
      failed_ = true;
      return 0;
    }
    std::uint16_t value = read_u16_be(data_ + pos_);
    pos_ += 2;
    return value;
  }

  std::uint32_t u24() {
    if (remaining() < 3) {
      failed_ = true;
      return 0;
    }
    std::uint32_t value = read_u24_be(data_ + pos_);
    pos_ += 3;
    return value;
  }

  std::uint32_t u32() {
    if (remaining() < 4) {
      failed_ = true;
      return 0;
    }
    std::uint32_t value = read_u32_be(data_ + pos_);
    pos_ += 4;
    return value;
  }

  std::uint64_t u64() {
    if (remaining() < 8) {
      failed_ = true;
      return 0;
    }
    std::uint64_t value = read_u64_be(data_ + pos_);
    pos_ += 8;
    return value;
  }

  // Reads `width` bytes (0..8) as a big-endian integer.
  std::uint64_t uint_field(std::uint8_t width) {
    if (width > 8 || remaining() < width) {
      failed_ = true;
      return 0;
    }
    std::uint64_t value = read_uint_be(data_ + pos_, width);
    pos_ += width;
    return value;
  }

private:
  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t pos_ = 0;
  bool failed_ = false;
};

} // namespace heif_guard::detail

#endif // HEIF_GUARD_BYTE_READER_HPP
