#include "bpsec/cbor.h"

#include <cstring>
#include <utility>

namespace bpsec {

CborValue CborValue::makeUInt(std::uint64_t value) {
  CborValue v;
  v.type = CborType::UInt;
  v.uintValue = value;
  return v;
}

CborValue CborValue::makeBytes(Bytes value) {
  CborValue v;
  v.type = CborType::ByteString;
  v.bytesValue = std::move(value);
  return v;
}

CborValue CborValue::makeBytes(ByteView value) {
  return makeBytes(value.toBytes());
}

CborValue CborValue::makeText(std::string value) {
  CborValue v;
  v.type = CborType::TextString;
  v.textValue = std::move(value);
  return v;
}

CborValue CborValue::makeBool(bool value) {
  CborValue v;
  v.type = CborType::Bool;
  v.boolValue = value;
  return v;
}

CborValue CborValue::makeNull() {
  CborValue v;
  v.type = CborType::Null;
  return v;
}

CborValue CborValue::makeArray(std::vector<CborValue> items) {
  CborValue v;
  v.type = CborType::Array;
  v.arrayValue = std::move(items);
  return v;
}

std::uint64_t CborValue::asUInt() const {
  if (type != CborType::UInt) throw CborError("CBOR value is not an unsigned integer");
  return uintValue;
}

bool CborValue::asBool() const {
  if (type != CborType::Bool) throw CborError("CBOR value is not a boolean");
  return boolValue;
}

const Bytes& CborValue::asBytes() const {
  if (type != CborType::ByteString) throw CborError("CBOR value is not a byte string");
  return bytesValue;
}

const std::string& CborValue::asText() const {
  if (type != CborType::TextString) throw CborError("CBOR value is not a text string");
  return textValue;
}

const std::vector<CborValue>& CborValue::asArray() const {
  if (type != CborType::Array) throw CborError("CBOR value is not an array");
  return arrayValue;
}

const CborValue& CborValue::at(std::size_t index) const {
  if (type != CborType::Array) throw CborError("CBOR value is not an array");
  if (index >= arrayValue.size()) throw CborError("CBOR array index out of range");
  return arrayValue[index];
}

std::uint8_t CborReader::peekByte() {
  if (pos_ >= view_.len) throw CborError("CBOR decode: unexpected end of input");
  return view_.ptr[pos_];
}

std::uint8_t CborReader::takeByte() {
  std::uint8_t b = peekByte();
  ++pos_;
  return b;
}

std::uint64_t CborReader::readHeadArgument(std::uint8_t additional, bool canonicalForUint) {
  std::uint64_t value = 0;
  std::size_t width = 0;
  switch (additional) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 13:
    case 14:
    case 15:
    case 16:
    case 17:
    case 18:
    case 19:
    case 20:
    case 21:
    case 22:
    case 23:
      value = additional;
      return value;
    case 24:
      width = 1;
      value = takeByte();
      if (canonicalForUint && strict_ && value < 24)
        throw CborCanonicalError("Non-canonical CBOR integer encoding: 1-byte head with value < 24");
      return value;
    case 25:
      width = 2;
      if (pos_ + 2 > view_.len) throw CborError("CBOR decode: truncated uint16 argument");
      value = readBeUint16(view_.ptr + pos_);
      pos_ += 2;
      if (canonicalForUint && strict_ && value < 0x100)
        throw CborCanonicalError("Non-canonical CBOR integer encoding: uint16 form with value < 256");
      return value;
    case 26:
      width = 4;
      if (pos_ + 4 > view_.len) throw CborError("CBOR decode: truncated uint32 argument");
      value = readBeUint32(view_.ptr + pos_);
      pos_ += 4;
      if (canonicalForUint && strict_ && value < 0x10000)
        throw CborCanonicalError("Non-canonical CBOR integer encoding: uint32 form with value < 65536");
      return value;
    case 27:
      width = 8;
      if (pos_ + 8 > view_.len) throw CborError("CBOR decode: truncated uint64 argument");
      value = readBeUint64(view_.ptr + pos_);
      pos_ += 8;
      if (canonicalForUint && strict_ && value < 0x100000000ULL)
        throw CborCanonicalError("Non-canonical CBOR integer encoding: uint64 form with value < 2^32");
      return value;
    case 28:
    case 29:
    case 30:
      throw CborError("CBOR decode: reserved additional information value");
    case 31:
      if (strict_) throw CborError("CBOR decode: indefinite-length encoding is not accepted");
      return UINT64_MAX;
    default:
      throw CborError("CBOR decode: invalid additional information");
  }
  (void)width;
}

CborValue CborReader::readByteString(std::uint8_t major, std::uint8_t additional) {
  bool indefinite = (additional == 31);
  if (indefinite) {
    if (strict_) throw CborError("CBOR decode: indefinite-length byte/text string is not accepted");
    Bytes combined;
    while (true) {
      std::uint8_t head = takeByte();
      if (head == 0xFF) break;
      std::uint8_t subMajor = static_cast<std::uint8_t>(head >> 5);
      std::uint8_t subAdd = static_cast<std::uint8_t>(head & 0x1F);
      if (subMajor != major) throw CborError("CBOR decode: mismatched indefinite string chunk major type");
      std::uint64_t len = readHeadArgument(subAdd, false);
      if (pos_ + len > view_.len) throw CborError("CBOR decode: string chunk exceeds input");
      const std::uint8_t* begin = view_.ptr + pos_;
      combined.insert(combined.end(), begin, begin + len);
      pos_ += static_cast<std::size_t>(len);
    }
    CborValue v;
    v.type = (major == 2) ? CborType::ByteString : CborType::TextString;
    if (major == 2) v.bytesValue = std::move(combined);
    else v.textValue.assign(reinterpret_cast<const char*>(combined.data()), combined.size());
    return v;
  }
  std::uint64_t len = readHeadArgument(additional, false);
  if (pos_ + len > view_.len) throw CborError("CBOR decode: string length exceeds input");
  const std::uint8_t* begin = view_.ptr + pos_;
  CborValue v;
  if (major == 2) {
    v.type = CborType::ByteString;
    v.bytesValue.assign(begin, begin + len);
  } else {
    v.type = CborType::TextString;
    v.textValue.assign(reinterpret_cast<const char*>(begin), static_cast<std::size_t>(len));
  }
  pos_ += static_cast<std::size_t>(len);
  return v;
}

CborValue CborReader::readArray(std::uint8_t additional) {
  CborValue result = CborValue::makeArray({});
  if (additional == 31) {
    if (strict_) throw CborError("CBOR decode: indefinite-length array is not accepted");
    while (true) {
      std::uint8_t head = peekByte();
      if (head == 0xFF) {
        takeByte();
        break;
      }
      result.arrayValue.push_back(readValue());
    }
    return result;
  }
  std::uint64_t count = readHeadArgument(additional, false);
  if (count > (view_.len - pos_)) throw CborError("CBOR decode: array length exceeds input");
  result.arrayValue.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t i = 0; i < count; ++i) result.arrayValue.push_back(readValue());
  return result;
}

CborValue CborReader::readValue() {
  std::uint8_t head = takeByte();
  std::uint8_t major = static_cast<std::uint8_t>(head >> 5);
  std::uint8_t additional = static_cast<std::uint8_t>(head & 0x1F);

  switch (major) {
    case 0: {
      CborValue v;
      v.type = CborType::UInt;
      v.uintValue = readHeadArgument(additional, true);
      return v;
    }
    case 1: {
      std::uint64_t magnitude = readHeadArgument(additional, true);
      CborValue v;
      v.type = CborType::NegativeInt;
      v.negative = true;
      v.uintValue = magnitude;
      return v;
    }
    case 2:
    case 3:
      return readByteString(major, additional);
    case 4:
      return readArray(additional);
    case 5:
      throw CborError("CBOR decode: maps are not used by BPv7/BPSec structures");
    case 6:
      throw CborError("CBOR decode: tagged items are not supported by this engine");
    case 7: {
      if (additional == 20) return CborValue::makeBool(false);
      if (additional == 21) return CborValue::makeBool(true);
      if (additional == 22) return CborValue::makeNull();
      if (additional == 23) throw CborError("CBOR decode: undefined simple value");
      if (additional == 24) {
        std::uint8_t simple = takeByte();
        if (simple == 20) return CborValue::makeBool(false);
        if (simple == 21) return CborValue::makeBool(true);
        if (simple == 22) return CborValue::makeNull();
        throw CborError("CBOR decode: unsupported simple value");
      }
      throw CborError("CBOR decode: floating point values are not supported");
    }
    default:
      throw CborError("CBOR decode: unknown major type");
  }
}

CborValue cborDecode(ByteView data, bool strictCanonical) {
  CborReader reader(data, strictCanonical);
  CborValue value = reader.readValue();
  if (!reader.exhausted()) throw CborError("CBOR decode: trailing bytes after top-level item");
  return value;
}

void cborAppendUInt(Bytes& out, std::uint64_t value) {
  if (value < 24) {
    out.push_back(static_cast<std::uint8_t>(value));
  } else if (value <= 0xFF) {
    out.push_back(0x18);
    out.push_back(static_cast<std::uint8_t>(value));
  } else if (value <= 0xFFFF) {
    out.push_back(0x19);
    appendBeUint16(out, static_cast<std::uint16_t>(value));
  } else if (value <= 0xFFFFFFFFULL) {
    out.push_back(0x1A);
    appendBeUint32(out, static_cast<std::uint32_t>(value));
  } else {
    out.push_back(0x1B);
    appendBeUint64(out, value);
  }
}

Bytes cborEncodeUInt(std::uint64_t value) {
  Bytes out;
  cborAppendUInt(out, value);
  return out;
}

void cborAppendBytes(Bytes& out, ByteView data) {
  std::uint64_t len = data.len;
  if (len < 24) {
    out.push_back(static_cast<std::uint8_t>(0x40 | len));
  } else if (len <= 0xFF) {
    out.push_back(0x58);
    out.push_back(static_cast<std::uint8_t>(len));
  } else if (len <= 0xFFFF) {
    out.push_back(0x59);
    appendBeUint16(out, static_cast<std::uint16_t>(len));
  } else if (len <= 0xFFFFFFFFULL) {
    out.push_back(0x5A);
    appendBeUint32(out, static_cast<std::uint32_t>(len));
  } else {
    out.push_back(0x5B);
    appendBeUint64(out, len);
  }
  out.insert(out.end(), data.ptr, data.ptr + data.len);
}

Bytes cborEncodeBytes(ByteView data) {
  Bytes out;
  cborAppendBytes(out, data);
  return out;
}

void cborAppendText(Bytes& out, const std::string& text) {
  std::uint64_t len = text.size();
  if (len < 24) {
    out.push_back(static_cast<std::uint8_t>(0x60 | len));
  } else if (len <= 0xFF) {
    out.push_back(0x78);
    out.push_back(static_cast<std::uint8_t>(len));
  } else if (len <= 0xFFFF) {
    out.push_back(0x79);
    appendBeUint16(out, static_cast<std::uint16_t>(len));
  } else if (len <= 0xFFFFFFFFULL) {
    out.push_back(0x7A);
    appendBeUint32(out, static_cast<std::uint32_t>(len));
  } else {
    out.push_back(0x7B);
    appendBeUint64(out, len);
  }
  out.insert(out.end(), text.data(), text.data() + text.size());
}

Bytes cborEncodeText(const std::string& text) {
  Bytes out;
  cborAppendText(out, text);
  return out;
}

void cborAppendArrayHeader(Bytes& out, std::size_t count) {
  std::uint64_t len = count;
  if (len < 24) {
    out.push_back(static_cast<std::uint8_t>(0x80 | len));
  } else if (len <= 0xFF) {
    out.push_back(0x98);
    out.push_back(static_cast<std::uint8_t>(len));
  } else if (len <= 0xFFFF) {
    out.push_back(0x99);
    appendBeUint16(out, static_cast<std::uint16_t>(len));
  } else if (len <= 0xFFFFFFFFULL) {
    out.push_back(0x9A);
    appendBeUint32(out, static_cast<std::uint32_t>(len));
  } else {
    out.push_back(0x9B);
    appendBeUint64(out, len);
  }
}

Bytes cborEncodeArrayHeader(std::size_t count) {
  Bytes out;
  cborAppendArrayHeader(out, count);
  return out;
}

Bytes cborEncode(const CborValue& value) {
  Bytes out;
  switch (value.type) {
    case CborType::UInt:
      cborAppendUInt(out, value.uintValue);
      break;
    case CborType::NegativeInt:
      if (value.uintValue < 24) {
        out.push_back(static_cast<std::uint8_t>(0x20 | value.uintValue));
      } else if (value.uintValue <= 0xFF) {
        out.push_back(0x38);
        out.push_back(static_cast<std::uint8_t>(value.uintValue));
      } else if (value.uintValue <= 0xFFFF) {
        out.push_back(0x39);
        appendBeUint16(out, static_cast<std::uint16_t>(value.uintValue));
      } else if (value.uintValue <= 0xFFFFFFFFULL) {
        out.push_back(0x3A);
        appendBeUint32(out, static_cast<std::uint32_t>(value.uintValue));
      } else {
        out.push_back(0x3B);
        appendBeUint64(out, value.uintValue);
      }
      break;
    case CborType::ByteString:
      cborAppendBytes(out, ByteView(value.bytesValue));
      break;
    case CborType::TextString:
      cborAppendText(out, value.textValue);
      break;
    case CborType::Bool:
      out.push_back(value.boolValue ? 0xF5 : 0xF4);
      break;
    case CborType::Null:
      out.push_back(0xF6);
      break;
    case CborType::Array:
      cborAppendArrayHeader(out, value.arrayValue.size());
      for (const CborValue& item : value.arrayValue) {
        Bytes encoded = cborEncode(item);
        out.insert(out.end(), encoded.begin(), encoded.end());
      }
      break;
  }
  return out;
}

}  // namespace bpsec
