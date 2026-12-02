// Strict, dependency-free DER (X.690 distinguished encoding) primitives.
//
// The parser is intentionally strict: every TLV length must be minimally
// encoded and fit the input buffer, indefinite lengths are rejected, and
// callers can require that a parsed structure consumes its whole span.
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace gsb::pkinit::der {

using Bytes = std::vector<std::uint8_t>;

// Non-owning view over a byte buffer (C++17 replacement for std::span).
class ByteView {
public:
    ByteView() : data_(nullptr), size_(0) {}
    ByteView(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    explicit ByteView(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    std::uint8_t operator[](std::size_t index) const { return data_[index]; }
    const std::uint8_t* begin() const { return data_; }
    const std::uint8_t* end() const { return data_ + size_; }

    ByteView subspan(std::size_t offset, std::size_t count) const;
    ByteView subspan(std::size_t offset) const { return subspan(offset, size_ - offset); }

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

class DerError : public std::runtime_error {
public:
    explicit DerError(const std::string& message) : std::runtime_error(message) {}
};

// Parsed ASN.1 tag (supports the high-tag-number form even though X.509
// certificates only use single-byte tags).
struct Tag {
    std::uint8_t raw = 0;          // First tag byte.
    std::uint32_t number = 0;      // Tag number (low form: raw & 0x1F).
    std::uint8_t klass = 0;        // 0 universal, 1 application, 2 context, 3 private.
    bool constructed = false;
    bool highForm = false;

    // Matches a raw single-byte DER tag such as 0x30 (SEQUENCE) or 0xA0.
    bool matches(std::uint8_t expectedRaw) const;
    std::string describe() const;
};

struct Tlv {
    Tag tag;
    ByteView content;
    std::size_t totalLength = 0;  // Tag + length octets + content.
};

// Sequential, bounds-checked DER reader.
class Reader {
public:
    explicit Reader(ByteView buffer) : buffer_(buffer), position_(0) {}

    bool eof() const { return position_ >= buffer_.size(); }
    std::size_t remaining() const { return buffer_.size() - position_; }
    std::size_t position() const { return position_; }

    std::uint8_t readByte();
    Tag readTag();
    std::size_t readLength();  // Reads and validates the length octets.
    Tlv readTlv();

    Tlv expectTlv(std::uint8_t expectedRaw);
    Reader enter(std::uint8_t expectedRaw);  // Reader bounded to the TLV content.
    ByteView expectContent(std::uint8_t expectedRaw);

    ByteView take(std::size_t count);
    void requireExhausted(const char* context = "trailing DER bytes");

    // Decodes a DER INTEGER content (big-endian, two's complement) that
    // fits in int64. Throws on empty or out-of-range content.
    static std::int64_t decodeInteger(ByteView content);

private:
    ByteView buffer_;
    std::size_t position_;
};

// DER encoders used by the certificate fixture builder and sample generator.
Bytes encodeTlv(std::uint8_t tag, ByteView content);
Bytes encodeTlv(std::uint8_t tag, const Bytes& content);
Bytes encodeSequence(const std::vector<Bytes>& items);
Bytes encodeSet(const std::vector<Bytes>& items);
Bytes encodeInteger(std::uint64_t value);
Bytes encodeSignedInteger(std::int64_t value);
Bytes encodeBoolean(bool value);
Bytes encodeNull();
Bytes encodeOctetString(ByteView content);
Bytes encodeOctetString(const Bytes& content);
Bytes encodeUtf8String(const std::string& value);
Bytes encodePrintableString(const std::string& value);
Bytes encodeIa5String(const std::string& value);
Bytes encodeGeneralString(const std::string& value);
Bytes encodeUtcTime(const std::string& yearTwoDigitAndTimeZ);
Bytes encodeGeneralizedTime(const std::string& yearFourDigitAndTimeZ);
Bytes encodeBitString(const Bytes& data, std::uint8_t unusedBits = 0);
Bytes encodeOidContent(const std::vector<std::uint32_t>& arcs);

// Parses an X.509 Time value. tag must be 0x17 (UTCTime) or 0x18
// (GeneralizedTime); returns Unix epoch seconds (UTC).
std::int64_t parseX509Time(ByteView content, std::uint8_t tag);

// Proleptic Gregorian civil date to Unix epoch seconds.
std::int64_t civilToEpoch(int year, int month, int day,
                          int hour, int minute, int second);

// Decodes a textual DER string leaf (UTF8/Printable/IA5/General) to UTF-8.
std::string decodeTextString(ByteView content, std::uint8_t tag);
bool isStringTag(std::uint8_t tag);

}  // namespace gsb::pkinit::der
