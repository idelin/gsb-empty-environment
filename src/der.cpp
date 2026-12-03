#include "scep/der.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>

namespace scep {

namespace {

ScepError derError(const std::string& message) {
  return ScepError(ErrorCode::MalformedDer, message);
}

std::int64_t parseDecimalField(ByteView content, std::size_t offset,
                              std::size_t length) {
  std::int64_t value = 0;
  for (std::size_t i = 0; i < length; ++i) {
    std::uint8_t c = content[offset + i];
    if (c < '0' || c > '9') throw derError("non-numeric time field");
    value = value * 10 + (c - '0');
  }
  return value;
}

}  // namespace

bool DerReader::readTlv(DerTlv& out) {
  const std::size_t start = pos_;
  if (pos_ >= data_.size()) return false;
  const std::uint8_t firstTag = data_[pos_++];
  std::uint8_t tag = firstTag;

  if ((firstTag & 0x1F) == 0x1F) {
    // High tag-number form; our inputs never need it but parse strictly.
    std::uint64_t tagNumber = 0;
    int bytes = 0;
    bool continuation = true;
    while (continuation) {
      if (pos_ >= data_.size() || bytes >= 6) return false;
      std::uint8_t b = data_[pos_++];
      ++bytes;
      if (bytes == 1 && (b & 0x7F) == 0) return false;  // non-minimal
      tagNumber = (tagNumber << 7) | (b & 0x7F);
      continuation = (b & 0x80) != 0;
    }
    if (tagNumber > 0xFFFFFFu) return false;
    // Keep the first byte as the tag class/constructed marker; callers match
    // the low 5 bits only for the universal/context tags we use.
  }

  if (pos_ >= data_.size()) return false;
  const std::uint8_t lengthByte = data_[pos_++];
  std::size_t length = 0;

  if ((lengthByte & 0x80) == 0) {
    length = lengthByte;
  } else {
    const std::size_t longBytes = lengthByte & 0x7F;
    if (longBytes == 0) return false;  // indefinite length forbidden in DER
    if (longBytes > sizeof(std::size_t) || pos_ + longBytes > data_.size())
      return false;
    if (data_[pos_] == 0) return false;  // non-minimal length encoding
    for (std::size_t i = 0; i < longBytes; ++i) {
      length = (length << 8) | data_[pos_++];
    }
  }

  if (length > data_.size() - pos_) return false;

  out.tag = tag;
  out.content = data_.slice(pos_, length);
  out.full = data_.slice(start, (pos_ - start) + length);
  pos_ += length;
  return true;
}

bool DerReader::readExactTag(std::uint8_t expectedTag, DerTlv& out) {
  const std::size_t saved = pos_;
  if (!readTlv(out)) return false;
  if (out.tag != expectedTag) {
    pos_ = saved;
    return false;
  }
  return true;
}

bool DerReader::readOnlyTlv(std::uint8_t expectedTag, DerTlv& out) {
  if (!readExactTag(expectedTag, out)) return false;
  return eof();
}

void DerWriter::writeRaw(ByteView bytes) {
  out_.insert(out_.end(), bytes.data(), bytes.data() + bytes.size());
}

void DerWriter::writeTlv(std::uint8_t tag, ByteView content) {
  out_.push_back(tag);
  if (content.size() < 0x80) {
    out_.push_back(static_cast<std::uint8_t>(content.size()));
  } else {
    Bytes lengthBytes;
    std::size_t value = content.size();
    while (value > 0) {
      lengthBytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
      value >>= 8;
    }
    std::reverse(lengthBytes.begin(), lengthBytes.end());
    out_.push_back(static_cast<std::uint8_t>(0x80 | lengthBytes.size()));
    out_.insert(out_.end(), lengthBytes.begin(), lengthBytes.end());
  }
  writeRaw(content);
}

void DerWriter::writeInteger(std::int64_t value) {
  Bytes content;
  if (value == 0) {
    content.push_back(0x00);
  } else {
    // Minimal two's-complement big-endian encoding.
    std::uint64_t bits = static_cast<std::uint64_t>(value);
    for (int i = 7; i >= 0; --i) {
      content.push_back(static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFF));
    }
    while (content.size() > 1 && content[0] == 0x00 &&
           (content[1] & 0x80) == 0) {
      content.erase(content.begin());
    }
    while (content.size() > 1 && content[0] == 0xFF &&
           (content[1] & 0x80) != 0) {
      content.erase(content.begin());
    }
  }
  writeTlv(0x02, ByteView(content));
}

void DerWriter::writeUnsignedInteger(ByteView bigEndian) {
  Bytes content;
  std::size_t start = 0;
  while (start + 1 < bigEndian.size() && bigEndian[start] == 0x00) ++start;
  content.assign(bigEndian.data() + start,
                 bigEndian.data() + bigEndian.size());
  if (!content.empty() && (content[0] & 0x80)) content.insert(content.begin(), 0x00);
  if (content.empty()) content.push_back(0x00);
  writeTlv(0x02, ByteView(content));
}

void DerWriter::writeBoolean(bool value) {
  const std::uint8_t v = value ? 0xFF : 0x00;
  writeTlv(0x01, ByteView(&v, 1));
}

void DerWriter::writeNull() { out_.push_back(0x05); out_.push_back(0x00); }

void DerWriter::writeOctetString(ByteView value) { writeTlv(0x04, value); }

void DerWriter::writeBitString(ByteView payload, std::uint8_t unusedBits) {
  Bytes content;
  content.reserve(payload.size() + 1);
  content.push_back(unusedBits);
  content.insert(content.end(), payload.data(), payload.data() + payload.size());
  writeTlv(0x03, ByteView(content));
}

void DerWriter::writeString(std::uint8_t tag, std::string_view value) {
  writeTlv(tag, ByteView(reinterpret_cast<const std::uint8_t*>(value.data()),
                         value.size()));
}

namespace {

void encodeBase128(std::uint64_t value, Bytes& out) {
  Bytes stack;
  stack.push_back(static_cast<std::uint8_t>(value & 0x7F));
  value >>= 7;
  while (value > 0) {
    stack.push_back(static_cast<std::uint8_t>((value & 0x7F) | 0x80));
    value >>= 7;
  }
  for (auto it = stack.rbegin(); it != stack.rend(); ++it) out.push_back(*it);
}

}  // namespace

void DerWriter::writeOid(const std::string& dottedOid) {
  Bytes encoded = encodeOid(dottedOid);
  writeTlv(0x06, ByteView(encoded));
}

std::string decodeOid(ByteView content) {
  if (content.empty()) throw derError("empty OID content");
  std::vector<std::uint64_t> arcs;
  std::uint64_t first = content[0];
  arcs.push_back(first / 40);
  arcs.push_back(first % 40);

  std::uint64_t value = 0;
  bool have = false;
  for (std::size_t i = 1; i < content.size(); ++i) {
    std::uint8_t b = content[i];
    if (!have && b == 0x80) throw derError("non-minimal OID subidentifier");
    value = (value << 7) | (b & 0x7F);
    if ((b & 0x80) == 0) {
      arcs.push_back(value);
      value = 0;
      have = false;
    } else {
      have = true;
    }
  }
  if (have) throw derError("truncated OID subidentifier");

  std::ostringstream out;
  for (std::size_t i = 0; i < arcs.size(); ++i) {
    if (i) out << '.';
    out << arcs[i];
  }
  return out.str();
}

Bytes encodeOid(const std::string& dotted) {
  std::vector<std::uint64_t> arcs;
  std::size_t start = 0;
  while (start <= dotted.size()) {
    std::size_t dot = dotted.find('.', start);
    std::string part = dotted.substr(start, dot == std::string::npos
                                                ? std::string::npos
                                                : dot - start);
    if (part.empty()) throw derError("empty OID arc");
    for (char c : part) {
      if (c < '0' || c > '9') throw derError("non-numeric OID arc");
    }
    arcs.push_back(std::stoull(part));
    if (dot == std::string::npos) break;
    start = dot + 1;
  }
  if (arcs.size() < 2) throw derError("OID requires at least two arcs");

  Bytes encoded;
  std::uint64_t firstTwo = arcs[0] * 40 + arcs[1];
  encodeBase128(firstTwo, encoded);
  for (std::size_t i = 2; i < arcs.size(); ++i) encodeBase128(arcs[i], encoded);
  return encoded;
}

bool canonicalDerInteger(ByteView content) {
  if (content.empty()) return false;
  if (content.size() == 1) return true;
  if (content[0] == 0x00 && (content[1] & 0x80) == 0) return false;
  if (content[0] == 0xFF && (content[1] & 0x80) != 0) return false;
  return true;
}

std::int64_t decodeSmallInteger(ByteView content) {
  if (!canonicalDerInteger(content))
    throw ScepError(ErrorCode::MalformedDer, "non-canonical DER INTEGER");
  if (content.size() > 8) throw derError("INTEGER too large for int64");
  std::uint64_t value = 0;
  for (std::uint8_t b : content) value = (value << 8) | b;
  if (content[0] & 0x80) {
    // Sign-extend.
    std::uint64_t signBit = std::uint64_t(1) << (content.size() * 8 - 1);
    if (value & signBit) value |= ~((signBit << 1) - 1);
    return static_cast<std::int64_t>(value);
  }
  return static_cast<std::int64_t>(value);
}

std::int64_t decodeX509Time(std::uint8_t tag, ByteView content) {
  std::string text(reinterpret_cast<const char*>(content.data()),
                   content.size());
  if (tag == 0x17) {
    // UTCTime: YYMMDDHHMMSSZ (years 1950..2049 per RFC 5280).
    if (text.size() < 13 || text.back() != 'Z')
      throw derError("bad UTCTime encoding");
    int yy = static_cast<int>(parseDecimalField(content, 0, 2));
    int year = yy < 50 ? 2000 + yy : 1900 + yy;
    int month = static_cast<int>(parseDecimalField(content, 2, 2));
    int day = static_cast<int>(parseDecimalField(content, 4, 2));
    int hour = static_cast<int>(parseDecimalField(content, 6, 2));
    int minute = static_cast<int>(parseDecimalField(content, 8, 2));
    int second = static_cast<int>(parseDecimalField(content, 10, 2));
    return civilToSeconds(year, month, day, hour, minute, second);
  }
  if (tag == 0x18) {
    // GeneralizedTime: YYYYMMDDHHMMSSZ (fractional seconds ignored).
    std::size_t coreLength = 14;
    if (text.size() < 15 || text[14] != 'Z') {
      // Allow fractional seconds before Z.
      std::size_t z = text.find('Z');
      if (z == std::string::npos || z < 14) throw derError("bad GeneralizedTime");
      coreLength = 14;
    }
    int year = static_cast<int>(parseDecimalField(content, 0, 4));
    int month = static_cast<int>(parseDecimalField(content, 4, 2));
    int day = static_cast<int>(parseDecimalField(content, 6, 2));
    int hour = static_cast<int>(parseDecimalField(content, 8, 2));
    int minute = static_cast<int>(parseDecimalField(content, 10, 2));
    int second = static_cast<int>(parseDecimalField(content, 12, 2));
    (void)coreLength;
    return civilToSeconds(year, month, day, hour, minute, second);
  }
  throw derError("unsupported X.509 time tag");
}

}  // namespace scep
