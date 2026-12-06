#pragma once

#include "cmc_verify/common.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cmc_verify::der {

// Exception carrying the precise DER rejection reason. Public parse entry
// points translate this into Result<...> values.
class DerError : public std::runtime_error {
 public:
  DerError(CmcError code, std::string detail)
      : std::runtime_error(detail), code_(code), detail_(std::move(detail)) {}

  CmcError code() const noexcept { return code_; }
  const std::string& detail() const noexcept { return detail_; }

 private:
  CmcError code_;
  std::string detail_;
};

struct Tag {
  Byte first = 0;          // First tag octet (kept for exact expected-tag checks)
  std::uint32_t number = 0;
  bool constructed = false;
  std::uint8_t tagClass = 0;  // 0 universal, 1 application, 2 context-specific, 3 private

  bool is(Byte expectedFirstOctet) const { return first == expectedFirstOctet; }
};

struct Tlv {
  Tag tag;
  size_t start = 0;        // Offset of the tag octet in the source buffer
  size_t contentStart = 0; // Offset of the first content octet
  size_t contentLength = 0;
  size_t totalLength = 0;   // Tag + length octets + content
  ByteSpan content;         // View of the value octets
  ByteSpan raw;             // View of the complete TLV
};

// Bounded, strictly-canonical DER reader. Every length is checked against the
// remaining buffer and indefinite/non-minimal length forms are rejected.
class Reader {
 public:
  explicit Reader(ByteSpan buffer) : buffer_(buffer) {}

  size_t position() const { return pos_; }
  size_t remaining() const { return buffer_.size() - pos_; }
  bool eof() const { return pos_ == buffer_.size(); }
  ByteSpan buffer() const { return buffer_; }

  Byte readByte();
  ByteSpan take(size_t count);
  Byte peekByte() const;

  // Reads one complete TLV and advances past it.
  Tlv readTlv();

  // Returns a reader bounded to the TLV content (no over-read possible).
  Reader contentReader(const Tlv& tlv) const { return Reader(tlv.content); }

  void requireEof(const char* what = "trailing bytes");

 private:
  ByteSpan buffer_;
  size_t pos_ = 0;
};

// Minimal, canonical DER writer (shortest length encoding only).
class Writer {
 public:
  void writeByte(Byte value);
  void writeRaw(ByteSpan bytes);
  void writeTlv(Byte tag, ByteSpan content);
  void writeTlv(Byte tag, const Bytes& content) {
    writeTlv(tag, ByteSpan(content.data(), content.size()));
  }
  void writeInteger(std::uint64_t value);
  void writeOctetString(ByteSpan value);
  void writeNull();

  // Wraps already-encoded content in a constructed SEQUENCE (0x30).
  Bytes encodeSequence(ByteSpan content) const;

  const Bytes& data() const { return out_; }
  Bytes take() { return std::move(out_); }
  size_t size() const { return out_.size(); }

 private:
  Bytes out_;
};

// Convenience tag constants (universal classes).
constexpr Byte kTagBoolean = 0x01;
constexpr Byte kTagInteger = 0x02;
constexpr Byte kTagBitString = 0x03;
constexpr Byte kTagOctetString = 0x04;
constexpr Byte kTagNull = 0x05;
constexpr Byte kTagOid = 0x06;
constexpr Byte kTagUtf8String = 0x0C;
constexpr Byte kTagSequence = 0x30;
constexpr Byte kTagSet = 0x31;
constexpr Byte kTagContext0Constructed = 0xA0;
constexpr Byte kTagContext1Constructed = 0xA1;

// Encodes a length in canonical DER form.
Bytes encodeLength(size_t length);

// Validates a DER INTEGER content octet string for minimal encoding.
void validateCanonicalInteger(ByteSpan content);

}  // namespace cmc_verify::der
