#pragma once

#include "scep/common.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace scep {

// A single parsed DER TLV.  `full` is the complete tag-length-value bytes
// (used when the signed/hashed object is the whole element, e.g.
// SubjectPublicKeyInfo or CertificationRequestInfo).
struct DerTlv {
  std::uint8_t tag = 0;
  ByteView content;
  ByteView full;
};

// Strict DER cursor.  Rejects indefinite lengths, non-minimal length
// encoding, truncated elements and (via the structured helpers) trailing
// bytes inside constructed values.
class DerReader {
public:
  explicit DerReader(ByteView data) : data_(data) {}

  bool eof() const { return pos_ >= data_.size(); }
  std::size_t position() const { return pos_; }
  std::size_t remaining() const { return data_.size() - pos_; }
  ByteView data() const { return data_; }

  bool readTlv(DerTlv& out);
  bool readExactTag(std::uint8_t expectedTag, DerTlv& out);

  // Parses the content of a TLV whose tag already matched.
  DerReader subReader(const DerTlv& tlv) const { return DerReader(tlv.content); }

  // Consume and validate a complete TLV of the given tag and require the
  // cursor to be at its end afterwards (used for top-level documents).
  bool readOnlyTlv(std::uint8_t expectedTag, DerTlv& out);

private:
  ByteView data_;
  std::size_t pos_ = 0;
};

// Minimal canonical DER writer.  All lengths are emitted in their shortest
// form and integers are minimally encoded.
class DerWriter {
public:
  DerWriter() = default;
  explicit DerWriter(Bytes initial) : out_(std::move(initial)) {}

  void writeRaw(ByteView bytes);
  void writeTlv(std::uint8_t tag, ByteView content);
  void writeInteger(std::int64_t value);
  // Writes an unsigned big-endian integer body with DER leading-zero rule.
  void writeUnsignedInteger(ByteView bigEndian);
  void writeBoolean(bool value);
  void writeNull();
  void writeOctetString(ByteView value);
  void writeBitString(ByteView payload, std::uint8_t unusedBits = 0);
  void writeOid(const std::string& dottedOid);
  void writeString(std::uint8_t tag, std::string_view value);
  void writeUtf8String(std::string_view value) { writeString(0x0C, value); }
  void writePrintableString(std::string_view value) { writeString(0x13, value); }
  void writeIa5String(std::string_view value) { writeString(0x16, value); }

  template <typename F>
  void writeSequence(F&& body) {
    DerWriter child;
    body(child);
    writeTlv(0x30, child.view());
  }

  template <typename F>
  void writeSet(F&& body) {
    DerWriter child;
    body(child);
    writeTlv(0x31, child.view());
  }

  // Writes a context-specific constructed tag, e.g. [0] -> 0xA0.
  template <typename F>
  void writeExplicit(std::uint8_t tagNumber, F&& body) {
    DerWriter child;
    body(child);
    writeTlv(static_cast<std::uint8_t>(0xA0 | (tagNumber & 0x1F)), child.view());
  }

  ByteView view() const { return ByteView(out_); }
  const Bytes& bytes() const { return out_; }
  Bytes take() { return std::move(out_); }

private:
  Bytes out_;
};

// OID helpers.  decodeOid throws ScepError(MalformedDer) on bad encoding.
std::string decodeOid(ByteView content);
Bytes encodeOid(const std::string& dotted);

// DER integer content validation (canonical minimal encoding).
bool canonicalDerInteger(ByteView content);

// Decodes a small DER INTEGER content into int64; throws on overflow.
std::int64_t decodeSmallInteger(ByteView content);

// Canonical X.509 Time decoding (UTCTime 0x17 / GeneralizedTime 0x18).
std::int64_t decodeX509Time(std::uint8_t tag, ByteView content);

}  // namespace scep
