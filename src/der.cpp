#include "cmc_verify/der.hpp"

#include <limits>
#include <sstream>

namespace cmc_verify::der {

namespace {

[[noreturn]] void fail(CmcError code, const std::string& detail) {
  throw DerError(code, detail);
}

std::string atOffset(size_t offset, const std::string& what) {
  std::ostringstream out;
  out << what << " at offset " << offset;
  return out.str();
}

}  // namespace

Byte Reader::readByte() {
  if (pos_ >= buffer_.size()) {
    fail(CmcError::Truncated, atOffset(pos_, "unexpected end of DER input"));
  }
  return buffer_[pos_++];
}

ByteSpan Reader::take(size_t count) {
  if (count > remaining()) {
    fail(CmcError::Truncated,
         atOffset(pos_, "requested " + std::to_string(count) + " octets"));
  }
  ByteSpan result = buffer_.subspan(pos_, count);
  pos_ += count;
  return result;
}

Byte Reader::peekByte() const {
  if (pos_ >= buffer_.size()) {
    fail(CmcError::Truncated, atOffset(pos_, "cannot peek past end of DER input"));
  }
  return buffer_[pos_];
}

void Reader::requireEof(const char* what) {
  if (!eof()) {
    fail(CmcError::TrailingBytes,
         std::string(what) + " with " + std::to_string(remaining()) +
             " trailing octet(s) at offset " + std::to_string(pos_));
  }
}

Tlv Reader::readTlv() {
  const size_t start = pos_;
  const Byte first = readByte();

  Tag tag;
  tag.first = first;
  tag.constructed = (first & 0x20) != 0;
  tag.tagClass = static_cast<std::uint8_t>((first >> 6) & 0x03);

  std::uint32_t tagNumber = first & 0x1F;
  if (tagNumber == 0x1F) {
    // High-tag-number form. Our protocol only uses single-octet tags, but the
    // reader must still parse (and canonically reject) this form safely.
    tagNumber = 0;
    bool firstSubsequent = true;
    for (int i = 0; i < 8; ++i) {
      const Byte b = readByte();
      if (firstSubsequent && (b & 0x7F) == 0) {
        fail(CmcError::BadTag, "non-minimal high tag number");
      }
      firstSubsequent = false;
      tagNumber = (tagNumber << 7) | static_cast<std::uint32_t>(b & 0x7F);
      if ((b & 0x80) == 0) break;
      if (i == 7) fail(CmcError::BadTag, "tag number encoding too long");
    }
  }
  tag.number = tagNumber;

  const Byte lengthFirst = readByte();
  size_t contentLength = 0;
  size_t lengthOctets = 1;

  if (lengthFirst == 0x80) {
    fail(CmcError::IndefiniteLength,
         "indefinite length (0x80) at offset " + std::to_string(start) +
             " is forbidden by strict DER");
  } else if (lengthFirst < 0x80) {
    contentLength = lengthFirst;
  } else {
    const size_t count = static_cast<size_t>(lengthFirst & 0x7F);
    if (count == 0) {
      fail(CmcError::IndefiniteLength,
           "length octet 0x80 reserved for indefinite form");
    }
    if (count > sizeof(size_t)) {
      fail(CmcError::LengthOutOfBounds, "length field too large for platform");
    }
    lengthOctets = 1 + count;
    const ByteSpan lengthBytes = take(count);
    if (lengthBytes[0] == 0x00) {
      fail(CmcError::NonMinimalLength,
           "long-form length has leading zero at offset " + std::to_string(start));
    }
    for (Byte b : lengthBytes) {
      if (contentLength > (std::numeric_limits<size_t>::max() >> 8)) {
        fail(CmcError::LengthOutOfBounds, "declared length overflows size_t");
      }
      contentLength = (contentLength << 8) | b;
    }
    if (count == 1 && contentLength < 0x80) {
      fail(CmcError::NonMinimalLength,
           "length " + std::to_string(contentLength) +
               " must use the short form in DER");
    }
  }

  const size_t contentStart = pos_;
  if (contentLength > remaining()) {
    fail(CmcError::LengthOutOfBounds,
         "TLV at offset " + std::to_string(start) + " declares " +
             std::to_string(contentLength) + " content octets but only " +
             std::to_string(remaining()) + " remain");
  }
  const ByteSpan content = buffer_.subspan(contentStart, contentLength);
  pos_ = contentStart + contentLength;

  Tlv tlv;
  tlv.tag = tag;
  tlv.start = start;
  tlv.contentStart = contentStart;
  tlv.contentLength = contentLength;
  tlv.totalLength = (contentStart - start) + contentLength;
  tlv.content = content;
  tlv.raw = buffer_.subspan(start, tlv.totalLength);
  (void)lengthOctets;
  return tlv;
}

Bytes encodeLength(size_t length) {
  if (length < 0x80) return Bytes{static_cast<Byte>(length)};
  Bytes encoded;
  size_t value = length;
  while (value > 0) {
    encoded.insert(encoded.begin(), static_cast<Byte>(value & 0xFF));
    value >>= 8;
  }
  if (encoded.size() > 0x7F) {
    throw DerError(CmcError::LengthOutOfBounds, "length too large to encode");
  }
  encoded.insert(encoded.begin(), static_cast<Byte>(0x80 | encoded.size()));
  return encoded;
}

void Writer::writeByte(Byte value) { out_.push_back(value); }

void Writer::writeRaw(ByteSpan bytes) {
  out_.insert(out_.end(), bytes.begin(), bytes.end());
}

void Writer::writeTlv(Byte tag, ByteSpan content) {
  out_.push_back(tag);
  const Bytes length = encodeLength(content.size());
  out_.insert(out_.end(), length.begin(), length.end());
  out_.insert(out_.end(), content.begin(), content.end());
}

void Writer::writeInteger(std::uint64_t value) {
  Bytes body;
  if (value == 0) {
    body.push_back(0x00);
  } else {
    while (value > 0) {
      body.insert(body.begin(), static_cast<Byte>(value & 0xFF));
      value >>= 8;
    }
    if ((body[0] & 0x80) != 0) body.insert(body.begin(), 0x00);
  }
  writeTlv(kTagInteger, body);
}

void Writer::writeOctetString(ByteSpan value) { writeTlv(kTagOctetString, value); }

void Writer::writeNull() { out_.push_back(kTagNull); out_.push_back(0x00); }

Bytes Writer::encodeSequence(ByteSpan content) const {
  Bytes result;
  result.push_back(kTagSequence);
  const Bytes length = encodeLength(content.size());
  result.insert(result.end(), length.begin(), length.end());
  result.insert(result.end(), content.begin(), content.end());
  return result;
}

void validateCanonicalInteger(ByteSpan content) {
  if (content.empty()) {
    throw DerError(CmcError::NonCanonicalInteger, "INTEGER content is empty");
  }
  if (content.size() > 1 && content[0] == 0x00 && (content[1] & 0x80) == 0) {
    throw DerError(CmcError::NonCanonicalInteger,
                   "INTEGER has redundant leading zero octet");
  }
  if (content.size() > 1 && content[0] == 0xFF && (content[1] & 0x80) != 0) {
    throw DerError(CmcError::NonCanonicalInteger,
                   "negative INTEGER has redundant leading 0xFF octet");
  }
}

}  // namespace cmc_verify::der
