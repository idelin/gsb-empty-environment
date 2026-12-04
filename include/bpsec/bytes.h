#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bpsec {

using Bytes = std::vector<std::uint8_t>;

struct ByteView {
  const std::uint8_t* ptr = nullptr;
  std::size_t len = 0;

  ByteView() = default;
  ByteView(const std::uint8_t* p, std::size_t n) : ptr(p), len(n) {}
  ByteView(const Bytes& b) : ptr(b.data()), len(b.size()) {}
  ByteView(const std::string& s)
      : ptr(reinterpret_cast<const std::uint8_t*>(s.data())), len(s.size()) {}

  const std::uint8_t& operator[](std::size_t i) const { return ptr[i]; }
  std::size_t size() const { return len; }
  bool empty() const { return len == 0; }

  ByteView sub(std::size_t offset, std::size_t count) const {
    return ByteView(ptr + offset, count);
  }

  Bytes toBytes() const { return Bytes(ptr, ptr + len); }
};

Bytes hexDecode(const std::string& hex);
std::string hexEncode(ByteView data);

bool constantTimeEqual(ByteView a, ByteView b);

void appendBeUint16(Bytes& out, std::uint16_t value);
void appendBeUint32(Bytes& out, std::uint32_t value);
void appendBeUint64(Bytes& out, std::uint64_t value);

std::uint16_t readBeUint16(const std::uint8_t* p);
std::uint32_t readBeUint32(const std::uint8_t* p);
std::uint64_t readBeUint64(const std::uint8_t* p);

}  // namespace bpsec
