#include "iec62351_6/ber.hpp"

#include <limits>

namespace iec62351_6::ber {

Reader::Reader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

Reader::Reader(const std::vector<uint8_t>& bytes)
    : data_(bytes.data()), size_(bytes.size()) {}

uint8_t Reader::readU8() {
  if (position_ >= size_) {
    throw BerError("BER read past end of buffer");
  }
  return data_[position_++];
}

uint16_t Reader::readBe16() {
  const uint8_t high = readU8();
  const uint8_t low = readU8();
  return static_cast<uint16_t>((static_cast<uint16_t>(high) << 8) | low);
}

uint32_t Reader::readBe32() {
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) {
    value = (value << 8) | readU8();
  }
  return value;
}

Tlv Reader::readTlv() {
  const size_t start = position_;
  const uint8_t tag = readU8();

  if ((tag & 0x1F) == 0x1F) {
    throw BerError("multi-byte BER tag identifiers are not permitted in this profile");
  }

  const uint8_t first_length = readU8();
  size_t length = 0;

  if ((first_length & 0x80) == 0) {
    length = static_cast<size_t>(first_length);
  } else {
    const size_t length_octets = static_cast<size_t>(first_length & 0x7F);
    if (length_octets == 0) {
      throw BerError("indefinite BER length is not permitted");
    }
    if (length_octets > sizeof(uint64_t)) {
      throw BerError("BER length is too large");
    }
    if (remaining() < length_octets) {
      throw BerError("BER length octets are truncated");
    }

    uint64_t decoded_length = 0;
    const size_t first_content_position = position_;
    for (size_t i = 0; i < length_octets; ++i) {
      decoded_length = (decoded_length << 8) | readU8();
    }

    if (length_octets > 1 && data_[first_content_position] == 0) {
      throw BerError("non-minimal BER length encoding has a leading zero");
    }
    if (length_octets == 1 && decoded_length < 128) {
      throw BerError("short BER length must use the one-byte form");
    }
    if (decoded_length > std::numeric_limits<size_t>::max()) {
      throw BerError("BER length exceeds address space");
    }

    length = static_cast<size_t>(decoded_length);
  }

  if (length > remaining()) {
    throw BerError("BER TLV value extends past the enclosing buffer");
  }

  Tlv tlv;
  tlv.tag = tag;
  tlv.header_size = position_ - start;
  tlv.value_offset = position_;
  tlv.length = length;
  tlv.total_size = tlv.header_size + length;
  return tlv;
}

std::vector<uint8_t> Reader::readBytes(size_t count) {
  if (count > remaining()) {
    throw BerError("BER byte read is truncated");
  }
  std::vector<uint8_t> result(data_ + position_, data_ + position_ + count);
  position_ += count;
  return result;
}

std::vector<uint8_t> Reader::readRemaining() {
  return readBytes(remaining());
}

uint64_t Reader::readUnsignedInteger(size_t maximum_bytes) {
  std::vector<uint8_t> bytes = readRemaining();
  if (bytes.empty()) {
    throw BerError("BER integer has an empty value");
  }
  if (bytes.size() > maximum_bytes) {
    throw BerError("BER integer exceeds the declared field width");
  }
  if ((bytes[0] & 0x80) != 0) {
    throw BerError("negative BER integers are not accepted in this profile");
  }
  if (bytes.size() > 1 && bytes[0] == 0 && (bytes[1] & 0x80) == 0) {
    throw BerError("non-minimal BER integer encoding");
  }

  uint64_t value = 0;
  for (uint8_t octet : bytes) {
    value = (value << 8) | octet;
  }
  return value;
}

std::vector<uint8_t> encodeLength(size_t length) {
  if (length < 0x80) {
    return {static_cast<uint8_t>(length)};
  }

  std::vector<uint8_t> bytes;
  size_t value = length;
  while (value != 0) {
    bytes.insert(bytes.begin(), static_cast<uint8_t>(value & 0xFFu));
    value >>= 8;
  }
  bytes.insert(bytes.begin(), static_cast<uint8_t>(0x80u | bytes.size()));
  return bytes;
}

std::vector<uint8_t> encodeTlv(uint8_t tag, const uint8_t* value, size_t value_size) {
  std::vector<uint8_t> encoded;
  encoded.push_back(tag);
  const std::vector<uint8_t> length_bytes = encodeLength(value_size);
  encoded.insert(encoded.end(), length_bytes.begin(), length_bytes.end());
  if (value_size != 0) {
    encoded.insert(encoded.end(), value, value + value_size);
  }
  return encoded;
}

std::vector<uint8_t> encodeTlv(uint8_t tag, const std::vector<uint8_t>& value) {
  return encodeTlv(tag, value.empty() ? nullptr : value.data(), value.size());
}

namespace {

std::vector<uint8_t> encodeUnsignedContent(uint64_t value) {
  std::vector<uint8_t> bytes;
  uint64_t remaining = value;
  do {
    bytes.insert(bytes.begin(), static_cast<uint8_t>(remaining & 0xFFu));
    remaining >>= 8;
  } while (remaining != 0);
  if (bytes.empty()) {
    bytes.push_back(0);
  }
  if ((bytes[0] & 0x80u) != 0) {
    bytes.insert(bytes.begin(), 0);
  }
  return bytes;
}

}  // namespace

std::vector<uint8_t> encodeInteger(uint64_t value) {
  return encodeTlv(0x02, encodeUnsignedContent(value));
}

std::vector<uint8_t> encodeTaggedInteger(uint8_t tag, uint64_t value) {
  return encodeTlv(tag, encodeUnsignedContent(value));
}

std::vector<uint8_t> encodeTaggedOctetString(uint8_t tag, const uint8_t* value,
                                              size_t value_size) {
  return encodeTlv(tag, value, value_size);
}

std::vector<uint8_t> encodeTaggedString(uint8_t tag, const std::string& value) {
  return encodeTlv(tag, reinterpret_cast<const uint8_t*>(value.data()), value.size());
}

std::vector<uint8_t> encodeTaggedBoolean(uint8_t tag, bool value) {
  const uint8_t content = value ? 0xFFu : 0x00u;
  return encodeTlv(tag, &content, 1);
}

}  // namespace iec62351_6::ber
