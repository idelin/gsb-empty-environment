#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace iec62351_6::ber {

class BerError : public std::runtime_error {
 public:
  explicit BerError(const std::string& message) : std::runtime_error(message) {}
};

struct Tlv {
  uint8_t tag = 0;
  size_t header_size = 0;
  size_t value_offset = 0;
  size_t length = 0;
  size_t total_size = 0;
};

class Reader {
 public:
  Reader(const uint8_t* data, size_t size);
  explicit Reader(const std::vector<uint8_t>& bytes);

  size_t position() const noexcept { return position_; }
  size_t remaining() const noexcept { return size_ - position_; }
  bool eof() const noexcept { return position_ == size_; }
  const uint8_t* data() const noexcept { return data_; }
  size_t size() const noexcept { return size_; }

  uint8_t readU8();
  uint16_t readBe16();
  uint32_t readBe32();

  Tlv readTlv();
  std::vector<uint8_t> readBytes(size_t count);
  std::vector<uint8_t> readRemaining();
  uint64_t readUnsignedInteger(size_t maximum_bytes = 8);

 private:
  const uint8_t* data_;
  size_t size_;
  size_t position_ = 0;
};

std::vector<uint8_t> encodeLength(size_t length);
std::vector<uint8_t> encodeTlv(uint8_t tag, const uint8_t* value, size_t value_size);
std::vector<uint8_t> encodeTlv(uint8_t tag, const std::vector<uint8_t>& value);
std::vector<uint8_t> encodeInteger(uint64_t value);
std::vector<uint8_t> encodeTaggedInteger(uint8_t tag, uint64_t value);
std::vector<uint8_t> encodeTaggedOctetString(uint8_t tag, const uint8_t* value,
                                              size_t value_size);
std::vector<uint8_t> encodeTaggedString(uint8_t tag, const std::string& value);
std::vector<uint8_t> encodeTaggedBoolean(uint8_t tag, bool value);

}  // namespace iec62351_6::ber
