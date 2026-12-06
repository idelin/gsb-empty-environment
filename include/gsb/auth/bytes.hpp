#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::auth {

using Bytes = std::vector<std::uint8_t>;

// Non-owning contiguous byte view. Keeps the public API free of raw pointer /
// length pairs while remaining usable with std::vector, std::array and strings.
class ByteSpan {
public:
  ByteSpan() : data_(nullptr), size_(0) {}
  ByteSpan(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
  ByteSpan(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}
  ByteSpan(const std::string& text)
      : data_(reinterpret_cast<const std::uint8_t*>(text.data())), size_(text.size()) {}

  template <std::size_t N>
  ByteSpan(const std::array<std::uint8_t, N>& array) : data_(array.data()), size_(N) {}

  static ByteSpan fromCString(const char* text) {
    return ByteSpan(reinterpret_cast<const std::uint8_t*>(text),
                    std::string(text).size());
  }

  const std::uint8_t* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }

  std::uint8_t operator[](std::size_t index) const noexcept { return data_[index]; }
  const std::uint8_t* begin() const noexcept { return data_; }
  const std::uint8_t* end() const noexcept { return data_ + size_; }

  ByteSpan subspan(std::size_t offset, std::size_t length) const {
    return ByteSpan(data_ + offset, length);
  }

private:
  const std::uint8_t* data_;
  std::size_t size_;
};

inline void putBe16(std::uint8_t* out, std::uint16_t value) {
  out[0] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[1] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void putBe32(std::uint8_t* out, std::uint32_t value) {
  out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  out[3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void putBe64(std::uint8_t* out, std::uint64_t value) {
  for (int i = 7; i >= 0; --i) {
    out[i] = static_cast<std::uint8_t>(value & 0xFF);
    value >>= 8;
  }
}

inline std::uint16_t getBe16(const std::uint8_t* in) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(in[0]) << 8) | in[1]);
}

inline std::uint32_t getBe32(const std::uint8_t* in) {
  return (static_cast<std::uint32_t>(in[0]) << 24) |
         (static_cast<std::uint32_t>(in[1]) << 16) |
         (static_cast<std::uint32_t>(in[2]) << 8) |
         static_cast<std::uint32_t>(in[3]);
}

inline std::uint64_t getBe64(const std::uint8_t* in) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value = (value << 8) | in[i];
  }
  return value;
}

inline void appendBe16(Bytes& out, std::uint16_t value) {
  std::uint8_t tmp[2];
  putBe16(tmp, value);
  out.insert(out.end(), tmp, tmp + 2);
}

inline void appendBe32(Bytes& out, std::uint32_t value) {
  std::uint8_t tmp[4];
  putBe32(tmp, value);
  out.insert(out.end(), tmp, tmp + 4);
}

inline void appendBe64(Bytes& out, std::uint64_t value) {
  std::uint8_t tmp[8];
  putBe64(tmp, value);
  out.insert(out.end(), tmp, tmp + 8);
}

inline void appendBytes(Bytes& out, ByteSpan bytes) {
  out.insert(out.end(), bytes.begin(), bytes.end());
}

// Length-prefixed (u16 big-endian) string, used by the canonical transcript.
inline void appendLengthString(Bytes& out, const std::string& text) {
  appendBe16(out, static_cast<std::uint16_t>(text.size()));
  out.insert(out.end(), text.data(), text.data() + text.size());
}

// Constant-time byte comparison; returns true only when both spans are equal.
bool constantTimeEqual(ByteSpan a, ByteSpan b);

// Strict UTF-8 validation for entity identifiers.
bool isValidUtf8(ByteSpan bytes);

std::string toHex(ByteSpan bytes);
Bytes hexToBytes(const std::string& hex);

}  // namespace gsb::auth
