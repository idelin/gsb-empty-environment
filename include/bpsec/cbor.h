#pragma once

#include "bpsec/bytes.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace bpsec {

enum class CborType {
  UInt,
  NegativeInt,
  ByteString,
  TextString,
  Array,
  Bool,
  Null,
};

class CborError : public std::runtime_error {
 public:
  explicit CborError(const std::string& message) : std::runtime_error(message) {}
};

class CborCanonicalError : public CborError {
 public:
  explicit CborCanonicalError(const std::string& message) : CborError(message) {}
};

class CborValue {
 public:
  CborType type = CborType::Null;
  std::uint64_t uintValue = 0;
  bool negative = false;
  Bytes bytesValue;
  std::string textValue;
  bool boolValue = false;
  std::vector<CborValue> arrayValue;

  static CborValue makeUInt(std::uint64_t value);
  static CborValue makeBytes(Bytes value);
  static CborValue makeBytes(ByteView value);
  static CborValue makeText(std::string value);
  static CborValue makeBool(bool value);
  static CborValue makeNull();
  static CborValue makeArray(std::vector<CborValue> items);

  bool isUInt() const { return type == CborType::UInt; }
  bool isBytes() const { return type == CborType::ByteString; }
  bool isText() const { return type == CborType::TextString; }
  bool isArray() const { return type == CborType::Array; }
  bool isBool() const { return type == CborType::Bool; }

  std::uint64_t asUInt() const;
  bool asBool() const;
  const Bytes& asBytes() const;
  const std::string& asText() const;
  const std::vector<CborValue>& asArray() const;

  const CborValue& at(std::size_t index) const;
  std::size_t size() const { return arrayValue.size(); }
};

// Decodes one CBOR item from `view`. In strict mode every integer must use the
// shortest (canonical, RFC 8949 core deterministic) encoding and indefinite
// length items / tags / floats / maps are rejected.
class CborReader {
 public:
  explicit CborReader(ByteView view, bool strictCanonical = true)
      : view_(view), strict_(strictCanonical) {}

  CborValue readValue();
  bool exhausted() const { return pos_ >= view_.len; }
  std::size_t position() const { return pos_; }
  ByteView remaining() const { return view_.sub(pos_, view_.len - pos_); }

 private:
  ByteView view_;
  std::size_t pos_ = 0;
  bool strict_;

  std::uint8_t peekByte();
  std::uint8_t takeByte();
  std::uint64_t readHeadArgument(std::uint8_t additional, bool canonicalForUint);
  CborValue readByteString(std::uint8_t major, std::uint8_t additional);
  CborValue readArray(std::uint8_t additional);
};

// Decodes exactly one CBOR value and requires the whole buffer to be consumed.
CborValue cborDecode(ByteView data, bool strictCanonical = true);

// Canonical deterministic CBOR encoding (shortest integers, definite lengths).
Bytes cborEncode(const CborValue& value);

Bytes cborEncodeUInt(std::uint64_t value);
Bytes cborEncodeBytes(ByteView data);
Bytes cborEncodeText(const std::string& text);
Bytes cborEncodeArrayHeader(std::size_t count);

// Convenience builders that append a complete canonical item.
void cborAppendUInt(Bytes& out, std::uint64_t value);
void cborAppendBytes(Bytes& out, ByteView data);
void cborAppendText(Bytes& out, const std::string& text);
void cborAppendArrayHeader(Bytes& out, std::size_t count);

}  // namespace bpsec
